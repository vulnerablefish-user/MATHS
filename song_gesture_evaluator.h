/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9C-1: pure evaluation of abstract gesture candidates. */
#pragma once
#include <stdint.h>
#include "song_section_director.h"
#include "song_opportunity_detector.h"

#define SONG_GESTURE_OBJECTIVE_COUNT 4u
#define SONG_GESTURE_MAX_ROLE 15u
#define SONG_GESTURE_MAX_SCORE 12u

typedef struct {
    uint8_t id;                 /* zero is reserved for no action */
    uint16_t role_mask;         /* bit N permits Section Director role N */
    uint32_t opportunity_mask;  /* SONG_OPP_* bits */
    uint8_t objective_level[SONG_GESTURE_OBJECTIVE_COUNT]; /* 0..3 */
} song_gesture_candidate_t;

/* Independent deterministic gesture stream. Initialise from the project's
 * gesture_stream_seed; never share this state with global/DSP randomness. */
typedef struct {
    uint32_t state;
} song_gesture_rng_t;

void song_gesture_rng_init(song_gesture_rng_t *rng, uint32_t seed);

typedef struct {
    const song_section_context_t *section;
    uint32_t opportunities;
    const song_gesture_candidate_t *candidates;
    uint8_t candidate_count;
    uint8_t minimum_score;      /* 0..12; candidates below this are rejected */
    song_gesture_rng_t *gesture_rng; /* required for seeded tie-breaking */
} song_gesture_evaluator_input_t;

typedef struct {
    uint8_t has_candidate;
    uint8_t candidate_id;
    uint8_t candidate_index;
    uint8_t score;
    uint8_t evaluated_count;
} song_gesture_evaluator_result_t;

/* Pure function: no state, random numbers, allocation, or side effects.
 * Ties are resolved by input order in 9C-1; seeded tie-breaking is 9C-2. */
int song_gesture_evaluate(const song_gesture_evaluator_input_t *input,
                          song_gesture_evaluator_result_t *result);
