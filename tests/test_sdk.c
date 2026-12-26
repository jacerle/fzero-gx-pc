/*
 * Native Dolphin SDK (src/sdk) and natively compiled main.dol TUs (arc.c, ClampStick.c).
 * Entered from tests/test_main.cpp with the synthetic GFZE01 ISO mounted (mod override on
 * data/track.dat) and no input devices bound.
 */

#include "fzgx_port/dolphin_sdk.h"
#include "sasnd/sasnd.h"
#include "sasnd/sasnd_modes.h"
extern void SndReleaseVoice(u32 index);
#include "fzgx_port/ppc_state.h"
#include "sdk/sdk_internal.h"

#include <dol/ai.h>
#include <dol/lg.h>
#include <dolphin/dsp.h>
#include <dolphin/exi.h>
#include <dolphin/os.h>
#include <dolphin/os/OSAlloc.h>
#include <dolphin/si.h>

#include <assert.h>
#include <string.h>
#include <stdio.h>

void fzgx_test_native_sdk(void);
void fzgx_test_boot_entry(void);

/* arc.c declares ARCGetCurrentDir internally; the other ARC* APIs come from <dolphin/arc.h>. */
BOOL ARCGetCurrentDir(ARCHandle *handle, char *path, u32 maxlen);
/* F-Zero GX custom OSAlloc extensions defined in src/dol/os/heap.c. */
long OSResizeAlloc(void *ptr, u32 size);
long OSGetAllocCellSize(void *ptr);

static void put_be32(u8 *p, u32 v) {
    p[0] = (u8)(v >> 24);
    p[1] = (u8)(v >> 16);
    p[2] = (u8)(v >> 8);
    p[3] = (u8)v;
}

static void test_os(void) {
    OSCalendarTime ct;
    /* 2024-02-29 13:45:30.250: 8825 days after 2000-01-01 */
    const OSTime leap_day = ((OSTime)8825 * 86400 + 13 * 3600 + 45 * 60 + 30) * OS_TIMER_CLOCK +
                            OSMillisecondsToTicks((OSTime)250);
    BOOL level;

    OSInit();
    assert(OSGetArenaLo() != NULL);
    assert((u8 *)OSGetArenaHi() - (u8 *)OSGetArenaLo() == (ptrdiff_t)FZGX_OS_ARENA_SIZE);
    assert((uintptr_t)OSGetArenaLo() % 32 == 0);

    OSTicksToCalendarTime(leap_day, &ct);
    assert(ct.year == 2024 && ct.mon == 1 && ct.mday == 29);
    assert(ct.hour == 13 && ct.min == 45 && ct.sec == 30 && ct.msec == 250 && ct.usec == 0);
    assert(ct.wday == 4 && ct.yday == 59);

    OSTicksToCalendarTime(-1, &ct); /* one tick before the epoch */
    assert(ct.year == 1999 && ct.mon == 11 && ct.mday == 31);
    assert(ct.hour == 23 && ct.min == 59 && ct.sec == 59 && ct.msec == 999);
    assert(ct.wday == 5 && ct.yday == 364);

    OSTicksToCalendarTime(OSGetTime(), &ct);
    assert(ct.year >= 2026);

    level = OSDisableInterrupts();
    assert(level == TRUE);
    assert(OSDisableInterrupts() == FALSE);
    OSRestoreInterrupts(level);
    assert(fzgx_sdk_interrupts_enabled());
}

static s32 s_dvd_cb_result;
static s32 s_dvd_cb_calls;

static void on_dvd_read(s32 result, DVDFileInfo *fileInfo) {
    (void)fileInfo;
    s_dvd_cb_result = result;
    s_dvd_cb_calls++;
}

