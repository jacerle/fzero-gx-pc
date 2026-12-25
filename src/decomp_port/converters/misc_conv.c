#include "fzgx_port/decomp_host_order.h"

#include "game/game_camera.h"
#include "game/interview_script.h"
#include "game/main_rel/car_fmi.h"
#include "game/rob.h"

#include <string.h>

_Static_assert(sizeof(CarFmi) == 0x320, "CarFmi size mismatch");
_Static_assert(sizeof(CarBurner) == 0x38, "CarBurner size mismatch");
_Static_assert(sizeof(CarJoint) == 0x14, "CarJoint size mismatch");
_Static_assert(sizeof(CameraState) == 0x24, "CameraState size mismatch");
_Static_assert(sizeof(LiveCameraKey) == 0x54, "LiveCameraKey size mismatch");
_Static_assert(sizeof(InterviewCue) == 0x18, "InterviewCue size mismatch");
_Static_assert(sizeof(InterviewScript) == 0x140, "InterviewScript 64-bit size mismatch");
_Static_assert(sizeof(RobLipFrame) == 4, "RobLipFrame size mismatch");

static void swap_u16_at(u8 *b, size_t off) {
    u16 v = fzgx_be16(b + off);
    memcpy(b + off, &v, 2u);
}

static void swap_u32_at(u8 *b, size_t off) {
    u32 v = fzgx_be32(b + off);
    memcpy(b + off, &v, 4u);
}

/* -------------------------------------------------------------------------- */
/* .fmi (CarFmi, 0x320 bytes)                                                 */
/* -------------------------------------------------------------------------- */

void fzgx_fmi_to_host_order(void *fmi_buf) {
    u8 *b = (u8 *)fmi_buf;
    int i, w;

    if (b == NULL) {
        return;
    }
    /* burners[8] at +0x40, each 0x38 bytes: s8 type + 3 pad + 13 floats */
    for (i = 0; i < 8; i++) {
        size_t base = 0x40u + (size_t)i * 0x38u;
        for (w = 0; w < 13; w++) {
            swap_u32_at(b, base + 4u + (size_t)w * 4u);
        }
    }
    /* joints[14] at +0x208, each 0x14 bytes: Vec3 pos (3 floats) + 8 pad */
    for (i = 0; i < 14; i++) {
        size_t base = 0x208u + (size_t)i * 0x14u;
        for (w = 0; w < 3; w++) {
            swap_u32_at(b, base + (size_t)w * 4u);
        }
    }
}

/* -------------------------------------------------------------------------- */
/* cam/livecam_*.bin                                                          */
/* -------------------------------------------------------------------------- */

static void swap_camera_state(u8 *b, size_t off) {
    int w;
    /* u32 flags, Vec3 pos, Vec3 at, f32 pers (8 x 32-bit), s16 roll, u16 pad */
    for (w = 0; w < 8; w++) {
        swap_u32_at(b, off + (size_t)w * 4u);
    }
    swap_u16_at(b, off + 0x20u);
}

void fzgx_livecam_keys_to_host_order(void *buf, u32 count) {
    u8 *b = (u8 *)buf;
    u32 i;
    if (b == NULL) {
        return;
    }
    for (i = 0u; i < count; i++) {
        size_t base = (size_t)i * 0x54u;
        swap_u32_at(b, base + 0x00u); /* duration */
        swap_u32_at(b, base + 0x04u); /* rate */
        swap_camera_state(b, base + 0x08u); /* from */
        swap_camera_state(b, base + 0x2Cu); /* to */
        swap_u16_at(b, base + 0x50u); /* ease_mode */
    }
}

void fzgx_livecam_records_to_host_order(void *buf, u32 count) {
    u8 *b = (u8 *)buf;
    u32 i;
    if (b == NULL) {
        return;
    }
    for (i = 0u; i < count; i++) {
        size_t base = (size_t)i * 0x28u;
        int w;
        /* u32 point_index + Vec3 pos + Vec3 target_pos (7 x 32-bit) */
        for (w = 0; w < 7; w++) {
            swap_u32_at(b, base + (size_t)w * 4u);
        }
        swap_u16_at(b, base + 0x1Cu); /* roll */
        swap_u32_at(b, base + 0x20u); /* pers */
        /* +0x24 u8 kind */
    }
}

