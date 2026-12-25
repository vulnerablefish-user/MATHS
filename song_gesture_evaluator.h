/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9C-1: pure evaluation of abstract gesture candidates. */
#pragma once
#include <stdint.h>
#include "song_section_director.h"
#include "song_opportunity_detector.h"
#include "song_budget.h"
#include "song_gesture_profile.h"

#define SONG_GESTURE_OBJECTIVE_COUNT 4u
#define SONG_GESTURE_MAX_ROLE 15u
#define SONG_GESTURE_MAX_SCORE 12u

typedef enum {
    SONG_GESTURE_CONTROL_NONE = 0u,
    SONG_GESTURE_CONTROL_POSITIVE = 1u,
    SONG_GESTURE_CONTROL_NEGATIVE = 2u
} song_gesture_control_direction_t;

/* Target footprint uses the same granularity as Stage 10D player ownership.
 * Eight parameter words cover the uint8_t parameter-ID space; one route word
 * covers the current 24 modulation slots. Keep this independent of DSP headers. */
#define SONG_GESTURE_TARGET_PARAM_WORDS 8u
#define SONG_GESTURE_TARGET_MOD_ROUTE_WORDS 1u

typedef struct {
    uint32_t param[SONG_GESTURE_TARGET_PARAM_WORDS];
    uint8_t macro_mask;
    uint8_t layer_mask;
    uint8_t noise_mask[2];       /* amount, tone and decay for snare/hat */
    uint32_t mod_route[SONG_GESTURE_TARGET_MOD_ROUTE_WORDS];
    uint8_t mod_bypass_mask;
    uint8_t seq_setting_mask;    /* formula, voicing, and per-layer arpeggiator */
    uint8_t pulse_seed;
} song_gesture_target_set_t;

typedef enum {
    SONG_GESTURE_ACTION_NONE = 0u,
    SONG_GESTURE_ACTION_PARAM = 1u
} song_gesture_action_type_t;

typedef struct {
    uint8_t id;                 /* zero is reserved for no action */
    uint16_t role_mask;         /* bit N permits Section Director role N */
    uint32_t opportunity_mask;  /* SONG_OPP_* bits */
    uint8_t objective_level[SONG_GESTURE_OBJECTIVE_COUNT]; /* 0..3 */
    uint8_t budget_cost[SONG_BUDGET_CLASS_COUNT]; /* Structural, Development, Detail */
    uint32_t repeat_window_bars;       /* zero disables frequency limit */
    uint8_t repeat_max_count;           /* zero disables frequency limit */
    uint32_t repeat_min_spacing_bars;   /* zero disables minimum spacing */
    song_gesture_target_set_t targets; /* every player-visible target this gesture may change */
    /* Stage 10E: explicit, pre-approved execution payload. The executor still
     * validates this descriptor against the target footprint and firmware metadata. */
    uint8_t action_type;
    uint8_t target_param_id;
    float target_value;         /* normalized parameter base/target, 0..1 */
    const song_gesture_profile_t *profile; /* NULL retains legacy abstract scoring */
    float target_step;          /* signed by evaluator direction; zero disables */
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
    uint8_t control_direction; /* POSITIVE or NEGATIVE for profiled candidates */
} song_gesture_evaluator_result_t;

/* Incremental form used when candidates are generated one at a time. The
 * accumulator retains only the current best result and tie count. */
typedef struct {
    const song_section_context_t *section;
    uint32_t opportunities;
    uint8_t minimum_score;
    song_gesture_rng_t *gesture_rng;
    song_gesture_evaluator_result_t result;
    uint16_t best_tie_count;
    uint8_t best_score;
    uint8_t have_best;
} song_gesture_evaluator_stream_t;

int song_gesture_evaluator_stream_begin(
    song_gesture_evaluator_stream_t *stream,
    const song_section_context_t *section, uint32_t opportunities,
    uint8_t minimum_score, song_gesture_rng_t *gesture_rng);
int song_gesture_evaluator_stream_consider(
    song_gesture_evaluator_stream_t *stream,
    const song_gesture_candidate_t *candidate, uint8_t candidate_index,
    int eligible);
int song_gesture_evaluator_stream_finish(
    const song_gesture_evaluator_stream_t *stream,
    song_gesture_evaluator_result_t *result);

/* Evaluates only eligible candidates. The optional seeded RNG advances only
 * when equal-scoring eligible candidates require tie-breaking. No allocation. */
int song_gesture_evaluate(const song_gesture_evaluator_input_t *input,
                          song_gesture_evaluator_result_t *result);