static void test_dvd(void) {
    DVDFileInfo fi;
    char buf[32];
    BOOL level;

    DVDInit();
    assert(memcmp(DVDGetCurrentDiskID()->gameName, "GFZE", 4) == 0);
    assert(memcmp(DVDGetCurrentDiskID()->company, "01", 2) == 0);
    assert(DVDCheckDisk());

    /* FST: 0 root, 1 data/, 2 data/track.dat, 3 readme.txt */
    assert(DVDConvertPathToEntrynum("/") == 0);
    assert(DVDConvertPathToEntrynum("/readme.txt") == 3);
    assert(DVDConvertPathToEntrynum("data/track.dat") == 2);
    assert(DVDConvertPathToEntrynum("DATA/Track.DAT") == 2);
    assert(DVDConvertPathToEntrynum("/data/../readme.txt") == 3);
    assert(DVDConvertPathToEntrynum("missing.bin") == -1);

    assert(DVDChangeDir("data"));
    assert(DVDGetCurrentDir(buf, sizeof(buf)) && strcmp(buf, "/data/") == 0);
    assert(DVDConvertPathToEntrynum("track.dat") == 2);
    assert(DVDConvertPathToEntrynum("../readme.txt") == 3);
    assert(!DVDChangeDir("track.dat"));
    assert(DVDChangeDir("/"));
    assert(DVDGetCurrentDir(buf, sizeof(buf)) && strcmp(buf, "/") == 0);

    assert(!DVDOpen("missing.bin", &fi));
    assert(DVDOpen("readme.txt", &fi));
    assert(fi.length == 5);
    memset(buf, 0, sizeof(buf));
    assert(DVDRead(&fi, buf, 5, 0) == 5 && memcmp(buf, "GFZE0", 5) == 0);
    memset(buf, 0, sizeof(buf));
    assert(DVDReadPrio(&fi, buf, 3, 2, 2) == 3 && memcmp(buf, "ZE0", 3) == 0);
    assert(DVDClose(&fi));

    /* data/track.dat is replaced by the mod override "BIG_BLUE_MOD" (disc: "MUTE_CITY_1"). */
    assert(DVDFastOpen(2, &fi));
    assert(fi.length == 12);
    memset(buf, 0, sizeof(buf));
    assert(DVDRead(&fi, buf, 12, 0) == 12 && memcmp(buf, "BIG_BLUE_MOD", 12) == 0);
    assert(!DVDFastOpen(1, &fi)); /* directory */

    /* Async completion is deferred: not inside the call, not while interrupts are disabled. */
    assert(DVDOpen("readme.txt", &fi));
    memset(buf, 0, sizeof(buf));
    s_dvd_cb_calls = 0;
    assert(DVDReadAsync(&fi, buf, 5, 0, on_dvd_read));
    assert(s_dvd_cb_calls == 0 && fi.cb.state == DVD_STATE_BUSY);
    level = OSDisableInterrupts();
    assert(DVDGetFileInfoStatus(&fi) == DVD_STATE_BUSY && s_dvd_cb_calls == 0);
    OSRestoreInterrupts(level);
    assert(s_dvd_cb_calls == 1 && s_dvd_cb_result == 5);
    assert(DVDGetFileInfoStatus(&fi) == DVD_STATE_END);
    assert(DVDGetTransferredSize(&fi.cb) == 5 && memcmp(buf, "GFZE0", 5) == 0);

    /* A status poll is a delivery point too. */
    s_dvd_cb_calls = 0;
    assert(DVDReadAsyncPrio(&fi, buf, 3, 2, on_dvd_read, 1));
    assert(DVDGetFileInfoStatus(&fi) == DVD_STATE_END && s_dvd_cb_calls == 1 && s_dvd_cb_result == 3);
}

static u32 s_pre_count;
static u32 s_post_count;

static void on_pre_retrace(u32 count) {
    s_pre_count = count;
}

static void on_post_retrace(u32 count) {
    s_post_count = count;
}

