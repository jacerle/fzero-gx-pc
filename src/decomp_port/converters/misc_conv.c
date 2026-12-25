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

    /* SndBank header begins at +0xC0 (off = 0xA0 + 0x20 in SndLoadBank).
     * Bank offset table at +0x18..+0x3B inside SndBank: 7 u32 offsets, 4 pad, waveOffset, u16 list[2]. */
    if (bank_data_size >= 0x40u && (size == 0u || 0xC0u + 0x40u <= size)) {
        size_t bank = 0xC0u;
        for (i = 0u; i < 7u; i++) {
            swap_u32_at(b, bank + 0x18u + i * 4u);
        }
        swap_u32_at(b, bank + 0x38u); /* waveOffset */
        swap_u16_at(b, bank + 0x3Cu); /* list[0] */
        swap_u16_at(b, bank + 0x3Eu); /* list[1] */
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
