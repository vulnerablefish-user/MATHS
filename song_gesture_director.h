/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9E: orchestration of section, opportunity, gesture, budget and memory. */
#pragma once
#include <stdint.h>
#include "song_section_director.h"
#include "song_opportunity_detector.h"
#include "song_gesture_evaluator.h"
#include "song_budget.h"
#include "song_arrangement_memory.h"

/* Return nonzero after filling one descriptor; return zero to omit this
 * catalogue position for the current evaluation. */
typedef int (*song_gesture_candidate_provider_t)(
    void *context, uint8_t candidate_index, song_gesture_candidate_t *candidate);

typedef struct {
    const song_project_t *project;
    uint8_t new_project;          /* explicit pulse; resets all runtime state */
    uint8_t transport_running;
    uint8_t scene_busy;
    uint8_t blueprint_bar;        /* zero-based position in the 96-bar Blueprint */
    uint32_t absolute_bar;        /* monotonic DSP transport bar */
    int phrase_index;
    uint8_t manual_scene_valid;
    uint8_t manual_scene;
    const uint8_t *section_budget_limits; /* 3 explicit ceilings for current section */
    const song_gesture_candidate_t *candidates; /* compatibility: fixed array */
    song_gesture_candidate_provider_t candidate_provider; /* preferred: one at a time */
    void *candidate_context;
    uint8_t candidate_count;
    uint8_t minimum_score;
    const song_gesture_target_set_t *player_owned_targets; /* NULL means no player claims */
} song_gesture_director_input_t;

typedef struct {
    uint8_t no_action;            /* explicit no-action result; default on every update */
    uint8_t has_decision;
    uint8_t candidate_id;
    uint8_t candidate_index;
    uint8_t score;
    uint8_t evaluated_count;
    uint8_t section_entered;      /* genuine section entry, not transport resume */
    uint32_t opportunities;
    uint32_t reservation_token;   /* Stage 10 commits/cancels this token */
    song_section_context_t section;
} song_gesture_director_result_t;

typedef struct {
    uint32_t token;
    uint32_t absolute_bar;
    uint32_t opportunities;
    uint8_t candidate_id;
    uint8_t section_index;
    uint8_t section_role;
    uint8_t active;
    song_gesture_target_set_t targets; /* retained for player-takeover arbitration */
    uint8_t action_type;
    uint8_t target_param_id;
    float target_value;
} song_gesture_pending_decision_t;

typedef struct {
    uint8_t initialized;
    uint8_t current_section_valid;
    uint8_t current_section_index;
    song_gesture_pending_decision_t pending[SONG_BUDGET_MAX_RESERVATIONS];
    song_section_director_t section_director;
    song_opportunity_detector_t opportunity_detector;
    song_gesture_rng_t gesture_rng;
    song_budget_t budget;
    song_arrangement_memory_t memory;
} song_gesture_director_t;

/* State is runtime-only. Caller must assert new_project for each genuinely new
 * project; pointer changes and transport restarts are deliberately not identity
 * signals. No persistent Song Project fields or global/DSP RNG are used. */
typedef struct {
    song_section_context_t section;
    uint32_t opportunities;
    uint32_t phrase_serial;
    uint32_t phrase_start_bar;
    uint8_t section_valid;
    uint8_t genuine_entry;
    uint8_t section_exit;
} song_gesture_director_prepared_t;

void song_gesture_director_init(song_gesture_director_t *director);
/* Prepare advances section/opportunity state exactly once, but leaves pending
 * reservations and section budgets untouched for scheduler arbitration. */
int song_gesture_director_prepare(song_gesture_director_t *director,
                                  const song_gesture_director_input_t *input,
                                  song_gesture_director_prepared_t *prepared);
/* Evaluate applies section-entry/exit bookkeeping after scheduler cancellations. */
int song_gesture_director_evaluate(song_gesture_director_t *director,
                                   const song_gesture_director_input_t *input,
                                   const song_gesture_director_prepared_t *prepared,
                                   song_gesture_director_result_t *result);
/* Compatibility wrapper for existing Stage 9 tests and callers. */
int song_gesture_director_update(song_gesture_director_t *director,
                                 const song_gesture_director_input_t *input,
                                 song_gesture_director_result_t *result);
/* Stage 10 calls commit only when execution begins, or cancel if it does not. */
int song_gesture_director_commit(song_gesture_director_t *director, uint32_t token);
/* Copy the immutable execution payload retained with a pending reservation. */
int song_gesture_director_get_pending(const song_gesture_director_t *director,
                                      uint32_t token,
                                      song_gesture_pending_decision_t *pending);
int song_gesture_director_cancel(song_gesture_director_t *director, uint32_t token);
/* Return the token of a pending decision whose targets intersect player ownership. */
int song_gesture_director_find_conflicting_pending(
    const song_gesture_director_t *director,
    const song_gesture_target_set_t *player_owned_targets,
    uint32_t *token);