static void test_vi(void) {
    DVDFileInfo fi;
    char buf[8];

    VIInit();
    assert(VISetPreRetraceCallback(on_pre_retrace) == NULL);
    assert(VISetPostRetraceCallback(on_post_retrace) == NULL);
    assert(VIGetTvFormat() == VI_NTSC);

    /* The retrace interrupt delivers pending completions between the pre and post callbacks. */
    assert(DVDOpen("readme.txt", &fi));
    s_dvd_cb_calls = 0;
    assert(DVDReadAsync(&fi, buf, 5, 0, on_dvd_read));
    VIWaitForRetrace();
    assert(s_dvd_cb_calls == 1);
    VIWaitForRetrace();
    assert(VIGetRetraceCount() == 2 && s_pre_count == 2 && s_post_count == 2);
    assert(VISetPreRetraceCallback(NULL) == on_pre_retrace);
    assert(VISetPostRetraceCallback(NULL) == on_post_retrace);
}

static void test_pad(void) {
    PADStatus pads[PAD_MAX_CONTROLLERS];
    u32 chan;

    assert(PADInit());
    assert(PADRead(pads) == 0); /* no input devices bound */
    for (chan = 0; chan < PAD_MAX_CONTROLLERS; chan++) {
        assert(pads[chan].err == PAD_ERR_NO_CONTROLLER && pads[chan].button == 0);
    }

    /* Retail clamp (ClampStick.c): stick octagon max 72 after a 15 dead zone, triggers 30..180. */
    memset(pads, 0, sizeof(pads));
    pads[0].stickX = 100;
    pads[0].substickY = -10;
    pads[0].triggerLeft = 200;
    pads[0].triggerRight = 20;
    pads[1].err = PAD_ERR_NO_CONTROLLER;
    pads[1].stickX = 100;
    pads[2].err = PAD_ERR_NO_CONTROLLER;
    pads[3].err = PAD_ERR_NO_CONTROLLER;
    PADClamp(pads);
    assert(pads[0].stickX == 72 && pads[0].stickY == 0);
    assert(pads[0].substickY == 0);
    assert(pads[0].triggerLeft == 150 && pads[0].triggerRight == 0);
    assert(pads[1].stickX == 100); /* error status is left alone */
}

static void test_arc(void) {
    /* Big-endian U8 archive as stored on disc:
     * 0x00 header, 0x20 nodes (root, Hello.txt, sub/, sub/inner.bin), 0x50 strings, 0x80 data. */
    static const char kStrings[] = "\0Hello.txt\0sub\0inner.bin";
    static u32 words[48]; /* u32 storage keeps the buffer word-aligned like a DVD read target */
    u8 *arc = (u8 *)words;
    ARCHandle handle;
    ARCFileInfo af;
    char path[32];

    put_be32(arc + 0x00, 0x55AA382Du);
    put_be32(arc + 0x04, 0x20);
    put_be32(arc + 0x08, 4 * 12 + (u32)sizeof(kStrings));
    put_be32(arc + 0x0C, 0x80);
    put_be32(arc + 0x20, 0x01000000u); /* root dir, 4 nodes */
    put_be32(arc + 0x24, 0);
    put_be32(arc + 0x28, 4);
    put_be32(arc + 0x2C, 1);           /* file "Hello.txt" */
    put_be32(arc + 0x30, 0x80);
    put_be32(arc + 0x34, 5);
    put_be32(arc + 0x38, 0x0100000Bu); /* dir "sub", parent 0, ends at node 4 */
    put_be32(arc + 0x3C, 0);
    put_be32(arc + 0x40, 4);
    put_be32(arc + 0x44, 15);          /* file "inner.bin" */
    put_be32(arc + 0x48, 0x88);
    put_be32(arc + 0x4C, 3);
    memcpy(arc + 0x50, kStrings, sizeof(kStrings));
    memcpy(arc + 0x80, "WORLD", 5);
    memcpy(arc + 0x88, "abc", 3);

    assert(ARCInitHandle((ARCHeader *)arc, &handle) == 1);
    assert(handle.entryNum == 4 && handle.currDir == 0);
    assert(ARCInitHandle((ARCHeader *)arc, &handle) == 1); /* re-init of a converted buffer */

    assert(ARCOpen(&handle, "hello.TXT", &af) == 1); /* lookup is case-insensitive */
    assert(ARCGetLength(&af) == 5 && memcmp(ARCGetStartAddrInMem(&af), "WORLD", 5) == 0);
    assert(ARCOpen(&handle, "/sub/inner.bin", &af) == 1);
    assert(ARCGetLength(&af) == 3 && memcmp(ARCGetStartAddrInMem(&af), "abc", 3) == 0);
    assert(ARCOpen(&handle, "sub", &af) == 0);        /* a directory is not a file */
    assert(ARCOpen(&handle, "missing.bin", &af) == 0);

    assert(ARCChangeDir(&handle, "sub") == 1);
    assert(ARCGetCurrentDir(&handle, path, sizeof(path)) && strcmp(path, "/sub/") == 0);
    assert(ARCOpen(&handle, "inner.bin", &af) == 1 && ARCGetLength(&af) == 3);
    assert(ARCOpen(&handle, "../Hello.txt", &af) == 1 && ARCGetLength(&af) == 5);
    assert(ARCChangeDir(&handle, "inner.bin") == 0);
}

