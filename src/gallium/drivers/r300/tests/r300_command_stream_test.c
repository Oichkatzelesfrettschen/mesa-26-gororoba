/*
 * SPDX-License-Identifier: MIT
 *
 * Checks the packets that r300 submits for GL draws on the radeon no-op DRM
 * shim.  Every case covers state whose loss shows in the command stream, so it
 * needs no GPU.  RADEON_GPU_ID selects the chip and the argument the cases:
 * "swtcl" for a part without vertex hardware, "tcl" for a pre-R500 part with it.
 */
#include <dlfcn.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>

#include "util/u_math.h"

#include "r300_reg.h"

typedef void (*cs_observer)(const uint32_t *ib, uint32_t dwords);

#define REG_COUNT (0x8000 / 4)
#define MAX_DRAWS 32
#define MAX_PAYLOAD 16

struct draw {
   uint32_t op;
   uint32_t dwords;
   uint32_t payload[MAX_PAYLOAD];
   uint32_t vertex_arrays[4];
   uint32_t regs[REG_COUNT];
};

/* The winsys submits on its own thread; glFinish returns after the ioctl, so
 * the test reads these only between submissions. */
static uint32_t regs[REG_COUNT];
static uint32_t vertex_arrays[4];
static struct draw draws[MAX_DRAWS];
static unsigned draw_count;
static unsigned submissions;

static void
observe(const uint32_t *ib, uint32_t dwords)
{
   submissions++;
   for (uint32_t i = 0; i < dwords;) {
      const uint32_t header = ib[i++];
      const uint32_t type = header >> 30;
      const uint32_t count = ((header >> 16) & 0x3fff) + 1;

      if (type == 2)
         continue;
      if (type == 0) {
         const uint32_t reg = header & 0x1fff;
         const bool one_reg = header & (1u << 15);
         for (uint32_t j = 0; j < count && i + j < dwords; j++) {
            const uint32_t index = reg + (one_reg ? 0 : j);
            if (index < REG_COUNT)
               regs[index] = ib[i + j];
         }
      } else if (type == 3) {
         const uint32_t op = header & 0xff00;
         if (op == R300_PACKET3_3D_LOAD_VBPNTR) {
            for (uint32_t j = 0; j < count && j < 4 && i + j < dwords; j++)
               vertex_arrays[j] = ib[i + j];
         }
         if ((op == R300_PACKET3_3D_DRAW_VBUF_2 || op == R300_PACKET3_3D_DRAW_IMMD_2 ||
              op == R300_PACKET3_3D_DRAW_INDX_2) &&
             draw_count < MAX_DRAWS) {
            struct draw *draw = &draws[draw_count++];
            draw->op = op;
            draw->dwords = count;
            memset(draw->payload, 0, sizeof(draw->payload));
            for (uint32_t j = 0; j < count && j < MAX_PAYLOAD && i + j < dwords; j++)
               draw->payload[j] = ib[i + j];
            memcpy(draw->vertex_arrays, vertex_arrays, sizeof(vertex_arrays));
            memcpy(draw->regs, regs, sizeof(regs));
         }
      }
      i += count;
   }
}

