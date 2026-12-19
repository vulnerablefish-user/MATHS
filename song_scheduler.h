/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 10C: single-pending-decision lifecycle scheduler. */
#pragma once
#include <stdint.h>
#include "song_grid.h"

typedef struct {
    uint8_t transport_running, section_active, section_index;
    uint32_t phrase_serial, discontinuity, project_generation;
} song_scheduler_context_t;

typedef struct {
    uint8_t valid, candidate_id;
    uint32_t reservation_token;
} song_scheduler_decision_t;

typedef struct {
    uint8_t cancelled;
    uint32_t cancel_token;
    uint8_t start_ready, candidate_id;
    uint32_t start_token;
    uint64_t grid_index;
} song_scheduler_result_t;

typedef struct {
    uint8_t pending, start_reported, cancel_requested, candidate_id, section_index;
    uint32_t reservation_token, phrase_serial, discontinuity, project_generation;
} song_scheduler_t;

void song_scheduler_init(song_scheduler_t *scheduler);
int song_scheduler_update(song_scheduler_t *scheduler,
                          const song_scheduler_context_t *context,
                          const song_grid_result_t *grid,
                          song_scheduler_result_t *result);
int song_scheduler_accept(song_scheduler_t *scheduler,
                          const song_scheduler_decision_t *decision,
                          const song_scheduler_context_t *context,
                          const song_grid_result_t *grid,
                          song_scheduler_result_t *result);
int song_scheduler_cancel(song_scheduler_t *scheduler,
                          song_scheduler_result_t *result);

/* Acknowledge only after the Director successfully cancels this reservation. */
int song_scheduler_cancel_confirm(song_scheduler_t *scheduler, uint32_t token);
int song_scheduler_finish(song_scheduler_t *scheduler, uint32_t token);
