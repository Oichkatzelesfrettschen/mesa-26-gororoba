/*
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nir.h"
#include "nir_builder.h"
#include "util/ralloc.h"

#include "classic/r300_classic_emit.h"
#include "classic/r300_classic_regalloc.h"
#include "classic/r300_classic_schedule.h"
#include "classic/r300_classic_select.h"
#include "classic/r300_classic_target.h"
#include "classic/r300_classic_validate_schedule.h"
#include "nir_to_rc.h"
#include "r300_fragprog_swizzle.h"
#include "r300_fs.h"
#include "r300_nir.h"
#include "r300_screen.h"
#include "r300_us_source_read.h"
#include "r300_pair_eval.h"
#include "radeon_code.h"
#include "radeon_compiler.h"
#include "radeon_program.h"
#include "radeon_program_constants.h"
#include "radeon_program_pair.h"
#include "radeon_regalloc.h"

/* Oracle (a) on the SCHEDULED-AND-MERGED pair stream: r300_classic_schedule's
 * cross-instruction RGB+Alpha merge changes the pair multiset, so the
 * multiset-invariance proof r300_classic_new_sched_test.c uses for the
 * identity-permutation increment no longer stands in for value equality.
 * This file adds a value-level CPU evaluator over the paired RGB/Alpha form
 * itself and checks it two ways: hand-built pair streams with a directly
 * computable expected result isolate one scheduler mechanism at a time (merge over
 * independent temporary writes, merge over disjoint output-channel writes, a
 * merge that legally refuses across mixed temp/output shapes, DP4's
 * raw-fourth-term read, DP3's three-term dot merged with an independent alpha
 * writer, the full RGB.DP3 + Alpha.DP3 pair whose Alpha lane broadcasts the
 * RGB pipe's dot, and the critical-path reorder tie-break); real-front-end
 * corpus shaders chain the pair evaluator to the existing nir_to_rc reference
 * oracle, the same two-front-end comparison r300_classic_parity_test.c runs at
 * the normal-IR level one stage later in the pipeline, covering the original
 * fract/scale merge and the RGB dot-product plus independent alpha writer
 * merge. */

static int failures;

#define CHECK(cond, what)                                                    \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL: %s\n", what);                                \
         failures++;                                                        \
      }                                                                      \
   } while (0)

static bool
nearly_equal(float a, float b)
{
   return fabsf(a - b) <= 1e-4f;
}

static bool
serialized_source_model_is(const char *json, const char *swizzle,
                           const char *model)
{
   char marker[64];
   snprintf(marker, sizeof(marker), "\"swizzle\":\"%s\"", swizzle);
   const char *source = strstr(json, marker);
   if (!source)
      return false;

   const char *model_marker = strstr(source, "\"source_read_model\":\"");
   const char *source_slots = strstr(source, "],\"source_slots\"");
   if (!model_marker || (source_slots && model_marker > source_slots))
      return false;

   model_marker += strlen("\"source_read_model\":\"");
   const size_t model_length = strlen(model);
   return strncmp(model_marker, model, model_length) == 0 &&
          model_marker[model_length] == '"';
}

static void
test_serialized_source_model_exact_match(void)
{
   const char *known_good =
      "{\"sources\":[{\"swizzle\":\"x\","
      "\"source_read_model\":\"rs48x-negative-predecessor\"}],"
      "\"source_slots\":[]}";
   const char *known_bad =
      "{\"sources\":[{\"swizzle\":\"x\","
      "\"source_read_model\":\"rs48x-negative-predecessor-suffix\"}],"
      "\"source_slots\":[]}";

   CHECK(serialized_source_model_is(
            known_good, "x", "rs48x-negative-predecessor"),
         "serializer: exact model accepts the known-good string");
   CHECK(!serialized_source_model_is(
            known_bad, "x", "rs48x-negative-predecessor"),
         "serializer: exact model rejects a suffixed string");
}

/* hand-built pair corpus helpers
 *
 * These shapes engineer one scheduler mechanism at a time (a genuine RAW
 * cycle, an independent RGB-only/Alpha-only pair, a critical-path height
 * difference) that no real front end emits as-is, the same reason
 * r300_classic_new_sched_test.c's safety tests build RC_INSTRUCTION_PAIR
 * directly rather than compiling a shader. */

static struct rc_instruction *
append_pair(struct radeon_compiler *c, struct rc_instruction *tail,
           const struct rc_pair_instruction *p)
{
   struct rc_instruction *inst = rc_insert_new_instruction(c, tail);
   inst->Type = RC_INSTRUCTION_PAIR;
   inst->U.P = *p;
   return inst;
}

static unsigned
count_pairs(const struct radeon_compiler *c)
{
   unsigned n = 0;
   for (const struct rc_instruction *i = c->Program.Instructions.Next;
        i != &c->Program.Instructions; i = i->Next)
      if (i->Type == RC_INSTRUCTION_PAIR)
         n++;
   return n;
}

static void
fs_compiler_init(struct r300_fragment_program_compiler *fc, struct rc_regalloc_state *rs)
{
   rc_init_regalloc_state(rs, RC_FRAGMENT_PROGRAM);
   memset(fc, 0, sizeof(*fc));
   rc_init(&fc->Base, rs);
   fc->Base.type = RC_FRAGMENT_PROGRAM;
   fc->Base.is_r500 = false;
   fc->Base.has_half_swizzles = true;
   fc->Base.has_presub = true;
   fc->Base.has_omod = true;
   fc->Base.max_temp_regs = 32;
   fc->Base.max_constants = 32;
   fc->Base.max_alu_insts = 64;
   fc->Base.max_tex_insts = 32;
   fc->Base.SwizzleCaps = &r300_swizzle_caps;
}

static unsigned
add_const(struct r300_fragment_program_compiler *fc, float x, float y, float z, float w)
{
   const float v[4] = {x, y, z, w};
   return rc_constants_add_immediate_vec4(&fc->Base.Program.Constants, v);
}

/* Two independent half-full pairs writing DISTINCT temporaries: an RGB-only
 * MAD (temp 5, xyz) and an Alpha-only MAX (temp 6, w).  Neither reads the
 * other's destination, so both are ready from the start and
 * r300_classic_schedule's merge search finds them without any budget
 * pressure forcing the issue -- the plain, unforced case for the mission's
 * headline mechanism. */
static void
test_merge_combines_independent_temp_writes(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   const unsigned c0 = add_const(&fc, 2.0f, 3.0f, 4.0f, 0.0f);
   const unsigned c1 = add_const(&fc, 1.0f, 1.0f, 1.0f, 0.0f);
   const unsigned c2 = add_const(&fc, 0.0f, 0.0f, 0.0f, 0.7f);

   struct rc_pair_instruction rgb_only;
   memset(&rgb_only, 0, sizeof(rgb_only));
   rgb_only.RGB.Opcode = RC_OPCODE_MAD;
   rgb_only.RGB.WriteMask = RC_MASK_XYZ;
   rgb_only.RGB.DestIndex = 5;
   rgb_only.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c0};
   rgb_only.RGB.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c1};
   rgb_only.RGB.Src[2] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   rgb_only.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.RGB.Arg[2] = (struct rc_pair_instruction_arg){.Source = 2, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.Alpha.Opcode = RC_OPCODE_NOP;

   struct rc_pair_instruction alpha_only;
   memset(&alpha_only, 0, sizeof(alpha_only));
   alpha_only.RGB.Opcode = RC_OPCODE_NOP;
   alpha_only.Alpha.Opcode = RC_OPCODE_MAX;
   alpha_only.Alpha.WriteMask = RC_MASK_W;
   alpha_only.Alpha.DestIndex = 6;
   alpha_only.Alpha.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   alpha_only.Alpha.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c2};
   alpha_only.Alpha.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   alpha_only.Alpha.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_WWWW};

   struct rc_instruction *tail =
      append_pair(&fc.Base, &fc.Base.Program.Instructions, &rgb_only);
   append_pair(&fc.Base, tail, &alpha_only);

   CHECK(count_pairs(&fc.Base) == 2, "merge_temp: translated stream starts at two half-full pairs");

   int opt = 0;
   r300_classic_schedule(&fc.Base, &opt);

   CHECK(!fc.Base.Error, "merge_temp: schedule raises no error");
   CHECK(count_pairs(&fc.Base) == 1,
        "merge_temp: r300_classic_schedule merges the independent RGB-only and Alpha-only pairs itself");

   const char *reject = NULL;
   CHECK(r300_classic_validate_schedule(&fc.Base, &reject), "merge_temp: merged pair passes the legality oracle");
   if (reject)
      fprintf(stderr, "  legality: %s\n", reject);

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.inputs[0][0] = 0.5f;
   e.inputs[0][1] = 0.5f;
   e.inputs[0][2] = 0.5f;
   e.inputs[1][3] = 0.2f;

   CHECK(r300_pair_eval_program(&e, &fc.Base), "merge_temp: merged pair evaluates");
   if (e.error)
      fprintf(stderr, "  eval: %s\n", e.error);

   /* Expected: temp5.xyz = c0.xyz * c1.xyz + in0.xyz = (2,3,4)*1 + 0.5;
    * temp6.w = max(in1.w, c2.w) = max(0.2, 0.7). */
   CHECK(nearly_equal(e.temps[5][0], 2.5f) && nearly_equal(e.temps[5][1], 3.5f) &&
        nearly_equal(e.temps[5][2], 4.5f),
        "merge_temp: merged RGB lane still computes the RGB-only pair's own value");
   CHECK(nearly_equal(e.temps[6][3], 0.7f),
        "merge_temp: merged Alpha lane still computes the Alpha-only pair's own value");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* Two independent half-full pairs writing DISJOINT channels of the SAME
 * render target: an RGB-only DP4 (Target 0, xyz) and an Alpha-only MIN
 * (Target 0, w) -- the realistic "color from one path, alpha from another"
 * shape.  Per-(target, channel) output write-after-write tracking is what
 * makes both simultaneously ready despite writing the same export; a
 * whole-target chain (the pre-increment behavior) would have serialized
 * them and hidden this merge entirely. */
static void
test_merge_combines_disjoint_output_writers(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   const unsigned c0 = add_const(&fc, 1.0f, 2.0f, 3.0f, 4.0f);
   const unsigned c1 = add_const(&fc, 0.0f, 0.0f, 0.0f, 0.9f);

   struct rc_pair_instruction rgb_only;
   memset(&rgb_only, 0, sizeof(rgb_only));
   rgb_only.RGB.Opcode = RC_OPCODE_DP4;
   rgb_only.RGB.Target = 0;
   rgb_only.RGB.OutputWriteMask = RC_MASK_XYZ;
   rgb_only.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c0};
   rgb_only.RGB.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   rgb_only.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.Alpha.Opcode = RC_OPCODE_NOP;

   struct rc_pair_instruction alpha_only;
   memset(&alpha_only, 0, sizeof(alpha_only));
   alpha_only.RGB.Opcode = RC_OPCODE_NOP;
   alpha_only.Alpha.Opcode = RC_OPCODE_MIN;
   alpha_only.Alpha.Target = 0;
   alpha_only.Alpha.OutputWriteMask = 1;
   alpha_only.Alpha.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   alpha_only.Alpha.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c1};
   alpha_only.Alpha.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   alpha_only.Alpha.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_WWWW};

   struct rc_instruction *tail =
      append_pair(&fc.Base, &fc.Base.Program.Instructions, &rgb_only);
   append_pair(&fc.Base, tail, &alpha_only);

   int opt = 0;
   r300_classic_schedule(&fc.Base, &opt);

   CHECK(!fc.Base.Error, "merge_output: schedule raises no error");
   CHECK(count_pairs(&fc.Base) == 1,
        "merge_output: disjoint-channel output writers to the same target merge into one pair");

   const char *reject = NULL;
   CHECK(r300_classic_validate_schedule(&fc.Base, &reject), "merge_output: merged pair passes the legality oracle");
   if (reject)
      fprintf(stderr, "  legality: %s\n", reject);

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.inputs[0][0] = 1.0f;
   e.inputs[0][1] = 1.0f;
   e.inputs[0][2] = 1.0f;
   e.inputs[0][3] = 1.0f;
   e.inputs[1][3] = 0.3f;

   CHECK(r300_pair_eval_program(&e, &fc.Base), "merge_output: merged pair evaluates");
   if (e.error)
      fprintf(stderr, "  eval: %s\n", e.error);

   /* Expected: OUTPUT[0].xyz = dp4(c0, in0) replicated = 1+2+3+4 = 10;
    * OUTPUT[0].w = min(in1.w, c1.w) = min(0.3, 0.9). */
   CHECK(nearly_equal(e.outputs[0][0], 10.0f) && nearly_equal(e.outputs[0][1], 10.0f) &&
        nearly_equal(e.outputs[0][2], 10.0f),
        "merge_output: merged RGB lane still computes the DP4-only pair's own value");
   CHECK(nearly_equal(e.outputs[0][3], 0.3f),
        "merge_output: merged Alpha lane still computes the MIN-only pair's own value");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* The DP3 sibling of test_merge_combines_disjoint_output_writers: an RGB-only
 * DP3 (Target 0, xyz) and an Alpha-only MIN (Target 0, w).  RC_OPCODE_DP3
 * takes eval_rgb_op's three-term dot path, distinct from the four-term DP4
 * case its sibling drives; classify_instruction leaves needalpha clear for a
 * DP3 that writes only xyz (radeon_pair_translate.c), so a dot3-to-color pass
 * translates to exactly this RGB-only DP3 and merges with an independent
 * alpha writer.  The merged pair's Alpha lane is MIN, not a dot, so
 * check_alpha_reads_rgb_dot stays inert here -- the full RGB.DP3 + Alpha.DP3
 * broadcast pairing is exercised by test_dp3_full_pair_broadcast. */
