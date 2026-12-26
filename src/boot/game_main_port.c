/*
 * Native PC port counterpart of main.dol's game_main.c, game_main_disc.c, and mmu.c.
 *
 * Supplies the shared game_main globals, host-safe disc_read_sync / disc_error_*
 * callbacks, no-op MMU stubs, static .rel module registration, and the retail
 * game_main_init() sequence executed right before entering main_rel's _prolog.
 */

#include "dol/av.h"
#include "dol/avfile.h"
#include "dol/gx_state_cache.h"
#include "dol/gxutil.h"
#include "dol/lg.h"
#include "dol/mathutil.h"
#include "dol/render.h"
#include "dolphin/dvd.h"
#include "dolphin/gx.h"
#include "dolphin/gx/GXEnum.h"
#include "dolphin/gx/GXFunc.h"
#include "dolphin/gx/GXInternal.h"
#include "dolphin/gx/GXStruct.h"
#include "dolphin/os/OSArena.h"
#include "dolphin/os/OSError.h"
#include "dolphin/os/OSRtc.h"
#include "dolphin/os_address.h"
#include "dolphin/pad.h"
#include "dolphin/vi.h"

extern void OSSetStringTable(const void *table);
#include "game/game_main.h"
#include "game/language.h"
#include "game/scene_work.h"
#include "sdk/sdk_internal.h"
#include "types.h"

#include <string.h>
#if defined(__linux__) || defined(__APPLE__)
#include <sys/mman.h>
#endif

/* ---------------------------------------------------------------- game_main.c globals */

u32 game_rand_seed = 1u;
SceneWork *game_scene_work;
u32 game_total_frame_count;
u32 game_main_cleared_u32;
u32 game_mode_frame_count;
u32 game_language_to_apply;
u8 game_skip_draw;
u8 game_first_boot;
u8 game_data_initialized;
u8 game_prog_question_started;
s32 main_language = LANGUAGE_ENGLISH;
u8 game_reset_saved_data[4];
u32 game_menu_frame_count;
u32 game_anim_frame_count;
u32 game_frame_count;

/* ---------------------------------------------------------------- game_main_disc.c port */

static void (*s_disc_error_begin_cb)(void);
static void (*s_disc_error_end_cb)(void);
static void (*s_disc_error_poll_cb)(void);
static s32 (*s_disc_error_skip_cb)(void);
static int s_disc_error_in_poll;

void disc_error_init(void) {
    s_disc_error_begin_cb = NULL;
    s_disc_error_end_cb = NULL;
    s_disc_error_poll_cb = NULL;
    s_disc_error_skip_cb = NULL;
    s_disc_error_in_poll = 0;
}

void disc_error_check(void) {
    fzgx_sdk_pump();
}

int disc_error_is_in_poll_callback(void) {
    return s_disc_error_in_poll;
}

void disc_error_set_begin_callback(void (*callback)(void)) {
    s_disc_error_begin_cb = callback;
}

void disc_error_set_end_callback(void (*callback)(void)) {
    s_disc_error_end_cb = callback;
}

void disc_error_set_poll_callback(void (*callback)(void)) {
    s_disc_error_poll_cb = callback;
}

void disc_error_set_skip_callback(s32 (*callback)(void)) {
    s_disc_error_skip_cb = callback;
}

s32 disc_read_sync(DVDFileInfo *fileInfo, void *buffer, s32 length, s32 offset) {
    s32 res;
    if (fileInfo == NULL || buffer == NULL || length < 0) {
        return 0;
    }
    res = DVDReadPrio(fileInfo, buffer, length, offset, 2);
    if (res < 0) {
        return 0;
    }
    return (s32)fileInfo->length;
}

/* ---------------------------------------------------------------- mmu.c host stubs */

void mmu_init(void) {}

