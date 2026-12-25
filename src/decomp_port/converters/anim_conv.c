#include "fzgx_port/decomp_host_order.h"

#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* .skl (Skeleton) in-place host-endian conversion                            */
/* Reference: fzero-gx-decomp/tools/consolidate/hostconv.py (skeleton)        */
/* -------------------------------------------------------------------------- */

void fzgx_skl_to_host_order(void *skl_buf) {
    u8 *b = (u8 *)skl_buf;
    u16 raw_count;
    u16 count;
    u16 pad;
    size_t at;
    u16 i;

    if (b == NULL) {
        return;
    }
    memcpy(&raw_count, b, 2u);
    if (raw_count == 0u) {
        return;
    }
    /* A BE joint count in [1, 255] read as LE has low byte == 0 and high byte != 0. */
    if ((raw_count & 0x00FFu) != 0u) {
        return;
    }

    count = fzgx_bswap16(raw_count);
    pad = fzgx_be16(b + 2u);
    memcpy(b + 0u, &count, 2u);
    memcpy(b + 2u, &pad, 2u);
    at = 4u;

    for (i = 0u; i < count; i++) {
        u16 parent = fzgx_be16(b + at + 0u);
        u16 flags = fzgx_be16(b + at + 2u);
        int w;
        size_t name_len;

        memcpy(b + at + 0u, &parent, 2u);
        memcpy(b + at + 2u, &flags, 2u);
        for (w = 0; w < 11; w++) {
            u32 val = fzgx_be32(b + at + 4u + (size_t)w * 4u);
            memcpy(b + at + 4u + (size_t)w * 4u, &val, 4u);
        }
        at += 48u;
        name_len = strlen((const char *)(b + at));
        at += (name_len + 4u) & ~(size_t)3u;
    }
}

/* -------------------------------------------------------------------------- */
/* .mal (MotaFile) in-place host-endian conversion                            */
/* Reference: fzero-gx-decomp/tools/consolidate/hostconv.py (motion_list)     */
/* -------------------------------------------------------------------------- */

static void swap_u16_at(u8 *b, size_t off) {
    u16 v = fzgx_be16(b + off);
    memcpy(b + off, &v, 2u);
}

static void swap_u32_at(u8 *b, size_t off) {
    u32 v = fzgx_be32(b + off);
    memcpy(b + off, &v, 4u);
}

void fzgx_mal_to_host_order(void *mal_buf) {
    u8 *b = (u8 *)mal_buf;
    u32 raw_motions;
    u16 count, key_count;
    u8 groups, slots;
    u32 motions_off, ranges_off, keys_off, groups_off;
    u32 i;

    if (b == NULL) {
        return;
    }
    /* Header +0x08 is motions offset (typically 0x28). In host LE, low 16 bits != 0 and
     * high 16 bits == 0 (files are < 64 KiB). In BE, raw_motions >= 0x00010000. */
    memcpy(&raw_motions, b + 0x08u, 4u);
    if (raw_motions == 0u || (raw_motions & 0xFFFF0000u) == 0u) {
        return;
    }

    /* Header: 4s H 2B 2I 2H 3I 2B H I (0x28 bytes) */
    swap_u16_at(b, 0x04u); /* motion_count */
    /* 0x06 group_count, 0x07 unused_byte */
    swap_u32_at(b, 0x08u); /* motions */
    swap_u32_at(b, 0x0Cu); /* key_ranges */
    swap_u16_at(b, 0x10u); /* key_count */
    swap_u16_at(b, 0x12u); /* unused_12 */
    swap_u32_at(b, 0x14u); /* keys */
    swap_u32_at(b, 0x18u); /* copied_18 */
    swap_u32_at(b, 0x1Cu); /* names */
    /* 0x20 character, 0x21 slot_count */
    swap_u16_at(b, 0x22u); /* flags */
    swap_u32_at(b, 0x24u); /* groups */

    memcpy(&count, b + 0x04u, 2u);
    groups = b[0x06u];
    slots = b[0x21u];
    memcpy(&motions_off, b + 0x08u, 4u);
    memcpy(&ranges_off, b + 0x0Cu, 4u);
    memcpy(&key_count, b + 0x10u, 2u);
    memcpy(&keys_off, b + 0x14u, 4u);
    memcpy(&groups_off, b + 0x24u, 4u);

    /* MotaFileMotion[count]: 2H 2B 5H 2f 3I (0x24 bytes each) */
    for (i = 0u; i < count; i++) {
        size_t o = (size_t)motions_off + (size_t)i * 0x24u;
        swap_u16_at(b, o + 0x00u);
        swap_u16_at(b, o + 0x02u);
        swap_u16_at(b, o + 0x06u);
        swap_u16_at(b, o + 0x08u);
        swap_u16_at(b, o + 0x0Au);
        swap_u16_at(b, o + 0x0Cu);
        swap_u16_at(b, o + 0x0Eu);
        swap_u32_at(b, o + 0x10u);
        swap_u32_at(b, o + 0x14u);
        swap_u32_at(b, o + 0x18u);
        swap_u32_at(b, o + 0x1Cu);
        swap_u32_at(b, o + 0x20u);
    }

    /* MotaKeyRange[count * slots]: 2B H (0x04 bytes each) */
    for (i = 0u; i < (u32)count * (u32)slots; i++) {
        size_t o = (size_t)ranges_off + (size_t)i * 4u;
        swap_u16_at(b, o + 2u);
    }

    /* MotaKey[key_count]: 2H h 2B I 2H (0x10 bytes each) */
    for (i = 0u; i < key_count; i++) {
        size_t o = (size_t)keys_off + (size_t)i * 0x10u;
        swap_u16_at(b, o + 0x00u);
        swap_u16_at(b, o + 0x02u);
        swap_u16_at(b, o + 0x04u);
        swap_u32_at(b, o + 0x08u);
        swap_u16_at(b, o + 0x0Cu);
        swap_u16_at(b, o + 0x0Eu);
    }

    /* MotaFileGroup[groups]: 2H I (0x08 bytes each) */
    for (i = 0u; i < groups; i++) {
        size_t o = (size_t)groups_off + (size_t)i * 8u;
        swap_u16_at(b, o + 0x00u);
        swap_u16_at(b, o + 0x02u);
        swap_u32_at(b, o + 0x04u);
    }
}

