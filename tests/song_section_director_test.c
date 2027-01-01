/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9A host tests. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "song_section_director.h"

static song_project_t project_make(void)
{
    song_project_t p;
    memset(&p, 0, sizeof p);
    maths_sample_config_defaults(&p.sample_config);
    p.source_slot = 2u;
    p.page_count = 8u;
    p.section_count = 3u;
    p.generated_section_count = 3u;
    p.archetype = 3u;
    p.planner_version = 1u;
    p.sections[0].start_bar = 0u;
    p.sections[0].length_bars = 4u;
    p.sections[0].scene = 0u;
    p.sections[0].role = 1u;
    p.sections[0].objectives = 0xE4u;
    p.sections[1].start_bar = 4u;
    p.sections[1].length_bars = 8u;
    p.sections[1].scene = 2u;
    p.sections[1].role = 2u;
    p.sections[1].objectives = 0x39u;
    p.sections[2].start_bar = 12u;
    p.sections[2].length_bars = 4u;
    p.sections[2].scene = 1u;
    p.sections[2].role = 6u;
    p.sections[2].objectives = 0x1Bu;
    memcpy(p.generated_sections, p.sections, sizeof p.sections[0] * 3u);
    {
        unsigned i;
        for (i = 0; i < p.page_count; ++i) {
            unsigned b = i * 4u;
            unsigned si = b < 4u ? 0u : (b < 12u ? 1u : 2u);
            p.pages[i].scene = p.sections[si].scene;
        }
    }
    return p;
}

static song_section_context_t update(song_section_director_t *d,
                                     const song_project_t *p,
                                     unsigned bar, int run, int busy,
                                     int manual_valid, unsigned manual)
{
    song_section_input_t in;
    song_section_context_t out;
    memset(&in, 0, sizeof in);
    in.project = p;
    in.transport_running = (uint8_t)run;
    in.scene_busy = (uint8_t)busy;
    in.bar = (uint8_t)bar;
    in.manual_scene_valid = (uint8_t)manual_valid;
    in.manual_scene = (uint8_t)manual;
    (void)song_section_director_update(d, &in, &out);
    return out;
}

static void test_entry_and_section_context(void)
{
    song_project_t p = project_make();
    song_section_director_t d;
    song_section_context_t c;
    song_section_director_init(&d);
    c = update(&d, &p, 0u, 1, 0, 0, 0u);
    assert(c.active && c.entered && !c.exited);
    assert(c.section_index == 0u && c.scene == 0u && c.role == 1u);
    assert(c.section_start_bar == 0u && c.section_length_bars == 4u);
    assert(c.bars_into_section == 0u);
    assert(c.objectives[0] == 0u && c.objectives[1] == 1u);
    assert(c.objectives[2] == 2u && c.objectives[3] == 3u);
    c = update(&d, &p, 3u, 1, 0, 0, 0u);
    assert(c.active && !c.entered && !c.exited && c.bars_into_section == 3u);
    c = update(&d, &p, 4u, 1, 0, 0, 0u);
    assert(c.active && c.entered && c.exited);
    assert(c.section_index == 1u && c.scene == 2u && c.role == 2u);
}

static void test_manual_scene_is_temporary(void)
{
    song_project_t p = project_make();
    song_section_director_t d;
    song_section_context_t c;
    song_section_director_init(&d);
    c = update(&d, &p, 4u, 1, 0, 0, 0u);
    assert(c.scene == 2u && !c.manual_scene_override);
    c = update(&d, &p, 6u, 1, 0, 1, 3u);
    assert(c.scene == 3u && c.blueprint_scene == 2u);
    assert(c.manual_scene_override);
    c = update(&d, &p, 11u, 1, 0, 0, 0u);
    assert(c.scene == 3u && c.manual_scene_override);
    c = update(&d, &p, 12u, 1, 0, 0, 0u);
    assert(c.scene == 1u && !c.manual_scene_override);
    assert(c.section_index == 2u && c.entered && c.exited);
}

static void test_manual_recall_at_boundary(void)
{
    song_project_t p = project_make();
    song_section_director_t d;
    song_section_context_t c;
    song_section_director_init(&d);
    (void)update(&d, &p, 0u, 1, 0, 0, 0u);
    c = update(&d, &p, 4u, 1, 0, 1, 3u);
    assert(c.section_index == 1u && c.scene == 3u && c.manual_scene_override);
    c = update(&d, &p, 12u, 1, 0, 0, 0u);
    assert(c.scene == 1u && !c.manual_scene_override);
}

