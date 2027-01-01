/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9A: Blueprint-driven Section Director state machine. */
#include "song_section_director.h"

/* Freestanding firmware build: do not depend on the C library. */
static void song_section_clear(void *ptr, unsigned count)
{
    uint8_t *p = (uint8_t *)ptr;
    while (count--)
        *p++ = 0u;
}

static int project_blueprint_valid(const song_project_t *p)
{
    unsigned i, expected = 0u;
    if (!p || !song_project_validate(p) || p->section_count == 0u)
        return 0;
    for (i = 0; i < p->section_count; ++i) {
        const song_project_section_t *s = &p->sections[i];
        if (s->start_bar != expected || s->length_bars == 0u)
            return 0;
        expected += s->length_bars;
        if (expected > SONG_PROJECT_MAX_BARS)
            return 0;
    }
    return expected >= 1u && expected <= SONG_PROJECT_MAX_BARS;
}

static int find_section(const song_project_t *p, uint8_t bar)
{
    unsigned i;
    for (i = 0; i < p->section_count; ++i) {
        unsigned end = (unsigned)p->sections[i].start_bar +
                       (unsigned)p->sections[i].length_bars;
        if ((unsigned)bar >= p->sections[i].start_bar && (unsigned)bar < end)
            return (int)i;
    }
    return -1;
}

static void unpack_objectives(uint8_t packed, uint8_t out[4])
{
    unsigned i;
    for (i = 0; i < 4u; ++i)
        out[i] = (uint8_t)((packed >> (i * 2u)) & 0x03u);
}

void song_section_director_init(song_section_director_t *d)
{
    if (d) song_section_clear(d, (unsigned)sizeof *d);
}

int song_section_director_update(song_section_director_t *d,
                                 const song_section_input_t *in,
                                 song_section_context_t *ctx)
{
    int section;
    const song_project_section_t *s;
    uint8_t entered = 0u, exited = 0u;

    if (!d || !in || !ctx)
        return 0;

    song_section_clear(ctx, (unsigned)sizeof *ctx);

    if (!in->transport_running || !project_blueprint_valid(in->project) ||
        in->bar >= SONG_PROJECT_MAX_BARS) {
        if (d->active)
            exited = 1u;
        song_section_director_init(d);
        ctx->exited = exited;
        return 0;
    }

    /* Do not establish a new section context while an unrelated scene morph
       is already in flight. Once active, hold the current context until it ends. */
    if (in->scene_busy && !d->active)
        return 0;
    if (d->active && d->current_section >= in->project->section_count) {
        song_section_director_init(d);
    }

    /* A scene morph is owned by the application. Do not advance section state
       while it is in flight; the next control-rate update catches the position. */
    if (in->scene_busy && d->active) {
        const song_project_section_t *current =
            &in->project->sections[d->current_section];
        ctx->active = 1u;
        ctx->section_index = d->current_section;
        ctx->scene = d->effective_scene;
        ctx->blueprint_scene = current->scene;
        ctx->role = current->role;
        ctx->section_start_bar = current->start_bar;
        ctx->section_length_bars = current->length_bars;
        ctx->bars_into_section = (in->bar >= current->start_bar) ?
            (uint8_t)(in->bar - current->start_bar) : 0u;
        ctx->manual_scene_override = d->manual_scene_override;
        unpack_objectives(current->objectives, ctx->objectives);
        if (in->manual_scene_valid && in->manual_scene < 4u) {
            d->effective_scene = in->manual_scene;
            d->manual_scene_override = 1u;
            d->pretransition_active = 0u;
            ctx->scene = in->manual_scene;
            ctx->manual_scene_override = 1u;
        }
        ctx->entered = 0u;
        return 1;
    }

    section = find_section(in->project, in->bar);
    if (section < 0) {
        /* The Blueprint has ended. Close the active context exactly once. */
        exited = d->active ? 1u : 0u;
        song_section_director_init(d);
        ctx->exited = exited;
        return 0;
    }

    if (!d->active || d->current_section != (uint8_t)section) {
        exited = d->active ? 1u : 0u;
        entered = 1u;
        d->active = 1u;
        d->current_section = (uint8_t)section;
        d->blueprint_scene = in->project->sections[section].scene;
        d->effective_scene = d->blueprint_scene;
        d->manual_scene_override = 0u;
        if (d->pretransition_active &&
            d->pretransition_section == (uint8_t)section &&
            d->pretransition_scene == in->project->sections[section].scene) {
            ctx->scene_pretransitioned = 1u;
            d->pretransition_active = 0u;
        } else if (d->pretransition_active) {
            d->pretransition_active = 0u;
        }
    }

    /* Manual recall wins for the current section, including a recall on the
       same update as a section boundary. The Blueprint resumes at the next one. */
    if (in->manual_scene_valid && in->manual_scene < 4u) {
        d->effective_scene = in->manual_scene;
        d->manual_scene_override = 1u;
        d->pretransition_active = 0u;
    }

    d->last_bar = in->bar;
    s = &in->project->sections[section];
    ctx->active = 1u;
    ctx->section_index = (uint8_t)section;
    ctx->scene = d->effective_scene;
    ctx->blueprint_scene = s->scene;
    ctx->role = s->role;
    ctx->section_start_bar = s->start_bar;
    ctx->section_length_bars = s->length_bars;
    ctx->bars_into_section = (uint8_t)(in->bar - s->start_bar);
    ctx->manual_scene_override = d->manual_scene_override;
    ctx->entered = entered;
    ctx->exited = exited;
    unpack_objectives(s->objectives, ctx->objectives);
    /* Start a scene morph on the final bar before a page-aligned boundary. */
    if (section + 1 < (int)in->project->section_count) {
        const song_project_section_t *next = &in->project->sections[section + 1];
        unsigned boundary = (unsigned)s->start_bar + s->length_bars;
        if (!d->pretransition_active &&
            boundary < SONG_PROJECT_MAX_BARS &&
            (boundary % SONG_PROJECT_BARS_PER_PAGE) == 0u &&
            (unsigned)in->bar + 1u == boundary &&
            next->scene != d->effective_scene &&
            !d->manual_scene_override) {
            d->pretransition_active = 1u;
            d->pretransition_section = (uint8_t)(section + 1);
            d->pretransition_scene = next->scene;
            ctx->scene_transition_due = 1u;
            ctx->transition_scene = next->scene;
        }
    }
    return 1;
}