void fzgx_livecam_balls_to_host_order(void *buf, u32 count) {
    u8 *b = (u8 *)buf;
    u32 i;
    if (b == NULL) {
        return;
    }
    for (i = 0u; i < count * 3u; i++) {
        swap_u32_at(b, (size_t)i * 4u);
    }
}

/* -------------------------------------------------------------------------- */
/* dlg/*_int*.bin (16 InterviewScript records + subtitle strings)             */
/* -------------------------------------------------------------------------- */

#define FZGX_INTERVIEW_DISK_REC_SIZE 0x138u
#define FZGX_INTERVIEW_HOST_REC_SIZE 0x140u
#define FZGX_INTERVIEW_REC_COUNT     16u
#define FZGX_INTERVIEW_DELTA         ((FZGX_INTERVIEW_HOST_REC_SIZE - FZGX_INTERVIEW_DISK_REC_SIZE) * FZGX_INTERVIEW_REC_COUNT)

void fzgx_interview_scripts_to_host_order(void *buf, size_t raw_size) {
    u8 *b = (u8 *)buf;
    size_t disk_table_bytes = FZGX_INTERVIEW_DISK_REC_SIZE * FZGX_INTERVIEW_REC_COUNT;
    size_t host_table_bytes = FZGX_INTERVIEW_HOST_REC_SIZE * FZGX_INTERVIEW_REC_COUNT;
    int i;

    if (b == NULL || raw_size < disk_table_bytes) {
        return;
    }

    /* Shift trailing string pool up by +0x80 bytes to make room for 64-bit InterviewScript[16]. */
    if (raw_size > disk_table_bytes) {
        memmove(b + host_table_bytes, b + disk_table_bytes, raw_size - disk_table_bytes);
    }

    /* Unpack backwards (15 down to 0) so source and destination never clobber unread records. */
    for (i = (int)FZGX_INTERVIEW_REC_COUNT - 1; i >= 0; i--) {
        const u8 *s = b + (size_t)i * FZGX_INTERVIEW_DISK_REC_SIZE;
        InterviewScript dst;
        u32 raw_f;
        u32 text_off;
        int c;

        memset(&dst, 0, sizeof(dst));
        dst.unread_leading_half = (s16)fzgx_be16(s + 0x00u);
        dst.question_talk_frame = (s16)fzgx_be16(s + 0x02u);
        dst.raise_mike_frame = (s16)fzgx_be16(s + 0x04u);
        dst.answer_talk_frame = (s16)fzgx_be16(s + 0x06u);
        for (c = 0; c < 5; c++) {
            const u8 *cs = s + 0x08u + (size_t)c * 0x18u;
            dst.cues[c].frame = (s16)fzgx_be16(cs + 0x00u);
            memcpy(dst.cues[c].motion, cs + 0x02u, 0x12u);
            raw_f = fzgx_be32(cs + 0x14u);
            memcpy(&dst.cues[c].blend_time, &raw_f, 4u);
        }
        raw_f = fzgx_be32(s + 0x80u);
        memcpy(&dst.wait_blend_time, &raw_f, 4u);
        dst.reply_talk_frame = (s16)fzgx_be16(s + 0x84u);
        memcpy(dst.reply_talk, s + 0x86u, 0x10u);
        dst.lower_mike_frame = (s16)fzgx_be16(s + 0x96u);
        dst.closing_talk_frame = (s16)fzgx_be16(s + 0x98u);
        memcpy(dst.closing_talk, s + 0x9Au, 0x12u);
        raw_f = fzgx_be32(s + 0xACu);
        memcpy(&dst.unread_float_a, &raw_f, 4u);
        raw_f = fzgx_be32(s + 0xB0u);
        memcpy(&dst.unread_float_b, &raw_f, 4u);
        memcpy(dst.question, s + 0xB4u, 0x80u);
        text_off = fzgx_be32(s + 0x134u);
        /* Adjust offset for the +0x80 shift; interview_load_scripts adds (uintptr_t)p afterwards. */
        dst.text = (u8 *)(uintptr_t)(text_off + (u32)FZGX_INTERVIEW_DELTA);

        memcpy(b + (size_t)i * FZGX_INTERVIEW_HOST_REC_SIZE, &dst, sizeof(dst));
    }
}

