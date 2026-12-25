/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9C-1: production evaluator; compiled by firmware and host tests. */
#include "song_gesture_evaluator.h"

static void gesture_result_clear(song_gesture_evaluator_result_t *r)
{
    unsigned char *p = (unsigned char *)r;
    unsigned n = (unsigned)sizeof *r;
    while (n--)
        *p++ = 0u;
}

/* xorshift32: small, deterministic, private to the Song gesture stream. */
static uint32_t gesture_rng_next(song_gesture_rng_t *rng)
{
    uint32_t x = rng->state;
    if (!x)
        x = 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng->state = x;
    return x;
}

void song_gesture_rng_init(song_gesture_rng_t *rng, uint32_t seed)
{
    if (rng)
        rng->state = seed ? seed : 0x6D2B79F5u;
}

/* Rejection sampling avoids modulo bias for bounded tie selection. */
static uint32_t gesture_rng_bounded(song_gesture_rng_t *rng, uint32_t bound)
{
    /* xorshift32 has 2^32-1 possible states (zero is excluded). */
    uint32_t threshold = UINT32_MAX % bound;
    uint32_t value;

    do {
        value = gesture_rng_next(rng) - 1u;
    } while (value < threshold);

    return value % bound;
}

static uint8_t gesture_legacy_candidate_score(
    const song_section_context_t *section,
    const song_gesture_candidate_t *candidate)
{
    unsigned i;
    unsigned distance = 0u;
    for (i = 0u; i < SONG_GESTURE_OBJECTIVE_COUNT; ++i) {
        unsigned a = section->objectives[i];
        unsigned b = candidate->objective_level[i];
        distance += a > b ? a - b : b - a;
    }
    return (uint8_t)(SONG_GESTURE_MAX_SCORE - distance);
}

static uint8_t gesture_profile_fit_points(uint8_t strength,
                                          uint8_t objective_level)
{
    unsigned preference_weight =
        (objective_level == 0u || objective_level == 3u) ? 3u : 2u;
    return (uint8_t)(((unsigned)strength * preference_weight + 1u) / 3u);
}

static int gesture_profile_candidate_score(
    const song_section_context_t *section,
    const song_gesture_candidate_t *candidate,
    uint8_t *score_out, uint8_t *direction_out)
{
    unsigned i;
    unsigned positive_score = 0u;
    unsigned negative_score = 0u;

    if (!candidate->profile || candidate->profile->id != candidate->id)
        return 0;

    for (i = 0u; i < SONG_GESTURE_OBJECTIVE_COUNT; ++i) {
        const song_gesture_objective_effect_t *effect =
            &candidate->profile->effects[i];
        uint8_t objective = section->objectives[i];
        uint8_t desired = objective <= 1u ?
            SONG_GESTURE_EFFECT_DECREASE : SONG_GESTURE_EFFECT_INCREASE;
        uint8_t direction = effect->direction;
        uint8_t strength = effect->strength;
        unsigned fit;

        if (objective > 3u || direction > SONG_GESTURE_EFFECT_VARIABLE ||
            strength > SONG_GESTURE_STRENGTH_STRONG)
            return 0;
        if ((direction == SONG_GESTURE_EFFECT_NONE ||
             direction == SONG_GESTURE_EFFECT_NEUTRAL) !=
            (strength == SONG_GESTURE_STRENGTH_NONE))
            return 0;

        if (direction == SONG_GESTURE_EFFECT_VARIABLE) {
            /* Variable effects are relevant but cannot steer the control sign.
             * Give them one modest point, independent of movement direction. */
            positive_score += 1u;
            negative_score += 1u;
            continue;
        }
        if (direction == SONG_GESTURE_EFFECT_NONE ||
            direction == SONG_GESTURE_EFFECT_NEUTRAL)
            continue;

        fit = gesture_profile_fit_points(strength, objective);
        if (direction == desired)
            positive_score += fit;
        else
            negative_score += fit;
    }

    if (positive_score >= negative_score) {
        *score_out = (uint8_t)positive_score;
        *direction_out = SONG_GESTURE_CONTROL_POSITIVE;
    } else {
        *score_out = (uint8_t)negative_score;
        *direction_out = SONG_GESTURE_CONTROL_NEGATIVE;
    }
    return 1;
}