static void
test_merge_combines_dp3_output_writers(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   const unsigned c0 = add_const(&fc, 1.0f, 2.0f, 3.0f, 4.0f);
   const unsigned c1 = add_const(&fc, 0.0f, 0.0f, 0.0f, 0.9f);

   struct rc_pair_instruction rgb_only;
   memset(&rgb_only, 0, sizeof(rgb_only));
   rgb_only.RGB.Opcode = RC_OPCODE_DP3;
   rgb_only.RGB.Target = 0;
   rgb_only.RGB.OutputWriteMask = RC_MASK_XYZ;
   rgb_only.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c0};
   rgb_only.RGB.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   rgb_only.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.Alpha.Opcode = RC_OPCODE_NOP;

   struct rc_pair_instruction alpha_only;
   memset(&alpha_only, 0, sizeof(alpha_only));
   alpha_only.RGB.Opcode = RC_OPCODE_NOP;
   alpha_only.Alpha.Opcode = RC_OPCODE_MIN;
   alpha_only.Alpha.Target = 0;
   alpha_only.Alpha.OutputWriteMask = 1;
   alpha_only.Alpha.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   alpha_only.Alpha.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c1};
   alpha_only.Alpha.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   alpha_only.Alpha.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_WWWW};

   struct rc_instruction *tail =
      append_pair(&fc.Base, &fc.Base.Program.Instructions, &rgb_only);
   append_pair(&fc.Base, tail, &alpha_only);

   int opt = 0;
   r300_classic_schedule(&fc.Base, &opt);

   CHECK(!fc.Base.Error, "merge_dp3: schedule raises no error");
   CHECK(count_pairs(&fc.Base) == 1,
        "merge_dp3: the RGB-only DP3 and the independent Alpha-only MIN merge into one pair");

   const char *reject = NULL;
   CHECK(r300_classic_validate_schedule(&fc.Base, &reject), "merge_dp3: merged pair passes the legality oracle");
   if (reject)
      fprintf(stderr, "  legality: %s\n", reject);

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.inputs[0][0] = 1.0f;
   e.inputs[0][1] = 1.0f;
   e.inputs[0][2] = 1.0f;
   e.inputs[0][3] = 1.0f;
   e.inputs[1][3] = 0.3f;

   CHECK(r300_pair_eval_program(&e, &fc.Base), "merge_dp3: merged pair evaluates");
   if (e.error)
      fprintf(stderr, "  eval: %s\n", e.error);

   /* Expected: OUTPUT[0].xyz = dp3(c0.xyz, in0.xyz) replicated = 1+2+3 = 6;
    * OUTPUT[0].w = min(in1.w, c1.w) = min(0.3, 0.9). */
   CHECK(nearly_equal(e.outputs[0][0], 6.0f) && nearly_equal(e.outputs[0][1], 6.0f) &&
        nearly_equal(e.outputs[0][2], 6.0f),
        "merge_dp3: merged RGB lane still computes the DP3-only pair's three-term dot");
   CHECK(nearly_equal(e.outputs[0][3], 0.3f),
        "merge_dp3: merged Alpha lane still computes the MIN-only pair's own value");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* An RGB-only pair that writes OUTPUT and an Alpha-only pair that writes a
 * TEMPORARY must NOT merge: rc_pair_try_merge (radeon_pair_schedule.c's
 * merge_instructions) refuses pairing an output write with a temp write.
 * Both stay ready simultaneously (no data or output dependency links them),
 * so this exercises the refusal path rather than assuming it. */
static void
test_merge_refuses_mixed_output_and_temp(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   struct rc_pair_instruction rgb_only;
   memset(&rgb_only, 0, sizeof(rgb_only));
   rgb_only.RGB.Opcode = RC_OPCODE_MAX;
   rgb_only.RGB.Target = 0;
   rgb_only.RGB.OutputWriteMask = RC_MASK_XYZ;
   rgb_only.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   rgb_only.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.Alpha.Opcode = RC_OPCODE_NOP;

   struct rc_pair_instruction alpha_only;
   memset(&alpha_only, 0, sizeof(alpha_only));
   alpha_only.RGB.Opcode = RC_OPCODE_NOP;
   alpha_only.Alpha.Opcode = RC_OPCODE_MAX;
   alpha_only.Alpha.WriteMask = RC_MASK_W;
   alpha_only.Alpha.DestIndex = 9;
   alpha_only.Alpha.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   alpha_only.Alpha.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   alpha_only.Alpha.Arg[1] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};

   struct rc_instruction *tail =
      append_pair(&fc.Base, &fc.Base.Program.Instructions, &rgb_only);
   append_pair(&fc.Base, tail, &alpha_only);

   int opt = 0;
   r300_classic_schedule(&fc.Base, &opt);

   CHECK(!fc.Base.Error, "merge_refuse: schedule raises no error");
   CHECK(count_pairs(&fc.Base) == 2,
        "merge_refuse: an output writer and a temp writer stay two separate pairs");

   const char *reject = NULL;
   CHECK(r300_classic_validate_schedule(&fc.Base, &reject), "merge_refuse: unmerged stream still passes the legality oracle");
   if (reject)
      fprintf(stderr, "  legality: %s\n", reject);

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* Two independent half-full pairs under a one-slot budget: merging is what
 * lets r300_classic_schedule fit them itself, without ever calling
 * rc_pair_schedule. */
static void
test_compaction_merges_within_budget(void)
{
   struct rc_pair_instruction rgb_only, alpha_only;

   memset(&rgb_only, 0, sizeof(rgb_only));
   rgb_only.RGB.Opcode = RC_OPCODE_MAX;
   rgb_only.RGB.WriteMask = RC_MASK_XYZ;
   rgb_only.RGB.DestIndex = 0;
   rgb_only.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   rgb_only.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   rgb_only.Alpha.Opcode = RC_OPCODE_NOP;

   memset(&alpha_only, 0, sizeof(alpha_only));
   alpha_only.RGB.Opcode = RC_OPCODE_NOP;
   alpha_only.Alpha.Opcode = RC_OPCODE_MAX;
   alpha_only.Alpha.WriteMask = RC_MASK_W;
   alpha_only.Alpha.DestIndex = 1;
   alpha_only.Alpha.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   alpha_only.Alpha.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   alpha_only.Alpha.Arg[1] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};

   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);
   fc.Base.max_alu_insts = 1;
   struct rc_instruction *tail =
      append_pair(&fc.Base, &fc.Base.Program.Instructions, &rgb_only);
   append_pair(&fc.Base, tail, &alpha_only);

   CHECK(count_pairs(&fc.Base) == 2, "compaction: the translated stream starts at two half-full pairs");

   int opt = 0;
   r300_classic_schedule(&fc.Base, &opt);

   CHECK(!fc.Base.Error, "compaction: schedule raises no error");
   CHECK(count_pairs(&fc.Base) == 1,
        "compaction: r300_classic_schedule's own merge fits the one-slot budget without deferring");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* Four hand-built pairs in program order [b0, a0, a1, a2]: b0 is an
 * independent Alpha-only write to an unrelated temporary with no
 * dependents (height 1); a0 -> a1 -> a2 is a three-deep dependent chain
 * (heights 3, 2, 1).  At the very first decision, b0 and a0 are both ready;
 * program-order tie-breaking would place b0 first (smaller original index),
 * but critical-path height prioritizes a0 (height 3 against b0's 1) --
 * scheduling the longer remaining chain of work first.  a2 writes OUTPUT
 * while b0 writes a TEMPORARY, so rc_pair_try_merge refuses to combine them
 * (test_merge_refuses_mixed_output_and_temp proves that refusal directly);
 * this corpus stays a pure-reorder proof with the pair count unchanged. */
static void
test_reorder_prioritizes_critical_path(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   const unsigned c_mad0 = add_const(&fc, 2.0f, 2.0f, 2.0f, 2.0f);
   const unsigned c_mad1 = add_const(&fc, 1.0f, 1.0f, 1.0f, 1.0f);
   const unsigned c_mad2 = add_const(&fc, 3.0f, 3.0f, 3.0f, 3.0f);

   struct rc_pair_instruction b0;
   memset(&b0, 0, sizeof(b0));
   b0.RGB.Opcode = RC_OPCODE_NOP;
   b0.Alpha.Opcode = RC_OPCODE_MAX;
   b0.Alpha.WriteMask = RC_MASK_W;
   b0.Alpha.DestIndex = 20;
   b0.Alpha.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 2};
   b0.Alpha.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   b0.Alpha.Arg[1] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};

   /* a0: temp21 = in3 * c_mad0 + c_mad1 (full pair, both lanes). */
   struct rc_pair_instruction a0;
   memset(&a0, 0, sizeof(a0));
   a0.RGB.Opcode = RC_OPCODE_MAD;
   a0.RGB.WriteMask = RC_MASK_XYZ;
   a0.RGB.DestIndex = 21;
   a0.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 3};
   a0.RGB.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c_mad0};
   a0.RGB.Src[2] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c_mad1};
   a0.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   a0.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_XYZW};
   a0.RGB.Arg[2] = (struct rc_pair_instruction_arg){.Source = 2, .Swizzle = RC_SWIZZLE_XYZW};
   a0.Alpha.Opcode = RC_OPCODE_MAD;
   a0.Alpha.WriteMask = RC_MASK_W;
   a0.Alpha.DestIndex = 21;
   a0.Alpha.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 3};
   a0.Alpha.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c_mad0};
   a0.Alpha.Src[2] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c_mad1};
   a0.Alpha.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   a0.Alpha.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_WWWW};
   a0.Alpha.Arg[2] = (struct rc_pair_instruction_arg){.Source = 2, .Swizzle = RC_SWIZZLE_WWWW};

   /* a1: temp22 = temp21 + c_mad2 (full pair, both lanes; MAD form of ADD). */
   struct rc_pair_instruction a1;
   memset(&a1, 0, sizeof(a1));
   a1.RGB.Opcode = RC_OPCODE_MAD;
   a1.RGB.WriteMask = RC_MASK_XYZ;
   a1.RGB.DestIndex = 22;
   a1.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_TEMPORARY, .Index = 21};
   a1.RGB.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_NONE};
   a1.RGB.Src[2] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c_mad2};
   a1.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   a1.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_1111};
   a1.RGB.Arg[2] = (struct rc_pair_instruction_arg){.Source = 2, .Swizzle = RC_SWIZZLE_XYZW};
   a1.Alpha.Opcode = RC_OPCODE_MAD;
   a1.Alpha.WriteMask = RC_MASK_W;
   a1.Alpha.DestIndex = 22;
   a1.Alpha.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_TEMPORARY, .Index = 21};
   a1.Alpha.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_NONE};
   a1.Alpha.Src[2] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c_mad2};
   a1.Alpha.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   a1.Alpha.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_1111};
   a1.Alpha.Arg[2] = (struct rc_pair_instruction_arg){.Source = 2, .Swizzle = RC_SWIZZLE_WWWW};

   /* a2: OUTPUT[0].xyz = temp22.xyz (RGB-only passthrough). */
   struct rc_pair_instruction a2;
   memset(&a2, 0, sizeof(a2));
   a2.RGB.Opcode = RC_OPCODE_MAX;
   a2.RGB.Target = 0;
   a2.RGB.OutputWriteMask = RC_MASK_XYZ;
   a2.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_TEMPORARY, .Index = 22};
   a2.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   a2.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   a2.Alpha.Opcode = RC_OPCODE_NOP;

   struct rc_instruction *tail = append_pair(&fc.Base, &fc.Base.Program.Instructions, &b0);
   tail = append_pair(&fc.Base, tail, &a0);
   tail = append_pair(&fc.Base, tail, &a1);
   append_pair(&fc.Base, tail, &a2);

   int opt = 0;
   r300_classic_schedule(&fc.Base, &opt);

   CHECK(!fc.Base.Error, "reorder: schedule raises no error");
   CHECK(count_pairs(&fc.Base) == 4,
        "reorder: no merge is available (a2 exports OUTPUT, b0 writes a TEMPORARY), pure reorder");

   int pos_b0 = -1, pos_a0 = -1, pos = 0;
   for (struct rc_instruction *i = fc.Base.Program.Instructions.Next;
        i != &fc.Base.Program.Instructions; i = i->Next, pos++) {
      if (i->Type != RC_INSTRUCTION_PAIR)
         continue;
      if (i->U.P.Alpha.Opcode == RC_OPCODE_MAX && i->U.P.Alpha.DestIndex == 20)
         pos_b0 = pos;
      if (i->U.P.RGB.Opcode == RC_OPCODE_MAD && i->U.P.RGB.DestIndex == 21)
         pos_a0 = pos;
   }
   CHECK(pos_b0 >= 0 && pos_a0 >= 0, "reorder: both b0 and a0 survive scheduling");
   CHECK(pos_a0 < pos_b0,
        "reorder: critical-path height schedules the three-deep chain's head (a0) before the "
        "independent, dependent-free b0, reversing their original program order");

   const char *reject = NULL;
   CHECK(r300_classic_validate_schedule(&fc.Base, &reject), "reorder: reordered stream passes the legality oracle");
   if (reject)
      fprintf(stderr, "  legality: %s\n", reject);

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.inputs[2][3] = 0.42f;
   e.inputs[3][0] = 0.25f;
   e.inputs[3][1] = 0.25f;
   e.inputs[3][2] = 0.25f;
   e.inputs[3][3] = 0.25f;

   CHECK(r300_pair_eval_program(&e, &fc.Base), "reorder: reordered stream evaluates");
   if (e.error)
      fprintf(stderr, "  eval: %s\n", e.error);

   /* temp21 = in3*2 + 1 = 1.5; temp22 = temp21 + 3 = 4.5;
    * OUTPUT[0].xyz = temp22 = 4.5; temp20.w = in2.w = 0.42 (unread but
    * still computed, proving the reorder did not drop it). */
   CHECK(nearly_equal(e.outputs[0][0], 4.5f) && nearly_equal(e.outputs[0][1], 4.5f) &&
        nearly_equal(e.outputs[0][2], 4.5f),
        "reorder: the reordered chain still computes the same value the program order would have");
   CHECK(nearly_equal(e.temps[20][3], 0.42f),
        "reorder: the reordered independent write still lands");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* real-front-end corpus: merge chained to the nir_to_rc oracle
 *
 * gl_FragColor.rgb from one computation and gl_FragColor.a from an
 * independent one, mirroring r300_classic_parity_test.c's
 * build_masked_output_store shape but split XYZ/W so classic-select's two
 * export instructions land as an RGB-only pair and an Alpha-only pair after
 * rc_pair_translate -- the natural, unforced occurrence of this increment's
 * headline merge in real compiled code, not just a hand-built corpus. */

