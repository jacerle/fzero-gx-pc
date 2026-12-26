/*
 * Native 64-bit host GX bridge (Phase 3).
 *
 * Supplies the hardware-register and 64-bit-address Dolphin GX APIs that cannot be compiled
 * directly from retail src/dol/gx/{GXInit,GXFifo,GXFrameBuf,GXMisc,GXTexture,GXDisplayList,GXPerf}.c:
 *  - Global GXData context (`gx`), dummy MMIO register blocks, and render-mode tables
 *  - Write-gather pipe sink (`GXPortWrite`) with display-list capture (`GXBeginDisplayList`/`GXEndDisplayList`)
 *  - 64-bit texture/EFB-copy handle table so 32-byte `GXTexObj` round-trips cleanly on x86_64
 *  - FIFO management, EFB copy-to-disp/tex, draw-sync/draw-done deferred callbacks, peek/poke, perf counters
 */

#include <dolphin/gx.h>
#include <dolphin/gx/GXFunc.h>
#include <dolphin/gx/GXInternal.h>
#include <dolphin/gx/GXPriv.h>
#include <dolphin/gx/GXRenderMode.h>
#include <dolphin/gx/GXTexObj.h>

#include "sdk/sdk_internal.h"
#include "fzgx_port/platform_api.h"

#include <string.h>

/* ---------------------------------------------------------------- Globals & MMIO Stand-ins */

static GXData s_gx_data;
GXData *const gx = &s_gx_data;

static u32 s_dummy_pi_regs[64];
static u16 s_dummy_cp_regs[64];
static u16 s_dummy_pe_regs[64];
static u16 s_dummy_mem_regs[64];

void *__piReg = s_dummy_pi_regs;
void *__cpReg = s_dummy_cp_regs;
void *__peReg = s_dummy_pe_regs;
void *__memReg = s_dummy_mem_regs;

static GXFifoObj s_default_fifo;
__GXFifoObj *gx_cpu_fifo = (__GXFifoObj *)&s_default_fifo;
__GXFifoObj *gx_gp_fifo = (__GXFifoObj *)&s_default_fifo;

/* Standard retail GXRenderModeObj tables (matching src/dol/gx/GXFrameBuf.c). */
GXRenderModeObj GXNtsc480IntDf = {
    VI_TVMODE_NTSC_INT,
    640, 480, 480,
    40, 0,
    640, 480,
    VI_XFBMODE_DF,
    FALSE,
    FALSE,
    {{6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}},
    {8, 8, 10, 12, 10, 8, 8},
};

GXRenderModeObj GXNtsc480Int = {
    VI_TVMODE_NTSC_INT,
    640, 480, 480,
    40, 0,
    640, 480,
    VI_XFBMODE_DF,
    FALSE,
    FALSE,
    {{6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}},
    {0, 0, 21, 22, 21, 0, 0},
};

GXRenderModeObj GXNtsc480Prog = {
    VI_TVMODE_NTSC_PROG,
    640, 480, 480,
    40, 0,
    640, 480,
    VI_XFBMODE_SF,
    FALSE,
    FALSE,
    {{6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}},
    {0, 0, 21, 22, 21, 0, 0},
};

GXRenderModeObj GXMpal480IntDf = {
    VI_TVMODE_MPAL_INT,
    640, 480, 480,
    40, 0,
    640, 480,
    VI_XFBMODE_DF,
    FALSE,
    FALSE,
    {{6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}},
    {8, 8, 10, 12, 10, 8, 8},
};

GXRenderModeObj GXPal528IntDf = {
    VI_TVMODE_PAL_INT,
    640, 528, 528,
    40, 23,
    640, 528,
    VI_XFBMODE_DF,
    FALSE,
    FALSE,
    {{6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}},
    {8, 8, 10, 12, 10, 8, 8},
};

GXRenderModeObj GXEurgb60Hz480IntDf = {
    VI_TVMODE_EURGB60_INT,
    640, 480, 480,
    40, 0,
    640, 480,
    VI_XFBMODE_DF,
    FALSE,
    FALSE,
    {{6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}, {6, 6}},
    {8, 8, 10, 12, 10, 8, 8},
};

/* ---------------------------------------------------------------- Internal Host State */

#define FZGX_MAX_TEX_HANDLES 32768u
#define FZGX_TEX_HASH_SIZE 65536u
#define FZGX_EFB_TEX_ID_BASE 0x10000u

static void *s_tex_ptrs[FZGX_MAX_TEX_HANDLES];
static u8 s_tex_is_efb[FZGX_MAX_TEX_HANDLES];
static u32 s_tex_hash[FZGX_TEX_HASH_SIZE];
static u32 s_tex_handle_count; /* 1-based slots: 1..s_tex_handle_count */

/* Display list capture state. */
static BOOL s_dl_active;
static u8 *s_dl_buf;
static u32 s_dl_cap;
static u32 s_dl_pos;
static BOOL s_dl_overflow;
static GXData s_dl_saved_gx;

/* Sync / callback / copy / peek state. */
static GXDrawSyncCallback s_draw_sync_cb;
static GXDrawDoneCallback s_draw_done_cb;
static GXBreakPtCallback s_breakpt_cb;
static BOOL s_draw_done_flag = TRUE;
static u16 s_last_draw_sync_token;

static u32 s_copy_clear_argb = 0xFF000000u;
static u32 s_copy_clear_z = 0x00FFFFFFu;
static u16 s_tex_copy_dst_w;
static u16 s_tex_copy_dst_h;
static u32 s_tex_copy_dst_fmt = 6u; /* GX_TF_RGBA8 */
static u8 s_poke_alpha_read;

static const u8 s_tex_mode0_ids[8] = {0x80, 0x81, 0x82, 0x83, 0xA0, 0xA1, 0xA2, 0xA3};
static const u8 s_tex_mode1_ids[8] = {0x84, 0x85, 0x86, 0x87, 0xA4, 0xA5, 0xA6, 0xA7};
static const u8 s_tex_image0_ids[8] = {0x88, 0x89, 0x8A, 0x8B, 0xA8, 0xA9, 0xAA, 0xAB};
static const u8 s_tex_image1_ids[8] = {0x8C, 0x8D, 0x8E, 0x8F, 0xAC, 0xAD, 0xAE, 0xAF};
static const u8 s_tex_image2_ids[8] = {0x90, 0x91, 0x92, 0x93, 0xB0, 0xB1, 0xB2, 0xB3};
static const u8 s_tex_image3_ids[8] = {0x94, 0x95, 0x96, 0x97, 0xB4, 0xB5, 0xB6, 0xB7};
static const u8 s_tex_tlut_ids[8] = {0x98, 0x99, 0x9A, 0x9B, 0xB8, 0xB9, 0xBA, 0xBB};
static const u8 s_gx2hw_filt_conv[6] = {0x00, 0x04, 0x01, 0x05, 0x02, 0x06};

typedef struct HostGXTexObjInt {
    u32 mode0;
    u32 mode1;
    u32 image0;
    u32 image3;
    u32 userData;
    GXTexFmt fmt;
    u32 tlutName;
    u16 loadCnt;
    u8 loadFmt;
    u8 flags;
} HostGXTexObjInt;

typedef struct HostGXTexRegionInt {
    u32 image1;
    u32 image2;
    u16 sizeEven;
    u16 sizeOdd;
    u8 is32bMipmap;
    u8 isCached;
} HostGXTexRegionInt;

typedef struct HostGXTlutObjInt {
    u32 tlut;
    u32 loadTlut0;
    u16 numEntries;
} HostGXTlutObjInt;

typedef struct HostGXTlutRegionInt {
    u32 loadTlut1;
    HostGXTlutObjInt tlutObj;
} HostGXTlutRegionInt;

static u32 tex_ptr_hash(uintptr_t raw) {
    uintptr_t h = raw ^ (raw >> 16) ^ (raw >> 32);
    return (u32)((h * 0x9E3779B1u) >> 16) & (FZGX_TEX_HASH_SIZE - 1u);
}

static u32 tex_handle_intern(void *ptr) {
    uintptr_t raw;
    uintptr_t phys;
    u32 idx;
    if (ptr == NULL) {
        return 0;
    }
    raw = (uintptr_t)ptr;
    /* Recognize a synthetic handle round-tripped via GXGetTexObjData(tex) or
     * GXGetTexObjAll(tex, &addr, ...) + 0x80000000 (OSPhysicalToCached, e.g.
     * screen_effect_b.c course map HUD) / + 0xC0000000 (OSPhysicalToUncached). */
    if ((raw & 0x1Fu) == 0u) {
        const uintptr_t max_span = (uintptr_t)FZGX_MAX_TEX_HANDLES << 5;
        phys = raw;
        if (phys >= 0x80000000u && phys < 0x80000000u + max_span) {
            phys -= 0x80000000u;
        } else if (phys >= 0xC0000000u && phys < 0xC0000000u + max_span) {
            phys -= 0xC0000000u;
        }
        if (phys >= 32u && (phys >> 5) <= (uintptr_t)s_tex_handle_count) {
            return (u32)(phys >> 5);
        }
    }
    idx = tex_ptr_hash(raw);
    while (s_tex_hash[idx] != 0u) {
        u32 slot = s_tex_hash[idx];
        if (s_tex_ptrs[slot] == ptr) {
            return slot;
        }
        idx = (idx + 1u) & (FZGX_TEX_HASH_SIZE - 1u);
    }
    if (s_tex_handle_count + 1u < FZGX_MAX_TEX_HANDLES) {
        s_tex_handle_count++;
        s_tex_ptrs[s_tex_handle_count] = ptr;
        s_tex_is_efb[s_tex_handle_count] = 0;
        s_tex_hash[idx] = s_tex_handle_count;
        return s_tex_handle_count;
    }
    /* Table full: overwrite slot 1 rather than silently dropping to 0. */
    s_tex_ptrs[1] = ptr;
    s_tex_is_efb[1] = 0;
    return 1;
}

