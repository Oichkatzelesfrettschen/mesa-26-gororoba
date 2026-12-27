/* SPDX-License-Identifier: MIT */

/* Lowers imageSize and textureSize in a compute shader and resolves each query
 * through the state that descriptor set binding and dispatch write for the same
 * bindings: SET_RESOURCE packets and the constant banks. */

#include "nir/terakan_nir.h"
#include "terakan_compute_resource.h"
#include "terakan_descriptor_set_layout.h"
#include "terakan_pipeline_layout.h"

#include "nir_builder.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum { max_images = 4 };

struct image_size_case {
   char const * name;
   unsigned buffer_count; /* Storage buffers bound before the images. */
   unsigned image_count;
   bool image_array; /* One binding with image_count descriptors. */
};

static uint32_t
image_marker(unsigned const image)
{
   return 0x100u + image;
}

static uint32_t const *
find_descriptor(uint32_t const * packets, unsigned const packet_count, unsigned const index)
{
   for (unsigned packet = 0; packet < packet_count; ++packet) {
      if (packets[1] == (TERAKAN_RESOURCE_HW_OFFSET_CS + index) * 8)
         return packets + 2;
      packets += TERAKAN_COMPUTE_TEXTURE_RESOURCE_DWORDS;
   }
   return NULL;
}

static bool
run_case(struct image_size_case const * const test_case)
{
   struct terakan_descriptor_set_layout_binding bindings[1 + max_images] = {0};
   unsigned const image_binding_count = test_case->image_array ? 1 : test_case->image_count;
   bindings[0].descriptor_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   bindings[0].descriptor_count = test_case->buffer_count;
   for (unsigned i = 0; i < image_binding_count; ++i) {
      bindings[1 + i].descriptor_type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      bindings[1 + i].descriptor_count = test_case->image_array ? test_case->image_count : 1;
      bindings[1 + i].first_shader_resources[MESA_SHADER_COMPUTE] = test_case->buffer_count + i;
   }
   struct terakan_descriptor_set_layout set_layout = {
      .binding_count = 1 + image_binding_count,
      .bindings = bindings,
   };
   struct terakan_pipeline_layout_set set = {0};
   set.first_shader_resources[MESA_SHADER_COMPUTE] = TERAKAN_RESOURCE_RANGE_MUTABLE_BASE;
   struct terakan_pipeline_layout layout = {.sets = &set};
   layout.vk.set_count = 1;
   layout.vk.set_layouts[0] = &set_layout.vk;

   static nir_shader_compiler_options const options = {0};
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options, "image size");
   struct glsl_type const * const image_type =
      glsl_image_type(GLSL_SAMPLER_DIM_2D, false, GLSL_TYPE_UINT);
   nir_variable *variables[max_images];
   for (unsigned i = 0; i < image_binding_count; ++i) {
      variables[i] = nir_variable_create(
         b.shader, nir_var_image,
         test_case->image_array ? glsl_array_type(image_type, test_case->image_count, 0)
                                : image_type,
         "image");
      variables[i]->data.binding = 1 + i;
   }
   for (unsigned i = 0; i < test_case->image_count; ++i) {
      nir_deref_instr * const deref =
         test_case->image_array
            ? nir_build_deref_array_imm(&b, nir_build_deref_var(&b, variables[0]), i)
            : nir_build_deref_var(&b, variables[i]);
      nir_def * const size =
         nir_image_deref_size(&b, 2, 32, &deref->def, nir_imm_int(&b, 0),
                              .image_dim = GLSL_SAMPLER_DIM_2D);
      nir_store_global(&b, size, nir_imm_int64(&b, 16 * i));
   }

   BITSET_DECLARE(resources, TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE) = {0};
   BITSET_DECLARE(uavs, TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE) = {0};
   BITSET_DECLARE(metadata, TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE) = {0};
   uint32_t samplers = 0, push_constants = 0;
   uint16_t kcache = 0;
   terakan_nir_lower_bindings(b.shader, &layout, resources, &samplers, 0, uavs, metadata,
                              &push_constants, &kcache, false);

   uint32_t packets[max_images * TERAKAN_COMPUTE_TEXTURE_RESOURCE_DWORDS];
   uint32_t *packet = packets;
   for (unsigned i = 0; i < test_case->image_count; ++i) {
      uint32_t const descriptor[8] = {
         [0] = image_marker(i),
         [7] = S_03001C_TYPE(V_03001C_SQ_TEX_VTX_VALID_TEXTURE),
      };
      /* The index at which descriptor set binding stores the descriptor. */
      unsigned const resource_index = TERAKAN_SAMPLER_HW_COUNT_PER_STAGE +
                                      TERAKAN_RESOURCE_RANGE_MUTABLE_BASE +
                                      test_case->buffer_count + i;
      packet = terakan_compute_write_texture_resource(packet, resource_index, descriptor, 0);
   }

   bool passed = true;
   unsigned query_count = 0;
   nir_foreach_block(block, b.impl) {
      nir_foreach_instr(instr, block) {
         unsigned index;
         if (instr->type == nir_instr_type_tex) {
            nir_tex_instr const * const tex = nir_instr_as_tex(instr);
            if (tex->op != nir_texop_txs)
               continue;
            index = tex->texture_index + TERAKAN_SAMPLER_HW_COUNT_PER_STAGE;
         } else if (instr->type == nir_instr_type_intrinsic &&
                    nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_image_size) {
            /* SFN adds R600_IMAGE_REAL_RESOURCE_OFFSET (148) to this intrinsic. */
            nir_intrinsic_instr * const size = nir_instr_as_intrinsic(instr);
            index = 148 + nir_intrinsic_range_base(size) + nir_src_as_uint(size->src[0]);
         } else {
            continue;
         }
         uint32_t const * const descriptor =
            find_descriptor(packets, test_case->image_count, index);
         if (descriptor == NULL || descriptor[0] != image_marker(query_count)) {
            fprintf(stderr, "FAIL: %s: image %u reads resource %u\n", test_case->name,
                    query_count, index);
            passed = false;
         }
         ++query_count;
      }
   }
   if (query_count != test_case->image_count) {
      fprintf(stderr, "FAIL: %s: %u size queries\n", test_case->name, query_count);
      passed = false;
   }
   ralloc_free(b.shader);
   return passed;
}