static int s_ar_cb_count;
static uintptr_t s_arq_last_req;

static void on_ar_dma(void) {
    s_ar_cb_count++;
}

static void on_arq_done(uintptr_t req) {
    s_arq_last_req = req;
}

static void test_ar_arq(void) {
    u32 stack[8];
    u32 base;
    u32 blk0;
    u32 blk1;
    u32 freed = 0;
    u8 src[64];
    u8 dst[64];
    ARQRequest req;

    fzgx_sdk_reset_runtime();
    fzgx_ar_reset();
    s_ar_cb_count = 0;
    s_arq_last_req = 0;

    base = ARInit(stack, 8);
    assert(base == ARGetBaseAddress());
    assert(ARGetSize() == 16u * 1024u * 1024u);

    blk0 = ARAlloc(0x1000u);
    blk1 = ARAlloc(0x2000u);
    assert(blk0 == base && blk1 == base + 0x1000u);
    assert(ARFree(&freed) == base + 0x1000u && freed == 0x2000u);

    for (u32 i = 0; i < sizeof(src); i++) {
        src[i] = (u8)(i ^ 0xA5u);
    }
    memset(dst, 0, sizeof(dst));

    assert(ARRegisterDMACallback(on_ar_dma) == NULL);
    ARStartDMA(0, (uintptr_t)src, blk0, sizeof(src));
    assert(ARGetDMAStatus() == 0u); /* pumps deferred completion */
    assert(s_ar_cb_count == 1);

    ARStartDMA(1, (uintptr_t)dst, blk0, sizeof(dst));
    assert(ARGetDMAStatus() == 0u);
    assert(s_ar_cb_count == 2);
    assert(memcmp(src, dst, sizeof(src)) == 0);

    ARQInit();
    ARQSetChunkSize(100);
    assert(ARQGetChunkSize() == 128u);
    memset(dst, 0, sizeof(dst));
    ARQPostRequest(&req, 1, 1, 0, blk0, (uintptr_t)dst, sizeof(dst), on_arq_done);
    ARQFlushQueue();
    assert(s_arq_last_req == (uintptr_t)&req);
    assert(memcmp(src, dst, sizeof(src)) == 0);
}

