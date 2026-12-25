/*
 * SPDX-License-Identifier: MIT
 *
 * Oracle for the gl_FrontFacing output the draw module injects for a driver
 * whose rasterizer has no face bit (draw_enable_frontface_injection, used by
 * r300 on software-TCL parts).
 *
 * A capture stage at the end of the primitive pipeline records what the driver
 * would emit.  The injected value is the complement of gl_FrontFacing, so 0.0
 * is front-facing.  The cases pin six facts:
 *
 * 1. Points and lines request the pipeline and arrive front-facing.
 * 2. Triangles keep the face their winding gives.
 * 3. The vertex stride of the first draw already holds the face, so the
 *    injection leaves the next vertex alone.
 * 4. Sprite coordinates of an expanded point take a slot of their own.
 * 5. A vertex shader with more outputs moves the face past its last output.
 * 6. A change of primitive type flushes the pipeline and drops the extra
 *    outputs, and the next draw still sizes its vertices for the face.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"

#include "frontend/sw_winsys.h"
#include "softpipe/sp_public.h"
#include "sw/null/null_sw_winsys.h"

#include "compiler/glsl_types.h"
#include "nir.h"
#include "nir_builder.h"

#include "util/ralloc.h"
#include "util/u_math.h"

#include "draw/draw_context.h"
#include "draw/draw_pipe.h"
#include "draw/draw_private.h"
#include "draw/draw_vs.h"

static unsigned g_fail;

#define CHECK(cond, name)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   - %s\n", (name));                                      \
      } else {                                                                 \
         printf("  FAIL - %s\n", (name));                                      \
         g_fail++;                                                             \
      }                                                                        \
   } while (0)

#define MAX_CAPTURED_VERTS 32

struct capture_stage {
   struct draw_stage stage;
   unsigned num_verts;
   bool have_face;
   bool sprite_aliases_face;
   bool stride_holds_outputs;
   uintptr_t last_point;
   float face[MAX_CAPTURED_VERTS];
   float generic[MAX_CAPTURED_VERTS];
   bool headers_intact;
   float sprite_sum;
};

static void
capture(struct draw_stage *stage, struct prim_header *header, unsigned nr)
{
   struct capture_stage *cap = (struct capture_stage *)stage;
   const struct draw_context *draw = stage->draw;
   const int face = draw_find_shader_output_location(draw, VARYING_SLOT_FACE);
   const int sprite = draw_find_shader_output_location(draw, VARYING_SLOT_PNTC);
   /* The last generic the vertex shader writes carries the vertex tag. */
   const unsigned generic = draw->vs.vertex_shader->info.num_outputs - 1;

   if (face >= 0 && face == sprite)
      cap->sprite_aliases_face = true;

   /* A point reaches this stage in the vertex buffer of the middle end; the
    * flat-shade stage copies lines and triangles into roomier storage. */
   if (nr == 1) {
      const uintptr_t vertex = (uintptr_t)header->v[0];
      const size_t needed = sizeof(struct vertex_header) +
         draw_total_vs_outputs(draw) * 4 * sizeof(float);
      if (cap->last_point && vertex - cap->last_point < needed)
         cap->stride_holds_outputs = false;
      cap->last_point = vertex;
   }

   for (unsigned i = 0; i < nr && cap->num_verts < MAX_CAPTURED_VERTS; i++) {
      const struct vertex_header *v = header->v[i];
      cap->have_face = face >= 0;
      cap->face[cap->num_verts] = face >= 0 ? v->data[face][0] : -1.0f;
      cap->generic[cap->num_verts] = v->data[generic][0];
      /* The edge flag opens the vertex header, where a face written past the
       * stride of the vertex before it would land. */
      if (!v->edgeflag)
         cap->headers_intact = false;
      if (sprite >= 0)
         cap->sprite_sum += v->data[sprite][0] + v->data[sprite][1];
      cap->num_verts++;
   }
}

static void
capture_point(struct draw_stage *stage, struct prim_header *header)
{
   capture(stage, header, 1);
}

static void
capture_line(struct draw_stage *stage, struct prim_header *header)
{
   capture(stage, header, 2);
}