static struct pipe_screen *
fake_r300_screen(struct r300_screen *s)
{
   memset(s, 0, sizeof(*s));
   s->caps.has_tcl = true;
   return (struct pipe_screen *)s;
}

static bool
compile_classic(void *ctx, nir_shader *s, struct r300_fragment_program_compiler *fc,
                struct rc_regalloc_state *rs, const char **why)
{
   static struct r300_screen screen;
   struct pipe_screen *ps = fake_r300_screen(&screen);
   r300_optimize_nir(s, &r300_screen(ps)->caps);

   const struct r300_classic_target *t = r300_classic_target_get(false, false);
   struct r300_classic_select_result sel;
   if (!r300_classic_select(ctx, s, t, NULL, 0, R300_FS_INPUT_INTERPOLATED, NULL, &sel) || !sel.program) {
      *why = sel.reject_reason ? sel.reject_reason : "selection failed";
      return false;
   }
   struct r300_classic_regalloc_result ra;
   if (!r300_classic_regalloc(ctx, sel.program, &ra) || !ra.temp_of_ssa) {
      *why = ra.reject_reason ? ra.reject_reason : "allocation failed";
      return false;
   }
   fs_compiler_init(fc, rs);
   if (!r300_classic_emit(sel.program, &sel.immediates, &sel.states, fc)) {
      *why = "emission failed";
      return false;
   }
   return true;
}

static bool
compile_reference(nir_shader *s, struct r300_fragment_program_compiler *fc,
                  struct rc_regalloc_state *rs, struct r300_fragment_shader_code *fs_code)
{
   static struct r300_screen screen;
   struct pipe_screen *ps = fake_r300_screen(&screen);
   const struct r300_fragment_program_external_state zero_ext = {0};
   union r300_shader_code code = {.f = fs_code};

   fs_compiler_init(fc, rs);
   r300_optimize_nir(s, &r300_screen(ps)->caps);
   nir_to_rc(s, &r300_screen(ps)->caps, zero_ext, code, &fc->Base);
   return !fc->Base.Error;
}

/* Small normal-IR reference evaluator, scoped to this file's corpus (fmov,
 * fmad, and the constant/varying loads r300_optimize_nir leaves after
 * lowering) -- a fresh, self-contained copy, matching this test tree's
 * existing convention of not sharing an evaluator across test binaries
 * (r300_classic_new_sched_test.c and r300_classic_parity_test.c each keep
 * their own compile helpers rather than importing one another's). */
struct normal_eval {
   float temps[128][4];
   float inputs[8][4];
   float outputs[8][4];
   const struct rc_constant_list *consts;
   const char *error;
};

static bool
eval_normal_src(struct normal_eval *e, const struct rc_src_register *src, float *out)
{
   float reg[4] = {0, 0, 0, 0};
   switch (src->File) {
   case RC_FILE_TEMPORARY:
      memcpy(reg, e->temps[src->Index & 127], sizeof(reg));
      break;
   case RC_FILE_INPUT:
      memcpy(reg, e->inputs[src->Index & 7], sizeof(reg));
      break;
   case RC_FILE_CONSTANT: {
      if (src->Index >= e->consts->Count) {
         e->error = "constant index out of range";
         return false;
      }
      const struct rc_constant *c = &e->consts->Constants[src->Index];
      if (c->Type != RC_CONSTANT_IMMEDIATE) {
         e->error = "non-immediate constant";
         return false;
      }
      memcpy(reg, c->u.Immediate, sizeof(reg));
      break;
   }
   case RC_FILE_NONE:
      break;
   default:
      e->error = "unhandled source file";
      return false;
   }
   for (unsigned ch = 0; ch < 4; ch++) {
      out[ch] = r300_pair_decode_channel(reg, GET_SWZ(src->Swizzle, ch));
      if (src->Abs)
         out[ch] = fabsf(out[ch]);
      if (src->Negate & (1u << ch))
         out[ch] = -out[ch];
   }
   return true;
}

static bool
eval_normal_program(struct normal_eval *e, struct radeon_compiler *c)
{
   for (struct rc_instruction *inst = c->Program.Instructions.Next;
        inst != &c->Program.Instructions; inst = inst->Next) {
      const struct rc_opcode_info *info = rc_get_opcode_info(inst->U.I.Opcode);
      float s[3][4];
      for (unsigned n = 0; n < info->NumSrcRegs; n++)
         if (!eval_normal_src(e, &inst->U.I.SrcReg[n], s[n]))
            return false;

      float r[4] = {0, 0, 0, 0};
      switch (inst->U.I.Opcode) {
      case RC_OPCODE_MOV:
         memcpy(r, s[0], sizeof(r));
         break;
      case RC_OPCODE_MUL:
         for (unsigned ch = 0; ch < 4; ch++) r[ch] = s[0][ch] * s[1][ch];
         break;
      case RC_OPCODE_ADD:
         for (unsigned ch = 0; ch < 4; ch++) r[ch] = s[0][ch] + s[1][ch];
         break;
      case RC_OPCODE_MAD:
         for (unsigned ch = 0; ch < 4; ch++) r[ch] = s[0][ch] * s[1][ch] + s[2][ch];
         break;
      case RC_OPCODE_DP2A: {
         const float d = s[0][0] * s[1][0] + s[0][1] * s[1][1] + s[2][2];
         for (unsigned ch = 0; ch < 4; ch++) r[ch] = d;
         break;
      }
      case RC_OPCODE_DP3: {
         const float d = s[0][0] * s[1][0] + s[0][1] * s[1][1] + s[0][2] * s[1][2];
         for (unsigned ch = 0; ch < 4; ch++) r[ch] = d;
         break;
      }
      case RC_OPCODE_DP4: {
         const float d =
            s[0][0] * s[1][0] + s[0][1] * s[1][1] + s[0][2] * s[1][2] + s[0][3] * s[1][3];
         for (unsigned ch = 0; ch < 4; ch++) r[ch] = d;
         break;
      }
      case RC_OPCODE_FRC:
         for (unsigned ch = 0; ch < 4; ch++) r[ch] = s[0][ch] - floorf(s[0][ch]);
         break;
      default:
         e->error = info->Name;
         return false;
      }

      if (!info->HasDstReg)
         continue;

      float *dst;
      if (inst->U.I.DstReg.File == RC_FILE_TEMPORARY)
         dst = e->temps[inst->U.I.DstReg.Index & 127];
      else if (inst->U.I.DstReg.File == RC_FILE_OUTPUT)
         dst = e->outputs[inst->U.I.DstReg.Index & 7];
      else {
         e->error = "unhandled destination file";
         return false;
      }
      for (unsigned ch = 0; ch < 4; ch++)
         if (inst->U.I.DstReg.WriteMask & (1u << ch))
            dst[ch] = r[ch];
   }
   return true;
}

static nir_builder
fs_builder(const char *name)
{
   static const nir_shader_compiler_options options = {
      .float_mul_add32 =
         nir_float_muladd_support_has_fmad | nir_float_muladd_support_fuse,
      .lower_flrp32 = true,
      .fdot_replicates = true,
   };
   return nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, &options, "%s", name);
}

static nir_variable *
add_varying(nir_builder *b)
{
   nir_variable *in = nir_variable_create(b->shader, nir_var_shader_in, glsl_vec4_type(), "in0");
   in->data.location = VARYING_SLOT_VAR0;
   in->data.driver_location = 0;
   in->data.interpolation = INTERP_MODE_SMOOTH;
   return in;
}

static nir_variable *
add_color_output(nir_builder *b)
{
   nir_variable *out =
      nir_variable_create(b->shader, nir_var_shader_out, glsl_vec4_type(), "gl_FragColor");
   out->data.location = FRAG_RESULT_COLOR;
   out->data.driver_location = 0;
   return out;
}

/* rgb = fract(in0.xyz * 2); a = in0.w * 0.5 -- two data-independent stores to
 * the same output variable with the XYZ/W split. */
static nir_shader *
build_rgb_alpha_independent(void)
{
   nir_builder b = fs_builder("pairvalue_rgba_indep");
   nir_variable *in = add_varying(&b);
   nir_variable *out = add_color_output(&b);
   nir_def *v = nir_load_var(&b, in);
   nir_def *rgb = nir_ffract(&b, nir_fmul_imm(&b, nir_trim_vector(&b, v, 3), 2.0f));
   nir_def *a = nir_fmul_imm(&b, nir_channel(&b, v, 3), 0.5f);
   nir_def *unused = nir_imm_float(&b, 0.0f);

   nir_store_var(&b, out, nir_vec4(&b, nir_channel(&b, rgb, 0), nir_channel(&b, rgb, 1),
                                   nir_channel(&b, rgb, 2), unused),
                0x7);
   nir_store_var(&b, out, nir_vec4(&b, unused, unused, unused, a), 0x8);
   return b.shader;
}

static void
test_real_corpus_merge_matches_nir_to_rc(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *for_ref = build_rgb_alpha_independent();
   nir_shader *for_classic = build_rgb_alpha_independent();

   struct r300_fragment_program_compiler ref_fc, cls_fc;
   struct rc_regalloc_state ref_rs, cls_rs;
   struct r300_fragment_shader_code ref_code;
   memset(&ref_code, 0, sizeof(ref_code));

   const bool ref_ok = compile_reference(for_ref, &ref_fc, &ref_rs, &ref_code);
   CHECK(ref_ok, "real_corpus: reference front end compiles");

   const char *why = NULL;
   const bool cls_ok = compile_classic(ctx, for_classic, &cls_fc, &cls_rs, &why);
   CHECK(cls_ok, "real_corpus: classic front end compiles");
   if (!cls_ok && why)
      fprintf(stderr, "  classic: %s\n", why);

   if (ref_ok && cls_ok) {
      struct normal_eval ref_eval;
      memset(&ref_eval, 0, sizeof(ref_eval));
      ref_eval.consts = &ref_fc.Base.Program.Constants;
      for (unsigned ch = 0; ch < 4; ch++)
         ref_eval.inputs[0][ch] = 0.6f + (float)ch * 0.1f;
      CHECK(eval_normal_program(&ref_eval, &ref_fc.Base), "real_corpus: reference program evaluates");
      if (ref_eval.error)
         fprintf(stderr, "  reference eval: %s\n", ref_eval.error);

      int opt = 0;
      rc_pair_translate(&cls_fc.Base, &opt);
      const unsigned pre_schedule_count = count_pairs(&cls_fc.Base);

      r300_classic_schedule(&cls_fc.Base, &opt);
      const unsigned post_schedule_count = count_pairs(&cls_fc.Base);

      CHECK(!cls_fc.Base.Error, "real_corpus: schedule raises no error");
      CHECK(post_schedule_count < pre_schedule_count,
           "real_corpus: the independent XYZ/W stores merge into fewer pairs than translate produced");

      const char *reject = NULL;
      CHECK(r300_classic_validate_schedule(&cls_fc.Base, &reject),
           "real_corpus: merged classic schedule passes the legality oracle");
      if (reject)
         fprintf(stderr, "  legality: %s\n", reject);

      struct r300_pair_eval cls_eval;
      memset(&cls_eval, 0, sizeof(cls_eval));
      cls_eval.consts = &cls_fc.Base.Program.Constants;
      for (unsigned ch = 0; ch < 4; ch++)
         cls_eval.inputs[0][ch] = 0.6f + (float)ch * 0.1f;
      CHECK(r300_pair_eval_program(&cls_eval, &cls_fc.Base), "real_corpus: merged classic schedule evaluates");
      if (cls_eval.error)
         fprintf(stderr, "  classic eval: %s\n", cls_eval.error);

      for (unsigned ch = 0; ch < 4; ch++) {
         const float d = fabsf(ref_eval.outputs[cls_fc.OutputColor[0] & 7][ch] -
                               cls_eval.outputs[0][ch]);
         CHECK(d <= 1e-4f, "real_corpus: merged-and-scheduled classic output matches the nir_to_rc reference");
         if (d > 1e-4f)
            fprintf(stderr, "  channel %u: reference %g classic %g\n", ch,
                   ref_eval.outputs[cls_fc.OutputColor[0] & 7][ch], cls_eval.outputs[0][ch]);
      }
   }

   if (ref_ok) {
      rc_destroy(&ref_fc.Base);
      rc_destroy_regalloc_state(&ref_rs);
   }
   if (cls_ok) {
      rc_destroy(&cls_fc.Base);
      rc_destroy_regalloc_state(&cls_rs);
   }
   ralloc_free(ctx);
}

