/*
 * Copyright 2009 Marek Olšák <maraeo@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#include "r300_context.h"
#include "r300_emit.h"
#include "r300_texture.h"
#include "r300_reg.h"

#include "util/format/u_format.h"
#include "util/half_float.h"
#include "util/u_math.h"
#include "util/u_pack_color.h"
#include "util/u_surface.h"

enum r300_blitter_op /* bitmask */
{
    R300_STOP_QUERY         = 1,
    R300_SAVE_TEXTURES      = 2,
    R300_SAVE_FRAMEBUFFER   = 4,
    R300_IGNORE_RENDER_COND = 8,

    R300_CLEAR         = R300_STOP_QUERY,

    R300_CLEAR_SURFACE = R300_STOP_QUERY | R300_SAVE_FRAMEBUFFER,

    R300_COPY          = R300_STOP_QUERY | R300_SAVE_FRAMEBUFFER |
                         R300_SAVE_TEXTURES | R300_IGNORE_RENDER_COND,

    R300_BLIT          = R300_STOP_QUERY | R300_SAVE_FRAMEBUFFER |
                         R300_SAVE_TEXTURES,

    R300_DECOMPRESS    = R300_STOP_QUERY | R300_IGNORE_RENDER_COND,
};

static void r300_blitter_begin(struct r300_context* r300, enum r300_blitter_op op)
{
    if ((op & R300_STOP_QUERY) && r300->query_current) {
        r300->blitter_saved_query = r300->query_current;
        r300_stop_query(r300);
    }

    /* Yeah we have to save all those states to ensure the blitter operation
     * is really transparent. The states will be restored by the blitter once
     * copying is done. */
    util_blitter_save_blend(r300->blitter, r300->blend_state.state);
    util_blitter_save_depth_stencil_alpha(r300->blitter, r300->dsa_state.state);
    util_blitter_save_stencil_ref(r300->blitter, &(r300->stencil_ref));
    util_blitter_save_rasterizer(r300->blitter, r300->rs_state.state);
    util_blitter_save_fragment_shader(r300->blitter, r300->fs.state);
    util_blitter_save_vertex_shader(r300->blitter, r300->vs_state.state);
    util_blitter_save_viewport(r300->blitter, &r300->viewport);
    util_blitter_save_scissor(r300->blitter, r300->scissor_state.state);
    util_blitter_save_sample_mask(r300->blitter, *(unsigned*)r300->sample_mask.state, 0);
    util_blitter_save_vertex_buffers(r300->blitter, r300->vertex_buffer,
                                     r300->nr_vertex_buffers);
    util_blitter_save_vertex_elements(r300->blitter, r300->velems);

    struct pipe_constant_buffer cb = {
       .buffer = r300->fs_const0_app.valid ? r300->fs_const0_app.buffer : NULL,
       .buffer_offset = r300->fs_const0_app.valid
                           ? r300->fs_const0_app.buffer_offset
                           : 0,
       .buffer_size = r300->fs_const0_app.valid
                         ? r300->fs_const0_app.buffer_size
                         : 0,
       .user_buffer = r300->fs_const0_app.valid
                         ? r300->fs_const0_app.user_buffer
                         : NULL,
    };
    util_blitter_save_fragment_constant_buffer_slot(r300->blitter, &cb);

    if (op & R300_SAVE_FRAMEBUFFER) {
        util_blitter_save_framebuffer(r300->blitter, r300->fb_state.state);
    }

    if (op & R300_SAVE_TEXTURES) {
        struct r300_textures_state* state =
            (struct r300_textures_state*)r300->textures_state.state;

        util_blitter_save_fragment_sampler_states(
            r300->blitter, state->sampler_state_count,
            (void**)state->sampler_states);

        util_blitter_save_fragment_sampler_views(
            r300->blitter, state->sampler_view_count,
            (struct pipe_sampler_view**)state->sampler_views);
    }

    if (op & R300_IGNORE_RENDER_COND) {
        /* Save the flag. */
        r300->blitter_saved_skip_rendering = r300->skip_rendering+1;
        r300->skip_rendering = false;
    } else {
        r300->blitter_saved_skip_rendering = 0;
    }
}

static void r300_blitter_end(struct r300_context *r300)
{
    if (r300->blitter_saved_query) {
        r300_resume_query(r300, r300->blitter_saved_query);
        r300->blitter_saved_query = NULL;
    }

    if (r300->blitter_saved_skip_rendering) {
        /* Restore the flag. */
        r300->skip_rendering = r300->blitter_saved_skip_rendering-1;
    }
}

static uint32_t r300_depth_clear_cb_value(enum pipe_format format,
                                          const float* rgba)
{
    union util_color uc;

    format = r300_unbyteswap_array_format(format);

#if UTIL_ARCH_BIG_ENDIAN
    if (format == PIPE_FORMAT_B5G6R5_UNORM)
        format = PIPE_FORMAT_R5G6B5_UNORM;
#endif

    util_pack_color(rgba, format, &uc);

    if (util_format_get_blocksizebits(format) == 32) {
        /* CBZB clears reuse ZB_DEPTHCLEARVALUE, which expects the 32-bit
         * payload in little-endian byte order.
         */
        return util_cpu_to_le32(uc.ui[0]);
    }

    return uc.us | ((uint32_t)(uc.us) << 16);
}

static bool r300_cbzb_clear_allowed(struct r300_context *r300,
                                    unsigned clear_buffers)
{
    struct pipe_framebuffer_state *fb =
        (struct pipe_framebuffer_state*)r300->fb_state.state;

    /* Only color clear allowed, and only one colorbuffer. */
    if ((clear_buffers & ~PIPE_CLEAR_COLOR) != 0 || fb->nr_cbufs != 1 || !fb->cbufs[0].texture)
        return false;

    return r300_surface(r300->fb_cbufs[0])->cbzb_allowed;
}