void fzgx_gx_invalidate_tex_ptr(const void *ptr) {
    u32 idx;
    if (ptr == NULL || s_tex_handle_count == 0u) {
        return;
    }
    idx = tex_ptr_hash((uintptr_t)ptr);
    while (s_tex_hash[idx] != 0u) {
        u32 slot = s_tex_hash[idx];
        if (s_tex_ptrs[slot] == ptr) {
            if (!s_tex_is_efb[slot]) {
                fzgx_gx_invalidate_texture((int32_t)slot);
            }
            return;
        }
        idx = (idx + 1u) & (FZGX_TEX_HASH_SIZE - 1u);
    }
}

void *fzgx_gx_resolve_tex_ptr(u32 handle_addr) {
    u32 phys = handle_addr;
    u32 id;
    if (phys >= 0x80000000u && phys < 0x80000000u + (FZGX_MAX_TEX_HANDLES << 5)) {
        phys -= 0x80000000u;
    } else if (phys >= 0xC0000000u && phys < 0xC0000000u + (FZGX_MAX_TEX_HANDLES << 5)) {
        phys -= 0xC0000000u;
    }
    id = phys >> 5;
    if (id == 0u || id > s_tex_handle_count) {
        return NULL;
    }
    return s_tex_ptrs[id];
}

void fzgx_gx_host_reset(void) {
    memset(&s_gx_data, 0, sizeof(s_gx_data));
    memset(s_dummy_pi_regs, 0, sizeof(s_dummy_pi_regs));
    memset(s_dummy_cp_regs, 0, sizeof(s_dummy_cp_regs));
    memset(s_dummy_pe_regs, 0, sizeof(s_dummy_pe_regs));
    memset(s_dummy_mem_regs, 0, sizeof(s_dummy_mem_regs));
    memset(&s_default_fifo, 0, sizeof(s_default_fifo));
    memset(s_tex_ptrs, 0, sizeof(s_tex_ptrs));
    memset(s_tex_is_efb, 0, sizeof(s_tex_is_efb));
    memset(s_tex_hash, 0, sizeof(s_tex_hash));
    s_tex_handle_count = 0;
    gx_cpu_fifo = (__GXFifoObj *)&s_default_fifo;
    gx_gp_fifo = (__GXFifoObj *)&s_default_fifo;

    s_dl_active = FALSE;
    s_dl_buf = NULL;
    s_dl_cap = 0;
    s_dl_pos = 0;
    s_dl_overflow = FALSE;

    s_draw_sync_cb = NULL;
    s_draw_done_cb = NULL;
    s_breakpt_cb = NULL;
    s_draw_done_flag = TRUE;
    s_last_draw_sync_token = 0;
    s_copy_clear_argb = 0xFF000000u;
    s_copy_clear_z = 0x00FFFFFFu;
    s_tex_copy_dst_w = 0;
    s_tex_copy_dst_h = 0;
    s_poke_alpha_read = 0;

    fzgx_gx_reset_state();
}

/* ---------------------------------------------------------------- Write-Gather Pipe Sink */

void GXPortWrite(u32 bits, u32 size) {
    if (s_dl_active) {
        if (s_dl_buf == NULL || s_dl_pos + size > s_dl_cap) {
            s_dl_overflow = TRUE;
            return;
        }
        switch (size) {
        case 1:
            s_dl_buf[s_dl_pos++] = (u8)(bits & 0xFFu);
            break;
        case 2:
            s_dl_buf[s_dl_pos++] = (u8)((bits >> 8) & 0xFFu);
            s_dl_buf[s_dl_pos++] = (u8)(bits & 0xFFu);
            break;
        case 4:
            s_dl_buf[s_dl_pos++] = (u8)((bits >> 24) & 0xFFu);
            s_dl_buf[s_dl_pos++] = (u8)((bits >> 16) & 0xFFu);
            s_dl_buf[s_dl_pos++] = (u8)((bits >> 8) & 0xFFu);
            s_dl_buf[s_dl_pos++] = (u8)(bits & 0xFFu);
            break;
        default:
            break;
        }
        return;
    }

    switch (size) {
    case 1:
        fzgx_gx_fifo_u8((uint8_t)(bits & 0xFFu));
        break;
    case 2:
        fzgx_gx_fifo_u16((uint16_t)(bits & 0xFFFFu));
        break;
    case 4:
        fzgx_gx_fifo_u32(bits);
        break;
    default:
        break;
    }
}

/* ---------------------------------------------------------------- Display Lists */

void GXBeginDisplayList(void *start, u32 size) {
    if (gx->dirtyState != 0) {
        __GXSetDirtyState();
    }
    if (gx->dlSaveContext != 0) {
        memcpy(&s_dl_saved_gx, gx, sizeof(GXData));
    }
    s_dl_buf = (u8 *)start;
    s_dl_cap = size;
    s_dl_pos = 0;
    s_dl_overflow = (start == NULL || size == 0);
    s_dl_active = TRUE;
    gx->inDispList = 1;
}

u32 GXEndDisplayList(void) {
    u32 result;

    if (gx->dirtyState != 0) {
        __GXSetDirtyState();
    }

    if (!s_dl_overflow) {
        /* Pad to a 32-byte boundary with GX_NOP (0x00), matching hardware WGPipe flush. */
        u32 padded = (s_dl_pos + 31u) & ~31u;
        if (padded > s_dl_cap) {
            s_dl_overflow = TRUE;
        } else {
            while (s_dl_pos < padded) {
                s_dl_buf[s_dl_pos++] = 0x00u;
            }
        }
    }

    result = s_dl_overflow ? 0u : s_dl_pos;
    s_dl_active = FALSE;
    s_dl_buf = NULL;
    s_dl_cap = 0;
    s_dl_pos = 0;
    s_dl_overflow = FALSE;

    if (gx->dlSaveContext != 0) {
        BOOL enabled = OSDisableInterrupts();
        u32 saved_cp = gx->cpEnable;
        memcpy(gx, &s_dl_saved_gx, sizeof(GXData));
        gx->cpEnable = saved_cp;
        OSRestoreInterrupts(enabled);
    }
    gx->inDispList = 0;
    return result;
}

void GXCallDisplayList(void *list, u32 nbytes) {
    if (gx->dirtyState != 0) {
        __GXSetDirtyState();
    }
    if (list == NULL || nbytes == 0) {
        return;
    }
    if (s_dl_active) {
        /* Copy inline if nested inside a display list. */
        if (s_dl_pos + nbytes <= s_dl_cap) {
            memcpy(s_dl_buf + s_dl_pos, list, nbytes);
            s_dl_pos += nbytes;
        } else {
            s_dl_overflow = TRUE;
        }
        return;
    }
    fzgx_gx_submit_display_list(list, nbytes);
}

/* ---------------------------------------------------------------- FIFO Management */

void __GXFifoInit(void) {
    gx_cpu_fifo = NULL;
    gx_gp_fifo = NULL;
}

void GXInitFifoLimits(GXFifoObj *fifo, u32 hiWatermark, u32 loWatermark) {
    __GXFifoObj *realFifo = (__GXFifoObj *)fifo;
    if (realFifo == NULL) {
        return;
    }
    realFifo->hiWatermark = hiWatermark;
    realFifo->loWatermark = loWatermark;
}

void GXInitFifoPtrs(GXFifoObj *fifo, void *readPtr, void *writePtr) {
    __GXFifoObj *realFifo = (__GXFifoObj *)fifo;
    BOOL enabled;
    if (realFifo == NULL) {
        return;
    }
    enabled = OSDisableInterrupts();
    realFifo->rdPtr = readPtr;
    realFifo->wrPtr = writePtr;
    realFifo->count = (s32)((u8 *)writePtr - (u8 *)readPtr);
    if (realFifo->count < 0) {
        realFifo->count += (s32)realFifo->size;
    }
    OSRestoreInterrupts(enabled);
}

void GXInitFifoBase(GXFifoObj *fifo, void *base, u32 size) {
    __GXFifoObj *realFifo = (__GXFifoObj *)fifo;
    if (realFifo == NULL) {
        return;
    }
    realFifo->base = (u8 *)base;
    realFifo->top = (u8 *)base + (size >= 4u ? size - 4u : 0u);
    realFifo->size = size;
    realFifo->count = 0;
    GXInitFifoLimits(fifo, size > 0x4000u ? size - 0x4000u : size, (size >> 1) & ~0x1Fu);
    GXInitFifoPtrs(fifo, base, base);
}

