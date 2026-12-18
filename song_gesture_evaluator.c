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

        if (!c->id || !c->role_mask ||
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

        /* Strict greater-than preserves input order for equal scores. */
        if (!have_best || score > best_score) {
            have_best = 1;
            best_score = score;
            out->has_candidate = 1u;
            out->candidate_id = c->id;
            out->candidate_index = (uint8_t)i;
            out->score = score;
        }
    }

    return 1;
}