#define GL_FUNCTIONS(X)                                                        \
   X(PFNGLACTIVETEXTUREPROC, ActiveTexture)                                    \
   X(PFNGLATTACHSHADERPROC, AttachShader)                                      \
   X(PFNGLBINDATTRIBLOCATIONPROC, BindAttribLocation)                          \
   X(PFNGLBINDBUFFERPROC, BindBuffer)                                          \
   X(PFNGLBINDFRAMEBUFFERPROC, BindFramebuffer)                                \
   X(PFNGLBUFFERDATAPROC, BufferData)                                          \
   X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, CheckFramebufferStatus)                  \
   X(PFNGLCOMPILESHADERPROC, CompileShader)                                    \
   X(PFNGLCOMPRESSEDTEXIMAGE2DPROC, CompressedTexImage2D)                      \
   X(PFNGLCREATEPROGRAMPROC, CreateProgram)                                    \
   X(PFNGLCREATESHADERPROC, CreateShader)                                      \
   X(PFNGLDRAWELEMENTSBASEVERTEXPROC, DrawElementsBaseVertex)                  \
   X(PFNGLENABLEVERTEXATTRIBARRAYPROC, EnableVertexAttribArray)                \
   X(PFNGLFRAMEBUFFERTEXTURE2DPROC, FramebufferTexture2D)                      \
   X(PFNGLGENBUFFERSPROC, GenBuffers)                                          \
   X(PFNGLGENFRAMEBUFFERSPROC, GenFramebuffers)                                \
   X(PFNGLGETPROGRAMIVPROC, GetProgramiv)                                      \
   X(PFNGLLINKPROGRAMPROC, LinkProgram)                                        \
   X(PFNGLSHADERSOURCEPROC, ShaderSource)                                      \
   X(PFNGLUSEPROGRAMPROC, UseProgram)                                          \
   X(PFNGLVERTEXATTRIB4FPROC, VertexAttrib4f)                                  \
   X(PFNGLVERTEXATTRIBPOINTERPROC, VertexAttribPointer)                        \
   X(void (GLAPIENTRY *)(GLenum, GLuint), BindTexture)                         \
   X(void (GLAPIENTRY *)(GLboolean, GLboolean, GLboolean, GLboolean), ColorMask) \
   X(void (GLAPIENTRY *)(GLenum, GLint, GLsizei), DrawArrays)                  \
   X(void (GLAPIENTRY *)(GLenum), Enable)                                      \
   X(void (GLAPIENTRY *)(void), Finish)                                        \
   X(void (GLAPIENTRY *)(GLsizei, GLuint *), GenTextures)                      \
   X(GLenum (GLAPIENTRY *)(void), GetError)                                    \
   X(void (GLAPIENTRY *)(GLenum, GLint *), GetIntegerv)                        \
   X(void (GLAPIENTRY *)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, \
                         const void *), TexImage2D)                            \
   X(void (GLAPIENTRY *)(GLenum, GLenum, GLfloat), TexParameterf)              \
   X(void (GLAPIENTRY *)(GLenum, GLenum, const GLfloat *), TexParameterfv)     \
   X(void (GLAPIENTRY *)(GLenum, GLenum, GLint), TexParameteri)                \
   X(void (GLAPIENTRY *)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, \
                         const void *), TexSubImage2D)                         \
   X(void (GLAPIENTRY *)(GLint, GLint, GLsizei, GLsizei), Viewport)

/* __typeof__ lets the table hold function pointer types that have no name. */
#define DECLARE(type, name) static __typeof__(type) gl##name##_p;
GL_FUNCTIONS(DECLARE)
#undef DECLARE

static __typeof__(eglGetPlatformDisplay) *egl_get_platform_display;
static __typeof__(eglInitialize) *egl_initialize;
static __typeof__(eglBindAPI) *egl_bind_api;
static __typeof__(eglCreateContext) *egl_create_context;
static __typeof__(eglMakeCurrent) *egl_make_current;
static __typeof__(eglGetProcAddress) *egl_get_proc_address;

static EGLDisplay display;
static int failures;

static void
expect(const char *what, bool ok)
{
   printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
   failures += !ok;
}

static bool
load_egl(void)
{
   void *lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
   if (!lib) {
      fprintf(stderr, "%s\n", dlerror());
      return false;
   }
   egl_get_platform_display = dlsym(lib, "eglGetPlatformDisplay");
   egl_initialize = dlsym(lib, "eglInitialize");
   egl_bind_api = dlsym(lib, "eglBindAPI");
   egl_create_context = dlsym(lib, "eglCreateContext");
   egl_make_current = dlsym(lib, "eglMakeCurrent");
   egl_get_proc_address = dlsym(lib, "eglGetProcAddress");
   return egl_get_platform_display && egl_initialize && egl_bind_api && egl_create_context &&
          egl_make_current && egl_get_proc_address;
}

