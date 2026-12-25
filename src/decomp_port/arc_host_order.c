#include "fzgx_port/decomp_host_order.h"

#define FZGX_U8_ARC_MAGIC 0x55AA382Du

void fzgx_arc_to_host_order(void *archive) {
    u32 *header = (u32 *)archive;
    u32 *nodes;
    u32 node_count;
    u32 i;

    if (header == NULL || header[0] == FZGX_U8_ARC_MAGIC || fzgx_bswap32(header[0]) != FZGX_U8_ARC_MAGIC) {
        return;
    }
    /* magic, FST (node table) offset, FST size incl. strings, file data offset */
    for (i = 0; i < 4; i++) {
        header[i] = fzgx_bswap32(header[i]);
    }
    /* Each node is three words: type << 24 | name offset, data offset / parent, size / next.
     * The root node's third word is the node count. */
    nodes = (u32 *)((u8 *)archive + header[1]);
    node_count = fzgx_bswap32(nodes[2]);
    for (i = 0; i < node_count * 3u; i++) {
        nodes[i] = fzgx_bswap32(nodes[i]);
    }
}

void fzgx_arc_header_get_fst(const void *header_buf, u32 *out_fst_start, u32 *out_fst_size) {
    const u32 *h = (const u32 *)header_buf;
    if (h == NULL) {
        if (out_fst_start != NULL) *out_fst_start = 0u;
        if (out_fst_size != NULL) *out_fst_size = 0u;
        return;
    }
    if (h[0] == FZGX_U8_ARC_MAGIC) {
        if (out_fst_start != NULL) *out_fst_start = h[1];
        if (out_fst_size != NULL) *out_fst_size = h[2];
    } else {
        if (out_fst_start != NULL) *out_fst_start = fzgx_bswap32(h[1]);
        if (out_fst_size != NULL) *out_fst_size = fzgx_bswap32(h[2]);
    }
}

u8 fzgx_arc_entry_type(const void *entry) {
    return (u8)((*(const u32 *)entry) >> 24);
}
