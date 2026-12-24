/*
 * SPDX-License-Identifier: MIT
 *
 * Value-parity guard for the fragment two-term dot (RC_OPCODE_DP2A).
 *
 * The R300/R500 fragment ALU computes D2A = A.x*B.x + A.y*B.y + C.z, so
 * nir_to_rc and the classic emitter issue a two-term dot as DP2A with a zero
 * third source.  The native rewrite leaves DP2A alone, and rc_pair_translate
 * keeps the opcode in the RGB lane and in the Alpha lane that broadcasts it.
 *
 * The first two sources carry live values and negates in Z/W.  A drift that
 * dotted those channels, or that read another channel of the addend, turns
 * dot2 into a longer sum, and this guard catches it.
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "radeon_compiler.h"
#include "radeon_program.h"
#include "radeon_program_alu.h"
#include "radeon_program_constants.h"
#include "radeon_program_pair.h"
#include "radeon_regalloc.h"

static unsigned g_failures;

#define CHECK(cond, name)                 \
   do {                                   \
      if (cond) {                         \
         printf("  ok   - %s\n", (name)); \
      } else {                            \
         printf("  FAIL - %s\n", (name)); \
         g_failures++;                    \
      }                                   \
   } while (0)

/* Resolve one source channel to a value from the temporary-register file,
 * honouring the swizzle (X/Y/Z/W/ZERO/ONE) and the per-channel negate. */
static float
resolve_chan(const struct rc_src_register *s, unsigned chan,
             const float temps[][4])
{
   float v;
   switch (GET_SWZ(s->Swizzle, chan)) {
   case RC_SWIZZLE_X:    v = temps[s->Index][0]; break;
   case RC_SWIZZLE_Y:    v = temps[s->Index][1]; break;
   case RC_SWIZZLE_Z:    v = temps[s->Index][2]; break;
   case RC_SWIZZLE_W:    v = temps[s->Index][3]; break;
   case RC_SWIZZLE_ONE:  v = 1.0f; break;
   default:              v = 0.0f; break;   /* RC_SWIZZLE_ZERO / unused */
   }
   if (s->Negate & (1u << chan))
      v = -v;
   return v;
}

int
main(void)
{
   struct rc_regalloc_state rs;
   struct r300_fragment_program_compiler fc;
   memset(&fc, 0, sizeof(fc));
   rc_init_regalloc_state(&rs, RC_FRAGMENT_PROGRAM);
   rc_init(&fc.Base, &rs);
   struct radeon_compiler *c = &fc.Base;
   c->type = RC_FRAGMENT_PROGRAM;

   printf("r300 fragment two-term dot (DP2A) value parity:\n");

   /* TEMP[0].xyzw = DP2A(TEMP[1], TEMP[2], 0).  Both dot sources carry a full
    * XYZW swizzle, and src0 additionally negates Z/W, so any use of those
    * channels is observable. */
   struct rc_instruction *inst =
      rc_insert_new_instruction(c, c->Program.Instructions.Prev);
   inst->U.I.Opcode        = RC_OPCODE_DP2A;
   inst->U.I.DstReg.File   = RC_FILE_TEMPORARY;
   inst->U.I.DstReg.Index  = 0;
   inst->U.I.DstReg.WriteMask = RC_MASK_XYZW;
   inst->U.I.SrcReg[0].File    = RC_FILE_TEMPORARY;
   inst->U.I.SrcReg[0].Index   = 1;
   inst->U.I.SrcReg[0].Swizzle = RC_SWIZZLE_XYZW;
   inst->U.I.SrcReg[0].Negate  = RC_MASK_Z | RC_MASK_W;
   inst->U.I.SrcReg[1].File    = RC_FILE_TEMPORARY;
   inst->U.I.SrcReg[1].Index   = 2;
   inst->U.I.SrcReg[1].Swizzle = RC_SWIZZLE_XYZW;
   inst->U.I.SrcReg[1].Negate  = 0;
   inst->U.I.SrcReg[2].Swizzle = RC_SWIZZLE_0000;

   const int handled = radeonTransformALU(c, inst, NULL);
   CHECK(handled == 0, "radeonTransformALU leaves the native DP2A alone");
   CHECK(c->Program.Instructions.Next == inst && inst->Next == &c->Program.Instructions,
         "exactly one instruction remains");
   CHECK(inst->U.I.Opcode == RC_OPCODE_DP2A, "opcode stays DP2A");

   unsigned srcmasks[3];
   rc_compute_sources_for_writemask(inst, RC_MASK_XYZW, srcmasks);
   CHECK(srcmasks[0] == RC_MASK_XY && srcmasks[1] == RC_MASK_XY,
         "dot sources read X and Y only");
   CHECK(srcmasks[2] == RC_MASK_Z, "addend reads Z only");

   const float temps[3][4] = {
      {0, 0, 0, 0},          /* TEMP[0] dst, unused as a source */
      {2, 3, 100, 200},      /* TEMP[1] */
      {5, 7, 300, 400},      /* TEMP[2] */
   };
   const struct rc_src_register *src = inst->U.I.SrcReg;
   const float d2a = resolve_chan(&src[0], 0, temps) * resolve_chan(&src[1], 0, temps) +
                     resolve_chan(&src[0], 1, temps) * resolve_chan(&src[1], 1, temps) +
                     resolve_chan(&src[2], 2, temps);
   const float dot2 = temps[1][0] * temps[2][0] + temps[1][1] * temps[2][1];
   CHECK(d2a == dot2, "DP2A evaluates to the two-term dot");
   printf("  info - DP2A=%.1f dot2=%.1f\n", d2a, dot2);

   rc_pair_translate(c, NULL);
   const struct rc_pair_instruction *pair = &inst->U.P;
   CHECK(!c->Error && inst->Type == RC_INSTRUCTION_PAIR, "DP2A translates to a pair");
   CHECK(pair->RGB.Opcode == RC_OPCODE_DP2A, "RGB lane computes the dot");
   CHECK(pair->Alpha.Opcode == RC_OPCODE_DP2A, "Alpha lane broadcasts the dot");
   CHECK(GET_SWZ(pair->RGB.Arg[2].Swizzle, 2) == RC_SWIZZLE_ZERO, "RGB addend stays zero");

   rc_destroy(c);
   rc_destroy_regalloc_state(&rs);
   printf("%s\n", g_failures ? "FAILED" : "PASSED");
   return g_failures ? 1 : 0;
}