void GXSetCPUFifo(GXFifoObj *fifo) {
    __GXFifoObj *realFifo = (__GXFifoObj *)fifo;
    gx_cpu_fifo = realFifo;
    if (realFifo != NULL) {
        realFifo->bind_cpu = 1;
    }
}

void GXSetGPFifo(GXFifoObj *fifo) {
    __GXFifoObj *realFifo = (__GXFifoObj *)fifo;
    gx_gp_fifo = realFifo;
    if (realFifo != NULL) {
        realFifo->bind_gp = 1;
    }
}

void __GXSaveCPUFifoAux(__GXFifoObj *realFifo) {
    if (realFifo == NULL) {
        return;
    }
    fzgx_gx_flush_fifo();
    realFifo->rdPtr = realFifo->wrPtr;
    realFifo->count = 0;
}

void GXSaveCPUFifo(GXFifoObj *fifo) {
    __GXSaveCPUFifoAux((__GXFifoObj *)fifo);
}

GXFifoObj *GXGetCPUFifo(void) {
    return (GXFifoObj *)gx_cpu_fifo;
}

GXFifoObj *GXGetGPFifo(void) {
    return (GXFifoObj *)gx_gp_fifo;
}

void GXGetFifoPtrs(GXFifoObj *fifo, void **readPtr, void **writePtr) {
    __GXFifoObj *realFifo = (__GXFifoObj *)fifo;
    if (realFifo == NULL) {
        if (readPtr != NULL) {
            *readPtr = NULL;
        }
        if (writePtr != NULL) {
            *writePtr = NULL;
        }
        return;
    }
    if (readPtr != NULL) {
        *readPtr = realFifo->rdPtr;
    }
    if (writePtr != NULL) {
        *writePtr = realFifo->wrPtr;
    }
}

void GXGetGPStatus(GXBool *overhi, GXBool *underlow, GXBool *readIdle, GXBool *cmdIdle, GXBool *brkpt) {
    if (overhi != NULL) {
        *overhi = FALSE;
    }
    if (underlow != NULL) {
        *underlow = FALSE;
    }
    if (readIdle != NULL) {
        *readIdle = TRUE;
    }
    if (cmdIdle != NULL) {
        *cmdIdle = TRUE;
    }
    if (brkpt != NULL) {
        *brkpt = FALSE;
    }
}

GXBreakPtCallback GXSetBreakPtCallback(GXBreakPtCallback callback) {
    GXBreakPtCallback old = s_breakpt_cb;
    s_breakpt_cb = callback;
    return old;
}

/* ---------------------------------------------------------------- Textures */

static void get_tex_tile_shift(GXTexFmt format, u32 *widthTiles, u32 *heightTiles) {
    switch ((u32)format) {
    case GX_TF_I4:
    case GX_TF_C4:
    case GX_TF_CMPR:
    case GX_CTF_R4:
    case GX_CTF_Z4:
        *widthTiles = 3;
        *heightTiles = 3;
        break;
    case GX_TF_I8:
    case GX_TF_IA4:
    case GX_TF_C8:
    case GX_TF_Z8:
    case GX_CTF_RA4:
    case GX_CTF_R8:
    case GX_CTF_G8:
    case GX_CTF_B8:
    case GX_CTF_RG8:
    case GX_CTF_Z8M:
    case GX_CTF_Z8L:
        *widthTiles = 3;
        *heightTiles = 2;
        break;
    case GX_TF_IA8:
    case GX_TF_RGB565:
    case GX_TF_RGB5A3:
    case GX_TF_RGBA8:
    case GX_TF_C14X2:
    case GX_TF_Z16:
    case GX_TF_Z24X8:
    case GX_CTF_RA8:
    case GX_CTF_GB8:
    case 44:
    case GX_CTF_Z16L:
        *widthTiles = 2;
        *heightTiles = 2;
        break;
    default:
        *widthTiles = 0;
        *heightTiles = 0;
        break;
    }
}

void __GetImageTileCount(GXTexFmt format, u16 width, u16 height, u32 *a, u32 *b, u32 *c) {
    u32 widthTiles;
    u32 heightTiles;
    get_tex_tile_shift(format, &widthTiles, &heightTiles);
    if (width == 0) {
        width = 1;
    }
    if (height == 0) {
        height = 1;
    }
    *a = ((u32)width + (1u << widthTiles) - 1u) >> widthTiles;
    *b = ((u32)height + (1u << heightTiles) - 1u) >> heightTiles;
    *c = (format == GX_TF_RGBA8 || format == GX_TF_Z24X8) ? 2u : 1u;
}

u32 GXGetTexBufferSize(u16 width, u16 height, u32 format, GXBool mipmap, u8 max_lod) {
    u32 widthTiles;
    u32 heightTiles;
    u32 tileSize;
    u32 bufferSize;
    u32 numX;
    u32 numY;
    u32 i;

    get_tex_tile_shift((GXTexFmt)format, &widthTiles, &heightTiles);
    tileSize = (format == GX_TF_RGBA8 || format == GX_TF_Z24X8) ? 0x40u : 0x20u;

    if (mipmap == (GXBool)1) {
        bufferSize = 0;
        for (i = 0; i < max_lod; ++i) {
            numX = ((u32)width + (1u << widthTiles) - 1u) >> widthTiles;
            numY = ((u32)height + (1u << heightTiles) - 1u) >> heightTiles;
            bufferSize += numX * numY * tileSize;
            if (width == 1 && height == 1) {
                break;
            }
            width = (width > 1) ? (u16)(width >> 1) : 1;
            height = (height > 1) ? (u16)(height >> 1) : 1;
        }
    } else {
        numX = ((u32)width + (1u << widthTiles) - 1u) >> widthTiles;
        numY = ((u32)height + (1u << heightTiles) - 1u) >> heightTiles;
        bufferSize = numX * numY * tileSize;
    }
    return bufferSize;
}

static u32 host_log2_u16(u16 v) {
    u32 lg = 0;
    while (v > 1u) {
        v >>= 1;
        lg++;
    }
    return lg;
}

static u32 host_tex_mip_levels(const HostGXTexObjInt *t) {
    u32 w;
    u32 h;
    u32 max_possible;
    u32 lmax_int;
    u32 levels;
    if ((t->flags & 1u) == 0u) {
        return 1u;
    }
    w = (t->image0 & 0x3FFu) + 1u;
    h = ((t->image0 >> 10) & 0x3FFu) + 1u;
    max_possible = host_log2_u16((u16)(w > h ? w : h)) + 1u;
    lmax_int = ((t->mode1 >> 8) & 0xFFu) >> 4;
    levels = lmax_int + 1u;
    if (levels > max_possible) {
        levels = max_possible;
    }
    return levels > 0u ? levels : 1u;
}

void GXInitTexObj(GXTexObj *obj, void *image_ptr, u16 width, u16 height, GXTexFmt format,
                  GXTexWrapMode wrap_s, GXTexWrapMode wrap_t, GXBool mipmap) {
    HostGXTexObjInt *t = (HostGXTexObjInt *)obj;
    u32 handle_id;
    u16 rowT;
    u16 colT;
    u32 row_tile_count;
    u32 column_tile_count;

    memset(t, 0, sizeof(*t));
    SET_REG_FIELD(t->mode0, 2, 0, wrap_s);
    SET_REG_FIELD(t->mode0, 2, 2, wrap_t);
    SET_REG_FIELD(t->mode0, 1, 4, 1);

    if (mipmap) {
        u32 maxLOD = host_log2_u16(width > height ? width : height);
        u8 lmax = (u8)(16u * maxLOD);
        t->flags |= 1;
        if ((u32)format == (u32)GX_TF_C4 || (u32)format == (u32)GX_TF_C8 || (u32)format == (u32)GX_TF_C14X2) {
            SET_REG_FIELD(t->mode0, 3, 5, 5);
        } else {
            SET_REG_FIELD(t->mode0, 3, 5, 6);
        }
        SET_REG_FIELD(t->mode1, 8, 8, lmax);
    } else {
        SET_REG_FIELD(t->mode0, 3, 5, 4);
    }

    t->fmt = format;
    SET_REG_FIELD(t->image0, 10, 0, (width > 0 ? width - 1u : 0u));
    SET_REG_FIELD(t->image0, 10, 10, (height > 0 ? height - 1u : 0u));
    SET_REG_FIELD(t->image0, 4, 20, (u32)format & 0xFu);

    handle_id = tex_handle_intern(image_ptr);
    SET_REG_FIELD(t->image3, 21, 0, handle_id);
    if (handle_id > 0u && s_tex_ptrs[handle_id] != NULL && width > 0u && height > 0u) {
        fzgx_gx_register_texture_mips((int32_t)handle_id, s_tex_ptrs[handle_id], width, height,
                                      (u32)format & 0xFu, host_tex_mip_levels(t), true);
    }

    switch ((u32)format & 0xFu) {
    case GX_TF_I4:
    case 8:
        t->loadFmt = 1;
        rowT = 3;
        colT = 3;
        break;
    case GX_TF_I8:
    case GX_TF_IA4:
    case 9:
        t->loadFmt = 2;
        rowT = 3;
        colT = 2;
        break;
    case GX_TF_IA8:
    case GX_TF_RGB565:
    case GX_TF_RGB5A3:
    case 10:
        t->loadFmt = 2;
        rowT = 2;
        colT = 2;
        break;
    case GX_TF_RGBA8:
        t->loadFmt = 3;
        rowT = 2;
        colT = 2;
        break;
    case GX_TF_CMPR:
        t->loadFmt = 0;
        rowT = 3;
        colT = 3;
        break;
    default:
        t->loadFmt = 2;
        rowT = 2;
        colT = 2;
        break;
    }

    row_tile_count = ((u32)width + (1u << rowT) - 1u) >> rowT;
    column_tile_count = ((u32)height + (1u << colT) - 1u) >> colT;
    t->loadCnt = (u16)((row_tile_count * column_tile_count) & 0x7FFFu);
    t->flags |= 2;
}

