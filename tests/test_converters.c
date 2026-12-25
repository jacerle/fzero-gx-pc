#include "fzgx_port/decomp_host_order.h"

#include "dol/av_material.h"
#include "dol/av_model.h"
#include "dol/av_model_archive.h"
#include "game/course_data.h"
#include "game/game_camera.h"
#include "game/game_progress.h"
#include "game/interview_script.h"
#include "game/machine_record.h"
#include "game/main_rel/car_fmi.h"
#include "game/main_rel/ghost_types.h"
#include "game/memcard_request.h"
#include "game/rob.h"
#include "game/save_data.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

void fzgx_test_converters(void);

static void put_be16(u8 *p, u16 v) {
    p[0] = (u8)((v >> 8) & 0xFFu);
    p[1] = (u8)(v & 0xFFu);
}

static void put_be32(u8 *p, u32 v) {
    p[0] = (u8)((v >> 24) & 0xFFu);
    p[1] = (u8)((v >> 16) & 0xFFu);
    p[2] = (u8)((v >> 8) & 0xFFu);
    p[3] = (u8)(v & 0xFFu);
}

static void put_be_f32(u8 *p, f32 f) {
    u32 w;
    memcpy(&w, &f, 4u);
    put_be32(p, w);
}

static void test_arc_converter(void) {
    u8 buf[0x60];
    u32 fst_start = 0u, fst_size = 0u;
    memset(buf, 0, sizeof(buf));
    /* U8 header */
    put_be32(buf + 0x00, 0x55AA382Du);
    put_be32(buf + 0x04, 0x20u); /* fstStart */
    put_be32(buf + 0x08, 0x24u); /* fstSize */
    put_be32(buf + 0x0C, 0x44u); /* dataStart */
    /* Node 0 (root dir): type=1, nameOff=0, parent=0, count=2 */
    put_be32(buf + 0x20, 0x01000000u);
    put_be32(buf + 0x24, 0u);
    put_be32(buf + 0x28, 2u);
    /* Node 1 (file): type=0, nameOff=1, dataOff=0x44, size=16 */
    put_be32(buf + 0x2C, 0x00000001u);
    put_be32(buf + 0x30, 0x44u);
    put_be32(buf + 0x34, 16u);

    /* Read BE header before ARCInitHandle */
    fzgx_arc_header_get_fst(buf, &fst_start, &fst_size);
    assert(fst_start == 0x20u && fst_size == 0x24u);

    fzgx_arc_to_host_order(buf);
    assert(fzgx_arc_entry_type(buf + 0x20) == 1u);
    assert(fzgx_arc_entry_type(buf + 0x2C) == 0u);
    /* Idempotent */
    fzgx_arc_to_host_order(buf);
    fzgx_arc_header_get_fst(buf, &fst_start, &fst_size);
    assert(fst_start == 0x20u && fst_size == 0x24u);
    assert(fzgx_arc_entry_type(buf + 0x20) == 1u);
}

static void test_tpl_converter(void) {
    u8 buf[4 + 32 + 8];
    AvTextureFile *tpl = (AvTextureFile *)buf;
    memset(buf, 0, sizeof(buf));
    put_be32(buf + 0, 2u);
    /* Entry 0 */
    put_be32(buf + 4, 0x00000006u); /* RGBA8 */
    put_be32(buf + 8, 36u);
    put_be16(buf + 12, 64u);
    put_be16(buf + 14, 32u);
    put_be16(buf + 16, 3u);
    put_be16(buf + 18, 0u);
    /* Entry 1 (empty) */
    put_be32(buf + 20, 0x00000100u);
    put_be32(buf + 24, 0u);
    /* Pixel payload stays untouched */
    buf[36] = 0xDEu;
    buf[37] = 0xADu;

    fzgx_tpl_to_host_order(buf);
    assert(tpl->count == 2);
    assert(tpl->entries[0].flags == 6u);
    assert(tpl->entries[0].imageOffset == 36u);
    assert(tpl->entries[0].width == 64u);
    assert(tpl->entries[0].height == 32u);
    assert(tpl->entries[0].maxLod == 3u);
    assert(tpl->entries[1].flags == 0x100u);
    assert(buf[36] == 0xDEu && buf[37] == 0xADu);

    /* Idempotent */
    fzgx_tpl_to_host_order(buf);
    assert(tpl->count == 2 && tpl->entries[0].width == 64u);
}