static bool r300_fast_zclear_allowed(struct r300_context *r300,
                                     unsigned clear_buffers)
{
    struct pipe_framebuffer_state *fb =
        (struct pipe_framebuffer_state*)r300->fb_state.state;
    struct r300_resource *tex = r300_resource(fb->zsbuf.texture);
    unsigned zmask_dwords = tex->tex.zmask_dwords[fb->zsbuf.level];

    if (!zmask_dwords)
        return false;

    /* Empirically, RV530 (R5xx, tested with 1P/2Z config) fails 3D_CLEAR_ZMASK
     * when the ZMASK buffer exceeds 0x1400 dwords.  The is_r500 guard limits
     * fast-clear to that threshold.
     *
     * The analyzed pre-R5xx integrated and RV3xx cases stay below the RV530
     * threshold through their allocation bound: RS480/RC410 and RV350/RV370/RV380
     * use zmask_ram = RV3xx_ZMASK_SIZE = 5120 (= 0x1400) dwords with one GB
     * pipe, so zmask_dwords is bounded by r300_setup_hyperz_properties().
     * This does not claim that every pre-R5xx pipe configuration is bounded
     * below 0x1400.
     * TODO: Confirm this static bound with a fast-clear test on RS480/RC410 hardware. */
    if (r300->screen->caps.is_r500 && zmask_dwords > 0x1400)
        return false;

    return true;
}

static bool r300_hiz_clear_allowed(struct r300_context *r300)
{
    struct pipe_framebuffer_state *fb =
        (struct pipe_framebuffer_state*)r300->fb_state.state;

    return r300_resource(fb->zsbuf.texture)->tex.hiz_dwords[fb->zsbuf.level] != 0;
}

static uint32_t r300_depth_clear_value(enum pipe_format format,
                                       double depth, unsigned stencil)
{
    switch (format) {
        case PIPE_FORMAT_Z16_UNORM:
        case PIPE_FORMAT_X8Z24_UNORM:
            return util_pack_z(format, depth);

        case PIPE_FORMAT_S8_UINT_Z24_UNORM:
            return util_pack_z_stencil(format, depth, stencil);

        default:
            assert(0);
            return 0;
    }
}

static uint32_t r300_hiz_clear_value(double depth)
{
    uint32_t r = (uint32_t)(CLAMP(depth, 0, 1) * 255.5);
    assert(r <= 255);
    return r | (r << 8) | (r << 16) | (r << 24);
}

static void r300_set_clear_color(struct r300_context *r300,
                                 const union pipe_color_union *color)
{
    struct pipe_framebuffer_state *fb =
        (struct pipe_framebuffer_state*)r300->fb_state.state;
    union util_color uc;

    memset(&uc, 0, sizeof(uc));
    util_pack_color(color->f, fb->cbufs[0].format, &uc);

    if (fb->cbufs[0].format == PIPE_FORMAT_R16G16B16A16_FLOAT ||
        fb->cbufs[0].format == PIPE_FORMAT_R16G16B16X16_FLOAT) {
        /* (0,1,2,3) maps to (B,G,R,A) */
        r300->color_clear_value_gb = uc.h[0] | ((uint32_t)uc.h[1] << 16);
        r300->color_clear_value_ar = uc.h[2] | ((uint32_t)uc.h[3] << 16);
    } else {
        r300->color_clear_value = uc.ui[0];
    }
}

DEBUG_GET_ONCE_BOOL_OPTION(hyperz, "RADEON_HYPERZ", false)

