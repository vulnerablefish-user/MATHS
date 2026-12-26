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

/* Stage 12E-I-A6: bounded multi-reservation scheduler foundation.
 * This pool is separate from the legacy single-reservation API above.
 * Each slot retains the same cancellation/confirmation contract. */
#define SONG_SCHEDULER_POOL_CAPACITY 8u

typedef struct {
    song_scheduler_t slots[SONG_SCHEDULER_POOL_CAPACITY];
} song_scheduler_pool_t;

void song_scheduler_pool_init(song_scheduler_pool_t *pool);
unsigned song_scheduler_pool_pending_count(const song_scheduler_pool_t *pool);
int song_scheduler_pool_accept(song_scheduler_pool_t *pool,
                               const song_scheduler_decision_t *decision,
                               const song_scheduler_context_t *context,
                               const song_grid_result_t *grid,
                               song_scheduler_result_t *result);
/* Update one slot at a time. This avoids an eight-result stack allocation in
 * the firmware audio/control path and lets the caller retain each notification. */
int song_scheduler_pool_update_slot(song_scheduler_pool_t *pool, unsigned slot,
                                    const song_scheduler_context_t *context,
                                    const song_grid_result_t *grid,
                                    song_scheduler_result_t *result);

/* Token lookup associates runtime records with their exact scheduler owner. */
song_scheduler_t *song_scheduler_pool_find_token(song_scheduler_pool_t *pool,
                                                 uint32_t token);

int song_scheduler_pool_update(song_scheduler_pool_t *pool,
                               const song_scheduler_context_t *context,
                               const song_grid_result_t *grid,
                               song_scheduler_result_t results[SONG_SCHEDULER_POOL_CAPACITY]);
int song_scheduler_pool_cancel(song_scheduler_pool_t *pool, uint32_t token,
                               song_scheduler_result_t *result);
int song_scheduler_pool_cancel_confirm(song_scheduler_pool_t *pool, uint32_t token);
int song_scheduler_pool_finish(song_scheduler_pool_t *pool, uint32_t token);
