/*
 * Unit tests for Phase 3: 64-bit GX host bridge (src/sdk/gx_host.c) +
 * end-to-end FIFO emission from natively compiled src/dol/gx/ C TUs.
 */

#include <dolphin/gx.h>
#include <dolphin/gx/GXFunc.h>
#include <dolphin/gx/GXInternal.h>
#include <dolphin/gx/GXPriv.h>
#include <dolphin/gx/GXRenderMode.h>
#include <dolphin/gx/GXTexObj.h>

#include "fzgx_port/platform_api.h"
#include "sdk/sdk_internal.h"

#include <dol/thp.h>
#include <dolphin/os/OSCache.h>

#include <assert.h>
#include <string.h>

void fzgx_test_gx_host(void);
void fzgx_test_gx_end_to_end_setup(void);

static u16 s_sync_token;
static int s_sync_calls;
static int s_done_calls;

static void on_draw_sync(u16 token) {
    s_sync_token = token;
    s_sync_calls++;
}

static void on_draw_done(void) {
    s_done_calls++;
}

static void test_gx_init_and_fifo(void) {
    static u8 fifo_mem[64 * 1024];
    GXFifoObj *fifo;
    void *rd = NULL;
    void *wr = NULL;
    GXBool overhi = TRUE, underlow = TRUE, read_idle = FALSE, cmd_idle = FALSE, brkpt = TRUE;

    fzgx_sdk_reset_runtime();
    fifo = GXInit(fifo_mem, sizeof(fifo_mem));
    assert(fifo != NULL);
    assert(GXGetCPUFifo() == fifo);
    assert(GXGetGPFifo() == fifo);

    GXGetFifoPtrs(fifo, &rd, &wr);
    assert(rd == fifo_mem && wr == fifo_mem);

    GXInitFifoPtrs(fifo, fifo_mem + 32, fifo_mem + 128);
    GXGetFifoPtrs(fifo, &rd, &wr);
    assert(rd == fifo_mem + 32 && wr == fifo_mem + 128);
    GXSaveCPUFifo(fifo);
    GXGetFifoPtrs(fifo, &rd, &wr);
    assert(rd == wr);

    GXGetGPStatus(&overhi, &underlow, &read_idle, &cmd_idle, &brkpt);
    assert(!overhi && !underlow && read_idle && cmd_idle && !brkpt);
    GXResetWriteGatherPipe();
}

static void test_gx_render_modes_and_overscan(void) {
    GXRenderModeObj out;

    assert(GXNtsc480IntDf.fbWidth == 640 && GXNtsc480IntDf.efbHeight == 480);
    assert(GXNtsc480Prog.viTVmode == VI_TVMODE_NTSC_PROG);
    assert(GXPal528IntDf.efbHeight == 528);
    assert(GXMpal480IntDf.viTVmode == VI_TVMODE_MPAL_INT);
    assert(GXNtsc480Int.fbWidth == 640);

    GXAdjustForOverscan(&GXNtsc480IntDf, &out, 16, 12);
    assert(out.fbWidth == 608);
    assert(out.efbHeight == 456);
    assert(out.xfbHeight == 456);
    assert(out.viWidth == 608);
    assert(out.viHeight == 456);
    assert(out.viXOrigin == 56);
    assert(out.viYOrigin == 12);
}