/* Clear currently bound buffers. */
static void r300_clear(struct pipe_context* pipe,
                       unsigned buffers,
                       uint32_t color_clear_mask,
                       uint8_t stencil_clear_mask,
                       const struct pipe_scissor_state *scissor_state,
                       const union pipe_color_union *color,
                       double depth,
                       unsigned stencil)
{
    /* My notes about Zbuffer compression:
     *
     * 1) The zbuffer must be micro-tiled and whole microtiles must be
     *    written if compression is enabled. If microtiling is disabled,
     *    it locks up.
     *
     * 2) There is ZMASK RAM which contains a compressed zbuffer.
     *    Each dword of the Z Mask contains compression information
     *    for 16 4x4 pixel tiles, that is 2 bits for each tile.
     *    On chips with 2 Z pipes, every other dword maps to a different
     *    pipe. On newer chipsets, there is a new compression mode
     *    with 8x8 pixel tiles per 2 bits.
     *
     * 3) The FASTFILL bit has nothing to do with filling. It only tells hw
     *    it should look in the ZMASK RAM first before fetching from a real
     *    zbuffer.
     *
     * 4) If a pixel is in a cleared state, ZB_DEPTHCLEARVALUE is returned
     *    during zbuffer reads instead of the value that is actually stored
     *    in the zbuffer memory. A pixel is in a cleared state when its ZMASK
     *    is equal to 0. Therefore, if you clear ZMASK with zeros, you may
     *    leave the zbuffer memory uninitialized, but then you must enable
     *    compression, so that the ZMASK RAM is actually used.
     *
     * 5) Each 4x4 (or 8x8) tile is automatically decompressed and recompressed
     *    during zbuffer updates. A special decompressing operation should be
     *    used to fully decompress a zbuffer, which basically just stores all
     *    compressed tiles in ZMASK to the zbuffer memory.
     *
     * 6) For a 16-bit zbuffer, compression causes a hung with one or
     *    two samples and should not be used.
     *
     * 7) FORCE_COMPRESSED_STENCIL_VALUE should be enabled for stencil clears
     *    to avoid needless decompression.
     *
     * 8) Fastfill must not be used if reading of compressed Z data is disabled
     *    and writing of compressed Z data is enabled (RD/WR_COMP_ENABLE),
     *    i.e. it cannot be used to compress the zbuffer.
     *
     * 9) ZB_CB_CLEAR does not interact with zbuffer compression in any way.
     *
     * - Marek
     */

    struct r300_context* r300 = r300_context(pipe);
    struct pipe_framebuffer_state *fb =
        (struct pipe_framebuffer_state*)r300->fb_state.state;
    struct r300_hyperz_state *hyperz =
        (struct r300_hyperz_state*)r300->hyperz_state.state;
    uint32_t width = fb->width;
    uint32_t height = fb->height;
    uint32_t hyperz_dcv = hyperz->zb_depthclearvalue;

    /* Use fast Z clear.
     * The zbuffer must be in micro-tiled mode, otherwise it locks up. */
    if (buffers & PIPE_CLEAR_DEPTHSTENCIL) {
        bool zmask_clear, hiz_clear;

        /* If both depth and stencil are present, they must be cleared together. */
        if (fb->zsbuf.texture->format == PIPE_FORMAT_S8_UINT_Z24_UNORM &&
            (buffers & PIPE_CLEAR_DEPTHSTENCIL) != PIPE_CLEAR_DEPTHSTENCIL) {
            zmask_clear = false;
            hiz_clear = false;
        } else {
            zmask_clear = r300_fast_zclear_allowed(r300, buffers);
            hiz_clear = r300_hiz_clear_allowed(r300);
        }

        /* If we need Hyper-Z. */
        if (zmask_clear || hiz_clear) {
            /* Try to obtain the access to Hyper-Z buffers if we don't have one. */
            if (!r300->hyperz_enabled &&
                (r300->screen->caps.is_r500 || debug_get_option_hyperz())) {
                r300->hyperz_enabled =
                    r300->rws->cs_request_feature(&r300->cs,
                                                RADEON_FID_R300_HYPERZ_ACCESS,
                                                true);
                if (r300->hyperz_enabled) {
                   /* Need to emit HyperZ buffer regs for the first time. */
                   r300_mark_fb_state_dirty(r300, R300_CHANGED_HYPERZ_FLAG);
                }
            }

            /* Setup Hyper-Z clears. */
            if (r300->hyperz_enabled) {
                if (zmask_clear) {
                    hyperz_dcv = hyperz->zb_depthclearvalue =
                        r300_depth_clear_value(fb->zsbuf.format, depth, stencil);

                    r300_mark_atom_dirty(r300, &r300->zmask_clear);
                    r300_mark_atom_dirty(r300, &r300->gpu_flush);
                    buffers &= ~PIPE_CLEAR_DEPTHSTENCIL;
                }

                if (hiz_clear) {
                    r300->hiz_clear_value = r300_hiz_clear_value(depth);
                    r300_mark_atom_dirty(r300, &r300->hiz_clear);
                    r300_mark_atom_dirty(r300, &r300->gpu_flush);
                }
                r300->num_z_clears++;
            }
        }
    }

    /* Use fast color clear for an AA colorbuffer.
     * The CMASK is shared between all colorbuffers, so we use it
     * if there is only one colorbuffer bound. */
    if ((buffers & PIPE_CLEAR_COLOR) && fb->nr_cbufs == 1 && fb->cbufs[0].texture &&
        r300_resource(fb->cbufs[0].texture)->tex.cmask_dwords) {
        /* Try to obtain the access to the CMASK if we don't have one. */
        if (!r300->cmask_access) {
            r300->cmask_access =
                r300->rws->cs_request_feature(&r300->cs,
                                              RADEON_FID_R300_CMASK_ACCESS,
                                              true);
        }

        /* Setup the clear. */
        if (r300->cmask_access) {
            /* Pair the resource with the CMASK to avoid other resources
             * accessing it. */
            if (!r300->screen->cmask_resource) {
                mtx_lock(&r300->screen->cmask_mutex);
                /* Double checking (first unlocked, then locked). */
                if (!r300->screen->cmask_resource) {
                    /* Don't reference this, so that the texture can be
                     * destroyed while set in cmask_resource.
                     * Then in texture_destroy, we set cmask_resource to NULL. */
                    r300->screen->cmask_resource = fb->cbufs[0].texture;
                }
                mtx_unlock(&r300->screen->cmask_mutex);
            }

            if (r300->screen->cmask_resource == fb->cbufs[0].texture) {
                r300_set_clear_color(r300, color);
                r300_mark_atom_dirty(r300, &r300->cmask_clear);
                r300_mark_atom_dirty(r300, &r300->gpu_flush);
                buffers &= ~PIPE_CLEAR_COLOR;
            }
        }
    }
    /* Enable CBZB clear. */
    else if (r300_cbzb_clear_allowed(r300, buffers)) {
        struct r300_surface *surf = r300_surface(r300->fb_cbufs[0]);

        hyperz->zb_depthclearvalue =
                r300_depth_clear_cb_value(surf->base.format, color->f);

        width = surf->cbzb_width;
        height = surf->cbzb_height;

        r300->cbzb_clear = true;
        r300_mark_fb_state_dirty(r300, R300_CHANGED_HYPERZ_FLAG);
    }

    /* Clear. */
    if (buffers) {
        /* Clear using the blitter.  The clear quad rides the same GA
         * rasterizer conversion as every ordinary primitive, so a cleared
         * depth agrees bit-exactly with rasterized geometry under GL_EQUAL;
         * only an explicit gl_FragDepth export (floor(trunc_fp24(z) * 2^n)
         * in the US) diverges by one code at integral products, and that
         * divergence is a hardware property of the export unit, not of the
         * clear path. */
        r300_blitter_begin(r300, R300_CLEAR);
        util_blitter_clear(r300->blitter, width, height, 1,
                           buffers, color, depth, stencil,
                           util_framebuffer_get_num_samples(fb) > 1);
        r300_blitter_end(r300);
    } else if (r300->zmask_clear.dirty ||
               r300->hiz_clear.dirty ||
               r300->cmask_clear.dirty) {
        /* Just clear zmask and hiz now, this does not use the standard draw
         * procedure. */
        /* Calculate zmask_clear and hiz_clear atom sizes. */
        unsigned dwords =
            r300->gpu_flush.size +
            (r300->zmask_clear.dirty ? r300->zmask_clear.size : 0) +
            (r300->hiz_clear.dirty ? r300->hiz_clear.size : 0) +
            (r300->cmask_clear.dirty ? r300->cmask_clear.size : 0) +
            r300_get_num_cs_end_dwords(r300);

        /* Reserve CS space. */
        if (!r300->rws->cs_check_space(&r300->cs, dwords)) {
            r300_flush(&r300->context, PIPE_FLUSH_ASYNC, NULL);
        }

        /* Emit clear packets. */
        r300_emit_gpu_flush(r300, r300->gpu_flush.size, r300->gpu_flush.state);
        r300->gpu_flush.dirty = false;

        if (r300->zmask_clear.dirty) {
            r300_emit_zmask_clear(r300, r300->zmask_clear.size,
                                  r300->zmask_clear.state);
            r300->zmask_clear.dirty = false;
        }
        if (r300->hiz_clear.dirty) {
            r300_emit_hiz_clear(r300, r300->hiz_clear.size,
                                r300->hiz_clear.state);
            r300->hiz_clear.dirty = false;
        }
        if (r300->cmask_clear.dirty) {
            r300_emit_cmask_clear(r300, r300->cmask_clear.size,
                                  r300->cmask_clear.state);
            r300->cmask_clear.dirty = false;
        }
    } else {
        assert(0);
    }

    /* Disable CBZB clear. */
    if (r300->cbzb_clear) {
        r300->cbzb_clear = false;
        hyperz->zb_depthclearvalue = hyperz_dcv;
        r300_mark_fb_state_dirty(r300, R300_CHANGED_HYPERZ_FLAG);
    }

    /* If we are clearing texture currently bound for sampling we need to invalidate the cache. */
    if (buffers & PIPE_CLEAR_COLOR) {
        struct r300_textures_state *texstate =
            (struct r300_textures_state*)r300->textures_state.state;
        for (unsigned i = 0; i < fb->nr_cbufs; i++) {
            struct pipe_resource *cbuf_tex = fb->cbufs[i].texture;
            if (!cbuf_tex)
                continue;
            for (unsigned s = 0; s < texstate->sampler_view_count; s++) {
                struct r300_sampler_view *view = texstate->sampler_views[s];
                if (view && view->base.texture == cbuf_tex) {
                    r300_mark_atom_dirty(r300, &r300->texture_cache_inval);
                    break;
                }
            }
        }
    }

    /* Enable fastfill and/or hiz.
     *
     * If we cleared zmask/hiz, it's in use now. The Hyper-Z state update
     * looks if zmask/hiz is in use and programs hardware accordingly. */
    if (r300->zmask_in_use || r300->hiz_in_use) {
        r300_mark_atom_dirty(r300, &r300->hyperz_state);
    }
}

