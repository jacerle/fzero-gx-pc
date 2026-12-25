/*
 * Remaining THP/JpegDec stubs and the uncalled ADXSTM_GetNumSctIbuf symbol
 * referenced by ADXT_GetIbufRemainTime in src/dol/adx/adx_tlk.c
 * (see fzero-gx-decomp/docs/PLATFORM_BOUNDARY.md).
 */

#include "dol/thp.h"
#include "sofdec/adx_lib.h"

#include <string.h>

s32 ADXSTM_GetNumSctIbuf(ADXStream *stream) {
    (void)stream;
    return 0;
}

/* ---------------------------------------------------------------- THP / JpegDec stubs */

int JpegDecReadInfo(u8 *data, JpegInfo *info) {
    (void)data;
    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
    return -1;
}

int JpegDecReadHeader(JpegCtx *ctx, u8 *status, THPDecoder *work, u8 *data, JpegInfo *info) {
    (void)ctx;
    (void)status;
    (void)work;
    (void)data;
    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
    return -1;
}

void JpegDecDecodeRGBA8(JpegCtx *handle, u8 *dst, u8 alpha) {
    (void)handle; (void)dst; (void)alpha;
}

void JpegDecDecodeYUVPlanes(JpegCtx *handle, u8 *tileY, u8 *tileU, u8 *tileV) {
    (void)handle; (void)tileY; (void)tileU; (void)tileV;
}

void JpegDecDecodeYUY2(JpegCtx *handle, u8 *dst, u32 width, u32 height) {
    (void)handle; (void)dst; (void)width; (void)height;
}
