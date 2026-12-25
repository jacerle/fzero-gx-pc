/*
 * Phase 5 audio, CRI ADX/SJ/LSC/SVM, AX/MIX/sasnd, and THP/JpegDec stubs.
 *
 * Allows all 19 game/SDK archives (main.dol + main_rel + 13 gameplay .rel modules)
 * to link and boot cleanly during Phase 5 bring-up. Phase 6 replaces the audio
 * layer with compiled decomp sasnd/adx/ahx/ax/mix TUs bridged to SDL3 Audio via
 * AI/DSP DMA.
 */

#include "dol/ahx.h"
#include "dol/mix.h"
#include "dol/sasnd.h"
#include "dol/thp.h"
#include "dolphin/ax.h"
#include "dolphin/axart.h"
#include "dolphin/axfx.h"
#include "sofdec/adx_lib.h"
#include "sofdec/lsc.h"
#include "sofdec/sj.h"
#include "sofdec/svm.h"

#include <string.h>

/* ---------------------------------------------------------------- AX / AXART / AXFX / MIX */

static void (*s_ax_callback)(void);

void AXInit(void) {
    s_ax_callback = NULL;
}

void AXQuit(void) {
    s_ax_callback = NULL;
}

void AXRegisterCallback(void (*callback)(void)) {
    s_ax_callback = callback;
}

void AXInitProfile(uintptr_t buffer, u32 count) {
    (void)buffer;
    (void)count;
}

u32 AXGetProfile(void) {
    return 0;
}

void AXClearUnreadBytes(void) {}

void AXARTInit(void) {}
void AXARTQuit(void) {}
void AXARTServiceSounds(void) {}

void AXFXSetHooks(void *(*alloc)(u32), void (*free_fn)(void *)) {
    (void)alloc;
    (void)free_fn;
}

void MIXInit(void) {}
void MIXQuit(void) {}
void MIXUpdateSettings(void) {}

/* ---------------------------------------------------------------- sasnd (Snd*) */

s32 SndInit(u32 externalMemory, u32 bankRamSize, u32 waveRamSize, u32 bankRam, u32 aram_base) {
    (void)externalMemory;
    (void)bankRamSize;
    (void)waveRamSize;
    (void)bankRam;
    (void)aram_base;
    return 0;
}

u32 SndExit(void) { return 0; }
void SndUpdate(void) {}

s32 SndLoadBank(SndFileHeader *data, u32 bankIndex) {
    (void)data;
    (void)bankIndex;
    return 0;
}

s32 SndFreeBank(u32 bankIndex) {
    (void)bankIndex;
    return 0;
}

s32 SndGetBankVolume(u32 bankIndex, s32 command) {
    (void)bankIndex;
    (void)command;
    return 0;
}

s32 SndSendCommand(u32 value) {
    (void)value;
    return 0;
}

s32 SndSendControlChange(u32 bank, u32 part, u32 command, u32 setting) {
    (void)bank;
    (void)part;
    (void)command;
    (void)setting;
    return 0;
}

s32 SndSendFxCommand(s32 command, u32 fx_word) {
    (void)command;
    (void)fx_word;
    return 0;
}

s32 SndSendSystemCommand(u16 id, u32 command, s16 value) {
    (void)id;
    (void)command;
    (void)value;
    return 0;
}

s32 SndSendTrackCommand(s32 track, s32 command, s32 setting) {
    (void)track;
    (void)command;
    (void)setting;
    return 0;
}

void SndSetCommandCallback(void (*callback)(u32, u32)) { (void)callback; }
void SndSetErrorCallback(void (*callback)(s32, u32)) { (void)callback; }
void SndSetFxHeap(s32 value) { (void)value; }

/* ---------------------------------------------------------------- CRI ADX / ADXM / ADXF / ADXSTM */

static int s_adxm_setup;

void ADXGC_SetAdjsfreqFlg(ADXTHandle *adxt, s32 enabled) { (void)adxt; (void)enabled; }
void ADXGC_SetupDvdFs(u32 *p) { (void)p; }

s32 ADXF_GetFnameRangeEx(s32 ptid, s32 flid, char *filename, void **directory, s32 *offset, s32 *sector_count) {
    (void)ptid;
    (void)flid;
    (void)filename;
    if (directory) *directory = NULL;
    if (offset) *offset = 0;
    if (sector_count) *sector_count = 0;
    return 0;
}

