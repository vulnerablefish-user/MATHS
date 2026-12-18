/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9E: production orchestration layer; no gesture execution or DSP writes. */
#include "song_gesture_director.h"

static void director_clear(void *memory, unsigned size)
{
    uint8_t *p = (uint8_t *)memory;
    while (size--)
        *p++ = 0u;
}

void song_gesture_director_init(song_gesture_director_t *d)
{
    if (d)
        director_clear(d, (unsigned)sizeof *d);
}

static void director_result_clear(song_gesture_director_result_t *r)
{
    director_clear(r, (unsigned)sizeof *r);
    r->no_action = 1u;
}

static int pending_find(const song_gesture_director_t *d, uint32_t token)
{
    unsigned i;
    if (!d || !token) return -1;
    for (i = 0u; i < SONG_BUDGET_MAX_RESERVATIONS; ++i)
        if (d->pending[i].active && d->pending[i].token == token)
            return (int)i;
    return -1;
}

static int pending_free(const song_gesture_director_t *d)
{
    unsigned i;
    for (i = 0u; i < SONG_BUDGET_MAX_RESERVATIONS; ++i)
        if (!d->pending[i].active) return (int)i;
    return -1;
}

static void pending_clear_all(song_gesture_director_t *d)
{
    director_clear(d->pending, (unsigned)sizeof d->pending);
}

static int candidate_repeat_policy_valid(const song_gesture_candidate_t *c)
{
    return ((c->repeat_window_bars == 0u) == (c->repeat_max_count == 0u));
}

static int candidate_affordable(const song_budget_t *budget,
                                const song_gesture_candidate_t *c)
{
    unsigned k;
    int nonzero = 0;
    for (k = 0u; k < SONG_BUDGET_CLASS_COUNT; ++k) {
        if (c->budget_cost[k])
            nonzero = 1;
        if (c->budget_cost[k] > song_budget_remaining(budget, k))
            return 0;
    }
    return nonzero;
}

static int candidate_repetition_allowed(const song_gesture_director_t *d,
                                        const song_gesture_candidate_t *c,
                                        uint32_t now_bar)
{
    uint32_t last_bar = 0u;
    uint32_t repeat_count;
    int have_last;
    uint32_t last_age = 0u;
    unsigned i;

    if (!candidate_repeat_policy_valid(c))
        return 0;

    /* Committed gestures live in arrangement memory. Pending reservations are
       counted separately until execution starts and commit transfers them. */
    repeat_count = c->repeat_window_bars && c->repeat_max_count ?
        song_memory_gesture_count(&d->memory, c->id, now_bar,
                                  c->repeat_window_bars, SONG_MEMORY_ANY_ROLE,
                                  0u) : 0u;
    have_last = song_memory_gesture_last_bar(&d->memory, c->id, &last_bar);
    if (have_last)
        last_age = (uint32_t)(now_bar - last_bar);

    for (i = 0u; i < SONG_BUDGET_MAX_RESERVATIONS; ++i) {
        const song_gesture_pending_decision_t *pending = &d->pending[i];
        uint32_t age;
        if (!pending->active || pending->candidate_id != c->id)
            continue;
        age = (uint32_t)(now_bar - pending->absolute_bar);
        if (c->repeat_window_bars && c->repeat_max_count &&
            age <= c->repeat_window_bars)
            ++repeat_count;
        if (!have_last || age < last_age) {
            last_bar = pending->absolute_bar;
            last_age = age;
            have_last = 1;
        }
    }

    if (c->repeat_window_bars && c->repeat_max_count &&
        repeat_count >= c->repeat_max_count)
        return 0;
    if (c->repeat_min_spacing_bars && have_last &&
        (uint32_t)(now_bar - last_bar) < c->repeat_min_spacing_bars)
        return 0;
    return 1;
}