static void test_gma_converter(void) {
    /* Synthetic BE .gma archive with 2 entries: entry 0 = valid GCMF model (1 layer, 1 material, 1 display list),
     * entry 1 = NO_MODEL (0xFFFFFFFF). */
    u8 raw[0x200];
    size_t out_size = 0u;
    u8 *conv;
    u32 count, models_at;
    AvModelEntry e0, e1;
    const AvModel *m;
    const AvTexture *tex;
    const AvMaterial *mat;
    const u8 *dl;
    int fake_key = 0;

    memset(raw, 0, sizeof(raw));
    put_be32(raw + 0x00, 2u);    /* count */
    put_be32(raw + 0x04, 0x40u); /* models_at */
    /* Entry 0: offset 0, name offset 0 ("car") */
    put_be32(raw + 0x08, 0u);
    put_be32(raw + 0x0C, 0u);
    /* Entry 1: NO_MODEL, name offset 4 ("none") */
    put_be32(raw + 0x10, 0xFFFFFFFFu);
    put_be32(raw + 0x14, 4u);
    memcpy(raw + 0x18, "car\0none\0", 9u);

    /* Model 0 at 0x40: 0x40 header + 1x 0x20 layer = materialOffset 0x60 */
    put_be32(raw + 0x40 + 0x00, 0x47434D46u); /* 'GCMF' */
    put_be32(raw + 0x40 + 0x04, 0u);          /* flags (display list model) */
    put_be_f32(raw + 0x40 + 0x08, 1.5f);      /* center.x */
    put_be_f32(raw + 0x40 + 0x14, 12.0f);     /* radius */
    put_be16(raw + 0x40 + 0x18, 1u);          /* textureCount */
    put_be16(raw + 0x40 + 0x1A, 1u);          /* opaqueCount */
    put_be16(raw + 0x40 + 0x1C, 0u);          /* translucentCount */
    put_be32(raw + 0x40 + 0x20, 0x60u);       /* materialOffset */

    /* Texture layer 0 at 0x80 */
    put_be32(raw + 0x80 + 0x00, 0x00000001u); /* flags */
    put_be16(raw + 0x80 + 0x04, 7u);          /* index */
    raw[0x80 + 0x06] = (u8)(s8)-5;            /* lod_bias */

    /* Material 0 at 0xA0 (0x60 bytes) + 8-byte display list at 0x100 */
    put_be32(raw + 0xA0 + 0x00, 0x00000003u); /* flags */
    raw[0xA0 + 0x12] = 1u;                    /* textureCount */
    raw[0xA0 + 0x13] = 1u;                    /* lists: bit 0 set */
    put_be16(raw + 0xA0 + 0x16, 0u);          /* textures[0] */
    put_be32(raw + 0xA0 + 0x28, 8u);          /* listSize[0] = 8 */
    raw[0x100] = 0x98u;                       /* GX_DRAW_TRIANGLE_STRIP */
    raw[0x107] = 0x5Au;

    conv = (u8 *)fzgx_gma_convert_archive(raw, sizeof(raw), &out_size);
    assert(conv != NULL && out_size > 0u);
    memcpy(&count, conv + 0, 4u);
    memcpy(&models_at, conv + 4, 4u);
    assert(count == 2u);
    assert((models_at & 31u) == 0u);
    memcpy(&e0, conv + 8, sizeof(e0));
    memcpy(&e1, conv + 8 + sizeof(e0), sizeof(e1));
    assert((uintptr_t)e0.model == 0u && (uintptr_t)e0.name == 0u);
    assert((uintptr_t)e1.model == UINT64_MAX && (uintptr_t)e1.name == 4u);

    m = (const AvModel *)(conv + models_at);
    assert(m->magic == 0x47434D46u);
    assert(fabsf(m->center.x - 1.5f) < 1e-6f);
    assert(fabsf(m->radius - 12.0f) < 1e-6f);
    assert(m->textureCount == 1u && m->opaqueCount == 1u);
    assert(m->materialOffset == 128u); /* 80 + 40 = 120 -> padded to 128 */

    tex = (const AvTexture *)(m + 1);
    assert(tex->flags == 1u && tex->index == 7u && tex->lod_bias == -5);

    mat = (const AvMaterial *)((const u8 *)m + m->materialOffset);
    assert(mat->flags == 3u && mat->lists == 1u && mat->listSize[0] == 8u);
    dl = (const u8 *)(mat + 1);
    assert(dl[0] == 0x98u && dl[7] == 0x5Au);

    free(conv);

    /* Tracked prepare/release lifecycle */
    conv = (u8 *)fzgx_gma_prepare_archive(&fake_key, raw);
    assert(conv != raw);
    /* Already host-order buffer passes through unchanged */
    assert(fzgx_gma_prepare_archive(&fake_key, conv) == conv);
    fzgx_gma_release_archive(&fake_key);
    fzgx_gma_reset();
}