static void
capture_tri(struct draw_stage *stage, struct prim_header *header)
{
   capture(stage, header, 3);
}

static void
capture_flush(struct draw_stage *stage, unsigned flags)
{
}

static void
capture_reset_stipple(struct draw_stage *stage)
{
}

static void
capture_destroy(struct draw_stage *stage)
{
}

static nir_variable *
add_io(nir_builder *b, nir_variable_mode mode, const struct glsl_type *type,
       unsigned slot, unsigned location)
{
   nir_variable *v = nir_variable_create(b->shader, mode, type, "io");
   v->data.location = location;
   v->data.driver_location = slot;
   if (mode == nir_var_shader_in)
      b->shader->num_inputs = MAX2(b->shader->num_inputs, slot + 1);
   else
      b->shader->num_outputs = MAX2(b->shader->num_outputs, slot + 1);
   return v;
}

/* Position from input 0; num_generics copies of input 1. */
static struct draw_vertex_shader *
create_vs(struct draw_context *draw, unsigned num_generics)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, draw->pipe->screen->nir_options[MESA_SHADER_VERTEX],
      "vs");
   nir_def *pos = nir_load_var(
      &b, add_io(&b, nir_var_shader_in, glsl_vec4_type(), 0,
                 VERT_ATTRIB_GENERIC0));
   nir_def *tag = nir_load_var(
      &b, add_io(&b, nir_var_shader_in, glsl_vec4_type(), 1,
                 VERT_ATTRIB_GENERIC1));
   nir_store_var(&b, add_io(&b, nir_var_shader_out, glsl_vec4_type(), 0,
                            VARYING_SLOT_POS), pos, 0xf);
   for (unsigned i = 0; i < num_generics; i++) {
      nir_store_var(&b, add_io(&b, nir_var_shader_out, glsl_vec4_type(), 1 + i,
                               VARYING_SLOT_VAR0 + i), tag, 0xf);
   }

   struct pipe_shader_state state = { .type = PIPE_SHADER_IR_NIR };
   state.ir.nir = b.shader;
   return draw_create_vertex_shader(draw, &state);
}

static struct draw_fragment_shader *
create_fs(struct draw_context *draw, bool face, bool sprite)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT,
      draw->pipe->screen->nir_options[MESA_SHADER_FRAGMENT], "fs");
   nir_def *color = nir_imm_vec4(&b, 0.0f, 0.0f, 0.0f, 1.0f);
   if (face) {
      color = nir_bcsel(&b, nir_load_front_face(&b, 1), color,
                        nir_imm_vec4(&b, 1.0f, 0.0f, 0.0f, 1.0f));
   }
   if (sprite) {
      nir_def *coord = nir_load_var(
         &b, add_io(&b, nir_var_shader_in, glsl_vec2_type(), 0,
                    VARYING_SLOT_PNTC));
      color = nir_fadd(&b, color, nir_pad_vec4(&b, coord));
   }
   nir_store_var(&b, add_io(&b, nir_var_shader_out, glsl_vec4_type(), 0,
                            FRAG_RESULT_DATA0), color, 0xf);
   nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));

   struct pipe_shader_state state = { .type = PIPE_SHADER_IR_NIR };
   state.ir.nir = b.shader;
   struct draw_fragment_shader *fs = draw_create_fragment_shader(draw, &state);
   ralloc_free(b.shader);
   return fs;
}

static void
run_draw_without_flush(struct draw_context *draw, struct capture_stage *cap,
                       enum mesa_prim mode, unsigned start, unsigned count)
{
   const struct pipe_draw_info info = {
      .mode = mode,
      .instance_count = 1,
      .max_index = ~0u,
   };
   const struct pipe_draw_start_count_bias range = {
      .start = start, .count = count,
   };

   cap->num_verts = 0;
   cap->have_face = false;
   cap->sprite_aliases_face = false;
   cap->stride_holds_outputs = true;
   cap->last_point = 0;
   cap->sprite_sum = 0.0f;
   cap->headers_intact = true;
   draw_vbo(draw, &info, 0, NULL, &range, 1, 0);
}

static void
run_draw(struct draw_context *draw, struct capture_stage *cap,
         enum mesa_prim mode, unsigned start, unsigned count)
{
   run_draw_without_flush(draw, cap, mode, start, count);
   draw_flush(draw);
}