/* A texel buffer reports the element count that descriptor set binding stores in
 * the metadata bank, and a multisampled image query carries the level that SFN
 * reads. */
static bool
run_dimension_case(char const * const name, enum glsl_sampler_dim const dim,
                   VkDescriptorType const descriptor_type)
{
   struct terakan_descriptor_set_layout_binding binding = {
      .descriptor_type = descriptor_type,
      .descriptor_count = 1,
   };
   struct terakan_descriptor_set_layout set_layout = {.binding_count = 1, .bindings = &binding};
   struct terakan_pipeline_layout_set set = {0};
   set.first_shader_resources[MESA_SHADER_COMPUTE] = TERAKAN_RESOURCE_RANGE_MUTABLE_BASE;
   struct terakan_pipeline_layout layout = {.sets = &set};
   layout.vk.set_count = 1;
   layout.vk.set_layouts[0] = &set_layout.vk;

   static nir_shader_compiler_options const options = {0};
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options, "%s", name);
   nir_variable * const variable = nir_variable_create(
      b.shader, nir_var_image, glsl_image_type(dim, false, GLSL_TYPE_UINT), "image");
   nir_def * const size = nir_image_deref_size(
      &b, dim == GLSL_SAMPLER_DIM_BUF ? 1 : 2, 32, &nir_build_deref_var(&b, variable)->def,
      nir_imm_int(&b, 0), .image_dim = dim);
   nir_store_global(&b, size, nir_imm_int64(&b, 0));

   BITSET_DECLARE(resources, TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE) = {0};
   BITSET_DECLARE(uavs, TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE) = {0};
   BITSET_DECLARE(metadata, TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE) = {0};
   uint32_t samplers = 0, push_constants = 0;
   uint16_t kcache = 0;
   terakan_nir_lower_bindings(b.shader, &layout, resources, &samplers, 0, uavs, metadata,
                              &push_constants, &kcache, false);

   unsigned matches = 0;
   nir_foreach_block(block, b.impl) {
      nir_foreach_instr(instr, block) {
         if (dim == GLSL_SAMPLER_DIM_BUF) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr * const load = nir_instr_as_intrinsic(instr);
            /* Element counts start at dword 16, which is vector 4. */
            matches += load->intrinsic == nir_intrinsic_load_kcache_r600 &&
                       nir_intrinsic_id_base(load) == TERAKAN_KCACHE_BUFFER_ROBUSTNESS_METADATA &&
                       nir_intrinsic_base(load) == 4 && nir_intrinsic_component(load) == 0 &&
                       (kcache & (1u << TERAKAN_KCACHE_BUFFER_ROBUSTNESS_METADATA)) != 0;
         } else if (instr->type == nir_instr_type_tex) {
            nir_tex_instr const * const tex = nir_instr_as_tex(instr);
            matches += tex->op == nir_texop_txs &&
                       nir_tex_instr_src_index(tex, nir_tex_src_lod) >= 0;
         }
      }
   }
   ralloc_free(b.shader);
   if (matches != 1)
      fprintf(stderr, "FAIL: %s: %u matching size reads\n", name, matches);
   return matches == 1;
}

enum {
   cube_width = 64,
   cube_views = 3,
   cube_queried_view = 2,
};

