/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 12D-1: project-local authored-event timeline and lifecycle. */
#pragma once
#include <stdint.h>
#include "song_project.h"

#define SONG_EVENT_PLAYER_PENDING   0u
#define SONG_EVENT_PLAYER_ACTIVE    1u
#define SONG_EVENT_PLAYER_COMPLETE  2u
#define SONG_EVENT_PLAYER_SKIPPED   3u
#define SONG_EVENT_PLAYER_CANCELLED 4u

typedef struct {
    uint8_t initialized;
    uint8_t start_armed;
    uint32_t last_discontinuity;
    uint64_t last_index;
    uint8_t state[SONG_PROJECT_MAX_EVENTS];
    uint16_t last_started;
    uint16_t last_completed;
    uint16_t last_skipped;
    uint16_t last_cancelled;
} song_event_player_t;

/* Four records map to each bar, so no grid point can start more than four. */
#define SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY 4u

typedef struct {
    uint8_t opportunity;
    uint8_t anchor;
    uint8_t discontinuity;
    uint16_t started;
    /* Flat project event-array indices, in ascending deterministic order. */
    uint16_t started_indices[SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY];
    uint16_t completed;
    uint16_t skipped;
    uint16_t cancelled;
} song_event_player_result_t;

void song_event_player_init(song_event_player_t *player);
/*
 * Tick in project-local bars. Four event records map to each bar; each record's
 * position is an independent 0..15 sixteenth-note start position. Duration is
 * measured in the same units. Only the current grid point is ever dispatched.
 * On the first anchor, position zero is eligible; a mid-bar anchor is not.
 */
int song_event_player_update(song_event_player_t *player,
                             const song_project_t *project,
                             uint8_t transport_running,
                             uint8_t total_bars,
                             uint32_t local_bar,
                             uint8_t position,
                             uint32_t discontinuity,
                             uint8_t opportunity,
                             song_event_player_result_t *result);
uint8_t song_event_player_state(const song_event_player_t *player,
                                unsigned event_index);
