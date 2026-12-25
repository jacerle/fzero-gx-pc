/* Native Gekko state, GX FIFO sink, and OS low-memory globals for host-compiled decomp TUs. */

#include "fzgx_port/mwcc_shim.h"
#include "fzgx_port/ppc_state.h"

#include <dolphin/os.h>
#include <dolphin/os/OSInternal.h>

_Alignas(32) u8 fzgx_locked_cache[FZGX_LOCKED_CACHE_SIZE];
#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak))
#endif
_Alignas(32) u64 host_locked_cache[FZGX_LOCKED_CACHE_SIZE / sizeof(u64)];
u32 fzgx_gqr[8];

/* OS low-memory globals (0x80000000..0x800030FF on the console). */
OSThreadQueue __OSActiveThreadQueue;
u32 __OSBusClock = 162000000u;
u32 __OSCoreClock = 486000000u;
OSContext *__OSCurrentContext;
OSThread *__OSCurrentThread;
u16 __OSDeviceCode;
OSContext *__OSFPUContext;
OSModuleQueue __OSModuleInfoList;
void *__OSStringTable;
u32 __OSTVMode = 0u; /* VI_NTSC: USA GFZE01 */
u16 __OSWirelessPadFixMode;
OSTime __EXIProbeStartTime[2];
u8 PADGameChoice;
u8 OSResetRebootFlag;
u8 OS_REBOOT_BOOL;
u8 GameChoice;

BOOL __OSInIPL;
OSTime __OSStartTime;
BOOL __OSIsGcam;
void *__OSSavedRegionStart;
void *__OSSavedRegionEnd;
u32 __PADFixBits;

/* Retail src/dol/password_get_console_hash.s: returns GQR4 ^ GQR5 ^ GQR6 ^ GQR7. */
u32 password_get_console_hash(void) {
    return fzgx_gqr[4] ^ fzgx_gqr[5] ^ fzgx_gqr[6] ^ fzgx_gqr[7];
}

/* Upstream dolphin/gx.h host FIFO entry point: routes GX_WRITE_{U8,U16,U32,F32} into GxStateProcessor. */
void GXPortWrite(u32 bits, u32 size) {
    switch (size) {
    case 1:
        fzgx_gx_fifo_u8((uint8_t)(bits & 0xFFu));
        break;
    case 2:
        fzgx_gx_fifo_u16((uint16_t)(bits & 0xFFFFu));
        break;
    case 4:
        fzgx_gx_fifo_u32(bits);
        break;
    default:
        break;
    }
}
