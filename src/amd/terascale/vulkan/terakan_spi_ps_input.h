/* SPDX-License-Identifier: MIT */

#ifndef TERAKAN_SPI_PS_INPUT_H
#define TERAKAN_SPI_PS_INPUT_H

#include "amd/terascale/common/terascale_evergreend.h"
#include "compiler/shader_enums.h"
#include "gallium/drivers/r600/r600_shader_common.h"

#include <stdint.h>

/* SPI_PS_INPUT_CNTL for one interpolated pixel shader input.
 *
 * SEL_LINEAR, SEL_CENTROID and SEL_SAMPLE follow the interpolation mode and
 * location of the shader input, as in r600_update_ps_state.  Graphics pipeline
 * creation compares these selectors with the same shader input and rejects a
 * register value that disagrees with it.
 */
static inline uint32_t
terakan_spi_ps_input_cntl(struct r600_shader_io const * const input)
{
   return S_028644_SEMANTIC(input->spi_sid) |
          S_028644_FLAT_SHADE(input->interpolate == INTERP_MODE_FLAT) |
          S_028644_SEL_LINEAR(input->interpolate == INTERP_MODE_NOPERSPECTIVE) |
          S_028644_SEL_CENTROID(input->interpolate_location == R600_INTERP_LOC_CENTROID) |
          S_028644_SEL_SAMPLE(input->interpolate_location == R600_INTERP_LOC_SAMPLE) |
          S_028644_PT_SPRITE_TEX(input->varying_slot == VARYING_SLOT_PNTC);
}

#endif /* TERAKAN_SPI_PS_INPUT_H */
