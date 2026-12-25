/*
 * SPDX-License-Identifier: MIT
 *
 * Prints the GL and GLSL versions and the extension list of one surfaceless EGL
 * context.  Usage: r300_gl_version_probe gl|es
 *
 * r300_gl_version_check.py runs it on the radeon no-op DRM shim and compares
 * the output with a checked-in expectation.  libEGL is opened at run time, so the
 * same probe serves a build with and without libglvnd.
 */
#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>

typedef const GLubyte *(GL_APIENTRYP get_string_fn)(GLenum name);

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

int
main(int argc, char **argv)
{
   if (argc != 2 || (strcmp(argv[1], "gl") && strcmp(argv[1], "es"))) {
      fprintf(stderr, "usage: %s gl|es\n", argv[0]);
      return 2;
   }
   const bool es = !strcmp(argv[1], "es");

   if (!load_egl())
      return 1;

   EGLDisplay display = p_eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,
                                              EGL_DEFAULT_DISPLAY, NULL);
   if (display == EGL_NO_DISPLAY || !p_eglInitialize(display, NULL, NULL))
      return fail("eglInitialize");
   if (!p_eglBindAPI(es ? EGL_OPENGL_ES_API : EGL_OPENGL_API))
      return fail("eglBindAPI");

   static const EGLint es_attribs[] = { EGL_CONTEXT_CLIENT_VERSION, 2,
                                        EGL_NONE };
   EGLContext context = p_eglCreateContext(display, EGL_NO_CONFIG_KHR,
                                         EGL_NO_CONTEXT,
                                         es ? es_attribs : NULL);
   if (context == EGL_NO_CONTEXT)
      return fail("eglCreateContext");
   if (!p_eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
      return fail("eglMakeCurrent");

   get_string_fn get_string = (get_string_fn)p_eglGetProcAddress("glGetString");
   if (!get_string)
      return fail("eglGetProcAddress");

   printf("renderer %s\n", (const char *)get_string(GL_RENDERER));
   printf("version %s\n", (const char *)get_string(GL_VERSION));
   printf("glsl %s\n",
          (const char *)get_string(GL_SHADING_LANGUAGE_VERSION));
   printf("extensions %s\n", (const char *)get_string(GL_EXTENSIONS));

   p_eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   p_eglDestroyContext(display, context);
   p_eglTerminate(display);
   return 0;
}