struct cube_array_constants {
   uint32_t metadata[TERAKAN_KCACHE_HW_LINE_BYTES / sizeof(uint32_t)];
   unsigned array_size_queries;
};

/* Replaces constant reads and width queries by their values. The r600 backend
 * takes the layer count of a cube array txs from bank 15, where Terakan keeps
 * push constants, so such a query must not survive the lowering. */
static bool
substitute_constants(nir_builder * const b, nir_instr * const instr, void * const data)
{
   struct cube_array_constants * const constants = data;
   nir_def *def;
   nir_def *values[4];
   b->cursor = nir_before_instr(instr);

   if (instr->type == nir_instr_type_tex) {
      nir_tex_instr * const tex = nir_instr_as_tex(instr);
      if (tex->op != nir_texop_txs)
         return false;
      constants->array_size_queries +=
         tex->is_array && tex->sampler_dim == GLSL_SAMPLER_DIM_CUBE;
      def = &tex->def;
      for (unsigned i = 0; i < def->num_components; ++i)
         values[i] = nir_imm_int(b, i < 2 ? cube_width : cube_queried_view);
   } else if (instr->type == nir_instr_type_intrinsic &&
              nir_instr_as_intrinsic(instr)->intrinsic == nir_intrinsic_load_kcache_r600) {
      nir_intrinsic_instr * const load = nir_instr_as_intrinsic(instr);
      unsigned const first_dword =
         nir_intrinsic_base(load) * 4u + nir_intrinsic_component(load);
      def = &load->def;
      for (unsigned i = 0; i < def->num_components; ++i) {
         values[i] = nir_imm_int(
            b, nir_intrinsic_id_base(load) == TERAKAN_KCACHE_BUFFER_ROBUSTNESS_METADATA
                  ? (int)constants->metadata[first_dword + i]
                  : cube_queried_view);
      }
   } else {
      return false;
   }
   nir_def_replace(def, nir_vec(b, values, def->num_components));
   return true;
}