static GLuint
new_texture(void)
{
   GLuint texture;
   glGenTextures_p(1, &texture);
   glBindTexture_p(GL_TEXTURE_2D, texture);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   return texture;
}

static const char plain_vs[] = "attribute vec4 pos; attribute vec4 extra; varying vec4 v;\n"
                               "void main() { gl_Position = pos; v = extra; }\n";
static const char size_vs[] = "attribute vec4 pos; attribute vec4 extra; varying vec4 v;\n"
                              "void main() { gl_Position = pos; v = extra; gl_PointSize = extra.x; }\n";
static const char plain_fs[] = "varying vec4 v; void main() { gl_FragColor = v; }\n";
static const char texture_fs[] = "uniform sampler2D s; varying vec4 v;\n"
                                 "void main() { gl_FragColor = texture2D(s, v.xy); }\n";

static const char modulate_fs[] = "uniform sampler2D s; varying vec4 v;\n"
                                  "void main() { gl_FragColor = texture2D(s, v.xy) * v.z; }\n";

static bool
use_program(const char *vs, const char *fs)
{
   const GLuint program = glCreateProgram_p();
   const char *sources[] = {vs, fs};
   const GLenum stages[] = {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER};
   for (int i = 0; i < 2; i++) {
      const GLuint shader = glCreateShader_p(stages[i]);
      glShaderSource_p(shader, 1, &sources[i], NULL);
      glCompileShader_p(shader);
      glAttachShader_p(program, shader);
   }
   glBindAttribLocation_p(program, 0, "pos");
   glBindAttribLocation_p(program, 1, "extra");
   glLinkProgram_p(program);
   GLint linked = GL_FALSE;
   glGetProgramiv_p(program, GL_LINK_STATUS, &linked);
   glUseProgram_p(program);
   return linked;
}

/* A new context with a 64x64 color texture bound and one array of positions.
 * The second attribute stays constant. */
