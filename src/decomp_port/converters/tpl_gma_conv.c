#include "fzgx_port/decomp_host_order.h"

#include "dol/av_material.h"
#include "dol/av_model.h"
#include "dol/av_model_archive.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(AvModel) == 80, "AvModel 64-bit host size mismatch");
_Static_assert(sizeof(AvTexture) == 40, "AvTexture 64-bit host size mismatch");
_Static_assert(sizeof(AvMaterial) == 104, "AvMaterial 64-bit host size mismatch");
_Static_assert(sizeof(AvModelEntry) == 16, "AvModelEntry 64-bit host size mismatch");
_Static_assert(sizeof(AvTextureFileEntry) == 16, "AvTextureFileEntry size mismatch");

#define FZGX_GCMF_MAGIC 0x47434D46u /* 'GCMF' */
#define FZGX_NO_MODEL_BE 0xFFFFFFFFu

/* -------------------------------------------------------------------------- */
/* .tpl (AvTextureFile) in-place host-endian conversion                       */
/* -------------------------------------------------------------------------- */

void fzgx_tpl_to_host_order(void *tpl_buf) {
    u32 raw_count;
    u32 count;
    u32 i;
    AvTextureFile *file = (AvTextureFile *)tpl_buf;

    if (file == NULL) {
        return;
    }

    raw_count = (u32)file->count;
    if (raw_count == 0u) {
        return;
    }
    /* A valid BE count in [1, 65535] read as LE has low 16 bits == 0 and high 16 bits != 0.
     * After swapping to host LE, high 16 bits == 0 and low 16 bits != 0. */
    if ((raw_count & 0x0000FFFFu) != 0u) {
        return;
    }

    count = fzgx_bswap32(raw_count);
    file->count = (s32)count;

    for (i = 0u; i < count; i++) {
        AvTextureFileEntry *e = &file->entries[i];
        e->flags = fzgx_bswap32(e->flags);
        e->imageOffset = fzgx_bswap32(e->imageOffset);
        e->width = fzgx_bswap16(e->width);
        e->height = fzgx_bswap16(e->height);
        e->maxLod = fzgx_bswap16(e->maxLod);
        e->unused_half = fzgx_bswap16(e->unused_half);
    }
}

/* -------------------------------------------------------------------------- */
/* Dynamic byte buffer helper for rebuilt 64-bit formats                      */
/* -------------------------------------------------------------------------- */

typedef struct FzgxBuf {
    u8 *data;
    size_t len;
    size_t cap;
    int error;
} FzgxBuf;

static int buf_reserve(FzgxBuf *b, size_t extra) {
    size_t need;
    size_t new_cap;
    u8 *p;

    if (b->error) {
        return 0;
    }
    if (extra > SIZE_MAX - b->len) {
        b->error = 1;
        return 0;
    }
    need = b->len + extra;
    if (need <= b->cap) {
        return 1;
    }
    new_cap = b->cap ? b->cap : 256u;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2u) {
            new_cap = need;
            break;
        }
        new_cap *= 2u;
    }
    p = (u8 *)realloc(b->data, new_cap);
    if (p == NULL) {
        b->error = 1;
        return 0;
    }
    b->data = p;
    b->cap = new_cap;
    return 1;
}

