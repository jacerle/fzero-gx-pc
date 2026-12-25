/*
 * Native Dolphin OS thread, mutex, cond, message queue, alarm, font, cache, memory,
 * reset, RTC, and interrupt/context helpers.
 */

#include "sdk/sdk_internal.h"

#include <dolphin/os.h>
#include <dolphin/os/OSFont.h>
#include <dolphin/os/OSInternal.h>

#include <string.h>

/* ---------------------------------------------------------------- Threading (cooperative) */

static OSThread s_default_thread;
static OSContext s_default_context;
static OSThread *s_current_thread = &s_default_thread;
static OSContext *s_current_context = &s_default_context;
static s32 s_scheduler_disable_count;

void __OSThreadInit(void) {
    memset(&s_default_thread, 0, sizeof(s_default_thread));
    s_default_thread.state = 2; /* OS_THREAD_STATE_RUNNING */
    s_default_thread.priority = 16;
    s_default_thread.base = 16;
    s_current_thread = &s_default_thread;
    s_scheduler_disable_count = 0;
}

void OSInitThreadQueue(OSThreadQueue *queue) {
    if (queue != NULL) {
        queue->head = NULL;
        queue->tail = NULL;
    }
}

OSThread *OSGetCurrentThread(void) {
    return s_current_thread;
}

BOOL OSIsThreadTerminated(OSThread *thread) {
    if (thread == NULL) {
        return TRUE;
    }
    return (thread->state == 8 || thread->state == 0) ? TRUE : FALSE;
}

s32 OSDisableScheduler(void) {
    return s_scheduler_disable_count++;
}

s32 OSEnableScheduler(void) {
    if (s_scheduler_disable_count > 0) {
        s_scheduler_disable_count--;
    }
    return s_scheduler_disable_count;
}

BOOL OSCreateThread(OSThread *thread, OSThreadStartFunction func, void *param,
                    void *stack, u32 stackSize, OSPriority priority, u16 attr) {
    (void)func;
    (void)param;
    if (thread == NULL) {
        return FALSE;
    }
    memset(thread, 0, sizeof(*thread));
    thread->state = 1; /* OS_THREAD_STATE_READY */
    thread->attr = attr;
    thread->suspend = 1;
    thread->priority = priority;
    thread->base = priority;
    thread->stackBase = (u8 *)stack;
    thread->stackEnd = (stack != NULL && stackSize >= sizeof(u32))
                           ? (u32 *)((u8 *)stack - stackSize)
                           : NULL;
    return TRUE;
}

void OSExitThread(void *val) {
    if (s_current_thread != NULL) {
        s_current_thread->val = val;
        s_current_thread->state = 8; /* OS_THREAD_STATE_MORIBUND */
    }
}

void OSCancelThread(OSThread *thread) {
    if (thread != NULL) {
        thread->state = 8;
    }
}

s32 OSResumeThread(OSThread *thread) {
    s32 prev;
    if (thread == NULL) {
        return 0;
    }
    prev = thread->suspend;
    if (thread->suspend > 0) {
        thread->suspend--;
    }
    return prev;
}

s32 OSSuspendThread(OSThread *thread) {
    s32 prev;
    if (thread == NULL) {
        return 0;
    }
    prev = thread->suspend;
    thread->suspend++;
    return prev;
}

void OSSleepThread(OSThreadQueue *queue) {
    (void)queue;
    fzgx_sdk_pump();
}

void OSWakeupThread(OSThreadQueue *queue) {
    if (queue != NULL) {
        queue->head = NULL;
        queue->tail = NULL;
    }
}

BOOL OSSetThreadPriority(OSThread *thread, OSPriority priority) {
    if (thread == NULL) {
        return FALSE;
    }
    thread->base = priority;
    thread->priority = priority;
    return TRUE;
}

OSPriority OSGetThreadPriority(OSThread *thread) {
    return thread != NULL ? thread->priority : 16;
}

void __OSReschedule(void) {
    fzgx_sdk_pump();
}

/* ---------------------------------------------------------------- Mutex & Cond */

void OSInitMutex(OSMutex *mutex) {
    if (mutex != NULL) {
        memset(mutex, 0, sizeof(*mutex));
    }
}

void OSLockMutex(OSMutex *mutex) {
    if (mutex != NULL) {
        mutex->thread = s_current_thread;
        mutex->count++;
    }
}

void OSUnlockMutex(OSMutex *mutex) {
    if (mutex != NULL && mutex->count > 0) {
        mutex->count--;
        if (mutex->count == 0) {
            mutex->thread = NULL;
        }
    }
}