void ADXM_ExecMain(void) {}
int ADXM_IsSetupThrd(void) { return s_adxm_setup; }
void ADXM_Lock(void) {}
void ADXM_SetupThrd(ADXMThreadParams *params) { (void)params; s_adxm_setup = 1; }
void ADXM_ShutdownThrd(void) { s_adxm_setup = 0; }
void ADXM_Unlock(void) {}
void ADXM_WaitVsync(void) {}

static u8 s_dummy_adxstm[4][256];
static u32 s_dummy_adxstm_idx;

ADXStream *ADXSTM_Create(SJ *sj, s32 priority) {
    ADXStream *stm;
    (void)sj;
    (void)priority;
    stm = (ADXStream *)s_dummy_adxstm[s_dummy_adxstm_idx++ & 3u];
    memset(stm, 0, sizeof(s_dummy_adxstm[0]));
    return stm;
}

void ADXSTM_Destroy(ADXStream *stream) { (void)stream; }
void ADXSTM_BindFileNw(ADXStream *stream, const char *filename, void *directory, s32 file_offset, s32 file_sectors) {
    (void)stream; (void)filename; (void)directory; (void)file_offset; (void)file_sectors;
}
void ADXSTM_ReleaseFileNw(ADXStream *stream) { (void)stream; }
s32 ADXSTM_GetStat(ADXStream *stream) { (void)stream; return 0; }
s32 ADXSTM_SetBufSize(ADXStream *stream, s32 minimum_size, s32 maximum_size) {
    (void)stream; (void)minimum_size; (void)maximum_size; return 0;
}
void ADXSTM_SetEos(ADXStream *stream, s32 sector_count) { (void)stream; (void)sector_count; }
s32 ADXSTM_Start(ADXStream *stream) { (void)stream; return 0; }
void ADXSTM_StopNw(ADXStream *stream) { (void)stream; }

static ADXTHandle s_dummy_adxt[8];
static u32 s_dummy_adxt_idx;

void ADXT_Init(void) {}
void ADXT_Finish(void) {}

ADXTHandle *ADXT_Create(s32 maximum_channels, void *work, s32 work_size) {
    ADXTHandle *h;
    (void)maximum_channels;
    if (work != NULL && work_size >= (s32)sizeof(ADXTHandle)) {
        memset(work, 0, sizeof(ADXTHandle));
        return (ADXTHandle *)work;
    }
    h = &s_dummy_adxt[s_dummy_adxt_idx++ & 7u];
    memset(h, 0, sizeof(*h));
    return h;
}

void ADXT_Destroy(ADXTHandle *adxt) { (void)adxt; }
void ADXT_AttachAHX(ADXTHandle *adxt, void *work, u32 size) { (void)adxt; (void)work; (void)size; }
void ADXT_DetachAHX(ADXTHandle *adxt) { (void)adxt; }
s32 ADXT_DiscardSmpl(ADXTHandle *handle, s32 samples) { (void)handle; (void)samples; return 0; }
void ADXT_EntryErrFunc(void (*callback)(void *object, const char *message), void *object) { (void)callback; (void)object; }
s32 ADXT_GetErrCode(ADXTHandle *adxt) { (void)adxt; return 0; }
int ADXT_GetNumChan(ADXTHandle *adxt) { (void)adxt; return 2; }
s32 ADXT_GetNumSmpl(ADXTHandle *adxt) { (void)adxt; return 0; }
s32 ADXT_GetOutPan(ADXTHandle *adxt, s32 channel) { (void)adxt; (void)channel; return 0; }
s32 ADXT_GetOutVol(ADXTHandle *adxt) { (void)adxt; return 0; }
int ADXT_GetSfreq(ADXTHandle *adxt) { (void)adxt; return 32000; }
int ADXT_GetStat(ADXTHandle *adxt) { (void)adxt; return 0; /* ADXT_STAT_STOP */ }
s32 ADXT_GetStatPause(ADXTHandle *object) { (void)object; return 0; }
void ADXT_GetTime(ADXTHandle *handle, s32 *count, s32 *scale) {
    (void)handle;
    if (count) *count = 0;
    if (scale) *scale = 1;
}
void ADXT_InsertHdrSfa(ADXTHandle *adxt, int channels, int sample_rate, int sample_count) {
    (void)adxt; (void)channels; (void)sample_rate; (void)sample_count;
}
s32 ADXT_InsertSilence(ADXTHandle *handle, s32 channels, s32 samples) {
    (void)handle; (void)channels; (void)samples; return 0;
}
s32 ADXT_IsEndcode(const u8 *data, s32 size, s32 *end_size) {
    (void)data; (void)size; if (end_size) *end_size = 0; return 0;
}
s32 ADXT_IsHeader(const u8 *data, s32 size, s32 *header_size) {
    (void)data; (void)size; if (header_size) *header_size = 0; return 0;
}
s32 ADXT_IsReadyPlayStart(ADXTHandle *adxt) { (void)adxt; return 1; }
void ADXT_Pause(ADXTHandle *handle, s32 paused) { (void)handle; (void)paused; }
void ADXT_SetAutoRcvr(ADXTHandle *adxt, s32 auto_recover) { (void)adxt; (void)auto_recover; }
void ADXT_SetOutPan(ADXTHandle *handle, s32 channel, s32 pan) { (void)handle; (void)channel; (void)pan; }
void ADXT_SetOutVol(ADXTHandle *adxt, s32 volume) { (void)adxt; (void)volume; }
void ADXT_SetOutputMono(s32 value) { (void)value; }
void ADXT_SetSvrFreq(ADXTHandle *adxt, s32 frequency) { (void)adxt; (void)frequency; }
void ADXT_SetTimeOfst(ADXTHandle *adxt, s32 time_offset) { (void)adxt; (void)time_offset; }
void ADXT_SetTranspose(ADXTHandle *handle, int semitones, int cents) { (void)handle; (void)semitones; (void)cents; }
void ADXT_StartFname(ADXTHandle *adxt, const char *filename) { (void)adxt; (void)filename; }
void ADXT_StartSj(ADXTHandle *handle, SJ *input) { (void)handle; (void)input; }
void ADXT_Stop(ADXTHandle *handle) { (void)handle; }

