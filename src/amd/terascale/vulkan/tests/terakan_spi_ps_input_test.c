/* SPDX-License-Identifier: MIT */

#include "terakan_spi_ps_input.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>

/* Register bit positions, written out so that the expected values do not share
 * the field macros with the function under test. */
#define FLAT_SHADE    (UINT32_C(1) << 10)
#define SEL_CENTROID  (UINT32_C(1) << 11)
#define SEL_LINEAR    (UINT32_C(1) << 12)
#define PT_SPRITE_TEX (UINT32_C(1) << 17)
#define SEL_SAMPLE    (UINT32_C(1) << 18)

struct spi_ps_input_case {
   char const * name;
   gl_varying_slot varying_slot;
   enum glsl_interp_mode mode;
   enum r600_interp_location location;
   uint32_t expected_bits;
};

int
main(void)
{
   static struct spi_ps_input_case const cases[] = {
      {"default center", VARYING_SLOT_VAR0, INTERP_MODE_NONE, R600_INTERP_LOC_CENTER, 0},
      {"default centroid", VARYING_SLOT_VAR0, INTERP_MODE_NONE, R600_INTERP_LOC_CENTROID,
       SEL_CENTROID},
      {"default sample", VARYING_SLOT_VAR0, INTERP_MODE_NONE, R600_INTERP_LOC_SAMPLE, SEL_SAMPLE},
      {"smooth center", VARYING_SLOT_VAR0, INTERP_MODE_SMOOTH, R600_INTERP_LOC_CENTER, 0},
      {"smooth centroid", VARYING_SLOT_VAR0, INTERP_MODE_SMOOTH, R600_INTERP_LOC_CENTROID,
       SEL_CENTROID},
      {"smooth sample", VARYING_SLOT_VAR0, INTERP_MODE_SMOOTH, R600_INTERP_LOC_SAMPLE, SEL_SAMPLE},
      {"noperspective center", VARYING_SLOT_VAR0, INTERP_MODE_NOPERSPECTIVE,
       R600_INTERP_LOC_CENTER, SEL_LINEAR},
      {"noperspective centroid", VARYING_SLOT_VAR0, INTERP_MODE_NOPERSPECTIVE,
       R600_INTERP_LOC_CENTROID, SEL_LINEAR | SEL_CENTROID},
      {"noperspective sample", VARYING_SLOT_VAR0, INTERP_MODE_NOPERSPECTIVE,
       R600_INTERP_LOC_SAMPLE, SEL_LINEAR | SEL_SAMPLE},
      {"flat center", VARYING_SLOT_VAR0, INTERP_MODE_FLAT, R600_INTERP_LOC_CENTER, FLAT_SHADE},
      {"flat centroid", VARYING_SLOT_VAR0, INTERP_MODE_FLAT, R600_INTERP_LOC_CENTROID,
       FLAT_SHADE | SEL_CENTROID},
      {"flat sample", VARYING_SLOT_VAR0, INTERP_MODE_FLAT, R600_INTERP_LOC_SAMPLE,
       FLAT_SHADE | SEL_SAMPLE},
      {"point coordinate", VARYING_SLOT_PNTC, INTERP_MODE_SMOOTH, R600_INTERP_LOC_CENTER,
       PT_SPRITE_TEX},
   };

   bool passed = true;
   for (size_t case_index = 0; case_index < sizeof(cases) / sizeof(cases[0]); ++case_index) {
      struct spi_ps_input_case const * const test_case = &cases[case_index];
      struct r600_shader_io const input = {
         .varying_slot = test_case->varying_slot,
         .spi_sid = 0x2a,
         .interpolate = test_case->mode,
         .interpolate_location = test_case->location,
      };
      uint32_t const expected = 0x2a | test_case->expected_bits;
      uint32_t const actual = terakan_spi_ps_input_cntl(&input);
      if (actual != expected) {
         fprintf(stderr, "FAIL: %s: expected 0x%08" PRIx32 ", got 0x%08" PRIx32 "\n",
                 test_case->name, expected, actual);
         passed = false;
      }
   }

   return passed ? 0 : 1;
}
