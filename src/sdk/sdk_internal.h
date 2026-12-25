#ifndef FZGX_SDK_INTERNAL_H
#define FZGX_SDK_INTERNAL_H

/*
 * Shared runtime of the native Dolphin SDK replacement.
 *
 * Retail SDK completions (DVD transfers, CARD commands) arrive later from interrupt handlers,
 * and game code is written for that: it issues an async request, records state, then polls.
 * The native layer performs the host I/O immediately but defers the completion callback to
 * fzgx_sdk_pump(), which runs at the points where retail code could observe an interrupt:
 * VIWaitForRetrace, status polls, and OSRestoreInterrupts/OSEnableInterrupts re-enabling.
 * Pumping is a no-op while interrupts are disabled, matching retail critical sections.
 */

#include "fzgx_port/dolphin_sdk.h"

typedef void (*FzgxSdkDeferredFn)(void *ctx, s32 arg0, s32 arg1);

/* Queues fn(ctx, arg0, arg1) for the next pump. Panics on queue overflow. */
void fzgx_sdk_defer(FzgxSdkDeferredFn fn, void *ctx, s32 arg0, s32 arg1);
/* Runs queued completions in FIFO order, including ones queued while pumping. */
void fzgx_sdk_pump(void);

/* Drops queued completions and re-enables interrupts: a cold boot of the SDK runtime. */
void fzgx_sdk_reset_runtime(void);

/* Interrupt-enable flag behind OSDisableInterrupts / OSRestoreInterrupts. */
BOOL fzgx_sdk_interrupts_enabled(void);
/* Sets the flag and returns the previous value; re-enabling pumps pending completions. */
BOOL fzgx_sdk_set_interrupts_enabled(BOOL enabled);

/* Resets host ARAM / ARQ state (for tests and cold boots) and exposes host ARAM buffer. */
void fzgx_ar_reset(void);
const u8 *fzgx_ar_get_base(void);
u32 fzgx_ar_get_size(void);

/* AI DMA per-video-frame pump (src/sdk/ai_dsp_exi_si.c). */
void fzgx_ai_step_video_frame(void);
void fzgx_ai_reset(void);

/* Resets host GX bridge state and resolves 64-bit texture handles (src/sdk/gx_host.c). */
void fzgx_gx_host_reset(void);
void *fzgx_gx_resolve_tex_ptr(u32 handle_addr);
void fzgx_gx_invalidate_tex_ptr(const void *ptr);

/* Static .rel module registry (src/sdk/rel_registry.c). */
typedef void (*FzgxRelFn)(void);

typedef struct FzgxRelEntry {
    const char *name;
    FzgxRelFn prolog;
    FzgxRelFn epilog;
    FzgxRelFn unresolved;
} FzgxRelEntry;

void fzgx_rel_reset(void);
BOOL fzgx_rel_register(const char *name, FzgxRelFn prolog, FzgxRelFn epilog, FzgxRelFn unresolved);
const FzgxRelEntry *fzgx_rel_find(const char *path);

/* OS low-memory globals defined in src/sdk/ppc_state.c. */
extern void *__OSStringTable;

#endif /* FZGX_SDK_INTERNAL_H */
