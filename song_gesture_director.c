/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9E: production orchestration layer; no gesture execution or DSP writes. */
#include "song_gesture_director.h"

/* Retain only the fields needed after candidate scoring. */
typedef struct {
    uint8_t budget_cost[SONG_BUDGET_CLASS_COUNT];
    song_gesture_target_set_t targets;
    uint8_t action_type;
    uint8_t target_param_id;
    float target_value;
    float target_step;
} song_gesture_candidate_selection_t;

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

static int candidate_targets_conflict(const song_gesture_target_set_t *targets,
                                      const song_gesture_target_set_t *owned)
{
    unsigned i;

    if (!targets || !owned)
        return 0;
    for (i = 0u; i < SONG_GESTURE_TARGET_PARAM_WORDS; ++i)
        if (targets->param[i] & owned->param[i])
            return 1;
    for (i = 0u; i < SONG_GESTURE_TARGET_MOD_ROUTE_WORDS; ++i)
        if (targets->mod_route[i] & owned->mod_route[i])
            return 1;
    if (targets->macro_mask & owned->macro_mask)
        return 1;
    if (targets->layer_mask & owned->layer_mask)
        return 1;
    if ((targets->noise_mask[0] & owned->noise_mask[0]) ||
        (targets->noise_mask[1] & owned->noise_mask[1]))
        return 1;
    if (targets->mod_bypass_mask & owned->mod_bypass_mask)
        return 1;
    if (targets->seq_setting_mask & owned->seq_setting_mask)
        return 1;
    return targets->pulse_seed && owned->pulse_seed;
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

int song_gesture_director_prepare(song_gesture_director_t *d,
                                  const song_gesture_director_input_t *in,
                                  song_gesture_director_prepared_t *p)
{
    song_section_input_t section_in;
    song_opportunity_input_t opportunity_in;

    if (!p)
        return 0;
    director_clear(p, (unsigned)sizeof *p);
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

    /* Preserve legacy behavior: do not advance section/opportunity state
       until the section budget limits are available. */
    if (in->transport_running && !in->section_budget_limits)
        return 0;

    section_in.project = in->project;
    section_in.transport_running = in->transport_running;
    section_in.scene_busy = in->scene_busy;
    section_in.bar = in->blueprint_bar;
    section_in.manual_scene_valid = in->manual_scene_valid;
    section_in.manual_scene = in->manual_scene;

    if (!song_section_director_update(&d->section_director, &section_in,
                                      &p->section)) {
        opportunity_in.transport_running = in->transport_running;
        opportunity_in.scene_busy = in->scene_busy;
        opportunity_in.bar = in->absolute_bar;
        opportunity_in.phrase_index = in->phrase_index;
        opportunity_in.section = &p->section;
        p->opportunities = song_opportunity_detector_update(
            &d->opportunity_detector, &opportunity_in);
        p->section_exit = (uint8_t)(in->transport_running && p->section.exited);
    } else {
        p->section_valid = 1u;
        p->genuine_entry = (uint8_t)(
            !d->current_section_valid ||
            d->current_section_index != p->section.section_index);

        opportunity_in.transport_running = in->transport_running;
        opportunity_in.scene_busy = in->scene_busy;
        opportunity_in.bar = in->absolute_bar;
        opportunity_in.phrase_index = in->phrase_index;
        opportunity_in.section = &p->section;
        p->opportunities = song_opportunity_detector_update(
            &d->opportunity_detector, &opportunity_in);

        /* The first SECTION_ENTERED after transport resume is synthetic when
           retained section identity agrees, not a genuine Blueprint entry. */
        if (!p->genuine_entry)
            p->opportunities &= (uint32_t)~SONG_OPP_SECTION_ENTERED;
    }

    p->phrase_serial = d->opportunity_detector.phrase_serial;
    p->phrase_start_bar = d->opportunity_detector.phrase_start_bar;
    return 1;
}

int song_gesture_director_evaluate(song_gesture_director_t *d,
                                   const song_gesture_director_input_t *in,
                                   const song_gesture_director_prepared_t *p,
                                   song_gesture_director_result_t *out)
{
    song_gesture_evaluator_stream_t evaluator_stream;
    song_gesture_evaluator_result_t evaluator_out;
    song_gesture_candidate_t candidate;
    song_gesture_candidate_selection_t selected_candidate;
    int have_selected = 0;
    unsigned i;

    if (!out)
        return 0;
    director_result_clear(out);
    if (!d || !in || !p || !in->project || !d->initialized)
        return 0;

    out->section = p->section;
    out->opportunities = p->opportunities;

    /* Scheduler cancels any pending token before this transition is applied. */
    if (p->section_exit) {
        d->current_section_valid = 0u;
        pending_clear_all(d);
        return 1;
    }
    if (!p->section_valid)
        return 1;

    if (in->transport_running && !in->section_budget_limits)
        return 0;

    if (p->genuine_entry) {
        if (!song_budget_begin_section(&d->budget, p->section.section_index,
                                       in->section_budget_limits))
            return 0;
        pending_clear_all(d);
        if (!song_memory_record_section(&d->memory, p->section.section_index,
                                        &in->project->sections[p->section.section_index],
                                        in->absolute_bar))
            return 0;
        d->current_section_valid = 1u;
        d->current_section_index = p->section.section_index;
        out->section_entered = 1u;
    }

    if (!p->opportunities || in->scene_busy ||
        (!in->candidate_provider && !in->candidates) ||
        !in->candidate_count || in->minimum_score > SONG_GESTURE_MAX_SCORE)
        return 1;

    if (!song_gesture_evaluator_stream_begin(&evaluator_stream, &out->section,
            p->opportunities, in->minimum_score, &d->gesture_rng))
        return 0;

    /* Build, filter and score one descriptor at a time. No candidate array or
       per-candidate eligibility bitmap is retained on the stack. */
    for (i = 0u; i < in->candidate_count; ++i) {
        int eligible;
        director_clear(&candidate, (unsigned)sizeof candidate);
        if (in->candidate_provider) {
            if (!in->candidate_provider(in->candidate_context,
                                        (uint8_t)i, &candidate))
                continue;
        } else {
            candidate = in->candidates[i];
        }

        eligible = !candidate_targets_conflict(&candidate.targets,
                                                in->player_owned_targets) &&
                   candidate_affordable(&d->budget, &candidate) &&
                   candidate_repetition_allowed(d, &candidate, in->absolute_bar);
        if (!song_gesture_evaluator_stream_consider(&evaluator_stream,
                &candidate, (uint8_t)i, eligible))
            return 0;
        if (evaluator_stream.result.has_candidate &&
            evaluator_stream.result.candidate_index == (uint8_t)i) {
            unsigned budget_class;
            for (budget_class = 0u; budget_class < SONG_BUDGET_CLASS_COUNT;
                 ++budget_class)
                selected_candidate.budget_cost[budget_class] =
                    candidate.budget_cost[budget_class];
            selected_candidate.targets = candidate.targets;
            selected_candidate.action_type = candidate.action_type;
            selected_candidate.target_param_id = candidate.target_param_id;
            selected_candidate.target_value = candidate.target_value;
            selected_candidate.target_step = candidate.target_step;
            have_selected = 1;
        }
    }

    if (!song_gesture_evaluator_stream_finish(&evaluator_stream, &evaluator_out))
        return 0;
    out->evaluated_count = evaluator_out.evaluated_count;
    if (!evaluator_out.has_candidate || !have_selected)
        return 1;

    if (selected_candidate.target_step > 0.0f &&
        evaluator_out.control_direction != SONG_GESTURE_CONTROL_NONE) {
        if (evaluator_out.control_direction == SONG_GESTURE_CONTROL_POSITIVE)
            selected_candidate.target_value += selected_candidate.target_step;
        else
            selected_candidate.target_value -= selected_candidate.target_step;
        if (selected_candidate.target_value < 0.0f)
            selected_candidate.target_value = 0.0f;
        if (selected_candidate.target_value > 1.0f)
            selected_candidate.target_value = 1.0f;
    }

    {
        int slot = pending_free(d);
        song_gesture_pending_decision_t *pending;
        if (slot < 0 || !song_budget_reserve(&d->budget,
                selected_candidate.budget_cost, &out->reservation_token))
            return 1;
        pending = &d->pending[(unsigned)slot];
        pending->token = out->reservation_token;
        pending->absolute_bar = in->absolute_bar;
        pending->opportunities = p->opportunities;
        pending->candidate_id = evaluator_out.candidate_id;
        pending->section_index = out->section.section_index;
        pending->section_role = out->section.role;
        pending->targets = selected_candidate.targets;
        pending->action_type = selected_candidate.action_type;
        pending->target_param_id = selected_candidate.target_param_id;
        pending->target_value = selected_candidate.target_value;
        pending->active = 1u;
    }

    out->no_action = 0u;
    out->has_decision = 1u;
    out->candidate_id = evaluator_out.candidate_id;
    out->candidate_index = evaluator_out.candidate_index;
    out->score = evaluator_out.score;
    return 1;
}

int song_gesture_director_update(song_gesture_director_t *d,
                                 const song_gesture_director_input_t *in,
                                 song_gesture_director_result_t *out)
{
    song_gesture_director_prepared_t prepared;
    if (!out)
        return 0;
    director_result_clear(out);
    if (!song_gesture_director_prepare(d, in, &prepared))
        return 0;
    return song_gesture_director_evaluate(d, in, &prepared, out);
}

int song_gesture_director_commit(song_gesture_director_t *d, uint32_t token)
{
    int slot;
    song_gesture_pending_decision_t pending;
    song_arrangement_memory_t staged_memory;
    if (!d || !d->initialized) return 0;
    slot = pending_find(d, token);
    if (slot < 0) return 0;
    pending = d->pending[(unsigned)slot];
    if (!pending.candidate_id || !pending.opportunities) return 0;

    /* Stage the history update before consuming the budget reservation. The
       memory object is self-contained, so publishing this copy is atomic at
       the Director's transaction boundary. */
    staged_memory = d->memory;
    if (!song_memory_record_gesture(&staged_memory, pending.candidate_id,
                                    pending.absolute_bar, pending.section_index,
                                    pending.section_role, pending.opportunities))
        return 0;

    /* Budget commit validates all classes before mutating any of them. If it
       fails, the live memory and pending decision are both left untouched. */
    if (!song_budget_commit(&d->budget, token)) return 0;

    d->memory = staged_memory;
    director_clear(&d->pending[(unsigned)slot],
                   (unsigned)sizeof d->pending[(unsigned)slot]);
    return 1;
}

/* Inspect retained reservation footprints without changing Director state.
 * The scheduler remains responsible for requesting and acknowledging cancellation. */
int song_gesture_director_get_pending(const song_gesture_director_t *d,
                                      uint32_t token,
                                      song_gesture_pending_decision_t *pending)
{
    int slot;
    if (!pending)
        return 0;
    director_clear(pending, (unsigned)sizeof *pending);
    slot = pending_find(d, token);
    if (slot < 0)
        return 0;
    *pending = d->pending[(unsigned)slot];
    return 1;
}

int song_gesture_director_find_conflicting_pending(
    const song_gesture_director_t *d,
    const song_gesture_target_set_t *player_owned_targets,
    uint32_t *token)
{
    unsigned i;
    if (token)
        *token = 0u;
    if (!d || !d->initialized || !player_owned_targets || !token)
        return 0;
    for (i = 0u; i < SONG_BUDGET_MAX_RESERVATIONS; ++i) {
        const song_gesture_pending_decision_t *pending = &d->pending[i];
        if (pending->active &&
            candidate_targets_conflict(&pending->targets, player_owned_targets)) {
            *token = pending->token;
            return pending->token != 0u;
        }
    }
    return 0;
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