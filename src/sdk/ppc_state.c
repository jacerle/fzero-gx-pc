/* Native Gekko state, GX FIFO sink, and OS low-memory globals for host-compiled decomp TUs. */

#include "fzgx_port/mwcc_shim.h"
#include "fzgx_port/ppc_state.h"

_Alignas(32) u8 fzgx_locked_cache[FZGX_LOCKED_CACHE_SIZE];
_Alignas(32) u64 host_locked_cache[FZGX_LOCKED_CACHE_SIZE / sizeof(u64)];
u32 fzgx_gqr[8];

/* OS low-memory globals (0x800000F8, 0x800000CC on the console). */
u32 __OSBusClock = 162000000u;
u32 __OSTVMode = 0; /* VI_NTSC: USA GFZE01 */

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
