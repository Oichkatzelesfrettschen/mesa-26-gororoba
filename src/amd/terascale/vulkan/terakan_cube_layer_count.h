/* SPDX-License-Identifier: MIT */

/* Layer counts of cube array views, in cubes, for size queries.
 *
 * The shared r600 backend masks the third channel of GET_TEXTURE_RESINFO for a
 * cube array and takes the count from a constant buffer (emit_tex_txs in
 * sfn_instr_tex.cpp), which r600g fills in r600_state_common.c. Terakan keeps
 * push constants in that buffer, so its shaders read the count from KCACHE
 * bank 14. Each shader stage owns 36 slots of 10 bits, three in a dword: the
 * sampled images take the slots of their gather metadata, and the storage
 * images follow. TERAKAN_IMAGE_MAX_TARGET_SLICES / 6 is 341, which needs nine
 * bits.
 */

#ifndef TERAKAN_CUBE_LAYER_COUNT_H
#define TERAKAN_CUBE_LAYER_COUNT_H

#include "terakan_descriptor.h"

#include "compiler/shader_enums.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define TERAKAN_CUBE_LAYER_COUNT_FIRST_DWORD     52u
#define TERAKAN_CUBE_LAYER_COUNT_DWORD_COUNT     12u
#define TERAKAN_CUBE_LAYER_COUNT_SLOTS_PER_DWORD 3u
#define TERAKAN_CUBE_LAYER_COUNT_BITS            10u
#define TERAKAN_CUBE_LAYER_COUNT_MASK            ((1u << TERAKAN_CUBE_LAYER_COUNT_BITS) - 1u)
#define TERAKAN_CUBE_LAYER_COUNT_FIRST_STORAGE   TERAKAN_MAX_GATHER_SAFE_SAMPLED_IMAGES
#define TERAKAN_CUBE_LAYER_COUNT_SLOT_COUNT                                                        \
   (TERAKAN_CUBE_LAYER_COUNT_FIRST_STORAGE + TERAKAN_COLOR_HW_RTV_AND_UAV_COUNT)
#define TERAKAN_CUBE_LAYER_COUNT_SLOT_INVALID    UINT8_MAX

static_assert(TERAKAN_CUBE_LAYER_COUNT_SLOT_COUNT <=
                 TERAKAN_CUBE_LAYER_COUNT_DWORD_COUNT * TERAKAN_CUBE_LAYER_COUNT_SLOTS_PER_DWORD,
              "every sampled and storage image needs a slot");
static_assert((TERAKAN_CUBE_LAYER_COUNT_FIRST_DWORD + TERAKAN_CUBE_LAYER_COUNT_DWORD_COUNT) *
                    sizeof(uint32_t) <=
                 TERAKAN_KCACHE_HW_LINE_BYTES,
              "the slots end inside the metadata line of the stage");

struct terakan_cube_layer_count_map {
   uint8_t resource_to_slot[TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE];
};

static inline void
terakan_cube_layer_count_map_init(struct terakan_cube_layer_count_map * const map)
{
   memset(map->resource_to_slot, TERAKAN_CUBE_LAYER_COUNT_SLOT_INVALID,
          sizeof(map->resource_to_slot));
}

static inline bool
terakan_cube_layer_count_map_add_range(struct terakan_cube_layer_count_map * const map,
                                       unsigned const first_resource, unsigned const first_slot,
                                       unsigned const descriptor_count)
{
   if (first_resource > TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE ||
       descriptor_count > TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE - first_resource ||
       first_slot > TERAKAN_CUBE_LAYER_COUNT_SLOT_COUNT ||
       descriptor_count > TERAKAN_CUBE_LAYER_COUNT_SLOT_COUNT - first_slot)
      return false;

   for (unsigned i = 0; i < descriptor_count; ++i)
      map->resource_to_slot[first_resource + i] = (uint8_t)(first_slot + i);
   return true;
}

static inline bool
terakan_cube_layer_count_slot(struct terakan_cube_layer_count_map const * const map,
                              unsigned const resource_index, unsigned * const slot_out)
{
   if (resource_index >= TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE ||
       map->resource_to_slot[resource_index] == TERAKAN_CUBE_LAYER_COUNT_SLOT_INVALID)
      return false;
   *slot_out = map->resource_to_slot[resource_index];
   return true;
}

/* Cubes that a texture descriptor covers; 0 for every other dimension. */
static inline uint32_t
terakan_cube_layer_count_from_resource(uint32_t const resource[8])
{
   if (G_03001C_TYPE(resource[7]) != V_03001C_SQ_TEX_VTX_VALID_TEXTURE ||
       G_030000_DIM(resource[0]) != V_030000_SQ_TEX_DIM_CUBEMAP)
      return 0;
   return (G_030014_LAST_ARRAY(resource[5]) - G_030014_BASE_ARRAY(resource[5]) + 1u) / 6u;
}

/* Returns whether the stored count changed. */
static inline bool
terakan_cube_layer_count_set(
   uint32_t counts[MESA_SHADER_STAGES][TERAKAN_CUBE_LAYER_COUNT_DWORD_COUNT],
   mesa_shader_stage const stage, unsigned const slot, uint32_t const cube_count)
{
   assert(stage < MESA_SHADER_STAGES && slot < TERAKAN_CUBE_LAYER_COUNT_SLOT_COUNT);
   assert(cube_count <= TERAKAN_CUBE_LAYER_COUNT_MASK);

   uint32_t * const dword = &counts[stage][slot / TERAKAN_CUBE_LAYER_COUNT_SLOTS_PER_DWORD];
   unsigned const shift =
      slot % TERAKAN_CUBE_LAYER_COUNT_SLOTS_PER_DWORD * TERAKAN_CUBE_LAYER_COUNT_BITS;
   uint32_t const updated =
      (*dword & ~(TERAKAN_CUBE_LAYER_COUNT_MASK << shift)) | (cube_count << shift);
   bool const changed = *dword != updated;
   *dword = updated;
   return changed;
}

#endif
