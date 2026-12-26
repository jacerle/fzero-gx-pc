#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FzgxCheatFlags {
    bool unlock_all_vehicles;
    bool unlock_all_parts;
    bool unlock_all_courses;
    bool unlock_all_story;
    bool unlock_all_extras;
    bool max_tickets;
    bool infinite_energy;
} FzgxCheatFlags;

/* Applies active cheat flags to live game_progress / player state and restores
 * snapshotted values when a cheat is toggled back off. Safe to call each frame. */
void fzgx_cheats_apply(const FzgxCheatFlags *flags);

/* Clears internal restore snapshots (e.g. for unit tests or hard reset). */
void fzgx_cheats_reset_snapshots(void);

/* Forces Grand Prix/Race course_id when > 0 (for automated course repro/profiling). */
void fzgx_force_course_override(int course_id);

/* Force one-shot game mode transition once MD_TITLE is reached (-1 = disabled). */
void fzgx_force_mode_override(int mode_id);
void fzgx_force_mode_reset(void);

#ifdef __cplusplus
}
#endif