/* -------------------------------------------------------------------------- */
/* .ltt (RobLipFile: count + reversed-bitfield RobLipFrame[])                 */
/* -------------------------------------------------------------------------- */

void fzgx_ltt_to_host_order(void *ltt_buf) {
    u8 *b = (u8 *)ltt_buf;
    u32 raw_count;
    u32 count;
    u32 i;

    if (b == NULL) {
        return;
    }
    memcpy(&raw_count, b, 4u);
    if (raw_count == 0u || (raw_count & 0x0000FFFFu) != 0u) {
        return; /* already host order or empty */
    }
    count = fzgx_bswap32(raw_count);
    memcpy(b, &count, 4u);

    for (i = 0u; i < count; i++) {
        u32 be_word = fzgx_be32(b + 4u + (size_t)i * 4u);
        RobLipFrame f;
        f.vowel = (be_word >> 29) & 0x7u;
        f.volume = be_word & 0x1FFFFFFFu;
        memcpy(b + 4u + (size_t)i * 4u, &f, 4u);
    }
}

/* -------------------------------------------------------------------------- */
/* snd/normal_se/PACK* (SndFileHeader / SndBank / SndFileChunk)               */
/* -------------------------------------------------------------------------- */

#define FZGX_GCAX_MAGIC 0x67636178u /* 'gcax' */
#define FZGX_DTPK_MAGIC 0x4454504Bu /* 'DTPK' */
#define FZGX_TBLD_MAGIC 0x54424C44u /* 'TBLD' */
#define FZGX_PCMD_MAGIC 0x50434D44u /* 'PCMD' */

static void swap_snd_note(u8 *note, const u8 *bank_end) {
    if (note + 0x30u > bank_end) {
        return;
    }
    swap_u16_at(note, 0x02u); /* sample */
    swap_u16_at(note, 0x0Cu); /* attackRate */
    swap_u16_at(note, 0x0Eu); /* decayRate */
    swap_u16_at(note, 0x10u); /* sustainLevel */
    swap_u16_at(note, 0x12u); /* releaseRate */
    swap_u32_at(note, 0x20u); /* pitchLfoRate */
    swap_u32_at(note, 0x24u); /* volLfoRate */
    swap_u16_at(note, 0x28u); /* pitchModDepth */
    swap_u16_at(note, 0x2Au); /* volModDepth */
}

static u32 snd_fx_type_bytes(u32 fx_type) {
    switch (fx_type) {
    case 0u: return 20u; /* SND_FX_REVERB_STD */
    case 1u: return 24u; /* SND_FX_REVERB_HI */
    case 2u: return 12u; /* SND_FX_CHORUS */
    case 3u: return 36u; /* SND_FX_DELAY */
    case 4u: return 20u; /* SND_FX_REVERB_HI_DPL2 */
    default: return 0u;
    }
}