/* -------------------------------------------------------------------------- */
/* .mta (MotionArchive) 64-bit host-order converter                           */
/* Reference: fzero-gx-decomp/tools/consolidate/hostconv.py (motions)         */
/* -------------------------------------------------------------------------- */

static unsigned int popcount9(u16 x) {
    unsigned int v = x & 0x1FFu;
    unsigned int c = 0u;
    while (v != 0u) {
        c += v & 1u;
        v >>= 1;
    }
    return c;
}

void *fzgx_mta_convert(const void *raw_data, size_t raw_size, size_t *out_size) {
    const u8 *src = (const u8 *)raw_data;
    u32 count;
    u32 *offsets = NULL;
    size_t old_hdr, new_hdr, delta;
    size_t payload_end;
    u8 *out = NULL;
    size_t total_out;
    u32 i;

    if (src == NULL) {
        return NULL;
    }
    if (raw_size != 0u && raw_size < 8u) {
        return NULL;
    }
    count = fzgx_be32(src);
    old_hdr = 8u + (size_t)count * 4u;
    new_hdr = 16u + (size_t)count * 8u;
    delta = new_hdr - old_hdr;
    if (raw_size != 0u && raw_size < old_hdr) {
        return NULL;
    }

    offsets = (u32 *)malloc(((size_t)count + 1u) * sizeof(u32));
    if (offsets == NULL) {
        return NULL;
    }
    for (i = 0u; i <= count; i++) {
        offsets[i] = fzgx_be32(src + 4u + (size_t)i * 4u);
    }

    if (raw_size != 0u) {
        payload_end = raw_size;
    } else {
        /* Compute payload_end by walking the last motion and string table */
        size_t max_end = old_hdr;
        /* Walk string table at offsets[0]: count NUL-terminated strings */
        {
            size_t p = offsets[0];
            for (i = 0u; i < count; i++) {
                p += strlen((const char *)(src + p)) + 1u;
            }
            if (p > max_end) {
                max_end = p;
            }
        }
        /* Walk each motion to find the end of the last one */
        for (i = 1u; i <= count; i++) {
            size_t at = offsets[i];
            size_t next_off = SIZE_MAX;
            u32 j;
            u16 joint_count;

            for (j = 0u; j <= count; j++) {
                if (offsets[j] > at && offsets[j] < next_off) {
                    next_off = offsets[j];
                }
            }
            if (next_off != SIZE_MAX) {
                if (next_off > max_end) {
                    max_end = next_off;
                }
                continue;
            }
            /* Last motion in the file */
            joint_count = fzgx_be16(src + at + 2u);
            at += 4u;
            for (j = 0u; j < joint_count; j++) {
                u16 tracks = fzgx_be16(src + at);
                unsigned int nt = popcount9(tracks);
                unsigned int t;
                at += 4u;
                for (t = 0u; t < nt; t++) {
                    u16 keys = fzgx_be16(src + at);
                    at += 4u + (size_t)keys * 16u;
                }
            }
            if (at > max_end) {
                max_end = at;
            }
        }
        payload_end = max_end;
    }

    if (payload_end < old_hdr) {
        free(offsets);
        return NULL;
    }

    total_out = new_hdr + (payload_end - old_hdr);
    out = (u8 *)calloc(1u, total_out);
    if (out == NULL) {
        free(offsets);
        return NULL;
    }

    /* Write 64-bit header: u32 count, u32 pad=0, u64 offsets[count + 1] */
    memcpy(out, &count, 4u);
    for (i = 0u; i <= count; i++) {
        u64 shifted = (u64)offsets[i] + (u64)delta;
        memcpy(out + 8u + (size_t)i * 8u, &shifted, 8u);
    }
    memcpy(out + new_hdr, src + old_hdr, payload_end - old_hdr);

    /* Swap each motion payload */
    for (i = 1u; i <= count; i++) {
        size_t at = offsets[i];
        size_t end = payload_end;
        u32 j;
        u16 length, joint_count;

        for (j = 0u; j <= count; j++) {
            if (offsets[j] > at && offsets[j] < end) {
                end = offsets[j];
            }
        }
        if (at + 4u > end) {
            continue;
        }
        length = fzgx_be16(src + at + 0u);
        joint_count = fzgx_be16(src + at + 2u);
        memcpy(out + at + delta + 0u, &length, 2u);
        memcpy(out + at + delta + 2u, &joint_count, 2u);
        at += 4u;

        for (j = 0u; j < joint_count; j++) {
            u16 tracks, pad;
            unsigned int nt, t;
            if (at + 4u > end) {
                break;
            }
            tracks = fzgx_be16(src + at + 0u);
            pad = fzgx_be16(src + at + 2u);
            memcpy(out + at + delta + 0u, &tracks, 2u);
            memcpy(out + at + delta + 2u, &pad, 2u);
            at += 4u;

            nt = popcount9(tracks);
            for (t = 0u; t < nt; t++) {
                u16 keys, kpad;
                u16 k;
                if (at + 4u > end) {
                    break;
                }
                keys = fzgx_be16(src + at + 0u);
                kpad = fzgx_be16(src + at + 2u);
                memcpy(out + at + delta + 0u, &keys, 2u);
                memcpy(out + at + delta + 2u, &kpad, 2u);
                at += 4u;

                for (k = 0u; k < keys; k++) {
                    u16 f0, f1;
                    u32 v0, v1, v2;
                    if (at + 16u > end) {
                        break;
                    }
                    f0 = fzgx_be16(src + at + 0u);
                    f1 = fzgx_be16(src + at + 2u);
                    v0 = fzgx_be32(src + at + 4u);
                    v1 = fzgx_be32(src + at + 8u);
                    v2 = fzgx_be32(src + at + 12u);
                    memcpy(out + at + delta + 0u, &f0, 2u);
                    memcpy(out + at + delta + 2u, &f1, 2u);
                    memcpy(out + at + delta + 4u, &v0, 4u);
                    memcpy(out + at + delta + 8u, &v1, 4u);
                    memcpy(out + at + delta + 12u, &v2, 4u);
                    at += 16u;
                }
            }
        }
    }

    free(offsets);
    if (out_size != NULL) {
        *out_size = total_out;
    }
    return out;
}

