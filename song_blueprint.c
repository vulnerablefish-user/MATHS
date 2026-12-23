/* SPDX-License-Identifier: MPL-2.0 */
#include "song_blueprint.h"
#include "song_event_catalog.h"

static int blueprint_events_valid(const song_project_t *p)
{
    unsigned i;
    for (i = 0; i < SONG_PROJECT_MAX_EVENTS; ++i) {
        const song_project_event_t *e = &p->events[i];
        if (e->type == 0u) {
            if (e->flags || e->position || e->duration || e->param_a || e->param_b)
                return 0;
        } else {
            if (!song_event_definition(e->type) || e->position >= 16u ||
                e->duration == 0u ||
                (e->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u)
                return 0;
        }
    }
    return 1;
}

static unsigned blueprint_end(const song_project_t *p)
{
    const song_project_section_t *s = &p->sections[p->section_count - 1u];
    return (unsigned)s->start_bar + s->length_bars;
}

static void blueprint_pages(song_project_t *p)
{
    unsigned bars = blueprint_end(p);
    unsigned pages = (bars + SONG_PROJECT_BARS_PER_PAGE - 1u) /
                     SONG_PROJECT_BARS_PER_PAGE;
    unsigned page;
    p->page_count = (uint8_t)pages;
    for (page = 0; page < pages; ++page) {
        unsigned bar = page * SONG_PROJECT_BARS_PER_PAGE;
        unsigned i = 0u;
        while (i + 1u < p->section_count &&
               bar >= (unsigned)p->sections[i].start_bar + p->sections[i].length_bars)
            ++i;
        p->pages[page].scene = p->sections[i].scene;
        p->pages[page].objectives = p->sections[i].objectives;
        p->pages[page].role = p->sections[i].role;
        p->pages[page].flags = 0u;
    }
    for (; page < SONG_PROJECT_MAX_PAGES; ++page) {
        p->pages[page].scene = 0u;
        p->pages[page].objectives = 0u;
        p->pages[page].role = 0u;
        p->pages[page].flags = 0u;
    }
}

static int blueprint_commit(song_project_t *project, song_project_t *candidate)
{
    if (project->revision == 0xFFFFFFFFu ||
        project->blueprint_revision == 0xFFFFFFFFu) return 0;
    candidate->revision = project->revision + 1u;
    candidate->blueprint_revision = project->blueprint_revision + 1u;
    blueprint_pages(candidate);
    if (!song_blueprint_validate(candidate)) return 0;
    *project = *candidate;
    return 1;
}

int song_blueprint_validate(const song_project_t *p)
{
    unsigned i, end = 0u, bars;
    if (!p || !song_project_validate(p) || p->section_count == 0u ||
        !blueprint_events_valid(p)) return 0;
    for (i = 0; i < p->section_count; ++i) {
        const song_project_section_t *s = &p->sections[i];
        if (s->start_bar != end) return 0;
        end += s->length_bars;
    }
    if (end == 0u || end > SONG_PROJECT_MAX_BARS) return 0;
    bars = (end + SONG_PROJECT_BARS_PER_PAGE - 1u) / SONG_PROJECT_BARS_PER_PAGE;
    if (p->page_count != bars) return 0;
    for (i = 0; i < p->page_count; ++i) {
        unsigned bar = i * SONG_PROJECT_BARS_PER_PAGE, sidx = 0u;
        while (sidx + 1u < p->section_count &&
               bar >= (unsigned)p->sections[sidx].start_bar + p->sections[sidx].length_bars)
            ++sidx;
        if (p->pages[i].scene != p->sections[sidx].scene ||
            p->pages[i].objectives != p->sections[sidx].objectives ||
            p->pages[i].role != p->sections[sidx].role || p->pages[i].flags != 0u)
            return 0;
    }
    return 1;
}

int song_blueprint_set_section(song_project_t *p, uint8_t index,
                               uint8_t scene, uint8_t role, uint8_t objectives,
                               uint8_t flags, uint8_t repeat_ref)
{
    song_project_t c;
    if (!song_blueprint_validate(p) || index >= p->section_count || scene >= 4u ||
        (flags & (uint8_t)~SONG_PROJECT_SECTION_FLAGS_MASK) != 0u ||
        (repeat_ref != SONG_PROJECT_NO_REPEAT &&
         (repeat_ref >= p->section_count || repeat_ref == index))) return 0;
    c = *p;
    c.sections[index].scene = scene;
    c.sections[index].role = role;
    c.sections[index].objectives = objectives;
    c.sections[index].flags = flags;
    c.sections[index].repeat_ref = repeat_ref;
    return blueprint_commit(p, &c);
}

int song_blueprint_set_repeat_count(song_project_t *p, uint8_t index,
                                   uint8_t repeat_count)
{
    song_project_t c;
    if (!song_blueprint_validate(p) || index >= p->section_count) return 0;
    if (p->sections[index].repeat_count == repeat_count) return 1;
    c = *p;
    c.sections[index].repeat_count = repeat_count;
    return blueprint_commit(p, &c);
}

int song_blueprint_resize_section(song_project_t *p, uint8_t index,
                                  uint8_t new_length)
{
    song_project_t c;
    int delta;
    unsigned i, end;
    if (!song_blueprint_validate(p) || index >= p->section_count || new_length == 0u)
        return 0;
    c = *p;
    delta = (int)new_length - (int)c.sections[index].length_bars;
    end = (unsigned)blueprint_end(p) + (delta > 0 ? (unsigned)delta : 0u);
    if ((delta < 0 && (unsigned)(-delta) >= blueprint_end(p)) ||
        end > SONG_PROJECT_MAX_BARS) return 0;
    c.sections[index].length_bars = new_length;
    for (i = (unsigned)index + 1u; i < c.section_count; ++i)
        c.sections[i].start_bar = (uint8_t)((int)c.sections[i].start_bar + delta);
    return blueprint_commit(p, &c);
}

int song_blueprint_split_section(song_project_t *p, uint8_t index,
                                 uint8_t left_length, uint8_t scene,
                                 uint8_t role, uint8_t objectives)
{
    song_project_t c;
    song_project_section_t right;
    unsigned i, old_length;
    if (!song_blueprint_validate(p) || index >= p->section_count ||
        p->section_count >= SONG_PROJECT_MAX_SECTIONS || scene >= 4u ||
        left_length == 0u || left_length >= p->sections[index].length_bars) return 0;
    c = *p;
    old_length = c.sections[index].length_bars;
    right = c.sections[index];
    right.start_bar = (uint8_t)(right.start_bar + left_length);
    right.length_bars = (uint8_t)(old_length - left_length);
    right.scene = scene; right.role = role; right.objectives = objectives;
    right.flags = 0u; right.repeat_ref = SONG_PROJECT_NO_REPEAT; right.repeat_count = 0u;
    c.sections[index].length_bars = left_length;
    for (i = c.section_count; i > (unsigned)index + 1u; --i)
        c.sections[i] = c.sections[i - 1u];
    c.sections[index + 1u] = right;
    ++c.section_count;
    for (i = 0; i < c.section_count; ++i) {
        uint8_t ref = c.sections[i].repeat_ref;
        if (i != (unsigned)index + 1u && ref != SONG_PROJECT_NO_REPEAT &&
            ref > index) c.sections[i].repeat_ref = (uint8_t)(ref + 1u);
    }
    return blueprint_commit(p, &c);
}

int song_blueprint_remove_section(song_project_t *p, uint8_t index)
{
    song_project_t c;
    unsigned i, merge_index;
    uint8_t removed_length;
    if (!song_blueprint_validate(p) || index >= p->section_count || p->section_count <= 1u)
        return 0;
    c = *p;
    removed_length = c.sections[index].length_bars;
    merge_index = index == 0u ? 1u : (unsigned)index - 1u;
    c.sections[merge_index].length_bars =
        (uint8_t)(c.sections[merge_index].length_bars + removed_length);
    for (i = index; i + 1u < c.section_count; ++i) c.sections[i] = c.sections[i + 1u];
    --c.section_count;
    for (i = 0; i < c.section_count; ++i) {
        uint8_t ref = c.sections[i].repeat_ref;
        if (ref == index) c.sections[i].repeat_ref = SONG_PROJECT_NO_REPEAT;
        else if (ref != SONG_PROJECT_NO_REPEAT && ref > index)
            c.sections[i].repeat_ref = (uint8_t)(ref - 1u);
    }
    for (i = 0; i < c.section_count; ++i) {
        if (i == 0u) c.sections[i].start_bar = 0u;
        else c.sections[i].start_bar = (uint8_t)(c.sections[i - 1u].start_bar +
                                                  c.sections[i - 1u].length_bars);
    }
    return blueprint_commit(p, &c);
}