static void test_scene_busy_and_transport_stop(void)
{
    song_project_t p = project_make();
    song_section_director_t d;
    song_section_context_t c;
    song_section_director_init(&d);
    c = update(&d, &p, 0u, 1, 1, 0, 0u);
    assert(!c.active && !c.entered);
    c = update(&d, &p, 0u, 1, 0, 0, 0u);
    assert(c.entered);
    c = update(&d, &p, 4u, 1, 1, 0, 0u);
    assert(c.section_index == 0u && !c.entered);
    c = update(&d, &p, 4u, 1, 0, 0, 0u);
    assert(c.section_index == 1u && c.entered && c.exited);
    c = update(&d, &p, 4u, 0, 0, 0, 0u);
    assert(!c.active && c.exited);
    c = update(&d, &p, 5u, 1, 0, 0, 0u);
    assert(c.active && c.entered && !c.exited);
}

static void test_end_of_blueprint_exits_and_reenters_cleanly(void)
{
    song_project_t p = project_make();
    song_section_director_t d;
    song_section_context_t c;

    song_section_director_init(&d);
    c = update(&d, &p, 15u, 1, 0, 0, 0u);
    assert(c.active && c.section_index == 2u && c.bars_into_section == 3u);

    /* Bar 16 is immediately beyond this 16-bar Blueprint. */
    c = update(&d, &p, 16u, 1, 0, 0, 0u);
    assert(!c.active && !c.entered && c.exited);
    assert(!d.active);

    /* Returning to a valid position starts a fresh section context. */
    c = update(&d, &p, 0u, 1, 0, 0, 0u);
    assert(c.active && c.entered && !c.exited);
    assert(c.section_index == 0u);
}

static void test_invalid_blueprint_fails_closed(void)
{
    song_project_t p = project_make();
    song_section_director_t d;
    song_section_context_t c;
    song_section_director_init(&d);
    p.sections[1].start_bar = 5u; /* gap */
    c = update(&d, &p, 0u, 1, 0, 0, 0u);
    assert(!c.active);
    p = project_make();
    p.sections[0].scene = 4u;
    c = update(&d, &p, 0u, 1, 0, 0, 0u);
    assert(!c.active);
}


static void project_sync_sections(song_project_t *p)
{
    unsigned i;
    for (i = 0u; i < p->section_count; ++i)
        p->generated_sections[i] = p->sections[i];
    p->generated_section_count = p->section_count;

    for (i = 0u; i < p->page_count; ++i) {
        unsigned bar = i * SONG_PROJECT_BARS_PER_PAGE;
        unsigned section = 0u;
        while (section + 1u < p->section_count &&
               bar >= (unsigned)p->sections[section].start_bar +
                      p->sections[section].length_bars)
            ++section;
        p->pages[i].scene = p->sections[section].scene;
        p->pages[i].objectives = p->sections[section].objectives;
        p->pages[i].role = p->sections[section].role;
        p->pages[i].flags = 0u;
    }
}

static void test_page_aligned_scene_pretransition(void)
{
    song_project_t p = project_make();
    song_section_director_t d;
    song_section_context_t c;
    song_section_director_init(&d);
    c = update(&d, &p, 0u, 1, 0, 0, 0u);
    assert(c.entered && !c.scene_transition_due);
    c = update(&d, &p, 3u, 1, 0, 0, 0u);
    assert(c.scene_transition_due && c.transition_scene == 2u);
    c = update(&d, &p, 3u, 1, 0, 0, 0u);
    assert(!c.scene_transition_due);
    c = update(&d, &p, 4u, 1, 0, 0, 0u);
    assert(c.entered && c.scene_pretransitioned && c.scene == 2u);

    /* A scene-changing section at bar 10 is not page-aligned. */
    p = project_make();
    p.sections[0].length_bars = 2u;
    p.sections[1].start_bar = 2u;
    p.sections[1].length_bars = 8u;
    p.sections[2].start_bar = 10u;
    p.sections[2].length_bars = 6u;
    project_sync_sections(&p);
    song_section_director_init(&d);
    c = update(&d, &p, 0u, 1, 0, 0, 0u);
    c = update(&d, &p, 1u, 1, 0, 0, 0u);
    assert(!c.scene_transition_due);
    c = update(&d, &p, 9u, 1, 0, 0, 0u);
    assert(!c.scene_transition_due);
    c = update(&d, &p, 10u, 1, 0, 0, 0u);
    assert(c.entered && !c.scene_pretransitioned && c.scene == 1u);
}

int main(void)
{
    test_entry_and_section_context();
    test_manual_scene_is_temporary();
    test_manual_recall_at_boundary();
    test_scene_busy_and_transport_stop();
    test_end_of_blueprint_exits_and_reenters_cleanly();
    test_invalid_blueprint_fails_closed();
    test_page_aligned_scene_pretransition();
    puts("Song Section Director 9A tests passed");
    return 0;
}