typedef struct MtaTrackedEntry {
    void *raw_buf;
    void *converted;
} MtaTrackedEntry;

static MtaTrackedEntry *s_mta_table = NULL;
static size_t s_mta_count = 0u;
static size_t s_mta_cap = 0u;

void *fzgx_mta_prepare(void *raw_buf, size_t raw_size) {
    u32 raw_count;
    size_t i;
    void *conv;

    if (raw_buf == NULL) {
        return NULL;
    }
    /* Already a tracked converted buffer or already relocated (bit 31 set)? */
    for (i = 0u; i < s_mta_count; i++) {
        if (s_mta_table[i].converted == raw_buf) {
            return raw_buf;
        }
        if (s_mta_table[i].raw_buf == raw_buf) {
            return s_mta_table[i].converted;
        }
    }
    memcpy(&raw_count, raw_buf, 4u);
    if ((raw_count & 0x80000000u) != 0u) {
        return raw_buf;
    }
    /* BE count in [1, 65535] read as LE has low 16 bits == 0 and high 16 bits != 0. */
    if (raw_count == 0u || (raw_count & 0x0000FFFFu) != 0u) {
        return raw_buf;
    }

    conv = fzgx_mta_convert(raw_buf, raw_size, NULL);
    if (conv == NULL) {
        return raw_buf;
    }
    if (s_mta_count == s_mta_cap) {
        size_t nc = s_mta_cap ? s_mta_cap * 2u : 32u;
        MtaTrackedEntry *p = (MtaTrackedEntry *)realloc(s_mta_table, nc * sizeof(MtaTrackedEntry));
        if (p != NULL) {
            s_mta_table = p;
            s_mta_cap = nc;
        }
    }
    if (s_mta_count < s_mta_cap) {
        s_mta_table[s_mta_count].raw_buf = raw_buf;
        s_mta_table[s_mta_count].converted = conv;
        s_mta_count++;
    }
    return conv;
}

void *fzgx_mta_release(void *ptr) {
    size_t i;
    for (i = 0u; i < s_mta_count; i++) {
        if (s_mta_table[i].converted == ptr || s_mta_table[i].raw_buf == ptr) {
            void *raw = s_mta_table[i].raw_buf;
            free(s_mta_table[i].converted);
            s_mta_table[i] = s_mta_table[s_mta_count - 1u];
            s_mta_count--;
            return raw;
        }
    }
    return ptr;
}

void fzgx_mta_reset(void) {
    size_t i;
    for (i = 0u; i < s_mta_count; i++) {
        free(s_mta_table[i].converted);
    }
    free(s_mta_table);
    s_mta_table = NULL;
    s_mta_count = 0u;
    s_mta_cap = 0u;
}