static void swap_snd_program(const u8 *bank, u8 *prog, const u8 *bank_end,
                             u32 *swapped_progs, size_t *swapped_count, size_t swapped_cap) {
    u32 prog_rel;
    u8 mode;
    u32 l;
    size_t s;
    u16 layer_offs[4];

    if (prog < bank || prog + 16u > bank_end) {
        return;
    }

    prog_rel = (u32)(prog - bank);
    for (s = 0u; s < *swapped_count; s++) {
        if (swapped_progs[s] == prog_rel) {
            return;
        }
    }
    if (*swapped_count < swapped_cap) {
        swapped_progs[(*swapped_count)++] = prog_rel;
    }

    mode = prog[0];
    /* ((u16*)prog)[4..7] are 4 layer offsets relative to prog */
    for (l = 0u; l < 4u; l++) {
        swap_u16_at(prog, 8u + l * 2u);
        memcpy(&layer_offs[l], prog + 8u + l * 2u, 2u);
    }

    for (l = 0u; l < 4u; l++) {
        u16 loff = layer_offs[l];
        u32 prev;
        int seen = 0;
        if (loff == 0u || prog + loff + 0x20u > bank_end) {
            continue;
        }
        for (prev = 0u; prev < l; prev++) {
            if (layer_offs[prev] == loff) {
                seen = 1;
                break;
            }
        }
        if (seen) {
            continue;
        }

        {
            u8 *layer = prog + loff;
            u16 ncount;
            swap_u16_at(layer, 0x00u); /* SndLayer.count */
            memcpy(&ncount, layer, 2u);

            if (mode == 1u) {
                /* mode 1: u8 min (+0x20), u8 max (+0x21), u16 offs[max - min + 1] (+0x22) */
                if (layer + 0x22u <= bank_end) {
                    u8 min_k = layer[0x20u];
                    u8 max_k = layer[0x21u];
                    if (max_k >= min_k) {
                        u32 span = (u32)(max_k - min_k) + 1u;
                        u32 d;
                        for (d = 0u; d < span; d++) {
                            size_t noff_pos = 0x22u + (size_t)d * 2u;
                            if (layer + noff_pos + 2u > bank_end) {
                                span = d;
                                break;
                            }
                            swap_u16_at(layer, noff_pos);
                        }
                        for (d = 0u; d < span; d++) {
                            u16 noff;
                            u32 pd;
                            int nseen = 0;
                            memcpy(&noff, layer + 0x22u + (size_t)d * 2u, 2u);
                            if (noff == 0u || layer + noff + 0x30u > bank_end) {
                                continue;
                            }
                            for (pd = 0u; pd < d; pd++) {
                                u16 prev_noff;
                                memcpy(&prev_noff, layer + 0x22u + (size_t)pd * 2u, 2u);
                                if (prev_noff == noff) {
                                    nseen = 1;
                                    break;
                                }
                            }
                            if (!nseen) {
                                swap_snd_note(layer + noff, bank_end);
                            }
                        }
                    }
                }
            } else {
                /* mode 0 and mode 2: inline SndNote[0..count] starting at layer + 0x20 (&layer->min) */
                u32 n;
                for (n = 0u; n <= (u32)ncount; n++) {
                    u8 *note = layer + 0x20u + (size_t)n * 0x30u;
                    if (note + 0x30u > bank_end) {
                        break;
                    }
                    swap_snd_note(note, bank_end);
                }
            }
        }
    }
}

