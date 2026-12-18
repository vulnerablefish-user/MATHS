/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 8B: deterministic structural Song Planner. */
#pragma once
#include <stdint.h>
#include "song_project.h"

#define SONG_PLANNER_VERSION 1u
#define SONG_PLANNER_ARCHETYPE_AUTO 0xFFu

enum {
    SONG_PLANNER_ARCHETYPE_TRADITIONAL = 0,
    SONG_PLANNER_ARCHETYPE_CLUB = 1,
    SONG_PLANNER_ARCHETYPE_EVOLVING = 2,
    SONG_PLANNER_ARCHETYPE_CYCLIC = 3,
    SONG_PLANNER_ARCHETYPE_EXPERIMENTAL = 4
};

enum {
    SONG_PLANNER_PROFILE_SPACIOUS = 0,
    SONG_PLANNER_PROFILE_DANCE = 1,
    SONG_PLANNER_PROFILE_GROOVE = 2,
    SONG_PLANNER_PROFILE_CYCLIC = 3
};

enum {
    SONG_PLANNER_ROLE_INTRO = 0,
    SONG_PLANNER_ROLE_ESTABLISHMENT = 1,
    SONG_PLANNER_ROLE_DEVELOPMENT = 2,
    SONG_PLANNER_ROLE_BUILD = 3,
    SONG_PLANNER_ROLE_PEAK = 4,
    SONG_PLANNER_ROLE_BREAKDOWN = 5,
    SONG_PLANNER_ROLE_RESOLUTION = 6,
    SONG_PLANNER_ROLE_OUTRO = 7
};

typedef struct {
    uint8_t source_slot;
    uint32_t source_fingerprint;
    uint32_t seed;
    uint8_t length_bars;       /* 1..96 */
    uint8_t scene_mask;        /* bit 0..3; at least one scene */
    uint8_t archetype;         /* 0..4, or SONG_PLANNER_ARCHETYPE_AUTO */
    uint8_t strategy_profile;  /* SONG_PLANNER_PROFILE_* */
    uint8_t generation_options;
    uint8_t objectives;        /* Four packed 2-bit baseline values */
    uint16_t parameter_count;
    uint8_t macro_count;
    const uint16_t *scene_params[4];
    const int8_t *scene_macros[4];
} song_planner_brief_t;

/* On success, fills a complete structural Blueprint and returns 1.
 * On failure, returns 0 and leaves *project byte-for-byte unchanged.
 * Events remain empty; gesture generation is deliberately out of scope. */
int song_planner_generate(const song_planner_brief_t *brief,
                          song_project_t *project);