static void
begin(const char *vs, const char *fs, unsigned vertices)
{
   EGLContext context = egl_create_context(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, NULL);
   if (context == EGL_NO_CONTEXT ||
       !egl_make_current(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
      fprintf(stderr, "no GL context\n");
      exit(1);
   }
#define LOAD(type, name) *(void **)&gl##name##_p = (void *)egl_get_proc_address("gl" #name);
   GL_FUNCTIONS(LOAD)
#undef LOAD

   GLuint framebuffer, buffer;
   const GLuint color = new_texture();
   glTexImage2D_p(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   glGenFramebuffers_p(1, &framebuffer);
   glBindFramebuffer_p(GL_FRAMEBUFFER, framebuffer);
   glFramebufferTexture2D_p(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
   glViewport_p(0, 0, 64, 64);

   float *positions = calloc(vertices, 2 * sizeof(float));
   for (unsigned i = 0; i < vertices; i++) {
      positions[2 * i] = i % 3 == 1 ? 1.0f : -1.0f;
      positions[2 * i + 1] = i % 3 == 2 ? 1.0f : -1.0f;
   }
   glGenBuffers_p(1, &buffer);
   glBindBuffer_p(GL_ARRAY_BUFFER, buffer);
   glBufferData_p(GL_ARRAY_BUFFER, vertices * 2 * sizeof(float), positions, GL_STATIC_DRAW);
   free(positions);
   glVertexAttribPointer_p(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
   glEnableVertexAttribArray_p(0);
   glVertexAttrib4f_p(1, 0.5f, 0.5f, 0.0f, 1.0f);

   if (glCheckFramebufferStatus_p(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
       !use_program(vs, fs)) {
      fprintf(stderr, "the framebuffer or the program is not usable\n");
      exit(1);
   }
   glFinish_p();
   /* A new context emits all its state with its first draw. */
   memset(regs, 0, sizeof(regs));
   memset(vertex_arrays, 0, sizeof(vertex_arrays));
   draw_count = 0;
   submissions = 0;
}

/* Submits and returns the last draw, or an empty one. */
static const struct draw *
submitted(const char *what)
{
   static const struct draw none;
   glFinish_p();
   if (glGetError_p() != GL_NO_ERROR || !draw_count) {
      printf("FAIL: %s: no draw reached the command stream\n", what);
      failures++;
      return &none;
   }
   return &draws[draw_count - 1];
}

static uint32_t
reg(const struct draw *draw, uint32_t offset)
{
   return draw->regs[offset / 4];
}

/* Vertices arrive in window coordinates when the CPU transforms them. */
static void
case_first_draw_viewport(void)
{
   begin(plain_vs, plain_fs, 3);
   glDrawArrays_p(GL_TRIANGLES, 0, 3);
   submitted("first draw");
   expect("the first draw reads window coordinates",
          draw_count && reg(&draws[0], R300_VAP_VTE_CNTL) == (R300_VTX_XY_FMT | R300_VTX_Z_FMT));
}

static void
case_point_size(void)
{
   begin(size_vs, plain_fs, 3);
   glEnable_p(GL_VERTEX_PROGRAM_POINT_SIZE);
   glDrawArrays_p(GL_POINTS, 0, 3);
   const struct draw *draw = submitted("points");
   if (!(reg(draw, R300_VAP_OUTPUT_VTX_FMT_0) & R300_VAP_OUTPUT_VTX_FMT_0__PT_SIZE_PRESENT)) {
      expect("the vertex carries a point size", false);
      return;
   }
   bool found = false;
   for (unsigned i = 0; i < 16; i++) {
      const uint32_t entry =
         reg(draw, R300_VAP_PROG_STREAM_CNTL_0 + (i / 2) * 4) >> (i % 2 ? 16 : 0);
      found |= ((entry >> R300_DST_VEC_LOC_SHIFT) & 0x1f) == 15;
      if (entry & R300_LAST_VEC)
         break;
   }
   expect("the point size goes to vertex location 15", found);
}

static void
case_lod_beyond_unsigned(void)
{
   static const uint8_t texels[16 * 16 * 4];
   begin(plain_vs, texture_fs, 3);
   new_texture();
   for (int level = 0; level < 5; level++)
      glTexImage2D_p(GL_TEXTURE_2D, level, GL_RGBA8, 16 >> level, 16 >> level, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, texels);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
   glTexParameterf_p(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, 4294967296.0f);
   glDrawArrays_p(GL_TRIANGLES, 0, 3);
   const struct draw *draw = submitted("maximum LOD");
   expect("a maximum LOD beyond the unsigned range keeps all levels",
          reg(draw, R300_TX_FORMAT0_0) >> 26 == 4);
}

static void
case_dxt1_border(void)
{
   static const uint8_t block[8];
   static const float border[4] = {1.0f, 0.0f, 0.0f, 0.0f};
   begin(plain_vs, texture_fs, 3);
   new_texture();
   glCompressedTexImage2D_p(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 0,
                            sizeof(block), block);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
   glTexParameterfv_p(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
   glDrawArrays_p(GL_TRIANGLES, 0, 3);
   const struct draw *draw = submitted("DXT1 border");
   expect("the border of an RGB DXT1 texture is opaque",
          reg(draw, R300_TX_BORDER_COLOR_0) == 0xffff0000u);
}

static void
case_masked_write(void)
{
   const uint32_t read_blend = R300_ALPHA_BLEND_ENABLE | R300_READ_ENABLE;
   begin(plain_vs, plain_fs, 3);
   glDrawArrays_p(GL_TRIANGLES, 0, 3);
   const struct draw *draw = submitted("full color mask");
   expect("a full color mask needs no destination read",
          !(reg(draw, R300_RB3D_CBLEND) & read_blend));
   glColorMask_p(GL_TRUE, GL_FALSE, GL_FALSE, GL_TRUE);
   glDrawArrays_p(GL_TRIANGLES, 0, 3);
   draw = submitted("partial color mask");
   expect("a partial color mask reads the destination",
          (reg(draw, R300_RB3D_CBLEND) & read_blend) == read_blend);
}

/* Every upload submits its copy.  The state tracker adds a flush for each fifth
 * of the budget: 8 for 24 MiB at 16 MiB, and 2 at the default of 64 MiB.  The
 * last flush makes the count safe to read, because the winsys submits on its
 * own thread. */
static void
case_upload_budget(void)
{
   const unsigned uploads = 24;
   const int size = 512;
   uint8_t *texels = calloc(size * size, 4);
   begin(plain_vs, plain_fs, 3);
   new_texture();
   glTexImage2D_p(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   glFinish_p();
   submissions = 0;
   for (unsigned i = 0; i < uploads; i++)
      glTexSubImage2D_p(GL_TEXTURE_2D, 0, 0, 0, size, size, GL_RGBA, GL_UNSIGNED_BYTE, texels);
   glFinish_p();
   printf("submissions for the upload: %u\n", submissions);
   expect("a large upload stays inside the budget", submissions >= uploads + 6);
   free(texels);
}

static void
case_immediate_index_bias(void)
{
   static const uint8_t bytes[] = {1, 2, 3};
   static const uint16_t words[] = {65533, 65534, 65535};
   begin(plain_vs, plain_fs, 70000);

   glDrawElementsBaseVertex_p(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, bytes, 300);
   const struct draw *draw = submitted("biased 8-bit indices");
   expect("biased 8-bit indices are sent as 32-bit words",
          draw->op == R300_PACKET3_3D_DRAW_INDX_2 && draw->dwords == 4 &&
          (draw->payload[0] & R300_VAP_VF_CNTL__INDEX_SIZE_32bit) &&
          draw->payload[1] == 301 && draw->payload[2] == 302 && draw->payload[3] == 303);

   glDrawElementsBaseVertex_p(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, words, 1000);
   draw = submitted("biased 16-bit indices");
   expect("biased 16-bit indices keep values above 65535",
          draw->op == R300_PACKET3_3D_DRAW_INDX_2 && draw->dwords == 4 &&
          (draw->payload[0] & R300_VAP_VF_CNTL__INDEX_SIZE_32bit) &&
          draw->payload[1] == 66533 && draw->payload[2] == 66534 && draw->payload[3] == 66535);
}

/* The array starts 50 vertices into its buffer, so a bias of -50 moves it to
 * the start and leaves the indices alone.  The constant attribute has a stride
 * of 0 and does not limit that. */
static void
case_negative_bias_with_constant_attribute(void)
{
   uint16_t indices[12];
   GLuint buffer;
   begin(plain_vs, plain_fs, 256);
   for (unsigned i = 0; i < 12; i++)
      indices[i] = 100 + i;
   glGenBuffers_p(1, &buffer);
   glBindBuffer_p(GL_ELEMENT_ARRAY_BUFFER, buffer);
   glBufferData_p(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
   glVertexAttribPointer_p(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)(50 * 2 * sizeof(float)));
   glDrawElementsBaseVertex_p(GL_TRIANGLES, 12, GL_UNSIGNED_SHORT, NULL, -50);
   const struct draw *draw = submitted("negative index bias");
   expect("a negative index bias draws with a constant attribute",
          draw->op == R300_PACKET3_3D_DRAW_INDX_2);
   expect("the bias moves the position array to the start of its buffer",
          (draw->vertex_arrays[0] & 0x1f) == 2 &&
             (draw->vertex_arrays[1] & 0xffff) == 0x0202 && draw->vertex_arrays[2] == 0);
   expect("the constant attribute keeps a stride of 0",
          (draw->vertex_arrays[1] >> 24) == 0 && (draw->vertex_arrays[1] >> 16) == 4);
}

#define NPOT_LEVELS 4

static GLuint
npot_texture(int width, int height)
{
   uint8_t *texels = calloc(width * height, 4);
   const GLuint texture = new_texture();
   for (int level = 0; level < NPOT_LEVELS; level++)
      glTexImage2D_p(GL_TEXTURE_2D, level, GL_RGBA8, width >> level, height >> level, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, texels);
   free(texels);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, NPOT_LEVELS - 1);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
   /* The state tracker copies the texture into its final storage at the first
    * draw. The default repeat mode keeps the option out of that draw. */
   glDrawArrays_p(GL_TRIANGLES, 0, 3);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   return texture;
}

/* Draws once and returns that draw. The count holds it and the draws that the
 * driver puts before it. */
static const struct draw *
sampled_draw(const char *what, unsigned *count)
{
   glFinish_p();
   draw_count = 0;
   glDrawArrays_p(GL_TRIANGLES, 0, 3);
   const struct draw *draw = submitted(what);
   *count = draw_count;
   return draw;
}

static bool
samples(const struct draw *draw, unsigned width, unsigned height, unsigned levels)
{
   const uint32_t format0 = reg(draw, R300_TX_FORMAT0_0);
   const uint32_t mipmap = reg(draw, R300_TX_FILTER0_0) & R300_TX_MIN_FILTER_MIP_MASK;
   const uint32_t filter = levels ? R300_TX_MIN_FILTER_MIP_LINEAR : R300_TX_MIN_FILTER_MIP_NONE;
   const bool match = (format0 & 0x7ff) == width - 1 &&
                      ((format0 >> 11) & 0x7ff) == height - 1 &&
                      (format0 >> 26 & 0xf) == levels && mipmap == filter;
   if (!match)
      printf("samples %ux%u, %u more levels, mip filter 0x%x\n", (format0 & 0x7ff) + 1,
             ((format0 >> 11) & 0x7ff) + 1, format0 >> 26 & 0xf, mipmap);
   return match;
}

/* The fragment constants hold the scale 640/1024 and 480/512 in the 24-bit
 * float format of the chip. */
static bool
scales_coordinates(const struct draw *draw)
{
   for (unsigned i = 0; i < 32; i++) {
      if (reg(draw, R300_PFS_PARAM_0_X + 16 * i) == 0x3e4000 &&
          reg(draw, R300_PFS_PARAM_0_X + 16 * i + 4) == 0x3ee000)
         return true;
   }
   return false;
}

/* RADEON_DEBUG=npotmip draws the levels of a clamped NPOT texture into a
 * power-of-two copy and samples that. Without it, every case takes level zero
 * of the texture itself. */
static void
case_npot_mipmaps(bool option, bool tcl)
{
   static const uint8_t texel[4];
   const unsigned copies = option ? NPOT_LEVELS : 0;
   const unsigned width = option ? 1024 : 640, height = option ? 512 : 480;
   const unsigned levels = option ? NPOT_LEVELS - 1 : 0;
   const struct draw *draw;
   unsigned count;
   GLint bound;

   begin(plain_vs, texture_fs, 3);
   glGetIntegerv_p(GL_FRAMEBUFFER_BINDING, &bound);
   const GLuint texture = npot_texture(640, 480);

   draw = sampled_draw("NPOT texture", &count);
   expect("a 640x480 texture samples the expected store", samples(draw, width, height, levels));
   expect("the first draw fills the copy once per level", count == copies + 1);
   expect("the shader scales its coordinates only for the copy",
          scales_coordinates(draw) == option);
   if (option && tcl) {
      /* The rectangle of the blitter carries its texture coordinates here. */
      bool full = true;
      for (unsigned level = 0; level < NPOT_LEVELS && level < draw_count; level++) {
         const struct draw *copy = &draws[level];
         const float s = uif(reg(copy, R300_GA_POINT_S1)), t = uif(reg(copy, R300_GA_POINT_T0));
         const float s0 = uif(reg(copy, R300_GA_POINT_S0)), t1 = uif(reg(copy, R300_GA_POINT_T1));
         const uint32_t size = reg(copy, R300_GA_POINT_SIZE);
         printf("level %u: s %g to %g, t %g to %g, point 0x%08x\n", level, s0, s, t, t1, size);
         full &= fmaxf(s0, s) == 1024.0f / 640 && fminf(s0, s) == 0 &&
                 fmaxf(t, t1) == 512.0f / 480 && fminf(t, t1) == 0 &&
                 size == ((512 >> level) * 6 | (1024 >> level) * 6 << 16);
      }
      expect("each level fills its level of the copy with one scale", full);
   }

   draw = sampled_draw("NPOT texture again", &count);
   expect("a draw without a write keeps the copy",
          count == 1 && samples(draw, width, height, levels));

   glTexSubImage2D_p(GL_TEXTURE_2D, 1, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
   draw = sampled_draw("NPOT texture after an upload", &count);
   expect("an upload to one level renews the copy",
          count == copies + 1 && samples(draw, width, height, levels));

   GLuint target;
   glGenFramebuffers_p(1, &target);
   glBindFramebuffer_p(GL_FRAMEBUFFER, target);
   glFramebufferTexture2D_p(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
   new_texture();
   glTexImage2D_p(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   sampled_draw("draw into the NPOT texture", &count);
   glBindFramebuffer_p(GL_FRAMEBUFFER, bound);
   glBindTexture_p(GL_TEXTURE_2D, texture);
   draw = sampled_draw("NPOT texture after rendering", &count);
   expect("rendering to the texture renews the copy",
          count == copies + 1 && samples(draw, width, height, levels));

   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
   draw = sampled_draw("NPOT texture with repeat", &count);
   expect("repeat addressing samples the texture itself",
          count == 1 && samples(draw, 640, 480, 0));

   npot_texture(644, 480);
   draw = sampled_draw("NPOT texture with an odd reduction", &count);
   expect("a width that is no multiple of 8 samples the texture itself",
          count == 1 && samples(draw, 644, 480, 0));
}

/* The multiply writes the color itself, so one ALU instruction is enough. */
static void
case_modulate_length(void)
{
   begin(plain_vs, modulate_fs, 3);
   new_texture();
   glTexImage2D_p(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA,
                  GL_UNSIGNED_BYTE, NULL);
   glTexParameteri_p(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   regs[R300_US_CODE_ADDR_3 / 4] = ~0u;
   glDrawArrays_p(GL_TRIANGLES, 0, 3);
   const uint32_t code = reg(submitted("modulated texture"), R300_US_CODE_ADDR_3);
   const uint32_t size = (code & R300_ALU_SIZE_MASK) >> R300_ALU_SIZE_SHIFT;
   printf("modulated texture: %u ALU instructions\n", size + 1);
   expect("a modulated texture takes one ALU instruction", size == 0);
}

int
main(int argc, char **argv)
{
   setvbuf(stdout, NULL, _IOLBF, 0);
   const bool tcl = argc >= 2 && !strcmp(argv[1], "tcl");
   const bool npot = argc == 3 && !strcmp(argv[2], "npot");
   if (argc < 2 || argc > 3 || (!tcl && strcmp(argv[1], "swtcl")) || (argc == 3 && !npot)) {
      fprintf(stderr, "usage: %s swtcl|tcl [npot]\n", argv[0]);
      return 2;
   }

   void (*set_observer)(cs_observer) =
      dlsym(RTLD_DEFAULT, "drm_shim_test_radeon_observe_cs");
   if (!set_observer) {
      fprintf(stderr, "the radeon no-op shim is not loaded\n");
      return 1;
   }
   if (!load_egl())
      return 1;
   display = egl_get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
   if (display == EGL_NO_DISPLAY || !egl_initialize(display, NULL, NULL) ||
       !egl_bind_api(EGL_OPENGL_API)) {
      fprintf(stderr, "no EGL display\n");
      return 1;
   }
   set_observer(observe);

   if (npot) {
      const char *debug = getenv("RADEON_DEBUG");
      case_npot_mipmaps(debug && strstr(debug, "npotmip"), tcl);
      printf("%d failed\n", failures);
      return failures != 0;
   }

   if (tcl) {
      case_immediate_index_bias();
      case_negative_bias_with_constant_attribute();
   } else {
      case_first_draw_viewport();
      case_point_size();
   }
   case_lod_beyond_unsigned();
   case_dxt1_border();
   case_masked_write();
   case_upload_budget();
   case_modulate_length();

   printf("%d failed\n", failures);
   return failures != 0;
}