static void swap_snd_bank_sections(u8 *bank, size_t bank_size) {
    const u8 *bank_end = bank + bank_size;
    u32 list_off, prog_off, level_off, seq_off, common_off, track_off, fx_off, wave_off;
    u16 list_hdr;
    u32 list_count;
    u32 swapped_progs[1024];
    size_t swapped_prog_count = 0u;
    size_t i;

    if (bank_size < 0x40u) {
        return;
    }

    for (i = 0u; i < 7u; i++) {
        swap_u32_at(bank, 0x18u + i * 4u);
    }
    swap_u32_at(bank, 0x38u); /* waveOffset */
    swap_u16_at(bank, 0x3Cu); /* list[0]: high byte = selectable list count */
    swap_u16_at(bank, 0x3Eu); /* list[1]: default list offset */

    memcpy(&list_hdr, bank + 0x3Cu, 2u);
    list_count = (u32)(list_hdr >> 8);
    for (i = 0u; i < (size_t)list_count; i++) {
        size_t pos = 0x40u + i * 2u; /* list[2 + i] */
        if (pos + 2u > bank_size) {
            break;
        }
        swap_u16_at(bank, pos);
    }

    memcpy(&list_off,   bank + 0x18u, 4u);
    memcpy(&prog_off,   bank + 0x1Cu, 4u);
    memcpy(&level_off,  bank + 0x20u, 4u);
    memcpy(&seq_off,    bank + 0x24u, 4u);
    memcpy(&common_off, bank + 0x28u, 4u);
    memcpy(&track_off,  bank + 0x2Cu, 4u);
    memcpy(&fx_off,     bank + 0x30u, 4u);
    memcpy(&wave_off,   bank + 0x38u, 4u);
    (void)list_off;
    (void)level_off;

    /* 1. FX table (fxOffset): u32 count, u32 offsets[count + 1] */
    if (fx_off != 0u && fx_off + 4u <= bank_size) {
        u8 *fx = bank + fx_off;
        u32 count;
        swap_u32_at(fx, 0u);
        memcpy(&count, fx, 4u);
        if (count < 256u) {
            for (i = 0u; i <= (size_t)count; i++) {
                u32 rec_off;
                size_t j;
                int seen = 0;
                if (fx + (i + 1u) * 4u + 4u > bank_end) {
                    break;
                }
                swap_u32_at(fx, (i + 1u) * 4u);
                memcpy(&rec_off, fx + (i + 1u) * 4u, 4u);
                for (j = 0u; j < i; j++) {
                    u32 prev_off;
                    memcpy(&prev_off, fx + (j + 1u) * 4u, 4u);
                    if (prev_off == rec_off) {
                        seen = 1;
                        break;
                    }
                }
                if (!seen && rec_off != 0u && fx + rec_off + 4u <= bank_end) {
                    u8 *rec = fx + rec_off;
                    u32 hdr;
                    u32 aux_a_bytes;
                    u32 aux_b_bytes;
                    u32 words;
                    u32 w;
                    swap_u32_at(rec, 0u);
                    memcpy(&hdr, rec, 4u);
                    aux_a_bytes = snd_fx_type_bytes((hdr >> 24) & 0xFFu);
                    aux_b_bytes = snd_fx_type_bytes((hdr >> 16) & 0xFFu);
                    words = 1u + (aux_a_bytes + aux_b_bytes) / 4u;
                    if (words > 19u) {
                        words = 19u;
                    }
                    for (w = 1u; w < words; w++) {
                        if (rec + (size_t)w * 4u + 4u > bank_end) {
                            break;
                        }
                        swap_u32_at(rec, (size_t)w * 4u);
                    }
                }
            }
        }
    }

    /* 2. Sequence table (seqOffset): u8 count, then (count + 1) u32 entries (cmd_hi16 | rec_off16) */
    if (seq_off != 0u && seq_off + 4u <= bank_size) {
        u8 *seq = bank + seq_off;
        u32 count = seq[0];
        for (i = 0u; i <= (size_t)count; i++) {
            u32 entry;
            u32 rec_off;
            size_t j;
            int seen = 0;
            if (seq + 4u + i * 4u + 4u > bank_end) {
                break;
            }
            swap_u32_at(seq, 4u + i * 4u);
            memcpy(&entry, seq + 4u + i * 4u, 4u);
            rec_off = entry & 0xFFFFu;
            for (j = 0u; j < i; j++) {
                u32 prev_entry;
                memcpy(&prev_entry, seq + 4u + j * 4u, 4u);
                if ((prev_entry & 0xFFFFu) == rec_off) {
                    seen = 1;
                    break;
                }
            }
            if (!seen && rec_off != 0u && seq + rec_off + 4u <= bank_end) {
                u8 *rec = seq + rec_off;
                u32 sub_count = rec[0];
                u32 s;
                for (s = 0u; s <= sub_count; s++) {
                    if (rec + 4u + (size_t)s * 4u + 4u > bank_end) {
                        break;
                    }
                    swap_u32_at(rec, 4u + (size_t)s * 4u);
                }
            }
        }
    }

    /* 3. Track table (trackOffset): u8 count (at byte 0), u32 offsets[count + 1], each record has SndRegions */
    if (track_off != 0u && track_off + 4u <= bank_size) {
        u8 *trk = bank + track_off;
        u32 count = trk[0];
        for (i = 0u; i <= (size_t)count; i++) {
            u32 rec_off;
            size_t j;
            int seen = 0;
            if (trk + (i + 1u) * 4u + 4u > bank_end) {
                break;
            }
            swap_u32_at(trk, (i + 1u) * 4u);
            memcpy(&rec_off, trk + (i + 1u) * 4u, 4u);
            for (j = 0u; j < i; j++) {
                u32 prev_off;
                memcpy(&prev_off, trk + (j + 1u) * 4u, 4u);
                if (prev_off == rec_off) {
                    seen = 1;
                    break;
                }
            }
            if (!seen && rec_off != 0u && trk + rec_off + 8u <= bank_end) {
                u8 *rec = trk + rec_off;
                u32 last_reg = rec[0];
                u8 *reg = rec + 8u;
                u32 r;
                for (r = 0u; r <= last_reg && reg + 0x18u <= bank_end; r++) {
                    u32 reg_size = reg[0];
                    const u8 *reg_end = (reg_size >= 0x18u && reg + reg_size <= bank_end)
                                            ? (reg + reg_size)
                                            : bank_end;
                    u8 *zone_base = reg + 0x0Cu; /* SndRegion.zone[0] */
                    u32 z;
                    swap_u16_at(reg, 2u); /* SndRegion.sample */
                    for (z = 0u; z < 6u; z++) {
                        u32 zcnt = zone_base[z * 2u];
                        u32 zoff = zone_base[z * 2u + 1u];
                        u32 k;
                        if (z == 3u) {
                            /* SndPitchZone (6 bytes): u8 key, u8 pad, u16 val, s16 slope */
                            for (k = 0u; k < zcnt; k++) {
                                size_t pos = (size_t)zoff + (size_t)k * 6u;
                                if (zone_base + pos + 6u <= reg_end) {
                                    swap_u16_at(zone_base, pos + 2u);
                                    swap_u16_at(zone_base, pos + 4u);
                                }
                            }
                        } else {
                            /* SndZone (4 bytes): u8 key, u8 val, s16 slope */
                            for (k = 0u; k < zcnt; k++) {
                                size_t pos = (size_t)zoff + (size_t)k * 4u;
                                if (zone_base + pos + 4u <= reg_end) {
                                    swap_u16_at(zone_base, pos + 2u);
                                }
                            }
                        }
                    }
                    if (reg_size < 0x18u) {
                        break;
                    }
                    reg += reg_size;
                }
            }
        }
    }

    /* 4. Wave table (waveOffset): u32 last_index, followed by SndWave[0..last_index] (0x44 bytes each) */
    if (wave_off != 0u && wave_off + 4u <= bank_size) {
        u8 *wav = bank + wave_off;
        u32 count;
        swap_u32_at(wav, 0u);
        memcpy(&count, wav, 4u);
        if (count < 4096u) {
            for (i = 0u; i <= (size_t)count; i++) {
                u8 *w = wav + 4u + i * 0x44u;
                u32 c;
                if (w + 0x44u > bank_end) {
                    break;
                }
                swap_u32_at(w, 0x00u); /* offset */
                swap_u32_at(w, 0x04u); /* loop_start */
                swap_u32_at(w, 0x08u); /* loop_end */
                for (c = 0u; c < 23u; c++) {
                    /* coef[16], gain, ps, yn1, yn2, loop_ps, loop_yn1, loop_yn2 */
                    swap_u16_at(w, 0x0Cu + (size_t)c * 2u);
                }
                swap_u16_at(w, 0x3Cu); /* rate */
                swap_u32_at(w, 0x40u); /* offset2 */
            }
        }
    }

    /* 5. Common program (commonOffset) and 2-level program table (programOffset) */
    if (common_off != 0u && common_off + 16u <= bank_size) {
        swap_snd_program(bank, bank + common_off, bank_end,
                         swapped_progs, &swapped_prog_count, 1024u);
    }
    if (prog_off != 0u && prog_off + 4u <= bank_size) {
        u8 *plist = bank + prog_off;
        u16 raw_part_hdr;
        u32 part_count;
        swap_u16_at(plist, 0u);
        memcpy(&raw_part_hdr, plist, 2u);
        part_count = (u32)(raw_part_hdr >> 8);
        for (i = 0u; i <= (size_t)part_count; i++) {
            u16 part_off;
            size_t j;
            int seen_part = 0;
            if (plist + (i + 1u) * 2u + 2u > bank_end) {
                break;
            }
            swap_u16_at(plist, (i + 1u) * 2u);
            memcpy(&part_off, plist + (i + 1u) * 2u, 2u);
            for (j = 0u; j < i; j++) {
                u16 prev_part_off;
                memcpy(&prev_part_off, plist + (j + 1u) * 2u, 2u);
                if (prev_part_off == part_off) {
                    seen_part = 1;
                    break;
                }
            }
            if (!seen_part && part_off != 0u && plist + part_off + 4u <= bank_end) {
                u8 *part = plist + part_off;
                u16 raw_prog_hdr;
                u32 prog_count;
                u32 p;
                swap_u16_at(part, 0u);
                memcpy(&raw_prog_hdr, part, 2u);
                prog_count = (u32)(raw_prog_hdr >> 8);
                for (p = 0u; p <= prog_count; p++) {
                    u16 po;
                    if (part + ((size_t)p + 1u) * 2u + 2u > bank_end) {
                        break;
                    }
                    swap_u16_at(part, ((size_t)p + 1u) * 2u);
                    memcpy(&po, part + ((size_t)p + 1u) * 2u, 2u);
                    if (po != 0u && part + po + 16u <= bank_end) {
                        swap_snd_program(bank, part + po, bank_end,
                                         swapped_progs, &swapped_prog_count, 1024u);
                    }
                }
            }
        }
    }
}

