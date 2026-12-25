#ifndef FZGX_PORT_DECOMP_HOST_ORDER_H
#define FZGX_PORT_DECOMP_HOST_ORDER_H

/*
 * Disc-to-host byte order fixups for decomp TUs that read big-endian disc structures with
 * native loads. Called from downstream overlay patches (patches/decomp/) at the point where a
 * TU first takes ownership of a loaded buffer.
 */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Converts a loaded U8 archive (.arc: 0x55AA382D header + FST node table) to host order in
 * place, as arc.c (ARCInitHandle) expects. The string table and file data are untouched.
 * Idempotent: a buffer already in host order, or not an archive, is left as is.
 */
void fzgx_arc_to_host_order(void *archive);

/* Reads fstStart and fstSize from a 0x20-byte ARCHeader whether big-endian or host-order. */
void fzgx_arc_header_get_fst(const void *header_buf, u32 *out_fst_start, u32 *out_fst_size);

/* Reads the entry type byte from a host-order ARCEntry (top byte of word 0). */
u8 fzgx_arc_entry_type(const void *entry);

/*
 * Converts a loaded .tpl (AvTextureFile) header + entry table to host order in place.
 * Pixel tiles remain big-endian for the GX layer. Idempotent.
 */
void fzgx_tpl_to_host_order(void *tpl_buf);

/*
 * Rebuilds a big-endian 32-bit .gma archive or single GCMF model into a 64-bit host-order
 * buffer allocated with malloc(). Returns NULL on format error.
 */
void *fzgx_gma_convert_archive(const void *raw_file, size_t raw_size, size_t *out_size);
void *fzgx_gma_convert_single_model(const void *raw_model, size_t raw_size, size_t *out_size);
void *fzgx_gma_convert_single_model_alloc(const void *raw_model, size_t raw_size, void *(*alloc_fn)(u32));

/*
 * Hooks for avdisp.c / avload.c: transparently converts a raw big-endian .gma archive and
 * tracks the host buffer by archive_key until fzgx_gma_release_archive(archive_key).
 */
void *fzgx_gma_prepare_archive(void *archive_key, void *file_buf);
void fzgx_gma_release_archive(void *archive_key);
void fzgx_gma_reset(void);

/*
 * Rebuilds a big-endian 32-bit decompressed stage/COLI_COURSE*.lz buffer into a 64-bit
 * host-order CourseFile graph. fzgx_course_prepare() manages the active course allocation.
 */
void *fzgx_course_convert(const void *raw_data, size_t raw_size, size_t *out_size);
void *fzgx_course_prepare(const void *raw_data, size_t raw_size);
void fzgx_course_reset(void);

/*
 * Animation format converters:
 * - .skl (Skeleton): in-place host-endian swap (idempotent).
 * - .mal (MotaFile): in-place host-endian swap (idempotent).
 * - .mta (MotionArchive): 32-bit BE -> 64-bit host-order rebuild + tracked lifecycle.
 */
void fzgx_skl_to_host_order(void *skl_buf);
void fzgx_mal_to_host_order(void *mal_buf);
void *fzgx_mta_convert(const void *raw_data, size_t raw_size, size_t *out_size);
void *fzgx_mta_prepare(void *raw_buf, size_t raw_size);
void *fzgx_mta_release(void *ptr);
void fzgx_mta_reset(void);

/*
 * Miscellaneous asset converters:
 * - .fmi (CarFmi, 0x320 bytes): in-place field-by-field swap.
 * - cam/livecam_*.bin: in-place array swaps for keys, records, and ball points.
 * - dlg/<name>_int*.bin: expands 16 x 0x138 -> 16 x 0x140 in a buffer allocated with +0x80 bytes.
 * - .ltt (RobLipFile): in-place swap + bitfield reversal (idempotent).
 * - snd/normal_se/PACK*: in-place SndFileHeader / SndBank / SndFileChunk swap (idempotent).
 */
void fzgx_fmi_to_host_order(void *fmi_buf);
void fzgx_livecam_keys_to_host_order(void *buf, u32 count);
void fzgx_livecam_records_to_host_order(void *buf, u32 count);
void fzgx_livecam_balls_to_host_order(void *buf, u32 count);
void fzgx_interview_scripts_to_host_order(void *buf, size_t raw_size);
void fzgx_ltt_to_host_order(void *ltt_buf);
void fzgx_snd_pack_to_host_order(void *pack_buf, size_t size);

/*
 * Bidirectional (involution) converters for Dolphin-compatible big-endian memory card files
 * and disc ghosts. Swap after CRC check on load and before CRC calculation on save.
 */
void fzgx_game_progress_bswap(void *gp_buf);
void fzgx_save_data_bswap(void *save_buf);
void fzgx_machine_record_bswap(void *rec_buf);
void fzgx_ghost_header_bswap(void *hdr_buf);
void fzgx_ghost_frames_bswap(void *frames_buf, u32 count);
void fzgx_ghost_data_bswap(void *ghost_buf);
void fzgx_memcard_payload_bswap(u8 file_type, void *payload, size_t payload_size);

#ifdef __cplusplus
}
#endif

#endif /* FZGX_PORT_DECOMP_HOST_ORDER_H */