/* Clear a region of a color surface to a constant value. */
static void r300_clear_render_target(struct pipe_context *pipe,
                                     struct pipe_surface *dst,
                                     const union pipe_color_union *color,
                                     unsigned dstx, unsigned dsty,
                                     unsigned width, unsigned height,
                                     bool render_condition_enabled)
{
    struct r300_context *r300 = r300_context(pipe);

    r300_blitter_begin(r300, R300_CLEAR_SURFACE |
                       (render_condition_enabled ? 0 : R300_IGNORE_RENDER_COND));
    util_blitter_clear_render_target(r300->blitter, dst, color,
                                     dstx, dsty, width, height);
    r300_blitter_end(r300);
}

/* Clear a region of a depth stencil surface. */
static void r300_clear_depth_stencil(struct pipe_context *pipe,
                                     struct pipe_surface *dst,
                                     unsigned clear_flags,
                                     double depth,
                                     unsigned stencil,
                                     unsigned dstx, unsigned dsty,
                                     unsigned width, unsigned height,
                                     bool render_condition_enabled)
{
    struct r300_context *r300 = r300_context(pipe);
    struct pipe_framebuffer_state *fb =
        (struct pipe_framebuffer_state*)r300->fb_state.state;

    if (r300->zmask_in_use && !r300->locked_zbuffer) {
        if (fb->zsbuf.texture == dst->texture) {
            r300_decompress_zmask(r300);
        }
    }

    /* XXX Do not decompress ZMask of the currently-set zbuffer. */
    r300_blitter_begin(r300, R300_CLEAR_SURFACE |
                       (render_condition_enabled ? 0 : R300_IGNORE_RENDER_COND));
    util_blitter_clear_depth_stencil(r300->blitter, dst, clear_flags, depth, stencil,
                                     dstx, dsty, width, height);
    r300_blitter_end(r300);
}

void r300_decompress_zmask(struct r300_context *r300)
{
    struct pipe_framebuffer_state *fb =
        (struct pipe_framebuffer_state*)r300->fb_state.state;

    if (!r300->zmask_in_use || r300->locked_zbuffer)
        return;

    r300->zmask_decompress = true;
    r300_mark_atom_dirty(r300, &r300->hyperz_state);

    r300_blitter_begin(r300, R300_DECOMPRESS);
    util_blitter_custom_clear_depth(r300->blitter, fb->width, fb->height, 0,
                                    r300->dsa_decompress_zmask);
    r300_blitter_end(r300);

    r300->zmask_decompress = false;
    r300->zmask_in_use = false;
    r300_mark_atom_dirty(r300, &r300->hyperz_state);
}

void r300_decompress_zmask_locked_unsafe(struct r300_context *r300)
{
    struct pipe_framebuffer_state fb;

    memset(&fb, 0, sizeof(fb));
    pipe_surface_size(r300->locked_zbuffer, &fb.width, &fb.height);
    fb.zsbuf = *r300->locked_zbuffer;

    r300->context.set_framebuffer_state(&r300->context, &fb);
    r300_decompress_zmask(r300);
}

void r300_decompress_zmask_locked(struct r300_context *r300)
{
    struct pipe_framebuffer_state saved_fb;

    memset(&saved_fb, 0, sizeof(saved_fb));
    util_copy_framebuffer_state(&saved_fb, r300->fb_state.state);
    r300_decompress_zmask_locked_unsafe(r300);
    r300->context.set_framebuffer_state(&r300->context, &saved_fb);
    util_unreference_framebuffer_state(&saved_fb);

    pipe_surface_reference(&r300->locked_zbuffer, NULL, &r300->context, r300_surface_destroy);
}

