/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "song_gesture_director.h"

static void make_project(song_project_t *p)
{
    song_project_bytes_zero((uint8_t *)p, sizeof *p);
    maths_sample_config_defaults(&p->sample_config);
    p->source_slot = 0u;
    p->page_count = 2u;
    p->section_count = 2u;
    p->sections[0].start_bar = 0u;
    p->sections[0].length_bars = 4u;
    p->sections[0].scene = 0u;
    p->sections[0].role = 1u;
    p->sections[1].start_bar = 4u;
    p->sections[1].length_bars = 4u;
    p->sections[1].scene = 1u;
    p->sections[1].role = 2u;
    p->pages[0].scene = 0u;
    p->pages[1].scene = 1u;
    p->gesture_stream_seed = 0x12345678u;
}

static void make_candidate(song_gesture_candidate_t *c, uint8_t id,
                           uint8_t development_cost, uint8_t objective)
{
    unsigned i;
    song_project_bytes_zero((uint8_t *)c, sizeof *c);
    c->id = id;
    c->role_mask = (uint16_t)((1u << 1) | (1u << 2));
    c->opportunity_mask = SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY;
    for (i = 0u; i < SONG_GESTURE_OBJECTIVE_COUNT; ++i)
        c->objective_level[i] = objective;
    c->budget_cost[SONG_BUDGET_DEVELOPMENT] = development_cost;
}

static void test_affordability_before_scoring(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_result_t out;
    song_gesture_candidate_t candidates[2];
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 2u, 1u, 2u };

    make_project(&project);
    make_candidate(&candidates[0], 10u, 2u, 0u); /* perfect score, unaffordable */
    make_candidate(&candidates[1], 11u, 1u, 1u); /* lower score, affordable */
    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.blueprint_bar = 0u;
    in.absolute_bar = 0u;
    in.phrase_index = 0;
    in.section_budget_limits = limits;
    in.candidates = candidates;
    in.candidate_count = 2u;
    in.minimum_score = 0u;
    assert(song_gesture_director_update(&director, &in, &out));
    in.new_project = 0u;
    assert(out.has_decision && !out.no_action);
    assert(out.candidate_id == 11u);
    assert(out.section_entered);
    assert(out.reservation_token != 0u);
    assert(song_gesture_director_commit(&director, out.reservation_token));
    assert(song_budget_committed(&director.budget, SONG_BUDGET_DEVELOPMENT) == 1u);
}

static void test_transport_restart_preserves_section_state(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_result_t out;
    song_gesture_candidate_t candidate;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 2u, 2u, 2u };
    uint8_t history_count;
    uint16_t committed;
    uint32_t token;

    make_project(&project);
    make_candidate(&candidate, 20u, 1u, 0u);
    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.blueprint_bar = 0u;
    in.absolute_bar = 0u;
    in.phrase_index = 0;
    in.section_budget_limits = limits;
    in.candidates = &candidate;
    in.candidate_count = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    in.new_project = 0u;
    assert(out.has_decision);
    token = out.reservation_token;
    assert(song_gesture_director_commit(&director, token));
    history_count = director.memory.section_count;
    committed = song_budget_committed(&director.budget, SONG_BUDGET_DEVELOPMENT);

    in.transport_running = 0u;
    in.section_budget_limits = 0;
    assert(song_gesture_director_update(&director, &in, &out));
    in.transport_running = 1u;
    in.section_budget_limits = limits;
    in.absolute_bar = 10u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(!out.section_entered);
    assert(!(out.opportunities & SONG_OPP_SECTION_ENTERED));
    assert(director.memory.section_count == history_count);
    assert(song_budget_committed(&director.budget, SONG_BUDGET_DEVELOPMENT) == committed);

    in.absolute_bar = 11u;
    in.blueprint_bar = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(!out.section_entered);
    assert(director.memory.section_count == history_count);
    assert(song_budget_committed(&director.budget, SONG_BUDGET_DEVELOPMENT) == committed);
}

static void test_section_entry_resets_budget_once(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_result_t out;
    song_gesture_candidate_t candidate;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 2u, 2u, 2u };

    make_project(&project);
    make_candidate(&candidate, 30u, 1u, 0u);
    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.blueprint_bar = 0u;
    in.absolute_bar = 0u;
    in.phrase_index = 0;
    in.section_budget_limits = limits;
    in.candidates = &candidate;
    in.candidate_count = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    in.new_project = 0u;
    assert(out.has_decision);
    assert(song_gesture_director_commit(&director, out.reservation_token));
    assert(song_budget_committed(&director.budget, SONG_BUDGET_DEVELOPMENT) == 1u);

    in.blueprint_bar = 4u;
    in.absolute_bar = 4u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.section_entered);
    assert(director.memory.section_count == 2u);
    assert(song_budget_committed(&director.budget, SONG_BUDGET_DEVELOPMENT) == 0u);
}

