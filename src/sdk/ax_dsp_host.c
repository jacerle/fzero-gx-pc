/*
 * Native software AX DSP voice mixer & AI DMA bridge (Phase 6).
 *
 * Replaces src/dol/ax/AXOut.c (which uploads DSP microcode to the GameCube DSP hardware).
 * Every 5 ms AX audio frame (160 stereo samples at 32 kHz), mixes all active AXVPB voices
 * (GC DSP ADPCM, PCM16, PCM8) directly from host-backed ARAM, invokes the registered
 * AX user frame callback (sound_ax_frame_callback -> SndUpdate / MIXUpdateSettings),
 * and submits the 32 kHz stereo output via AIInitDMA -> AudioEngine (SDL3 Audio).
 */

#include "sdk/sdk_internal.h"

#include <dol/ai.h>
#include <dolphin/ax.h>
#include <dolphin/os/OSInterrupt.h>

#include <string.h>

#define FZGX_AX_FRAME_SAMPLES 160u
#define FZGX_AX_PB_FORMAT_ADPCM 0x0000u
#define FZGX_AX_PB_FORMAT_PCM16 0x000Au
#define FZGX_AX_PB_FORMAT_PCM8  0x0019u

typedef void (*AXCallback)(void);
extern AIDCallback AIRegisterDMACallback(AIDCallback callback);

static s16 s_ax_out_buf[2][FZGX_AX_FRAME_SAMPLES * 2u];
static u32 s_ax_out_frame;
static AXCallback s_ax_user_callback;
static BOOL s_ax_initialized;

static inline s16 clamp_s16(s32 v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (s16)v;
}

static inline u32 make_u32_addr(u16 hi, u16 lo) {
    return ((u32)hi << 16) | (u32)lo;
}

static inline void store_u32_addr(u16 *hi, u16 *lo, u32 addr) {
    *hi = (u16)(addr >> 16);
    *lo = (u16)(addr & 0xFFFFu);
}

static inline void advance_addr(AXPB *pb, u32 *cur_addr, u32 next_addr,
                                u32 end_addr, u32 loop_addr, BOOL *stopped) {
    if (next_addr > end_addr) {
        if (pb->addr.loopFlag != 0u && loop_addr <= end_addr) {
            *cur_addr = loop_addr;
            if (pb->addr.format == FZGX_AX_PB_FORMAT_ADPCM) {
                pb->adpcm.pred_scale = pb->adpcmLoop.loop_pred_scale;
                pb->adpcm.yn1 = pb->adpcmLoop.loop_yn1;
                pb->adpcm.yn2 = pb->adpcmLoop.loop_yn2;
            }
        } else {
            pb->state = 0u;
            *stopped = TRUE;
            *cur_addr = end_addr;
        }
    } else {
        *cur_addr = next_addr;
    }
}