static void test_gx_tex_obj_64bit_roundtrip(void) {
    static u8 pixel_buf_a[256];
    static u8 pixel_buf_b[256];
    GXTexObj tex;
    u32 handle_a;
    u32 handle_b;
    u32 out_img = 0, out_fmt = 0, out_ws = 0, out_wt = 0;
    u16 out_w = 0, out_h = 0;
    u8 out_mm = 0;

    assert(GXGetTexBufferSize(64, 64, GX_TF_RGB565, FALSE, 0) == 64u * 64u * 2u);
    assert(GXGetTexBufferSize(64, 64, GX_TF_RGBA8, FALSE, 0) == 64u * 64u * 4u);
    assert(GXGetTexBufferSize(64, 64, GX_TF_CMPR, FALSE, 0) == (64u * 64u) / 2u);
    assert(GXGetTexBufferSize(8, 8, GX_TF_RGB565, TRUE, 4) == 128u + 32u + 32u + 32u);

    GXInitTexObj(&tex, pixel_buf_a, 128, 64, GX_TF_RGB565, GX_REPEAT, GX_CLAMP, TRUE);
    GXInitTexObjLOD(&tex, GX_LIN_MIP_LIN, GX_LINEAR, 0.0f, 4.0f, -0.5f, TRUE, TRUE, GX_ANISO_4);

    assert(GXGetTexObjWidth(&tex) == 128);
    assert(GXGetTexObjHeight(&tex) == 64);
    assert(GXGetTexObjFmt(&tex) == (u32)GX_TF_RGB565);

    handle_a = GXGetTexObjData(&tex);
    assert(handle_a != 0);
    assert(fzgx_gx_resolve_tex_ptr(handle_a) == pixel_buf_a);

    GXGetTexObjAll((const GXTexObjAllView *)&tex, &out_img, &out_w, &out_h, &out_fmt, &out_ws, &out_wt, &out_mm);
    assert(out_img == handle_a);
    assert(out_w == 128 && out_h == 64);
    assert(out_fmt == (u32)GX_TF_RGB565);
    assert(out_ws == (u32)GX_REPEAT && out_wt == (u32)GX_CLAMP);
    assert(out_mm == 1);

    /* Retail game pattern: re-init tex using (void *)(uintptr_t)GXGetTexObjData(tex). */
    GXInitTexObj(&tex, (void *)(uintptr_t)GXGetTexObjData(&tex), 128, 64, GX_TF_RGBA8, GX_CLAMP, GX_REPEAT, FALSE);
    assert(GXGetTexObjData(&tex) == handle_a);
    assert(fzgx_gx_resolve_tex_ptr(GXGetTexObjData(&tex)) == pixel_buf_a);

    /* Rebind data pointer to a second host buffer. */
    GXInitTexObjData(&tex, pixel_buf_b);
    handle_b = GXGetTexObjData(&tex);
    assert(handle_b != handle_a);
    assert(fzgx_gx_resolve_tex_ptr(handle_b) == pixel_buf_b);

    /* Retail game pattern (screen_effect_b.c course map HUD): GXGetTexObjAll + 0x80000000
     * (OSPhysicalToCached) or + 0xC0000000 (OSPhysicalToUncached) passed back into GXInitTexObj. */
    GXInitTexObj(&tex, (void *)(uintptr_t)(handle_b + 0x80000000u), 128, 128, GX_TF_CMPR, GX_CLAMP, GX_CLAMP, FALSE);
    assert(GXGetTexObjData(&tex) == handle_b);
    assert(fzgx_gx_resolve_tex_ptr(GXGetTexObjData(&tex)) == pixel_buf_b);
    assert(fzgx_gx_resolve_tex_ptr(handle_b + 0x80000000u) == pixel_buf_b);

    GXInitTexObj(&tex, (void *)(uintptr_t)(handle_b + 0xC0000000u), 128, 128, GX_TF_CMPR, GX_CLAMP, GX_CLAMP, FALSE);
    assert(GXGetTexObjData(&tex) == handle_b);
    assert(fzgx_gx_resolve_tex_ptr(handle_b + 0xC0000000u) == pixel_buf_b);

    GXLoadTexObj(&tex, GX_TEXMAP0);
    GXInvalidateTexAll();

    /* Verify JpegDec baseline decoder writes GC-tiled RGBA8 and triggers DCStoreRange invalidation. */
    {
        static const u8 k_red_8x8_jpg[] = {
            0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
            0x00, 0x01, 0x00, 0x00, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x02,
            0x01, 0x01, 0x01, 0x02, 0x02, 0x02, 0x02, 0x02, 0x04, 0x03, 0x02, 0x02, 0x02, 0x02, 0x05, 0x04,
            0x04, 0x03, 0x04, 0x06, 0x05, 0x06, 0x06, 0x06, 0x05, 0x06, 0x06, 0x06, 0x07, 0x09, 0x08, 0x06,
            0x07, 0x09, 0x07, 0x06, 0x06, 0x08, 0x0B, 0x08, 0x09, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x06, 0x08,
            0x0B, 0x0C, 0x0B, 0x0A, 0x0C, 0x09, 0x0A, 0x0A, 0x0A, 0xFF, 0xDB, 0x00, 0x43, 0x01, 0x02, 0x02,
            0x02, 0x02, 0x02, 0x02, 0x05, 0x03, 0x03, 0x05, 0x0A, 0x07, 0x06, 0x07, 0x0A, 0x0A, 0x0A, 0x0A,
            0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A,
            0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A,
            0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A,
            0x0A, 0x0A, 0x0A, 0x0A, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0x08, 0x00, 0x08, 0x03, 0x01, 0x11,
            0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xFF, 0xC4, 0x00, 0x1F, 0x00, 0x00, 0x01, 0x05, 0x01,
            0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03,
            0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0xFF, 0xC4, 0x00, 0xB5, 0x10, 0x00, 0x02, 0x01,
            0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03,
            0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14,
            0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62,
            0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34,
            0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54,
            0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74,
            0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93,
            0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA,
            0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8,
            0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5,
            0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF,
            0xC4, 0x00, 0x1F, 0x01, 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
            0xFF, 0xC4, 0x00, 0xB5, 0x11, 0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04,
            0x04, 0x00, 0x01, 0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12,
            0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1,
            0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1,
            0x17, 0x18, 0x19, 0x1A, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43,
            0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63,
            0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82,
            0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
            0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
            0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5,
            0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3,
            0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11,
            0x03, 0x11, 0x00, 0x3F, 0x00, 0xF9, 0xBE, 0xBF, 0x97, 0xCF, 0xF5, 0xC0, 0xFF, 0xD9,
        };
        u8 rgba8_tiles[256];
        JpegInfo info;
        JpegCtx ctx;
        THPDecoder work;
        u8 status[4];

        memset(rgba8_tiles, 0, sizeof(rgba8_tiles));
        assert(JpegDecReadInfo((u8 *)k_red_8x8_jpg, &info) == 1);
        assert(info.width == 8u && info.height == 8u);
        assert(JpegDecReadHeader(&ctx, status, &work, (u8 *)k_red_8x8_jpg, &info) == 1);
        JpegDecDecodeRGBA8(&ctx, rgba8_tiles, 0xFFu);
        /* Tile 0 pixel (0,0): AR at [0..1], GB at [32..33]; source RGB was (220, 40, 20). */
        assert(rgba8_tiles[0] == 0xFFu);
        assert(rgba8_tiles[1] >= 200u);
        assert(rgba8_tiles[32] <= 60u);
        assert(rgba8_tiles[33] <= 45u);
    }
}

