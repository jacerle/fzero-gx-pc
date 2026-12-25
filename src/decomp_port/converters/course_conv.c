#include "fzgx_port/decomp_host_order.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * Table-driven 32-bit big-endian -> 64-bit little-endian graph rebuilder for
 * stage/COLI_COURSE*.lz, mirroring fzero-gx-decomp/tools/consolidate/hostconv.py.
 */

enum {
    TY_FILE = 0,
    TY_SEGMENT,
    TY_CHECKPOINT,
    TY_TRACK_NODE,
    TY_TRACK_CURVES,
    TY_KEY,
    TY_CURVE,
    TY_WALL_FRAME,
    TY_ZONE,
    TY_LIST,
    TY_CELL,
    TY_TRIANGLE,
    TY_QUAD,
    TY_CELL_EXTRA,
    TY_INSTANCE,
    TY_MODEL_REF,
    TY_MODEL_SET,
    TY_MODEL_LOD,
    TY_MESH,
    TY_OBJECT,
    TY_MATRIX,
    TY_OBJECT_ANIM,
    TY_OBJECT_TRACK,
    TY_OBJECT_MOTION,
    TY_OBJECT_SKELETON,
    TY_MOTION_RANGE,
    TY_VOLUME,
    TY_SPAWN,
    TY_GATE,
    TY_STORY_OBJECT,
    TY_RECORD70,
    TY_RECORDA0,
    /* Primitive pseudo-types used as pointer targets (*f[1], *b[1], *h[LAST_INDEX], *c[NUL]) */
    TY_PRIM_F32,
    TY_PRIM_S8,
    TY_PRIM_S16,
    TY_PRIM_CHAR,
    TY_COUNT
};

typedef enum FieldKind {
    FK_S8 = 0,
    FK_U8,
    FK_PAD,
    FK_CHAR,
    FK_S16,
    FK_U16,
    FK_S32,
    FK_U32,
    FK_F32,
    FK_PTR
} FieldKind;

typedef enum CountMode {
    CM_NONE = 0,
    CM_CONST,
    CM_VAR,
    CM_PROD,       /* columns * rows */
    CM_LAST_ZONE,
    CM_LAST_INDEX,
    CM_NUL,
    CM_TOP_T,      /* max index + 1 across triangle grids t */
    CM_TOP_Q       /* max index + 1 across quad grids q */
} CountMode;

typedef struct FieldDesc {
    FieldKind kind;
    int target_type;   /* -1 for *- (ignored pointer) or non-pointer */
    CountMode cmode;
    int cval;          /* constant count or variable slot */
    int label_id;      /* >= 0 if this field sets a named variable */
    int label_idx;     /* array index for repeated named fields (e.g. 9i, 14*List) */
    size_t src_off;
    size_t dst_off;
} FieldDesc;

typedef struct TypeDesc {
    const char *name;
    const char *spec;
    FieldDesc *fields;
    size_t field_count;
    size_t field_cap;
    size_t src_size;
    size_t dst_size;
    size_t dst_align;
    int compiled;
} TypeDesc;