bool r300_is_blit_supported(enum pipe_format format)
{
    const struct util_format_description *desc =
        util_format_description(format);

    return desc->layout == UTIL_FORMAT_LAYOUT_PLAIN ||
           desc->layout == UTIL_FORMAT_LAYOUT_S3TC ||
           desc->layout == UTIL_FORMAT_LAYOUT_RGTC;
}

/* Copy a block of pixels from one surface to another. */
static void r300_resource_copy_region(struct pipe_context *pipe,
                                      struct pipe_resource *dst,
                                      unsigned dst_level,
                                      unsigned dstx, unsigned dsty, unsigned dstz,
                                      struct pipe_resource *src,
                                      unsigned src_level,
                                      const struct pipe_box *src_box)
{
    struct pipe_screen *screen = pipe->screen;
    struct r300_context *r300 = r300_context(pipe);
    struct pipe_framebuffer_state *fb =
        (struct pipe_framebuffer_state*)r300->fb_state.state;
    unsigned src_width0 = r300_resource(src)->tex.width0;
    unsigned src_height0 = r300_resource(src)->tex.height0;
    unsigned dst_width0 = r300_resource(dst)->tex.width0;
    unsigned dst_height0 = r300_resource(dst)->tex.height0;
    unsigned layout;
    struct pipe_box box, dstbox;
    struct pipe_sampler_view src_templ, *src_view;
    struct pipe_surface dst_templ, *dst_view;

    /* Fallback for buffers. */
    if ((dst->target == PIPE_BUFFER && src->target == PIPE_BUFFER) ||
        !r300_is_blit_supported(dst->format)) {
        util_resource_copy_region(pipe, dst, dst_level, dstx, dsty, dstz,
                                  src, src_level, src_box);
        return;
    }

    /* Can't read MSAA textures. */
    if (src->nr_samples > 1 || dst->nr_samples > 1) {
        return;
    }

    /* The code below changes the texture format so that the copy can be done
     * on hardware. E.g. depth-stencil surfaces are copied as RGBA
     * colorbuffers. */

    util_blitter_default_dst_texture(&dst_templ, dst, dst_level, dstz);
    util_blitter_default_src_texture(r300->blitter, &src_templ, src, src_level);

    layout = util_format_description(dst_templ.format)->layout;

    /* Handle non-renderable plain formats. */
    if (layout == UTIL_FORMAT_LAYOUT_PLAIN &&
        (!screen->is_format_supported(screen, src_templ.format, src->target,
                                      src->nr_samples, src->nr_storage_samples,
                                      PIPE_BIND_SAMPLER_VIEW) ||
         !screen->is_format_supported(screen, dst_templ.format, dst->target,
                                      dst->nr_samples, dst->nr_storage_samples,
                                      PIPE_BIND_RENDER_TARGET))) {
        switch (util_format_get_blocksize(dst_templ.format)) {
            case 1:
                dst_templ.format = PIPE_FORMAT_I8_UNORM;
                break;
            case 2:
                dst_templ.format = PIPE_FORMAT_B4G4R4A4_UNORM;
                break;
            case 4:
                dst_templ.format = PIPE_FORMAT_B8G8R8A8_UNORM;
                break;
            case 8:
                dst_templ.format = PIPE_FORMAT_R16G16B16A16_UNORM;
                break;
            default:
                debug_printf("r300: copy_region: Unhandled format: %s. Falling back to software.\n"
                             "r300: copy_region: Software fallback doesn't work for tiled textures.\n",
                             util_format_short_name(dst_templ.format));
        }
        src_templ.format = dst_templ.format;
    }

    /* Handle compressed formats. */
    if (layout == UTIL_FORMAT_LAYOUT_S3TC ||
        layout == UTIL_FORMAT_LAYOUT_RGTC) {
        assert(src_templ.format == dst_templ.format);

        box = *src_box;
        src_box = &box;

        dst_width0 = align(dst_width0, 4);
        dst_height0 = align(dst_height0, 4);
        src_width0 = align(src_width0, 4);
        src_height0 = align(src_height0, 4);
        box.width = align(box.width, 4);
        box.height = align(box.height, 4);

        switch (util_format_get_blocksize(dst_templ.format)) {
        case 8:
            /* one 4x4 pixel block has 8 bytes.
             * we set 1 pixel = 4 bytes ===> 1 block corresponds to 2 pixels. */
            dst_templ.format = PIPE_FORMAT_R8G8B8A8_UNORM;
            dst_width0 = dst_width0 / 2;
            src_width0 = src_width0 / 2;
            dstx /= 2;
            box.x /= 2;
            box.width /= 2;
            break;
        case 16:
            /* one 4x4 pixel block has 16 bytes.
             * we set 1 pixel = 4 bytes ===> 1 block corresponds to 4 pixels. */
            dst_templ.format = PIPE_FORMAT_R8G8B8A8_UNORM;
            break;
        }
        src_templ.format = dst_templ.format;

        dst_height0 = dst_height0 / 4;
        src_height0 = src_height0 / 4;
        dsty /= 4;
        box.y /= 4;
        box.height /= 4;
    }

    /* Fallback for textures. */
    if (!screen->is_format_supported(screen, dst_templ.format,
                                     dst->target, dst->nr_samples,
                                     dst->nr_storage_samples,
                                     PIPE_BIND_RENDER_TARGET) ||
	!screen->is_format_supported(screen, src_templ.format,
                                     src->target, src->nr_samples,
                                     src->nr_storage_samples,
                                     PIPE_BIND_SAMPLER_VIEW)) {
        assert(0 && "this shouldn't happen, update r300_is_blit_supported");
        util_resource_copy_region(pipe, dst, dst_level, dstx, dsty, dstz,
                                  src, src_level, src_box);
        return;
    }

    /* Decompress ZMASK. */
    if (r300->zmask_in_use && !r300->locked_zbuffer) {
        if (fb->zsbuf.texture == src ||
            fb->zsbuf.texture == dst) {
            r300_decompress_zmask(r300);
        }
    }

    dst_view = r300_create_surface_custom(pipe, dst, &dst_templ, dst_width0, dst_height0);
    src_view = r300_create_sampler_view_custom(pipe, src, &src_templ, src_width0, src_height0);

    u_box_3d(dstx, dsty, dstz, abs(src_box->width), abs(src_box->height),
             abs(src_box->depth), &dstbox);

    /* A POT-padded 3D NPOT texture is sampled through the compiler's
     * logical-to-padded coordinate scale (RC_STATE_R300_TEXSCALE_FACTOR),
     * which rewrites the blitter's fragment shader like any other.  The
     * sampler view keeps the padded extent for the TX size fields, but the
     * blitter must normalize the source box against the LOGICAL extent so
     * the scale applies exactly once; padded normalization compresses the
     * copy a second time and resamples it at the logical/padded rate. */
    unsigned src_norm_width0 = src_width0;
    unsigned src_norm_height0 = src_height0;
    if (src->target == PIPE_TEXTURE_3D && r300_resource(src)->tex.is_npot) {
        src_norm_width0 = src->width0;
        src_norm_height0 = src->height0;
    }

    r300_blitter_begin(r300, R300_COPY);
    util_blitter_blit_generic(r300->blitter, dst_view, &dstbox,
                              src_view, src_box, src_norm_width0, src_norm_height0,
                              PIPE_MASK_RGBAZS, PIPE_TEX_FILTER_NEAREST, NULL,
                              false, false, 0, NULL);
    r300_blitter_end(r300);

    pipe_surface_reference(&dst_view, NULL, &r300->context, r300_surface_destroy);
    pipe_sampler_view_reference(&src_view, NULL);
}