static inline s16 decode_next_sample(AXPB *pb, const u8 *aram, u32 aram_size,
                                     u32 *cur_addr, u32 end_addr, u32 loop_addr,
                                     BOOL *stopped) {
    u32 addr = *cur_addr;
    u16 fmt = pb->addr.format;

    if (addr > end_addr) {
        if (pb->addr.loopFlag != 0u && loop_addr <= end_addr) {
            addr = loop_addr;
            if (fmt == FZGX_AX_PB_FORMAT_ADPCM) {
                pb->adpcm.pred_scale = pb->adpcmLoop.loop_pred_scale;
                pb->adpcm.yn1 = pb->adpcmLoop.loop_yn1;
                pb->adpcm.yn2 = pb->adpcmLoop.loop_yn2;
            }
        } else {
            pb->state = 0u;
            *stopped = TRUE;
            return 0;
        }
    }

    if (fmt == FZGX_AX_PB_FORMAT_PCM16) {
        u32 byte_off = addr * 2u;
        s16 sample = 0;
        if (byte_off + 2u <= aram_size) {
            sample = (s16)(((u16)aram[byte_off] << 8) | (u16)aram[byte_off + 1u]);
        }
        advance_addr(pb, cur_addr, addr + 1u, end_addr, loop_addr, stopped);
        return sample;
    }

    if (fmt == FZGX_AX_PB_FORMAT_PCM8) {
        s16 sample = 0;
        if (addr < aram_size) {
            sample = (s16)((s16)(s8)aram[addr] << 8);
        }
        advance_addr(pb, cur_addr, addr + 1u, end_addr, loop_addr, stopped);
        return sample;
    }

    /* GameCube DSP 4-bit ADPCM (nibble-addressed: 16 nibbles per 8-byte frame, 2 header + 14 data). */
    if ((addr & 15u) == 0u) {
        u32 hdr_byte = addr >> 1;
        if (hdr_byte < aram_size) {
            pb->adpcm.pred_scale = aram[hdr_byte];
        }
        addr += 2u;
        if (addr > end_addr) {
            if (pb->addr.loopFlag != 0u && loop_addr <= end_addr) {
                addr = loop_addr;
                pb->adpcm.pred_scale = pb->adpcmLoop.loop_pred_scale;
                pb->adpcm.yn1 = pb->adpcmLoop.loop_yn1;
                pb->adpcm.yn2 = pb->adpcmLoop.loop_yn2;
            } else {
                pb->state = 0u;
                *stopped = TRUE;
                *cur_addr = end_addr;
                return 0;
            }
        }
    }

    {
        u32 byte_off = addr >> 1;
        s32 nib = 0;
        u32 pred_scale = pb->adpcm.pred_scale;
        u32 scale = 1u << (pred_scale & 0x0Fu);
        u32 coef_idx = (pred_scale >> 4) & 7u;
        s32 c1 = (s16)pb->adpcm.a[coef_idx][0];
        s32 c2 = (s16)pb->adpcm.a[coef_idx][1];
        s32 yn1 = (s16)pb->adpcm.yn1;
        s32 yn2 = (s16)pb->adpcm.yn2;
        s32 sample;

        if (byte_off < aram_size) {
            u8 b = aram[byte_off];
            nib = (addr & 1u) ? (s32)(b & 0x0Fu) : (s32)(b >> 4);
            if (nib >= 8) {
                nib -= 16;
            }
        }

        sample = ((nib * (s32)scale) << 11) + 1024 + c1 * yn1 + c2 * yn2;
        sample >>= 11;
        sample = clamp_s16(sample);

        pb->adpcm.yn2 = pb->adpcm.yn1;
        pb->adpcm.yn1 = (u16)(s16)sample;
        advance_addr(pb, cur_addr, addr + 1u, end_addr, loop_addr, stopped);
        return (s16)sample;
    }
}

static void mix_single_voice(AXVPB *vpb, const u8 *aram, u32 aram_size,
                             s32 mix_l[FZGX_AX_FRAME_SAMPLES],
                             s32 mix_r[FZGX_AX_FRAME_SAMPLES]) {
    AXPB *pb = &vpb->pb;
    u32 cur_addr;
    u32 end_addr;
    u32 loop_addr;
    u32 ratio;
    u32 frac;
    s32 vol;
    s32 vol_delta;
    s32 vl;
    s32 vr;
    s32 vl_delta;
    s32 vr_delta;
    u32 i;
    BOOL stopped = FALSE;

    if (pb->state == 0u) {
        return;
    }

    cur_addr = make_u32_addr(pb->addr.currentAddressHi, pb->addr.currentAddressLo);
    end_addr = make_u32_addr(pb->addr.endAddressHi, pb->addr.endAddressLo);
    loop_addr = make_u32_addr(pb->addr.loopAddressHi, pb->addr.loopAddressLo);

    if (end_addr == 0u || cur_addr > end_addr) {
        pb->state = 0u;
        return;
    }

    if (pb->srcSelect == 2u) {
        ratio = 0x10000u;
    } else {
        ratio = ((u32)pb->src.ratioHi << 16) | (u32)pb->src.ratioLo;
        if (ratio == 0u) {
            ratio = 0x10000u;
        }
    }
    frac = pb->src.currentAddressFrac;

    vol = (s32)pb->ve.currentVolume;
    vol_delta = (s32)pb->ve.currentDelta;
    vl = (s32)pb->mix.vL;
    vr = (s32)pb->mix.vR;
    vl_delta = (s32)(s16)pb->mix.vDeltaL;
    vr_delta = (s32)(s16)pb->mix.vDeltaR;

    for (i = 0u; i < FZGX_AX_FRAME_SAMPLES; i++) {
        s32 s0;
        s32 s1;
        s32 interp;
        s32 scaled;

        while (frac >= 0x10000u) {
            s16 next_s = decode_next_sample(pb, aram, aram_size, &cur_addr, end_addr, loop_addr, &stopped);
            pb->src.last_samples[0] = pb->src.last_samples[1];
            pb->src.last_samples[1] = pb->src.last_samples[2];
            pb->src.last_samples[2] = pb->src.last_samples[3];
            pb->src.last_samples[3] = (u16)next_s;
            frac -= 0x10000u;
            if (stopped) {
                break;
            }
        }

        if (stopped) {
            break;
        }

        s0 = (s16)pb->src.last_samples[2];
        s1 = (s16)pb->src.last_samples[3];
        interp = s0 + (((s1 - s0) * (s32)frac) >> 16);

        scaled = (interp * vol) >> 15;
        mix_l[i] += (scaled * vl) >> 15;
        mix_r[i] += (scaled * vr) >> 15;

        vol += vol_delta;
        if (vol < 0) vol = 0;
        if (vol > 65535) vol = 65535;

        vl += vl_delta;
        if (vl < 0) vl = 0;
        if (vl > 65535) vl = 65535;

        vr += vr_delta;
        if (vr < 0) vr = 0;
        if (vr > 65535) vr = 65535;

        frac += ratio;
    }

    /* Drain any integer carry left by the final frac += ratio so frame boundaries never drop samples. */
    while (!stopped && frac >= 0x10000u) {
        s16 next_s = decode_next_sample(pb, aram, aram_size, &cur_addr, end_addr, loop_addr, &stopped);
        pb->src.last_samples[0] = pb->src.last_samples[1];
        pb->src.last_samples[1] = pb->src.last_samples[2];
        pb->src.last_samples[2] = pb->src.last_samples[3];
        pb->src.last_samples[3] = (u16)next_s;
        frac -= 0x10000u;
    }

    store_u32_addr(&pb->addr.currentAddressHi, &pb->addr.currentAddressLo, cur_addr);
    pb->src.currentAddressFrac = (u16)(frac & 0xFFFFu);
    pb->ve.currentVolume = (u16)vol;
    pb->ve.currentDelta = 0;
    pb->mix.vL = (u16)vl;
    pb->mix.vDeltaL = 0u;
    pb->mix.vR = (u16)vr;
    pb->mix.vDeltaR = 0u;
}