static void test_gx_display_list_capture(void) {
    u8 dl_buf[64];
    u8 tiny_buf[8];
    u32 dl_len;
    u32 saved_genmode;

    memset(dl_buf, 0xCC, sizeof(dl_buf));
    GXSetMisc(GX_MT_DL_SAVE_CONTEXT, 1);
    saved_genmode = gx->genMode;

    GXBeginDisplayList(dl_buf, sizeof(dl_buf));
    assert(gx->inDispList == 1);
    GX_WRITE_RAS_REG(0xF2112233u); /* 5 bytes: 0x61 0xF2 0x11 0x22 0x33 */
    gx->genMode ^= 0x0000FFFFu;
    dl_len = GXEndDisplayList();

    assert(gx->inDispList == 0);
    assert(gx->genMode == saved_genmode); /* dlSaveContext restored gx */
    assert(dl_len == 32u); /* 32-byte aligned */
    assert(dl_buf[0] == 0x61u && dl_buf[1] == 0xF2u && dl_buf[2] == 0x11u &&
           dl_buf[3] == 0x22u && dl_buf[4] == 0x33u);
    assert(dl_buf[5] == 0x00u && dl_buf[31] == 0x00u);

    /* Overflow returns 0. */
    GXBeginDisplayList(tiny_buf, sizeof(tiny_buf));
    GX_WRITE_RAS_REG(0xF2445566u);
    assert(GXEndDisplayList() == 0u);

    /* Replay captured display list into GxStateProcessor. */
    GXCallDisplayList(dl_buf, dl_len);
}