static void test_candidate_repeat_spacing(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_result_t out;
    song_gesture_candidate_t candidate;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 4u, 4u, 4u };

    make_project(&project);
    make_candidate(&candidate, 40u, 1u, 0u);
    candidate.repeat_window_bars = 8u;
    candidate.repeat_max_count = 1u;
    candidate.repeat_min_spacing_bars = 4u;
    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.blueprint_bar = 0u;
    in.absolute_bar = 0u;
    in.phrase_index = 0;
    in.section_budget_limits = limits;
    in.candidates = &candidate;
    in.candidate_count = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    in.new_project = 0u;
    assert(out.has_decision);
    assert(song_gesture_director_cancel(&director, out.reservation_token));
    assert(director.memory.gesture_count == 0u);

    /* A cancelled proposal did not happen: it may be proposed again. */
    in.blueprint_bar = 1u;
    in.absolute_bar = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.has_decision);
    assert(song_gesture_director_commit(&director, out.reservation_token));
    assert(director.memory.gesture_count == 1u);

    in.blueprint_bar = 2u;
    in.absolute_bar = 2u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.no_action && !out.has_decision);
    assert(out.evaluated_count == 0u);
}


static void test_pending_reservation_obeys_repeat_policy(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_result_t out;
    song_gesture_candidate_t candidate;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 4u, 4u, 4u };
    uint32_t first_token;

    make_project(&project);
    make_candidate(&candidate, 45u, 1u, 0u);
    candidate.repeat_window_bars = 8u;
    candidate.repeat_max_count = 1u;
    candidate.repeat_min_spacing_bars = 4u;
    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.blueprint_bar = 0u;
    in.absolute_bar = 0u;
    in.phrase_index = 0;
    in.section_budget_limits = limits;
    in.candidates = &candidate;
    in.candidate_count = 1u;

    assert(song_gesture_director_update(&director, &in, &out));
    in.new_project = 0u;
    assert(out.has_decision);
    first_token = out.reservation_token;
    assert(first_token != 0u);
    assert(director.memory.gesture_count == 0u);

    /* The first proposal is still pending, so the same gesture is blocked. */
    in.blueprint_bar = 1u;
    in.absolute_bar = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.no_action && !out.has_decision);

    /* Cancelling removes the pending repetition constraint. */
    assert(song_gesture_director_cancel(&director, first_token));
    in.blueprint_bar = 2u;
    in.absolute_bar = 2u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.has_decision);
    assert(out.reservation_token != first_token);
}

static void test_blueprint_exit_then_reentry_is_new_entry(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_result_t out;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 2u, 2u, 2u };

    make_project(&project);
    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.blueprint_bar = 0u;
    in.absolute_bar = 0u;
    in.phrase_index = 0;
    in.section_budget_limits = limits;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.section_entered);

    in.new_project = 0u;
    in.blueprint_bar = 8u;
    in.absolute_bar = 8u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(!out.section.active);
    assert(!director.current_section_valid);

    in.blueprint_bar = 0u;
    in.absolute_bar = 9u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.section.active && out.section_entered);
    assert(director.memory.section_count == 2u);
}

static void test_frequency_limit_and_unrestricted_policy(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_result_t out;
    song_gesture_candidate_t candidate;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 20u, 20u, 20u };

    make_project(&project);
    make_candidate(&candidate, 50u, 1u, 0u);
    candidate.repeat_window_bars = 8u;
    candidate.repeat_max_count = 1u;
    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.blueprint_bar = 0u;
    in.absolute_bar = 0u;
    in.phrase_index = 0;
    in.section_budget_limits = limits;
    in.candidates = &candidate;
    in.candidate_count = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    in.new_project = 0u;
    assert(out.has_decision);
    assert(song_gesture_director_commit(&director, out.reservation_token));

    in.blueprint_bar = 1u;
    in.absolute_bar = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.no_action);

    candidate.repeat_window_bars = 0u;
    candidate.repeat_max_count = 0u;
    candidate.repeat_min_spacing_bars = 0u;
    in.blueprint_bar = 2u;
    in.absolute_bar = 2u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.has_decision);
}


static void test_prepare_defers_section_entry_until_scheduler_cancel(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_prepared_t prepared;
    song_gesture_director_result_t out;
    song_gesture_candidate_t candidate;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 4u, 4u, 4u };
    uint32_t token;

    make_project(&project);
    make_candidate(&candidate, 70u, 1u, 0u);
    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.section_budget_limits = limits;
    in.candidates = &candidate;
    in.candidate_count = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.has_decision);
    token = out.reservation_token;
    in.new_project = 0u;

    in.blueprint_bar = 4u;
    in.absolute_bar = 4u;
    assert(song_gesture_director_prepare(&director, &in, &prepared));
    assert(prepared.section_valid && prepared.genuine_entry);
    assert(director.pending[0].active);
    assert(song_gesture_director_cancel(&director, token));
    assert(!director.pending[0].active);
    assert(song_gesture_director_evaluate(&director, &in, &prepared, &out));
    assert(out.section_entered);
    assert(director.memory.section_count == 2u);
}

