/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9C-1: pure evaluation of abstract gesture candidates. */
#pragma once
#include <stdint.h>
#include "song_section_director.h"
#include "song_opportunity_detector.h"
#include "song_budget.h"

#define SONG_GESTURE_OBJECTIVE_COUNT 4u
#define SONG_GESTURE_MAX_ROLE 15u
#define SONG_GESTURE_MAX_SCORE 12u

typedef struct {
    uint8_t id;                 /* zero is reserved for no action */
    uint16_t role_mask;         /* bit N permits Section Director role N */
    uint32_t opportunity_mask;  /* SONG_OPP_* bits */
    uint8_t objective_level[SONG_GESTURE_OBJECTIVE_COUNT]; /* 0..3 */
    uint8_t budget_cost[SONG_BUDGET_CLASS_COUNT]; /* Structural, Development, Detail */
    uint32_t repeat_window_bars;       /* zero disables frequency limit */
    uint8_t repeat_max_count;           /* zero disables frequency limit */
    uint32_t repeat_min_spacing_bars;   /* zero disables minimum spacing */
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
    song_gesture_rng_t *gesture_rng; /* private seeded stream for tie-breaking */
    const uint8_t *candidate_eligible; /* optional; NULL means all eligible */
} song_gesture_evaluator_input_t;

typedef struct {
    uint8_t has_candidate;
    uint8_t candidate_id;
    uint8_t candidate_index;
    uint8_t score;
    uint8_t evaluated_count;
} song_gesture_evaluator_result_t;

/* Evaluates only eligible candidates. The optional seeded RNG advances only
 * when equal-scoring eligible candidates require tie-breaking. No allocation. */
int song_gesture_evaluate(const song_gesture_evaluator_input_t *input,
                          song_gesture_evaluator_result_t *result);