/* Whether the mipmaps of this unit come from a padded copy.
 *
 * caps->npot_textures is false, so an NPOT size has no mipmaps in hardware and
 * the driver samples level zero. A power-of-two copy has mipmaps, but it
 * takes one coordinate scale for all levels, while level i of the texture has
 * floor(size / 2^i) texels. The two agree on the levels where 2^i divides the
 * size. On other levels the texels drift apart by up to one texel, so the copy
 * serves only textures whose first three reductions divide evenly.
 *
 * Levels below those are resampled as well. A host model gives up to 17 steps of
 * 255 from the software reference there, against 2 steps on the first levels.
 *
 * The padding repeats the edge texels, which is what the OpenGL specification
 * asks of CLAMP_TO_EDGE and of no other wrap mode. */
static bool r300_wants_padded_view(struct r300_context *r300,
                                   const struct r300_sampler_view *view,
                                   const struct r300_sampler_state *sampler)
{
    struct pipe_screen *screen = r300->context.screen;
    const struct pipe_framebuffer_state *fb = r300->fb_state.state;
    const struct pipe_resource *tex = view->base.texture;
    const struct pipe_sampler_state *state = &sampler->state;
    const unsigned first = view->base.u.tex.first_level;
    const unsigned last = view->base.u.tex.last_level;
    const unsigned even_mask = BITFIELD_MASK(MIN2(last, first + 3));

    if (tex->target != PIPE_TEXTURE_2D ||
        view->base.target != PIPE_TEXTURE_2D ||
        tex->nr_samples > 1 || last <= first)
        return false;

    if (util_is_power_of_two_nonzero(tex->width0) &&
        util_is_power_of_two_nonzero(tex->height0))
        return false;

    if ((!util_is_power_of_two_nonzero(tex->width0) && (tex->width0 & even_mask)) ||
        (!util_is_power_of_two_nonzero(tex->height0) && (tex->height0 & even_mask)))
        return false;

    if (util_next_power_of_two(MAX2(tex->width0, tex->height0)) >
        screen->caps.max_texture_2d_size)
        return false;

    if (state->min_mip_filter == PIPE_TEX_MIPFILTER_NONE ||
        state->wrap_s != PIPE_TEX_WRAP_CLAMP_TO_EDGE ||
        state->wrap_t != PIPE_TEX_WRAP_CLAMP_TO_EDGE ||
        state->compare_mode != PIPE_TEX_COMPARE_NONE ||
        state->unnormalized_coords)
        return false;

    /* The shader clamps a fractional LOD range against the texture size. */
    if (state->min_lod != floorf(state->min_lod) ||
        state->max_lod != floorf(state->max_lod))
        return false;

    if (view->base.format != tex->format ||
        !util_format_is_unorm(tex->format) ||
        util_format_is_srgb(tex->format) ||
        util_format_is_compressed(tex->format) ||
        !screen->is_format_supported(screen, tex->format, tex->target, 0, 0,
                                     PIPE_BIND_SAMPLER_VIEW |
                                     PIPE_BIND_RENDER_TARGET))
        return false;

    for (unsigned i = 0; i < fb->nr_cbufs; i++) {
        if (fb->cbufs[i].texture == tex)
            return false;
    }
    return true;
}

static struct r300_sampler_view *
r300_create_padded_view(struct r300_context *r300,
                        const struct r300_sampler_view *view)
{
    struct pipe_context *pipe = &r300->context;
    const struct pipe_resource *tex = view->base.texture;
    struct pipe_resource templ = {
        .target = PIPE_TEXTURE_2D,
        .format = tex->format,
        .width0 = util_next_power_of_two(tex->width0),
        .height0 = util_next_power_of_two(tex->height0),
        .depth0 = 1,
        .array_size = 1,
        .last_level = view->base.u.tex.last_level,
        .usage = PIPE_USAGE_DEFAULT,
        .bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_RENDER_TARGET,
    };
    struct pipe_resource *copy = pipe->screen->resource_create(pipe->screen, &templ);
    struct r300_sampler_view *padded;

    if (!copy)
        return NULL;

    padded = (struct r300_sampler_view *)
        r300_create_sampler_view_custom(pipe, copy, &view->base,
                                        templ.width0, templ.height0);
    pipe_resource_reference(&copy, NULL);
    if (padded) {
        padded->scale_coords = true;
        padded->coord_scale[0] = (float)tex->width0 / templ.width0;
        padded->coord_scale[1] = (float)tex->height0 / templ.height0;
    }
    return padded;
}

