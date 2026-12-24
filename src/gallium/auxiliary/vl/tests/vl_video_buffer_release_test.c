/*
 * SPDX-License-Identifier: MIT
 */

/* A video buffer owns one reference to each plane.  A context update keeps the
 * planes, and the destroy call returns every reference once. */

#include <stdio.h>
#include <string.h>

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_video_codec.h"
#include "util/u_inlines.h"

#include "vl_video_buffer.h"

static unsigned destroyed;

static void
count_destroy(struct pipe_screen *screen, struct pipe_resource *res)
{
   destroyed++;
}

static bool
expect(const char *step, unsigned count)
{
   if (destroyed == count)
      return true;
   fprintf(stderr, "%s: %u planes destroyed, expected %u\n", step, destroyed,
           count);
   return false;
}

int
main(void)
{
   struct pipe_screen screen = { .resource_destroy = count_destroy };
   struct pipe_context first = { .screen = &screen };
   struct pipe_context second = { .screen = &screen };
   struct pipe_resource planes[2] = { 0 };
   struct pipe_resource *resources[VL_NUM_COMPONENTS] = { 0 };
   const struct pipe_video_buffer templ = {
      .buffer_format = PIPE_FORMAT_NV12,
      .width = 16,
      .height = 16,
   };

   for (unsigned i = 0; i < 2; i++) {
      pipe_reference_init(&planes[i].reference, 1);
      planes[i].screen = &screen;
      resources[i] = &planes[i];
   }

   struct pipe_video_buffer *buffer =
      vl_video_buffer_create_ex2(&first, &templ, resources);
   if (!buffer)
      return 1;

   buffer->update_context(buffer, &second);
   if (!expect("context update", 0))
      return 1;

   buffer->destroy(buffer);
   return expect("destroy", 2) ? 0 : 1;
}
