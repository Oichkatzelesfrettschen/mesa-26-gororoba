/*
 * SPDX-License-Identifier: MIT
 *
 * NIR-to-RC regression harness for r300 vertex shaders.
 *
 * The translator is shared by g3dvl shaders and the state-tracker path.  These
 * cases pin down four emission paths:
 *
 * 1. Unsupported intrinsics must fail deterministically through Base.Error
 *    instead of printing and continuing with an uninitialized SSA temp.
 * 2. NIR loop continue constructs must be lowered before nir_to_rc emission,
 *    because the RC emitter walks only the loop body list.
 * 3. The special ALU lowering paths must keep emitting the RC opcode/srcmod
 *    patterns that the r300 RC backend expects.
 * 4. Known: ntr_emit_if() and ntr_emit_loop() stop after nested child-list
 *    errors, and r300_translate_vertex_shader() checks compiler.Base.Error
 *    before missing-position classification.  Symbol discovery uses
 *    (rg --fixed-strings "ntr_emit_if" src/amd/r300/compiler/nir_to_rc.c),
 *    (rg --fixed-strings "ntr_emit_loop" src/amd/r300/compiler/nir_to_rc.c),
 *    and (rg --fixed-strings "r300_translate_vertex_shader"
 *    src/gallium/drivers/r300/r300_vs.c).
 *
 * The cube case runs the backend texture lowering on constant operands, folds
 * the result, and compares the level a 3x3 cube face selects from its 4x4
 * allocation with the level of an unpadded 3x3 face.
 */

#include <math.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nir.h"
#include "nir_builder.h"
#include "nir_control_flow.h"

#include "nir_to_rc.h"
#include "r300_screen.h"
#include "amd/r300/common/r300_shader_semantics.h"
#include "r300_vs.h"
#include "radeon_compiler.h"
#include "radeon_regalloc.h"

static unsigned g_failures;