int song_gesture_director_update(song_gesture_director_t *d,
                                 const song_gesture_director_input_t *in,
                                 song_gesture_director_result_t *out)
{
    song_section_input_t section_in;
    song_opportunity_input_t opportunity_in;
    song_gesture_evaluator_input_t evaluator_in;
    song_gesture_evaluator_result_t evaluator_out;
    uint8_t eligible[UINT8_MAX];
    uint32_t opportunities;
    unsigned i;
    int genuine_entry = 0;

    if (!out)
        return 0;
    director_result_clear(out);
    if (!d || !in || !in->project)
        return 0;

    if (in->new_project) {
        song_gesture_director_init(d);
        song_section_director_init(&d->section_director);
        song_opportunity_detector_init(&d->opportunity_detector);
        song_gesture_rng_init(&d->gesture_rng, in->project->gesture_stream_seed);
        song_budget_init(&d->budget);
        song_memory_init(&d->memory);
        d->initialized = 1u;
    } else if (!d->initialized) {
        return 0;
    }

    /* A running, valid project needs explicit section ceilings. They are
       supplied by runtime/style configuration, never invented here. */
    if (in->transport_running && !in->section_budget_limits)
        return 0;

    section_in.project = in->project;
    section_in.transport_running = in->transport_running;
    section_in.scene_busy = in->scene_busy;
    section_in.bar = in->blueprint_bar;
    section_in.manual_scene_valid = in->manual_scene_valid;
    section_in.manual_scene = in->manual_scene;

    if (!song_section_director_update(&d->section_director, &section_in,
                                      &out->section)) {
        opportunity_in.transport_running = in->transport_running;
        opportunity_in.scene_busy = in->scene_busy;
        opportunity_in.bar = in->absolute_bar;
        opportunity_in.phrase_index = in->phrase_index;
        opportunity_in.section = &out->section;
        (void)song_opportunity_detector_update(&d->opportunity_detector,
                                               &opportunity_in);
        if (in->transport_running && out->section.exited) {
            d->current_section_valid = 0u;
            pending_clear_all(d);
        }
        return 1;
    }

    /* entered is also pulsed after transport stop/start because the low-level
       Section Director intentionally reinitializes. Compare retained identity
       to distinguish a real Blueprint transition from a transport restart. */
    genuine_entry = !d->current_section_valid ||
                    d->current_section_index != out->section.section_index;
    if (genuine_entry) {
        if (!song_budget_begin_section(&d->budget, out->section.section_index,
                                       in->section_budget_limits))
            return 0;
        /* begin_section invalidates old reservations; discard their metadata too. */
        pending_clear_all(d);
        if (!song_memory_record_section(&d->memory, out->section.section_index,
                                        &in->project->sections[out->section.section_index],
                                        in->absolute_bar))
            return 0;
        d->current_section_valid = 1u;
        d->current_section_index = out->section.section_index;
        out->section_entered = 1u;
    }

    opportunity_in.transport_running = in->transport_running;
    opportunity_in.scene_busy = in->scene_busy;
    opportunity_in.bar = in->absolute_bar;
    opportunity_in.phrase_index = in->phrase_index;
    opportunity_in.section = &out->section;
    opportunities = song_opportunity_detector_update(&d->opportunity_detector,
                                                       &opportunity_in);
    /* The opportunity detector also reinitializes on transport stop. Its first
       post-resume SECTION_ENTERED is synthetic when the section identity agrees. */
    if (!genuine_entry && !out->section_entered)
        opportunities &= (uint32_t)~SONG_OPP_SECTION_ENTERED;
    out->opportunities = opportunities;

    if (!opportunities || in->scene_busy || !in->candidates ||
        !in->candidate_count || in->minimum_score > SONG_GESTURE_MAX_SCORE)
        return 1;

    for (i = 0u; i < in->candidate_count; ++i) {
        const song_gesture_candidate_t *c = &in->candidates[i];
        eligible[i] = (uint8_t)(candidate_affordable(&d->budget, c) &&
                                candidate_repetition_allowed(d, c, in->absolute_bar));
    }

    evaluator_in.section = &out->section;
    evaluator_in.opportunities = opportunities;
    evaluator_in.candidates = in->candidates;
    evaluator_in.candidate_count = in->candidate_count;
    evaluator_in.minimum_score = in->minimum_score;
    evaluator_in.gesture_rng = &d->gesture_rng;
    evaluator_in.candidate_eligible = eligible;
    if (!song_gesture_evaluate(&evaluator_in, &evaluator_out))
        return 0;
    out->evaluated_count = evaluator_out.evaluated_count;
    if (!evaluator_out.has_candidate)
        return 1;

    {
        int slot = pending_free(d);
        song_gesture_pending_decision_t *pending;
        if (slot < 0 || !song_budget_reserve(&d->budget,
                in->candidates[evaluator_out.candidate_index].budget_cost,
                &out->reservation_token))
            return 1;
        pending = &d->pending[(unsigned)slot];
        pending->token = out->reservation_token;
        pending->absolute_bar = in->absolute_bar;
        pending->opportunities = opportunities;
        pending->candidate_id = evaluator_out.candidate_id;
        pending->section_index = out->section.section_index;
        pending->section_role = out->section.role;
        pending->active = 1u;
    }

    out->no_action = 0u;
    out->has_decision = 1u;
    out->candidate_id = evaluator_out.candidate_id;
    out->candidate_index = evaluator_out.candidate_index;
    out->score = evaluator_out.score;
    return 1;
}

int song_gesture_director_commit(song_gesture_director_t *d, uint32_t token)
{
    int slot;
    song_gesture_pending_decision_t pending;
    if (!d || !d->initialized) return 0;
    slot = pending_find(d, token);
    if (slot < 0) return 0;
    pending = d->pending[(unsigned)slot];
    if (!pending.candidate_id || !pending.opportunities) return 0;
    if (!song_budget_commit(&d->budget, token)) return 0;
    director_clear(&d->pending[(unsigned)slot],
                   (unsigned)sizeof d->pending[(unsigned)slot]);
    return song_memory_record_gesture(&d->memory, pending.candidate_id,
                                      pending.absolute_bar, pending.section_index,
                                      pending.section_role, pending.opportunities);
}

int song_gesture_director_cancel(song_gesture_director_t *d, uint32_t token)
{
    int slot;
    if (!d || !d->initialized) return 0;
    slot = pending_find(d, token);
    if (slot < 0 || !song_budget_cancel(&d->budget, token)) return 0;
    director_clear(&d->pending[(unsigned)slot],
                   (unsigned)sizeof d->pending[(unsigned)slot]);
    return 1;
}