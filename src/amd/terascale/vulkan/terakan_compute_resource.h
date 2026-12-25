/* SPDX-License-Identifier: MIT */

#ifndef TERAKAN_COMPUTE_RESOURCE_H
#define TERAKAN_COMPUTE_RESOURCE_H

#include "terakan_descriptor.h"

#include "amd/terascale/common/terascale_evergreend.h"
#include "gallium/drivers/r600/r600d_common.h"

#include <stdbool.h>
#include <stdint.h>

#define TERAKAN_COMPUTE_TEXTURE_RESOURCE_DWORDS 14

static inline bool
terakan_resource_descriptor_is_texture(uint32_t const descriptor[8])
{
   return G_03001C_TYPE(descriptor[7]) == V_03001C_SQ_TEX_VTX_VALID_TEXTURE;
}

/* SET_RESOURCE for the texture descriptor of one compute shader resource.
 *
 * resource_index is the fetch resource index that the shader instruction
 * carries, so a texture fetch or a size query of that index reads this
 * descriptor.  The PACKET3_SET_RESOURCE case of evergreen_packet3_check() in
 * the kernel file drivers/gpu/drm/radeon/evergreen_cs.c takes one relocation
 * for the base address of a texture and one for its mip chain address.
 */
static inline uint32_t *
terakan_compute_write_texture_resource(uint32_t * packet, uint32_t const resource_index,
                                       uint32_t const descriptor[8], uint32_t const bo_reference)
{
   uint32_t const compute_mode = 1u << 1;

   *packet++ = PKT3(PKT3_SET_RESOURCE, 8, 0) | compute_mode;
   *packet++ = (TERAKAN_RESOURCE_HW_OFFSET_CS + resource_index) * 8;
   for (unsigned word = 0; word < 8; ++word)
      *packet++ = descriptor[word];
   for (unsigned relocation = 0; relocation < 2; ++relocation) {
      *packet++ = PKT3(PKT3_NOP, 0, 0) | compute_mode;
      *packet++ = 4 * bo_reference;
   }
   return packet;
}

#endif /* TERAKAN_COMPUTE_RESOURCE_H */