static TypeDesc s_types[TY_COUNT] = {
    [TY_FILE]            = {"File",
        "start=f f n=i *Segment[n] 4x *Zone[LAST_ZONE] cells=i *Cell[cells] *- *f[1] 4x *- 12x *- 4x *- "
        "objects=i 2i *Object[objects] 4x records=i *Instance[records] sets=i *ModelSet[sets] words=i *ModelRef[words] "
        "r70=i *Record70[r70] x B 2x *Curve[6] *b[1] ra0=i *RecordA0[ra0] *f[1] effects=i *Volume[effects] "
        "triggers=i *Volume[triggers] spawns=i *Spawn[spawns] gates=i *Gate[gates] stories=i *StoryObject[stories] "
        "*List[columns*rows] 4f columns=i rows=i", NULL, 0, 0, 0, 0, 0, 0},
    [TY_SEGMENT]         = {"Segment", "n=i *Checkpoint[n] *TrackNode[1]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_CHECKPOINT]      = {"Checkpoint", "2f f 3f 3f f 3f 3f 3f 2b 2x", NULL, 0, 0, 0, 0, 0, 0},
    [TY_TRACK_NODE]      = {"TrackNode", "I *TrackCurves[1] *WallFrame[1] n=i *TrackNode[n] 9f I 2f 8x i", NULL, 0, 0, 0, 0, 0, 0},
    [TY_TRACK_CURVES]    = {"TrackCurves", "n=9i 9*Key[n]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_KEY]             = {"Key", "i 4f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_CURVE]           = {"Curve", "n=i *Key[n]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_WALL_FRAME]      = {"WallFrame", "13f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_ZONE]            = {"Zone", "4f 2B 2x", NULL, 0, 0, 0, 0, 0, 0},
    [TY_LIST]            = {"List", "*h[LAST_INDEX]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_CELL]            = {"Cell",
        "3f 3h H *Curve[6] 3f *Triangle[top:t] t=14*List[columns*rows] 4f columns=i rows=i *Quad[top:q] "
        "q=14*List[columns*rows] 4x *- 4x *- 4x *- 4x *- instances=i *Instance[instances] models=i *ModelRef[models] 4x *- 8x "
        "*CellExtra[1] 12x I 2f 4*f[2] 912x", NULL, 0, 0, 0, 0, 0, 0},
    [TY_TRIANGLE]        = {"Triangle", "22f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_QUAD]            = {"Quad", "28f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_CELL_EXTRA]      = {"CellExtra", "4f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_INSTANCE]        = {"Instance", "*ModelSet[1] 3f 3h 2x 3f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_MODEL_REF]       = {"ModelRef", "*ModelSet[1]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_MODEL_SET]       = {"ModelSet", "I n=i *ModelLod[n] *Mesh[1]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_MODEL_LOD]       = {"ModelLod", "I *c[NUL] *- f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_MESH]            = {"Mesh", "I 4f t=i q=i *Triangle[t] *Quad[q]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_OBJECT]          = {"Object", "2I *ModelSet[1] 3f 3h H 3f f *ObjectAnim[1] *ObjectMotion[1] *ObjectSkeleton[1] *Matrix[1]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_MATRIX]          = {"Matrix", "12f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_OBJECT_ANIM]     = {"ObjectAnim", "2f 4i I 11ObjectTrack", NULL, 0, 0, 0, 0, 0, 0},
    [TY_OBJECT_TRACK]    = {"ObjectTrack", "4i n=i *Key[n]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_OBJECT_MOTION]   = {"ObjectMotion", "4*f[2] 3f 3h 2x 3f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_OBJECT_SKELETON] = {"ObjectSkeleton", "i *- n=i *MotionRange[n]", NULL, 0, 0, 0, 0, 0, 0},
    [TY_MOTION_RANGE]    = {"MotionRange", "2i 2B x b 4i", NULL, 0, 0, 0, 0, 0, 0},
    [TY_VOLUME]          = {"Volume", "3f 3h 2x 3f I", NULL, 0, 0, 0, 0, 0, 0},
    [TY_SPAWN]           = {"Spawn", "3f 3h 2x 3f I", NULL, 0, 0, 0, 0, 0, 0},
    [TY_GATE]            = {"Gate", "3f 3h 2x 2f 4x I", NULL, 0, 0, 0, 0, 0, 0},
    [TY_STORY_OBJECT]    = {"StoryObject", "2x 2B 3f *Curve[6] 9f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_RECORD70]        = {"Record70", "*- 32x *- 4x *- 4x *- 4x *- 4x *- 4x *- 4x *- 4x *- 16x", NULL, 0, 0, 0, 0, 0, 0},
    [TY_RECORDA0]        = {"RecordA0", "12x *- 4x *- 4x *- 128x", NULL, 0, 0, 0, 0, 0, 0},
    [TY_PRIM_F32]        = {"f", "f", NULL, 0, 0, 0, 0, 0, 0},
    [TY_PRIM_S8]         = {"b", "b", NULL, 0, 0, 0, 0, 0, 0},
    [TY_PRIM_S16]        = {"h", "h", NULL, 0, 0, 0, 0, 0, 0},
    [TY_PRIM_CHAR]       = {"c", "c", NULL, 0, 0, 0, 0, 0, 0},
};

/* Named variable IDs used within a single record's scope */
enum {
    LBL_NONE = -1,
    LBL_N = 0,
    LBL_START,
    LBL_CELLS,
    LBL_OBJECTS,
    LBL_RECORDS,
    LBL_SETS,
    LBL_WORDS,
    LBL_R70,
    LBL_RA0,
    LBL_EFFECTS,
    LBL_TRIGGERS,
    LBL_SPAWNS,
    LBL_GATES,
    LBL_STORIES,
    LBL_COLUMNS,
    LBL_ROWS,
    LBL_T,
    LBL_Q,
    LBL_INSTANCES,
    LBL_MODELS,
    LBL_COUNT
};

static int lookup_label(const char *s, size_t len) {
    static const char *const names[LBL_COUNT] = {
        "n", "start", "cells", "objects", "records", "sets", "words",
        "r70", "ra0", "effects", "triggers", "spawns", "gates", "stories",
        "columns", "rows", "t", "q", "instances", "models"
    };
    int i;
    for (i = 0; i < LBL_COUNT; i++) {
        if (strlen(names[i]) == len && memcmp(names[i], s, len) == 0) {
            return i;
        }
    }
    return LBL_NONE;
}

static int lookup_type(const char *s, size_t len) {
    int i;
    for (i = 0; i < TY_COUNT; i++) {
        if (strlen(s_types[i].name) == len && memcmp(s_types[i].name, s, len) == 0) {
            return i;
        }
    }
    return -1;
}

static int parse_prim_kind(char ch, FieldKind *out) {
    switch (ch) {
    case 'b': *out = FK_S8; return 1;
    case 'B': *out = FK_U8; return 1;
    case 'x': *out = FK_PAD; return 1;
    case 'c': *out = FK_CHAR; return 1;
    case 'h': *out = FK_S16; return 1;
    case 'H': *out = FK_U16; return 1;
    case 'i': *out = FK_S32; return 1;
    case 'I': *out = FK_U32; return 1;
    case 'f': *out = FK_F32; return 1;
    default: return 0;
    }
}

static size_t kind_src_size(FieldKind k) {
    switch (k) {
    case FK_S8: case FK_U8: case FK_PAD: case FK_CHAR: return 1u;
    case FK_S16: case FK_U16: return 2u;
    default: return 4u;
    }
}

static size_t kind_dst_size(FieldKind k) {
    if (k == FK_PTR) {
        return 8u;
    }
    return kind_src_size(k);
}

static void type_add_field(TypeDesc *td, const FieldDesc *f) {
    if (td->field_count == td->field_cap) {
        size_t nc = td->field_cap ? td->field_cap * 2u : 16u;
        FieldDesc *p = (FieldDesc *)realloc(td->fields, nc * sizeof(FieldDesc));
        if (p == NULL) {
            return;
        }
        td->fields = p;
        td->field_cap = nc;
    }
    td->fields[td->field_count++] = *f;
}

static void compile_type(int tid);

static void compile_type_into(TypeDesc *dst_td, const char *spec, size_t *src_at, size_t *dst_at,
                              size_t *widest, int embedded_idx) {
    const char *p = spec;

    while (*p != '\0') {
        const char *tok_start;
        size_t tok_len;
        int label_id = LBL_NONE;
        int times = 1;
        int is_ptr = 0;
        const char *code_start;
        size_t code_len;
        const char *count_start = NULL;
        size_t count_len = 0u;
        const char *cur;
        const char *end;
        int i;

        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        tok_start = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            p++;
        }
        tok_len = (size_t)(p - tok_start);
        cur = tok_start;
        end = tok_start + tok_len;

        /* Optional label= */
        {
            const char *eq = (const char *)memchr(cur, '=', (size_t)(end - cur));
            if (eq != NULL) {
                label_id = lookup_label(cur, (size_t)(eq - cur));
                cur = eq + 1;
            }
        }
        /* Optional repeat count */
        if (cur < end && isdigit((unsigned char)*cur)) {
            times = 0;
            while (cur < end && isdigit((unsigned char)*cur)) {
                times = times * 10 + (*cur - '0');
                cur++;
            }
        }
        /* Optional * */
        if (cur < end && *cur == '*') {
            is_ptr = 1;
            cur++;
        }
        /* Code up to '[' or end */
        code_start = cur;
        {
            const char *br = (const char *)memchr(cur, '[', (size_t)(end - cur));
            if (br != NULL) {
                code_len = (size_t)(br - cur);
                count_start = br + 1;
                count_len = (size_t)((end - 1) - count_start); /* strip ']' */
            } else {
                code_len = (size_t)(end - cur);
            }
        }

        if (is_ptr) {
            int target_tid = -1;
            CountMode cmode = CM_NONE;
            int cval = 0;

            if (!(code_len == 1u && code_start[0] == '-')) {
                target_tid = lookup_type(code_start, code_len);
            }
            if (count_start != NULL && count_len > 0u) {
                if (count_len == 9u && memcmp(count_start, "LAST_ZONE", 9u) == 0) {
                    cmode = CM_LAST_ZONE;
                } else if (count_len == 10u && memcmp(count_start, "LAST_INDEX", 10u) == 0) {
                    cmode = CM_LAST_INDEX;
                } else if (count_len == 3u && memcmp(count_start, "NUL", 3u) == 0) {
                    cmode = CM_NUL;
                } else if (count_len == 5u && memcmp(count_start, "top:t", 5u) == 0) {
                    cmode = CM_TOP_T;
                } else if (count_len == 5u && memcmp(count_start, "top:q", 5u) == 0) {
                    cmode = CM_TOP_Q;
                } else if (count_len == 12u && memcmp(count_start, "columns*rows", 12u) == 0) {
                    cmode = CM_PROD;
                } else if (isdigit((unsigned char)count_start[0])) {
                    cmode = CM_CONST;
                    cval = atoi(count_start);
                } else {
                    cmode = CM_VAR;
                    cval = lookup_label(count_start, count_len);
                }
            }

            for (i = 0; i < times; i++) {
                FieldDesc fd;
                size_t dalign = 8u;
                size_t salign = 4u;
                *src_at = (*src_at + salign - 1u) & ~(salign - 1u);
                *dst_at = (*dst_at + dalign - 1u) & ~(dalign - 1u);
                fd.kind = FK_PTR;
                fd.target_type = target_tid;
                fd.cmode = cmode;
                fd.cval = cval;
                fd.label_id = label_id;
                fd.label_idx = (embedded_idx >= 0) ? embedded_idx : i;
                fd.src_off = *src_at;
                fd.dst_off = *dst_at;
                type_add_field(dst_td, &fd);
                *src_at += 4u;
                *dst_at += 8u;
                if (dalign > *widest) {
                    *widest = dalign;
                }
            }
        } else {
            FieldKind pk;
            if (code_len == 1u && parse_prim_kind(code_start[0], &pk)) {
                size_t ssz = kind_src_size(pk);
                size_t dsz = kind_dst_size(pk);
                for (i = 0; i < times; i++) {
                    FieldDesc fd;
                    *src_at = (*src_at + ssz - 1u) & ~(ssz - 1u);
                    *dst_at = (*dst_at + dsz - 1u) & ~(dsz - 1u);
                    fd.kind = pk;
                    fd.target_type = -1;
                    fd.cmode = CM_NONE;
                    fd.cval = 0;
                    fd.label_id = label_id;
                    fd.label_idx = (embedded_idx >= 0) ? embedded_idx : i;
                    fd.src_off = *src_at;
                    fd.dst_off = *dst_at;
                    type_add_field(dst_td, &fd);
                    *src_at += ssz;
                    *dst_at += dsz;
                    if (dsz > *widest) {
                        *widest = dsz;
                    }
                }
            } else {
                /* Embedded struct (e.g. 11ObjectTrack) */
                int inner_tid = lookup_type(code_start, code_len);
                compile_type(inner_tid);
                {
                    size_t ialign = s_types[inner_tid].dst_align;
                    for (i = 0; i < times; i++) {
                        *dst_at = (*dst_at + ialign - 1u) & ~(ialign - 1u);
                        compile_type_into(dst_td, s_types[inner_tid].spec, src_at, dst_at, widest, i);
                        *dst_at = (*dst_at + ialign - 1u) & ~(ialign - 1u);
                    }
                    if (ialign > *widest) {
                        *widest = ialign;
                    }
                }
            }
        }
    }
}

static void compile_type(int tid) {
    TypeDesc *td = &s_types[tid];
    size_t src_at = 0u;
    size_t dst_at = 0u;
    size_t widest = 1u;

    if (td->compiled) {
        return;
    }
    td->compiled = 1;
    compile_type_into(td, td->spec, &src_at, &dst_at, &widest, -1);
    dst_at = (dst_at + widest - 1u) & ~(widest - 1u);
    td->src_size = src_at;
    td->dst_size = dst_at;
    td->dst_align = widest;
}

static void compile_all_types(void) {
    static int done = 0;
    int i;
    if (done) {
        return;
    }
    for (i = 0; i < TY_COUNT; i++) {
        compile_type(i);
    }
    done = 1;
}

/* -------------------------------------------------------------------------- */
/* Discovery hash set & worklist                                              */
/* -------------------------------------------------------------------------- */

typedef struct RecKey {
    u32 at;
    u32 tid;
    u64 moved;
} RecKey;

typedef struct RecTable {
    RecKey *items;
    size_t count;
    size_t cap;
    /* Open-addressing hash index into items[] (+1 so 0 = empty) */
    size_t *slots;
    size_t slot_mask;
} RecTable;

static u64 hash_key(u32 at, u32 tid) {
    u64 h = ((u64)at << 16) ^ (u64)tid;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return h;
}

static int rectab_rehash(RecTable *rt, size_t new_slots) {
    size_t *slots = (size_t *)calloc(new_slots, sizeof(size_t));
    size_t mask = new_slots - 1u;
    size_t i;
    if (slots == NULL) {
        return 0;
    }
    for (i = 0u; i < rt->count; i++) {
        size_t pos = (size_t)(hash_key(rt->items[i].at, rt->items[i].tid) & mask);
        while (slots[pos] != 0u) {
            pos = (pos + 1u) & mask;
        }
        slots[pos] = i + 1u;
    }
    free(rt->slots);
    rt->slots = slots;
    rt->slot_mask = mask;
    return 1;
}

static int rectab_find(const RecTable *rt, u32 at, u32 tid, size_t *out_idx) {
    size_t pos;
    if (rt->slots == NULL) {
        return 0;
    }
    pos = (size_t)(hash_key(at, tid) & rt->slot_mask);
    while (rt->slots[pos] != 0u) {
        size_t idx = rt->slots[pos] - 1u;
        if (rt->items[idx].at == at && rt->items[idx].tid == tid) {
            if (out_idx != NULL) {
                *out_idx = idx;
            }
            return 1;
        }
        pos = (pos + 1u) & rt->slot_mask;
    }
    return 0;
}

static int rectab_insert(RecTable *rt, u32 at, u32 tid) {
    size_t pos;
    if (rectab_find(rt, at, tid, NULL)) {
        return 0; /* already present */
    }
    if (rt->slots == NULL || (rt->count + 1u) * 2u >= (rt->slot_mask + 1u)) {
        size_t ns = (rt->slots == NULL) ? 1024u : (rt->slot_mask + 1u) * 2u;
        if (!rectab_rehash(rt, ns)) {
            return -1;
        }
    }
    if (rt->count == rt->cap) {
        size_t nc = rt->cap ? rt->cap * 2u : 512u;
        RecKey *p = (RecKey *)realloc(rt->items, nc * sizeof(RecKey));
        if (p == NULL) {
            return -1;
        }
        rt->items = p;
        rt->cap = nc;
    }
    rt->items[rt->count].at = at;
    rt->items[rt->count].tid = tid;
    rt->items[rt->count].moved = 0u;
    pos = (size_t)(hash_key(at, tid) & rt->slot_mask);
    while (rt->slots[pos] != 0u) {
        pos = (pos + 1u) & rt->slot_mask;
    }
    rt->slots[pos] = rt->count + 1u;
    rt->count++;
    return 1;
}

typedef struct TodoItem {
    u32 tid;
    u32 at;
    u32 count;
} TodoItem;

typedef struct TodoStack {
    TodoItem *items;
    size_t count;
    size_t cap;
} TodoStack;

static int todo_push(TodoStack *st, u32 tid, u32 at, u32 count) {
    if (count == 0u) {
        return 1;
    }
    if (st->count == st->cap) {
        size_t nc = st->cap ? st->cap * 2u : 256u;
        TodoItem *p = (TodoItem *)realloc(st->items, nc * sizeof(TodoItem));
        if (p == NULL) {
            return 0;
        }
        st->items = p;
        st->cap = nc;
    }
    st->items[st->count].tid = tid;
    st->items[st->count].at = at;
    st->items[st->count].count = count;
    st->count++;
    return 1;
}

static int cmp_reckey(const void *a, const void *b) {
    const RecKey *ra = (const RecKey *)a;
    const RecKey *rb = (const RecKey *)b;
    if (ra->at != rb->at) {
        return (ra->at > rb->at) ? 1 : -1;
    }
    return (ra->tid > rb->tid) - (ra->tid < rb->tid);
}

static int check_bounds(size_t at, size_t sz, size_t total) {
    return at <= total && sz <= total - at;
}

static s32 read_field_s32(const u8 *src, size_t off, FieldKind kind) {
    switch (kind) {
    case FK_S8: return (s8)src[off];
    case FK_U8: case FK_PAD: case FK_CHAR: return (s32)src[off];
    case FK_S16: return (s16)fzgx_be16(src + off);
    case FK_U16: return (s32)fzgx_be16(src + off);
    default: return (s32)fzgx_be32(src + off);
    }
}

void *fzgx_course_convert(const void *raw_data, size_t raw_size, size_t *out_size) {
    const u8 *src = (const u8 *)raw_data;
    RecTable rt = {NULL, 0u, 0u, NULL, 0u};
    TodoStack todo = {NULL, 0u, 0u};
    u8 *image = NULL;
    size_t out_len = 0u;
    size_t prev_end = 0u;
    u32 prev_tid = UINT32_MAX;
    size_t i;

    if (src == NULL || raw_size == 0u) {
        return NULL;
    }
    compile_all_types();

    if (!todo_push(&todo, TY_FILE, 0u, 1u)) {
        goto fail;
    }

    while (todo.count > 0u) {
        TodoItem item = todo.items[--todo.count];
        const TypeDesc *td = &s_types[item.tid];
        u32 idx;

        for (idx = 0u; idx < item.count; idx++) {
            u32 at = item.at + idx * (u32)td->src_size;
            int ins;
            /* Per-record named variable table: [label_id][index (up to 16)] */
            u32 named[LBL_COUNT][16];
            size_t fi;

            if (!check_bounds(at, td->src_size, raw_size)) {
                goto fail;
            }
            ins = rectab_insert(&rt, at, item.tid);
            if (ins < 0) {
                goto fail;
            }
            if (ins == 0) {
                continue; /* already visited */
            }

            memset(named, 0, sizeof(named));
            for (fi = 0u; fi < td->field_count; fi++) {
                const FieldDesc *fd = &td->fields[fi];
                if (fd->label_id != LBL_NONE && fd->label_idx < 16) {
                    named[fd->label_id][fd->label_idx] = (u32)read_field_s32(src, at + fd->src_off, fd->kind);
                }
            }

            for (fi = 0u; fi < td->field_count; fi++) {
                const FieldDesc *fd = &td->fields[fi];
                u32 target_at;
                u32 n = 0u;

                if (fd->kind != FK_PTR || fd->target_type < 0) {
                    continue;
                }
                target_at = fzgx_be32(src + at + fd->src_off);
                if (target_at == 0u) {
                    continue;
                }

                switch (fd->cmode) {
                case CM_CONST:
                    n = (u32)fd->cval;
                    break;
                case CM_VAR: {
                    int li = (fd->label_idx < 16) ? fd->label_idx : 0;
                    s32 v = (s32)named[fd->cval][li];
                    if (v == 0 && li != 0) {
                        v = (s32)named[fd->cval][0];
                    }
                    if (v < 0) {
                        goto fail;
                    }
                    n = (u32)v;
                    break;
                }
                case CM_PROD: {
                    s32 cols = (s32)named[LBL_COLUMNS][0];
                    s32 rows = (s32)named[LBL_ROWS][0];
                    if (cols < 0 || rows < 0) {
                        goto fail;
                    }
                    n = (u32)(cols * rows);
                    break;
                }
                case CM_LAST_ZONE: {
                    size_t zsz = s_types[TY_ZONE].src_size;
                    for (;;) {
                        u32 zat = target_at + n * (u32)zsz;
                        u32 raw_f1;
                        f32 f1;
                        if (!check_bounds(zat, zsz, raw_size)) {
                            goto fail;
                        }
                        raw_f1 = fzgx_be32(src + zat + 4u);
                        memcpy(&f1, &raw_f1, 4u);
                        n++;
                        if (!(f1 > -1.0f)) {
                            break;
                        }
                    }
                    break;
                }
                case CM_LAST_INDEX: {
                    for (;;) {
                        u32 iat = target_at + n * 2u;
                        s16 val;
                        if (!check_bounds(iat, 2u, raw_size)) {
                            goto fail;
                        }
                        val = (s16)fzgx_be16(src + iat);
                        n++;
                        if (val < 0) {
                            break;
                        }
                    }
                    break;
                }
                case CM_NUL: {
                    for (;;) {
                        u32 cat = target_at + n;
                        if (!check_bounds(cat, 1u, raw_size)) {
                            goto fail;
                        }
                        n++;
                        if (src[cat] == 0u) {
                            break;
                        }
                    }
                    break;
                }
                case CM_TOP_T:
                case CM_TOP_Q: {
                    int lbl = (fd->cmode == CM_TOP_T) ? LBL_T : LBL_Q;
                    s32 cols = (s32)named[LBL_COLUMNS][0];
                    s32 rows = (s32)named[LBL_ROWS][0];
                    int grid_i;
                    s32 cell_cnt = cols * rows;
                    if (cols < 0 || rows < 0) {
                        goto fail;
                    }
                    for (grid_i = 0; grid_i < 14; grid_i++) {
                        u32 gp = named[lbl][grid_i];
                        s32 ci;
                        if (gp == 0u) {
                            continue;
                        }
                        for (ci = 0; ci < cell_cnt; ci++) {
                            u32 lp;
                            if (!check_bounds((size_t)gp + (size_t)ci * 4u, 4u, raw_size)) {
                                goto fail;
                            }
                            lp = fzgx_be32(src + gp + (size_t)ci * 4u);
                            if (lp == 0u) {
                                continue;
                            }
                            for (;;) {
                                s16 v;
                                if (!check_bounds(lp, 2u, raw_size)) {
                                    goto fail;
                                }
                                v = (s16)fzgx_be16(src + lp);
                                if (v < 0) {
                                    break;
                                }
                                if ((u32)(v + 1) > n) {
                                    n = (u32)(v + 1);
                                }
                                lp += 2u;
                            }
                        }
                    }
                    break;
                }
                default:
                    break;
                }

                if (!todo_push(&todo, (u32)fd->target_type, target_at, n)) {
                    goto fail;
                }
            }
        }
    }

    /* Sort all discovered records by (at, tid) and assign 64-bit host offsets */
    qsort(rt.items, rt.count, sizeof(RecKey), cmp_reckey);
    if (!rectab_rehash(&rt, rt.slot_mask + 1u)) {
        goto fail;
    }

    for (i = 0u; i < rt.count; i++) {
        const TypeDesc *td = &s_types[rt.items[i].tid];
        if (rt.items[i].at < prev_end) {
            goto fail; /* overlapping records */
        }
        if (rt.items[i].at > prev_end || rt.items[i].tid != prev_tid) {
            out_len = (out_len + 7u) & ~(size_t)7u;
        }
        rt.items[i].moved = (u64)out_len;
        out_len += td->dst_size;
        prev_end = (size_t)rt.items[i].at + td->src_size;
        prev_tid = rt.items[i].tid;
    }

    out_len = (out_len + 31u) & ~(size_t)31u;
    image = (u8 *)calloc(1u, out_len ? out_len : 32u);
    if (image == NULL) {
        goto fail;
    }

    /* Emit every record in host little-endian layout with remapped 64-bit offsets */
    for (i = 0u; i < rt.count; i++) {
        const TypeDesc *td = &s_types[rt.items[i].tid];
        const u8 *srec = src + rt.items[i].at;
        u8 *drec = image + rt.items[i].moved;
        size_t fi;

        for (fi = 0u; fi < td->field_count; fi++) {
            const FieldDesc *fd = &td->fields[fi];
            const u8 *sf = srec + fd->src_off;
            u8 *df = drec + fd->dst_off;

            switch (fd->kind) {
            case FK_S8: case FK_U8: case FK_CHAR:
                *df = *sf;
                break;
            case FK_PAD:
                *df = 0u;
                break;
            case FK_S16: case FK_U16: {
                u16 v = fzgx_be16(sf);
                memcpy(df, &v, 2u);
                break;
            }
            case FK_S32: case FK_U32: case FK_F32: {
                u32 v = fzgx_be32(sf);
                memcpy(df, &v, 4u);
                break;
            }
            case FK_PTR: {
                u32 raw_off = fzgx_be32(sf);
                u64 mapped = 0u;
                if (raw_off != 0u && fd->target_type >= 0) {
                    size_t idx = 0u;
                    if (rectab_find(&rt, raw_off, (u32)fd->target_type, &idx)) {
                        mapped = rt.items[idx].moved;
                    }
                }
                memcpy(df, &mapped, 8u);
                break;
            }
            }
        }
    }

    free(rt.items);
    free(rt.slots);
    free(todo.items);
    if (out_size != NULL) {
        *out_size = out_len;
    }
    return image;

fail:
    free(rt.items);
    free(rt.slots);
    free(todo.items);
    free(image);
    return NULL;
}

static void *s_active_course_buf = NULL;

void *fzgx_course_prepare(const void *raw_data, size_t raw_size) {
    void *conv = fzgx_course_convert(raw_data, raw_size, NULL);
    if (conv == NULL) {
        return NULL;
    }
    free(s_active_course_buf);
    s_active_course_buf = conv;
    return conv;
}

void fzgx_course_reset(void) {
    free(s_active_course_buf);
    s_active_course_buf = NULL;
}
