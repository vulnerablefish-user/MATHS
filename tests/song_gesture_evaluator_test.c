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
        {1u, (uint16_t)(1u << 2), SONG_OPP_BAR_BOUNDARY, {0u, 1u, 2u, 0u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f},
        {2u, (uint16_t)(1u << 2), SONG_OPP_BAR_BOUNDARY, {3u, 1u, 2u, 0u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f},
        {3u, (uint16_t)(1u << 2), SONG_OPP_BAR_BOUNDARY, {3u, 3u, 2u, 0u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f}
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
        {1u, (uint16_t)(1u << 2), SONG_OPP_BAR_BOUNDARY, {1u,1u,1u,1u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f},
        {2u, (uint16_t)(1u << 1), SONG_OPP_SECTION_ENTERED, {1u,1u,1u,1u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f},
        {3u, (uint16_t)(1u << 1), SONG_OPP_BAR_BOUNDARY, {1u,1u,1u,1u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f}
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
        1u, 1u, SONG_OPP_BAR_BOUNDARY, {0u,0u,0u,0u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f};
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
        {7u, 1u, SONG_OPP_BAR_BOUNDARY, {1u,2u,2u,2u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f},
        {8u, 1u, SONG_OPP_BAR_BOUNDARY, {3u,2u,2u,2u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f}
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
        {7u, 1u, SONG_OPP_BAR_BOUNDARY, {1u,2u,2u,2u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f},
        {8u, 1u, SONG_OPP_BAR_BOUNDARY, {3u,2u,2u,2u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f}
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
        1u, 1u, SONG_OPP_BAR_BOUNDARY, {0u,0u,0u,4u}, {0u, 0u, 0u}, 0u, 0u, 0u, {{0u}, 0u, 0u, {0u, 0u}, {0u}, 0u, 0u, 0u}, SONG_GESTURE_ACTION_NONE, 0u, 0.0f, 0, 0.0f};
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

static void test_profile_direction_tracks_objective(void)
{
    song_gesture_profile_t profile;
    song_section_context_t s = make_section(0u, 3u, 0u, 0u, 0u);
    song_gesture_candidate_t c;
    song_gesture_evaluator_input_t in;
    song_gesture_evaluator_result_t out;

    memset(&profile, 0, sizeof profile);
    profile.id = 91u;
    profile.effects[0].direction = SONG_GESTURE_EFFECT_INCREASE;
    profile.effects[0].strength = SONG_GESTURE_STRENGTH_STRONG;
    memset(&c, 0, sizeof c);
    c.id = profile.id;
    c.role_mask = 1u;
    c.opportunity_mask = SONG_OPP_BAR_BOUNDARY;
    c.budget_cost[SONG_BUDGET_DETAIL] = 1u;
    c.profile = &profile;

    memset(&in, 0, sizeof in);
    in.section = &s;
    in.opportunities = SONG_OPP_BAR_BOUNDARY;
    in.candidates = &c;
    in.candidate_count = 1u;
    assert(song_gesture_evaluate(&in, &out));
    assert(out.has_candidate);
    assert(out.score == 3u);
    assert(out.control_direction == SONG_GESTURE_CONTROL_POSITIVE);

    s.objectives[0] = 0u;
    assert(song_gesture_evaluate(&in, &out));
    assert(out.has_candidate);
    assert(out.score == 3u);
    assert(out.control_direction == SONG_GESTURE_CONTROL_NEGATIVE);
}

static void test_profile_strength_and_variable_effect_scoring(void)
{
    song_gesture_profile_t profile;
    song_section_context_t s = make_section(0u, 1u, 0u, 0u, 0u);
    song_gesture_candidate_t c;
    song_gesture_evaluator_input_t in;
    song_gesture_evaluator_result_t out;

    memset(&profile, 0, sizeof profile);
    profile.id = 92u;
    profile.effects[0].direction = SONG_GESTURE_EFFECT_DECREASE;
    profile.effects[0].strength = SONG_GESTURE_STRENGTH_STRONG;
    profile.effects[1].direction = SONG_GESTURE_EFFECT_VARIABLE;
    profile.effects[1].strength = SONG_GESTURE_STRENGTH_SUBTLE;
    memset(&c, 0, sizeof c);
    c.id = profile.id;
    c.role_mask = 1u;
    c.opportunity_mask = SONG_OPP_BAR_BOUNDARY;
    c.budget_cost[SONG_BUDGET_DETAIL] = 1u;
    c.profile = &profile;

    memset(&in, 0, sizeof in);
    in.section = &s;
    in.opportunities = SONG_OPP_BAR_BOUNDARY;
    in.candidates = &c;
    in.candidate_count = 1u;
    assert(song_gesture_evaluate(&in, &out));
    /* Level 1 is a mild decrease preference; strong effect scores 2.
     * VARIABLE contributes one context-independent point, not a direction. */
    assert(out.has_candidate);
    assert(out.score == 3u);
    assert(out.control_direction == SONG_GESTURE_CONTROL_POSITIVE);

    profile.effects[0].direction = SONG_GESTURE_EFFECT_NONE;
    profile.effects[0].strength = SONG_GESTURE_STRENGTH_NONE;
    profile.effects[1].direction = SONG_GESTURE_EFFECT_NONE;
    profile.effects[1].strength = SONG_GESTURE_STRENGTH_NONE;
    in.minimum_score = 1u;
    assert(song_gesture_evaluate(&in, &out));
    assert(!out.has_candidate);
    assert(out.evaluated_count == 1u);
}

static void test_profile_id_mismatch_is_rejected(void)
{
    song_gesture_profile_t profile;
    song_section_context_t s = make_section(0u, 3u, 0u, 0u, 0u);
    song_gesture_candidate_t c;
    song_gesture_evaluator_input_t in;
    song_gesture_evaluator_result_t out;

    memset(&profile, 0, sizeof profile);
    profile.id = 93u;
    memset(&c, 0, sizeof c);
    c.id = 94u;
    c.role_mask = 1u;
    c.opportunity_mask = SONG_OPP_BAR_BOUNDARY;
    c.profile = &profile;
    memset(&in, 0, sizeof in);
    in.section = &s;
    in.opportunities = SONG_OPP_BAR_BOUNDARY;
    in.candidates = &c;
    in.candidate_count = 1u;
    assert(song_gesture_evaluate(&in, &out));
    assert(!out.has_candidate);
    assert(out.evaluated_count == 0u);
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
    test_profile_direction_tracks_objective();
    test_profile_strength_and_variable_effect_scoring();
    test_profile_id_mismatch_is_rejected();
    puts("Song Gesture Evaluator 12E-B tests passed");
    return 0;
}
