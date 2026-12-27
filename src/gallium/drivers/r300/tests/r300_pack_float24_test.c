/*
 * SPDX-License-Identifier: MIT
 *
 * Range checks for the FP24 constant packer: magnitudes below the smallest
 * normal flush to zero, and magnitudes past the largest finite value saturate
 * below stored exponent 127.
 */

#include <float.h>
#include <stdint.h>
#include <stdio.h>

#include "r300_emit.h"

static const struct {
   float value;
   uint32_t packed;
} cases[] = {
   { 0.0f, 0x000000 },
   { 1.0f, 0x3f0000 },
   { -1.0f, 0xbf0000 },
   { 0x1p-62f, 0x010000 },
   { 0x1p-63f, 0x000000 },
   { -0x1p-67f, 0x000000 },
   { 0x1p63f, 0x7e0000 },
   { 0x1.ffffp63f, 0x7effff },
   { 0x1p64f, 0x7effff },
   { -0x1p64f, 0xfeffff },
   { 0x1p65f, 0x7effff },
   { FLT_MAX, 0x7effff },
   { -FLT_MAX, 0xfeffff },
};

int
main(void)
{
   unsigned failures = 0;

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint32_t packed = pack_float24(cases[i].value);
      if (packed != cases[i].packed) {
         printf("FAIL: %a packs to 0x%06x, expected 0x%06x\n",
                (double)cases[i].value, packed, cases[i].packed);
         failures++;
      }
   }
   return failures != 0;
}
