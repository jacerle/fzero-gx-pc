/* Native Dolphin AR / ARQ library: 16 MiB host-backed ARAM + deferred DMA callbacks. */

#include "sdk/sdk_internal.h"

#include <dolphin/ar.h>

#include <stdlib.h>
#include <string.h>

#define FZGX_ARAM_SIZE (16u * 1024u * 1024u)
#define FZGX_ARAM_BASE 0x4000u /* 16 KiB reserved for DSP, matching retail ar.c */

static u8 *s_aram;
static BOOL s_ar_initialized;
static u32 s_ar_stack_ptr;
static u32 s_ar_free_blocks;
static u32 *s_ar_block_length;
static ARCallback s_ar_callback;
static BOOL s_ar_dma_busy;

static BOOL s_arq_initialized;
static u32 s_arq_chunk_size = 4096u;

static void ensure_aram_allocated(void) {
    if (s_aram == NULL) {
        s_aram = (u8 *)calloc(1u, FZGX_ARAM_SIZE);
        if (s_aram == NULL) {
            OSPanic(__FILE__, __LINE__, "AR: cannot allocate %u byte host ARAM\n",
                    (unsigned)FZGX_ARAM_SIZE);
        }
    }
}

void fzgx_ar_reset(void) {
    if (s_aram != NULL) {
        memset(s_aram, 0, FZGX_ARAM_SIZE);
    }
    s_ar_initialized = FALSE;
    s_ar_stack_ptr = FZGX_ARAM_BASE;
    s_ar_free_blocks = 0;
    s_ar_block_length = NULL;
    s_ar_callback = NULL;
    s_ar_dma_busy = FALSE;
    s_arq_initialized = FALSE;
    s_arq_chunk_size = 4096u;
}

const u8 *fzgx_ar_get_base(void) {
    ensure_aram_allocated();
    return s_aram;
}

u32 fzgx_ar_get_size(void) {
    return FZGX_ARAM_SIZE;
}

static void ar_dma_complete_deferred(void *ctx, s32 arg0, s32 arg1) {
    (void)ctx;
    (void)arg0;
    (void)arg1;
    s_ar_dma_busy = FALSE;
    if (s_ar_callback != NULL) {
        s_ar_callback();
    }
}

static void arq_complete_deferred(void *ctx, s32 arg0, s32 arg1) {
    ARQRequest *req = (ARQRequest *)ctx;
    (void)arg0;
    (void)arg1;
    if (req != NULL && req->callback != NULL) {
        req->callback((uintptr_t)req);
    }
}

u32 ARInit(u32 *stack_index_addr, u32 num_entries) {
    if (s_ar_initialized) {
        return FZGX_ARAM_BASE;
    }
    ensure_aram_allocated();
    memset(s_aram, 0, FZGX_ARAM_SIZE);
    s_ar_callback = NULL;
    s_ar_stack_ptr = FZGX_ARAM_BASE;
    s_ar_free_blocks = num_entries;
    s_ar_block_length = stack_index_addr;
    s_ar_dma_busy = FALSE;
    s_ar_initialized = TRUE;
    return s_ar_stack_ptr;
}

u32 ARGetBaseAddress(void) {
    return FZGX_ARAM_BASE;
}

u32 ARGetSize(void) {
    return FZGX_ARAM_SIZE;
}

u32 ARAlloc(u32 length) {
    BOOL enabled = OSDisableInterrupts();
    u32 previous = s_ar_stack_ptr;
    if (s_ar_stack_ptr + length > FZGX_ARAM_SIZE) {
        OSRestoreInterrupts(enabled);
        OSPanic(__FILE__, __LINE__, "ARAlloc: ARAM overflow (%u + %u > %u)\n",
                (unsigned)s_ar_stack_ptr, (unsigned)length, (unsigned)FZGX_ARAM_SIZE);
    }
    s_ar_stack_ptr += length;
    if (s_ar_block_length != NULL) {
        *s_ar_block_length = length;
        s_ar_block_length++;
    }
    if (s_ar_free_blocks > 0) {
        s_ar_free_blocks--;
    }
    OSRestoreInterrupts(enabled);
    return previous;
}

