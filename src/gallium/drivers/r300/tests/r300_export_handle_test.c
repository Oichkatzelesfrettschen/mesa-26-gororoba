/*
 * SPDX-License-Identifier: MIT
 *
 * Checks what r300_resource_get_handle tells the importer of a texture.
 */
#include <stdint.h>
#include <stdio.h>

#include "drm-uapi/drm_fourcc.h"
#include "frontend/winsys_handle.h"

#include "r300_context.h"
#include "r300_screen.h"
#include "r300_texture.h"

#define BUFFER_SIZE 65536
#define STRIDE      1024

static bool
get_handle(struct radeon_winsys *rws, struct pb_buffer_lean *buffer,
           struct winsys_handle *whandle)
{
   whandle->handle = 7;
   return true;
}

static unsigned
check(const char *name, enum radeon_bo_layout microtile,
      enum radeon_bo_layout macrotile, uint64_t modifier)
{
   struct radeon_winsys rws = {.buffer_get_handle = get_handle};
   struct r300_screen screen = {.rws = &rws};
   struct pb_buffer_lean buffer = {.size = BUFFER_SIZE};
   struct r300_resource texture = {.buf = &buffer};
   texture.tex.stride_in_bytes[0] = STRIDE;
   texture.tex.microtile = microtile;
   texture.tex.macrotile[0] = macrotile;

   /* The VA frontend passes a zeroed handle, and zero is the linear modifier. */
   struct winsys_handle whandle = {.type = WINSYS_HANDLE_TYPE_FD};
   const bool ok = r300_resource_get_handle(&screen.screen, NULL, &texture.b,
                                            &whandle, 0) &&
                   whandle.handle == 7 && whandle.stride == STRIDE &&
                   whandle.offset == 0 && whandle.size == BUFFER_SIZE &&
                   whandle.modifier == modifier;
   printf("%s: %s: size %llu, modifier 0x%llx\n", ok ? "PASS" : "FAIL", name,
          (unsigned long long)whandle.size, (unsigned long long)whandle.modifier);
   return !ok;
}

int
main(void)
{
   unsigned failures = 0;
   failures += check("linear", RADEON_LAYOUT_LINEAR, RADEON_LAYOUT_LINEAR,
                     DRM_FORMAT_MOD_LINEAR);
   failures += check("microtiled", RADEON_LAYOUT_TILED, RADEON_LAYOUT_LINEAR,
                     DRM_FORMAT_MOD_INVALID);
   failures += check("square microtiled", RADEON_LAYOUT_SQUARETILED,
                     RADEON_LAYOUT_LINEAR, DRM_FORMAT_MOD_INVALID);
   failures += check("macrotiled", RADEON_LAYOUT_LINEAR, RADEON_LAYOUT_TILED,
                     DRM_FORMAT_MOD_INVALID);
   return failures != 0;
}
