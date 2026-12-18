/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9C-1 host tests. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "song_gesture_evaluator.h"
#include "song_opportunity_detector.h"

static song_section_context_t make_section(unsigned role,
                                           unsigned energy,
                                           unsigned tension,
                                           unsigned density,
                                           unsigned motion)
{
    song_section_context_t s;
    memset(&s, 0, sizeof s);
    s.active = 1u;
    s.role = (uint8_t)role;
    s.objectives[0] = (uint8_t)energy;
    s.objectives[1] = (uint8_t)tension;
    s.objectives[2] = (uint8_t)density;
    s.objectives[3] = (uint8_t)motion;
    return s;
}

static void test_best_objective_match_wins(void)
{
    song_section_context_t s = make_section(2u, 3u, 1u, 2u, 0u);
    song_gesture_candidate_t c[3] = {
        {1u, (uint16_t)(1u << 2), SONG_OPP_BAR_BOUNDARY, {0u, 1u, 2u, 0u}, {0u, 0u, 0u}, 0u, 0u, 0u},
        {2u, (uint16_t)(1u << 2), SONG_OPP_BAR_BOUNDARY, {3u, 1u, 2u, 0u}, {0u, 0u, 0u}, 0u, 0u, 0u},
        {3u, (uint16_t)(1u << 2), SONG_OPP_BAR_BOUNDARY, {3u, 3u, 2u, 0u}, {0u, 0u, 0u}, 0u, 0u, 0u}
    };
    song_gesture_evaluator_input_t in;
    song_gesture_evaluator_result_t out;
    memset(&in, 0, sizeof in);
    in.section = &s;
    in.opportunities = SONG_OPP_BAR_BOUNDARY;
    in.candidates = c;
    in.candidate_count = 3u;
    in.minimum_score = 0u;
    assert(song_gesture_evaluate(&in, &out));
    assert(out.has_candidate && out.candidate_id == 2u);
    assert(out.score == SONG_GESTURE_MAX_SCORE);
    assert(out.evaluated_count == 3u);
}

static void test_role_and_opportunity_filtering(void)
{
    song_section_context_t s = make_section(1u, 1u, 1u, 1u, 1u);
    song_gesture_candidate_t c[3] = {
        {1u, (uint16_t)(1u << 2), SONG_OPP_BAR_BOUNDARY, {1u,1u,1u,1u}, {0u, 0u, 0u}, 0u, 0u, 0u},
        {2u, (uint16_t)(1u << 1), SONG_OPP_SECTION_ENTERED, {1u,1u,1u,1u}, {0u, 0u, 0u}, 0u, 0u, 0u},
        {3u, (uint16_t)(1u << 1), SONG_OPP_BAR_BOUNDARY, {1u,1u,1u,1u}, {0u, 0u, 0u}, 0u, 0u, 0u}
    };
    song_gesture_evaluator_input_t in;
    song_gesture_evaluator_result_t out;
    memset(&in, 0, sizeof in);
    in.section = &s;
    in.opportunities = SONG_OPP_BAR_BOUNDARY;
    in.candidates = c;
    in.candidate_count = 3u;
    assert(song_gesture_evaluate(&in, &out));
    assert(out.has_candidate && out.candidate_id == 3u);
    assert(out.evaluated_count == 1u);
}

static void test_no_action_is_valid(void)
{
    song_section_context_t s = make_section(0u, 3u, 3u, 3u, 3u);
    song_gesture_candidate_t c = {
        1u, 1u, SONG_OPP_BAR_BOUNDARY, {0u,0u,0u,0u}, {0u, 0u, 0u}, 0u, 0u, 0u};
    song_gesture_evaluator_input_t in;
    song_gesture_evaluator_result_t out;
    memset(&in, 0, sizeof in);
    in.section = &s;
    in.opportunities = SONG_OPP_BAR_BOUNDARY;
    in.candidates = &c;
    in.candidate_count = 1u;
    in.minimum_score = 1u;
    assert(song_gesture_evaluate(&in, &out));
    assert(!out.has_candidate);
    assert(out.candidate_id == 0u);
    assert(out.evaluated_count == 1u);
}