static int gesture_candidate_score(const song_section_context_t *section,
                                   const song_gesture_candidate_t *candidate,
                                   uint8_t *score_out,
                                   uint8_t *direction_out)
{
    unsigned i;
    if (candidate->profile)
        return gesture_profile_candidate_score(section, candidate,
                                               score_out, direction_out);

    for (i = 0u; i < SONG_GESTURE_OBJECTIVE_COUNT; ++i)
        if (candidate->objective_level[i] > 3u)
            return 0;
    *score_out = gesture_legacy_candidate_score(section, candidate);
    *direction_out = SONG_GESTURE_CONTROL_NONE;
    return 1;
}

int song_gesture_evaluator_stream_begin(
    song_gesture_evaluator_stream_t *stream,
    const song_section_context_t *section, uint32_t opportunities,
    uint8_t minimum_score, song_gesture_rng_t *gesture_rng)
{
    if (!stream)
        return 0;
    gesture_result_clear(&stream->result);
    stream->section = 0;
    stream->opportunities = 0u;
    stream->minimum_score = 0u;
    stream->gesture_rng = gesture_rng;
    stream->best_tie_count = 0u;
    stream->best_score = 0u;
    stream->have_best = 0u;

    if (!section || !section->active || !opportunities ||
        minimum_score > SONG_GESTURE_MAX_SCORE ||
        section->role > SONG_GESTURE_MAX_ROLE)
        return 0;
    stream->section = section;
    stream->opportunities = opportunities;
    stream->minimum_score = minimum_score;
    return 1;
}

int song_gesture_evaluator_stream_consider(
    song_gesture_evaluator_stream_t *stream,
    const song_gesture_candidate_t *candidate, uint8_t candidate_index,
    int eligible)
{
    uint16_t role_bit;
    uint8_t score;
    uint8_t control_direction;
    unsigned j;

    if (!stream || !stream->section || !candidate)
        return 0;
    if (!eligible || !candidate->id || !candidate->role_mask ||
        !(candidate->opportunity_mask & stream->opportunities))
        return 1;

    role_bit = (uint16_t)(1u << stream->section->role);
    if (!(candidate->role_mask & role_bit))
        return 1;

    for (j = 0u; j < SONG_GESTURE_OBJECTIVE_COUNT; ++j)
        if (stream->section->objectives[j] > 3u)
            return 1;

    if (!gesture_candidate_score(stream->section, candidate, &score,
                                 &control_direction))
        return 1;
    ++stream->result.evaluated_count;
    if (score < stream->minimum_score)
        return 1;

    if (!stream->have_best || score > stream->best_score) {
        stream->have_best = 1u;
        stream->best_score = score;
        stream->best_tie_count = 1u;
        stream->result.has_candidate = 1u;
        stream->result.candidate_id = candidate->id;
        stream->result.candidate_index = candidate_index;
        stream->result.score = score;
        stream->result.control_direction = control_direction;
    } else if (score == stream->best_score) {
        ++stream->best_tie_count;
        /* Preserve the original reservoir sampling and RNG consumption. */
        if (stream->gesture_rng &&
            gesture_rng_bounded(stream->gesture_rng,
                                (uint32_t)stream->best_tie_count) == 0u) {
            stream->result.candidate_id = candidate->id;
            stream->result.candidate_index = candidate_index;
            stream->result.control_direction = control_direction;
        }
    }
    return 1;
}

int song_gesture_evaluator_stream_finish(
    const song_gesture_evaluator_stream_t *stream,
    song_gesture_evaluator_result_t *result)
{
    if (!result)
        return 0;
    gesture_result_clear(result);
    if (!stream || !stream->section)
        return 0;
    *result = stream->result;
    return 1;
}

int song_gesture_evaluate(const song_gesture_evaluator_input_t *in,
                          song_gesture_evaluator_result_t *out)
{
    song_gesture_evaluator_stream_t stream;
    unsigned i;

    if (!out)
        return 0;
    gesture_result_clear(out);
    if (!in || !in->candidates || !in->candidate_count ||
        !song_gesture_evaluator_stream_begin(&stream, in->section,
            in->opportunities, in->minimum_score, in->gesture_rng))
        return 0;

    for (i = 0u; i < in->candidate_count; ++i) {
        int eligible = !in->candidate_eligible || in->candidate_eligible[i];
        if (!song_gesture_evaluator_stream_consider(
                &stream, &in->candidates[i], (uint8_t)i, eligible))
            return 0;
    }
    return song_gesture_evaluator_stream_finish(&stream, out);
}
