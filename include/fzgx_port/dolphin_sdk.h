#ifndef FZGX_PORT_DOLPHIN_SDK_H
#define FZGX_PORT_DOLPHIN_SDK_H

/*
 * Dolphin SDK surface implemented natively by src/sdk/ (R4 platform boundary): the retail
 * OS / DVD / VI / PAD / CARD libraries drive GameCube hardware, so the port replaces them with
 * host-backed implementations behind include/fzgx_port/platform_api.h.
 *
 * Shared SDK types and prototypes come directly from fzero-gx-decomp/include/dolphin/.
 * This header adds only the remaining constants and declarations implemented by src/sdk/.
 */

#include "fzgx_port/mwcc_shim.h"

#include <dolphin/ar.h>
#include <dolphin/arc.h>
#include <dolphin/card.h>
#include <dolphin/dvd.h>
#include <dolphin/os/OSThread.h>
#include <dolphin/os/OSTime.h>
#include <dolphin/pad.h>
#include <dolphin/vi.h>

/* ---------------------------------------------------------------- OS */

#ifndef OS_BUS_CLOCK
#define OS_BUS_CLOCK 162000000u
#endif
#ifndef OS_TIMER_CLOCK
#define OS_TIMER_CLOCK (OS_BUS_CLOCK / 4)
#endif
#ifndef OSTicksToMilliseconds
#define OSTicksToMilliseconds(ticks) ((ticks) / (OS_TIMER_CLOCK / 1000))
#endif
#ifndef OSMillisecondsToTicks
#define OSMillisecondsToTicks(msec) ((msec) * (OS_TIMER_CLOCK / 1000))
#endif

/* Size of the host-backed MEM1 arena handed out by OSGetArenaLo/Hi after OSInit. */
#define FZGX_OS_ARENA_SIZE (24u * 1024u * 1024u)

void OSInit(void);
void OSReport(const char *msg, ...);
void OSPanic(const char *file, int line, const char *msg, ...);
void *OSGetArenaLo(void);
void *OSGetArenaHi(void);
void OSSetArenaLo(void *newLo);
void OSSetArenaHi(void *newHi);
BOOL OSDisableInterrupts(void);
BOOL OSEnableInterrupts(void);
BOOL OSRestoreInterrupts(BOOL level);
void OSTicksToCalendarTime(OSTime ticks, OSCalendarTime *td);
u32 password_get_console_hash(void);

typedef struct OSCond {
    OSThreadQueue queue;
} OSCond;

typedef void *OSMessage;

typedef struct OSMessageQueue {
    OSThreadQueue queueSend;
    OSThreadQueue queueReceive;
    OSMessage *msgArray;
    s32 msgCount;
    s32 firstIndex;
    s32 usedCount;
} OSMessageQueue;

void OSInitMutex(OSMutex *mutex);
void OSLockMutex(OSMutex *mutex);
void OSUnlockMutex(OSMutex *mutex);
BOOL OSTryLockMutex(OSMutex *mutex);
void OSInitCond(OSCond *cond);
void OSWaitCond(OSCond *cond, OSMutex *mutex);
void OSSignalCond(OSCond *cond);
void OSInitMessageQueue(OSMessageQueue *mq, OSMessage *msgArray, s32 msgCount);
BOOL OSSendMessage(OSMessageQueue *mq, OSMessage msg, s32 flags);
BOOL OSReceiveMessage(OSMessageQueue *mq, OSMessage *msg, s32 flags);
BOOL OSJamMessage(OSMessageQueue *mq, OSMessage msg, s32 flags);
u32 LCQueueWait(u32 len);

/* ---------------------------------------------------------------- AR / ARQ */

u32 ARGetBaseAddress(void);
u32 ARGetSize(void);
void ARQFlushQueue(void);

/* ---------------------------------------------------------------- AI */

u32 AIGetDMAStartAddr(void);
u32 AIGetDMALength(void);
u32 AIGetDMABytesLeft(void);
BOOL AIGetDMAEnableFlag(void);

/* ---------------------------------------------------------------- DVD */

#ifndef DVD_STATE_FATAL_ERROR
#define DVD_STATE_FATAL_ERROR -1
#define DVD_STATE_END 0
#define DVD_STATE_BUSY 1
#define DVD_STATE_WAITING 2
#define DVD_STATE_NO_DISK 4
#define DVD_STATE_CANCELED 10
#endif

#ifndef DVD_RESULT_GOOD
#define DVD_RESULT_GOOD 0
#define DVD_RESULT_FATAL_ERROR -1
#define DVD_RESULT_IGNORED -2
#define DVD_RESULT_CANCELED -3
#endif