void mmu_map_range(u32 ea, uintptr_t pa, u32 size, u32 write_through, u32 cache_inhibit, u32 pp) {
    (void)write_through;
    (void)cache_inhibit;
    (void)pp;
#if defined(__linux__) || defined(__APPLE__)
    if (ea != 0u && size != 0u) {
        size_t map_size = ((size_t)size + 0xFFFFu) & ~(size_t)0xFFFFu;
        void *mapped = mmap((void *)(uintptr_t)ea, map_size, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (mapped != MAP_FAILED && pa != 0u) {
            memcpy(mapped, (const void *)pa, size);
        }
    }
#else
    (void)ea;
    (void)pa;
    (void)size;
#endif
}

void mmu_set_write_protect(uintptr_t start_ea, u32 size, u32 protect) {
    (void)start_ea;
    (void)size;
    (void)protect;
}

/* ---------------------------------------------------------------- Static .rel registry */

#define DECLARE_REL_MODULE(mod)                     \
    extern void fzgx_rel_##mod##_prolog(void);      \
    extern void fzgx_rel_##mod##_epilog(void)

DECLARE_REL_MODULE(main_rel);
DECLARE_REL_MODULE(title);
DECLARE_REL_MODULE(sel);
DECLARE_REL_MODULE(customize);
DECLARE_REL_MODULE(option);
DECLARE_REL_MODULE(story);
DECLARE_REL_MODULE(replay);
DECLARE_REL_MODULE(profile);
DECLARE_REL_MODULE(pilotpoint);
DECLARE_REL_MODULE(interview);
DECLARE_REL_MODULE(winning);
DECLARE_REL_MODULE(car_colchg);
DECLARE_REL_MODULE(movie);
DECLARE_REL_MODULE(movie_module);

#define REGISTER_REL_ONE(path_lit, mod)                                                     \
    do {                                                                                    \
        if (!fzgx_rel_register((path_lit), fzgx_rel_##mod##_prolog, fzgx_rel_##mod##_epilog, \
                               NULL)) {                                                     \
            OSPanic(__FILE__, __LINE__, "static rel registry overflow: %s\n", (path_lit));  \
        }                                                                                   \
    } while (0)

#define REGISTER_REL_NAMES(mod)                     \
    do {                                            \
        REGISTER_REL_ONE("fze." #mod ".rel", mod);  \
        REGISTER_REL_ONE("fzp." #mod ".rel", mod);  \
        REGISTER_REL_ONE("fz." #mod ".rel", mod);   \
    } while (0)

static void register_all_static_rels(void) {
    fzgx_rel_reset();
    REGISTER_REL_NAMES(title);
    REGISTER_REL_NAMES(sel);
    REGISTER_REL_NAMES(customize);
    REGISTER_REL_NAMES(option);
    REGISTER_REL_NAMES(story);
    REGISTER_REL_NAMES(replay);
    REGISTER_REL_NAMES(profile);
    REGISTER_REL_NAMES(pilotpoint);
    REGISTER_REL_NAMES(interview);
    REGISTER_REL_NAMES(winning);
    REGISTER_REL_NAMES(car_colchg);
    REGISTER_REL_NAMES(movie);
    REGISTER_REL_NAMES(movie_module);
}

/* ---------------------------------------------------------------- Retail game_main_init() */

static void game_main_init_render_state_port(void) {
    GXColor color = {0, 0, 0, 0};

    gxutil_set_perspective(55.0f, (4.0f / 3.0f), 0.1f, 90000.0f);
    gx_cache_set_z_comp_loc(1);
    gx_cache_set_blend_mode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    GXSetAlphaCompare(GX_GREATER, 0, GX_AOP_AND, GX_GREATER, 0);
    GXSetDstAlpha(0, 0);
    render_clear_screen_black();
    screen_fade_set_color(color);
    screen_fade_set_alpha(0.0f);
}

static void game_main_load_string_table_port(void) {
    DVDFileInfo info;
    void *buffer;
    u32 size;

    if (DVDOpen("fze.str", &info) || DVDOpen("fzp.str", &info) || DVDOpen("fz.str", &info)) {
        size = OSRoundUp32B(info.length);
        buffer = OSAllocFromArenaHi(size, 0x20);
        if (buffer != NULL && disc_read_sync(&info, buffer, (s32)size, 0) != 0) {
            OSSetStringTable(buffer);
        }
        DVDClose(&info);
    }
}

void fzgx_game_main_entry(void) {
    OSReport("[boot] Starting native game_main_init()...\n");

    main_language = LANGUAGE_ENGLISH;
    game_rand_seed = 1u;
    game_total_frame_count = 0u;
    game_main_cleared_u32 = 0u;
    game_mode_frame_count = 0u;
    game_language_to_apply = 0u;
    game_skip_draw = 0u;
    game_first_boot = 0u;
    game_data_initialized = 0u;
    game_prog_question_started = 0u;
    game_menu_frame_count = 0u;
    game_anim_frame_count = 0u;
    game_frame_count = 0u;
    memset(game_reset_saved_data, 0, sizeof(game_reset_saved_data));

    register_all_static_rels();

    av_file_init();
    av_file_set_read_func(disc_read_sync);
    mathutil_init();
    av_system_init_lc(1);
    av_system_set_single_frame_buffer(1);
    av_frame_set_buffer_hold(1);
    av_system_init_arena();
    mmu_init();
    av_system_set_render_mode(0);
    av_system_init_gx(1, 0xC0000, 1);
    av_frame_init();
    screen_2d_init();
    screen_2d_set_height(480.0f);
    av_system_init_mtx_stack(32, 1);
    game_main_init_render_state_port();
    game_scene_work = (SceneWork *)av_system_alloc_lc_blocks(3);
    av_copy_init();
    LGInit();
    disc_error_init();
    boot_picture_show();
    game_main_load_string_table_port();

    OSReport("[boot] Entering main_rel (_prolog)...\n");
    fzgx_rel_main_rel_prolog();
}