static void buf_append(FzgxBuf *b, const void *src, size_t n) {
    if (n == 0u || !buf_reserve(b, n)) {
        return;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void buf_append_zero(FzgxBuf *b, size_t n) {
    if (n == 0u || !buf_reserve(b, n)) {
        return;
    }
    memset(b->data + b->len, 0, n);
    b->len += n;
}

static void buf_pad32(FzgxBuf *b) {
    size_t rem = b->len & 31u;
    if (rem != 0u) {
        buf_append_zero(b, 32u - rem);
    }
}

static void buf_append_be32_words(FzgxBuf *b, const u8 *src, size_t count) {
    size_t i;
    if (!buf_reserve(b, count * 4u)) {
        return;
    }
    for (i = 0u; i < count; i++) {
        u32 w = fzgx_be32(src + i * 4u);
        memcpy(b->data + b->len, &w, 4u);
        b->len += 4u;
    }
}

/* -------------------------------------------------------------------------- */
/* .gma (AvModel / AvModelArchive) 64-bit host-order converter                */
/* Reference: fzero-gx-decomp/tools/consolidate/hostmodel_convert.py          */
/* -------------------------------------------------------------------------- */

static int check_range(size_t offset, size_t size, size_t limit) {
    return offset <= limit && size <= limit - offset;
}

static int convert_layer(const u8 *src, size_t at, size_t limit, AvTexture *out) {
    if (!check_range(at, 0x20u, limit)) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->flags = fzgx_be32(src + at + 0x00u);
    out->index = fzgx_be16(src + at + 0x04u);
    out->lod_bias = (s8)src[at + 0x06u];
    out->max_aniso = src[at + 0x07u];
    out->object = (void *)(uintptr_t)fzgx_be32(src + at + 0x08u);
    out->strength = src[at + 0x0Cu];
    out->replaceable = src[at + 0x0Du];
    /* 0x0E..0x0F unused halfword in file */
    out->blend = fzgx_be32(src + at + 0x10u);
    out->image = (void *)(uintptr_t)fzgx_be32(src + at + 0x14u);
    memcpy(out->pad_18, src + at + 0x18u, 8u);
    return 1;
}

static int convert_material(const u8 *src, size_t at, size_t limit, AvMaterial *out, u8 *out_lists, u32 out_sizes[2]) {
    u32 raw_f;
    if (!check_range(at, 0x60u, limit)) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->flags = fzgx_be32(src + at + 0x00u);
    memcpy(&out->material, src + at + 0x04u, 4u);
    memcpy(&out->ambient, src + at + 0x08u, 4u);
    memcpy(&out->specular, src + at + 0x0Cu, 4u);
    out->unread_byte = src[at + 0x10u];
    out->alpha = src[at + 0x11u];
    out->textureCount = src[at + 0x12u];
    out->lists = src[at + 0x13u];
    out->unread_byte_14 = src[at + 0x14u];
    out->id = src[at + 0x15u];
    out->textures[0] = fzgx_be16(src + at + 0x16u);
    out->textures[1] = fzgx_be16(src + at + 0x18u);
    out->textures[2] = fzgx_be16(src + at + 0x1Au);
    out->vertexAttributes = fzgx_be32(src + at + 0x1Cu);
    memcpy(out->matrices, src + at + 0x20u, 8u);
    out->listSize[0] = fzgx_be32(src + at + 0x28u);
    out->listSize[1] = fzgx_be32(src + at + 0x2Cu);
    raw_f = fzgx_be32(src + at + 0x30u);
    memcpy(&out->center.x, &raw_f, 4u);
    raw_f = fzgx_be32(src + at + 0x34u);
    memcpy(&out->center.y, &raw_f, 4u);
    raw_f = fzgx_be32(src + at + 0x38u);
    memcpy(&out->center.z, &raw_f, 4u);
    raw_f = fzgx_be32(src + at + 0x3Cu);
    memcpy(&out->refractionScale, &raw_f, 4u);
    out->blend = fzgx_be32(src + at + 0x40u);
    memcpy(out->pad_44, src + at + 0x44u, 4u);
    out->skinnedList[0] = (void *)(uintptr_t)fzgx_be32(src + at + 0x48u);
    out->skinnedList[1] = (void *)(uintptr_t)fzgx_be32(src + at + 0x4Cu);
    out->skinnedSize[0] = fzgx_be32(src + at + 0x50u);
    out->skinnedSize[1] = fzgx_be32(src + at + 0x54u);
    memcpy(out->pad_58, src + at + 0x58u, 8u);

    if (out_lists != NULL) {
        *out_lists = out->lists;
    }
    if (out_sizes != NULL) {
        out_sizes[0] = out->listSize[0];
        out_sizes[1] = out->listSize[1];
    }
    return 1;
}

static int convert_display_lists(const u8 *src, size_t at, u32 count, size_t limit, FzgxBuf *out) {
    u32 i;
    for (i = 0u; i < count; i++) {
        AvMaterial mat;
        u8 lists = 0u;
        u32 sizes[2] = {0u, 0u};
        int bit;

        if (!convert_material(src, at, limit, &mat, &lists, sizes)) {
            return 0;
        }
        buf_append(out, &mat, sizeof(mat));
        at += 0x60u;

        for (bit = 0; bit < 2; bit++) {
            if ((lists >> bit) & 1u) {
                if (!check_range(at, sizes[bit], limit)) {
                    return 0;
                }
                buf_append(out, src + at, sizes[bit]);
                at += sizes[bit];
            }
        }
        if ((lists & 0x0Cu) != 0u) {
            AvExtraLists extra;
            u32 total;
            if (!check_range(at, 32u, limit)) {
                return 0;
            }
            memcpy(extra.matrices, src + at, 8u);
            extra.listSize[0] = fzgx_be32(src + at + 8u);
            extra.listSize[1] = fzgx_be32(src + at + 12u);
            memcpy(extra.pad_10, src + at + 16u, 16u);
            buf_append(out, &extra, sizeof(extra));
            at += 32u;
            total = extra.listSize[0] + extra.listSize[1];
            if (!check_range(at, total, limit)) {
                return 0;
            }
            buf_append(out, src + at, total);
            at += total;
        }
        if ((out->len & 7u) != 0u) {
            return 0;
        }
    }
    return !out->error;
}

static int convert_effective(const u8 *src, size_t skin, u32 count, u32 flags, size_t limit, FzgxBuf *out) {
    u32 vertices, source_at, vertex_at, list_at;
    u32 rest[3];
    u32 i;
    size_t entries = 0u;
    size_t base_len = out->len;
    u32 new_vertex_at, new_source_at, new_list_at;
    u32 hdr[8];

    if (!check_range(skin, 32u, limit)) {
        return 0;
    }
    if ((flags & 1u) != 0u) {
        return 0; /* 16-bit index lists not present in retail */
    }
    vertices = fzgx_be32(src + skin + 0u);
    source_at = fzgx_be32(src + skin + 4u);
    vertex_at = fzgx_be32(src + skin + 8u);
    list_at = fzgx_be32(src + skin + 12u);
    rest[0] = fzgx_be32(src + skin + 20u);
    rest[1] = fzgx_be32(src + skin + 24u);
    rest[2] = fzgx_be32(src + skin + 28u);

    /* Reserve 32-byte AvSkinList header */
    buf_append_zero(out, 32u);

    for (i = 0u; i < count; i++) {
        AvMaterial mat;
        u32 sizes[2] = {0u, 0u};
        if (!convert_material(src, skin + 32u + (size_t)i * 0x60u, limit, &mat, NULL, sizes)) {
            return 0;
        }
        buf_append(out, &mat, sizeof(mat));
        entries += (size_t)sizes[0] + (size_t)sizes[1];
    }

    /* Pad relative to skin start */
    while (((out->len - base_len) & 31u) != 0u) {
        buf_append_zero(out, 1u);
    }
    new_vertex_at = (u32)(out->len - base_len);

    for (i = 0u; i < vertices; i++) {
        size_t vat = skin + vertex_at + (size_t)i * 64u;
        if (!check_range(vat, 64u, limit)) {
            return 0;
        }
        /* 12 floats (pos, normal, 3x UV), then 16 raw bytes (colour + skin source counts) */
        buf_append_be32_words(out, src + vat, 12u);
        buf_append(out, src + vat + 48u, 16u);
    }

    new_source_at = (u32)(out->len - base_len);
    if ((flags & AV_MODEL_SKINNED) != 0u) {
        size_t sat = skin + source_at;
        size_t src_count;
        if (list_at < source_at || !check_range(sat, list_at - source_at, limit)) {
            return 0;
        }
        src_count = (list_at - source_at) / 32u;
        for (i = 0u; i < src_count; i++) {
            size_t e = sat + (size_t)i * 32u;
            u16 h0 = fzgx_be16(src + e + 24u);
            u16 h1 = fzgx_be16(src + e + 26u);
            u32 w = fzgx_be32(src + e + 28u);
            buf_append_be32_words(out, src + e, 6u);
            buf_append(out, &h0, 2u);
            buf_append(out, &h1, 2u);
            buf_append(out, &w, 4u);
        }
    }

    while (((out->len - base_len) & 31u) != 0u) {
        buf_append_zero(out, 1u);
    }
    new_list_at = (u32)(out->len - base_len);

    if (!check_range(skin + list_at, entries * 4u, limit)) {
        return 0;
    }
    buf_append_be32_words(out, src + skin + list_at, entries);

    if ((flags & AV_MODEL_SKINNED) == 0u) {
        new_source_at = new_list_at;
    }

    if (out->error) {
        return 0;
    }
    hdr[0] = vertices;
    hdr[1] = new_source_at;
    hdr[2] = new_vertex_at;
    hdr[3] = new_list_at;
    hdr[4] = new_list_at;
    hdr[5] = rest[0];
    hdr[6] = rest[1];
    hdr[7] = rest[2];
    memcpy(out->data + base_len, hdr, sizeof(hdr));
    return 1;
}

static int convert_model_into(const u8 *src, size_t at, size_t limit, FzgxBuf *out) {
    u32 magic, flags, material_at, objects, skinned_end, skinned_size;
    u16 textures, opaque, translucent;
    u8 matrices, unused_byte;
    u32 raw_f;
    u32 i;
    size_t model_start = out->len;
    AvModel hdr;

    if (!check_range(at, 0x40u, limit)) {
        return 0;
    }
    magic = fzgx_be32(src + at + 0x00u);
    if (magic != FZGX_GCMF_MAGIC) {
        return 0;
    }
    flags = fzgx_be32(src + at + 0x04u);
    textures = fzgx_be16(src + at + 0x18u);
    opaque = fzgx_be16(src + at + 0x1Au);
    translucent = fzgx_be16(src + at + 0x1Cu);
    matrices = src[at + 0x1Eu];
    unused_byte = src[at + 0x1Fu];
    material_at = fzgx_be32(src + at + 0x20u);
    objects = fzgx_be32(src + at + 0x24u);
    skinned_end = fzgx_be32(src + at + 0x30u);
    skinned_size = fzgx_be32(src + at + 0x34u);

    if (!check_range(at, material_at, limit)) {
        return 0;
    }

    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = magic;
    hdr.flags = flags;
    raw_f = fzgx_be32(src + at + 0x08u);
    memcpy(&hdr.center.x, &raw_f, 4u);
    raw_f = fzgx_be32(src + at + 0x0Cu);
    memcpy(&hdr.center.y, &raw_f, 4u);
    raw_f = fzgx_be32(src + at + 0x10u);
    memcpy(&hdr.center.z, &raw_f, 4u);
    raw_f = fzgx_be32(src + at + 0x14u);
    memcpy(&hdr.radius, &raw_f, 4u);
    hdr.textureCount = textures;
    hdr.opaqueCount = opaque;
    hdr.translucentCount = translucent;
    hdr.matrixCount = matrices;
    hdr.unused_byte = unused_byte;
    hdr.textureObjects = (void *)(uintptr_t)objects;
    memcpy(hdr.matrices, src + at + 0x28u, 8u);
    hdr.skinnedEnd = (u8 *)(uintptr_t)skinned_end;
    hdr.skinnedSize = skinned_size;

    buf_append_zero(out, sizeof(AvModel));

    for (i = 0u; i < textures; i++) {
        AvTexture layer;
        if (!convert_layer(src, at + 0x40u + (size_t)i * 0x20u, at + material_at, &layer)) {
            return 0;
        }
        buf_append(out, &layer, sizeof(layer));
    }
    if (matrices > 0u) {
        size_t mat_at = at + 0x40u + (size_t)textures * 0x20u;
        if (!check_range(mat_at, (size_t)matrices * 48u, at + material_at)) {
            return 0;
        }
        buf_append_be32_words(out, src + mat_at, (size_t)matrices * 12u);
    }

    /* Pad relative to model_start */
    while (((out->len - model_start) & 31u) != 0u) {
        buf_append_zero(out, 1u);
    }
    hdr.materialOffset = (u32)(out->len - model_start);
    if (out->error) {
        return 0;
    }
    memcpy(out->data + model_start, &hdr, sizeof(hdr));

    if ((flags & AV_MODEL_CPU_VERTICES) != 0u) {
        if (!convert_effective(src, at + material_at, (u32)opaque + (u32)translucent, flags, limit, out)) {
            return 0;
        }
    } else {
        if (!convert_display_lists(src, at + material_at, (u32)opaque + (u32)translucent, limit, out)) {
            return 0;
        }
    }

    while (((out->len - model_start) & 31u) != 0u) {
        buf_append_zero(out, 1u);
    }
    return !out->error;
}

void *fzgx_gma_convert_single_model(const void *raw_model, size_t raw_size, size_t *out_size) {
    const u8 *src = (const u8 *)raw_model;
    size_t limit = raw_size ? raw_size : (SIZE_MAX / 2u);
    FzgxBuf out = {NULL, 0u, 0u, 0};

    if (src == NULL) {
        return NULL;
    }
    if (!convert_model_into(src, 0u, limit, &out)) {
        free(out.data);
        return NULL;
    }
    if (out_size != NULL) {
        *out_size = out.len;
    }
    return out.data;
}

void *fzgx_gma_convert_single_model_alloc(const void *raw_model, size_t raw_size, void *(*alloc_fn)(u32)) {
    size_t conv_size = 0u;
    void *conv;
    void *dst;

    if (raw_model == NULL || alloc_fn == NULL) {
        return NULL;
    }
    /* Already host-order? */
    if (*(const u32 *)raw_model == FZGX_GCMF_MAGIC) {
        return NULL;
    }
    conv = fzgx_gma_convert_single_model(raw_model, raw_size, &conv_size);
    if (conv == NULL) {
        return NULL;
    }
    dst = alloc_fn((u32)((conv_size + 31u) & ~31u));
    if (dst != NULL) {
        memcpy(dst, conv, conv_size);
    }
    free(conv);
    return dst;
}

typedef struct GmaUniqueOff {
    u32 old_off;
    u64 new_off;
} GmaUniqueOff;

static int cmp_u32_asc(const void *a, const void *b) {
    u32 va = *(const u32 *)a;
    u32 vb = *(const u32 *)b;
    return (va > vb) - (va < vb);
}

void *fzgx_gma_convert_archive(const void *raw_file, size_t raw_size, size_t *out_size) {
    const u8 *src = (const u8 *)raw_file;
    size_t limit = raw_size ? raw_size : (SIZE_MAX / 2u);
    u32 count, models_at;
    u32 i;
    u32 *raw_offsets = NULL;
    u32 *raw_names = NULL;
    u32 *sorted = NULL;
    GmaUniqueOff *unique = NULL;
    size_t n_valid = 0u;
    size_t n_unique = 0u;
    size_t names_start, names_len;
    FzgxBuf models_buf = {NULL, 0u, 0u, 0};
    FzgxBuf head_buf = {NULL, 0u, 0u, 0};
    u32 header_words[2];

    if (src == NULL || !check_range(0u, 8u, limit)) {
        return NULL;
    }
    count = fzgx_be32(src + 0u);
    models_at = fzgx_be32(src + 4u);
    names_start = 8u + (size_t)count * 8u;
    if (models_at < names_start || !check_range(0u, models_at, limit)) {
        return NULL;
    }
    names_len = models_at - names_start;

    if (count > 0u) {
        raw_offsets = (u32 *)malloc((size_t)count * sizeof(u32));
        raw_names = (u32 *)malloc((size_t)count * sizeof(u32));
        sorted = (u32 *)malloc((size_t)count * sizeof(u32));
        if (raw_offsets == NULL || raw_names == NULL || sorted == NULL) {
            goto fail;
        }
        for (i = 0u; i < count; i++) {
            raw_offsets[i] = fzgx_be32(src + 8u + (size_t)i * 8u);
            raw_names[i] = fzgx_be32(src + 8u + (size_t)i * 8u + 4u);
            if (raw_offsets[i] != FZGX_NO_MODEL_BE) {
                sorted[n_valid++] = raw_offsets[i];
            }
        }
        if (n_valid > 0u) {
            qsort(sorted, n_valid, sizeof(u32), cmp_u32_asc);
            unique = (GmaUniqueOff *)malloc(n_valid * sizeof(GmaUniqueOff));
            if (unique == NULL) {
                goto fail;
            }
            for (i = 0u; i < n_valid; i++) {
                if (i == 0u || sorted[i] != sorted[i - 1u]) {
                    unique[n_unique++].old_off = sorted[i];
                }
            }
        }
    }

    for (i = 0u; i < n_unique; i++) {
        size_t start_at = (size_t)models_at + (size_t)unique[i].old_off;
        size_t model_limit = (i + 1u < n_unique) ? ((size_t)models_at + (size_t)unique[i + 1u].old_off) : limit;
        unique[i].new_off = (u64)models_buf.len;
        if (!convert_model_into(src, start_at, model_limit, &models_buf)) {
            goto fail;
        }
    }

    buf_append_zero(&head_buf, 8u);
    for (i = 0u; i < count; i++) {
        u64 entry_words[2];
        if (raw_offsets[i] == FZGX_NO_MODEL_BE) {
            entry_words[0] = UINT64_MAX;
        } else {
            size_t j;
            u64 mapped = UINT64_MAX;
            for (j = 0u; j < n_unique; j++) {
                if (unique[j].old_off == raw_offsets[i]) {
                    mapped = unique[j].new_off;
                    break;
                }
            }
            entry_words[0] = mapped;
        }
        entry_words[1] = (u64)raw_names[i];
        buf_append(&head_buf, entry_words, sizeof(entry_words));
    }
    buf_append(&head_buf, src + names_start, names_len);
    buf_pad32(&head_buf);

    header_words[0] = count;
    header_words[1] = (u32)head_buf.len;
    if (head_buf.error) {
        goto fail;
    }
    memcpy(head_buf.data, header_words, sizeof(header_words));
    buf_append(&head_buf, models_buf.data, models_buf.len);
    if (head_buf.error) {
        goto fail;
    }

    free(raw_offsets);
    free(raw_names);
    free(sorted);
    free(unique);
    free(models_buf.data);

    if (out_size != NULL) {
        *out_size = head_buf.len;
    }
    return head_buf.data;

fail:
    free(raw_offsets);
    free(raw_names);
    free(sorted);
    free(unique);
    free(models_buf.data);
    free(head_buf.data);
    return NULL;
}

/* -------------------------------------------------------------------------- */
/* Managed table for archive_key -> converted GMA buffer                      */
/* -------------------------------------------------------------------------- */

typedef struct GmaTrackedEntry {
    void *key;
    void *converted;
} GmaTrackedEntry;

static GmaTrackedEntry *s_gma_table = NULL;
static size_t s_gma_count = 0u;
static size_t s_gma_cap = 0u;

static int is_gma_raw_big_endian(const void *raw_file) {
    const u8 *b = (const u8 *)raw_file;
    u32 raw_count;
    u32 count, models_at;
    u32 i;

    if (b == NULL) {
        return 0;
    }
    memcpy(&raw_count, b, 4u);
    if (raw_count == 0u) {
        return 0;
    }
    /* If low 16 bits are zero and high 16 bits are non-zero, count is big-endian. */
    if ((raw_count & 0x0000FFFFu) != 0u) {
        return 0;
    }
    count = fzgx_bswap32(raw_count);
    models_at = fzgx_be32(b + 4u);
    if (models_at < 8u + count * 8u) {
        return 0;
    }
    for (i = 0u; i < count; i++) {
        u32 off = fzgx_be32(b + 8u + (size_t)i * 8u);
        if (off != FZGX_NO_MODEL_BE) {
            return fzgx_be32(b + models_at + off) == FZGX_GCMF_MAGIC;
        }
    }
    return 1;
}

void *fzgx_gma_prepare_archive(void *archive_key, void *file_buf) {
    void *converted;
    size_t i;

    if (file_buf == NULL || !is_gma_raw_big_endian(file_buf)) {
        return file_buf;
    }
    converted = fzgx_gma_convert_archive(file_buf, 0u, NULL);
    if (converted == NULL) {
        return file_buf;
    }

    for (i = 0u; i < s_gma_count; i++) {
        if (s_gma_table[i].key == archive_key) {
            free(s_gma_table[i].converted);
            s_gma_table[i].converted = converted;
            return converted;
        }
    }
    if (s_gma_count == s_gma_cap) {
        size_t new_cap = s_gma_cap ? s_gma_cap * 2u : 32u;
        GmaTrackedEntry *p = (GmaTrackedEntry *)realloc(s_gma_table, new_cap * sizeof(GmaTrackedEntry));
        if (p != NULL) {
            s_gma_table = p;
            s_gma_cap = new_cap;
        }
    }
    if (s_gma_count < s_gma_cap) {
        s_gma_table[s_gma_count].key = archive_key;
        s_gma_table[s_gma_count].converted = converted;
        s_gma_count++;
    }
    return converted;
}

void fzgx_gma_release_archive(void *archive_key) {
    size_t i;
    for (i = 0u; i < s_gma_count; i++) {
        if (s_gma_table[i].key == archive_key) {
            free(s_gma_table[i].converted);
            s_gma_table[i] = s_gma_table[s_gma_count - 1u];
            s_gma_count--;
            return;
        }
    }
}

void fzgx_gma_reset(void) {
    size_t i;
    for (i = 0u; i < s_gma_count; i++) {
        free(s_gma_table[i].converted);
    }
    free(s_gma_table);
    s_gma_table = NULL;
    s_gma_count = 0u;
    s_gma_cap = 0u;
}
