/*
 * SPDX-License-Identifier: MIT
 *
 * Reads the graphics reset status of GL contexts on the radeon no-op DRM shim.
 *
 * GL_ARB_robustness: a completed reset is reported and later reads as no error,
 * so an application knows when it can create a new context.  A status that
 * keeps repeating means the reset is not complete, which is the lasting state of
 * a GPU that the kernel has parked.
 */
#include <dlfcn.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>

#define EGL_FUNCTIONS(X)                                                       \
   X(PFNEGLGETERRORPROC, eglGetError)                                          \
   X(PFNEGLGETPLATFORMDISPLAYPROC, eglGetPlatformDisplay)                      \
   X(PFNEGLINITIALIZEPROC, eglInitialize)                                      \
   X(PFNEGLBINDAPIPROC, eglBindAPI)                                            \
   X(PFNEGLCREATECONTEXTPROC, eglCreateContext)                                \
   X(PFNEGLMAKECURRENTPROC, eglMakeCurrent)                                    \
   X(PFNEGLGETPROCADDRESSPROC, eglGetProcAddress)                              \
   X(PFNEGLDESTROYCONTEXTPROC, eglDestroyContext)                              \
   X(PFNEGLTERMINATEPROC, eglTerminate)

#define DECLARE(type, name) static type p_##name;
EGL_FUNCTIONS(DECLARE)
#undef DECLARE

static bool
load_egl(void)
{
   void *lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
   if (!lib) {
      fprintf(stderr, "%s\n", dlerror());
      return false;
   }
#define LOAD(type, name)                                                       \
   p_##name = (type)dlsym(lib, #name);                                         \
   if (!p_##name) {                                                            \
      fprintf(stderr, "libEGL has no %s\n", #name);                            \
      return false;                                                            \
   }
   EGL_FUNCTIONS(LOAD)
#undef LOAD
   return true;
}

static int
fail(const char *what)
{
   fprintf(stderr, "%s failed: EGL error 0x%x\n", what,
           (unsigned)p_eglGetError());
   return 1;
}

static PFNGLGETGRAPHICSRESETSTATUSARBPROC get_reset_status;
static PFNGLGENFRAMEBUFFERSPROC gen_framebuffers;
static PFNGLBINDFRAMEBUFFERPROC bind_framebuffer;
static PFNGLFRAMEBUFFERTEXTURE2DPROC framebuffer_texture;
static PFNGLGENTEXTURESEXTPROC gen_textures;
static PFNGLBINDTEXTUREEXTPROC bind_texture;
static void (GLAPIENTRYP tex_image)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum,
                                   GLenum, const void *);
static void (GLAPIENTRYP clear)(GLbitfield);
static void (GLAPIENTRYP finish)(void);

static EGLDisplay display;

static EGLContext
create_context(bool lose_context)
{
   const EGLint robust[] = {
      EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_KHR, EGL_LOSE_CONTEXT_ON_RESET_KHR, EGL_NONE,
   };
   EGLContext context = p_eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT,
                                           lose_context ? robust : NULL);
   if (context == EGL_NO_CONTEXT ||
       !p_eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
      return EGL_NO_CONTEXT;
   return context;
}

/* Submits one command stream. */
static void
submit(void)
{
   GLuint texture, framebuffer;
   gen_textures(1, &texture);
   bind_texture(GL_TEXTURE_2D, texture);
   tex_image(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   gen_framebuffers(1, &framebuffer);
   bind_framebuffer(GL_FRAMEBUFFER, framebuffer);
   framebuffer_texture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
   clear(GL_COLOR_BUFFER_BIT);
   finish();
}

/* Counts the reads that report a reset. */
static int
count_resets(int reads)
{
   int resets = 0;
   for (int i = 0; i < reads; ++i)
      resets += get_reset_status() != GL_NO_ERROR;
   return resets;
}

static int failures;

static void
expect(const char *what, bool ok)
{
   printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
   failures += !ok;
}

int
main(void)
{
   if (!load_egl())
      return 1;
   display = p_eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
   if (display == EGL_NO_DISPLAY || !p_eglInitialize(display, NULL, NULL))
      return fail("eglInitialize");
   if (!p_eglBindAPI(EGL_OPENGL_API))
      return fail("eglBindAPI");

   EGLContext context = create_context(true);
   expect("a context with reset notification exists", context != EGL_NO_CONTEXT);
   if (context == EGL_NO_CONTEXT)
      return 1;

#define PROC(pointer, name) pointer = (void *)p_eglGetProcAddress(name);
   PROC(get_reset_status, "glGetGraphicsResetStatusARB")
   PROC(gen_framebuffers, "glGenFramebuffers")
   PROC(bind_framebuffer, "glBindFramebuffer")
   PROC(framebuffer_texture, "glFramebufferTexture2D")
   PROC(gen_textures, "glGenTextures")
   PROC(bind_texture, "glBindTexture")
   PROC(tex_image, "glTexImage2D")
   PROC(clear, "glClear")
   PROC(finish, "glFinish")
#undef PROC

   submit();
   expect("an undisturbed context reports no reset", count_resets(8) == 0);

   setenv("RADEON_SHIM_GPU_RESETS", "1", 1);
   expect("a completed reset is reported", get_reset_status() != GL_NO_ERROR);
   /* The state tracker repeats its first report once. */
   (void)count_resets(8);
   expect("a completed reset later reads as no error", count_resets(8) == 0);

   context = create_context(true);
   submit();
   expect("a context created after the reset reports none", count_resets(8) == 0);

   setenv("RADEON_SHIM_GPU_RESETS", "2", 1);
   expect("a second reset is reported", get_reset_status() != GL_NO_ERROR);

   context = create_context(true);
   setenv("RADEON_SHIM_GPU_PARKED", "1", 1);
   submit();
   expect("a parked GPU keeps reporting a reset", count_resets(8) == 8);

   context = create_context(true);
   expect("a new context on a parked GPU reports a reset", count_resets(8) == 8);

   context = create_context(false);
   expect("a context without notification reports none", count_resets(8) == 0);

   unsetenv("RADEON_SHIM_GPU_PARKED");
   context = create_context(true);
   submit();
   expect("an accepted submission ends the parked state", count_resets(8) == 0);

   p_eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   p_eglTerminate(display);
   return failures != 0;
}