/* rgb = dot3(in0.xyz, const.xyz) broadcast; a = in0.w * 0.5.  The dot3 writes
 * only xyz, so classify_instruction leaves needalpha clear (radeon_pair_translate.c)
 * and pair translate emits an RGB-only DP3; the alpha store becomes an
 * independent Alpha-only pair, and r300_classic_schedule merges the two.  This
 * is the real-front-end occurrence of the RGB dot-product + independent alpha
 * writer merge, chained to the nir_to_rc reference the same way
 * test_real_corpus_merge_matches_nir_to_rc chains its fract/scale shader. */
static nir_shader *
build_rgb_dot3_alpha_independent(void)
{
   nir_builder b = fs_builder("pairvalue_dp3_indep");
   nir_variable *in = add_varying(&b);
   nir_variable *out = add_color_output(&b);
   nir_def *v = nir_load_var(&b, in);
   nir_def *c = nir_imm_vec4(&b, 0.5f, 0.25f, 0.75f, 0.0f);
   nir_def *d = nir_fdot(&b, nir_trim_vector(&b, v, 3), nir_trim_vector(&b, c, 3));
   nir_def *a = nir_fmul_imm(&b, nir_channel(&b, v, 3), 0.5f);
   nir_def *unused = nir_imm_float(&b, 0.0f);

   nir_store_var(&b, out, nir_vec4(&b, d, d, d, unused), 0x7);
   nir_store_var(&b, out, nir_vec4(&b, unused, unused, unused, a), 0x8);
   return b.shader;
}

static void
test_real_corpus_dp3_merge_matches_nir_to_rc(void)
{
   void *ctx = ralloc_context(NULL);
   nir_shader *for_ref = build_rgb_dot3_alpha_independent();
   nir_shader *for_classic = build_rgb_dot3_alpha_independent();

   struct r300_fragment_program_compiler ref_fc, cls_fc;
   struct rc_regalloc_state ref_rs, cls_rs;
   struct r300_fragment_shader_code ref_code;
   memset(&ref_code, 0, sizeof(ref_code));

   const bool ref_ok = compile_reference(for_ref, &ref_fc, &ref_rs, &ref_code);
   CHECK(ref_ok, "dp3_corpus: reference front end compiles");

   const char *why = NULL;
   const bool cls_ok = compile_classic(ctx, for_classic, &cls_fc, &cls_rs, &why);
   CHECK(cls_ok, "dp3_corpus: classic front end compiles");
   if (!cls_ok && why)
      fprintf(stderr, "  classic: %s\n", why);

   if (ref_ok && cls_ok) {
      struct normal_eval ref_eval;
      memset(&ref_eval, 0, sizeof(ref_eval));
      ref_eval.consts = &ref_fc.Base.Program.Constants;
      for (unsigned ch = 0; ch < 4; ch++)
         ref_eval.inputs[0][ch] = 0.6f + (float)ch * 0.1f;
      CHECK(eval_normal_program(&ref_eval, &ref_fc.Base), "dp3_corpus: reference program evaluates");
      if (ref_eval.error)
         fprintf(stderr, "  reference eval: %s\n", ref_eval.error);

      int opt = 0;
      rc_pair_translate(&cls_fc.Base, &opt);
      const unsigned pre_schedule_count = count_pairs(&cls_fc.Base);

      r300_classic_schedule(&cls_fc.Base, &opt);
      const unsigned post_schedule_count = count_pairs(&cls_fc.Base);

      CHECK(!cls_fc.Base.Error, "dp3_corpus: schedule raises no error");
      CHECK(post_schedule_count < pre_schedule_count,
           "dp3_corpus: the RGB-only DP3 and the independent alpha store merge into fewer pairs");

      const char *reject = NULL;
      CHECK(r300_classic_validate_schedule(&cls_fc.Base, &reject),
           "dp3_corpus: merged classic schedule passes the legality oracle");
      if (reject)
         fprintf(stderr, "  legality: %s\n", reject);

      struct r300_pair_eval cls_eval;
      memset(&cls_eval, 0, sizeof(cls_eval));
      cls_eval.consts = &cls_fc.Base.Program.Constants;
      for (unsigned ch = 0; ch < 4; ch++)
         cls_eval.inputs[0][ch] = 0.6f + (float)ch * 0.1f;
      CHECK(r300_pair_eval_program(&cls_eval, &cls_fc.Base), "dp3_corpus: merged classic schedule evaluates");
      if (cls_eval.error)
         fprintf(stderr, "  classic eval: %s\n", cls_eval.error);

      for (unsigned ch = 0; ch < 4; ch++) {
         const float d = fabsf(ref_eval.outputs[cls_fc.OutputColor[0] & 7][ch] -
                               cls_eval.outputs[0][ch]);
         CHECK(d <= 1e-4f, "dp3_corpus: merged-and-scheduled classic output matches the nir_to_rc reference");
         if (d > 1e-4f)
            fprintf(stderr, "  channel %u: reference %g classic %g\n", ch,
                   ref_eval.outputs[cls_fc.OutputColor[0] & 7][ch], cls_eval.outputs[0][ch]);
      }
   }

   if (ref_ok) {
      rc_destroy(&ref_fc.Base);
      rc_destroy_regalloc_state(&ref_rs);
   }
   if (cls_ok) {
      rc_destroy(&cls_fc.Base);
      rc_destroy_regalloc_state(&cls_rs);
   }
   ralloc_free(ctx);
}

/* A full RGB.DP3 + Alpha.DP3 pair reading the same two source registers, the
 * shape radeon_pair_translate.c emits for a dot3 that also writes W: the Alpha
 * lane runs in R300_ALU_OUTA_DP4 DP mode, broadcasting the RGB pipe's
 * three-term dot rather than computing an independent one.  The classic front
 * end materializes a dot3-to-vec4 as a single-channel DP3 into a temp followed
 * by a MAX replicate instead of this fused pairing, so the fused shape is
 * hand-built, the same reason r300_classic_validate_schedule_test.c's
 * fill_alpha_dp_valid hand-builds it.  This drives the DP3 arm of
 * check_alpha_reads_rgb_dot (matching opcodes and shared operands accepted)
 * and eval_pair_program's Alpha-lane dot broadcast, both untouched by the
 * DP4-only coverage. */
static void
test_dp3_full_pair_broadcast(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   const unsigned c0 = add_const(&fc, 2.0f, 3.0f, 4.0f, 0.0f);

   struct rc_pair_instruction dp3;
   memset(&dp3, 0, sizeof(dp3));
   dp3.RGB.Opcode = RC_OPCODE_DP3;
   dp3.RGB.WriteMask = RC_MASK_XYZ;
   dp3.RGB.DestIndex = 7;
   dp3.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c0};
   dp3.RGB.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   dp3.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   dp3.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_XYZW};
   dp3.Alpha.Opcode = RC_OPCODE_DP3;
   dp3.Alpha.WriteMask = RC_MASK_W;
   dp3.Alpha.DestIndex = 7;
   dp3.Alpha.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c0};
   dp3.Alpha.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   dp3.Alpha.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   dp3.Alpha.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_WWWW};

   append_pair(&fc.Base, &fc.Base.Program.Instructions, &dp3);

   int opt = 0;
   r300_classic_schedule(&fc.Base, &opt);

   CHECK(!fc.Base.Error, "dp3_bcast: schedule raises no error");
   CHECK(count_pairs(&fc.Base) == 1,
        "dp3_bcast: the full DP3 pair stays a single pair (no half-full lane to merge)");

   bool has_alpha_dp3 = false;
   for (const struct rc_instruction *i = fc.Base.Program.Instructions.Next;
        i != &fc.Base.Program.Instructions; i = i->Next)
      if (i->Type == RC_INSTRUCTION_PAIR && i->U.P.Alpha.Opcode == RC_OPCODE_DP3)
         has_alpha_dp3 = true;
   CHECK(has_alpha_dp3, "dp3_bcast: the scheduled pair still carries Alpha.DP3");

   const char *reject = NULL;
   CHECK(r300_classic_validate_schedule(&fc.Base, &reject),
        "dp3_bcast: check_alpha_reads_rgb_dot accepts the matching RGB.DP3/Alpha.DP3 pair");
   if (reject)
      fprintf(stderr, "  legality: %s\n", reject);

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.inputs[0][0] = 1.0f;
   e.inputs[0][1] = 1.0f;
   e.inputs[0][2] = 1.0f;

   CHECK(r300_pair_eval_program(&e, &fc.Base), "dp3_bcast: DP3 broadcast pair evaluates");
   if (e.error)
      fprintf(stderr, "  eval: %s\n", e.error);

   /* dp3(c0.xyz, in0.xyz) = 2+3+4 = 9; RGB writes it to xyz, Alpha.DP3
    * broadcasts the same dot to w. */
   CHECK(nearly_equal(e.temps[7][0], 9.0f) && nearly_equal(e.temps[7][1], 9.0f) &&
        nearly_equal(e.temps[7][2], 9.0f),
        "dp3_bcast: RGB lane writes the three-term dot to xyz");
   CHECK(nearly_equal(e.temps[7][3], 9.0f),
        "dp3_bcast: Alpha lane broadcasts the RGB dot to w rather than computing its own");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* RS48x source-read profile calibration
 *
 * The profile earns trust the standard way: known-good inputs are the
 * retained RS485M silicon lanes (sign-flip mov discriminator, MAD product
 * read, double-truncation chain), which the RS48X_NEG_PREDECESSOR profile
 * must reproduce bit-for-bit; the known-bad control is the IDENTITY
 * profile, which must diverge on exactly the negative-read lanes and agree
 * on the exact ones. */

static uint32_t
f32_bits_of(float v)
{
   return r300_f32_to_bits(v);
}

/* One RGB-only mov (MAX of a source with itself, the final_rewrite form) of
 * input 0, with optional NEG on the argument. */
static void
append_input_mov(struct r300_fragment_program_compiler *fc,
                 struct rc_instruction **tail, unsigned dest_temp,
                 unsigned negate)
{
   struct rc_pair_instruction mov;
   memset(&mov, 0, sizeof(mov));
   mov.RGB.Opcode = RC_OPCODE_MAX;
   mov.RGB.WriteMask = RC_MASK_XYZ;
   mov.RGB.DestIndex = dest_temp;
   mov.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   mov.RGB.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XYZW, .Negate = negate};
   mov.RGB.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XYZW, .Negate = negate};
   mov.Alpha.Opcode = RC_OPCODE_NOP;
   *tail = append_pair(&fc->Base, *tail, &mov);
}

/* The sign-flip discriminator lanes on the input file.  Stored -1 reads as
 * -pred24(1) = -0.99999237 (FP32 0xBF7FFF80); NEG of stored +1 exports -1
 * exactly; NEG of stored -1 gives +pred24(1); stored -0 canonicalizes to
 * +0.  The identity profile returns the stored values unchanged. */
