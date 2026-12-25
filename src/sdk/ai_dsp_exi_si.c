/* Native Dolphin AI, DSP, EXI, SI, and LG (Logitech steering wheel) implementations. */

#include "sdk/sdk_internal.h"
#include "fzgx_port/platform_api.h"

#include <dol/ai.h>
#include <dol/lg.h>
#include <dolphin/dsp.h>
#include <dolphin/exi.h>
#include <dolphin/si.h>
#include <dolphin/SISteering.h>

#include <string.h>

/* ---------------------------------------------------------------- AI (Audio Interface) */

AISCallback __AIS_Callback;
AIDCallback __AID_Callback;

static uintptr_t s_ai_dma_addr;
static u32 s_ai_dma_length;
static BOOL s_ai_dma_enabled;
static u32 s_ai_dsp_sample_rate = 1u; /* AI_SAMPLERATE_32KHZ */
static u32 s_ai_stream_play_state;
static u8 s_ai_stream_vol_left;
static u8 s_ai_stream_vol_right;
static u32 s_ai_frame_accum;
static u32 s_ai_frame_frac;

void fzgx_ai_reset(void) {
    __AIS_Callback = NULL;
    __AID_Callback = NULL;
    s_ai_dma_addr = 0;
    s_ai_dma_length = 0;
    s_ai_dma_enabled = FALSE;
    s_ai_dsp_sample_rate = 1u;
    s_ai_stream_play_state = 0;
    s_ai_stream_vol_left = 0;
    s_ai_stream_vol_right = 0;
    s_ai_frame_accum = 0;
    s_ai_frame_frac = 0;
    fzgx_audio_clear_ai_dma();
}

void fzgx_ai_step_video_frame(void) {
    u32 sample_rate_hz;
    u32 samples_per_field_num;
    u32 max_chunks = 8u;

    if (!s_ai_dma_enabled) {
        return;
    }

    /* 32000 Hz / 59.94006 Hz = 533.8666... frames/field; 48000 Hz / 59.94006 Hz = 800.8 frames/field */
    sample_rate_hz = (s_ai_dsp_sample_rate == 0u) ? 48000u : 32000u;
    samples_per_field_num = (sample_rate_hz == 48000u) ? 8008u : 5339u; /* tenths of a sample */

    s_ai_frame_frac += samples_per_field_num;
    s_ai_frame_accum += s_ai_frame_frac / 10u;
    s_ai_frame_frac %= 10u;

    while (s_ai_dma_enabled && max_chunks-- > 0u) {
        u32 dma_frames = s_ai_dma_length / 4u; /* 16-bit stereo = 4 bytes per frame */
        if (dma_frames == 0u) {
            break;
        }
        if (s_ai_frame_accum < dma_frames) {
            break;
        }
        s_ai_frame_accum -= dma_frames;
        if (s_ai_dma_addr != 0) {
            /* AX software mixer writes host-endian s16 stereo samples into __AXOutBuffer. */
            fzgx_audio_push_ai_dma((const int16_t *)s_ai_dma_addr, dma_frames, sample_rate_hz, false);
        }
        if (__AID_Callback != NULL) {
            __AID_Callback();
        }
    }
}

void AIInit(u8 *stack) {
    (void)stack;
    s_ai_dma_addr = 0;
    s_ai_dma_length = 0;
    s_ai_dma_enabled = FALSE;
    s_ai_dsp_sample_rate = 1u;
    s_ai_stream_play_state = 0;
    s_ai_stream_vol_left = 0;
    s_ai_stream_vol_right = 0;
    s_ai_frame_accum = 0;
    s_ai_frame_frac = 0;
}

AIDCallback AIRegisterDMACallback(AIDCallback callback) {
    BOOL enabled = OSDisableInterrupts();
    AIDCallback old = __AID_Callback;
    __AID_Callback = callback;
    OSRestoreInterrupts(enabled);
    return old;
}