static void test_course_converter(void) {
    /* Minimal BE 32-bit CourseFile (0xD8 bytes) + 1 Zone sentinel at 0xE0 + 1 min_y float at 0xF8 */
    u8 raw[0x100];
    size_t out_size = 0u;
    CourseFile *cf;
    const f32 *min_y;

    memset(raw, 0, sizeof(raw));
    put_be_f32(raw + 0x00, 10.0f);  /* start */
    put_be_f32(raw + 0x04, 200.0f); /* end */
    put_be32(raw + 0x14, 0xE0u);    /* cpu_zone_list -> Zone sentinel */
    put_be32(raw + 0x24, 0xF8u);    /* min_y -> f32 */
    raw[0x7D] = 1u;                 /* is_open */
    /* Zone sentinel at 0xE0: f1 = -1.0f (stops LAST_ZONE) */
    put_be_f32(raw + 0xE0 + 0, 0.0f);
    put_be_f32(raw + 0xE0 + 4, -1.0f);
    /* min_y at 0xF8 */
    put_be_f32(raw + 0xF8, -500.0f);

    cf = (CourseFile *)fzgx_course_convert(raw, sizeof(raw), &out_size);
    assert(cf != NULL && out_size >= sizeof(CourseFile));
    assert(fabsf(cf->start - 10.0f) < 1e-6f);
    assert(fabsf(cf->end - 200.0f) < 1e-6f);
    assert(cf->is_open == 1u);
    assert((uintptr_t)cf->cpu_zone_list != 0u);
    assert((uintptr_t)cf->min_y != 0u);
    min_y = (const f32 *)((const u8 *)cf + (uintptr_t)cf->min_y);
    assert(fabsf(*min_y - (-500.0f)) < 1e-6f);
    free(cf);
    fzgx_course_reset();
}