/* A size query on a cube array returns the cubes of the queried view. */
static bool
run_cube_array_case(char const * const name, bool const storage, bool const dynamic)
{
   mesa_shader_stage const stage = MESA_SHADER_COMPUTE;
   struct terakan_descriptor_set_layout_binding bindings[2] = {
      {.descriptor_type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .descriptor_count = cube_views},
      {.descriptor_type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptor_count = cube_views},
   };
   bindings[1].first_shader_resources[stage] = cube_views;
   struct terakan_descriptor_set_layout set_layout = {.binding_count = 2, .bindings = bindings};
   struct terakan_pipeline_layout_set set = {0};
   set.first_shader_resources[stage] = TERAKAN_RESOURCE_RANGE_MUTABLE_BASE;
   struct terakan_pipeline_layout layout = {.sets = &set};
   layout.vk.set_count = 1;
   layout.vk.set_layouts[0] = &set_layout.vk;
   struct terakan_cube_layer_count_map * const map = &layout.shader_cube_layer_count_maps[stage];
   terakan_cube_layer_count_map_init(map);
   if (!terakan_cube_layer_count_map_add_range(map, TERAKAN_RESOURCE_RANGE_MUTABLE_BASE, 0,
                                               cube_views) ||
       !terakan_cube_layer_count_map_add_range(
          map, TERAKAN_RESOURCE_RANGE_MUTABLE_BASE + cube_views,
          TERAKAN_CUBE_LAYER_COUNT_FIRST_STORAGE, cube_views))
      return false;

   /* The views of both bindings start at layer 6 and cover 1 to 341 cubes. */
   static unsigned const view_cubes[2][cube_views] = {{1, 17, 341}, {5, 340, 23}};
   uint32_t counts[MESA_SHADER_STAGES][TERAKAN_CUBE_LAYER_COUNT_DWORD_COUNT] = {0};
   for (unsigned i = 0; i < 2 * cube_views; ++i) {
      uint32_t const descriptor[8] = {
         [0] = S_030000_DIM(V_030000_SQ_TEX_DIM_CUBEMAP),
         [5] = S_030014_BASE_ARRAY(6) |
               S_030014_LAST_ARRAY(5 + 6 * view_cubes[i / cube_views][i % cube_views]),
         [7] = S_03001C_TYPE(V_03001C_SQ_TEX_VTX_VALID_TEXTURE),
      };
      unsigned slot;
      if (!terakan_cube_layer_count_slot(map, TERAKAN_RESOURCE_RANGE_MUTABLE_BASE + i, &slot))
         return false;
      terakan_cube_layer_count_set(counts, stage, slot,
                                   terakan_cube_layer_count_from_resource(descriptor));
   }
   struct cube_array_constants constants = {0};
   memcpy(constants.metadata + TERAKAN_CUBE_LAYER_COUNT_FIRST_DWORD, counts[stage],
          sizeof(counts[stage]));

   static nir_shader_compiler_options const options = {0};
   nir_builder b = nir_builder_init_simple_shader(stage, &options, "%s", name);
   struct glsl_type const * const type =
      storage ? glsl_image_type(GLSL_SAMPLER_DIM_CUBE, true, GLSL_TYPE_UINT)
              : glsl_texture_type(GLSL_SAMPLER_DIM_CUBE, true, GLSL_TYPE_FLOAT);
   nir_variable * const variable =
      nir_variable_create(b.shader, storage ? nir_var_image : nir_var_uniform,
                          glsl_array_type(type, cube_views, 0), "views");
   variable->data.binding = storage;
   nir_def * const push_constant =
      nir_load_push_constant(&b, 1, 32, nir_imm_int(&b, 0), .base = 0, .range = 4);
   nir_deref_instr * const deref =
      nir_build_deref_array(&b, nir_build_deref_var(&b, variable),
                            dynamic ? push_constant : nir_imm_int(&b, cube_queried_view));
   nir_def * const size =
      storage ? nir_image_deref_size(&b, 3, 32, &deref->def, nir_imm_int(&b, 0),
                                     .image_dim = GLSL_SAMPLER_DIM_CUBE, .image_array = true)
              : nir_txs(&b, .texture_deref = deref, .lod = nir_imm_int(&b, 0),
                        .dim = GLSL_SAMPLER_DIM_CUBE, .is_array = true,
                        .dest_type = nir_type_int32);
   nir_store_global(&b, size, nir_imm_int64(&b, 0));
   nir_store_global(&b, push_constant, nir_imm_int64(&b, 16));

   BITSET_DECLARE(resources, TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE) = {0};
   BITSET_DECLARE(uavs, TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE) = {0};
   BITSET_DECLARE(metadata, TERAKAN_RESOURCE_HW_COUNT_PIXEL_COMPUTE) = {0};
   uint32_t samplers = 0, push_constants = 0;
   uint16_t kcache = 0;
   terakan_nir_lower_bindings(b.shader, &layout, resources, &samplers, 0, uavs, metadata,
                              &push_constants, &kcache, false);

   nir_shader_instructions_pass(b.shader, substitute_constants, nir_metadata_control_flow,
                                &constants);
   nir_opt_constant_folding(b.shader);
   nir_opt_copy_prop(b.shader);
   nir_opt_constant_folding(b.shader);

   uint32_t const expected[3] = {cube_width, cube_width,
                                 view_cubes[storage][cube_queried_view]};
   bool passed = constants.array_size_queries == 0 &&
                 (kcache & (1u << TERAKAN_KCACHE_BUFFER_ROBUSTNESS_METADATA)) != 0;
   unsigned stores = 0;
   nir_foreach_block(block, b.impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr * const store = nir_instr_as_intrinsic(instr);
         if (store->intrinsic != nir_intrinsic_store_global || store->num_components != 3)
            continue;
         ++stores;
         for (unsigned i = 0; i < 3; ++i) {
            nir_scalar const value = nir_scalar_resolved(store->src[0].ssa, i);
            if (!nir_scalar_is_const(value) || nir_scalar_as_uint(value) != expected[i]) {
               fprintf(stderr, "FAIL: %s: component %u is %s%" PRIu64 ", expected %u\n", name, i,
                       nir_scalar_is_const(value) ? "" : "not constant ",
                       nir_scalar_is_const(value) ? nir_scalar_as_uint(value) : 0, expected[i]);
               passed = false;
            }
         }
      }
   }
   if (constants.array_size_queries != 0)
      fprintf(stderr, "FAIL: %s: the size query reads bank 15\n", name);
   ralloc_free(b.shader);
   return passed && stores == 1;
}

int
main(void)
{
   static struct image_size_case const cases[] = {
      {"one image", 0, 1, false},
      {"one image after a buffer", 1, 1, false},
      {"several images", 0, 3, false},
      {"several images after buffers", 2, 4, false},
      {"image array after a buffer", 1, 4, true},
   };

   glsl_type_singleton_init_or_ref();
   bool passed = true;
   for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i)
      passed &= run_case(&cases[i]);
   passed &= run_dimension_case("texel buffer", GLSL_SAMPLER_DIM_BUF,
                                VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
   passed &= run_dimension_case("multisampled image", GLSL_SAMPLER_DIM_MS,
                                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
   passed &= run_cube_array_case("sampled cube array", false, false);
   passed &= run_cube_array_case("sampled cube array, dynamic index", false, true);
   passed &= run_cube_array_case("storage cube array", true, false);
   passed &= run_cube_array_case("storage cube array, dynamic index", true, true);
   glsl_type_singleton_decref();
   return passed ? 0 : 1;
}