void fzgx_snd_pack_to_host_order(void *pack_buf, size_t size) {
    u8 *b = (u8 *)pack_buf;
    u32 raw_magic;
    u32 bank_data_size;
    size_t i;
    size_t pcmd_off;

    if (b == NULL || (size != 0u && size < 0xD8u)) {
        return;
    }
    memcpy(&raw_magic, b, 4u);
    if (raw_magic == FZGX_GCAX_MAGIC) {
        return; /* already host order */
    }
    if (fzgx_bswap32(raw_magic) != FZGX_GCAX_MAGIC) {
        return;
    }

    /* SndFileHeader (USA/JPN): magic, type, version */
    swap_u32_at(b, 0x00u);
    swap_u32_at(b, 0x04u);
    swap_u32_at(b, 0x08u);

    /* Area-size table: 32 x u32 at +0x20 */
    for (i = 0u; i < 32u; i++) {
        swap_u32_at(b, 0x20u + i * 4u);
    }

    /* TBLD chunk header at +0xA0..+0xD7 */
    swap_u32_at(b, 0xA4u); /* tableMagic ('TBLD') */
    swap_u32_at(b, 0xACu); /* bankDataSize */
    swap_u32_at(b, 0xC0u); /* bankAreaSize */
    swap_u32_at(b, 0xC4u); /* tableLoadedId */
    swap_u32_at(b, 0xD0u); /* tableCopiedWordA */
    swap_u32_at(b, 0xD4u); /* tableCopiedWordB */

    memcpy(&bank_data_size, b + 0xACu, 4u);

    /* SndBank begins at +0xC0 (off = 0xA0 + 0x20 in SndLoadBank). */
    if (bank_data_size >= 0x40u && (size == 0u || 0xC0u + bank_data_size <= size)) {
        swap_snd_bank_sections(b + 0xC0u, bank_data_size);
    }

    /* Optional PCMD SndFileChunk immediately after bank data */
    pcmd_off = 0xC0u + (size_t)bank_data_size;
    if (size == 0u || pcmd_off + 0x24u <= size) {
        if (fzgx_be32(b + pcmd_off + 4u) == FZGX_PCMD_MAGIC) {
            swap_u32_at(b, pcmd_off + 0x00u); /* magic */
            swap_u32_at(b, pcmd_off + 0x04u); /* type ('PCMD') */
            swap_u32_at(b, pcmd_off + 0x0Cu); /* size */
            swap_u32_at(b, pcmd_off + 0x20u); /* waveAreaSize */
        }
    }
}
