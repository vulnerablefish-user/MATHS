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

static uint8_t gesture_candidate_score(const song_section_context_t *section,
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

int song_gesture_evaluate(const song_gesture_evaluator_input_t *in,
                          song_gesture_evaluator_result_t *out)
{
    unsigned i;
    unsigned best_tie_count = 0u;
    uint8_t best_score = 0u;
    int have_best = 0;

    if (!out)
        return 0;
    gesture_result_clear(out);

    if (!in || !in->section || !in->section->active ||
        !in->opportunities || !in->candidates ||
        !in->candidate_count ||
        in->minimum_score > SONG_GESTURE_MAX_SCORE ||
        in->section->role > SONG_GESTURE_MAX_ROLE)
        return 0;

    for (i = 0u; i < in->candidate_count; ++i) {
        const song_gesture_candidate_t *c = &in->candidates[i];
        uint16_t role_bit;
        uint8_t score;
        unsigned j;
        int valid = 1;

        if ((in->candidate_eligible && !in->candidate_eligible[i]) ||
            !c->id || !c->role_mask ||
            !(c->opportunity_mask & in->opportunities))
            continue;

        role_bit = (uint16_t)(1u << in->section->role);
        if (!(c->role_mask & role_bit))
            continue;

        for (j = 0u; j < SONG_GESTURE_OBJECTIVE_COUNT; ++j) {
            if (in->section->objectives[j] > 3u ||
                c->objective_level[j] > 3u) {
                valid = 0;
                break;
            }
        }
        if (!valid)
            continue;

        ++out->evaluated_count;
        score = gesture_candidate_score(in->section, c);
        if (score < in->minimum_score)
            continue;

        if (!have_best || score > best_score) {
            have_best = 1;
            best_score = score;
            best_tie_count = 1u;
            out->has_candidate = 1u;
            out->candidate_id = c->id;
            out->candidate_index = (uint8_t)i;
            out->score = score;
        } else if (score == best_score) {
            ++best_tie_count;
            /* Reservoir selection gives every equally-scored candidate an
               equal chance, while consuming only this private stream. */
            if (in->gesture_rng &&
                gesture_rng_bounded(in->gesture_rng, best_tie_count) == 0u) {
                out->candidate_id = c->id;
                out->candidate_index = (uint8_t)i;
            }
        }
    }

    return 1;
}