u32 ARFree(u32 *length) {
    BOOL enabled = OSDisableInterrupts();
    if (s_ar_block_length != NULL) {
        u32 value;
        s_ar_block_length--;
        value = *s_ar_block_length;
        if (length != NULL) {
            *length = value;
        }
        s_ar_stack_ptr -= value;
        s_ar_free_blocks++;
    }
    OSRestoreInterrupts(enabled);
    return s_ar_stack_ptr;
}

ARCallback ARRegisterDMACallback(ARCallback callback) {
    BOOL enabled = OSDisableInterrupts();
    ARCallback old = s_ar_callback;
    s_ar_callback = callback;
    OSRestoreInterrupts(enabled);
    return old;
}

u32 ARGetDMAStatus(void) {
    fzgx_sdk_pump();
    return s_ar_dma_busy ? 0x200u : 0u;
}

u16 __ARGetInterruptStatus(void) {
    return 0u;
}

void ARStartDMA(u32 type, uintptr_t mainmem_addr, u32 aram_addr, u32 length) {
    BOOL enabled = OSDisableInterrupts();
    ensure_aram_allocated();
    if ((u64)aram_addr + (u64)length > FZGX_ARAM_SIZE) {
        OSRestoreInterrupts(enabled);
        OSPanic(__FILE__, __LINE__, "ARStartDMA: out of bounds (aram=0x%x len=%u)\n",
                (unsigned)aram_addr, (unsigned)length);
    }
    if (length > 0 && mainmem_addr != 0) {
        if (type == 0u) {
            /* AR_DIR_MRAM_TO_ARAM */
            memcpy(s_aram + aram_addr, (const void *)mainmem_addr, length);
        } else {
            /* AR_DIR_ARAM_TO_MRAM */
            memcpy((void *)mainmem_addr, s_aram + aram_addr, length);
        }
    }
    s_ar_dma_busy = TRUE;
    fzgx_sdk_defer(ar_dma_complete_deferred, NULL, 0, 0);
    OSRestoreInterrupts(enabled);
}

void ARQInit(void) {
    if (!s_arq_initialized) {
        ensure_aram_allocated();
        s_arq_chunk_size = 4096u;
        s_arq_initialized = TRUE;
    }
}

void ARQFlushQueue(void) {
    fzgx_sdk_pump();
}

void ARQSetChunkSize(u32 size) {
    if ((size & 0x1Fu) != 0u) {
        s_arq_chunk_size = size + (32u - (size & 0x1Fu));
    } else {
        s_arq_chunk_size = size;
    }
}

u32 ARQGetChunkSize(void) {
    return s_arq_chunk_size;
}

void ARQPostRequest(ARQRequest *request, u32 owner, u32 type, u32 priority,
                    uintptr_t source, uintptr_t dest, u32 length, ARQCallback callback) {
    BOOL enabled;
    uintptr_t mainmem_addr;
    u32 aram_addr;

    if (request == NULL) {
        return;
    }
    ensure_aram_allocated();

    request->next = NULL;
    request->owner = owner;
    request->type = type;
    request->priority = priority;
    request->source = source;
    request->dest = dest;
    request->length = length;
    request->callback = callback;

    if (type == 0u) {
        /* ARQ_TYPE_MRAM_TO_ARAM */
        mainmem_addr = source;
        aram_addr = (u32)dest;
    } else {
        /* ARQ_TYPE_ARAM_TO_MRAM */
        mainmem_addr = dest;
        aram_addr = (u32)source;
    }

    if ((u64)aram_addr + (u64)length > FZGX_ARAM_SIZE) {
        OSPanic(__FILE__, __LINE__, "ARQPostRequest: out of bounds (aram=0x%x len=%u)\n",
                (unsigned)aram_addr, (unsigned)length);
    }

    enabled = OSDisableInterrupts();
    if (length > 0 && mainmem_addr != 0) {
        if (type == 0u) {
            memcpy(s_aram + aram_addr, (const void *)mainmem_addr, length);
        } else {
            memcpy((void *)mainmem_addr, s_aram + aram_addr, length);
        }
    }
    if (callback != NULL) {
        fzgx_sdk_defer(arq_complete_deferred, request, 0, 0);
    }
    OSRestoreInterrupts(enabled);
}