static void test_anim_converters(void) {
    /* .skl: 1 joint named "root" */
    {
        u8 skl[4 + 48 + 8];
        u16 count, parent;
        f32 bx;
        memset(skl, 0, sizeof(skl));
        put_be16(skl + 0, 1u);
        put_be16(skl + 4, 0xFFFFu); /* parent */
        put_be_f32(skl + 4 + 36, 3.25f); /* bone.x */
        memcpy(skl + 52, "root\0", 5u);

        fzgx_skl_to_host_order(skl);
        memcpy(&count, skl + 0, 2u);
        memcpy(&parent, skl + 4, 2u);
        memcpy(&bx, skl + 4 + 36, 4u);
        assert(count == 1u && parent == 0xFFFFu && fabsf(bx - 3.25f) < 1e-6f);
        assert(strcmp((const char *)(skl + 52), "root") == 0);
        /* Idempotent */
        fzgx_skl_to_host_order(skl);
        memcpy(&count, skl + 0, 2u);
        assert(count == 1u);
    }

    /* .mta: 1 motion with 1 joint, 1 track (bit 0), 1 key */
    {
        u8 mta[12 + 8 + 4 + 4 + 4 + 16];
        size_t out_size = 0u;
        u8 *conv;
        u32 count;
        u64 off0, off1;
        u16 len, jcnt, tracks, kcnt, frame;
        f32 kval;

        memset(mta, 0, sizeof(mta));
        put_be32(mta + 0, 1u);  /* count = 1 */
        put_be32(mta + 4, 12u); /* strings offset */
        put_be32(mta + 8, 20u); /* motion 0 offset */
        memcpy(mta + 12, "idle\0", 5u);
        /* Motion 0 at +20 */
        put_be16(mta + 20, 60u); /* length */
        put_be16(mta + 22, 1u);  /* joint_count */
        put_be16(mta + 24, 1u);  /* tracks = bit 0 */
        put_be16(mta + 28, 1u);  /* key_count = 1 */
        put_be16(mta + 32, 0u);  /* flags */
        put_be16(mta + 34, 15u); /* frame */
        put_be_f32(mta + 36, 2.5f);

        conv = (u8 *)fzgx_mta_convert(mta, sizeof(mta), &out_size);
        assert(conv != NULL && out_size == sizeof(mta) + 12u); /* delta = 24 - 12 = 12 */
        memcpy(&count, conv + 0, 4u);
        memcpy(&off0, conv + 8, 8u);
        memcpy(&off1, conv + 16, 8u);
        assert(count == 1u && off0 == 24u && off1 == 32u);
        assert(strcmp((const char *)(conv + off0), "idle") == 0);
        memcpy(&len, conv + off1 + 0, 2u);
        memcpy(&jcnt, conv + off1 + 2, 2u);
        memcpy(&tracks, conv + off1 + 4, 2u);
        memcpy(&kcnt, conv + off1 + 8, 2u);
        memcpy(&frame, conv + off1 + 14, 2u);
        memcpy(&kval, conv + off1 + 16, 4u);
        assert(len == 60u && jcnt == 1u && tracks == 1u && kcnt == 1u && frame == 15u && fabsf(kval - 2.5f) < 1e-6f);
        free(conv);

        conv = (u8 *)fzgx_mta_prepare(mta, sizeof(mta));
        assert(conv != mta);
        assert(fzgx_mta_release(conv) == mta);
        fzgx_mta_reset();
    }

    /* .mal: minimal 1 motion, 1 slot, 1 key, 1 group */
    {
        u8 mal[0x28 + 0x24 + 4 + 0x10 + 8];
        u16 mcnt, kcnt, kframe;
        u32 moff;
        memset(mal, 0, sizeof(mal));
        put_be16(mal + 0x04, 1u);    /* motion_count */
        mal[0x06] = 1u;              /* group_count */
        put_be32(mal + 0x08, 0x28u); /* motions */
        put_be32(mal + 0x0C, 0x4Cu); /* ranges */
        put_be16(mal + 0x10, 1u);    /* key_count */
        put_be32(mal + 0x14, 0x50u); /* keys */
        mal[0x21] = 1u;              /* slot_count */
        put_be32(mal + 0x24, 0x60u); /* groups */
        put_be16(mal + 0x50 + 2, 42u); /* key[0].frame */

        fzgx_mal_to_host_order(mal);
        memcpy(&mcnt, mal + 0x04, 2u);
        memcpy(&moff, mal + 0x08, 4u);
        memcpy(&kcnt, mal + 0x10, 2u);
        memcpy(&kframe, mal + 0x52, 2u);
        assert(mcnt == 1u && moff == 0x28u && kcnt == 1u && kframe == 42u);
        /* Idempotent */
        fzgx_mal_to_host_order(mal);
        memcpy(&mcnt, mal + 0x04, 2u);
        assert(mcnt == 1u);
    }
}