static void test_os_thread_cache(void) {
    OSMutex mtx;
    OSCond cond;
    OSMessageQueue mq;
    OSMessage msgs[4];
    OSMessage out = NULL;
    u8 a[64];
    u8 b[64];

    __OSThreadInit();
    assert(OSGetCurrentThread() != NULL);

    OSInitMutex(&mtx);
    assert(OSTryLockMutex(&mtx));
    OSLockMutex(&mtx);
    assert(mtx.count == 2);
    OSUnlockMutex(&mtx);
    OSUnlockMutex(&mtx);
    assert(mtx.count == 0 && mtx.thread == NULL);

    OSInitCond(&cond);
    OSSignalCond(&cond);

    OSInitMessageQueue(&mq, msgs, 4);
    assert(OSSendMessage(&mq, (OSMessage)(uintptr_t)1, 0));
    assert(OSSendMessage(&mq, (OSMessage)(uintptr_t)2, 0));
    assert(OSJamMessage(&mq, (OSMessage)(uintptr_t)99, 0));
    assert(OSReceiveMessage(&mq, &out, 0) && out == (OSMessage)(uintptr_t)99);
    assert(OSReceiveMessage(&mq, &out, 0) && out == (OSMessage)(uintptr_t)1);
    assert(OSReceiveMessage(&mq, &out, 0) && out == (OSMessage)(uintptr_t)2);
    assert(!OSReceiveMessage(&mq, &out, 0));

    for (u32 i = 0; i < sizeof(a); i++) {
        a[i] = (u8)(0x30u + i);
    }
    memset(b, 0, sizeof(b));
    LCLoadBlocks(b, a, 2);
    assert(memcmp(a, b, sizeof(a)) == 0);
    assert(LCQueueWait(0) == 0u);

    fzgx_gqr[4] = 0x11111111u;
    fzgx_gqr[5] = 0x22222222u;
    fzgx_gqr[6] = 0x44444444u;
    fzgx_gqr[7] = 0x88888888u;
    assert(password_get_console_hash() == 0xFFFFFFFFu);
}

static void test_ai_dsp_exi_si_lg(void) {
    LGHandle wheel = NULL;
    LGStatus st;

    AIInit(NULL);
    AIInitDMA(0x1000u, 256u);
    AIStartDMA();
    assert(AIGetDMALength() == 256u);
    AIStopDMA();

    DSPInit();
    assert(DSPCheckInit() == TRUE);
    assert(DSPCheckMailToDSP() == 0u);

    EXIInit();
    assert(!EXIProbe(0));

    SIInit();
    assert(SIGetType(0) == SI_GC_CONTROLLER);
    assert(SIGetType(1) == SI_ERROR_NO_RESPONSE);

    LGInit();
    assert(LGOpen(0, &wheel) == LG_ERR_NO_CONTROLLER);
    assert(wheel == LG_INVALID_HANDLE);
    assert(LGRead(&st) == LG_ERR_NO_CONTROLLER);
    LGExit();
}

static int s_rel_prolog_calls;
static int s_rel_epilog_calls;

static void dummy_rel_prolog(void) {
    s_rel_prolog_calls++;
}

static void dummy_rel_epilog(void) {
    s_rel_epilog_calls++;
}

static void test_rel_registry(void) {
    const FzgxRelEntry *e;
    static char names[48][24];
    u32 i;

    fzgx_rel_reset();
    s_rel_prolog_calls = 0;
    s_rel_epilog_calls = 0;

    assert(fzgx_rel_register("fz.title.rel", dummy_rel_prolog, dummy_rel_epilog, NULL));
    e = fzgx_rel_find("/rel/FZ.TITLE.REL");
    assert(e != NULL && e->prolog == dummy_rel_prolog && e->epilog == dummy_rel_epilog);
    e->prolog();
    e->epilog();
    assert(s_rel_prolog_calls == 1 && s_rel_epilog_calls == 1);
    assert(fzgx_rel_find("fz.missing.rel") == NULL);

    /* Ensure all 39+ static module registrations (13 modules x 3 regions) fit without silent drop. */
    fzgx_rel_reset();
    for (i = 0u; i < 48u; i++) {
        snprintf(names[i], sizeof(names[i]), "fze.mod%u.rel", (unsigned)i);
        assert(fzgx_rel_register(names[i], dummy_rel_prolog, dummy_rel_epilog, NULL));
    }
    assert(fzgx_rel_find("fze.mod0.rel") != NULL);
    assert(fzgx_rel_find("fze.mod47.rel") != NULL);
    fzgx_rel_reset();
}