#define CHECK(cond, name)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   - %s\n", (name));                                      \
      } else {                                                                 \
         printf("  FAIL - %s\n", (name));                                      \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

struct nir_to_rc_vs_test_compiler {
   struct r300_vertex_program_compiler compiler;
   struct rc_regalloc_state regalloc;
   struct r300_vertex_shader_code code;
   struct r300_screen screen;
};

static void
nir_to_rc_vs_test_init(struct nir_to_rc_vs_test_compiler *tc)
{
   memset(tc, 0, sizeof(*tc));

   rc_init_regalloc_state(&tc->regalloc, RC_VERTEX_PROGRAM);
   rc_init(&tc->compiler.Base, &tc->regalloc);

   tc->compiler.code = &tc->code.code;
   tc->compiler.UserData = &tc->code;
   tc->compiler.Base.type = RC_VERTEX_PROGRAM;
   tc->compiler.Base.is_r400 = false;
   tc->compiler.Base.is_r500 = false;
   tc->compiler.Base.has_half_swizzles = true;
   tc->compiler.Base.has_presub = true;
   tc->compiler.Base.has_omod = true;
   tc->compiler.Base.max_temp_regs = 32;
   tc->compiler.Base.max_constants = 256;
   tc->compiler.Base.max_alu_insts = 1024;

   r300_shader_semantics_reset(&tc->code.outputs);
}

static void
nir_to_rc_vs_test_destroy(struct nir_to_rc_vs_test_compiler *tc)
{
   rc_destroy(&tc->compiler.Base);
   rc_destroy_regalloc_state(&tc->regalloc);
}

static nir_builder
vs_builder(const char *name)
{
   static const nir_shader_compiler_options options;
   return nir_builder_init_simple_shader(MESA_SHADER_VERTEX, &options, "%s",
                                         name);
}

static nir_variable *
vs_position_output(nir_builder *b)
{
   nir_variable *pos =
      nir_variable_create(b->shader, nir_var_shader_out, glsl_vec4_type(),
                          "gl_Position");
   pos->data.location = VARYING_SLOT_POS;
   return pos;
}

static void
store_vs_position(nir_builder *b, nir_variable *pos, nir_def *x)
{
   nir_store_var(b, pos,
                 nir_vec4(b, x, nir_imm_float(b, 0.0f),
                          nir_imm_float(b, 0.0f), nir_imm_float(b, 1.0f)),
                 0xf);
}

static nir_shader *
build_vs_with_fsub(void)
{
   nir_builder b = vs_builder("vs_fsub");
   nir_variable *in =
      nir_variable_create(b.shader, nir_var_shader_in, glsl_vec4_type(), "in0");
   nir_variable *pos = vs_position_output(&b);
   in->data.location = VERT_ATTRIB_GENERIC0;

   nir_def *loaded = nir_load_var(&b, in);
   nir_def *x = nir_channel(&b, loaded, 0);
   nir_def *y = nir_channel(&b, loaded, 1);
   nir_def *diff = nir_fsub(&b, x, y);
   nir_store_var(&b, pos,
                 nir_vec4(&b, diff, nir_imm_float(&b, 0.0f),
                          nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f)),
                 0xf);
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static nir_shader *
build_vs_with_fcsel_gt(void)
{
   nir_builder b = vs_builder("vs_fcsel_gt");
   nir_variable *in =
      nir_variable_create(b.shader, nir_var_shader_in, glsl_vec4_type(), "in0");
   nir_variable *pos = vs_position_output(&b);
   in->data.location = VERT_ATTRIB_GENERIC0;

   nir_def *loaded = nir_load_var(&b, in);
   nir_def *x = nir_channel(&b, loaded, 0);
   nir_def *y = nir_channel(&b, loaded, 1);
   nir_def *z = nir_channel(&b, loaded, 2);
   nir_def *selected = nir_build_alu3(&b, nir_op_fcsel_gt, x, y, z);
   nir_store_var(&b, pos,
                 nir_vec4(&b, selected, nir_imm_float(&b, 0.0f),
                          nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f)),
                 0xf);
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static nir_shader *
build_vs_with_unsupported_intrinsic(void)
{
   nir_builder b = vs_builder("vs_load_vertex_id");
   nir_variable *pos = vs_position_output(&b);
   nir_def *x = nir_i2f32(&b, nir_load_vertex_id(&b));
   store_vs_position(&b, pos, x);
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static nir_shader *
build_vs_with_unsupported_intrinsic_in_if(bool error_in_else)
{
   nir_builder b = vs_builder("vs_nested_if_load_vertex_id");
   nir_variable *in =
      nir_variable_create(b.shader, nir_var_shader_in, glsl_vec4_type(), "in0");
   nir_variable *pos = vs_position_output(&b);
   in->data.location = VERT_ATTRIB_GENERIC0;

   nir_def *condition =
      nir_flt_imm(&b, nir_channel(&b, nir_load_var(&b, in), 0), 0.5f);
   nir_def *zero = nir_imm_float(&b, 0.0f);
   nir_if *if_stmt = nir_push_if(&b, condition);
   if (error_in_else) {
      store_vs_position(&b, pos, zero);
   } else {
      nir_def *x = nir_i2f32(&b, nir_load_vertex_id(&b));
      store_vs_position(&b, pos, x);
   }
   nir_push_else(&b, if_stmt);
   if (error_in_else) {
      nir_def *x = nir_i2f32(&b, nir_load_vertex_id(&b));
      store_vs_position(&b, pos, x);
   } else {
      store_vs_position(&b, pos, zero);
   }
   nir_pop_if(&b, if_stmt);

   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static nir_shader *
build_vs_with_unsupported_intrinsic_in_loop(void)
{
   nir_builder b = vs_builder("vs_nested_loop_load_vertex_id");
   nir_variable *pos = vs_position_output(&b);

   nir_loop *loop = nir_push_loop(&b);
   nir_def *x = nir_i2f32(&b, nir_load_vertex_id(&b));
   store_vs_position(&b, pos, x);
   nir_jump(&b, nir_jump_break);
   nir_pop_loop(&b, loop);

   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static nir_shader *
build_vs_with_narrow_iand(unsigned bit_size, unsigned mask)
{
   nir_builder b = vs_builder("vs_narrow_iand");
   nir_variable *in =
      nir_variable_create(b.shader, nir_var_shader_in, glsl_vec4_type(), "in0");
   nir_variable *pos = vs_position_output(&b);
   in->data.location = VERT_ATTRIB_GENERIC0;

   nir_def *loaded = nir_load_var(&b, in);
   nir_def *integer = nir_f2u32(&b, nir_channel(&b, loaded, 0));
   nir_def *narrow = bit_size == 8 ? nir_u2u8(&b, integer)
                                    : nir_u2u16(&b, integer);
   nir_def *masked = nir_iand_imm(&b, narrow, mask);
   nir_def *x = nir_u2f32(&b, masked);
   nir_store_var(&b, pos,
                 nir_vec4(&b, x, nir_imm_float(&b, 0.0f),
                          nir_imm_float(&b, 0.0f), nir_imm_float(&b, 1.0f)),
                 0xf);
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static nir_shader *
build_vs_with_continue_construct(void)
{
   nir_builder b = vs_builder("vs_continue_construct");
   nir_variable *pos = vs_position_output(&b);
   nir_store_var(&b, pos,
                 nir_vec4(&b, nir_imm_float(&b, 0.0f),
                          nir_imm_float(&b, 0.0f), nir_imm_float(&b, 0.0f),
                          nir_imm_float(&b, 1.0f)),
                 0xf);

   nir_loop *loop = nir_push_loop(&b);
   nir_jump(&b, nir_jump_break);
   nir_loop_add_continue_construct(loop);
   nir_push_continue(&b, loop);
   nir_pop_loop(&b, loop);

   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
   return b.shader;
}

static void
check_scalar_swizzle(struct rc_src_register src, unsigned chan, const char *name)
{
   CHECK(GET_SWZ(src.Swizzle, 0) == chan &&
            GET_SWZ(src.Swizzle, 1) == chan &&
            GET_SWZ(src.Swizzle, 2) == chan &&
            GET_SWZ(src.Swizzle, 3) == chan,
         name);
}

static struct rc_instruction *
find_first_opcode(struct radeon_compiler *compiler, rc_opcode opcode)
{
   for (struct rc_instruction *inst = compiler->Program.Instructions.Next;
        inst != &compiler->Program.Instructions; inst = inst->Next) {
      if (inst->Type == RC_INSTRUCTION_NORMAL && inst->U.I.Opcode == opcode)
         return inst;
   }

   return NULL;
}

static unsigned
count_opcode(struct radeon_compiler *compiler, rc_opcode opcode)
{
   unsigned count = 0;
   for (struct rc_instruction *inst = compiler->Program.Instructions.Next;
        inst != &compiler->Program.Instructions; inst = inst->Next) {
      if (inst->Type == RC_INSTRUCTION_NORMAL && inst->U.I.Opcode == opcode)
         count++;
   }
   return count;
}

static void
case_unsupported_intrinsic_sets_error(void)
{
   struct nir_to_rc_vs_test_compiler tc = {0};
   nir_to_rc_vs_test_init(&tc);
   union r300_shader_code rc = {.v = &tc.code};

   nir_to_rc(build_vs_with_unsupported_intrinsic(), &tc.screen.caps,
             (struct r300_fragment_program_external_state){0}, rc,
             &tc.compiler.Base);

   CHECK(tc.compiler.Base.Error,
         "unsupported VS intrinsic rejects through compiler.Base.Error");
   CHECK(tc.compiler.Base.ErrorMsg &&
            strstr(tc.compiler.Base.ErrorMsg, "unsupported NIR intrinsic") != NULL,
         "unsupported VS intrinsic records the translator error message");

   nir_to_rc_vs_test_destroy(&tc);
}

static void
check_nested_if_stops_after_error(bool error_in_else)
{
   struct nir_to_rc_vs_test_compiler tc = {0};
   nir_to_rc_vs_test_init(&tc);
   union r300_shader_code rc = {.v = &tc.code};

   nir_to_rc(build_vs_with_unsupported_intrinsic_in_if(error_in_else),
             &tc.screen.caps,
             (struct r300_fragment_program_external_state){0}, rc,
             &tc.compiler.Base);

   CHECK(tc.compiler.Base.Error,
         "unsupported intrinsic in an if branch sets compiler.Base.Error");
   CHECK(count_opcode(&tc.compiler.Base, RC_OPCODE_IF) == 1,
         "nested if emits its opening control-flow instruction");
   CHECK(count_opcode(&tc.compiler.Base, RC_OPCODE_ELSE) == error_in_else &&
            count_opcode(&tc.compiler.Base, RC_OPCODE_ENDIF) == 0,
         error_in_else ? "nested if stops before endif after the else error"
                       : "nested if stops before else and endif after the then error");

   nir_to_rc_vs_test_destroy(&tc);
}

static void
case_nested_if_stops_after_error(void)
{
   check_nested_if_stops_after_error(false);
   check_nested_if_stops_after_error(true);
}

static void
case_nested_loop_stops_after_error(void)
{
   struct nir_to_rc_vs_test_compiler tc = {0};
   nir_to_rc_vs_test_init(&tc);
   union r300_shader_code rc = {.v = &tc.code};

   nir_to_rc(build_vs_with_unsupported_intrinsic_in_loop(), &tc.screen.caps,
             (struct r300_fragment_program_external_state){0}, rc,
             &tc.compiler.Base);

   CHECK(tc.compiler.Base.Error,
         "unsupported intrinsic in a loop body sets compiler.Base.Error");
   CHECK(count_opcode(&tc.compiler.Base, RC_OPCODE_BGNLOOP) == 1,
         "nested loop emits its opening control-flow instruction");
   CHECK(count_opcode(&tc.compiler.Base, RC_OPCODE_ENDLOOP) == 0,
         "nested loop stops before endloop after the body error");

   nir_to_rc_vs_test_destroy(&tc);
}

static void
case_vertex_callsite_surfaces_error_before_missing_position(void)
{
   struct r300_context r300 = {0};
   struct r300_screen screen = {0};
   struct r300_vertex_shader shader = {0};
   struct r300_vertex_shader_code code = {0};

   r300.screen = &screen;
   shader.state.ir.nir = build_vs_with_unsupported_intrinsic();
   shader.shader = &code;
   rc_init_regalloc_state(&r300.vs_regalloc_state, RC_VERTEX_PROGRAM);

   r300_translate_vertex_shader(&r300, &shader);

   CHECK(code.dummy,
         "vertex translation marks the compiler-error shader as dummy");
   CHECK(code.error && strstr(code.error, "unsupported NIR intrinsic") != NULL,
         "vertex translation surfaces Base.Error before missing-position handling");

   free(code.error);
   ralloc_free(shader.state.ir.nir);
   rc_destroy_regalloc_state(&r300.vs_regalloc_state);
}

static void
case_fsub_emits_add_with_negated_rhs(void)
{
   struct nir_to_rc_vs_test_compiler tc = {0};
   nir_to_rc_vs_test_init(&tc);
   union r300_shader_code rc = {.v = &tc.code};

   nir_to_rc(build_vs_with_fsub(), &tc.screen.caps,
             (struct r300_fragment_program_external_state){0}, rc,
             &tc.compiler.Base);

   struct rc_instruction *add = find_first_opcode(&tc.compiler.Base, RC_OPCODE_ADD);

   CHECK(!tc.compiler.Base.Error, "fsub lowers without a compiler error");
   CHECK(add != NULL, "fsub emits an ADD in RC");
   if (add != NULL) {
      CHECK(add->U.I.SrcReg[0].File == RC_FILE_INPUT &&
               add->U.I.SrcReg[1].File == RC_FILE_INPUT,
            "fsub ADD reads the vertex input file");
      check_scalar_swizzle(add->U.I.SrcReg[0], RC_SWIZZLE_X,
                           "fsub ADD keeps src0 on the X channel");
      check_scalar_swizzle(add->U.I.SrcReg[1], RC_SWIZZLE_Y,
                           "fsub ADD reads src1 from the Y channel");
      CHECK(add->U.I.SrcReg[1].Negate == RC_MASK_XYZW,
            "fsub ADD negates the right-hand source");
   }

   nir_to_rc_vs_test_destroy(&tc);
}

static void
check_narrow_iand_stops_before_int_to_float(unsigned bit_size, unsigned mask)
{
   struct nir_to_rc_vs_test_compiler tc = {0};
   nir_to_rc_vs_test_init(&tc);
   union r300_shader_code rc = {.v = &tc.code};

   nir_to_rc(build_vs_with_narrow_iand(bit_size, mask), &tc.screen.caps,
             (struct r300_fragment_program_external_state){0}, rc,
             &tc.compiler.Base);

   char check_name[96];
   snprintf(check_name, sizeof(check_name),
            "%u-bit iand mask 0x%x rejects through compiler.Base.Error",
            bit_size, mask);
   CHECK(tc.compiler.Base.Error, check_name);
   CHECK(tc.compiler.Base.ErrorMsg &&
            strstr(tc.compiler.Base.ErrorMsg,
                   "integer ALU input or result") != NULL,
         "narrow integer ALU stops at the RC admission boundary");

   nir_to_rc_vs_test_destroy(&tc);
}

static void
case_fcsel_gt_emits_cmp_with_negated_condition(void)
{
   struct nir_to_rc_vs_test_compiler tc = {0};
   nir_to_rc_vs_test_init(&tc);
   union r300_shader_code rc = {.v = &tc.code};

   nir_to_rc(build_vs_with_fcsel_gt(), &tc.screen.caps,
             (struct r300_fragment_program_external_state){0}, rc,
             &tc.compiler.Base);

   struct rc_instruction *cmp = find_first_opcode(&tc.compiler.Base, RC_OPCODE_CMP);

   CHECK(!tc.compiler.Base.Error, "fcsel_gt lowers without a compiler error");
   CHECK(cmp != NULL, "fcsel_gt emits a CMP in RC");
   if (cmp != NULL) {
      CHECK(cmp->U.I.SrcReg[0].File == RC_FILE_INPUT &&
               cmp->U.I.SrcReg[1].File == RC_FILE_INPUT &&
               cmp->U.I.SrcReg[2].File == RC_FILE_INPUT,
            "fcsel_gt CMP reads all operands from the vertex input file");
      check_scalar_swizzle(cmp->U.I.SrcReg[0], RC_SWIZZLE_X,
                           "fcsel_gt CMP keeps the condition on X");
      check_scalar_swizzle(cmp->U.I.SrcReg[1], RC_SWIZZLE_Y,
                           "fcsel_gt CMP keeps the true value on Y");
      check_scalar_swizzle(cmp->U.I.SrcReg[2], RC_SWIZZLE_Z,
                           "fcsel_gt CMP keeps the false value on Z");
      CHECK(cmp->U.I.SrcReg[0].Negate == RC_MASK_XYZW,
            "fcsel_gt CMP negates the condition source");
   }

   nir_to_rc_vs_test_destroy(&tc);
}

static void
case_continue_construct_is_lowered_before_emit(void)
{
   struct nir_to_rc_vs_test_compiler tc = {0};
   nir_to_rc_vs_test_init(&tc);
   union r300_shader_code rc = {.v = &tc.code};

   nir_to_rc(build_vs_with_continue_construct(), &tc.screen.caps,
             (struct r300_fragment_program_external_state){0}, rc,
             &tc.compiler.Base);

   CHECK(!tc.compiler.Base.Error,
         "loop continue constructs lower before nir_to_rc emission");

   nir_to_rc_vs_test_destroy(&tc);
}

static nir_def *
load_cube_scale_state(void *ctx, nir_builder *b, unsigned rc_state,
                      unsigned sampler, unsigned num_components)
{
   const float *factor = ctx;

   /* The upper bound is the last logical texel center of a 4x4 allocation. */
   const float value = rc_state == RC_STATE_R300_TEXSCALE_UPPER
                          ? *factor - 0.5f / 4.0f
                          : *factor;
   return nir_replicate(b, nir_imm_float(b, value), num_components);
}

/* Level of detail an explicit-gradient cube fetch selects on a face of
 * face_size texels: the direction and its gradients project onto the major
 * axis by the quotient rule, and the longer footprint axis sets the level. */
static double
cube_gradient_level(const double dir[3], double grads[2][3], double face_size)
{
   unsigned major = 0;
   for (unsigned i = 1; i < 3; i++) {
      if (fabs(dir[i]) > fabs(dir[major]))
         major = i;
   }

   const double sign = dir[major] < 0.0 ? -1.0 : 1.0;
   const double m = fabs(dir[major]);
   double longest = 0.0;
   for (unsigned g = 0; g < 2; g++) {
      const double dm = sign * grads[g][major];
      double sum = 0.0;
      for (unsigned i = 0; i < 3; i++) {
         if (i == major)
            continue;
         const double d =
            0.5 * face_size * (grads[g][i] * m - dir[i] * dm) / (m * m);
         sum += d * d;
      }
      longest = MAX2(longest, sqrt(sum));
   }
   return log2(longest);
}

static nir_def *
imm_vec3(nir_builder *b, const double v[3])
{
   return nir_imm_vec3(b, v[0], v[1], v[2]);
}

static bool
read_const_vec3(nir_tex_instr *tex, nir_tex_src_type type, double out[3])
{
   const int index = nir_tex_instr_src_index(tex, type);
   if (index < 0 || !nir_src_is_const(tex->src[index].src))
      return false;
   for (unsigned i = 0; i < 3; i++)
      out[i] = nir_src_comp_as_float(tex->src[index].src, i);
   return true;
}

static void
check_npot_cube_gradient_level(const double dir[3], double grads[2][3],
                               bool clamp, const char *name)
{
   static const nir_shader_compiler_options options = {
      .has_fused_comp_and_csel = true,
   };
   float factor = 3.0f / 4.0f;
   struct r300_fragment_program_external_state fs_state = {0};
   fs_state.unit[0].scale_cube_coords_before_fetch = true;
   fs_state.unit[0].clamp_cube_coords_before_fetch = clamp;

   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT,
                                                  &options, "npot_cube_txd");
   nir_tex_instr *tex = nir_tex_instr_create(b.shader, 3);
   tex->op = nir_texop_txd;
   tex->sampler_dim = GLSL_SAMPLER_DIM_CUBE;
   tex->coord_components = 3;
   tex->dest_type = nir_type_float32;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, imm_vec3(&b, dir));
   tex->src[1] = nir_tex_src_for_ssa(nir_tex_src_ddx, imm_vec3(&b, grads[0]));
   tex->src[2] = nir_tex_src_for_ssa(nir_tex_src_ddy, imm_vec3(&b, grads[1]));
   nir_def_init(&tex->instr, &tex->def, 4, 32);
   nir_builder_instr_insert(&b, &tex->instr);

   nir_to_rc_lower_backend_tex(b.shader, &fs_state, true,
                               load_cube_scale_state, &factor);
   nir_opt_constant_folding(b.shader);

   double lowered_dir[3], lowered_grads[2][3];
   const bool folded =
      read_const_vec3(tex, nir_tex_src_coord, lowered_dir) &&
      read_const_vec3(tex, nir_tex_src_ddx, lowered_grads[0]) &&
      read_const_vec3(tex, nir_tex_src_ddy, lowered_grads[1]);
   CHECK(folded, "NPOT cube gradient operands fold to constants");
   if (folded) {
      const double want = cube_gradient_level(dir, grads, 3.0);
      const double got = cube_gradient_level(lowered_dir, lowered_grads, 4.0);
      if (fabs(want - got) > 1e-4)
         printf("         level %f, unpadded reference %f\n", got, want);
      CHECK(fabs(want - got) <= 1e-4, name);
   }
   ralloc_free(b.shader);
}

/* A texture that fills the start of a larger 2D copy: the coordinate and the
 * gradients take one scale, and coordinates outside [0, 1] reach the padding
 * without a clamp. */
static void
case_padded_copy_scales_coordinates_and_gradients(void)
{
   static const nir_shader_compiler_options options = {0};
   static const float inputs[3][2] = {{1.5f, -0.25f}, {0.5f, 0.0f}, {0.0f, 0.125f}};
   static const nir_tex_src_type types[3] = {
      nir_tex_src_coord, nir_tex_src_ddx, nir_tex_src_ddy,
   };
   float factor = 0.75f;
   struct r300_fragment_program_external_state fs_state = {0};
   fs_state.unit[0].scale_coords_before_fetch = true;

   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT,
                                                  &options, "padded_copy_txd");
   nir_tex_instr *tex = nir_tex_instr_create(b.shader, 3);
   tex->op = nir_texop_txd;
   tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
   tex->coord_components = 2;
   tex->dest_type = nir_type_float32;
   for (unsigned i = 0; i < 3; i++)
      tex->src[i] = nir_tex_src_for_ssa(
         types[i], nir_imm_vec2(&b, inputs[i][0], inputs[i][1]));
   nir_def_init(&tex->instr, &tex->def, 4, 32);
   nir_builder_instr_insert(&b, &tex->instr);

   nir_to_rc_lower_backend_tex(b.shader, &fs_state, true,
                               load_cube_scale_state, &factor);
   nir_opt_constant_folding(b.shader);

   bool scaled = true;
   for (unsigned i = 0; i < 3; i++) {
      const int index = nir_tex_instr_src_index(tex, types[i]);
      scaled &= index >= 0 && nir_src_is_const(tex->src[index].src);
      for (unsigned c = 0; scaled && c < 2; c++)
         scaled &= nir_src_comp_as_float(tex->src[index].src, c) ==
                   inputs[i][c] * factor;
   }
   CHECK(scaled, "a padded copy scales the coordinate and both gradients");
   ralloc_free(b.shader);
}

static void
case_npot_cube_gradients_select_the_unpadded_level(void)
{
   for (unsigned major = 0; major < 3; major++) {
      for (unsigned negative = 0; negative < 2; negative++) {
         const unsigned s = (major + 1) % 3;
         const unsigned t = (major + 2) % 3;
         double dir[3], tangential[2][3] = {{0}}, oblique[2][3] = {{0}};
         char name[96];

         dir[major] = negative ? -2.0 : 2.0;
         dir[s] = 0.5;
         dir[t] = -0.25;
         tangential[0][s] = 0.75;
         tangential[1][t] = 1.5;
         memcpy(oblique, tangential, sizeof(oblique));
         oblique[0][major] = 0.5;
         oblique[1][major] = -1.0;

         snprintf(name, sizeof(name),
                  "cube face %c%c: tangential gradients select the 3x3 level",
                  negative ? '-' : '+', "XYZ"[major]);
         check_npot_cube_gradient_level(dir, tangential, false, name);
         snprintf(name, sizeof(name),
                  "cube face %c%c: gradients along the major axis select the "
                  "3x3 level",
                  negative ? '-' : '+', "XYZ"[major]);
         check_npot_cube_gradient_level(dir, oblique, false, name);
         snprintf(name, sizeof(name),
                  "cube face %c%c: the interior edge clamp keeps the 3x3 level",
                  negative ? '-' : '+', "XYZ"[major]);
         check_npot_cube_gradient_level(dir, oblique, true, name);

         /* Every corner of the face, where the clamp moves zero, one or two
          * minor coordinates. */
         for (unsigned corner = 0; corner < 4; corner++) {
            dir[s] = corner & 1 ? -1.9 : 1.9;
            dir[t] = corner & 2 ? -1.8 : 1.8;
            snprintf(name, sizeof(name),
                     "cube face %c%c: the edge clamp at corner %u keeps the "
                     "3x3 level",
                     negative ? '-' : '+', "XYZ"[major], corner);
            check_npot_cube_gradient_level(dir, oblique, true, name);
         }
      }
   }
}

/* A non-power-of-two texture emulates repeat in the shader.  Each coordinate
 * has its own wrap mode. */
static void
case_npot_wrap_modes_act_per_coordinate(void)
{
   static const nir_shader_compiler_options options = {0};
   static const double coord[3] = {1.25, 2.25, 3.25};

   for (unsigned axis = 0; axis < 3; axis++) {
      struct r300_fragment_program_external_state fs_state = {0};
      fs_state.unit[0].wrap_mode_s = axis == 0 ? RC_WRAP_REPEAT : RC_WRAP_NONE;
      fs_state.unit[0].wrap_mode_t = axis == 1 ? RC_WRAP_REPEAT : RC_WRAP_NONE;
      fs_state.unit[0].wrap_mode_r = axis == 2 ? RC_WRAP_REPEAT : RC_WRAP_NONE;

      nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT,
                                                     &options, "npot_wrap");
      nir_tex_instr *tex = nir_tex_instr_create(b.shader, 1);
      tex->op = nir_texop_tex;
      tex->sampler_dim = GLSL_SAMPLER_DIM_3D;
      tex->coord_components = 3;
      tex->dest_type = nir_type_float32;
      tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, imm_vec3(&b, coord));
      nir_def_init(&tex->instr, &tex->def, 4, 32);
      nir_builder_instr_insert(&b, &tex->instr);

      nir_to_rc_lower_backend_tex(b.shader, &fs_state, false,
                                  load_cube_scale_state, NULL);
      nir_opt_constant_folding(b.shader);

      double lowered[3];
      char name[64];
      bool ok = read_const_vec3(tex, nir_tex_src_coord, lowered);
      for (unsigned i = 0; ok && i < 3; i++)
         ok = lowered[i] == (i == axis ? 0.25 : coord[i]);
      snprintf(name, sizeof(name), "repeat on %c leaves the other coordinates",
               "STR"[axis]);
      CHECK(ok, name);
      ralloc_free(b.shader);
   }
}

int
main(void)
{
   printf("r300 nir_to_rc regression harness\n");
   case_unsupported_intrinsic_sets_error();
   case_nested_if_stops_after_error();
   case_nested_loop_stops_after_error();
   case_vertex_callsite_surfaces_error_before_missing_position();
   check_narrow_iand_stops_before_int_to_float(8, 0);
   check_narrow_iand_stops_before_int_to_float(16, 0);
   check_narrow_iand_stops_before_int_to_float(8, UINT8_MAX);
   check_narrow_iand_stops_before_int_to_float(16, UINT16_MAX);
   check_narrow_iand_stops_before_int_to_float(8, 3);
   check_narrow_iand_stops_before_int_to_float(16, 3);
   case_fsub_emits_add_with_negated_rhs();
   case_fcsel_gt_emits_cmp_with_negated_condition();
   case_continue_construct_is_lowered_before_emit();
   case_padded_copy_scales_coordinates_and_gradients();
   case_npot_cube_gradients_select_the_unpadded_level();
   case_npot_wrap_modes_act_per_coordinate();

   if (g_failures) {
      printf("FAILED: %u check(s)\n", g_failures);
      return 1;
   }

   printf("PASSED\n");
   return 0;
}