void GXInitTexObjLOD(GXTexObj *obj, GXTexFilter min_filt, GXTexFilter mag_filt, f32 min_lod, f32 max_lod,
                     f32 lod_bias, u8 bias_clamp, u8 do_edge_lod, GXAnisotropy max_aniso) {
    HostGXTexObjInt *t = (HostGXTexObjInt *)obj;
    u8 lbias;
    u8 lmin;
    u8 lmax;

    if (lod_bias < -4.0f) {
        lod_bias = -4.0f;
    } else if (lod_bias >= 4.0f) {
        lod_bias = 3.99f;
    }
    lbias = (u8)(s8)(32.0f * lod_bias);
    SET_REG_FIELD(t->mode0, 8, 9, lbias);
    SET_REG_FIELD(t->mode0, 1, 4, (mag_filt == GX_LINEAR) ? 1u : 0u);
    SET_REG_FIELD(t->mode0, 3, 5, ((u32)min_filt < 6u) ? s_gx2hw_filt_conv[min_filt] : 0u);
    SET_REG_FIELD(t->mode0, 1, 8, do_edge_lod ? 0u : 1u);
    SET_REG_FIELD(t->mode0, 1, 17, 0);
    SET_REG_FIELD(t->mode0, 1, 18, 0);
    SET_REG_FIELD(t->mode0, 2, 19, (u32)max_aniso);
    SET_REG_FIELD(t->mode0, 1, 21, bias_clamp);

    if (min_lod < 0.0f) {
        min_lod = 0.0f;
    } else if (min_lod > 10.0f) {
        min_lod = 10.0f;
    }
    if (max_lod < 0.0f) {
        max_lod = 0.0f;
    } else if (max_lod > 10.0f) {
        max_lod = 10.0f;
    }
    lmin = (u8)(16.0f * min_lod);
    lmax = (u8)(16.0f * max_lod);
    SET_REG_FIELD(t->mode1, 8, 0, lmin);
    SET_REG_FIELD(t->mode1, 8, 8, lmax);
    {
        u32 handle_id = t->image3 & 0x1FFFFFu;
        if (handle_id > 0u && handle_id <= s_tex_handle_count && !s_tex_is_efb[handle_id] &&
            s_tex_ptrs[handle_id] != NULL) {
            u32 w = (t->image0 & 0x3FFu) + 1u;
            u32 h = ((t->image0 >> 10) & 0x3FFu) + 1u;
            u32 fmt = (t->image0 >> 20) & 0xFu;
            fzgx_gx_register_texture_mips((int32_t)handle_id, s_tex_ptrs[handle_id], w, h, fmt,
                                          host_tex_mip_levels(t), false);
        }
    }
}

void GXInitTexObjCI(GXTexObj *obj, void *image_ptr, u16 width, u16 height, u32 format,
                    u32 wrap_s, u32 wrap_t, u8 mipmap, u32 tlut_name) {
    HostGXTexObjInt *t = (HostGXTexObjInt *)obj;
    GXInitTexObj(obj, image_ptr, width, height, (GXTexFmt)format,
                 (GXTexWrapMode)wrap_s, (GXTexWrapMode)wrap_t, (GXBool)mipmap);
    t->flags &= (u8)~2u;
    t->tlutName = tlut_name;
}

void GXInitTexObjTlut(GXTexObj *obj, u32 tlut_name) {
    HostGXTexObjInt *t = (HostGXTexObjInt *)obj;
    if (t != NULL) {
        t->tlutName = tlut_name;
    }
}

void GXInitTlutObj(GXTlutObj *tlut_obj, void *lut, u32 fmt, u16 n_entries) {
    HostGXTlutObjInt *t = (HostGXTlutObjInt *)tlut_obj;
    u32 handle_id;
    if (t == NULL) {
        return;
    }
    memset(t, 0, sizeof(*t));
    SET_REG_FIELD(t->tlut, 2, 10, fmt & 3u);
    handle_id = tex_handle_intern(lut);
    SET_REG_FIELD(t->loadTlut0, 21, 0, handle_id);
    SET_REG_FIELD(t->loadTlut0, 8, 24, 0x64);
    t->numEntries = n_entries;
    if (handle_id > 0u && s_tex_ptrs[handle_id] != NULL && n_entries > 0u) {
        fzgx_gx_register_tlut_data((int32_t)handle_id, s_tex_ptrs[handle_id], (u32)n_entries);
    }
}

void GXLoadTlut(GXTlutObj *tlut_obj, u32 tlut_name) {
    HostGXTlutObjInt *t = (HostGXTlutObjInt *)tlut_obj;
    HostGXTlutRegionInt *r;
    u32 tlut_offset;
    if (t == NULL || gx->tlutRegionCallback == NULL) {
        return;
    }
    r = (HostGXTlutRegionInt *)gx->tlutRegionCallback(tlut_name);
    if (r == NULL) {
        return;
    }
    __GXFlushTextureState();
    GX_WRITE_RAS_REG(t->loadTlut0);
    GX_WRITE_RAS_REG(r->loadTlut1);
    __GXFlushTextureState();
    tlut_offset = GET_REG_FIELD(r->loadTlut1, 10, 0);
    SET_REG_FIELD(t->tlut, 10, 0, tlut_offset);
    r->tlutObj = *t;
}

void GXInitTexObjData(GXTexObj *obj, void *image_ptr) {
    HostGXTexObjInt *t = (HostGXTexObjInt *)obj;
    u32 handle_id = tex_handle_intern(image_ptr);
    SET_REG_FIELD(t->image3, 21, 0, handle_id);
    if (handle_id > 0u && s_tex_ptrs[handle_id] != NULL) {
        u32 w = (t->image0 & 0x3FFu) + 1u;
        u32 h = ((t->image0 >> 10) & 0x3FFu) + 1u;
        u32 fmt = (t->image0 >> 20) & 0xFu;
        fzgx_gx_register_texture_mips((int32_t)handle_id, s_tex_ptrs[handle_id], w, h, fmt,
                                      host_tex_mip_levels(t), true);
    }
}

void GXGetTexObjAll(const GXTexObjAllView *data, u32 *out_image, u16 *out_width, u16 *out_height,
                    u32 *out_value, u32 *out_flags_low, u32 *out_flags_high, u8 *out_mipmap) {
    *out_image = (data->texture_address & 0x001FFFFFu) << 5;
    *out_width = (u16)((data->dimensions & 0x3FFu) + 1u);
    *out_height = (u16)(((data->dimensions >> 10) & 0x3FFu) + 1u);
    *out_value = data->format;
    *out_flags_low = data->flags & 3u;
    *out_flags_high = (data->flags >> 2) & 3u;
    *out_mipmap = (u8)((data->texture_flags & 1u) != 0u ? 1u : 0u);
}

u32 GXGetTexObjData(const GXTexObj *obj) {
    return (obj->texture_address & 0x1FFFFFu) << 5;
}

u16 GXGetTexObjWidth(const GXTexObj *obj) {
    return (u16)((obj->texture_size & 0x3FFu) + 1u);
}

u16 GXGetTexObjHeight(const GXTexObj *obj) {
    return (u16)(((obj->texture_size >> 10) & 0x3FFu) + 1u);
}

u32 GXGetTexObjFmt(const GXTexObj *obj) {
    return obj->texture_format;
}

GXBool GXGetTexObjMipMap(const GXTexObj *to) {
    const HostGXTexObjInt *t = (const HostGXTexObjInt *)to;
    return (t->flags & 1u) != 0u;
}

void GXInitTexCacheRegion(GXTexRegion *region, u8 is_32b_mipmap, u32 tmem_even, GXTexCacheSize size_even,
                          u32 tmem_odd, GXTexCacheSize size_odd) {
    HostGXTexRegionInt *t = (HostGXTexRegionInt *)region;
    u32 widthExp2 = 3;

    switch (size_even) {
    case GX_TEXCACHE_32K:
        widthExp2 = 3;
        break;
    case GX_TEXCACHE_128K:
        widthExp2 = 4;
        break;
    case GX_TEXCACHE_512K:
        widthExp2 = 5;
        break;
    default:
        break;
    }

    t->image1 = 0;
    SET_REG_FIELD(t->image1, 15, 0, tmem_even >> 5);
    SET_REG_FIELD(t->image1, 3, 15, widthExp2);
    SET_REG_FIELD(t->image1, 3, 18, widthExp2);
    SET_REG_FIELD(t->image1, 1, 21, 0);

    switch (size_odd) {
    case GX_TEXCACHE_32K:
        widthExp2 = 3;
        break;
    case GX_TEXCACHE_128K:
        widthExp2 = 4;
        break;
    case GX_TEXCACHE_512K:
        widthExp2 = 5;
        break;
    case GX_TEXCACHE_NONE:
    default:
        widthExp2 = 0;
        break;
    }

    t->image2 = 0;
    SET_REG_FIELD(t->image2, 15, 0, tmem_odd >> 5);
    SET_REG_FIELD(t->image2, 3, 15, widthExp2);
    SET_REG_FIELD(t->image2, 3, 18, widthExp2);
    t->is32bMipmap = is_32b_mipmap;
    t->isCached = 1;
}