static void test_gx_sync_callbacks_and_peek(void) {
    BOOL level;
    u32 argb = 0;
    u32 z = 0;
    u32 c0 = 1, c1 = 1, x0 = 1, x1 = 1, r0 = 1, cl = 1;
    GXColor clr = {0x12, 0x34, 0x56, 0x78};

    s_sync_token = 0;
    s_sync_calls = 0;
    s_done_calls = 0;

    assert(GXSetDrawSyncCallback(on_draw_sync) == NULL);
    assert(GXSetDrawDoneCallback(on_draw_done) == NULL);

    /* Critical section: callbacks stay deferred until interrupts are re-enabled. */
    level = OSDisableInterrupts();
    GXSetDrawSync(0xBEEFu);
    assert(s_sync_calls == 0);
    OSRestoreInterrupts(level);
    assert(s_sync_calls == 1 && s_sync_token == 0xBEEFu);

    GXDrawDone();
    assert(s_done_calls == 1);

    GXSetCopyClear(clr, 0x00ABCDEFu);
    GXPokeAlphaRead(GX_READ_NONE);
    GXPeekARGB(10, 20, &argb);
    assert(argb == 0x78123456u);
    GXPokeAlphaRead(GX_READ_00);
    GXPeekARGB(10, 20, &argb);
    assert(argb == 0x00123456u);
    GXPokeAlphaRead(GX_READ_FF);
    GXPeekARGB(10, 20, &argb);
    assert(argb == 0xFF123456u);
    GXPeekZ(10, 20, &z);
    assert(z == 0x00ABCDEFu);

    GXClearGPMetric();
    GXReadGPMetric(&c0, &c1);
    assert(c0 == 0 && c1 == 0);
    GXInitXfRasMetric();
    GXReadXfRasMetric(&x0, &x1, &r0, &cl);
    assert(x0 == 0 && x1 == 0 && r0 == 0 && cl == 0);
}

static void test_gx_copy_disp_and_tex(void) {
    static u8 xfb_buf[64];
    static u8 efb_tex_buf[64];
    GXTexObj efb_tex;
    u32 xfb_lines;

    GXSetDispCopySrc(0, 0, 640, 480);
    GXSetDispCopyDst(640, 480);
    GXSetDispCopyGamma(GX_GM_1_0);
    GXSetCopyFilter(FALSE, (const u8 (*)[2])GXNtsc480IntDf.sample_pattern, FALSE, GXNtsc480IntDf.vfilter);
    xfb_lines = GXSetDispCopyYScale(1.0f);
    assert(xfb_lines == 480u);

    fzgx_gx_begin_frame(640, 480, 4.0f / 3.0f);
    GXSetTexCopySrc(16, 24, 320, 240);
    GXSetTexCopyDst(160, 120, GX_TF_RGBA8, TRUE);
    GXCopyTex(efb_tex_buf, TRUE);

    GXInitTexObj(&efb_tex, efb_tex_buf, 160, 120, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, FALSE);
    GXLoadTexObj(&efb_tex, GX_TEXMAP1);

    GXCopyDisp(xfb_buf, TRUE);
}

static void test_gx_init_cmode0_alpha_update_default(void) {
    static u8 fifo_mem[4096];
    GXInit(fifo_mem, sizeof(fifo_mem));
    /* Retail GXInit enables color_update (bit 3) and alpha_update (bit 4) in cmode0. */
    assert(((gx->cmode0 >> 3) & 1u) == 1u);
    assert(((gx->cmode0 >> 4) & 1u) == 1u);
    /* Subsequent GXSetBlendMode must preserve alpha_update=1 and color_update=1. */
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    assert(((gx->cmode0 >> 3) & 1u) == 1u);
    assert(((gx->cmode0 >> 4) & 1u) == 1u);
}