/* Draw each level into the level of the copy with the same number. The source
 * coordinate runs from 0 to copy size / texture size on every level, and the
 * sampler of the blitter repeats the edge beyond 1. */
static bool r300_draw_padded_view(struct r300_context *r300,
                                  const struct r300_sampler_view *view)
{
    struct pipe_context *pipe = &r300->context;
    struct pipe_resource *src = view->base.texture;
    struct pipe_resource *dst = view->padded_view->texture;
    struct pipe_box srcbox;
    bool complete = true;

    u_box_2d(0, 0, dst->width0, dst->height0, &srcbox);

    for (unsigned level = view->base.u.tex.first_level;
         complete && level <= view->base.u.tex.last_level; level++) {
        struct pipe_sampler_view src_templ, *src_view;
        struct pipe_surface dst_templ, *dst_view;
        struct pipe_box dstbox;

        util_blitter_default_dst_texture(&dst_templ, dst, level, 0);
        util_blitter_default_src_texture(r300->blitter, &src_templ, src, level);
        dst_view = r300_create_surface_custom(pipe, dst, &dst_templ,
                                              dst->width0, dst->height0);
        src_view = r300_create_sampler_view_custom(pipe, src, &src_templ,
                                                   src->width0, src->height0);
        u_box_2d(0, 0, u_minify(dst->width0, level),
                 u_minify(dst->height0, level), &dstbox);

        /* The blitter divides the source box by the size of the level, so the
         * shift makes that the size of level zero. */
        complete = dst_view && src_view;
        if (complete) {
            r300_blitter_begin(r300, R300_COPY);
            util_blitter_blit_generic(r300->blitter, dst_view, &dstbox, src_view,
                                      &srcbox, src->width0 << level,
                                      src->height0 << level, PIPE_MASK_RGBA,
                                      PIPE_TEX_FILTER_LINEAR, NULL, false, false,
                                      0, NULL);
            r300_blitter_end(r300);
        }

        pipe_surface_reference(&dst_view, NULL, pipe, r300_surface_destroy);
        pipe_sampler_view_reference(&src_view, NULL);
    }
    return complete;
}

/* Choose the padded copies for the next draw, and draw those that are out of
 * date. This runs before the draw derives any state, because the blitter
 * derives its own. */
void r300_update_padded_views(struct r300_context *r300)
{
    struct r300_textures_state *state = r300->textures_state.state;
    struct r300_sampler_view *chosen[ARRAY_SIZE(state->padded_views)] = {NULL};
    const unsigned count = MIN2(state->sampler_view_count,
                                state->sampler_state_count);

    if (!SCREEN_DBG_ON(r300->screen, DBG_NPOT_MIPMAP) ||
        r300->blitter->running || r300->skip_rendering)
        return;

    for (unsigned i = 0; i < count; i++) {
        struct r300_sampler_view *view = state->sampler_views[i];
        const struct r300_sampler_state *sampler = state->sampler_states[i];
        unsigned writes;

        /* The stipple texture leaves its unit while the draw derives its state,
         * and the view of the application returns there. */
        if ((int)i == r300->pstipple_bound_unit && !r300->pstipple_draw &&
            &view->base == r300->pstipple_sampler_view)
            view = (struct r300_sampler_view *)r300->pstipple_displaced_view;

        if (!view || !sampler || !r300_wants_padded_view(r300, view, sampler))
            continue;

        writes = p_atomic_read(&r300_resource(view->base.texture)->write_count);
        if (!view->padded_view) {
            view->padded_view = (struct pipe_sampler_view *)
                r300_create_padded_view(r300, view);
            if (!view->padded_view)
                continue;
            view->padded_write_count = writes - 1;
        }
        if (view->padded_write_count != writes) {
            if (!r300_draw_padded_view(r300, view))
                continue;
            view->padded_write_count = writes;
            r300_mark_atom_dirty(r300, &r300->texture_cache_inval);
        }
        chosen[i] = (struct r300_sampler_view *)view->padded_view;
        chosen[i]->texcache_region = view->texcache_region;
    }

    /* The blitter restores the views and so clears the choice of every unit. */
    if (memcmp(state->padded_views, chosen, sizeof(chosen))) {
        memcpy(state->padded_views, chosen, sizeof(chosen));
        r300_mark_atom_dirty(r300, &r300->textures_state);
        r300_mark_atom_dirty(r300, &r300->fs_rc_constant_state);
    }
}

static bool r300_is_simple_msaa_resolve(const struct pipe_blit_info *info)
{
    unsigned dst_width = u_minify(info->dst.resource->width0, info->dst.level);
    unsigned dst_height = u_minify(info->dst.resource->height0, info->dst.level);

    return info->src.resource->nr_samples > 1 &&
           info->dst.resource->nr_samples <= 1 &&
           info->dst.resource->format == info->src.resource->format &&
           info->dst.resource->format == info->dst.format &&
           info->src.resource->format == info->src.format &&
           !info->scissor_enable &&
           !info->swizzle_enable &&
           info->mask == PIPE_MASK_RGBA &&
           dst_width == info->src.resource->width0 &&
           dst_height == info->src.resource->height0 &&
           info->dst.box.x == 0 &&
           info->dst.box.y == 0 &&
           info->dst.box.width == dst_width &&
           info->dst.box.height == dst_height &&
           info->src.box.x == 0 &&
           info->src.box.y == 0 &&
           info->src.box.width == dst_width &&
           info->src.box.height == dst_height &&
           (r300_resource(info->dst.resource)->tex.microtile != RADEON_LAYOUT_LINEAR ||
            r300_resource(info->dst.resource)->tex.macrotile[info->dst.level] != RADEON_LAYOUT_LINEAR);
}

static void r300_simple_msaa_resolve(struct pipe_context *pipe,
                                     struct pipe_resource *dst,
                                     unsigned dst_level,
                                     unsigned dst_layer,
                                     struct pipe_resource *src,
                                     enum pipe_format format)
{
    struct r300_context *r300 = r300_context(pipe);
    struct r300_surface *srcsurf, *dstsurf;
    struct pipe_surface surf_tmpl;
    struct r300_aa_state *aa = (struct r300_aa_state*)r300->aa_state.state;