BOOL OSTryLockMutex(OSMutex *mutex) {
    if (mutex == NULL) {
        return FALSE;
    }
    if (mutex->thread == NULL || mutex->thread == s_current_thread) {
        mutex->thread = s_current_thread;
        mutex->count++;
        return TRUE;
    }
    return FALSE;
}

void __OSUnlockAllMutex(OSThread *thread) {
    (void)thread;
}

void OSInitCond(OSCond *cond) {
    if (cond != NULL) {
        OSInitThreadQueue(&cond->queue);
    }
}

void OSWaitCond(OSCond *cond, OSMutex *mutex) {
    (void)cond;
    (void)mutex;
    fzgx_sdk_pump();
}

void OSSignalCond(OSCond *cond) {
    if (cond != NULL) {
        OSWakeupThread(&cond->queue);
    }
}

/* ---------------------------------------------------------------- Message Queue */

void OSInitMessageQueue(OSMessageQueue *mq, OSMessage *msgArray, s32 msgCount) {
    if (mq == NULL) {
        return;
    }
    OSInitThreadQueue(&mq->queueSend);
    OSInitThreadQueue(&mq->queueReceive);
    mq->msgArray = msgArray;
    mq->msgCount = msgCount;
    mq->firstIndex = 0;
    mq->usedCount = 0;
}

BOOL OSSendMessage(OSMessageQueue *mq, OSMessage msg, s32 flags) {
    (void)flags;
    if (mq == NULL || mq->msgArray == NULL || mq->msgCount <= 0) {
        return FALSE;
    }
    if (mq->usedCount >= mq->msgCount) {
        return FALSE;
    }
    mq->msgArray[(mq->firstIndex + mq->usedCount) % mq->msgCount] = msg;
    mq->usedCount++;
    return TRUE;
}

BOOL OSReceiveMessage(OSMessageQueue *mq, OSMessage *msg, s32 flags) {
    (void)flags;
    if (mq == NULL || mq->msgArray == NULL || mq->msgCount <= 0 || mq->usedCount <= 0) {
        return FALSE;
    }
    if (msg != NULL) {
        *msg = mq->msgArray[mq->firstIndex];
    }
    mq->firstIndex = (mq->firstIndex + 1) % mq->msgCount;
    mq->usedCount--;
    return TRUE;
}

BOOL OSJamMessage(OSMessageQueue *mq, OSMessage msg, s32 flags) {
    (void)flags;
    if (mq == NULL || mq->msgArray == NULL || mq->msgCount <= 0) {
        return FALSE;
    }
    if (mq->usedCount >= mq->msgCount) {
        return FALSE;
    }
    mq->firstIndex = (mq->firstIndex + mq->msgCount - 1) % mq->msgCount;
    mq->msgArray[mq->firstIndex] = msg;
    mq->usedCount++;
    return TRUE;
}

/* ---------------------------------------------------------------- Alarms */

static OSAlarm *s_alarm_head;

void OSInitAlarm(void) {
    s_alarm_head = NULL;
}

void OSCreateAlarm(OSAlarm *alarm) {
    if (alarm != NULL) {
        memset(alarm, 0, sizeof(*alarm));
    }
}

void OSCancelAlarm(OSAlarm *alarm) {
    if (alarm == NULL) {
        return;
    }
    if (alarm->prev != NULL) {
        alarm->prev->next = alarm->next;
    } else if (s_alarm_head == alarm) {
        s_alarm_head = alarm->next;
    }
    if (alarm->next != NULL) {
        alarm->next->prev = alarm->prev;
    }
    alarm->prev = NULL;
    alarm->next = NULL;
    alarm->handler = NULL;
    alarm->fire = 0;
    alarm->period = 0;
}

static void insert_alarm(OSAlarm *alarm) {
    alarm->prev = NULL;
    alarm->next = s_alarm_head;
    if (s_alarm_head != NULL) {
        s_alarm_head->prev = alarm;
    }
    s_alarm_head = alarm;
}

void OSSetAlarm(OSAlarm *alarm, OSTime tick, OSAlarmHandler handler) {
    if (alarm == NULL) {
        return;
    }
    OSCancelAlarm(alarm);
    alarm->handler = handler;
    alarm->fire = OSGetTime() + tick;
    alarm->period = 0;
    insert_alarm(alarm);
}

void OSSetPeriodicAlarm(OSAlarm *alarm, OSTime start, OSTime period, OSAlarmHandler handler) {
    if (alarm == NULL) {
        return;
    }
    OSCancelAlarm(alarm);
    alarm->handler = handler;
    alarm->start = start;
    alarm->fire = start;
    alarm->period = period;
    insert_alarm(alarm);
}