void fzgx_ax_mix_frame(s16 *out_stereo_160) {
    s32 mix_l[FZGX_AX_FRAME_SAMPLES];
    s32 mix_r[FZGX_AX_FRAME_SAMPLES];
    const u8 *aram = fzgx_ar_get_base();
    u32 aram_size = fzgx_ar_get_size();
    u32 prio;
    u32 i;

    if (out_stereo_160 == NULL) {
        return;
    }

    memset(mix_l, 0, sizeof(mix_l));
    memset(mix_r, 0, sizeof(mix_r));

    for (prio = 1u; prio < 32u; prio++) {
        AXVPB *vpb = __AXGetStackHead(prio);
        while (vpb != NULL) {
            mix_single_voice(vpb, aram, aram_size, mix_l, mix_r);
            vpb = vpb->next;
        }
    }

    for (i = 0u; i < FZGX_AX_FRAME_SAMPLES; i++) {
        out_stereo_160[i * 2u + 0u] = clamp_s16(mix_l[i]);
        out_stereo_160[i * 2u + 1u] = clamp_s16(mix_r[i]);
    }
}

void __AXOutNewFrame(u32 lessDspCycles) {
    (void)lessDspCycles;

    __AXServiceCallbackStack();

    if (s_ax_user_callback != NULL) {
        s_ax_user_callback();
    }

    /* Mix all active AXVPB voices into the next 160-sample (5 ms @ 32 kHz) stereo buffer. */
    fzgx_ax_mix_frame(&s_ax_out_buf[s_ax_out_frame][0]);
    AIInitDMA((uintptr_t)&s_ax_out_buf[s_ax_out_frame][0], sizeof(s_ax_out_buf[0]));
    s_ax_out_frame ^= 1u;
}

void __AXOutAiCallback(void) {
    if (!s_ax_initialized) {
        return;
    }
    __AXOutNewFrame(0u);
}

void __AXOutInit(void) {
    memset(s_ax_out_buf, 0, sizeof(s_ax_out_buf));
    s_ax_out_frame = 0u;
    s_ax_user_callback = NULL;
    s_ax_initialized = TRUE;

    AIRegisterDMACallback(__AXOutAiCallback);
    AIInitDMA((uintptr_t)&s_ax_out_buf[0][0], sizeof(s_ax_out_buf[0]));
    AIStartDMA();
}

void __AXOutQuit(void) {
    BOOL enabled = OSDisableInterrupts();
    s_ax_user_callback = NULL;
    s_ax_initialized = FALSE;
    AIStopDMA();
    OSRestoreInterrupts(enabled);
}

void AXRegisterCallback(AXCallback callback) {
    BOOL enabled = OSDisableInterrupts();
    s_ax_user_callback = callback;
    OSRestoreInterrupts(enabled);
}
