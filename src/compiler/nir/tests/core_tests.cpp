/*
 * Copyright © 2018 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

#include "nir_test.h"
#include "nir_constant_expressions.h"

namespace {

class nir_core_test : public nir_test {
protected:
   nir_core_test()
      : nir_test::nir_test("nir_core_test")
   {
   }

   bool shader_contains_def(nir_def *def);
};

struct contains_def_state {
   nir_def *def;
   bool found;
};

static bool
contains_def_cb(nir_def *def, void *_state)
{
   struct contains_def_state *state = (struct contains_def_state *)_state;
   if (def == state->def)
      state->found = true;

   return true;
}

bool
nir_core_test::shader_contains_def(nir_def *def)
{
   nir_foreach_block(block, b->impl) {
      nir_foreach_instr(instr, block) {
         struct contains_def_state state = {
            def, false
         };
         nir_foreach_def(instr, contains_def_cb, &state);
         if (state.found)
            return true;
      }
   }
   return false;
}

TEST_F(nir_core_test, nir_instr_free_and_dce_test)
{
   nir_def *zero = nir_imm_int(b, 0);
   nir_def *one = nir_imm_int(b, 1);
   nir_def *add01 = nir_iadd(b, zero, one);
   nir_def *add11 = nir_iadd(b, one, one);

   nir_cursor c = nir_instr_free_and_dce(nir_def_instr(add01));
   ASSERT_FALSE(shader_contains_def(add01));
   ASSERT_TRUE(shader_contains_def(add11));
   ASSERT_FALSE(shader_contains_def(zero));
   ASSERT_TRUE(shader_contains_def(one));

   ASSERT_TRUE(nir_cursors_equal(c, nir_before_def(add11)));

   nir_validate_shader(b->shader, "after remove_and_dce");
}

TEST_F(nir_core_test, nir_instr_free_and_dce_all_test)
{
   nir_def *one = nir_imm_int(b, 1);
   nir_def *add = nir_iadd(b, one, one);

   nir_cursor c = nir_instr_free_and_dce(nir_def_instr(add));
   ASSERT_FALSE(shader_contains_def(add));
   ASSERT_FALSE(shader_contains_def(one));

   ASSERT_TRUE(nir_cursors_equal(c, nir_before_impl(b->impl)));

   nir_validate_shader(b->shader, "after remove_and_dce");
}

TEST_F(nir_core_test, nir_instr_free_and_dce_multiple_src_test)
{
   nir_def *one = nir_imm_int(b, 1);
   nir_def *add = nir_iadd(b, one, one);

   /* This risks triggering removing add multiple times, which can segfault in
    * nir_instr_remove for instructions with srcs. */
   nir_def *add2 = nir_iadd(b, add, add);

   nir_cursor c = nir_instr_free_and_dce(nir_def_instr(add2));
   ASSERT_FALSE(shader_contains_def(add2));
   ASSERT_FALSE(shader_contains_def(add));
   ASSERT_FALSE(shader_contains_def(one));

   ASSERT_TRUE(nir_cursors_equal(c, nir_before_impl(b->impl)));

   nir_validate_shader(b->shader, "after remove_and_dce");
}

TEST(nir_constant_expressions_test, float_to_int_range)
{
   static const struct {
      nir_op op;
      unsigned src_bit_size;
      double value;
      bool poison;
      int64_t result;
   } cases[] = {
      {nir_op_f2i8, 32, -128.9, false, INT8_MIN},
      {nir_op_f2i8, 32, -129.0, true},
      {nir_op_f2i8, 32, 127.9, false, INT8_MAX},
      {nir_op_f2i8, 32, 128.0, true},
      {nir_op_f2i32, 64, -2147483648.9, false, INT32_MIN},
      {nir_op_f2u8, 32, -0.9, false, 0},
      {nir_op_f2u8, 32, -1.0, true},
   };

   for (const auto &c : cases) {
      const unsigned dst_bit_size = nir_alu_type_get_type_size(nir_op_infos[c.op].output_type);
      nir_const_value src = nir_const_value_for_float(c.value, c.src_bit_size);
      nir_const_value *srcs[] = {&src};
      nir_const_value dst = {};
      uint16_t poison = 0;

      nir_eval_const_opcode(c.op, &dst, &poison, 1, c.src_bit_size, srcs, 0);

      SCOPED_TRACE(testing::Message() << nir_op_infos[c.op].name << "(" << c.value << ")");
      EXPECT_EQ(poison != 0, c.poison);
      if (!c.poison) {
         EXPECT_EQ(nir_const_value_as_int(dst, dst_bit_size), c.result);
      }
   }
}

/* A Vulkan shader can declare a texture and a sampler on their own, so a
 * binding array has one of four opaque types.
 */
TEST_F(nir_core_test, chase_binding_keeps_array_index)
{
   const struct {
      const char *name;
      const glsl_type *type;
      nir_variable_mode mode;
   } cases[] = {
      {"texture", glsl_texture_type(GLSL_SAMPLER_DIM_2D, false, GLSL_TYPE_FLOAT), nir_var_uniform},
      {"sampler", glsl_bare_sampler_type(), nir_var_uniform},
      {"combined", glsl_sampler_type(GLSL_SAMPLER_DIM_2D, false, false, GLSL_TYPE_FLOAT),
       nir_var_uniform},
      {"image", glsl_image_type(GLSL_SAMPLER_DIM_2D, false, GLSL_TYPE_FLOAT), nir_var_image},
   };

   for (const auto &c : cases) {
      SCOPED_TRACE(c.name);
      nir_variable *var =
         nir_variable_create(b->shader, c.mode, glsl_array_type(c.type, 4, 0), c.name);
      var->data.descriptor_set = 1;
      var->data.binding = 3;
      nir_deref_instr *deref =
         nir_build_deref_array_imm(b, nir_build_deref_var(b, var), 2);

      nir_binding binding = nir_chase_binding(nir_src_for_ssa(&deref->def));
      ASSERT_TRUE(binding.success);
      EXPECT_EQ(binding.desc_set, 1u);
      EXPECT_EQ(binding.binding, 3u);
      ASSERT_EQ(binding.num_indices, 1u);
      EXPECT_EQ(nir_src_as_uint(binding.indices[0]), 2u);
   }
}

}