void GXInitTlutRegion(GXTlutRegion *region, u32 tmem_addr, GXTlutSize tlut_size) {
    HostGXTlutRegionInt *t = (HostGXTlutRegionInt *)region;
    t->loadTlut1 = 0;
    tmem_addr -= 0x80000u;
    SET_REG_FIELD(t->loadTlut1, 10, 0, tmem_addr >> 9);
    SET_REG_FIELD(t->loadTlut1, 11, 10, tlut_size);
    SET_REG_FIELD(t->loadTlut1, 8, 24, 0x65);
}

GXTexRegionCallback GXSetTexRegionCallback(GXTexRegionCallback f) {
    GXTexRegionCallback oldcb = gx->texRegionCallback;
    gx->texRegionCallback = f;
    return oldcb;
}

GXTlutRegionCallback GXSetTlutRegionCallback(GXTlutRegionCallback f) {
    GXTlutRegionCallback oldcb = gx->tlutRegionCallback;
    gx->tlutRegionCallback = f;
    return oldcb;
}

static GXTexRegion *default_tex_region_callback(const GXTexObj *t_obj, GXTexMapID unused) {
    u32 fmt = GXGetTexObjFmt(t_obj);
    (void)unused;
    if (fmt != (u32)GX_TF_C4 && fmt != (u32)GX_TF_C8 && fmt != (u32)GX_TF_C14X2) {
        return &gx->TexRegions0[gx->nextTexRgn++ & 7u];
    }
    return &gx->TexRegions1[gx->nextTexRgnCI++ & 3u];
}

static GXTlutRegion *default_tlut_region_callback(u32 idx) {
    if (idx >= GX_MAX_TLUT_ALL) {
        return NULL;
    }
    return &gx->TlutRegions[idx];
}

void GXLoadTexObjPreLoaded(GXTexObj *obj, GXTexRegion *region, GXTexMapID id) {
    HostGXTexObjInt *t = (HostGXTexObjInt *)obj;
    HostGXTexRegionInt *r = (HostGXTexRegionInt *)region;
    u32 map = (u32)id;
    u32 handle_id;

    if (t == NULL || map >= 8u) {
        return;
    }

    SET_REG_FIELD(t->mode0, 8, 24, s_tex_mode0_ids[map]);
    SET_REG_FIELD(t->mode1, 8, 24, s_tex_mode1_ids[map]);
    SET_REG_FIELD(t->image0, 8, 24, s_tex_image0_ids[map]);
    SET_REG_FIELD(t->image3, 8, 24, s_tex_image3_ids[map]);

    GX_WRITE_RAS_REG(t->mode0);
    GX_WRITE_RAS_REG(t->mode1);
    GX_WRITE_RAS_REG(t->image0);
    if (r != NULL) {
        SET_REG_FIELD(r->image1, 8, 24, s_tex_image1_ids[map]);
        SET_REG_FIELD(r->image2, 8, 24, s_tex_image2_ids[map]);
        GX_WRITE_RAS_REG(r->image1);
        GX_WRITE_RAS_REG(r->image2);
    }
    GX_WRITE_RAS_REG(t->image3);

    if (!(t->flags & 2u) && gx->tlutRegionCallback != NULL) {
        HostGXTlutRegionInt *tlr = (HostGXTlutRegionInt *)gx->tlutRegionCallback(t->tlutName);
        if (tlr != NULL) {
            SET_REG_FIELD(tlr->tlutObj.tlut, 8, 24, s_tex_tlut_ids[map]);
            GX_WRITE_RAS_REG(tlr->tlutObj.tlut);
        }
    }

    gx->tImage0[map] = t->image0;
    gx->tMode0[map] = t->mode0;
    gx->dirtyState |= GX_DIRTY_SU_TEX;
    gx->bpSentNot = 0;

    handle_id = t->image3 & 0x1FFFFFu;
    if (map < 8u && !s_dl_active) {
        int32_t tex_id = -1;
        if (handle_id > 0u && handle_id <= s_tex_handle_count) {
            if (s_tex_is_efb[handle_id]) {
                tex_id = (int32_t)(FZGX_EFB_TEX_ID_BASE + handle_id);
            } else {
                u32 w = (t->image0 & 0x3FFu) + 1u;
                u32 h = ((t->image0 >> 10) & 0x3FFu) + 1u;
                u32 fmt = (t->image0 >> 20) & 0xFu;
                tex_id = (int32_t)handle_id;
                fzgx_gx_register_texture_mips(tex_id, s_tex_ptrs[handle_id], w, h, fmt,
                                              host_tex_mip_levels(t), false);
            }
        }
        fzgx_gx_bind_texture(map, tex_id);
    }
}

void GXLoadTexObj(GXTexObj *obj, GXTexMapID id) {
    GXTexRegion *r = NULL;
    if (gx->texRegionCallback != NULL) {
        r = gx->texRegionCallback(obj, id);
    }
    GXLoadTexObjPreLoaded(obj, r, id);
}

void GXInvalidateTexAll(void) {
    __GXFlushTextureState();
    GX_WRITE_RAS_REG(0x66001000u);
    GX_WRITE_RAS_REG(0x66001100u);
    __GXFlushTextureState();
}

static void set_su_regs(u32 tmap, u32 tcoord) {
    u32 w = GET_REG_FIELD(gx->tImage0[tmap], 10, 0);
    u32 h = GET_REG_FIELD(gx->tImage0[tmap], 10, 10);
    u8 s_bias = GET_REG_FIELD(gx->tMode0[tmap], 2, 0) == 1u;
    u8 t_bias = GET_REG_FIELD(gx->tMode0[tmap], 2, 2) == 1u;

    SET_REG_FIELD(gx->suTs0[tcoord], 16, 0, w);
    SET_REG_FIELD(gx->suTs1[tcoord], 16, 0, h);
    SET_REG_FIELD(gx->suTs0[tcoord], 1, 16, s_bias);
    SET_REG_FIELD(gx->suTs1[tcoord], 1, 16, t_bias);
    GX_WRITE_RAS_REG(gx->suTs0[tcoord]);
    GX_WRITE_RAS_REG(gx->suTs1[tcoord]);
    gx->bpSentNot = 0;
}

void __GXSetSUTexRegs(void) {
    u32 nStages;
    u32 nIndStages;
    u32 i;
    u32 tmap = 0;
    u32 coord = 0;

    if (gx->tcsManEnab == 0xFFu) {
        return;
    }

    nStages = GET_REG_FIELD(gx->genMode, 4, 10) + 1u;
    nIndStages = GET_REG_FIELD(gx->genMode, 3, 16);

    for (i = 0; i < nIndStages; ++i) {
        switch (i) {
        case 0:
            tmap = GET_REG_FIELD(gx->iref, 3, 0);
            coord = GET_REG_FIELD(gx->iref, 3, 3);
            break;
        case 1:
            tmap = GET_REG_FIELD(gx->iref, 3, 6);
            coord = GET_REG_FIELD(gx->iref, 3, 9);
            break;
        case 2:
            tmap = GET_REG_FIELD(gx->iref, 3, 12);
            coord = GET_REG_FIELD(gx->iref, 3, 15);
            break;
        case 3:
            tmap = GET_REG_FIELD(gx->iref, 3, 18);
            coord = GET_REG_FIELD(gx->iref, 3, 21);
            break;
        default:
            break;
        }
        if (!(gx->tcsManEnab & (1u << coord))) {
            set_su_regs(tmap, coord);
        }
    }

    for (i = 0; i < nStages; ++i) {
        u32 *ptref = &gx->tref[i / 2u];
        u32 map = gx->texmapId[i];
        tmap = map & ~GX_TEX_DISABLE;
        coord = (i & 1u) ? GET_REG_FIELD(*ptref, 3, 15) : GET_REG_FIELD(*ptref, 3, 3);
        if (tmap < 8u && !(gx->tcsManEnab & (1u << coord)) && (gx->tevTcEnab & (1u << i))) {
            set_su_regs(tmap, coord);
        }
    }
}

void __GXSetTmemConfig(u32 config) {
    (void)config;
}

/* ---------------------------------------------------------------- Framebuffer / Copy */