static void
test_source_read_signflip_lanes(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   struct rc_instruction *tail = &fc.Base.Program.Instructions;
   append_input_mov(&fc, &tail, 1, 0); /* temp1 = in0        */
   append_input_mov(&fc, &tail, 2, 1); /* temp2 = -in0       */

   const float pred_one = r300_bits_to_f32(0x3F7FFF80u);

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   e.inputs[0][0] = -1.0f;
   e.inputs[0][1] = 1.0f;
   e.inputs[0][2] = -0.0f;

   CHECK(r300_pair_eval_program(&e, &fc.Base), "src_read: signflip stream evaluates");
   CHECK(f32_bits_of(e.temps[1][0]) == 0xBF7FFF80u,
        "src_read: stored -1 reads as -pred24(1), one FP24 ULP toward zero");
   CHECK(f32_bits_of(e.temps[1][1]) == f32_bits_of(1.0f),
        "src_read: stored +1 reads exactly");
   CHECK(f32_bits_of(e.temps[1][2]) == 0,
        "src_read: stored -0 canonicalizes to +0");
   CHECK(f32_bits_of(e.temps[2][0]) == f32_bits_of(pred_one),
        "src_read: NEG of stored -1 gives +pred24(1), truncation precedes the modifier");
   CHECK(f32_bits_of(e.temps[2][1]) == f32_bits_of(-1.0f),
        "src_read: NEG of stored +1 exports -1 exactly, the proven-safe carrier");

   struct r300_pair_eval ident;
   memset(&ident, 0, sizeof(ident));
   ident.consts = &fc.Base.Program.Constants;
   ident.profile = r300_pair_eval_profile_identity();
   ident.inputs[0][0] = -1.0f;
   ident.inputs[0][1] = 1.0f;
   ident.inputs[0][2] = -0.0f;

   CHECK(r300_pair_eval_program(&ident, &fc.Base), "src_read: identity control evaluates");
   CHECK(f32_bits_of(ident.temps[1][0]) == f32_bits_of(-1.0f),
        "src_read: identity control keeps stored -1, diverging from the silicon lane");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* Temporary-file read of a negative product.  The chain writes -64 exactly
 * (NEG modifier on the stored +8 input times the swizzle-encoded operand
 * chain), then a mov reads the negative temporary: the retained MAD lane
 * value is -63.99902 (FP32 0xC27FFF80), one predecessor step on 64. */
static void
test_source_read_temp_product_lane(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   /* temp1 = (-in0) * in0 + 0 = -64 for in0 = 8: both reads see the stored
    * positive 8 (exact), the NEG modifier creates the negative product at
    * the destination, so the write itself is exact. */
   struct rc_pair_instruction mad;
   memset(&mad, 0, sizeof(mad));
   mad.RGB.Opcode = RC_OPCODE_MAD;
   mad.RGB.WriteMask = RC_MASK_XYZ;
   mad.RGB.DestIndex = 1;
   mad.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   mad.RGB.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XYZW, .Negate = 1};
   mad.RGB.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   mad.RGB.Arg[2] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_0000};
   mad.Alpha.Opcode = RC_OPCODE_NOP;

   struct rc_pair_instruction mov;
   memset(&mov, 0, sizeof(mov));
   mov.RGB.Opcode = RC_OPCODE_MAX;
   mov.RGB.WriteMask = RC_MASK_XYZ;
   mov.RGB.DestIndex = 2;
   mov.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_TEMPORARY, .Index = 1};
   mov.RGB.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   mov.RGB.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   mov.Alpha.Opcode = RC_OPCODE_NOP;

   struct rc_instruction *tail =
      append_pair(&fc.Base, &fc.Base.Program.Instructions, &mad);
   append_pair(&fc.Base, tail, &mov);

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   e.inputs[0][0] = 8.0f;

   CHECK(r300_pair_eval_program(&e, &fc.Base), "src_read: product chain evaluates");
   CHECK(f32_bits_of(e.temps[1][0]) == f32_bits_of(-64.0f),
        "src_read: the negative product writes -64 exactly");
   CHECK(f32_bits_of(e.temps[2][0]) == 0xC27FFF80u,
        "src_read: the temp read of -64 delivers -63.99902, the retained MAD lane value");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* Two negative reads across two instructions: temp1 = -0.5 (exact write via
 * NEG on the stored +0.5 input); temp2 = temp1 * 0.5 + 0 reads the negative
 * temp once (-pred24(0.5) * 0.5 = -0.24999809, written exactly); the final
 * mad reads the negative temp2 once more and adds 0.5, delivering the
 * retained double-truncation value 0.2500038 (FP32 0x3E800080).  The HALF
 * and ZERO operands ride swizzle constants, so exactly two register reads
 * are negative. */
static void
test_source_read_double_truncation_chain(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   struct rc_instruction *tail = &fc.Base.Program.Instructions;
   append_input_mov(&fc, &tail, 1, 1); /* temp1 = -in0 = -0.5, exact */

   struct rc_pair_instruction scale;
   memset(&scale, 0, sizeof(scale));
   scale.RGB.Opcode = RC_OPCODE_MAD;
   scale.RGB.WriteMask = RC_MASK_XYZ;
   scale.RGB.DestIndex = 2;
   scale.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_TEMPORARY, .Index = 1};
   scale.RGB.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   scale.RGB.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_HHHH};
   scale.RGB.Arg[2] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_0000};
   scale.Alpha.Opcode = RC_OPCODE_NOP;

   struct rc_pair_instruction add_half;
   memset(&add_half, 0, sizeof(add_half));
   add_half.RGB.Opcode = RC_OPCODE_MAD;
   add_half.RGB.WriteMask = RC_MASK_XYZ;
   add_half.RGB.DestIndex = 3;
   add_half.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_TEMPORARY, .Index = 2};
   add_half.RGB.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   add_half.RGB.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_1111};
   add_half.RGB.Arg[2] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_HHHH};
   add_half.Alpha.Opcode = RC_OPCODE_NOP;

   tail = append_pair(&fc.Base, tail, &scale);
   append_pair(&fc.Base, tail, &add_half);

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   e.inputs[0][0] = 0.5f;

   CHECK(r300_pair_eval_program(&e, &fc.Base), "src_read: double-truncation chain evaluates");
   CHECK(f32_bits_of(e.temps[1][0]) == f32_bits_of(-0.5f),
        "src_read: NEG on the stored +0.5 writes -0.5 exactly");
   CHECK(f32_bits_of(e.temps[2][0]) == 0xBE7FFF80u,
        "src_read: first negative read scales to a stored -0.24999809");
   CHECK(f32_bits_of(e.temps[3][0]) == 0x3E800080u,
        "src_read: second negative read plus 0.5 delivers 0.2500038, the retained chain value");

   struct r300_pair_eval ident;
   memset(&ident, 0, sizeof(ident));
   ident.consts = &fc.Base.Program.Constants;
   ident.profile = r300_pair_eval_profile_identity();
   ident.inputs[0][0] = 0.5f;

   CHECK(r300_pair_eval_program(&ident, &fc.Base), "src_read: identity chain evaluates");
   CHECK(f32_bits_of(ident.temps[3][0]) == f32_bits_of(0.25f),
        "src_read: identity control delivers the ideal 0.25");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

/* Semantic-model boundary behavior of r300_us_source_read.h, independent of
 * any pair program: identity passthrough, the predecessor across binade
 * boundaries, the min-normal flush, zero canonicalization, max finite, and
 * the off-lattice/NaN/Inf quantization choices.  These pin the software
 * model; the silicon boundary sweep is a separate discriminator lane. */
static void
test_source_read_model_boundaries(void)
{
   const enum r300_source_read_model rs = R300_SOURCE_READ_RS48X_NEG_PREDECESSOR;
   const enum r300_source_read_model id = R300_SOURCE_READ_IDENTITY;

   /* IDENTITY is a bitwise passthrough, including off-lattice and tiny
    * values the storage stage would quantize. */
   const uint32_t off_lattice = 0xBF800001u; /* -(1 + 2^-23), low bits set */
   CHECK(f32_bits_of(r300_us_source_read_f32(r300_bits_to_f32(off_lattice), id)) ==
            off_lattice,
         "model: IDENTITY returns an off-lattice stored value unchanged");
   CHECK(f32_bits_of(r300_us_source_read_f32(-0.0f, id)) == 0x80000000u,
         "model: IDENTITY returns negative zero unchanged");

   /* Storage conversion is the separate stage that lands on the lattice. */
   CHECK(f32_bits_of(r300_fp24_store_quantize_f32(r300_bits_to_f32(off_lattice))) ==
            0xBF800000u,
         "model: store-quantize truncates the low seven mantissa bits");

   /* Predecessor of 1.0 crosses the binade: all-ones mantissa of 2^-1. */
   CHECK(f32_bits_of(r300_us_source_read_f32(-1.0f, rs)) == 0xBF7FFF80u,
         "model: pred(1.0) borrows into the lower binade");
   /* Chain across several powers of two: pred(2^k) = (2 - 2^-16) * 2^(k-1). */
   CHECK(f32_bits_of(r300_us_source_read_f32(-2.0f, rs)) == 0xBFFFFF80u,
         "model: pred(2.0) is the all-ones value below 2");
   CHECK(f32_bits_of(r300_us_source_read_f32(-64.0f, rs)) == 0xC27FFF80u,
         "model: pred(64.0) matches the retained temp-product lane");

   /* Min normal steps to zero (FP24 has no subnormals); below min normal
    * flushes; both stay positive zero on a negative input. */
   const float min_normal = r300_bits_to_f32(R300_FP24_MIN_NORMAL_F32_BITS);
   CHECK(f32_bits_of(r300_us_source_read_f32(-min_normal, rs)) == 0,
         "model: negative min normal reads positive zero");
   CHECK(f32_bits_of(r300_us_source_read_f32(-min_normal * 0.5f, rs)) == 0,
         "model: below min normal flushes to positive zero");
   CHECK(f32_bits_of(r300_us_source_read_f32(-0.0f, rs)) == 0,
         "model: negative zero canonicalizes to positive zero");
   CHECK(f32_bits_of(r300_us_source_read_f32(0.0f, rs)) == 0,
         "model: positive zero is exact");

   /* The generic FP24 storage model retains its upper exponent bin.  The
    * R2VB identity route applies a narrower measured ceiling in its own
    * admission predicate, so these checks stay independent of that route.
    */
   CHECK(r300_fp24_quantize_bits(R300_FP24_MAX_FINITE_F32_BITS) ==
            R300_FP24_MAX_FINITE_F32_BITS,
         "model: generic FP24 quantizer retains the upper exponent bin");
   CHECK(r300_fp24_quantize_bits(0x60800000u) ==
            R300_FP24_MAX_FINITE_F32_BITS,
         "model: generic FP24 quantizer saturates above the upper bin");

   /* Max finite: positive passes; negative steps one lattice ULP. */
   const float max_finite = r300_bits_to_f32(R300_FP24_MAX_FINITE_F32_BITS);
   CHECK(f32_bits_of(r300_us_source_read_f32(max_finite, rs)) ==
            R300_FP24_MAX_FINITE_F32_BITS,
         "model: positive max finite is exact");
   CHECK(f32_bits_of(r300_us_source_read_f32(-max_finite, rs)) ==
            (0x80000000u | (R300_FP24_MAX_FINITE_F32_BITS - 0x80u)),
         "model: negative max finite steps one FP24 ULP toward zero");

   /* Off-lattice negative under RS48x: quantize first (RTZ), then the
    * predecessor -- one step total, not two. */
   CHECK(f32_bits_of(r300_us_source_read_f32(r300_bits_to_f32(off_lattice), rs)) ==
            0xBF7FFF80u,
         "model: off-lattice negative quantizes then steps once");

   /* NaN/Inf saturate to max finite in the quantizer -- a model choice. */
   CHECK(f32_bits_of(r300_us_source_read_f32(r300_bits_to_f32(0x7F800000u), rs)) ==
            R300_FP24_MAX_FINITE_F32_BITS,
         "model: +Inf saturates to max finite");
   CHECK(f32_bits_of(r300_us_source_read_f32(r300_bits_to_f32(0xFFC00000u), rs)) ==
            (0x80000000u | (R300_FP24_MAX_FINITE_F32_BITS - 0x80u)),
         "model: negative NaN saturates then steps like max finite");
}

/* Exhaustive sweep of every positive normal FP24 lattice magnitude in its
 * FP32-expanded encoding: exponent bytes 0x42 (min normal 2^-61) through
 * 0xC0 (the generic max-finite binade; the measured R2VB identity route
 * ends at 0xBF), mantissa steps of 0x80 (127 binades x 65536
 * significands).  Proves mechanically that storage quantization is
 * idempotent on the generic lattice, the predecessor is strictly smaller
 * and borrows across every power-of-two binade boundary, pred(min normal)
 * is zero, the source-read model is identity on positive magnitudes and
 * exactly one predecessor step on negative magnitudes, NEG after the
 * read recovers the exact negative, and IDENTITY preserves every bit
 * pattern.  FTZ, saturation, and NaN/Inf handling stay labeled model
 * choices pinned by the boundary test above. */
static void
test_source_read_lattice_exhaustive(void)
{
   const enum r300_source_read_model rs =
      R300_SOURCE_READ_RS48X_NEG_PREDECESSOR;
   unsigned long checked = 0;
   uint32_t bad = 0;

   for (uint32_t exponent_byte = 0x42; exponent_byte <= 0xC0 && !bad;
        exponent_byte++) {
      for (uint32_t mantissa = 0; mantissa <= 0x7FFF80u; mantissa += 0x80u) {
         const uint32_t magnitude = (exponent_byte << 23) | mantissa;
         const uint32_t pred = r300_fp24_pred_magnitude_bits(magnitude);

         /* Quantize idempotence on the lattice value. */
         if (r300_fp24_quantize_bits(magnitude) != magnitude) {
            bad = magnitude; break;
         }
         /* Predecessor: strictly smaller, on the lattice, with the binade
          * borrow at mantissa zero and pred(min normal) == 0. */
         if (magnitude == R300_FP24_MIN_NORMAL_F32_BITS) {
            if (pred != 0) { bad = magnitude; break; }
         } else {
            const uint32_t expect = mantissa == 0
               ? (((exponent_byte - 1) << 23) | 0x7FFF80u)
               : magnitude - 0x80u;
            if (pred != expect || pred >= magnitude ||
                r300_fp24_quantize_bits(pred) != pred) {
               bad = magnitude; break;
            }
         }
         /* Source read: +m passes through; -m steps one predecessor with
          * sign kept (or to +0 from min normal); NEG of the +m read is the
          * exact negative; IDENTITY is bit-preserving on the negative. */
         const float pos = r300_bits_to_f32(magnitude);
         const float neg = r300_bits_to_f32(0x80000000u | magnitude);
         if (f32_bits_of(r300_us_source_read_f32(pos, rs)) != magnitude) {
            bad = magnitude; break;
         }
         const uint32_t neg_expect = pred ? (0x80000000u | pred) : 0;
         if (f32_bits_of(r300_us_source_read_f32(neg, rs)) != neg_expect) {
            bad = magnitude; break;
         }
         if (f32_bits_of(-r300_us_source_read_f32(pos, rs)) !=
             (0x80000000u | magnitude)) {
            bad = magnitude; break;
         }
         if (f32_bits_of(r300_us_source_read_f32(
                neg, R300_SOURCE_READ_IDENTITY)) !=
             (0x80000000u | magnitude)) {
            bad = magnitude; break;
         }
         checked++;
      }
   }
   CHECK(bad == 0 && checked == 127ul * 65536ul,
         "lattice exhaustive: all positive normal FP24 magnitudes hold "
         "quantize/pred/source-read/NEG/IDENTITY invariants");
   if (bad)
      fprintf(stderr, "lattice exhaustive: first failing magnitude "
                      "0x%08X after %lu checks\n", bad, checked);
}