static void test_ties_preserve_catalogue_order(void)
{
    song_section_context_t s = make_section(0u, 2u, 2u, 2u, 2u);
    song_gesture_candidate_t c[2] = {
        {7u, 1u, SONG_OPP_BAR_BOUNDARY, {1u,2u,2u,2u}, {0u, 0u, 0u}, 0u, 0u, 0u},
        {8u, 1u, SONG_OPP_BAR_BOUNDARY, {3u,2u,2u,2u}, {0u, 0u, 0u}, 0u, 0u, 0u}
    };
    song_gesture_evaluator_input_t in;
    song_gesture_evaluator_result_t out;
    memset(&in, 0, sizeof in);
    in.section = &s;
    in.opportunities = SONG_OPP_BAR_BOUNDARY;
    in.candidates = c;
    in.candidate_count = 2u;
    assert(song_gesture_evaluate(&in, &out));
    assert(out.has_candidate && out.candidate_id == 7u);
}

static void test_seeded_tie_breaking(void)
{
    song_section_context_t s = make_section(0u, 2u, 2u, 2u, 2u);
    song_gesture_candidate_t c[2] = {
        {7u, 1u, SONG_OPP_BAR_BOUNDARY, {1u,2u,2u,2u}, {0u, 0u, 0u}, 0u, 0u, 0u},
        {8u, 1u, SONG_OPP_BAR_BOUNDARY, {3u,2u,2u,2u}, {0u, 0u, 0u}, 0u, 0u, 0u}
    };
    song_gesture_evaluator_input_t in;
    song_gesture_evaluator_result_t a, b, different;
    song_gesture_rng_t rng_a, rng_b, rng_c;

    memset(&in, 0, sizeof in);
    in.section = &s;
    in.opportunities = SONG_OPP_BAR_BOUNDARY;
    in.candidates = c;
    in.candidate_count = 2u;
    song_gesture_rng_init(&rng_a, 1u);
    song_gesture_rng_init(&rng_b, 1u);
    song_gesture_rng_init(&rng_c, 2u);
    in.gesture_rng = &rng_a;
    assert(song_gesture_evaluate(&in, &a));
    in.gesture_rng = &rng_b;
    assert(song_gesture_evaluate(&in, &b));
    in.gesture_rng = &rng_c;
    assert(song_gesture_evaluate(&in, &different));

    assert(a.has_candidate && b.has_candidate && different.has_candidate);
    assert(a.candidate_id == b.candidate_id);
    assert(a.candidate_id != different.candidate_id);
    assert(rng_a.state == rng_b.state);
    assert(rng_a.state != rng_c.state);
}

static void test_rng_zero_seed_is_valid(void)
{
    song_gesture_rng_t a, b;
    song_gesture_rng_init(&a, 0u);
    song_gesture_rng_init(&b, 0x6D2B79F5u);
    assert(a.state == b.state);
}

static void test_invalid_inputs_and_objectives(void)
{
    song_section_context_t s = make_section(0u, 0u, 0u, 0u, 0u);
    song_gesture_candidate_t c = {
        1u, 1u, SONG_OPP_BAR_BOUNDARY, {0u,0u,0u,4u}, {0u, 0u, 0u}, 0u, 0u, 0u};
    song_gesture_evaluator_input_t in;
    song_gesture_evaluator_result_t out;
    memset(&in, 0, sizeof in);
    in.section = &s;
    in.opportunities = SONG_OPP_BAR_BOUNDARY;
    in.candidates = &c;
    in.candidate_count = 1u;
    assert(song_gesture_evaluate(&in, &out));
    assert(!out.has_candidate && out.evaluated_count == 0u);
    s.active = 0u;
    assert(!song_gesture_evaluate(&in, &out));
    assert(!out.has_candidate);
}

int main(void)
{
    test_best_objective_match_wins();
    test_role_and_opportunity_filtering();
    test_no_action_is_valid();
    test_ties_preserve_catalogue_order();
    test_seeded_tie_breaking();
    test_rng_zero_seed_is_valid();
    test_invalid_inputs_and_objectives();
    puts("Song Gesture Evaluator 9C-1 tests passed");
    return 0;
}