void GXAdjustForOverscan(const GXRenderModeObj *rmin, GXRenderModeObj *rmout, u16 hor, u16 ver) {
    u16 hor2 = (u16)(hor * 2u);
    u16 ver2 = (u16)(ver * 2u);
    u32 verf;

    if (rmin != rmout) {
        *rmout = *rmin;
    }

    rmout->fbWidth = (u16)(rmin->fbWidth - hor2);
    verf = (ver2 * (u32)rmin->efbHeight) / (u32)rmin->xfbHeight;
    rmout->efbHeight = (u16)(rmin->efbHeight - verf);
    if (rmin->xFBmode == VI_XFBMODE_SF && ((rmin->viTVmode & 2) != 2)) {
        rmout->xfbHeight = (u16)(rmin->xfbHeight - ver);
    } else {
        rmout->xfbHeight = (u16)(rmin->xfbHeight - ver2);
    }
    rmout->viWidth = (u16)(rmin->viWidth - hor2);
    rmout->viHeight = (u16)(rmin->viHeight - ver2);
    rmout->viXOrigin = (u16)(rmin->viXOrigin + hor);
    rmout->viYOrigin = (u16)(rmin->viYOrigin + ver);
}

void GXSetDispCopySrc(u16 left, u16 top, u16 wd, u16 ht) {
    gx->cpDispSrc = 0;
    SET_REG_FIELD(gx->cpDispSrc, 10, 0, left);
    SET_REG_FIELD(gx->cpDispSrc, 10, 10, top);
    SET_REG_FIELD(gx->cpDispSrc, 8, 24, 0x49);

    gx->cpDispSize = 0;
    SET_REG_FIELD(gx->cpDispSize, 10, 0, wd > 0 ? wd - 1u : 0u);
    SET_REG_FIELD(gx->cpDispSize, 10, 10, ht > 0 ? ht - 1u : 0u);
    SET_REG_FIELD(gx->cpDispSize, 8, 24, 0x4A);

    if (!s_dl_active && wd > 0u && ht > 0u) {
        fzgx_gx_set_efb_size(wd, ht);
    }
}

void GXSetTexCopySrc(u16 left, u16 top, u16 wd, u16 ht) {
    gx->cpTexSrc = 0;
    SET_REG_FIELD(gx->cpTexSrc, 10, 0, left);
    SET_REG_FIELD(gx->cpTexSrc, 10, 10, top);
    SET_REG_FIELD(gx->cpTexSrc, 8, 24, 0x49);

    gx->cpTexSize = 0;
    SET_REG_FIELD(gx->cpTexSize, 10, 0, wd > 0 ? wd - 1u : 0u);
    SET_REG_FIELD(gx->cpTexSize, 10, 10, ht > 0 ? ht - 1u : 0u);
    SET_REG_FIELD(gx->cpTexSize, 8, 24, 0x4A);
}

void GXSetDispCopyDst(u16 wd, u16 ht) {
    u16 stride = (u16)(wd * 2u);
    (void)ht;
    gx->cpDispStride = 0;
    SET_REG_FIELD(gx->cpDispStride, 10, 0, stride >> 5);
    SET_REG_FIELD(gx->cpDispStride, 8, 24, 0x4D);
}

void GXSetTexCopyDst(u16 wd, u16 ht, GXTexFmt fmt, GXBool mipmap) {
    u32 rowTiles;
    u32 colTiles;
    u32 cmpTiles;
    u32 peTexFmt;
    u32 peTexFmtH;

    s_tex_copy_dst_w = wd;
    s_tex_copy_dst_h = ht;
    s_tex_copy_dst_fmt = (u32)fmt;

    gx->cpTexZ = 0;
    peTexFmt = (u32)fmt & 0xFu;
    if (fmt == GX_TF_Z16) {
        peTexFmt = 0xBu;
    }

    switch (fmt) {
    case GX_TF_I4:
    case GX_TF_I8:
    case GX_TF_IA4:
    case GX_TF_IA8:
    case GX_CTF_YUVA8:
        SET_REG_FIELD(gx->cpTex, 2, 15, 3);
        break;
    default:
        SET_REG_FIELD(gx->cpTex, 2, 15, 2);
        break;
    }

    gx->cpTexZ = ((u32)fmt & _GX_TF_ZTF) == _GX_TF_ZTF;
    peTexFmtH = (peTexFmt >> 3) & 1u;
    SET_REG_FIELD(gx->cpTex, 1, 3, peTexFmtH);
    peTexFmt &= 7u;
    __GetImageTileCount(fmt, wd, ht, &rowTiles, &colTiles, &cmpTiles);

    gx->cpTexStride = 0;
    SET_REG_FIELD(gx->cpTexStride, 10, 0, rowTiles * cmpTiles);
    SET_REG_FIELD(gx->cpTexStride, 8, 24, 0x4D);
    SET_REG_FIELD(gx->cpTex, 1, 9, mipmap);
    SET_REG_FIELD(gx->cpTex, 3, 4, peTexFmt);
}

void GXSetDispCopyFrame2Field(GXCopyMode mode) {
    SET_REG_FIELD(gx->cpDisp, 2, 12, mode);
    SET_REG_FIELD(gx->cpTex, 2, 12, 0);
}

void GXSetCopyClamp(GXFBClamp clamp) {
    u8 clmpT = (u8)((clamp & GX_CLAMP_TOP) != 0);
    u8 clmpB = (u8)((clamp & GX_CLAMP_BOTTOM) != 0);

    SET_REG_FIELD(gx->cpDisp, 1, 0, clmpT);
    SET_REG_FIELD(gx->cpDisp, 1, 1, clmpB);
    SET_REG_FIELD(gx->cpTex, 1, 0, clmpT);
    SET_REG_FIELD(gx->cpTex, 1, 1, clmpB);
}

static u32 get_num_xfb_lines(u32 height, u32 scale) {
    u32 numLines;
    u32 actualHeight;
    u32 newScale;

    if (scale == 0u) {
        scale = 1u;
    }
    numLines = (height > 0u ? height - 1u : 0u) * 0x100u;
    actualHeight = (numLines / scale) + 1u;
    newScale = scale;
    if (newScale > 0x80u && newScale < 0x100u) {
        while ((newScale & 1u) == 0u) {
            newScale >>= 1;
        }
        if ((height % newScale) == 0u) {
            actualHeight++;
        }
    }
    if (actualHeight > 0x400u) {
        actualHeight = 0x400u;
    }
    return actualHeight;
}

u32 GXSetDispCopyYScale(f32 vscale) {
    u32 iScale = (vscale > 0.0f) ? ((u32)(256.0f / vscale) & 0x1FFu) : 256u;
    u8 enable = (u8)(iScale != 256u);
    u32 reg = 0;
    u32 ht;

    SET_REG_FIELD(reg, 9, 0, iScale);
    SET_REG_FIELD(reg, 8, 24, 0x4E);
    GX_WRITE_RAS_REG(reg);
    gx->bpSentNot = 0;
    SET_REG_FIELD(gx->cpDisp, 1, 10, enable);
    ht = GET_REG_FIELD(gx->cpDispSize, 10, 10) + 1u;
    return get_num_xfb_lines(ht, iScale);
}

void GXSetCopyClear(GXColor clear_clr, u32 clear_z) {
    u32 reg;

    s_copy_clear_argb = ((u32)clear_clr.a << 24) | ((u32)clear_clr.r << 16) |
                        ((u32)clear_clr.g << 8) | (u32)clear_clr.b;
    s_copy_clear_z = clear_z & 0x00FFFFFFu;

    reg = 0;
    SET_REG_FIELD(reg, 8, 0, clear_clr.r);
    SET_REG_FIELD(reg, 8, 8, clear_clr.a);
    SET_REG_FIELD(reg, 8, 24, 0x4F);
    GX_WRITE_RAS_REG(reg);

    reg = 0;
    SET_REG_FIELD(reg, 8, 0, clear_clr.b);
    SET_REG_FIELD(reg, 8, 8, clear_clr.g);
    SET_REG_FIELD(reg, 8, 24, 0x50);
    GX_WRITE_RAS_REG(reg);

    reg = 0;
    SET_REG_FIELD(reg, 24, 0, clear_z);
    SET_REG_FIELD(reg, 8, 24, 0x51);
    GX_WRITE_RAS_REG(reg);
    gx->bpSentNot = 0;
}