/* Calibrate the extracted evaluator surface: the serializer is
 * deterministic (two serializations hash identically), the constant-list
 * digest tracks content, and an unmodeled class delivering a negative
 * value returns the indeterminate verdict instead of evaluating
 * identity -- while the same program under an all-identity profile
 * evaluates normally. */
static void
test_pair_eval_profile_and_schedule_artifact(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   const unsigned c0 = add_const(&fc, -2.0f, 3.0f, 4.0f, 0.0f);

   struct rc_pair_instruction mad;
   memset(&mad, 0, sizeof(mad));
   mad.RGB.Opcode = RC_OPCODE_MAD;
   mad.RGB.WriteMask = RC_MASK_XYZ;
   mad.RGB.DestIndex = 1;
   mad.RGB.Src[0] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_CONSTANT, .Index = c0};
   mad.RGB.Src[1] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   mad.RGB.Src[2] = (struct rc_pair_instruction_source){.Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   mad.RGB.Arg[0] = (struct rc_pair_instruction_arg){.Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   mad.RGB.Arg[1] = (struct rc_pair_instruction_arg){.Source = 1, .Swizzle = RC_SWIZZLE_XYZW};
   mad.RGB.Arg[2] = (struct rc_pair_instruction_arg){.Source = 2, .Swizzle = RC_SWIZZLE_XYZW};
   mad.Alpha.Opcode = RC_OPCODE_NOP;
   append_pair(&fc.Base, &fc.Base.Program.Instructions, &mad);

   const struct r300_pair_eval_profile ident =
      r300_pair_eval_profile_identity();
   const struct r300_pair_eval_profile rs48x =
      r300_pair_eval_profile_rs48x_measured();

   /* Deterministic serialization: repeated hashes agree, and the profile
    * is part of the artifact identity. */
   const uint64_t h1 = r300_pair_schedule_semantic_hash(&fc.Base, &ident);
   const uint64_t h2 = r300_pair_schedule_semantic_hash(&fc.Base, &ident);
   const uint64_t h3 = r300_pair_schedule_semantic_hash(&fc.Base, &rs48x);
   CHECK(h1 != 0 && h1 == h2, "artifact: semantic hash is deterministic");
   CHECK(h1 != h3, "artifact: the read-model profile changes the identity");

   char *schedule_json = NULL;
   size_t schedule_json_length = 0;
   FILE *schedule_stream =
      open_memstream(&schedule_json, &schedule_json_length);
   CHECK(schedule_stream != NULL, "artifact: schedule serializer opens memory stream");
   if (schedule_stream) {
      r300_pair_schedule_serialize(schedule_stream, &fc.Base, &ident);
      fclose(schedule_stream);
      CHECK(schedule_json_length > 0 &&
            strstr(schedule_json, "\"schema\":2") != NULL &&
            strstr(schedule_json, "\"omod\":") != NULL &&
            strstr(schedule_json, "\"write_alu_result\":") != NULL &&
            strstr(schedule_json, "\"source_slots\":") != NULL,
            "artifact: schedule JSON declares schema 2 and semantic fields");
      free(schedule_json);
   }

   /* Every pair-level and lane-level field that reaches the emitter belongs
    * to the schedule identity.  Each mutation is isolated so a serializer
    * that accidentally omits one field cannot pass through an unrelated
    * field's digest change. */
   struct rc_pair_instruction *serialized_pair =
      &fc.Base.Program.Instructions.Next->U.P;
   serialized_pair->RGB.Omod = RC_OMOD_MUL_2;
   CHECK(r300_pair_schedule_semantic_hash(&fc.Base, &ident) != h1,
         "artifact: RGB Omod changes the semantic hash");
   serialized_pair->RGB.Omod = RC_OMOD_MUL_1;
   serialized_pair->RGB.DepthWriteMask = 1;
   CHECK(r300_pair_schedule_semantic_hash(&fc.Base, &ident) != h1,
         "artifact: RGB depth write mask changes the semantic hash");
   serialized_pair->RGB.DepthWriteMask = 0;
   serialized_pair->Alpha.Omod = RC_OMOD_MUL_4;
   CHECK(r300_pair_schedule_semantic_hash(&fc.Base, &ident) != h1,
         "artifact: Alpha Omod changes the semantic hash");
   serialized_pair->Alpha.Omod = RC_OMOD_MUL_1;
   serialized_pair->Alpha.DepthWriteMask = 1;
   CHECK(r300_pair_schedule_semantic_hash(&fc.Base, &ident) != h1,
         "artifact: Alpha depth write mask changes the semantic hash");
   serialized_pair->Alpha.DepthWriteMask = 0;
   serialized_pair->WriteALUResult = RC_ALURESULT_X;
   CHECK(r300_pair_schedule_semantic_hash(&fc.Base, &ident) != h1,
         "artifact: ALU-result write changes the semantic hash");
   serialized_pair->WriteALUResult = RC_ALURESULT_NONE;
   serialized_pair->ALUResultCompare = RC_COMPARE_FUNC_GREATER;
   CHECK(r300_pair_schedule_semantic_hash(&fc.Base, &ident) != h1,
         "artifact: ALU-result compare changes the semantic hash");
   serialized_pair->ALUResultCompare = RC_COMPARE_FUNC_NEVER;
   serialized_pair->Nop = 1;
   CHECK(r300_pair_schedule_semantic_hash(&fc.Base, &ident) != h1,
         "artifact: pair Nop changes the semantic hash");
   serialized_pair->Nop = 0;
   serialized_pair->SemWait = 1;
   CHECK(r300_pair_schedule_semantic_hash(&fc.Base, &ident) != h1,
         "artifact: pair semaphore wait changes the semantic hash");
   serialized_pair->SemWait = 0;

   /* Constant-list digest tracks content. */
   const uint64_t k1 = r300_pair_constant_list_hash(&fc.Base.Program.Constants);
   add_const(&fc, 9.0f, 0.0f, 0.0f, 0.0f);
   const uint64_t k2 = r300_pair_constant_list_hash(&fc.Base.Program.Constants);
   CHECK(k1 != k2, "artifact: constant-list hash tracks content");

   struct rc_constant_list typed_constants;
   rc_constants_init(&typed_constants);
   struct rc_constant typed_constant = {
      .Type = RC_CONSTANT_EXTERNAL,
      .UseMask = RC_MASK_X,
      .u.External = 7,
   };
   rc_constants_add(&typed_constants, &typed_constant);
   const uint64_t external_hash =
      r300_pair_constant_list_hash(&typed_constants);
   typed_constants.Constants[0].u.External = 8;
   CHECK(r300_pair_constant_list_hash(&typed_constants) != external_hash,
         "artifact: external constant payload changes the hash");
   typed_constants.Constants[0].u.External = 7;
   typed_constants.Constants[0].UseMask = RC_MASK_Y;
   CHECK(r300_pair_constant_list_hash(&typed_constants) != external_hash,
         "artifact: constant use mask changes the hash");
   typed_constants.Constants[0].Type = RC_CONSTANT_STATE;
   typed_constants.Constants[0].UseMask = RC_MASK_XYZW;
   typed_constants.Constants[0].u.State[0] = 1;
   typed_constants.Constants[0].u.State[1] = 2;
   const uint64_t state_hash =
      r300_pair_constant_list_hash(&typed_constants);
   typed_constants.Constants[0].u.State[1] = 3;
   CHECK(r300_pair_constant_list_hash(&typed_constants) != state_hash,
         "artifact: state constant payload changes the hash");
   typed_constants.Constants[0].u.State[1] = 2;
   typed_constants.Constants[0].UseMask = RC_MASK_X;
   CHECK(r300_pair_constant_list_hash(&typed_constants) != state_hash,
         "artifact: state constant use mask changes the hash");
   rc_constants_destroy(&typed_constants);

   /* The measured profile refuses the negative constant read; the identity
    * profile evaluates the same program. */
   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.inputs[0][0] = 1.0f;
   e.inputs[1][0] = 0.5f;
   e.profile = rs48x;
   CHECK(!r300_pair_eval_program(&e, &fc.Base) && e.error != NULL,
         "artifact: unmodeled negative constant read is indeterminate");

   struct r300_pair_eval ident_eval;
   memset(&ident_eval, 0, sizeof(ident_eval));
   ident_eval.consts = &fc.Base.Program.Constants;
   ident_eval.inputs[0][0] = 1.0f;
   ident_eval.inputs[1][0] = 0.5f;
   ident_eval.profile = ident;
   CHECK(r300_pair_eval_program(&ident_eval, &fc.Base),
         "artifact: identity profile evaluates the same program");
   CHECK(nearly_equal(ident_eval.temps[1][0], -1.5f),
         "artifact: identity evaluation delivers -2*1+0.5");

   /* DP3 consumes xyz and leaves W outside the read contract; DP4 consumes
    * the natural W component as its fourth dot-product term. */
   serialized_pair->RGB.Arg[0].Swizzle = RC_SWIZZLE_XYZW;
   fc.Base.Program.Constants.Constants[c0].u.Immediate[0] = 2.0f;
   fc.Base.Program.Constants.Constants[c0].u.Immediate[3] = -2.0f;
   serialized_pair->RGB.Opcode = RC_OPCODE_DP3;
   struct r300_pair_eval dp3_selected_channel;
   memset(&dp3_selected_channel, 0, sizeof(dp3_selected_channel));
   dp3_selected_channel.consts = &fc.Base.Program.Constants;
   dp3_selected_channel.inputs[0][0] = 1.0f;
   dp3_selected_channel.inputs[0][1] = 1.0f;
   dp3_selected_channel.inputs[0][2] = 1.0f;
   dp3_selected_channel.profile = rs48x;
   CHECK(r300_pair_eval_program(&dp3_selected_channel, &fc.Base),
         "artifact: DP3 accepts an unmodeled negative W outside its read");
   serialized_pair->RGB.Opcode = RC_OPCODE_DP4;
   struct r300_pair_eval dp4_selected_channel;
   memset(&dp4_selected_channel, 0, sizeof(dp4_selected_channel));
   dp4_selected_channel.consts = &fc.Base.Program.Constants;
   dp4_selected_channel.inputs[0][0] = 1.0f;
   dp4_selected_channel.inputs[0][1] = 1.0f;
   dp4_selected_channel.inputs[0][2] = 1.0f;
   dp4_selected_channel.profile = rs48x;
   CHECK(!r300_pair_eval_program(&dp4_selected_channel, &fc.Base) &&
         dp4_selected_channel.error != NULL,
         "artifact: DP4 refuses an unmodeled negative W it consumes");
   serialized_pair->RGB.Opcode = RC_OPCODE_MAD;
   fc.Base.Program.Constants.Constants[c0].u.Immediate[0] = -2.0f;
   fc.Base.Program.Constants.Constants[c0].u.Immediate[3] = 0.0f;

   /* The unmodeled verdict inspects only channels consumed by the swizzle.
    * The constant's negative X remains outside a yyyy read, so a profile that
    * scans the whole fetched register fails this known-good control. */
   serialized_pair->RGB.Arg[0].Swizzle = RC_SWIZZLE_YYYY;
   struct r300_pair_eval selected_channel_eval;
   memset(&selected_channel_eval, 0, sizeof(selected_channel_eval));
   selected_channel_eval.consts = &fc.Base.Program.Constants;
   selected_channel_eval.inputs[0][0] = 1.0f;
   selected_channel_eval.inputs[1][0] = 0.5f;
   selected_channel_eval.profile = rs48x;
   CHECK(r300_pair_eval_program(&selected_channel_eval, &fc.Base),
         "artifact: unmodeled negative in an unselected channel is accepted");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

static void
test_pair_eval_unmodeled_constant_contract(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   const unsigned negative = add_const(&fc, -2.0f, -2.0f, -2.0f, -2.0f);
   const unsigned positive = add_const(&fc, 2.0f, 2.0f, 2.0f, 2.0f);
   struct rc_pair_instruction pair;
   memset(&pair, 0, sizeof(pair));
   pair.RGB.Opcode = RC_OPCODE_MAX;
   pair.RGB.WriteMask = RC_MASK_XYZ;
   pair.RGB.DestIndex = 1;
   pair.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_CONSTANT, .Index = negative};
   pair.RGB.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XYZW};
   pair.RGB.Src[1] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_NONE};
   pair.RGB.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 1, .Swizzle = RC_SWIZZLE_0000};
   pair.Alpha.Opcode = RC_OPCODE_NOP;
   append_pair(&fc.Base, &fc.Base.Program.Instructions, &pair);

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   CHECK(!r300_pair_eval_program(&e, &fc.Base) && e.error != NULL,
         "constant-read: negative RGB immediate is indeterminate");

   struct rc_pair_instruction *scheduled_pair =
      &fc.Base.Program.Instructions.Next->U.P;
   scheduled_pair->RGB.Src[0].Index = positive;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   CHECK(r300_pair_eval_program(&e, &fc.Base) &&
            nearly_equal(e.temps[1][0], 2.0f),
         "constant-read: positive RGB immediate remains evaluable");

   scheduled_pair->RGB.Opcode = RC_OPCODE_NOP;
   scheduled_pair->Alpha.Opcode = RC_OPCODE_MAX;
   scheduled_pair->Alpha.WriteMask = RC_MASK_W;
   scheduled_pair->Alpha.DestIndex = 2;
   scheduled_pair->Alpha.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_CONSTANT, .Index = negative};
   scheduled_pair->Alpha.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   scheduled_pair->Alpha.Src[1] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_NONE};
   scheduled_pair->Alpha.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 1, .Swizzle = RC_SWIZZLE_0000};
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   CHECK(!r300_pair_eval_program(&e, &fc.Base) && e.error != NULL,
         "constant-read: negative Alpha immediate is indeterminate");

   scheduled_pair->Alpha.Src[0].Index = positive;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   CHECK(r300_pair_eval_program(&e, &fc.Base) &&
            nearly_equal(e.temps[2][3], 2.0f),
         "constant-read: positive Alpha immediate remains evaluable");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