    memset(&surf_tmpl, 0, sizeof(surf_tmpl));
    surf_tmpl.format = format;
    srcsurf = r300_surface(r300_create_surface(pipe, src, &surf_tmpl));

    surf_tmpl.format = format;
    surf_tmpl.level = dst_level;
    surf_tmpl.first_layer =
    surf_tmpl.last_layer = dst_layer;
    dstsurf = r300_surface(r300_create_surface(pipe, dst, &surf_tmpl));

    r300_count_texture_write(dst);

    /* Enable AA resolve. */
    aa->dest = dstsurf;
    r300->aa_state.size = 8;
    r300_mark_atom_dirty(r300, &r300->aa_state);

    /* Resolve the surface. */
    r300_blitter_begin(r300, R300_CLEAR_SURFACE);
    util_blitter_custom_color(r300->blitter, &srcsurf->base, NULL);
    r300_blitter_end(r300);

    /* Disable AA resolve. */
    aa->dest = NULL;
    r300->aa_state.size = 4;
    r300_mark_atom_dirty(r300, &r300->aa_state);

    r300_surface_destroy(pipe, &srcsurf->base);
    r300_surface_destroy(pipe, &dstsurf->base);
}

static void r300_msaa_resolve(struct pipe_context *pipe,
                              const struct pipe_blit_info *info)
{
    struct r300_context *r300 = r300_context(pipe);
    struct pipe_screen *screen = pipe->screen;
    struct pipe_resource *tmp, templ;
    struct pipe_blit_info blit;

    assert(info->src.level == 0);
    assert(info->src.box.z == 0);
    assert(info->src.box.depth == 1);
    assert(info->dst.box.depth == 1);

    if (r300_is_simple_msaa_resolve(info)) {
        r300_simple_msaa_resolve(pipe, info->dst.resource, info->dst.level,
                                 info->dst.box.z, info->src.resource,
                                 info->src.format);
        return;
    }

    /* resolve into a temporary texture, then blit */
    memset(&templ, 0, sizeof(templ));
    templ.target = PIPE_TEXTURE_2D;
    templ.format = info->src.resource->format;
    templ.width0 = info->src.resource->width0;
    templ.height0 = info->src.resource->height0;
    templ.depth0 = 1;
    templ.array_size = 1;
    templ.usage = PIPE_USAGE_DEFAULT;
    templ.flags = R300_RESOURCE_FORCE_MICROTILING;

    tmp = screen->resource_create(screen, &templ);

    /* resolve */
    r300_simple_msaa_resolve(pipe, tmp, 0, 0, info->src.resource,
                             info->src.format);

    /* blit */
    blit = *info;
    blit.src.resource = tmp;
    blit.src.box.z = 0;

    r300_blitter_begin(r300, R300_BLIT | R300_IGNORE_RENDER_COND);
    util_blitter_blit(r300->blitter, &blit, NULL);
    r300_blitter_end(r300);

    pipe_resource_reference(&tmp, NULL);
}

static void r300_blit(struct pipe_context *pipe,
                      const struct pipe_blit_info *blit)
{
    struct r300_context *r300 = r300_context(pipe);
    struct pipe_framebuffer_state *fb =
        (struct pipe_framebuffer_state*)r300->fb_state.state;
    struct pipe_blit_info info = *blit;

    /* The driver supports sRGB textures but not framebuffers. Blitting
     * from sRGB to sRGB should be the same as blitting from linear
     * to linear, so use that, This avoids incorrect linearization.
     */
    if (util_format_is_srgb(info.src.format)) {
      info.src.format = util_format_linear(info.src.format);
      info.dst.format = util_format_linear(info.dst.format);
    }

    /* MSAA resolve. */
    if (info.src.resource->nr_samples > 1 &&
        !util_format_is_depth_or_stencil(info.src.resource->format)) {
        r300_msaa_resolve(pipe, &info);
        return;
    }

    /* Can't read MSAA textures. */
    if (info.src.resource->nr_samples > 1) {
        return;
    }

    /* Blit a combined depth-stencil resource as color.
     * S8Z24 is the only supported stencil format. */
    if ((info.mask & PIPE_MASK_S) &&
        info.src.format == PIPE_FORMAT_S8_UINT_Z24_UNORM &&
        info.dst.format == PIPE_FORMAT_S8_UINT_Z24_UNORM) {
        if (info.dst.resource->nr_samples > 1) {
            /* Cannot do that with MSAA buffers. */
            info.mask &= ~PIPE_MASK_S;
            if (!(info.mask & PIPE_MASK_Z)) {
                return;
            }
        } else {
            /* Single-sample buffer. */
            info.src.format = PIPE_FORMAT_B8G8R8A8_UNORM;
            info.dst.format = PIPE_FORMAT_B8G8R8A8_UNORM;
            if (info.mask & PIPE_MASK_Z) {
                info.mask = PIPE_MASK_RGBA; /* depth+stencil */
            } else {
                info.mask = PIPE_MASK_B; /* stencil only */
            }
        }
    }

    /* Decompress ZMASK. */
    if (r300->zmask_in_use && !r300->locked_zbuffer) {
        if (fb->zsbuf.texture == info.src.resource ||
            fb->zsbuf.texture == info.dst.resource) {
            r300_decompress_zmask(r300);
        }
    }

    r300_blitter_begin(r300, R300_BLIT |
		       (info.render_condition_enable ? 0 : R300_IGNORE_RENDER_COND));
    util_blitter_blit(r300->blitter, &info, NULL);
    r300_blitter_end(r300);
}

static void r300_flush_resource(struct pipe_context *ctx,
				struct pipe_resource *resource)
{
}

void r300_init_blit_functions(struct r300_context *r300)
{
    r300->context.clear = r300_clear;
    r300->context.clear_render_target = r300_clear_render_target;
    r300->context.clear_depth_stencil = r300_clear_depth_stencil;
    r300->context.resource_copy_region = r300_resource_copy_region;
    r300->context.blit = r300_blit;
    r300->context.flush_resource = r300_flush_resource;
}