/* ---------------------------------------------------------------- Font */

u16 OSGetFontEncode(void) {
    return 0; /* OS_FONT_ENCODE_ANSI */
}

u32 OSLoadFont(OSFontHeader *fontData, void *temp) {
    (void)temp;
    if (fontData != NULL) {
        memset(fontData, 0, sizeof(*fontData));
        fontData->firstChar = 0x20;
        fontData->lastChar = 0x7E;
        fontData->invalChar = '?';
        fontData->ascent = 16;
        fontData->descent = 4;
        fontData->width = 12;
        fontData->leading = 20;
        fontData->cellWidth = 16;
        fontData->cellHeight = 20;
    }
    return 0;
}

char *OSGetFontTexel(char *string, void *image, s32 pos, s32 stride, s32 *width) {
    (void)image;
    (void)pos;
    (void)stride;
    if (width != NULL) {
        *width = 12;
    }
    return (string != NULL && *string != '\0') ? string + 1 : string;
}

/* ---------------------------------------------------------------- Cache & Locked Cache DMA */

void DCInvalidateRange(void *addr, u32 nBytes) {
    (void)addr;
    (void)nBytes;
}

void DCFlushRange(void *addr, u32 nBytes) {
    (void)nBytes;
    fzgx_gx_invalidate_tex_ptr(addr);
}

void DCFlushRangeNoSync(void *addr, u32 nBytes) {
    (void)nBytes;
    fzgx_gx_invalidate_tex_ptr(addr);
}

void DCStoreRange(void *addr, u32 nBytes) {
    (void)nBytes;
    fzgx_gx_invalidate_tex_ptr(addr);
}

void ICInvalidateRange(void *addr, u32 nBytes) {
    (void)addr;
    (void)nBytes;
}

void ICFlashInvalidate(void) {
}

void LCEnable(void) {
}

void LCDisable(void) {
}

/* Gekko Locked Cache DMA: numBlocks == 0 transfers 128 blocks (4096 bytes). */
void LCLoadBlocks(void *dest, void *src, u32 nBlocks) {
    const u32 blocks = (nBlocks == 0u) ? 128u : nBlocks;
    if (dest != NULL && src != NULL) {
        memcpy(dest, src, (size_t)blocks * 32u);
    }
}

void LCStoreBlocks(void *destAddr, void *srcTag, u32 numBlocks) {
    const u32 blocks = (numBlocks == 0u) ? 128u : numBlocks;
    if (destAddr != NULL && srcTag != NULL) {
        memcpy(destAddr, srcTag, (size_t)blocks * 32u);
    }
}

u32 LCQueueWait(u32 len) {
    (void)len;
    return 0u;
}

/* ---------------------------------------------------------------- Memory / Reset / RTC */

u32 OSGetPhysicalMemSize(void) {
    return FZGX_OS_ARENA_SIZE;
}

u32 OSGetConsoleSimulatedMemSize(void) {
    return FZGX_OS_ARENA_SIZE;
}

void __OSInitMemoryProtection(void) {
}

void OSRegisterResetFunction(OSResetFunctionInfo *func) {
    (void)func;
}

void OSResetSystem(int reset, u32 resetCode, int force_menu) {
    (void)reset;
    (void)resetCode;
    (void)force_menu;
}

void __OSDoHotReset(s32 reset_code) {
    (void)reset_code;
}

void __OSReboot(u32 resetCode, u32 bootDol) {
    (void)resetCode;
    (void)bootDol;
}

void OSSetSaveRegion(void *start, void *end) {
    __OSSavedRegionStart = start;
    __OSSavedRegionEnd = end;
}

void OSGetSavedRegion(void **start, void **end) {
    if (start != NULL) {
        *start = __OSSavedRegionStart;
    }
    if (end != NULL) {
        *end = __OSSavedRegionEnd;
    }
}

u32 OSGetResetCode(void) {
    return 0u;
}

BOOL OSGetResetButtonState(void) {
    return FALSE;
}

s32 OSGetResetSwitchState(void) {
    return 0;
}

static OSSram s_sram;
static OSSramEx s_sram_ex;
static u32 s_sound_mode = 1u;       /* stereo */
static u32 s_progressive_mode = 1u; /* progressive */
static u32 s_eu_rgb60_mode = 0u;
static u16 s_wireless_id[4];
static u16 s_gbs_mode;

void __OSInitSram(void) {
    memset(&s_sram, 0, sizeof(s_sram));
    memset(&s_sram_ex, 0, sizeof(s_sram_ex));
    s_sram.flags = 0x04u; /* stereo */
}