static void
test_pair_eval_alpha_port_contract(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   struct rc_pair_instruction alpha_write;
   memset(&alpha_write, 0, sizeof(alpha_write));
   alpha_write.RGB.Opcode = RC_OPCODE_NOP;
   alpha_write.Alpha.Opcode = RC_OPCODE_MAX;
   alpha_write.Alpha.WriteMask = RC_MASK_W;
   alpha_write.Alpha.DestIndex = 1;
   alpha_write.Alpha.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   alpha_write.Alpha.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   alpha_write.Alpha.Src[1] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_NONE};
   alpha_write.Alpha.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 1, .Swizzle = RC_SWIZZLE_0000};

   struct rc_pair_instruction alpha_read;
   memset(&alpha_read, 0, sizeof(alpha_read));
   alpha_read.RGB.Opcode = RC_OPCODE_NOP;
   alpha_read.Alpha.Opcode = RC_OPCODE_MAX;
   alpha_read.Alpha.WriteMask = RC_MASK_W;
   alpha_read.Alpha.DestIndex = 2;
   alpha_read.Alpha.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_TEMPORARY, .Index = 1};
   alpha_read.Alpha.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   alpha_read.Alpha.Src[1] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_NONE};
   alpha_read.Alpha.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 1, .Swizzle = RC_SWIZZLE_0000};

   struct rc_instruction *tail =
      append_pair(&fc.Base, &fc.Base.Program.Instructions, &alpha_write);
   append_pair(&fc.Base, tail, &alpha_read);
   struct rc_pair_instruction *writer =
      &fc.Base.Program.Instructions.Next->U.P;

   struct r300_pair_eval e;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.inputs[0][3] = -1.0f;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   CHECK(!r300_pair_eval_program(&e, &fc.Base) && e.error != NULL,
         "alpha-read: negative input-port value is indeterminate");

   writer->Alpha.Opcode = RC_OPCODE_MIN;
   writer->Alpha.Arg[0].Negate = 1;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.inputs[0][3] = 1.0f;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   CHECK(!r300_pair_eval_program(&e, &fc.Base) && e.error != NULL,
         "alpha-read: negative temporary-port value is indeterminate");

   writer->Alpha.Opcode = RC_OPCODE_MAX;
   writer->Alpha.Arg[0].Negate = 0;
   memset(&e, 0, sizeof(e));
   e.consts = &fc.Base.Program.Constants;
   e.inputs[0][3] = 1.0f;
   e.profile = r300_pair_eval_profile_rs48x_measured();
   CHECK(r300_pair_eval_program(&e, &fc.Base) &&
            nearly_equal(e.temps[2][3], 1.0f),
         "alpha-read: nonnegative Alpha-port values remain evaluable");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

static void
test_pair_eval_resolved_source_bank_contract(void)
{
   const struct r300_pair_eval_profile measured =
      r300_pair_eval_profile_rs48x_measured();

   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   struct rc_pair_instruction alpha_reads_rgb;
   memset(&alpha_reads_rgb, 0, sizeof(alpha_reads_rgb));
   alpha_reads_rgb.RGB.Opcode = RC_OPCODE_NOP;
   alpha_reads_rgb.Alpha.Opcode = RC_OPCODE_MIN;
   alpha_reads_rgb.Alpha.WriteMask = RC_MASK_W;
   alpha_reads_rgb.Alpha.DestIndex = 1;
   alpha_reads_rgb.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   alpha_reads_rgb.Alpha.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XXXX};
   alpha_reads_rgb.Alpha.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 1, .Swizzle = RC_SWIZZLE_0000};
   append_pair(&fc.Base, &fc.Base.Program.Instructions, &alpha_reads_rgb);

   struct r300_pair_eval alpha_eval;
   memset(&alpha_eval, 0, sizeof(alpha_eval));
   alpha_eval.consts = &fc.Base.Program.Constants;
   alpha_eval.inputs[0][0] = -1.0f;
   alpha_eval.profile = measured;
   const float expected_alpha = r300_us_source_read_f32(
      -1.0f, R300_SOURCE_READ_RS48X_NEG_PREDECESSOR);
   CHECK(r300_pair_eval_program(&alpha_eval, &fc.Base) &&
            f32_bits_of(alpha_eval.temps[1][3]) == f32_bits_of(expected_alpha),
         "cross-port: Alpha lane reads RGB bank with the RGB model");

   char *alpha_json = NULL;
   size_t alpha_json_length = 0;
   FILE *alpha_stream = open_memstream(&alpha_json, &alpha_json_length);
   CHECK(alpha_stream != NULL, "cross-port: Alpha serializer opens memory stream");
   if (alpha_stream) {
      r300_pair_schedule_serialize(alpha_stream, &fc.Base, &measured);
      fclose(alpha_stream);
      CHECK(serialized_source_model_is(
               alpha_json, "x", "rs48x-negative-predecessor"),
            "cross-port: Alpha serializer records the resolved RGB model");
      free(alpha_json);
   }

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);

   fs_compiler_init(&fc, &rs);

   struct rc_pair_instruction rgb_reads_alpha;
   memset(&rgb_reads_alpha, 0, sizeof(rgb_reads_alpha));
   rgb_reads_alpha.RGB.Opcode = RC_OPCODE_MIN;
   rgb_reads_alpha.RGB.WriteMask = RC_MASK_XYZ;
   rgb_reads_alpha.RGB.DestIndex = 1;
   rgb_reads_alpha.Alpha.Opcode = RC_OPCODE_NOP;
   rgb_reads_alpha.Alpha.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   rgb_reads_alpha.RGB.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_WWWW};
   rgb_reads_alpha.RGB.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 1, .Swizzle = RC_SWIZZLE_0000};
   append_pair(&fc.Base, &fc.Base.Program.Instructions, &rgb_reads_alpha);

   struct r300_pair_eval rgb_eval;
   memset(&rgb_eval, 0, sizeof(rgb_eval));
   rgb_eval.consts = &fc.Base.Program.Constants;
   rgb_eval.inputs[0][3] = -1.0f;
   rgb_eval.profile = measured;
   CHECK(!r300_pair_eval_program(&rgb_eval, &fc.Base) && rgb_eval.error != NULL,
         "cross-port: RGB lane reading Alpha bank stays fail-closed");

   char *rgb_json = NULL;
   size_t rgb_json_length = 0;
   FILE *rgb_stream = open_memstream(&rgb_json, &rgb_json_length);
   CHECK(rgb_stream != NULL, "cross-port: RGB serializer opens memory stream");
   if (rgb_stream) {
      r300_pair_schedule_serialize(rgb_stream, &fc.Base, &measured);
      fclose(rgb_stream);
      CHECK(serialized_source_model_is(rgb_json, "www", "unmodeled"),
            "cross-port: RGB serializer records the resolved Alpha model");
      free(rgb_json);
   }

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

static void
test_pair_eval_presub_source_bank_contract(void)
{
   const struct r300_pair_eval_profile measured =
      r300_pair_eval_profile_rs48x_measured();

   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   struct rc_pair_instruction alpha_reads_rgb_presub;
   memset(&alpha_reads_rgb_presub, 0, sizeof(alpha_reads_rgb_presub));
   alpha_reads_rgb_presub.RGB.Opcode = RC_OPCODE_NOP;
   alpha_reads_rgb_presub.Alpha.Opcode = RC_OPCODE_MAX;
   alpha_reads_rgb_presub.Alpha.WriteMask = RC_MASK_W;
   alpha_reads_rgb_presub.Alpha.DestIndex = 1;
   alpha_reads_rgb_presub.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   alpha_reads_rgb_presub.Alpha.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   alpha_reads_rgb_presub.RGB.Src[RC_PAIR_PRESUB_SRC] =
      (struct rc_pair_instruction_source){
         .Used = 1, .File = RC_FILE_PRESUB, .Index = RC_PRESUB_BIAS};
   alpha_reads_rgb_presub.Alpha.Arg[0] =
      (struct rc_pair_instruction_arg){
         .Source = RC_PAIR_PRESUB_SRC, .Swizzle = RC_SWIZZLE_XXXX};
   alpha_reads_rgb_presub.Alpha.Arg[1] =
      (struct rc_pair_instruction_arg){
         .Source = 1, .Swizzle = RC_SWIZZLE_0000};
   append_pair(&fc.Base, &fc.Base.Program.Instructions,
               &alpha_reads_rgb_presub);

   struct r300_pair_eval alpha_presub_eval;
   memset(&alpha_presub_eval, 0, sizeof(alpha_presub_eval));
   alpha_presub_eval.consts = &fc.Base.Program.Constants;
   alpha_presub_eval.inputs[0][0] = -1.0f;
   alpha_presub_eval.inputs[1][0] = 1.0f;
   alpha_presub_eval.profile = measured;
   const float expected_presub =
      1.0f - 2.0f * r300_us_source_read_f32(
                         -1.0f, R300_SOURCE_READ_RS48X_NEG_PREDECESSOR);
   CHECK(r300_pair_eval_program(&alpha_presub_eval, &fc.Base) &&
            f32_bits_of(alpha_presub_eval.temps[1][3]) ==
               f32_bits_of(expected_presub),
         "presub cross-port: Alpha lane resolves RGB presub sources");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);

   fs_compiler_init(&fc, &rs);

   struct rc_pair_instruction rgb_reads_alpha_presub;
   memset(&rgb_reads_alpha_presub, 0, sizeof(rgb_reads_alpha_presub));
   rgb_reads_alpha_presub.RGB.Opcode = RC_OPCODE_MAX;
   rgb_reads_alpha_presub.RGB.WriteMask = RC_MASK_XYZ;
   rgb_reads_alpha_presub.RGB.DestIndex = 1;
   rgb_reads_alpha_presub.Alpha.Opcode = RC_OPCODE_NOP;
   rgb_reads_alpha_presub.Alpha.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   rgb_reads_alpha_presub.Alpha.Src[1] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   rgb_reads_alpha_presub.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 2};
   rgb_reads_alpha_presub.RGB.Src[1] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 3};
   rgb_reads_alpha_presub.Alpha.Src[RC_PAIR_PRESUB_SRC] =
      (struct rc_pair_instruction_source){
         .Used = 1, .File = RC_FILE_PRESUB, .Index = RC_PRESUB_ADD};
   rgb_reads_alpha_presub.RGB.Arg[0] =
      (struct rc_pair_instruction_arg){
         .Source = RC_PAIR_PRESUB_SRC, .Swizzle = RC_SWIZZLE_WWWW};
   rgb_reads_alpha_presub.RGB.Arg[1] =
      (struct rc_pair_instruction_arg){
         .Source = 1, .Swizzle = RC_SWIZZLE_0000};
   append_pair(&fc.Base, &fc.Base.Program.Instructions,
               &rgb_reads_alpha_presub);

   struct r300_pair_eval rgb_presub_eval;
   memset(&rgb_presub_eval, 0, sizeof(rgb_presub_eval));
   rgb_presub_eval.consts = &fc.Base.Program.Constants;
   rgb_presub_eval.inputs[0][3] = -1.0f;
   rgb_presub_eval.inputs[1][3] = 0.0f;
   rgb_presub_eval.inputs[2][3] = 1.0f;
   rgb_presub_eval.inputs[3][3] = 1.0f;
   rgb_presub_eval.profile = measured;
   CHECK(!r300_pair_eval_program(&rgb_presub_eval, &fc.Base) &&
            rgb_presub_eval.error != NULL,
         "presub cross-port: RGB lane classifies Alpha presub sources");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