static void test_misc_converters(void) {
    /* .fmi */
    {
        CarFmi fmi;
        u8 *b = (u8 *)&fmi;
        memset(b, 0, sizeof(fmi));
        put_be_f32(b + 0x40 + 4, 7.5f);  /* burners[0].pos.x */
        put_be_f32(b + 0x208 + 0, -2.0f); /* joints[0].pos.x */
        fzgx_fmi_to_host_order(&fmi);
        assert(fabsf(fmi.burners[0].pos.x - 7.5f) < 1e-6f);
        assert(fabsf(fmi.joints[0].pos.x - (-2.0f)) < 1e-6f);
    }

    /* livecam */
    {
        LiveCameraKey key;
        u8 *b = (u8 *)&key;
        memset(b, 0, sizeof(key));
        put_be32(b + 0x00, 120u);
        put_be_f32(b + 0x04, 0.5f);
        put_be16(b + 0x50, (u16)(s16)-3);
        fzgx_livecam_keys_to_host_order(&key, 1u);
        assert(key.duration == 120u && fabsf(key.rate - 0.5f) < 1e-6f && key.ease_mode == -3);
    }

    /* interview scripts (16 x 0x138 -> 16 x 0x140 + shifted strings) */
    {
        u8 buf[16 * 0x140 + 32];
        const size_t raw_size = 16 * 0x138 + 16;
        InterviewScript *scripts = (InterviewScript *)buf;
        memset(buf, 0, sizeof(buf));
        put_be16(buf + 0x02, 45u);                       /* script[0].question_talk_frame */
        put_be32(buf + 0x134, 16u * 0x138u);             /* script[0].text offset */
        put_be16(buf + 15 * 0x138 + 0x02, 99u);          /* script[15].question_talk_frame */
        put_be32(buf + 15 * 0x138 + 0x134, 16u * 0x138u + 6u);
        memcpy(buf + 16 * 0x138, "Hello\0World!\0", 13u);

        fzgx_interview_scripts_to_host_order(buf, raw_size);
        assert(scripts[0].question_talk_frame == 45);
        assert(scripts[15].question_talk_frame == 99);
        assert(strcmp((const char *)(buf + (uintptr_t)scripts[0].text), "Hello") == 0);
        assert(strcmp((const char *)(buf + (uintptr_t)scripts[15].text), "World!") == 0);
    }

    /* .ltt (reversed bitfields) */
    {
        u8 ltt[12];
        s32 count;
        RobLipFrame frames[2];
        memset(ltt, 0, sizeof(ltt));
        put_be32(ltt + 0, 2u);
        put_be32(ltt + 4, (5u << 29) | 0x12345u);
        put_be32(ltt + 8, (2u << 29) | 0x54321u);

        fzgx_ltt_to_host_order(ltt);
        memcpy(&count, ltt + 0, 4u);
        memcpy(frames, ltt + 4, sizeof(frames));
        assert(count == 2);
        assert(frames[0].vowel == 5u && frames[0].volume == 0x12345u);
        assert(frames[1].vowel == 2u && frames[1].volume == 0x54321u);
        /* Idempotent */
        fzgx_ltt_to_host_order(ltt);
        memcpy(&count, ltt + 0, 4u);
        memcpy(frames, ltt + 4, sizeof(frames));
        assert(count == 2 && frames[0].vowel == 5u);
    }

    /* snd PACK */
    {
        u8 pack[0x140];
        u32 magic, tbl, wave_off, pcmd;
        memset(pack, 0, sizeof(pack));
        put_be32(pack + 0x00, 0x67636178u); /* 'gcax' */
        put_be32(pack + 0x04, 0x4454504Bu); /* 'DTPK' */
        put_be32(pack + 0x08, 0x02280000u);
        put_be32(pack + 0xA4, 0x54424C44u); /* 'TBLD' */
        put_be32(pack + 0xAC, 0x40u);       /* bankDataSize */
        put_be32(pack + 0xC0 + 0x38, 0x1234u); /* SndBank.waveOffset */
        put_be32(pack + 0x100 + 0x04, 0x50434D44u); /* 'PCMD' */

        fzgx_snd_pack_to_host_order(pack, sizeof(pack));
        memcpy(&magic, pack + 0x00, 4u);
        memcpy(&tbl, pack + 0xA4, 4u);
        memcpy(&wave_off, pack + 0xC0 + 0x38, 4u);
        memcpy(&pcmd, pack + 0x100 + 0x04, 4u);
        assert(magic == 0x67636178u && tbl == 0x54424C44u && wave_off == 0x1234u && pcmd == 0x50434D44u);
        /* Idempotent */
        fzgx_snd_pack_to_host_order(pack, sizeof(pack));
        memcpy(&wave_off, pack + 0xC0 + 0x38, 4u);
        assert(wave_off == 0x1234u);
    }

    /* snd PACK with trackOffset (u8 count at byte 0, SndRegion, SndZone, SndPitchZone) */
    {
        u8 pack[0x200];
        u8 *bank = pack + 0xC0;
        u8 *trk = bank + 0x40;
        u8 *rec = trk + 0x0C;
        u8 *reg = rec + 0x08;
        u8 *zbase = reg + 0x0C;
        u32 trk_off, rec_off;
        u16 sample, vol_slope, pitch_val, pitch_slope;
        memset(pack, 0, sizeof(pack));
        put_be32(pack + 0x00, 0x67636178u); /* 'gcax' */
        put_be32(pack + 0x04, 0x4454504Bu); /* 'DTPK' */
        put_be32(pack + 0x08, 0x02280000u);
        put_be32(pack + 0xA4, 0x54424C44u); /* 'TBLD' */
        put_be32(pack + 0xAC, 0x100u);      /* bankDataSize */
        put_be32(bank + 0x2C, 0x40u);       /* SndBank.trackOffset */

        /* Track table: u8 count = 1 (tracks 0..1), 2 x u32 offsets at +4, +8 */
        trk[0] = 1u;
        put_be32(trk + 4, 0x0Cu);
        put_be32(trk + 8, 0x0Cu);
        /* Track record 0 at trk + 0x0C: lastRegion = 0, SndRegion at rec + 8 */
        rec[0] = 0u;
        reg[0] = 0x28u; /* SndRegion.size */
        put_be16(reg + 2, 441u); /* SndRegion.sample */
        /* zone[0] (volume SndZone, 4B) at zbase + 0x0C; zone[3] (SndPitchZone, 6B) at zbase + 0x10 */
        zbase[0] = 1u; zbase[1] = 0x0Cu;
        zbase[6] = 1u; zbase[7] = 0x10u;
        put_be16(zbase + 0x0C + 2, 0x1234u); /* SndZone.slope */
        put_be16(zbase + 0x10 + 2, 0x0C00u); /* SndPitchZone.val */
        put_be16(zbase + 0x10 + 4, 0x0102u); /* SndPitchZone.slope */

        fzgx_snd_pack_to_host_order(pack, sizeof(pack));
        memcpy(&trk_off, bank + 0x2C, 4u);
        memcpy(&rec_off, trk + 4, 4u);
        memcpy(&sample, reg + 2, 2u);
        memcpy(&vol_slope, zbase + 0x0C + 2, 2u);
        memcpy(&pitch_val, zbase + 0x10 + 2, 2u);
        memcpy(&pitch_slope, zbase + 0x10 + 4, 2u);
        assert(trk_off == 0x40u && trk[0] == 1u && rec_off == 0x0Cu);
        assert(sample == 441u && vol_slope == 0x1234u && pitch_val == 0x0C00u && pitch_slope == 0x0102u);
    }

    /* snd PACK with commonOffset (mode 2 inline SndNotes), programOffset (high-byte counts),
     * selectable list[2..], and fxOffset (ReverbHi + Delay = 16 words). */
    {
        u8 pack[0x400];
        u8 *bank = pack + 0xC0;
        u8 *common = bank + 0x50;
        u8 *clayer = common + 0x10;
        u8 *cnote0 = clayer + 0x20;
        u8 *cnote1 = clayer + 0x50;
        u8 *plist = bank + 0x100;
        u8 *part0 = plist + 0x08;
        u8 *prog0 = part0 + 0x08;
        u8 *player = prog0 + 0x10;
        u8 *pnote = player + 0x28;
        u8 *fx = bank + 0x200;
        u8 *fxrec = fx + 0x08;
        u16 list2, list3, c0_samp, c1_samp, c1_atk, p_samp;
        u32 fx_delay_l, fx_delay_r, fx_out_s;

        memset(pack, 0, sizeof(pack));
        put_be32(pack + 0x00, 0x67636178u); /* 'gcax' */
        put_be32(pack + 0x04, 0x4454504Bu); /* 'DTPK' */
        put_be32(pack + 0x08, 0x02280000u);
        put_be32(pack + 0xA4, 0x54424C44u); /* 'TBLD' */
        put_be32(pack + 0xAC, 0x300u);      /* bankDataSize */

        put_be32(bank + 0x1C, 0x100u); /* programOffset */
        put_be32(bank + 0x28, 0x50u);  /* commonOffset */
        put_be32(bank + 0x30, 0x200u); /* fxOffset */
        put_be16(bank + 0x3C, 0x0200u); /* list[0]: 2 selectable lists */
        put_be16(bank + 0x3E, 0x0008u); /* list[1]: default */
        put_be16(bank + 0x40, 0x0018u); /* list[2] */
        put_be16(bank + 0x42, 0x0028u); /* list[3] */

        /* commonOffset: mode 2, 1 layer at +0x10, count = 1 (2 inline notes at +0x20, +0x50) */
        common[0] = 2u;
        put_be16(common + 8, 0x0010u);
        put_be16(clayer + 0, 1u);
        put_be16(cnote0 + 2, 256u);
        put_be16(cnote1 + 2, 257u);
        put_be16(cnote1 + 0x0C, 0x0123u); /* attackRate */

        /* programOffset: part_count = 1 (high byte 0x0100), prog_count = 1 (0x0100), mode 1 with shared note */
        put_be16(plist + 0, 0x0100u);
        put_be16(plist + 2, 0x0008u);
        put_be16(plist + 4, 0x0008u); /* duplicate part_off -> must not double-swap */
        put_be16(part0 + 0, 0x0100u);
        put_be16(part0 + 2, 0x0008u);
        put_be16(part0 + 4, 0x0008u); /* duplicate prog_off -> must not double-swap */
        prog0[0] = 1u; /* mode 1 */
        put_be16(prog0 + 8, 0x0010u);
        put_be16(player + 0, 2u);
        player[0x20] = 60u; /* min */
        player[0x21] = 61u; /* max */
        put_be16(player + 0x22, 0x0028u);
        put_be16(player + 0x24, 0x0028u); /* shared note -> must not double-swap */
        put_be16(pnote + 2, 300u);

        /* fxOffset: count = 0, auxA = 1 (REVERB_HI, 24B), auxB = 3 (DELAY, 36B) -> 16 words */
        put_be32(fx + 0, 0u);
        put_be32(fx + 4, 0x08u);
        put_be32(fxrec + 0, 0x01030000u);
        put_be32(fxrec + 7 * 4, 60u);  /* delay[0] */
        put_be32(fxrec + 8 * 4, 120u); /* delay[1] */
        put_be32(fxrec + 15 * 4, 100u); /* output[2] */

        fzgx_snd_pack_to_host_order(pack, sizeof(pack));

        memcpy(&list2, bank + 0x40, 2u);
        memcpy(&list3, bank + 0x42, 2u);
        memcpy(&c0_samp, cnote0 + 2, 2u);
        memcpy(&c1_samp, cnote1 + 2, 2u);
        memcpy(&c1_atk, cnote1 + 0x0C, 2u);
        memcpy(&p_samp, pnote + 2, 2u);
        memcpy(&fx_delay_l, fxrec + 7 * 4, 4u);
        memcpy(&fx_delay_r, fxrec + 8 * 4, 4u);
        memcpy(&fx_out_s, fxrec + 15 * 4, 4u);

        assert(list2 == 0x0018u && list3 == 0x0028u);
        assert(c0_samp == 256u && c1_samp == 257u && c1_atk == 0x0123u);
        assert(p_samp == 300u);
        assert(fx_delay_l == 60u && fx_delay_r == 120u && fx_out_s == 100u);
    }

    /* snd PACK waveOffset: header stores last_index, so SndWave[0..last_index] inclusive must swap. */
    {
        u8 pack[0x200];
        u8 *bank = pack + 0xC0;
        u8 *wav = bank + 0x40;
        u8 *w0 = wav + 4;
        u8 *w1 = wav + 4 + 0x44;
        u32 w0_off, w1_off, w1_lend, w1_off2;
        u16 w1_rate;

        memset(pack, 0, sizeof(pack));
        put_be32(pack + 0x00, 0x67636178u); /* 'gcax' */
        put_be32(pack + 0x04, 0x4454504Bu); /* 'DTPK' */
        put_be32(pack + 0x08, 0x02280000u);
        put_be32(pack + 0xA4, 0x54424C44u); /* 'TBLD' */
        put_be32(pack + 0xAC, 0x100u);      /* bankDataSize */

        put_be32(bank + 0x38, 0x40u); /* waveOffset */
        put_be32(wav + 0, 1u);        /* last_index = 1 -> 2 waves: w0, w1 */
        put_be32(w0 + 0x00, 0x00010000u);
        put_be32(w1 + 0x00, 0x005DA840u); /* offset */
        put_be32(w1 + 0x08, 0x0006B99Au); /* loop_end */
        put_be16(w1 + 0x3C, 44100u);      /* rate */
        put_be32(w1 + 0x40, 0x00035CCEu); /* offset2 */

        fzgx_snd_pack_to_host_order(pack, sizeof(pack));

        memcpy(&w0_off, w0 + 0x00, 4u);
        memcpy(&w1_off, w1 + 0x00, 4u);
        memcpy(&w1_lend, w1 + 0x08, 4u);
        memcpy(&w1_rate, w1 + 0x3C, 2u);
        memcpy(&w1_off2, w1 + 0x40, 4u);
        assert(w0_off == 0x00010000u);
        assert(w1_off == 0x005DA840u && w1_lend == 0x0006B99Au);
        assert(w1_rate == 44100u && w1_off2 == 0x00035CCEu);
    }
}