void GXSetCopyFilter(GXBool aa, const u8 sample_pattern[12][2], GXBool vf, const u8 vfilter[7]) {
    u32 msLoc[4];
    u32 coeff0;
    u32 coeff1;

    if (aa && sample_pattern != NULL) {
        msLoc[0] = (1u << 24) | ((u32)sample_pattern[0][0]) | ((u32)sample_pattern[0][1] << 4) |
                   ((u32)sample_pattern[1][0] << 8) | ((u32)sample_pattern[1][1] << 12) |
                   ((u32)sample_pattern[2][0] << 16) | ((u32)sample_pattern[2][1] << 20);
        msLoc[1] = (2u << 24) | ((u32)sample_pattern[3][0]) | ((u32)sample_pattern[3][1] << 4) |
                   ((u32)sample_pattern[4][0] << 8) | ((u32)sample_pattern[4][1] << 12) |
                   ((u32)sample_pattern[5][0] << 16) | ((u32)sample_pattern[5][1] << 20);
        msLoc[2] = (3u << 24) | ((u32)sample_pattern[6][0]) | ((u32)sample_pattern[6][1] << 4) |
                   ((u32)sample_pattern[7][0] << 8) | ((u32)sample_pattern[7][1] << 12) |
                   ((u32)sample_pattern[8][0] << 16) | ((u32)sample_pattern[8][1] << 20);
        msLoc[3] = (4u << 24) | ((u32)sample_pattern[9][0]) | ((u32)sample_pattern[9][1] << 4) |
                   ((u32)sample_pattern[10][0] << 8) | ((u32)sample_pattern[10][1] << 12) |
                   ((u32)sample_pattern[11][0] << 16) | ((u32)sample_pattern[11][1] << 20);
    } else {
        msLoc[0] = 0x01666666u;
        msLoc[1] = 0x02666666u;
        msLoc[2] = 0x03666666u;
        msLoc[3] = 0x04666666u;
    }

    GX_WRITE_RAS_REG(msLoc[0]);
    GX_WRITE_RAS_REG(msLoc[1]);
    GX_WRITE_RAS_REG(msLoc[2]);
    GX_WRITE_RAS_REG(msLoc[3]);

    coeff0 = 0x53000000u;
    coeff1 = 0x54000000u;
    if (vf && vfilter != NULL) {
        SET_REG_FIELD(coeff0, 6, 0, vfilter[0]);
        SET_REG_FIELD(coeff0, 6, 6, vfilter[1]);
        SET_REG_FIELD(coeff0, 6, 12, vfilter[2]);
        SET_REG_FIELD(coeff0, 6, 18, vfilter[3]);
        SET_REG_FIELD(coeff1, 6, 0, vfilter[4]);
        SET_REG_FIELD(coeff1, 6, 6, vfilter[5]);
        SET_REG_FIELD(coeff1, 6, 12, vfilter[6]);
    } else {
        SET_REG_FIELD(coeff0, 6, 12, 21);
        SET_REG_FIELD(coeff0, 6, 18, 22);
        SET_REG_FIELD(coeff1, 6, 0, 21);
    }

    GX_WRITE_RAS_REG(coeff0);
    GX_WRITE_RAS_REG(coeff1);
    gx->bpSentNot = 0;
}

void GXSetDispCopyGamma(GXGamma gamma) {
    SET_REG_FIELD(gx->cpDisp, 2, 7, gamma);
}

void GXCopyDisp(void *dest, GXBool clear) {
    (void)dest;

    if (gx->dirtyState != 0) {
        __GXSetDirtyState();
    }

    GX_WRITE_RAS_REG(gx->cpDispSrc);
    GX_WRITE_RAS_REG(gx->cpDispSize);
    GX_WRITE_RAS_REG(gx->cpDispStride);

    SET_REG_FIELD(gx->cpDisp, 1, 11, clear ? 1u : 0u);
    SET_REG_FIELD(gx->cpDisp, 1, 14, 1);
    SET_REG_FIELD(gx->cpDisp, 8, 24, 0x52);
    GX_WRITE_RAS_REG(gx->cpDisp);
    gx->bpSentNot = 0;

    if (!s_dl_active) {
        fzgx_gx_end_frame();
        fzgx_gx_begin_frame(fzgx_video_get_internal_width(),
                            fzgx_video_get_internal_height(),
                            fzgx_video_get_aspect_ratio());
    }
}

void GXCopyTex(void *dest, GXBool clear) {
    u32 handle_id = tex_handle_intern(dest);
    u32 src_x = GET_REG_FIELD(gx->cpTexSrc, 10, 0);
    u32 src_y = GET_REG_FIELD(gx->cpTexSrc, 10, 10);
    u32 src_w = GET_REG_FIELD(gx->cpTexSize, 10, 0) + 1u;
    u32 src_h = GET_REG_FIELD(gx->cpTexSize, 10, 10) + 1u;
    u32 dst_w = s_tex_copy_dst_w ? (u32)s_tex_copy_dst_w : src_w;
    u32 dst_h = s_tex_copy_dst_h ? (u32)s_tex_copy_dst_h : src_h;

    if (handle_id > 0u && handle_id <= s_tex_handle_count) {
        s_tex_is_efb[handle_id] = 1;
    }

    if (gx->dirtyState != 0) {
        __GXSetDirtyState();
    }

    GX_WRITE_RAS_REG(gx->cpTexSrc);
    GX_WRITE_RAS_REG(gx->cpTexSize);
    GX_WRITE_RAS_REG(gx->cpTexStride);

    SET_REG_FIELD(gx->cpTex, 1, 11, clear ? 1u : 0u);
    SET_REG_FIELD(gx->cpTex, 1, 14, 0);
    SET_REG_FIELD(gx->cpTex, 8, 24, 0x52);
    GX_WRITE_RAS_REG(gx->cpTex);
    gx->bpSentNot = 0;

    if (!s_dl_active) {
        fzgx_gx_flush_fifo();
        fzgx_gx_request_efb_copy(FZGX_EFB_TEX_ID_BASE + handle_id,
                                 src_x, src_y, src_w, src_h,
                                 dst_w, dst_h, clear != 0, s_tex_copy_dst_fmt);
    }
}

void GXClearBoundingBox(void) {
    GX_WRITE_RAS_REG(0x550003FFu);
    GX_WRITE_RAS_REG(0x560003FFu);
    gx->bpSentNot = 0;
}

/* ---------------------------------------------------------------- Misc / Sync / Peek / Poke */

void GXSetMisc(GXMiscToken token, u32 val) {
    switch (token) {
    case GX_MT_XF_FLUSH:
        gx->vNum = (u16)val;
        gx->vNumNot = (u16)(gx->vNum == 0);
        gx->bpSentNot = 1;
        if (gx->vNum != 0) {
            gx->dirtyState |= GX_DIRTY_VCD;
        }
        break;
    case GX_MT_DL_SAVE_CONTEXT:
        gx->dlSaveContext = (u8)(val != 0);
        break;
    case GX_MT_ABORT_WAIT_COPYOUT:
        gx->abtWaitPECopy = (u8)(val != 0);
        break;
    case GX_MT_NULL:
    default:
        break;
    }
}

void GXFlush(void) {
    if (gx->dirtyState != 0) {
        __GXSetDirtyState();
    }
    if (!s_dl_active) {
        fzgx_gx_flush_fifo();
    }
}

void GXResetWriteGatherPipe(void) {
    /* Host has no PowerPC WPAR write-gather pipe register. */
}

void __GXAbort(void) {
    fzgx_gx_flush_fifo();
}

static void gx_deferred_draw_sync(void *ctx, s32 arg0, s32 arg1) {
    (void)ctx;
    (void)arg1;
    if (s_draw_sync_cb != NULL) {
        s_draw_sync_cb((u16)arg0);
    }
}

static void gx_deferred_draw_done(void *ctx, s32 arg0, s32 arg1) {
    (void)ctx;
    (void)arg0;
    (void)arg1;
    s_draw_done_flag = TRUE;
    if (s_draw_done_cb != NULL) {
        s_draw_done_cb();
    }
}

void GXSetDrawSync(u16 token) {
    BOOL enabled = OSDisableInterrupts();
    u32 reg = ((u32)token) | 0x48000000u;
    GX_WRITE_RAS_REG(reg);
    reg = ((u32)token) | 0x47000000u;
    GX_WRITE_RAS_REG(reg);
    GXFlush();
    s_last_draw_sync_token = token;
    fzgx_sdk_defer(gx_deferred_draw_sync, NULL, (s32)token, 0);
    OSRestoreInterrupts(enabled);
    gx->bpSentNot = 0;
}

GXDrawSyncCallback GXSetDrawSyncCallback(GXDrawSyncCallback callback) {
    BOOL enabled = OSDisableInterrupts();
    GXDrawSyncCallback old = s_draw_sync_cb;
    s_draw_sync_cb = callback;
    OSRestoreInterrupts(enabled);
    return old;
}

void GXSetDrawDone(void) {
    BOOL enabled = OSDisableInterrupts();
    GX_WRITE_RAS_REG(0x45000002u);
    GXFlush();
    s_draw_done_flag = FALSE;
    fzgx_sdk_defer(gx_deferred_draw_done, NULL, 0, 0);
    OSRestoreInterrupts(enabled);
}

void GXDrawDone(void) {
    GXSetDrawDone();
    fzgx_sdk_pump();
    s_draw_done_flag = TRUE;
}

GXDrawDoneCallback GXSetDrawDoneCallback(GXDrawDoneCallback callback) {
    BOOL enabled = OSDisableInterrupts();
    GXDrawDoneCallback old = s_draw_done_cb;
    s_draw_done_cb = callback;
    OSRestoreInterrupts(enabled);
    return old;
}

void __GXPEInit(void) {
    s_draw_done_flag = TRUE;
}

void GXPokeAlphaMode(GXCompare func, u8 threshold) {
    (void)func;
    (void)threshold;
}

void GXPokeAlphaRead(GXAlphaReadMode mode) {
    s_poke_alpha_read = (u8)mode;
}

void GXPokeAlphaUpdate(GXBool update_enable) {
    (void)update_enable;
}

void GXPokeBlendMode(GXBlendMode type, GXBlendFactor src_factor, GXBlendFactor dst_factor, GXLogicOp op) {
    (void)type;
    (void)src_factor;
    (void)dst_factor;
    (void)op;
}

void GXPokeColorUpdate(GXBool update_enable) {
    (void)update_enable;
}

void GXPokeDstAlpha(GXBool enable, u8 alpha) {
    (void)enable;
    (void)alpha;
}

void GXPokeDither(GXBool dither) {
    (void)dither;
}