static void test_os_resize_alloc(void) {
    static u8 arena[64 * 1024] __attribute__((aligned(32)));
    void *heap_start;
    OSHeapHandle heap;
    void *buf;
    long orig_size;
    long shrunk_size;
    long delta;

    heap_start = OSInitAlloc(arena, arena + sizeof(arena), 1);
    heap = OSCreateHeap(heap_start, arena + sizeof(arena));
    assert(heap >= 0);
    OSSetCurrentHeap(heap);

    /* Match rob_load's shrink pattern: allocate buffer, inspect cell size, shrink via OSResizeAlloc. */
    buf = OSAllocFromHeap(heap, 8192u);
    assert(buf != NULL);
    memset(buf, 0x5A, 8192u);
    orig_size = OSGetAllocCellSize(buf);
    assert(orig_size >= 8192);
    assert(OSCheckHeap(heap) >= 0);

    delta = OSResizeAlloc(buf, 2048u);
    assert(delta < 0);
    shrunk_size = OSGetAllocCellSize(buf);
    assert(shrunk_size < orig_size);
    assert(shrunk_size >= 2048);
    assert(OSCheckHeap(heap) >= 0);

    OSFreeToHeap(heap, buf);
    assert(OSCheckHeap(heap) >= 0);
    OSDestroyHeap(heap);
}

static void test_sasnd_track_release(void) {
    SndState *saved = sndState;
    SndState st;
    memset(&st, 0, sizeof(st));
    sndState = &st;

    st.voice[0].type = SND_VOICE_TRACK;
    st.voice[0].releaseCountOrStage = 31u;
    SndReleaseVoice(0u);
    assert(st.voice[0].playState == SND_PLAY_RELEASING);
    assert(st.voice[0].step == -30);

    st.voice[1].type = SND_VOICE_TRACK;
    st.voice[1].releaseCountOrStage = 0u;
    SndReleaseVoice(1u);
    assert(st.voice[1].playState == SND_PLAY_RELEASING);
    assert(st.voice[1].step == -960);

    sndState = saved;
}

void fzgx_test_native_sdk(void) {
    test_os();
    test_dvd();
    test_vi();
    test_pad();
    test_arc();
    test_ar_arq();
    test_os_thread_cache();
    test_ai_dsp_exi_si_lg();
    test_rel_registry();
    test_os_resize_alloc();
    test_sasnd_track_release();
}

static int s_stale_reads;
static DVDFileInfo s_boot_fi;
static char s_boot_buf[8];

static void on_stale_read(s32 result, DVDFileInfo *fileInfo) {
    (void)result;
    (void)fileInfo;
    s_stale_reads++;
}

/* Game entry for fzgx_boot_main tests: checks the SDK is freshly booted, runs 3 frames, then
 * leaves it dirty (shrunk arena, interrupts off, a completion pending) for the next boot. */
void fzgx_test_boot_entry(void) {
    PADStatus pads[PAD_MAX_CONTROLLERS];
    u32 frame;

    assert((u8 *)OSGetArenaHi() - (u8 *)OSGetArenaLo() == (ptrdiff_t)FZGX_OS_ARENA_SIZE);
    assert(fzgx_sdk_interrupts_enabled());
    assert(memcmp(DVDGetCurrentDiskID()->gameName, "GFZE", 4) == 0);
    assert(VIGetRetraceCount() == 0);

    for (frame = 0; frame < 3; frame++) {
        VIWaitForRetrace();
        PADRead(pads);
        assert(pads[0].err == PAD_ERR_NO_CONTROLLER);
    }
    assert(VIGetRetraceCount() == 3);
    assert(s_stale_reads == 0); /* a previous boot's completion never reaches this one */

    OSSetArenaLo((u8 *)OSGetArenaLo() + 0x100);
    assert(DVDOpen("readme.txt", &s_boot_fi));
    OSDisableInterrupts();
    assert(DVDReadAsync(&s_boot_fi, s_boot_buf, 5, 0, on_stale_read));
}