static void
test_pair_eval_presubtract_contract(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   struct rc_pair_instruction presub;
   memset(&presub, 0, sizeof(presub));
   presub.RGB.Opcode = RC_OPCODE_MAD;
   presub.RGB.WriteMask = RC_MASK_XYZ;
   presub.RGB.DestIndex = 1;
   presub.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   presub.RGB.Src[1] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   presub.RGB.Src[RC_PAIR_PRESUB_SRC] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_PRESUB, .Index = RC_PRESUB_ADD};
   presub.RGB.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = RC_PAIR_PRESUB_SRC, .Swizzle = RC_SWIZZLE_XYZW};
   presub.RGB.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_1111};
   presub.RGB.Arg[2] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_0000};
   presub.Alpha.Opcode = RC_OPCODE_NOP;
   append_pair(&fc.Base, &fc.Base.Program.Instructions, &presub);

   const struct {
      rc_presubtract_op opcode;
      float expected;
   } cases[] = {
      {RC_PRESUB_BIAS, 0.5f},
      {RC_PRESUB_SUB, 0.5f},
      {RC_PRESUB_ADD, 1.0f},
      {RC_PRESUB_INV, 0.75f},
   };
   const struct r300_pair_eval_profile identity =
      r300_pair_eval_profile_identity();
   struct rc_pair_instruction *pair =
      &fc.Base.Program.Instructions.Next->U.P;
   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      pair->RGB.Src[RC_PAIR_PRESUB_SRC].Index = cases[i].opcode;
      struct r300_pair_eval e;
      memset(&e, 0, sizeof(e));
      e.consts = &fc.Base.Program.Constants;
      e.inputs[0][0] = 0.25f;
      e.inputs[1][0] = 0.75f;
      e.profile = identity;
      CHECK(r300_pair_eval_program(&e, &fc.Base),
            "artifact: presubtract opcode evaluates");
      CHECK(nearly_equal(e.temps[1][0], cases[i].expected),
            "artifact: presubtract opcode produces its defined value");
   }

   /* The RS48x profile models input reads, then fails closed when the
    * resulting presubtract value is negative and presubtract delivery is
    * unmodeled. */
   pair->RGB.Src[RC_PAIR_PRESUB_SRC].Index = RC_PRESUB_ADD;
   struct r300_pair_eval unmodeled_presub;
   memset(&unmodeled_presub, 0, sizeof(unmodeled_presub));
   unmodeled_presub.consts = &fc.Base.Program.Constants;
   unmodeled_presub.inputs[0][0] = -2.0f;
   unmodeled_presub.inputs[1][0] = 0.0f;
   unmodeled_presub.profile = r300_pair_eval_profile_rs48x_measured();
   CHECK(!r300_pair_eval_program(&unmodeled_presub, &fc.Base) &&
         unmodeled_presub.error != NULL,
         "artifact: negative unmodeled presubtract read is indeterminate");

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);
}

static void
test_pair_eval_cmp_cnd_contract(void)
{
   struct r300_fragment_program_compiler fc;
   struct rc_regalloc_state rs;
   fs_compiler_init(&fc, &rs);

   /* Add constants: c.x = 1/8 (0.125f), c.y = 7/8 (0.875f) */
   const unsigned c_idx = add_const(&fc, 0.125f, 0.875f, 0.0f, 0.0f);

   /* 1. Direct hand-built paired instruction test with distinct values:
    * Arg0 = 1/8, Arg1 = 7/8, Arg2 = cond.
    * Paired instruction convention (r300_reg.h L1884-1885):
    * CMP: if Arg2 < 0 return Arg1 (7/8), else return Arg0 (1/8).
    * CND: if Arg2 > 0.5 return Arg0 (1/8), else return Arg1 (7/8).
    */
   struct rc_pair_instruction pair;
   memset(&pair, 0, sizeof(pair));
   pair.RGB.Opcode = RC_OPCODE_CMP;
   pair.RGB.DestIndex = 0;
   pair.RGB.WriteMask = RC_MASK_X;
   pair.RGB.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_CONSTANT, .Index = c_idx};
   pair.RGB.Src[1] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 0};
   pair.RGB.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XXXX}; /* 1/8 */
   pair.RGB.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_YYYY}; /* 7/8 */
   pair.RGB.Arg[2] = (struct rc_pair_instruction_arg){
      .Source = 1, .Swizzle = RC_SWIZZLE_XXXX}; /* cond */

   pair.Alpha.Opcode = RC_OPCODE_CND;
   pair.Alpha.DestIndex = 0;
   pair.Alpha.WriteMask = RC_MASK_W;
   pair.Alpha.Src[0] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_CONSTANT, .Index = c_idx};
   pair.Alpha.Src[1] = (struct rc_pair_instruction_source){
      .Used = 1, .File = RC_FILE_INPUT, .Index = 1};
   pair.Alpha.Arg[0] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_XXXX}; /* 1/8 (true if > 0.5) */
   pair.Alpha.Arg[1] = (struct rc_pair_instruction_arg){
      .Source = 0, .Swizzle = RC_SWIZZLE_YYYY}; /* 7/8 (false if <= 0.5) */
   pair.Alpha.Arg[2] = (struct rc_pair_instruction_arg){
      .Source = 1, .Swizzle = RC_SWIZZLE_WWWW}; /* cond */

   append_pair(&fc.Base, &fc.Base.Program.Instructions, &pair);

   const struct r300_pair_eval_profile identity = r300_pair_eval_profile_identity();

   /* Case 1: cond_cmp = -0.25 (< 0 -> 7/8); cond_cnd = 0.25 (<= 0.5 -> 7/8) */
   {
      struct r300_pair_eval e;
      memset(&e, 0, sizeof(e));
      e.consts = &fc.Base.Program.Constants;
      e.inputs[0][0] = -0.25f;
      e.inputs[1][3] = 0.25f;
      e.profile = identity;
      CHECK(r300_pair_eval_program(&e, &fc.Base), "cmp/cnd evaluates case 1");
      CHECK(nearly_equal(e.temps[0][0], 0.875f), "cmp (-0.25 < 0) produces Arg1 (7/8)");
      CHECK(nearly_equal(e.temps[0][3], 0.875f), "cnd (0.25 <= 0.5) produces Arg1 (7/8)");
   }

   /* Case 2: cond_cmp = 0.25 (>= 0 -> 1/8); cond_cnd = 0.75 (> 0.5 -> 1/8) */
   {
      struct r300_pair_eval e;
      memset(&e, 0, sizeof(e));
      e.consts = &fc.Base.Program.Constants;
      e.inputs[0][0] = 0.25f;
      e.inputs[1][3] = 0.75f;
      e.profile = identity;
      CHECK(r300_pair_eval_program(&e, &fc.Base), "cmp/cnd evaluates case 2");
      CHECK(nearly_equal(e.temps[0][0], 0.125f), "cmp (0.25 >= 0) produces Arg0 (1/8)");
      CHECK(nearly_equal(e.temps[0][3], 0.125f), "cnd (0.75 > 0.5) produces Arg0 (1/8)");
   }

   /* Case 3: Boundary values: cond_cmp = 0.0 (>= 0 -> 1/8); cond_cnd = 0.5 (<= 0.5 -> 7/8) */
   {
      struct r300_pair_eval e;
      memset(&e, 0, sizeof(e));
      e.consts = &fc.Base.Program.Constants;
      e.inputs[0][0] = 0.0f;
      e.inputs[1][3] = 0.5f;
      e.profile = identity;
      CHECK(r300_pair_eval_program(&e, &fc.Base), "cmp/cnd evaluates boundaries");
      CHECK(nearly_equal(e.temps[0][0], 0.125f), "cmp (0.0 >= 0) produces Arg0 (1/8)");
      CHECK(nearly_equal(e.temps[0][3], 0.875f), "cnd (0.5 <= 0.5) produces Arg1 (7/8)");
   }

   rc_destroy(&fc.Base);
   rc_destroy_regalloc_state(&rs);

   /* 2. End-to-end test: RC normal instructions -> rc_pair_translate -> r300_pair_eval_program.
    * Proves compiler final_rewrite swap of CMP Arg0/Arg2 matches our pair evaluator convention.
    */
   struct r300_fragment_program_compiler fc2;
   struct rc_regalloc_state rs2;
   fs_compiler_init(&fc2, &rs2);
   const unsigned c_idx2 = add_const(&fc2, 0.125f, 0.875f, 0.0f, 0.0f);

   /* In normal RC IR:
    * CMP: dst = src0 < 0.0 ? src1 : src2
    * So src0 = cond, src1 = 7/8 (c.y), src2 = 1/8 (c.x).
    */
   struct rc_instruction *inst_cmp =
      rc_insert_new_instruction(&fc2.Base, &fc2.Base.Program.Instructions);
   inst_cmp->U.I.Opcode = RC_OPCODE_CMP;
   inst_cmp->U.I.DstReg.File = RC_FILE_TEMPORARY;
   inst_cmp->U.I.DstReg.Index = 0;
   inst_cmp->U.I.DstReg.WriteMask = RC_MASK_XYZ;
   inst_cmp->U.I.SrcReg[0].File = RC_FILE_INPUT;
   inst_cmp->U.I.SrcReg[0].Index = 0;
   inst_cmp->U.I.SrcReg[0].Swizzle = RC_SWIZZLE_XXXX;
   inst_cmp->U.I.SrcReg[1].File = RC_FILE_CONSTANT;
   inst_cmp->U.I.SrcReg[1].Index = c_idx2;
   inst_cmp->U.I.SrcReg[1].Swizzle = RC_SWIZZLE_YYYY; /* 7/8 */
   inst_cmp->U.I.SrcReg[2].File = RC_FILE_CONSTANT;
   inst_cmp->U.I.SrcReg[2].Index = c_idx2;
   inst_cmp->U.I.SrcReg[2].Swizzle = RC_SWIZZLE_XXXX; /* 1/8 */

   /* CND: dst = src2 > 0.5 ? src0 : src1
    * So src2 = cond, src0 = 1/8 (c.x), src1 = 7/8 (c.y).
    */
   struct rc_instruction *inst_cnd =
      rc_insert_new_instruction(&fc2.Base, inst_cmp);
   inst_cnd->U.I.Opcode = RC_OPCODE_CND;
   inst_cnd->U.I.DstReg.File = RC_FILE_TEMPORARY;
   inst_cnd->U.I.DstReg.Index = 0;
   inst_cnd->U.I.DstReg.WriteMask = RC_MASK_W;
   inst_cnd->U.I.SrcReg[0].File = RC_FILE_CONSTANT;
   inst_cnd->U.I.SrcReg[0].Index = c_idx2;
   inst_cnd->U.I.SrcReg[0].Swizzle = RC_SWIZZLE_XXXX; /* 1/8 */
   inst_cnd->U.I.SrcReg[1].File = RC_FILE_CONSTANT;
   inst_cnd->U.I.SrcReg[1].Index = c_idx2;
   inst_cnd->U.I.SrcReg[1].Swizzle = RC_SWIZZLE_YYYY; /* 7/8 */
   inst_cnd->U.I.SrcReg[2].File = RC_FILE_INPUT;
   inst_cnd->U.I.SrcReg[2].Index = 1;
   inst_cnd->U.I.SrcReg[2].Swizzle = RC_SWIZZLE_WWWW; /* cond */

   int opt2 = 0;
   rc_pair_translate(&fc2.Base, &opt2);
   CHECK(!fc2.Base.Error, "e2e: rc_pair_translate succeeds for normal CMP and CND");

   /* Evaluate case 1 on the translated pair program: */
   {
      struct r300_pair_eval e;
      memset(&e, 0, sizeof(e));
      e.consts = &fc2.Base.Program.Constants;
      e.inputs[0][0] = -0.25f;
      e.inputs[1][3] = 0.25f;
      e.profile = identity;
      CHECK(r300_pair_eval_program(&e, &fc2.Base), "e2e: pair eval on translated program case 1");
      CHECK(nearly_equal(e.temps[0][0], 0.875f), "e2e: translated CMP (-0.25 < 0) produces 7/8");
      CHECK(nearly_equal(e.temps[0][3], 0.875f), "e2e: translated CND (0.25 <= 0.5) produces 7/8");
   }

   /* Evaluate case 2 on the translated pair program: */
   {
      struct r300_pair_eval e;
      memset(&e, 0, sizeof(e));
      e.consts = &fc2.Base.Program.Constants;
      e.inputs[0][0] = 0.25f;
      e.inputs[1][3] = 0.75f;
      e.profile = identity;
      CHECK(r300_pair_eval_program(&e, &fc2.Base), "e2e: pair eval on translated program case 2");
      CHECK(nearly_equal(e.temps[0][0], 0.125f), "e2e: translated CMP (0.25 >= 0) produces 1/8");
      CHECK(nearly_equal(e.temps[0][3], 0.125f), "e2e: translated CND (0.75 > 0.5) produces 1/8");
   }

   rc_destroy(&fc2.Base);
   rc_destroy_regalloc_state(&rs2);
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();

   test_merge_combines_independent_temp_writes();
   test_merge_combines_disjoint_output_writers();
   test_merge_combines_dp3_output_writers();
   test_merge_refuses_mixed_output_and_temp();
   test_compaction_merges_within_budget();
   test_reorder_prioritizes_critical_path();
   test_real_corpus_merge_matches_nir_to_rc();
   test_real_corpus_dp3_merge_matches_nir_to_rc();
   test_dp3_full_pair_broadcast();
   test_source_read_signflip_lanes();
   test_source_read_temp_product_lane();
   test_source_read_double_truncation_chain();
   test_source_read_model_boundaries();
   test_source_read_lattice_exhaustive();
   test_serialized_source_model_exact_match();
   test_pair_eval_profile_and_schedule_artifact();
   test_pair_eval_unmodeled_constant_contract();
   test_pair_eval_alpha_port_contract();
   test_pair_eval_resolved_source_bank_contract();
   test_pair_eval_presub_source_bank_contract();
   test_pair_eval_presubtract_contract();
   test_pair_eval_cmp_cnd_contract();

   glsl_type_singleton_decref();
   if (failures) {
      fprintf(stderr, "r300_classic_pair_value_test: %d failures\n", failures);
      return 1;
   }
   printf("r300_classic_pair_value_test: all checks passed\n");
   return 0;
}