/* Every captured vertex carries the face value and a tag of the input. */
static bool
all_verts(const struct capture_stage *cap, unsigned count, float face)
{
   if (cap->num_verts != count || !cap->have_face)
      return false;
   for (unsigned i = 0; i < count; i++) {
      if (cap->face[i] != face || cap->generic[i] < 10.0f ||
          cap->generic[i] > 15.0f)
         return false;
   }
   return true;
}

static void
run_cases(struct draw_context *draw)
{
   /* Two triangles of opposite winding; the tag counts the vertices from 10. */
   static const float verts[6][8] = {
      { 0.0f, 0.0f, 0.0f, 1.0f, 10.0f },
      { 0.5f, 0.0f, 0.0f, 1.0f, 11.0f },
      { 0.0f, 0.5f, 0.0f, 1.0f, 12.0f },
      { 0.0f, 0.0f, 0.0f, 1.0f, 13.0f },
      { 0.0f, 0.5f, 0.0f, 1.0f, 14.0f },
      { 0.5f, 0.0f, 0.0f, 1.0f, 15.0f },
   };
   const struct pipe_vertex_buffer vb = {
      .is_user_buffer = true,
      .buffer.user = verts,
   };
   const struct pipe_vertex_element elements[2] = {
      { .src_offset = 0, .src_stride = sizeof(verts[0]),
        .src_format = PIPE_FORMAT_R32G32B32A32_FLOAT },
      { .src_offset = 16, .src_stride = sizeof(verts[0]),
        .src_format = PIPE_FORMAT_R32G32B32A32_FLOAT },
   };
   const struct pipe_viewport_state viewport = {
      .scale = { 1.0f, 1.0f, 1.0f },
      .swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X,
      .swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y,
      .swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z,
      .swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W,
   };
   struct pipe_rasterizer_state rast = {
      .line_width = 1.0f,
      .point_size = 4.0f,
   };
   struct capture_stage cap = {
      .stage = {
         .draw = draw,
         .name = "capture",
         .point = capture_point,
         .line = capture_line,
         .tri = capture_tri,
         .flush = capture_flush,
         .reset_stipple_counter = capture_reset_stipple,
         .destroy = capture_destroy,
      },
   };

   struct draw_vertex_shader *vs = create_vs(draw, 1);
   struct draw_vertex_shader *wide_vs = create_vs(draw, 3);
   struct draw_fragment_shader *plain_fs = create_fs(draw, false, false);
   struct draw_fragment_shader *face_fs = create_fs(draw, true, false);
   struct draw_fragment_shader *sprite_fs = create_fs(draw, true, true);
   if (!vs || !wide_vs || !plain_fs || !face_fs || !sprite_fs) {
      CHECK(false, "the test shaders compile");
      return;
   }

   draw_set_rasterize_stage(draw, &cap.stage);
   draw_set_viewport_states(draw, 0, 1, &viewport);
   draw_set_vertex_buffers(draw, 1, &vb);
   draw_set_vertex_elements(draw, 2, elements);
   draw_set_mapped_vertex_buffer(draw, 0, verts, sizeof(verts));
   draw_wide_line_threshold(draw, 10000000.0f);
   draw_wide_point_threshold(draw, 10000000.0f);
   draw_set_rasterizer_state(draw, &rast, NULL);
   draw_bind_vertex_shader(draw, vs);
   draw_enable_frontface_injection(draw, true);

   draw_bind_fragment_shader(draw, plain_fs);
   CHECK(!draw_need_pipeline(draw, &rast, MESA_PRIM_POINTS) &&
         !draw_need_pipeline(draw, &rast, MESA_PRIM_LINES),
         "points and lines bypass the pipeline without a face reader");

   draw_bind_fragment_shader(draw, face_fs);
   CHECK(draw_need_pipeline(draw, &rast, MESA_PRIM_POINTS) &&
         draw_need_pipeline(draw, &rast, MESA_PRIM_LINES),
         "points and lines take the pipeline for a face reader");

   run_draw(draw, &cap, MESA_PRIM_POINTS, 0, 6);
   CHECK(all_verts(&cap, 6, 0.0f), "points arrive front-facing");
   CHECK(cap.stride_holds_outputs,
         "the first draw sizes its vertices for the face");

   run_draw(draw, &cap, MESA_PRIM_LINES, 0, 6);
   CHECK(all_verts(&cap, 6, 0.0f), "lines arrive front-facing");

   run_draw(draw, &cap, MESA_PRIM_LINE_STRIP, 0, 3);
   CHECK(all_verts(&cap, 4, 0.0f), "a line strip arrives front-facing");

   run_draw(draw, &cap, MESA_PRIM_TRIANGLES, 0, 3);
   CHECK(all_verts(&cap, 3, 0.0f), "a front-facing triangle keeps its face");
   run_draw(draw, &cap, MESA_PRIM_TRIANGLES, 3, 3);
   CHECK(all_verts(&cap, 3, 1.0f), "a back-facing triangle keeps its face");

   run_draw(draw, &cap, MESA_PRIM_LINES, 0, 2);
   CHECK(all_verts(&cap, 2, 0.0f),
         "a line after a back-facing triangle arrives front-facing");

   draw_bind_vertex_shader(draw, wide_vs);
   run_draw(draw, &cap, MESA_PRIM_LINES, 0, 6);
   CHECK(all_verts(&cap, 6, 0.0f) &&
         draw_find_shader_output_location(draw, VARYING_SLOT_FACE) ==
            (int)wide_vs->info.num_outputs,
         "the face follows the last output of a larger vertex shader");
   draw_bind_vertex_shader(draw, vs);

   /* r300 expands every point: a zero threshold sends each one through the
    * wide-point stage, which adds the sprite coordinate output. */
   rast.point_quad_rasterization = 1;
   draw_wide_point_threshold(draw, 0.0f);
   draw_set_rasterizer_state(draw, &rast, NULL);
   draw_bind_fragment_shader(draw, sprite_fs);
   for (unsigned pass = 0; pass < 2; pass++) {
      run_draw(draw, &cap, MESA_PRIM_POINTS, 0, 2);
      CHECK(all_verts(&cap, 12, 0.0f), "expanded points arrive front-facing");
      CHECK(!cap.sprite_aliases_face && cap.sprite_sum == 12.0f,
            "expanded points keep their sprite coordinates");
   }

   draw_bind_vertex_shader(draw, wide_vs);
   draw_bind_fragment_shader(draw, face_fs);
   run_draw_without_flush(draw, &cap, MESA_PRIM_LINES, 0, 2);
   run_draw(draw, &cap, MESA_PRIM_POINTS, 0, 4);
   CHECK(all_verts(&cap, 24, 0.0f) && cap.headers_intact,
         "points that follow a line without a state change keep their vertices");
   draw_bind_vertex_shader(draw, vs);

   draw_bind_fragment_shader(draw, NULL);
   draw_bind_vertex_shader(draw, NULL);
   draw_delete_fragment_shader(draw, plain_fs);
   draw_delete_fragment_shader(draw, face_fs);
   draw_delete_fragment_shader(draw, sprite_fs);
   draw_delete_vertex_shader(draw, vs);
   draw_delete_vertex_shader(draw, wide_vs);
   draw->pipe->bind_rasterizer_state(draw->pipe, NULL);
}

int
main(void)
{
   setenv("DRAW_USE_LLVM", "0", 1);

   struct sw_winsys *winsys = null_sw_create();
   struct pipe_screen *screen = winsys ? softpipe_create_screen(winsys) : NULL;
   struct pipe_context *pipe =
      screen ? screen->context_create(screen, NULL, 0) : NULL;
   struct draw_context *draw = pipe ? draw_create(pipe) : NULL;
   if (!draw) {
      printf("FAILURE: the headless softpipe draw context is unavailable\n");
      return 1;
   }
   glsl_type_singleton_init_or_ref();

   run_cases(draw);

   draw_destroy(draw);
   pipe->destroy(pipe);
   screen->destroy(screen);
   glsl_type_singleton_decref();

   printf("\n%s: %u failures\n", g_fail ? "FAILURE" : "SUCCESS", g_fail);
   return g_fail ? 1 : 0;
}
