/*
 * SPDX-License-Identifier: MIT
 *
 * Checks what the r600 resource_get_handle hook tells the importer of a
 * texture.
 */
#include <stdint.h>
#include <stdio.h>

#include "drm-uapi/drm_fourcc.h"
#include "frontend/winsys_handle.h"

#include "r600_pipe_common.h"

#define BUFFER_SIZE 65536

static bool
not_suballocated(struct pb_buffer_lean *buffer)
{
   return false;
}

static void
set_metadata(struct radeon_winsys *rws, struct pb_buffer_lean *buffer,
             struct radeon_bo_metadata *metadata, const struct radeon_surf *surface)
{
}

static bool
get_handle(struct radeon_winsys *rws, struct pb_buffer_lean *buffer,
           struct winsys_handle *whandle)
{
   whandle->handle = 7;
   return true;
}

static unsigned
check(const char *name, enum radeon_surf_mode mode, uint64_t modifier)
{
   struct radeon_winsys rws = {
      .buffer_is_suballocated = not_suballocated,
      .buffer_set_metadata = set_metadata,
      .buffer_get_handle = get_handle,
   };
   struct r600_common_screen screen = {.ws = &rws};
   struct pb_buffer_lean buffer = {.size = BUFFER_SIZE};
   struct r600_texture texture = {.resource.buf = &buffer};
   texture.resource.b.b.target = PIPE_TEXTURE_2D;
   texture.surface.bpe = 4;
   texture.surface.is_linear = mode <= RADEON_SURF_MODE_LINEAR_ALIGNED;
   texture.surface.u.legacy.level[0].mode = mode;
   texture.surface.u.legacy.level[0].nblk_x = 64;

   r600_init_screen_texture_functions(&screen);

   /* The VA frontend passes a zeroed handle, and zero is the linear modifier. */
   struct winsys_handle whandle = {.type = WINSYS_HANDLE_TYPE_FD};
   const bool ok = screen.b.resource_get_handle(&screen.b, NULL, &texture.resource.b.b,
                                                &whandle, 0) &&
                   whandle.handle == 7 && whandle.stride == 256 &&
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
   failures += check("linear", RADEON_SURF_MODE_LINEAR_ALIGNED, DRM_FORMAT_MOD_LINEAR);
   failures += check("tiled 1D", RADEON_SURF_MODE_1D, DRM_FORMAT_MOD_INVALID);
   failures += check("tiled 2D", RADEON_SURF_MODE_2D, DRM_FORMAT_MOD_INVALID);
   return failures != 0;
}