AISCallback AIRegisterStreamCallback(AISCallback callback) {
    BOOL enabled = OSDisableInterrupts();
    AISCallback old = __AIS_Callback;
    __AIS_Callback = callback;
    OSRestoreInterrupts(enabled);
    return old;
}

void AIInitDMA(uintptr_t addr, u32 length) {
    s_ai_dma_addr = addr;
    s_ai_dma_length = length;
}

void AIStartDMA(void) {
    s_ai_dma_enabled = TRUE;
}

void AIStopDMA(void) {
    s_ai_dma_enabled = FALSE;
}

u32 AIGetDMAStartAddr(void) {
    return (u32)s_ai_dma_addr;
}

u32 AIGetDMALength(void) {
    return s_ai_dma_length;
}

u32 AIGetDMABytesLeft(void) {
    return 0u;
}

BOOL AIGetDMAEnableFlag(void) {
    return s_ai_dma_enabled;
}

void AISetDSPSampleRate(u32 rate) {
    s_ai_dsp_sample_rate = rate;
}

u32 AIGetDSPSampleRate(void) {
    return s_ai_dsp_sample_rate;
}

void AISetStreamPlayState(u32 state) {
    s_ai_stream_play_state = state;
}

u32 AIGetStreamPlayState(void) {
    return s_ai_stream_play_state;
}

void AISetStreamVolLeft(u8 volume) {
    s_ai_stream_vol_left = volume;
}

void AISetStreamVolRight(u8 volume) {
    s_ai_stream_vol_right = volume;
}

void AIResetStreamSampleCount(void) {
}

void AISetStreamTrigger(u32 trigger) {
    (void)trigger;
}

void AISetStreamSampleRate(u32 rate) {
    (void)rate;
}

/* ---------------------------------------------------------------- DSP */

DSPTaskInfo *__DSP_curr_task;
DSPTaskInfo *__DSP_first_task;
DSPTaskInfo *__DSP_last_task;
DSPTaskInfo *dsp_cleared_task_pointer;
DSPTaskInfo *dsp_asserted_task;
BOOL dsp_asserted_task_pending;

static BOOL s_dsp_initialized;

void DSPInit(void) {
    s_dsp_initialized = TRUE;
    __DSP_curr_task = NULL;
    __DSP_first_task = NULL;
    __DSP_last_task = NULL;
}

s32 DSPCheckInit(void) {
    return s_dsp_initialized ? TRUE : FALSE;
}

u32 DSPCheckMailToDSP(void) {
    return 0u;
}

u32 DSPCheckMailFromDSP(void) {
    return 0u;
}

void DSPSendMailToDSP(u32 mail) {
    (void)mail;
}

u32 DSPReadMailFromDSP(void) {
    return 0u;
}

DSPTaskInfo *DSPAddTask(DSPTaskInfo *task) {
    if (task != NULL) {
        task->state = DSP_TASK_STATE_INIT;
        task->flags = DSP_TASK_FLAG_ATTACHED;
        __DSP_insert_task(task);
    }
    return task;
}

DSPTaskInfo *DSPAssertTask(DSPTaskInfo *task) {
    dsp_asserted_task = task;
    return task;
}

DSPTaskInfo *DSPCancelTask(DSPTaskInfo *task) {
    if (task != NULL) {
        task->flags |= DSP_TASK_FLAG_CANCEL;
        task->state = DSP_TASK_STATE_DONE;
    }
    return task;
}

void __DSP_insert_task(DSPTaskInfo *task) {
    if (task == NULL) {
        return;
    }
    task->prev = __DSP_last_task;
    task->next = NULL;
    if (__DSP_last_task != NULL) {
        __DSP_last_task->next = task;
    } else {
        __DSP_first_task = task;
    }
    __DSP_last_task = task;
}

