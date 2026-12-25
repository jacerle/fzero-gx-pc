#include "fzgx_port/decomp_host_order.h"

#include "game/game_progress.h"
#include "game/machine_record.h"
#include "game/main_rel/ghost_types.h"
#include "game/memcard_request.h"
#include "game/save_data.h"

#include <string.h>

_Static_assert(sizeof(SaveData) == 0x59E0, "SaveData size mismatch");
_Static_assert(sizeof(GameProgress) == 0x5360, "GameProgress size mismatch");
_Static_assert(sizeof(MachineRecord) == 0x81C0, "MachineRecord size mismatch");
_Static_assert(sizeof(GhostHeader) == 0x28, "GhostHeader size mismatch");
_Static_assert(sizeof(GhostFrame) == 0x10, "GhostFrame size mismatch");
_Static_assert(sizeof(GhostData) == 0x3EA8, "GhostData size mismatch");

static void bswap16_at(u8 *b, size_t off) {
    u16 v;
    memcpy(&v, b + off, 2u);
    v = fzgx_bswap16(v);
    memcpy(b + off, &v, 2u);
}

static void bswap32_at(u8 *b, size_t off) {
    u32 v;
    memcpy(&v, b + off, 4u);
    v = fzgx_bswap32(v);
    memcpy(b + off, &v, 4u);
}

static void bswap64_at(u8 *b, size_t off) {
    u64 v;
    memcpy(&v, b + off, 8u);
    v = fzgx_bswap64(v);
    memcpy(b + off, &v, 8u);
}

/* -------------------------------------------------------------------------- */
/* GameProgress (0x5360 bytes) — involution (BE <-> LE)                       */
/* -------------------------------------------------------------------------- */

static void bswap_time_record(u8 *b, size_t off) {
    bswap32_at(b, off + 0x00u); /* time */
    bswap32_at(b, off + 0x04u); /* lap */
    bswap16_at(b, off + 0x18u); /* speed */
}

void fzgx_game_progress_bswap(void *gp_buf) {
    u8 *b = (u8 *)gp_buf;
    int i, j, k;

    if (b == NULL) {
        return;
    }

    /* 6 x u64 at +0x00..+0x2F */
    for (i = 0; i < 6; i++) {
        bswap64_at(b, (size_t)i * 8u);
    }
    /* 3 x u64 at +0x48..+0x5F */
    for (i = 0; i < 3; i++) {
        bswap64_at(b, 0x48u + (size_t)i * 8u);
    }
    /* u32 scramble_key at +0x60 */
    bswap32_at(b, 0x60u);

    /* StoryRecord story[3] at +0x64 (each 0x30 bytes) */
    for (i = 0; i < 3; i++) {
        size_t s = 0x64u + (size_t)i * 0x30u;
        bswap16_at(b, s + 0x00u);
        bswap16_at(b, s + 0x02u);
        bswap16_at(b, s + 0x04u);
        bswap16_at(b, s + 0x06u);
        for (j = 0; j < 10; j++) {
            bswap16_at(b, s + 0x08u + (size_t)j * 4u + 2u); /* StoryTime.ms */
        }
    }

    /* u32 cleared_word at +0xF4 */
    bswap32_at(b, 0xF4u);

    /* CourseRecords courses[8][6] at +0xF8 (48 * 0x180 bytes) */
    for (i = 0; i < 8 * 6; i++) {
        size_t c = 0xF8u + (size_t)i * 0x180u;
        for (k = 0; k < 11; k++) { /* ranking[10] + best_lap */
            bswap_time_record(b, c + (size_t)k * 0x20u);
        }
        bswap16_at(b, c + 0x160u); /* max_speed */
    }

    /* 8 x u32 at +0x48F8..+0x4917 */
    for (i = 0; i < 8; i++) {
        bswap32_at(b, 0x48F8u + (size_t)i * 4u);
    }

    /* ProgressExtra.questions_asked[41] at +0x4B5C + 0x0A = +0x4B66 */
    for (i = 0; i < 41; i++) {
        bswap16_at(b, 0x4B66u + (size_t)i * 2u);
    }
}

/* -------------------------------------------------------------------------- */
/* SaveData (0x59E0 bytes) — involution (BE <-> LE)                           */
/* Note: SaveData.scrambled is left untouched (swapped in scramble/unscramble)*/
/* -------------------------------------------------------------------------- */

void fzgx_save_data_bswap(void *save_buf) {
    u8 *b = (u8 *)save_buf;
    int i, j;

    if (b == NULL) {
        return;
    }

    bswap16_at(b, 0x0000u); /* card_serial_32 */
    bswap16_at(b, 0x0006u); /* card_serial_48 */

    /* PadConfig pad_cfg[4][3] at +0x0050 (12 entries * 0x1C bytes) */
    for (i = 0; i < 12; i++) {
        size_t p = 0x0050u + (size_t)i * 0x1Cu;
        for (j = 0; j < 4; j++) {
            bswap16_at(b, p + (size_t)j * 2u); /* axis_bindings[4] */
        }
        for (j = 0; j < 5; j++) {
            bswap32_at(b, p + 0x08u + (size_t)j * 4u); /* button_bindings[5] */
        }
    }

    bswap16_at(b, 0x01A0u); /* card_serial_0 */
    bswap16_at(b, 0x5520u); /* card_serial_16 */

    /* SaveRaceSelect at +0x55C2 (unaligned +2 offset) */
    bswap32_at(b, 0x55C2u); /* timestamp */
    for (i = 0; i < 4; i++) {
        size_t p = 0x55C2u + 0x0Eu + (size_t)i * 0x20u;
        bswap16_at(b, p + 0x00u); /* copied_halfword */
        bswap16_at(b, p + 0x02u); /* car */
    }
}

