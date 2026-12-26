/*
 * Copyright 2008 Corbin Simpson <MostAwesomeDude@gmail.com>
 * Copyright 2010 Marek Olšák <maraeo@gmail.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef R300_SCREEN_H
#define R300_SCREEN_H

#include "amd/r300/common/r300_chipset.h"
#include "r300_hb_tcl.h"
#include "r300_r2vb.h"
#include "winsys/radeon_winsys.h"
#include "pipe/p_screen.h"
#include "util/disk_cache.h"
#include "util/slab.h"
#include "util/u_thread.h"
#include <stdio.h>

struct r300_screen {
    /* Parent class */
    struct pipe_screen screen;

    struct radeon_winsys *rws;

    /* Chipset info and capabilities. */
    struct radeon_info info;
    struct r300_capabilities caps;

    /** Combination of DBG_xxx flags */
    unsigned debug;

    struct disk_cache *disk_shader_cache;

    struct slab_parent_pool pool_transfers;

    /* The MSAA texture with CMASK access; */
    struct pipe_resource *cmask_resource;
    mtx_t cmask_mutex;

    struct {
#define OPT_BOOL(name, dflt, description) bool name : 1;
#include "r300_debug_options.h"
    } options;

    /* Route gates captured once for this screen after chipset discovery. */
    struct r300_r2vb_runtime_config r2vb;

    /* RS485M hybrid-TCL VAP resource config, kept separate from caps.has_tcl.
     * Populated once at screen create by r300_hb_tcl_init; the static
     * TCL_BYPASS VAP_CNTL setup reads it through r300_hb_tcl_vap_cntl. */
    struct r300_hb_tcl_config hb_tcl;

    /* R300_EXPERIMENTAL_ATI2N=1 opt-in, read once at screen create.  Gates
     * ATI2N (RGTC2) sampler advertisement on R300-class parts; see
     * r300_is_format_supported. */
    bool experimental_ati2n;
};

static inline const struct r300_r2vb_runtime_config *
r300_screen_r2vb_config(const struct r300_screen *screen)
{
    return &screen->r2vb;
}


/* Convenience cast wrappers. */
static inline struct r300_screen* r300_screen(struct pipe_screen* screen) {
    return (struct r300_screen*)screen;
}

static inline struct radeon_winsys *
radeon_winsys(struct pipe_screen *screen) {
    return r300_screen(screen)->rws;
}

static inline unsigned
r300_hyperz_pipe_count(const struct r300_screen *screen)
{
   if (screen->caps.family == CHIP_RV530)
      return screen->info.r300_num_z_pipes;
   return screen->info.r300_num_gb_pipes;
}

/* Debug functionality. */

/**
 * Debug flags to disable/enable certain groups of debugging outputs.
 *
 * \note These may be rather coarse, and the grouping may be impractical.
 * If you find, while debugging the driver, that a different grouping
 * of these flags would be beneficial, just feel free to change them
 * but make sure to update the documentation in r300_debug.c to reflect
 * those changes.
 */
/*@{*/

/* Logging. */
#define DBG_PSC         (1 << 0)
#define DBG_FP          (1 << 1)
#define DBG_VP          (1 << 2)
#define DBG_SWTCL       (1 << 3)
#define DBG_DRAW        (1 << 4)
#define DBG_TEX         (1 << 5)
#define DBG_TEXALLOC    (1 << 6)
#define DBG_RS          (1 << 7)
#define DBG_FB          (1 << 8)
#define DBG_RS_BLOCK    (1 << 9)
#define DBG_CBZB        (1 << 10)
#define DBG_HYPERZ      (1 << 11)
#define DBG_SCISSOR     (1 << 12)
#define DBG_INFO        (1 << 13)
#define DBG_MSAA        (1 << 14)
/* Features. */
#define DBG_ANISOHQ     (1 << 16)
#define DBG_NO_TILING   (1 << 17)
#define DBG_NO_IMMD     (1 << 18)
#define DBG_NO_OPT      (1 << 19)
#define DBG_NO_CBZB     (1 << 20)
#define DBG_NO_ZMASK    (1 << 21)
#define DBG_NO_HIZ      (1 << 22)
#define DBG_NO_CMASK    (1 << 23)
#define DBG_NO_TCL      (1 << 25)
#define DBG_IEEEMATH    (1 << 26)
#define DBG_FFMATH      (1 << 27)
#define DBG_DUMMYSH     (1 << 28)
#define DBG_NPOT_MIPMAP (1 << 29)
/*@}*/
static inline bool SCREEN_DBG_ON(struct r300_screen * screen, unsigned flags)
{
    return (screen->debug & flags) ? true : false;
}

static inline void SCREEN_DBG(struct r300_screen * screen, unsigned flags,
                              const char * fmt, ...)
{
    if (SCREEN_DBG_ON(screen, flags)) {
        va_list va;
        va_start(va, fmt);
        vfprintf(stderr, fmt, va);
        va_end(va);
    }
}

void r300_init_debug(struct r300_screen* ctx);

bool r300_is_blending_supported(struct r300_screen *rscreen,
                                enum pipe_format format);

void r300_init_screen_resource_functions(struct r300_screen *r300screen);

void r300_screen_init_nir_options(struct r300_screen *r300screen);

#endif /* R300_SCREEN_H */
