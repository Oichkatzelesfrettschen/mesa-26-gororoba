/* SPDX-License-Identifier: MIT */

/* Lowers imageSize in a compute shader and resolves each query through the
 * SET_RESOURCE packets that dispatch writes for the same bindings. */

#include "nir/terakan_nir.h"
#include "terakan_compute_resource.h"
#include "terakan_descriptor_set_layout.h"
#include "terakan_pipeline_layout.h"

#include "nir_builder.h"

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
   glsl_type_singleton_decref();
   return passed ? 0 : 1;
}