/* ---------------------------------------------------------------- CRI LSC / SFA / SJ / SVM */

static LSCObject s_dummy_lsc[4];
static u32 s_dummy_lsc_idx;

void LSC_Init(void) {}
void LSC_Finish(void) {}

LSCObject *LSC_Create(SJ *sj) {
    LSCObject *obj = &s_dummy_lsc[s_dummy_lsc_idx++ & 3u];
    memset(obj, 0, sizeof(*obj));
    obj->sj = sj;
    return obj;
}

void LSC_Destroy(LSCObject *lsc) { (void)lsc; }
void LSC_EntryErrFunc(LscErrFn callback, void *object) { (void)callback; (void)object; }
s32 LSC_EntryFileRange(LSCObject *lsc, const char *filename, void *directory, s32 offset, s32 sector_count) {
    (void)lsc; (void)filename; (void)directory; (void)offset; (void)sector_count; return 0;
}
s32 LSC_EntryFname(LSCObject *lsc, const char *filename) { (void)lsc; (void)filename; return 0; }
s32 LSC_GetNumStm(LSCObject *lsc) { (void)lsc; return 0; }
s32 LSC_GetStat(LSCObject *lsc) { (void)lsc; return 0; }
const char *LSC_GetStmFname(LSCObject *lsc, s32 stream_id) { (void)lsc; (void)stream_id; return ""; }
s32 LSC_GetStmId(LSCObject *lsc, s32 index) { (void)lsc; (void)index; return -1; }
void LSC_SetFlowLimit(LSCObject *lsc, s32 limit) { (void)lsc; (void)limit; }
void LSC_SetLpFlg(LSCObject *lsc, s32 loop) { (void)lsc; (void)loop; }
void LSC_SetStmHndl(LSCObject *lsc, ADXStream *stream) { (void)lsc; (void)stream; }
void LSC_Start(LSCObject *lsc) { (void)lsc; }
void LSC_Stop(LSCObject *lsc) { (void)lsc; }

u32 SFA_Init(void) { return 0; }
void SFA_Finish(void) {}

static void sj_stub_destroy(SJ *sj) { (void)sj; }
static const void *sj_stub_get_uuid(SJ *sj) { (void)sj; return NULL; }
static void sj_stub_reset(SJ *sj) { (void)sj; }
static void sj_stub_get_chunk(SJ *sj, int channel, int max_size, SJCK *chunk) {
    (void)sj; (void)channel; (void)max_size;
    if (chunk) { chunk->data = NULL; chunk->len = 0; }
}
static void sj_stub_unget_chunk(SJ *sj, int channel, SJCK *chunk) { (void)sj; (void)channel; (void)chunk; }
static void sj_stub_put_chunk(SJ *sj, int channel, SJCK *chunk) { (void)sj; (void)channel; (void)chunk; }
static int sj_stub_get_num_data(SJ *sj, int channel) { (void)sj; (void)channel; return 0; }
static int sj_stub_is_get_chunk(SJ *sj, int channel, int size, int *available) {
    (void)sj; (void)channel; (void)size;
    if (available) *available = 0;
    return 0;
}
static void sj_stub_entry_err(SJ *sj, SJErrorCallback cb, void *obj) { (void)sj; (void)cb; (void)obj; }