void __DSP_boot_task(DSPTaskInfo *task) {
    __DSP_curr_task = task;
    if (task != NULL) {
        task->state = DSP_TASK_STATE_RUN;
    }
}

void __DSPHandler(__OSInterrupt interrupt, OSContext *context) {
    (void)interrupt;
    (void)context;
}

void __DSP_debug_printf(const char *fmt, ...) {
    (void)fmt;
}

/* ---------------------------------------------------------------- EXI (External Interface) */

void EXIInit(void) {
}

BOOL EXIProbe(s32 chan) {
    (void)chan;
    return FALSE;
}

s32 EXIProbeEx(s32 chan) {
    (void)chan;
    return -1;
}

BOOL EXIAttach(s32 chan, EXICallback extCallback) {
    (void)chan;
    (void)extCallback;
    return FALSE;
}

BOOL EXIDetach(s32 chan) {
    (void)chan;
    return TRUE;
}

BOOL EXILock(s32 chan, u32 dev, EXICallback unlockedCallback) {
    (void)chan;
    (void)dev;
    (void)unlockedCallback;
    return TRUE;
}

BOOL EXIUnlock(s32 chan) {
    (void)chan;
    return TRUE;
}

BOOL EXISelect(s32 chan, u32 dev, u32 freq) {
    (void)chan;
    (void)dev;
    (void)freq;
    return TRUE;
}

BOOL EXIDeselect(s32 chan) {
    (void)chan;
    return TRUE;
}

BOOL EXIImm(s32 chan, void *buf, s32 len, u32 type, EXICallback callback) {
    (void)chan;
    (void)buf;
    (void)len;
    (void)type;
    (void)callback;
    return TRUE;
}

BOOL EXIImmEx(s32 chan, void *buf, s32 len, u32 mode) {
    (void)chan;
    (void)buf;
    (void)len;
    (void)mode;
    return TRUE;
}

BOOL EXIDma(s32 chan, void *buf, s32 len, u32 type, EXICallback callback) {
    (void)chan;
    (void)buf;
    (void)len;
    (void)type;
    (void)callback;
    return TRUE;
}

BOOL EXISync(s32 chan) {
    (void)chan;
    return TRUE;
}

u32 EXIGetState(s32 chan) {
    (void)chan;
    return 0u;
}

s32 EXIGetID(s32 chan, u32 dev, u32 *id) {
    (void)chan;
    (void)dev;
    if (id != NULL) {
        *id = 0u;
    }
    return 0;
}

EXICallback EXISetExiCallback(s32 chan, EXICallback exiCallback) {
    (void)chan;
    (void)exiCallback;
    return NULL;
}

u32 EXIClearInterrupts(s32 chan, BOOL exi, BOOL tc, BOOL ext) {
    (void)chan;
    (void)exi;
    (void)tc;
    (void)ext;
    return 0u;
}

void __OSEnableBarnacle(s32 chan, u32 dev) {
    (void)chan;
    (void)dev;
}

int InitializeUART(u32 baud_rate) {
    (void)baud_rate;
    return 0;
}

s32 WriteUARTN(const void *buf, unsigned long len) {
    (void)buf;
    (void)len;
    return 0;
}

/* ---------------------------------------------------------------- SI (Serial Interface) */

SISteeringControl si_steering_control[4];
u32 si_steering_enabled_bits;

void SIInit(void) {
    memset(si_steering_control, 0, sizeof(si_steering_control));
    si_steering_enabled_bits = 0u;
}

BOOL SIBusy(void) {
    return FALSE;
}

BOOL SIIsChanBusy(s32 chan) {
    (void)chan;
    return FALSE;
}

u32 SIGetStatus(s32 chan) {
    (void)chan;
    return 0u;
}

void SISetCommand(s32 chan, u32 command) {
    (void)chan;
    (void)command;
}

u32 SIGetType(s32 chan) {
    return (chan == 0) ? SI_GC_CONTROLLER : SI_ERROR_NO_RESPONSE;
}