void DVDInit(void);
BOOL DVDOpen(const char *fileName, DVDFileInfo *fileInfo);
BOOL DVDGetCurrentDir(char *path, u32 maxlen);
s32 DVDRead(DVDFileInfo *fileInfo, void *addr, s32 length, s32 offset);
BOOL DVDReadAsync(DVDFileInfo *fileInfo, void *addr, s32 length, s32 offset, DVDCallback callback);
BOOL DVDReadAbsAsyncPrio(DVDCommandBlock *block, void *addr, s32 length, s32 offset,
                         DVDCBCallback callback, s32 prio);
s32 DVDGetCommandBlockStatus(const DVDCommandBlock *block);
s32 DVDGetFileInfoStatus(const DVDFileInfo *fileInfo);
s32 DVDGetDriveStatus(void);
DVDDiskID *DVDGetCurrentDiskID(void);
BOOL DVDCheckDisk(void);

/* ---------------------------------------------------------------- VI */

typedef struct _GXRenderModeObj GXRenderModeObj;

void VIConfigure(const GXRenderModeObj *rm);
void *VIGetNextFrameBuffer(void);

/* ---------------------------------------------------------------- GX */
/* Declarations omitted from upstream dolphin/gx/ headers but implemented in src/sdk/gx_host.c. */

extern GXRenderModeObj GXNtsc480IntDf;
extern GXRenderModeObj GXNtsc480Int;
extern GXRenderModeObj GXNtsc480Prog;
extern GXRenderModeObj GXMpal480IntDf;
extern GXRenderModeObj GXPal528IntDf;
extern GXRenderModeObj GXEurgb60Hz480IntDf;

typedef struct _GXTexObj GXTexObj;
typedef struct _GXTlutObj GXTlutObj;

void GXAdjustForOverscan(const GXRenderModeObj *rmin, GXRenderModeObj *rmout, u16 hor, u16 ver);
void GXSetCopyFilter(u8 aa, const u8 sample_pattern[12][2], u8 vf, const u8 vfilter[7]);
void GXCallDisplayList(void *list, u32 nbytes);
void GXInitTexObjCI(GXTexObj *obj, void *image_ptr, u16 width, u16 height, u32 format,
                    u32 wrap_s, u32 wrap_t, u8 mipmap, u32 tlut_name);
void GXInitTexObjTlut(GXTexObj *obj, u32 tlut_name);
void GXInitTlutObj(GXTlutObj *tlut_obj, void *lut, u32 fmt, u16 n_entries);
void GXLoadTlut(GXTlutObj *tlut_obj, u32 tlut_name);

/* ---------------------------------------------------------------- PAD */

#define PAD_MAX_CONTROLLERS 4

#define PAD_BUTTON_LEFT 0x0001
#define PAD_BUTTON_RIGHT 0x0002
#define PAD_BUTTON_DOWN 0x0004
#define PAD_BUTTON_UP 0x0008
#define PAD_TRIGGER_Z 0x0010
#define PAD_TRIGGER_R 0x0020
#define PAD_TRIGGER_L 0x0040
#define PAD_USE_ORIGIN 0x0080
#define PAD_BUTTON_A 0x0100
#define PAD_BUTTON_B 0x0200
#define PAD_BUTTON_X 0x0400
#define PAD_BUTTON_Y 0x0800
#define PAD_BUTTON_MENU 0x1000
#define PAD_BUTTON_START 0x1000

#define PAD_ERR_NONE 0
#define PAD_ERR_NO_CONTROLLER -1
#define PAD_ERR_NOT_READY -2
#define PAD_ERR_TRANSFER -3

#define PAD_CHAN0_BIT 0x80000000u

void PADSetSpec(u32 spec);

/* ---------------------------------------------------------------- CARD */
/* Declarations beyond <dolphin/card.h> for the native CARD layer (src/sdk/card.c). */

#define CARD_READ_SIZE 512
#define CARD_FILENAME_MAX 32
#define CARD_MAX_FILE 127

/* Size of the work area CARDMount/CARDMountAsync take (unused by the native layer). */
#define CARD_WORKAREA_SIZE (5 * 8 * 1024)

void CARDInit(void);
s32 CARDMount(s32 chan, void *workArea, CARDCallback detachCallback);
s32 CARDFastOpen(s32 chan, s32 fileNo, CARDFileInfo *fileInfo);
s32 CARDRead(CARDFileInfo *fileInfo, void *buf, s32 length, s32 offset);
s32 CARDWrite(CARDFileInfo *fileInfo, const void *buf, s32 length, s32 offset);
s32 CARDDelete(s32 chan, const char *fileName);
s32 CARDFastDelete(s32 chan, s32 fileNo);
s32 CARDRename(s32 chan, const char *oldName, const char *newName);
s32 CARDSetStatus(s32 chan, s32 fileNo, CARDStat *stat);
s32 CARDFormat(s32 chan);
s32 CARDFormatAsync(s32 chan, CARDCallback callback);

#endif /* FZGX_PORT_DOLPHIN_SDK_H */