OSSram *__OSLockSram(void) {
    return &s_sram;
}

OSSramEx *__OSLockSramEx(void) {
    return &s_sram_ex;
}

BOOL __OSUnlockSram(BOOL commit) {
    (void)commit;
    return TRUE;
}

BOOL __OSUnlockSramEx(BOOL commit) {
    (void)commit;
    return TRUE;
}

BOOL __OSSyncSram(void) {
    return TRUE;
}

BOOL __OSReadROM(void *buffer, s32 length, s32 offset) {
    (void)offset;
    if (buffer != NULL && length > 0) {
        memset(buffer, 0, (size_t)length);
    }
    return TRUE;
}

u32 OSGetSoundMode(void) {
    return s_sound_mode;
}

u32 OSGetProgressiveMode(void) {
    return s_progressive_mode;
}

void OSSetProgressiveMode(u32 mode) {
    s_progressive_mode = mode;
}

u8 OSGetLanguage(void) {
    return 0u; /* English */
}

u32 OSGetEuRgb60Mode(void) {
    return s_eu_rgb60_mode;
}

void OSSetEuRgb60Mode(u32 on) {
    s_eu_rgb60_mode = on;
}

u16 OSGetWirelessID(s32 channel) {
    if (channel >= 0 && channel < 4) {
        return s_wireless_id[channel];
    }
    return 0u;
}

void OSSetWirelessID(s32 channel, u16 id) {
    if (channel >= 0 && channel < 4) {
        s_wireless_id[channel] = id;
    }
}

u16 OSGetGbsMode(void) {
    return s_gbs_mode;
}

void OSSetGbsMode(u16 mode) {
    s_gbs_mode = mode;
}

/* ---------------------------------------------------------------- Misc OS / Context / Interrupt */

static __OSInterruptHandler s_interrupt_handlers[32];
static __OSExceptionHandler s_exception_handlers[16];
static OSInterruptMask s_interrupt_mask;

void OSRegisterVersion(const char *id) {
    (void)id;
}

u32 OSGetConsoleType(void) {
    return 0x00000003u; /* OS_CONSOLE_RETAIL3 */
}

u32 __OSGetDIConfig(void) {
    return 0u;
}

OSTime __OSGetSystemTime(void) {
    return OSGetTime();
}

OSTime __OSTimeToSystemTime(OSTime time) {
    return time;
}

void OSClearContext(OSContext *context) {
    if (context != NULL) {
        memset(context, 0, sizeof(*context));
    }
}

void OSClearStack(u8 val) {
    (void)val;
}

void OSDumpContext(OSContext *context) {
    (void)context;
}

void OSSetCurrentContext(OSContext *context) {
    s_current_context = context;
}

OSContext *OSGetCurrentContext(void) {
    return s_current_context;
}

__OSInterruptHandler __OSSetInterruptHandler(__OSInterrupt interrupt, __OSInterruptHandler handler) {
    __OSInterruptHandler prev = NULL;
    if (interrupt >= 0 && interrupt < 32) {
        prev = s_interrupt_handlers[interrupt];
        s_interrupt_handlers[interrupt] = handler;
    }
    return prev;
}

__OSInterruptHandler __OSGetInterruptHandler(__OSInterrupt interrupt) {
    return (interrupt >= 0 && interrupt < 32) ? s_interrupt_handlers[interrupt] : NULL;
}

OSInterruptMask __OSMaskInterrupts(OSInterruptMask global) {
    OSInterruptMask prev = s_interrupt_mask;
    s_interrupt_mask |= global;
    return prev;
}

OSInterruptMask __OSUnmaskInterrupts(OSInterruptMask global) {
    OSInterruptMask prev = s_interrupt_mask;
    s_interrupt_mask &= ~global;
    return prev;
}

__OSExceptionHandler __OSSetExceptionHandler(__OSException exception, __OSExceptionHandler handler) {
    __OSExceptionHandler prev = NULL;
    if (exception < 16u) {
        prev = s_exception_handlers[exception];
        s_exception_handlers[exception] = handler;
    }
    return prev;
}

__OSExceptionHandler __OSGetExceptionHandler(__OSException exception) {
    return (exception < 16u) ? s_exception_handlers[exception] : NULL;
}

void __OSCacheInit(void) {
}

void __OSContextInit(void) {
    memset(&s_default_context, 0, sizeof(s_default_context));
    s_current_context = &s_default_context;
}

void __OSInitAudioSystem(void) {
}

void __OSStopAudioSystem(void) {
}

void __OSInitSystemCall(void) {
}

void __OSModuleInit(void) {
}