static const SJInterface s_sj_stub_iface = {
    { NULL, NULL, NULL },
    sj_stub_destroy,
    sj_stub_get_uuid,
    sj_stub_reset,
    sj_stub_get_chunk,
    sj_stub_unget_chunk,
    sj_stub_put_chunk,
    sj_stub_get_num_data,
    sj_stub_is_get_chunk,
    sj_stub_entry_err,
};
static SJ s_dummy_sj[8];
static u32 s_dummy_sj_idx;

void SJMEM_Init(void) {}
void SJMEM_Finish(void) {}
SJ *SJMEM_Create(void *buffer, int buffer_size) {
    SJ *sj = &s_dummy_sj[s_dummy_sj_idx++ & 7u];
    (void)buffer; (void)buffer_size;
    sj->interface = &s_sj_stub_iface;
    return sj;
}

void SJRBF_Init(void) {}
void SJRBF_Finish(void) {}
SJ *SJRBF_Create(void *buffer, int buffer_size, int extra_size) {
    SJ *sj = &s_dummy_sj[s_dummy_sj_idx++ & 7u];
    (void)buffer; (void)buffer_size; (void)extra_size;
    sj->interface = &s_sj_stub_iface;
    return sj;
}
int SJRBF_GetFlowCnt(SJ *sj, int channel, int counter) { (void)sj; (void)channel; (void)counter; return 0; }

void SJUNI_Init(void) {}
void SJUNI_Finish(void) {}

unsigned char *SJ_SearchTag(const SJCK *source, const char *tag, const char *terminator, SJCK *result) {
    (void)source; (void)tag; (void)terminator;
    if (result) { result->data = NULL; result->len = 0; }
    return NULL;
}

void SJ_SplitChunk(const SJCK *source, int nbyte, SJCK *first, SJCK *remainder) {
    (void)source; (void)nbyte;
    if (first) { first->data = NULL; first->len = 0; }
    if (remainder) { remainder->data = NULL; remainder->len = 0; }
}

void SVM_Init(void) {}
void SVM_Finish(void) {}
void SVM_CallErr1(const char *msg) { (void)msg; }
void SVM_DelCbSvr(int server_type, int id) { (void)server_type; (void)id; }
void SVM_GotoSvrBorder(int server_type) { (void)server_type; }
void SVM_LockType3(void) {}
void SVM_LockType5(void) {}
void SVM_UnlockType3(void) {}
void SVM_UnlockType5(void) {}
int SVM_SetCbSvr(int server_type, SVMServerFunction function, void *object) {
    (void)server_type; (void)function; (void)object; return 0;
}
void SVM_SetCbSvrId(int server_type, int id, SVMServerFunction function, void *object) {
    (void)server_type; (void)id; (void)function; (void)object;
}
s32 SVM_TestAndSet(int *value) {
    int prev;
    if (value == NULL) return 0;
    prev = *value;
    *value = 1;
    return prev;
}

/* ---------------------------------------------------------------- THP / JpegDec stubs */

int JpegDecReadInfo(u8 *data, JpegInfo *info) {
    (void)data;
    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
    return -1;
}

int JpegDecReadHeader(JpegCtx *ctx, u8 *status, THPDecoder *work, u8 *data, JpegInfo *info) {
    (void)ctx;
    (void)status;
    (void)work;
    (void)data;
    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
    return -1;
}

void JpegDecDecodeRGBA8(JpegCtx *handle, u8 *dst, u8 alpha) {
    (void)handle; (void)dst; (void)alpha;
}

void JpegDecDecodeYUVPlanes(JpegCtx *handle, u8 *tileY, u8 *tileU, u8 *tileV) {
    (void)handle; (void)tileY; (void)tileU; (void)tileV;
}

void JpegDecDecodeYUY2(JpegCtx *handle, u8 *dst, u32 width, u32 height) {
    (void)handle; (void)dst; (void)width; (void)height;
}
