#include "decomp_port/cheats_bridge.h"

#include "game/game_progress.h"
#include "game/main_rel/car_types.h"
#include "game/mode.h"
#include "game/race_state.h"
#include "rel/main_rel/car_api.h"
#include "rel/main_rel/globals.h"

#include <string.h>

#define FZGX_ALL_CARS_MASK      ((1ULL << 41) - 1ULL)
#define FZGX_ALL_PARTS_0_MASK   (~0ULL)
#define FZGX_ALL_PARTS_64_MASK  ((1ULL << 11) - 1ULL)
#define FZGX_ALL_COURSES_MASK   0xFFFFFFFFu
#define FZGX_ALL_STORY_MASK     0xFF80u /* chapters 0..8 (bit 15 - n) */
#define FZGX_ALL_MUSIC_MASK     0xFFFFFFFFu
#define FZGX_MAX_TICKETS        99999u

typedef struct CheatSnapshots {
    bool vehicles_active;
    u64 orig_cars_owned;

    bool parts_active;
    u64 orig_parts_owned_0;
    u64 orig_parts_owned_64;

    bool courses_active;
    u32 orig_courses_owned;
    u8 orig_diamond_cup_flags;
    u8 orig_master_class_flags;

    bool story_active;
    u16 orig_story_chapters_owned[3];

    bool extras_active;
    u32 orig_music_owned;
    u8 orig_ending_movies[41];

    bool tickets_active;
    u32 orig_tickets;
} CheatSnapshots;

static CheatSnapshots s_snap;

void fzgx_cheats_reset_snapshots(void) {
    memset(&s_snap, 0, sizeof(s_snap));
}

void fzgx_cheats_apply(const FzgxCheatFlags *flags) {
    if (flags == NULL) {
        return;
    }

    /* 1. All 41 vehicles (including AX machines) */
    if (flags->unlock_all_vehicles) {
        if (!s_snap.vehicles_active) {
            s_snap.orig_cars_owned = game_progress.cars_owned;
            s_snap.vehicles_active = true;
        }
        game_progress.cars_owned |= FZGX_ALL_CARS_MASK;
    } else if (s_snap.vehicles_active) {
        game_progress.cars_owned = s_snap.orig_cars_owned;
        s_snap.vehicles_active = false;
    }

    /* 2. All 75 custom garage parts */
    if (flags->unlock_all_parts) {
        if (!s_snap.parts_active) {
            s_snap.orig_parts_owned_0 = game_progress.parts_owned_0;
            s_snap.orig_parts_owned_64 = game_progress.parts_owned_64;
            s_snap.parts_active = true;
        }
        game_progress.parts_owned_0 |= FZGX_ALL_PARTS_0_MASK;
        game_progress.parts_owned_64 |= FZGX_ALL_PARTS_64_MASK;
    } else if (s_snap.parts_active) {
        game_progress.parts_owned_0 = s_snap.orig_parts_owned_0;
        game_progress.parts_owned_64 = s_snap.orig_parts_owned_64;
        s_snap.parts_active = false;
    }

    /* 3. All cups, courses (including Diamond & AX), and Master class */
    if (flags->unlock_all_courses) {
        if (!s_snap.courses_active) {
            s_snap.orig_courses_owned = game_progress.courses_owned;
            s_snap.orig_diamond_cup_flags = game_progress.extra.diamond_cup_flags;
            s_snap.orig_master_class_flags = game_progress.extra.master_class_flags;
            s_snap.courses_active = true;
        }
        game_progress.courses_owned |= FZGX_ALL_COURSES_MASK;
        game_progress.extra.diamond_cup_flags |= 0x1u;
        game_progress.extra.master_class_flags |= 0x1u;
    } else if (s_snap.courses_active) {
        game_progress.courses_owned = s_snap.orig_courses_owned;
        game_progress.extra.diamond_cup_flags = s_snap.orig_diamond_cup_flags;
        game_progress.extra.master_class_flags = s_snap.orig_master_class_flags;
        s_snap.courses_active = false;
    }

    /* 4. All 9 Story chapters across all 3 difficulties */
    if (flags->unlock_all_story) {
        if (!s_snap.story_active) {
            for (int d = 0; d < 3; ++d) {
                s_snap.orig_story_chapters_owned[d] = game_progress.story[d].chapters_owned;
            }
            s_snap.story_active = true;
        }
        for (int d = 0; d < 3; ++d) {
            game_progress.story[d].chapters_owned |= FZGX_ALL_STORY_MASK;
        }
    } else if (s_snap.story_active) {
        for (int d = 0; d < 3; ++d) {
            game_progress.story[d].chapters_owned = s_snap.orig_story_chapters_owned[d];
        }
        s_snap.story_active = false;
    }

    /* 5. All 41 pilot ending movies & shop music */
    if (flags->unlock_all_extras) {
        if (!s_snap.extras_active) {
            s_snap.orig_music_owned = game_progress.music_owned;
            memcpy(s_snap.orig_ending_movies, game_progress.extra.ending_movies_unlocked,
                   sizeof(s_snap.orig_ending_movies));
            s_snap.extras_active = true;
        }
        game_progress.music_owned |= FZGX_ALL_MUSIC_MASK;
        memset(game_progress.extra.ending_movies_unlocked, 1,
               sizeof(game_progress.extra.ending_movies_unlocked));
    } else if (s_snap.extras_active) {
        game_progress.music_owned = s_snap.orig_music_owned;
        memcpy(game_progress.extra.ending_movies_unlocked, s_snap.orig_ending_movies,
               sizeof(s_snap.orig_ending_movies));
        s_snap.extras_active = false;
    }

    /* 6. Max tickets / credits (99,999) */
    if (flags->max_tickets) {
        if (!s_snap.tickets_active) {
            s_snap.orig_tickets = game_progress.tickets;
            s_snap.tickets_active = true;
        }
        game_progress.tickets = FZGX_MAX_TICKETS;
    } else if (s_snap.tickets_active) {
        game_progress.tickets = s_snap.orig_tickets;
        s_snap.tickets_active = false;
    }

    /* 7. Infinite boost / energy for Player 1 during active races */
    if (flags->infinite_energy &&
        mode_current == MD_GAME &&
        mode_current_submode == SMD_GAME_RACE) {
        CarBody *p1 = car_get_body(0);
        if (p1 != NULL && p1->energy > 0.0f && p1->energy < 100.0f) {
            p1->energy = 100.0f;
        }
    }
}

void fzgx_force_course_override(int course_id) {
    if (course_id > 0 && course_id < 64) {
        game_race_state.cup = 0xff;
        game_race_state.course_id = (u8)course_id;
    }
}

static bool s_forced_mode_applied = false;

void fzgx_force_mode_reset(void) {
    s_forced_mode_applied = false;
}

void fzgx_force_mode_override(int mode_id) {
    if (mode_id < 0 || mode_id > MD_ERRORDISP || s_forced_mode_applied) {
        return;
    }
    if (mode_current == MD_TITLE) {
        mode_next = (s16)mode_id;
        s_forced_mode_applied = true;
    }
}