u32 SIGetTypeAsync(s32 chan, SITypeAndStatusCallback callback) {
    u32 type = SIGetType(chan);
    if (callback != NULL) {
        callback(chan, type);
    }
    return type;
}

u32 SIProbe(s32 chan) {
    return SIGetType(chan);
}

u32 SIDecodeType(u32 type) {
    return type;
}

u32 SIEnablePolling(u32 poll) {
    return poll;
}

u32 SIDisablePolling(u32 poll) {
    return poll;
}

BOOL SIEnablePollingInterrupt(BOOL enable) {
    (void)enable;
    return FALSE;
}

BOOL SIGetResponse(s32 chan, void *data) {
    (void)chan;
    (void)data;
    return FALSE;
}

BOOL SIGetResponseRaw(s32 chan) {
    (void)chan;
    return FALSE;
}

BOOL SIRegisterPollingHandler(__OSInterruptHandler handler) {
    (void)handler;
    return TRUE;
}

BOOL SIUnregisterPollingHandler(__OSInterruptHandler handler) {
    (void)handler;
    return TRUE;
}

u32 SISetXY(u32 x, u32 y) {
    (void)x;
    (void)y;
    return 0u;
}

BOOL SITransfer(s32 chan, void *output, u32 outputBytes, void *input, u32 inputBytes,
                SICallback callback, OSTime delay) {
    (void)chan;
    (void)output;
    (void)outputBytes;
    (void)input;
    (void)inputBytes;
    (void)callback;
    (void)delay;
    return FALSE;
}

void SITransferCommands(void) {
}

void SISetSamplingRate(u32 msec) {
    (void)msec;
}

void SIRefreshSamplingRate(void) {
}

uintptr_t SISetSteeringSamplingCallback(uintptr_t callback) {
    (void)callback;
    return 0;
}

void SIControlSteering(u32 channel, u32 command, s32 repeat) {
    (void)channel;
    (void)command;
    (void)repeat;
}

u32 SIReadSteering(u32 channel, SISteeringReport *response) {
    (void)channel;
    if (response != NULL) {
        memset(response, 0, sizeof(*response));
        response->status = -1;
    }
    return SI_ERROR_NO_RESPONSE;
}

s32 SIResetSteeringAsync(u32 channel, void (*callback)(s32, s32)) {
    (void)channel;
    (void)callback;
    return -1;
}

/* ---------------------------------------------------------------- LG (Logitech Steering Wheel) */

void LGInit(void) {
}

void LGExit(void) {
}

s32 LGOpen(s32 index, LGHandle *out) {
    (void)index;
    if (out != NULL) {
        *out = LG_INVALID_HANDLE;
    }
    return LG_ERR_NO_CONTROLLER;
}

s32 LGClose(LGHandle handle) {
    (void)handle;
    return 0;
}

s32 LGRead(LGStatus *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->err = LG_ERR_NO_CONTROLLER;
    }
    return LG_ERR_NO_CONTROLLER;
}

s32 LGDownloadForceEffect(LGHandle handle, u32 *effect_id, const LGForceEffect *params) {
    (void)handle;
    (void)params;
    if (effect_id != NULL) {
        *effect_id = LG_INVALID_EFFECT;
    }
    return LG_ERR_NO_CONTROLLER;
}

s32 LGUpdateForceEffect(u32 effectId, const LGForceEffect *params) {
    (void)effectId;
    (void)params;
    return LG_ERR_NO_CONTROLLER;
}

s32 LGStartForceEffect(u32 effect_id) {
    (void)effect_id;
    return LG_ERR_NO_CONTROLLER;
}

s32 LGStopForceEffect(u32 effect_id) {
    (void)effect_id;
    return LG_ERR_NO_CONTROLLER;
}

s32 LGDestroyForceEffect(u32 effect_id) {
    (void)effect_id;
    return LG_ERR_NO_CONTROLLER;
}