static void test_save_and_ghost_converters(void) {
    /* SaveData involution */
    {
        SaveData orig, work;
        memset(&orig, 0, sizeof(orig));
        orig.card_serial_0 = 0x1234u;
        orig.card_serial_16 = 0x5678u;
        orig.card_serial_32 = 0x9ABCu;
        orig.card_serial_48 = 0xDEF0u;
        orig.pad_cfg[2][1].axis_bindings[3] = 0x4321u;
        orig.pad_cfg[2][1].button_bindings[4] = 0xCAFEBABEu;
        work = orig;

        fzgx_memcard_payload_bswap(MEMCARD_FILE_GAME, &work, sizeof(work));
        assert(work.card_serial_0 == 0x3412u);
        assert(work.pad_cfg[2][1].button_bindings[4] == 0xBEBAFECA);
        fzgx_memcard_payload_bswap(MEMCARD_FILE_GAME, &work, sizeof(work));
        assert(memcmp(&work, &orig, sizeof(orig)) == 0);
    }

    /* GameProgress involution */
    {
        GameProgress orig, work;
        memset(&orig, 0, sizeof(orig));
        orig.cars_owned = 0x0123456789ABCDEFULL;
        orig.tickets = 99999u;
        orig.story[1].chapters_cleared = 0x03FFu;
        orig.courses[2][3].ranking[0].time = 0x00123456u;
        orig.extra.questions_asked[10] = 0xA55Au;
        work = orig;

        fzgx_game_progress_bswap(&work);
        assert(work.cars_owned == 0xEFCDAB8967452301ULL);
        assert(work.tickets == fzgx_bswap32(99999u));
        fzgx_game_progress_bswap(&work);
        assert(memcmp(&work, &orig, sizeof(orig)) == 0);
    }

    /* MachineRecord involution */
    {
        MachineRecord orig, work;
        memset(&orig, 0, sizeof(orig));
        orig.flags = MACHINE_IN_USE | MACHINE_FROM_PARTS;
        orig.emblems[2].part = 3;
        orig.emblems[2].size_x = 1.25f;
        orig.parts[1].colors[0] = 0x11223344u;
        work = orig;

        fzgx_memcard_payload_bswap(MEMCARD_FILE_GARAGE, &work, sizeof(work));
        assert(work.flags == fzgx_bswap32(orig.flags));
        fzgx_memcard_payload_bswap(MEMCARD_FILE_GARAGE, &work, sizeof(work));
        assert(memcmp(&work, &orig, sizeof(orig)) == 0);
    }

    /* GhostData involution */
    {
        GhostData orig, work;
        memset(&orig, 0, sizeof(orig));
        orig.header.frame_num = 512u;
        orig.header.total_time.ms = 987u;
        orig.frames[999].yaw = -1234;
        orig.frames[999].pos_packed[0] = 0xDEADBEEFu;
        work = orig;

        fzgx_memcard_payload_bswap(MEMCARD_FILE_GHOST, &work, sizeof(work));
        assert(work.header.frame_num == fzgx_bswap16(512u));
        assert(work.frames[999].pos_packed[0] == 0xEFBEADDEu);
        fzgx_memcard_payload_bswap(MEMCARD_FILE_GHOST, &work, sizeof(work));
        assert(memcmp(&work, &orig, sizeof(orig)) == 0);
    }
}

void fzgx_test_converters(void) {
    test_arc_converter();
    test_tpl_converter();
    test_gma_converter();
    test_course_converter();
    test_anim_converters();
    test_misc_converters();
    test_save_and_ghost_converters();
}