void fzgx_test_gx_end_to_end_setup(void) {
    static u8 fifo_mem[16 * 1024];
    const Mtx44 proj = {
        {1.5f, 0.0f, 0.0f, 0.0f},
        {0.0f, 2.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, -0.01f, -0.5f},
        {0.0f, 0.0f, -1.0f, 0.0f},
    };
    f32 mv[3][4] = {
        {1.0f, 0.0f, 0.0f, 10.0f},
        {0.0f, 1.0f, 0.0f, 20.0f},
        {0.0f, 0.0f, 1.0f, -30.0f},
    };
    GXColor tev_c1 = {0x40, 0x80, 0xC0, 0xFF};
    GXColor k0 = {0x20, 0x40, 0x60, 0x80};
    GXColor fog_c = {0x11, 0x22, 0x33, 0xFF};
    GXColor clear_c = {0x05, 0x0A, 0x0F, 0xFF};
    GXColor amb_c = {0x30, 0x40, 0x50, 0xFF};
    GXColor mat_c = {0xE0, 0xD0, 0xC0, 0x80};
    GXColor lt_c = {0xFF, 0xAA, 0x55, 0xFF};
    GXLightObj lt_obj;

    GXInit(fifo_mem, sizeof(fifo_mem));
    fzgx_gx_begin_frame(640, 480, 4.0f / 3.0f);

    GXSetProjection(proj, GX_PERSPECTIVE);
    GXLoadPosMtxImm(mv, GX_PNMTX3);
    GXSetCurrentMtx(GX_PNMTX3);
    GXSetViewport(10.0f, 20.0f, 600.0f, 440.0f, 0.0f, 1.0f);
    GXSetScissor(12, 24, 580, 420);

    GXInitLightPos(&lt_obj, 0.0f, 250.0f, 0.0f);
    GXInitLightDir(&lt_obj, 0.0f, -1.0f, 0.0f);
    GXInitLightColor(&lt_obj, lt_c);
    GXInitLightSpot(&lt_obj, 0.0f, GX_SP_OFF);
    GXInitLightDistAttn(&lt_obj, 1000.0f, 0.5f, GX_DA_GENTLE);
    GXLoadLightObjImm(&lt_obj, GX_LIGHT2);
    GXSetNumChans(2);
    GXSetChanAmbColor(GX_COLOR0A0, amb_c);
    GXSetChanMatColor(GX_COLOR0A0, mat_c);
    GXSetChanCtrl(GX_COLOR0, TRUE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT2, GX_DF_CLAMP, GX_AF_SPOT);
    GXSetChanCtrl(GX_ALPHA0, FALSE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);

    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);

    GXSetCullMode(GX_CULL_FRONT);
    GXSetZMode(TRUE, GX_GREATER, FALSE);
    GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_ONE, GX_LO_NOOP);
    GXSetNumTevStages(2);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP_NULL, GX_COLOR_NULL);
    GXSetTevColor(GX_TEVREG1, tev_c1);
    GXSetTevKColor(GX_KCOLOR0, k0);
    GXSetTevKColorSel(GX_TEVSTAGE1, GX_TEV_KCSEL_K0);
    GXSetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_BLUE, GX_CH_GREEN, GX_CH_RED, GX_CH_ALPHA);
    GXSetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP1);
    GXSetAlphaCompare(GX_GEQUAL, 128, GX_AOP_AND, GX_ALWAYS, 0);
    GXSetFog(GX_FOG_PERSP_LIN, 10.0f, 200.0f, 1.0f, 1000.0f, fog_c);
    GXSetCopyClear(clear_c, 0x00123456u);
    GXInvalidateVtxCache();
    GXFlush();
}

void fzgx_test_gx_host(void) {
    /* Tests that call GXInit() (resetting texture handles) must run before
     * test_gx_tex_obj_64bit_roundtrip(), whose handles 1 & 2 are verified in test_main.cpp. */
    test_gx_init_and_fifo();
    test_gx_init_cmode0_alpha_update_default();
    test_gx_render_modes_and_overscan();
    test_gx_tex_obj_64bit_roundtrip();
    test_gx_display_list_capture();
    test_gx_sync_callbacks_and_peek();
    test_gx_copy_disp_and_tex();
}