void GXPokeZMode(GXBool compare_enable, GXCompare func, GXBool update_enable) {
    (void)compare_enable;
    (void)func;
    (void)update_enable;
}

void GXPeekARGB(u16 x, u16 y, u32 *color) {
    if (color != NULL) {
        u32 c = 0;
        if (fzgx_gx_peek_argb(x, y, s_poke_alpha_read, &c)) {
            *color = c;
            return;
        }
        c = s_copy_clear_argb;
        if (s_poke_alpha_read == GX_READ_00) {
            c &= 0x00FFFFFFu;
        } else if (s_poke_alpha_read == GX_READ_FF) {
            c |= 0xFF000000u;
        }
        *color = c;
    }
}

void GXPeekZ(u16 x, u16 y, u32 *z) {
    if (z != NULL) {
        u32 depth = 0;
        if (fzgx_gx_peek_z(x, y, &depth)) {
            *z = depth;
            return;
        }
        *z = s_copy_clear_z;
    }
}

/* ---------------------------------------------------------------- Performance Counters */

void GXSetGPMetric(GXPerf0 perf0, GXPerf1 perf1) {
    gx->perf0 = perf0;
    gx->perf1 = perf1;
}

void GXReadGPMetric(u32 *cnt0, u32 *cnt1) {
    if (cnt0 != NULL) {
        *cnt0 = 0;
    }
    if (cnt1 != NULL) {
        *cnt1 = 0;
    }
}

void GXClearGPMetric(void) {
}

void GXInitXfRasMetric(void) {
}

void GXReadXfRasMetric(u32 *xf_wait_in, u32 *xf_wait_out, u32 *ras_busy, u32 *clocks) {
    if (xf_wait_in != NULL) {
        *xf_wait_in = 0;
    }
    if (xf_wait_out != NULL) {
        *xf_wait_out = 0;
    }
    if (ras_busy != NULL) {
        *ras_busy = 0;
    }
    if (clocks != NULL) {
        *clocks = 0;
    }
}

/* ---------------------------------------------------------------- GXInit */

GXFifoObj *GXInit(void *base, u32 size) {
    u32 i;

    fzgx_gx_host_reset();

    gx->inDispList = FALSE;
    gx->dlSaveContext = TRUE;
    gx->abtWaitPECopy = 1;
    gx->tcsManEnab = 0;
    gx->tevTcEnab = 0;

    GXSetMisc(GX_MT_XF_FLUSH, 0);

    __GXFifoInit();
    GXInitFifoBase(&s_default_fifo, base, size);
    GXSetCPUFifo(&s_default_fifo);
    GXSetGPFifo(&s_default_fifo);
    __GXPEInit();

    /* Initialize BP register prefixes in GXData so compiled src/dol/gx/ C TUs emit valid BP words. */
    gx->genMode = 0;
    SET_REG_FIELD(gx->genMode, 8, 24, 0x00);
    gx->bpMask = 0xFFu;
    SET_REG_FIELD(gx->bpMask, 8, 24, 0x0F);
    gx->lpSize = 0;
    SET_REG_FIELD(gx->lpSize, 8, 24, 0x22);

    for (i = 0; i < 16u; ++i) {
        gx->tevc[i] = 0;
        gx->teva[i] = 0;
        gx->tref[i / 2u] = 0;
        gx->texmapId[i] = GX_TEXMAP_NULL;
        SET_REG_FIELD(gx->tevc[i], 8, 24, 0xC0u + i * 2u);
        SET_REG_FIELD(gx->teva[i], 8, 24, 0xC1u + i * 2u);
        SET_REG_FIELD(gx->tevKsel[i / 2u], 8, 24, 0xF6u + i / 2u);
        SET_REG_FIELD(gx->tref[i / 2u], 8, 24, 0x28u + i / 2u);
    }
    /* Match retail GXInit.c default TEV swap tables (SWAP0=RGBA, SWAP1=RRRA, SWAP2=GGGA, SWAP3=BBBA)
     * so GXSetTevKColorSel/GXSetTevKAlphaSel writes to tevKsel[0..7] never clobber swap_table[0] to RRRR. */
    SET_REG_FIELD(gx->tevKsel[0], 2, 0, GX_CH_RED);
    SET_REG_FIELD(gx->tevKsel[0], 2, 2, GX_CH_GREEN);
    SET_REG_FIELD(gx->tevKsel[1], 2, 0, GX_CH_BLUE);
    SET_REG_FIELD(gx->tevKsel[1], 2, 2, GX_CH_ALPHA);
    SET_REG_FIELD(gx->tevKsel[2], 2, 0, GX_CH_RED);
    SET_REG_FIELD(gx->tevKsel[2], 2, 2, GX_CH_RED);
    SET_REG_FIELD(gx->tevKsel[3], 2, 0, GX_CH_RED);
    SET_REG_FIELD(gx->tevKsel[3], 2, 2, GX_CH_ALPHA);
    SET_REG_FIELD(gx->tevKsel[4], 2, 0, GX_CH_GREEN);
    SET_REG_FIELD(gx->tevKsel[4], 2, 2, GX_CH_GREEN);
    SET_REG_FIELD(gx->tevKsel[5], 2, 0, GX_CH_GREEN);
    SET_REG_FIELD(gx->tevKsel[5], 2, 2, GX_CH_ALPHA);
    SET_REG_FIELD(gx->tevKsel[6], 2, 0, GX_CH_BLUE);
    SET_REG_FIELD(gx->tevKsel[6], 2, 2, GX_CH_BLUE);
    SET_REG_FIELD(gx->tevKsel[7], 2, 0, GX_CH_BLUE);
    SET_REG_FIELD(gx->tevKsel[7], 2, 2, GX_CH_ALPHA);

    gx->iref = 0;
    SET_REG_FIELD(gx->iref, 8, 24, 0x27);

    for (i = 0; i < 8u; ++i) {
        gx->suTs0[i] = 0;
        gx->suTs1[i] = 0;
        SET_REG_FIELD(gx->suTs0[i], 8, 24, 0x30u + i * 2u);
        SET_REG_FIELD(gx->suTs1[i], 8, 24, 0x31u + i * 2u);
        SET_REG_FIELD(gx->vatA[i], 1, 30, 1);
        SET_REG_FIELD(gx->vatB[i], 1, 31, 1);
    }

    SET_REG_FIELD(gx->suScis0, 8, 24, 0x20);
    SET_REG_FIELD(gx->suScis1, 8, 24, 0x21);
    SET_REG_FIELD(gx->cmode0, 8, 24, 0x41);
    /* Match retail GXInit.c defaults: GXSetDither(TRUE), GXSetColorUpdate(TRUE),
     * GXSetAlphaUpdate(TRUE), and GXSetBlendMode(GX_BM_NONE, GX_BL_SRCALPHA,
     * GX_BL_INVSRCALPHA, GX_LO_CLEAR). Without alpha_update=1 here, subsequent
     * GXSetBlendMode() calls write cmode0 with alpha_update=0, breaking EFB
     * alpha clears (Machine Settings rob_views) and EFB portrait writes (FaceDisp). */
    SET_REG_FIELD(gx->cmode0, 1, 2, 1);
    SET_REG_FIELD(gx->cmode0, 1, 3, 1);
    SET_REG_FIELD(gx->cmode0, 1, 4, 1);
    SET_REG_FIELD(gx->cmode0, 3, 5, GX_BL_INVSRCALPHA);
    SET_REG_FIELD(gx->cmode0, 3, 8, GX_BL_SRCALPHA);
    SET_REG_FIELD(gx->cmode1, 8, 24, 0x42);
    SET_REG_FIELD(gx->zmode, 8, 24, 0x40);
    SET_REG_FIELD(gx->zmode, 1, 0, 1);
    SET_REG_FIELD(gx->zmode, 3, 1, GX_LEQUAL);
    SET_REG_FIELD(gx->zmode, 1, 4, 1);
    SET_REG_FIELD(gx->peCtrl, 8, 24, 0x43);
    SET_REG_FIELD(gx->cpTex, 2, 7, 0);

    for (i = 0; i < 8u; ++i) {
        GXInitTexCacheRegion(&gx->TexRegions0[i], FALSE, 0x8000u * i, GX_TEXCACHE_32K,
                             0x80000u + 0x8000u * i, GX_TEXCACHE_32K);
    }
    for (i = 0; i < 4u; ++i) {
        GXInitTexCacheRegion(&gx->TexRegions1[i], FALSE, 0x8000u * (i * 2u + 8u), GX_TEXCACHE_32K,
                             0x8000u * (i * 2u + 9u), GX_TEXCACHE_32K);
    }
    for (i = 0; i < 16u; ++i) {
        GXInitTlutRegion(&gx->TlutRegions[i], 0xC0000u + 0x2000u * i, GX_TLUT_256);
    }
    for (i = 0; i < 4u; ++i) {
        GXInitTlutRegion(&gx->TlutRegions[i + 16u], 0xE0000u + 0x8000u * i, GX_TLUT_1K);
    }

    GXSetTexRegionCallback(default_tex_region_callback);
    GXSetTlutRegionCallback(default_tlut_region_callback);

    gx->dirtyState = 0;
    gx->dirtyVAT = FALSE;
    return &s_default_fifo;
}