/* -------------------------------------------------------------------------- */
/* MachineRecord (0x81C0 bytes) — involution (BE <-> LE)                      */
/* -------------------------------------------------------------------------- */

void fzgx_machine_record_bswap(void *rec_buf) {
    u8 *b = (u8 *)rec_buf;
    int i, w;

    if (b == NULL) {
        return;
    }

    bswap32_at(b, 0x0000u); /* flags */

    /* MachineEmblem emblems[4] at +0x0020 (each 0x2060 bytes) */
    for (i = 0; i < 4; i++) {
        size_t e = 0x0020u + (size_t)i * 0x2060u;
        bswap16_at(b, e + 0x00u); /* part */
        bswap32_at(b, e + 0x04u); /* flags */
        bswap16_at(b, e + 0x08u); /* rot.x */
        bswap16_at(b, e + 0x0Au); /* rot.y */
        bswap16_at(b, e + 0x0Cu); /* rot.z */
        bswap32_at(b, e + 0x10u); /* facing_mask_scale */
        bswap32_at(b, e + 0x14u); /* facing_mask_offset */
        for (w = 0; w < 6; w++) {
            bswap32_at(b, e + 0x28u + (size_t)w * 4u); /* EmblemView (eye + target) */
        }
        bswap32_at(b, e + 0x40u); /* size_x */
        bswap32_at(b, e + 0x44u); /* size_y */
    }

    /* MachinePart parts[3] at +0x81A4 (each 0x08 bytes) */
    for (i = 0; i < 3; i++) {
        bswap32_at(b, 0x81A4u + (size_t)i * 8u + 4u); /* colors[0] */
    }
}

/* -------------------------------------------------------------------------- */
/* GhostHeader (0x28), GhostFrame (0x10), GhostData (0x3EA8)                  */
/* -------------------------------------------------------------------------- */

void fzgx_ghost_header_bswap(void *hdr_buf) {
    u8 *b = (u8 *)hdr_buf;
    if (b == NULL) {
        return;
    }
    bswap16_at(b, 0x18u); /* frame_num */
    bswap32_at(b, 0x1Cu); /* total_time.frames */
    bswap32_at(b, 0x20u); /* total_time.frac */
    bswap16_at(b, 0x26u); /* total_time.ms */
}

void fzgx_ghost_frames_bswap(void *frames_buf, u32 count) {
    u8 *b = (u8 *)frames_buf;
    u32 i;
    if (b == NULL) {
        return;
    }
    for (i = 0u; i < count; i++) {
        size_t f = (size_t)i * 0x10u;
        bswap16_at(b, f + 0x04u); /* yaw */
        bswap16_at(b, f + 0x06u); /* lap_progress */
        bswap32_at(b, f + 0x08u); /* pos_packed[0] */
        bswap32_at(b, f + 0x0Cu); /* pos_packed[1] */
    }
}

void fzgx_ghost_data_bswap(void *ghost_buf) {
    u8 *b = (u8 *)ghost_buf;
    if (b == NULL) {
        return;
    }
    fzgx_ghost_header_bswap(b);
    fzgx_ghost_frames_bswap(b + 0x28u, GHOST_MAX_FRAMES);
}

/* -------------------------------------------------------------------------- */
/* Memory card payload dispatcher (Dolphin-compatible big-endian .gci)        */
/* -------------------------------------------------------------------------- */

void fzgx_memcard_payload_bswap(u8 file_type, void *payload, size_t payload_size) {
    u8 *b = (u8 *)payload;
    if (b == NULL) {
        return;
    }
    switch (file_type) {
    case MEMCARD_FILE_GAME:
        if (payload_size >= sizeof(SaveData)) {
            fzgx_save_data_bswap(b);
        }
        break;
    case MEMCARD_FILE_GHOST:
        if (payload_size >= sizeof(GhostData)) {
            fzgx_ghost_data_bswap(b);
        } else if (payload_size >= sizeof(GhostHeader)) {
            fzgx_ghost_header_bswap(b);
        }
        break;
    case MEMCARD_FILE_GARAGE: {
        size_t off;
        for (off = 0u; off + sizeof(MachineRecord) <= payload_size; off += sizeof(MachineRecord)) {
            fzgx_machine_record_bswap(b + off);
        }
        break;
    }
    default:
        /* MEMCARD_FILE_EMBLEM (raw GX pixels), MEMCARD_FILE_REPLAY (byte bitstream), DEBUG */
        break;
    }
}