static void test_prepare_defers_section_exit_until_scheduler_cancel(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_prepared_t prepared;
    song_gesture_director_result_t out;
    song_gesture_candidate_t candidate;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 4u, 4u, 4u };
    uint32_t token;

    make_project(&project);
    make_candidate(&candidate, 71u, 1u, 0u);
    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.section_budget_limits = limits;
    in.candidates = &candidate;
    in.candidate_count = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.has_decision);
    token = out.reservation_token;
    in.new_project = 0u;

    in.blueprint_bar = 8u;
    in.absolute_bar = 8u;
    assert(song_gesture_director_prepare(&director, &in, &prepared));
    assert(prepared.section_exit);
    assert(director.current_section_valid);
    assert(director.pending[0].active);
    assert(song_gesture_director_cancel(&director, token));
    assert(!director.pending[0].active);
    assert(song_gesture_director_evaluate(&director, &in, &prepared, &out));
    assert(!director.current_section_valid);
    assert(director.memory.section_count == 1u);
}

static void test_profile_direction_sets_execution_target(void)
{
    song_project_t project;
    song_gesture_director_t director;
    song_gesture_director_input_t in;
    song_gesture_director_result_t out;
    song_gesture_pending_decision_t pending;
    song_gesture_candidate_t candidate;
    song_gesture_profile_t profile;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = { 2u, 2u, 2u };

    make_project(&project);
    memset(&profile, 0, sizeof profile);
    profile.id = 91u;
    profile.effects[0].direction = SONG_GESTURE_EFFECT_INCREASE;
    profile.effects[0].strength = SONG_GESTURE_STRENGTH_STRONG;

    song_project_bytes_zero((uint8_t *)&candidate, sizeof candidate);
    candidate.id = profile.id;
    candidate.role_mask = (uint16_t)(1u << 1);
    candidate.opportunity_mask = SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY;
    candidate.budget_cost[SONG_BUDGET_DETAIL] = 1u;
    candidate.action_type = SONG_GESTURE_ACTION_PARAM;
    candidate.target_param_id = 10u;
    candidate.target_value = 0.50f;
    candidate.target_step = 0.06f;
    candidate.profile = &profile;

    song_gesture_director_init(&director);
    song_project_bytes_zero((uint8_t *)&in, sizeof in);
    in.project = &project;
    in.new_project = 1u;
    in.transport_running = 1u;
    in.blueprint_bar = 0u;
    in.absolute_bar = 0u;
    in.phrase_index = 0;
    in.section_budget_limits = limits;
    in.candidates = &candidate;
    in.candidate_count = 1u;
    in.minimum_score = 0u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.has_decision);
    assert(song_gesture_director_get_pending(&director, out.reservation_token,
                                             &pending));
    /* Energy objective zero prefers a decrease. Since positive control movement
     * increases Energy, the Director must execute the negative control direction. */
    assert(pending.target_value > 0.439f && pending.target_value < 0.441f);

    /* The final normalized range is the full 0..1 interval, not a prototype
     * 0.05..0.95 safety band. Verify the negative edge clamps at zero. */
    song_gesture_director_init(&director);
    candidate.target_value = 0.02f;
    in.new_project = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.has_decision);
    assert(song_gesture_director_get_pending(&director, out.reservation_token,
                                             &pending));
    assert(pending.target_value == 0.0f);

    /* At Energy level three, the same positive control movement is preferred. */
    project.sections[0].objectives = 0x03u;
    song_gesture_director_init(&director);
    candidate.target_value = 0.98f;
    in.new_project = 1u;
    assert(song_gesture_director_update(&director, &in, &out));
    assert(out.has_decision);
    assert(song_gesture_director_get_pending(&director, out.reservation_token,
                                             &pending));
    assert(pending.target_value == 1.0f);
}

int main(void)
{
    test_affordability_before_scoring();
    test_profile_direction_sets_execution_target();
    test_transport_restart_preserves_section_state();
    test_section_entry_resets_budget_once();
    test_candidate_repeat_spacing();
    test_pending_reservation_obeys_repeat_policy();
    test_blueprint_exit_then_reentry_is_new_entry();
    test_frequency_limit_and_unrestricted_policy();
    test_prepare_defers_section_entry_until_scheduler_cancel();
    test_prepare_defers_section_exit_until_scheduler_cancel();
    return 0;
}