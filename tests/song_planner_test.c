/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "song_planner.h"

static uint16_t params[4][8];
static int8_t macros[4][2];

static void init_brief(song_planner_brief_t *b)
{
    unsigned s, i;
    memset(b, 0, sizeof(*b));
    b->source_slot = 7u;
    b->source_fingerprint = 0x12345678u;
    b->seed = 0xCAFEBABEu;
    b->length_bars = 48u;
    b->scene_mask = 0x0Fu;
    b->archetype = SONG_PLANNER_ARCHETYPE_AUTO;
    b->strategy_profile = SONG_PLANNER_PROFILE_GROOVE;
    b->objectives = 0xA5u;
    b->parameter_count = 8u;
    b->macro_count = 2u;
    for (s = 0; s < 4u; ++s) {
        b->scene_params[s] = params[s];
        b->scene_macros[s] = macros[s];
        for (i = 0; i < 8u; ++i) params[s][i] = (uint16_t)(s * 9000u + i * 137u);
        macros[s][0] = (int8_t)(s * 20u - 30);
        macros[s][1] = (int8_t)(30 - (int)s * 15);
    }
}

static void test_determinism_and_validity(void)
{
    song_planner_brief_t b;
    song_project_t a, c;
    uint8_t wa[SONG_PROJECT_MAX_SIZE], wc[SONG_PROJECT_MAX_SIZE];
    size_t na = 0u, nc = 0u;
    unsigned i;
    init_brief(&b);
    memset(&a, 0xA5, sizeof(a));
    memset(&c, 0x5A, sizeof(c));
    assert(song_planner_generate(&b, &a));
    assert(song_planner_generate(&b, &c));
    assert(song_project_validate(&a));
    assert(a.page_count == 12u);
    assert(a.section_count >= 3u && a.section_count <= 24u);
    assert(a.generated_section_count == a.section_count);
    assert(a.planner_version == SONG_PLANNER_VERSION);
    assert(a.generation_stream_seed != a.structural_stream_seed);
    assert(a.gesture_stream_seed != a.structural_stream_seed);
    assert(memcmp(a.sections, a.generated_sections,
                  a.section_count * sizeof(a.sections[0])) == 0);
    assert(song_project_encode(&a, wa, sizeof(wa), &na));
    assert(song_project_encode(&c, wc, sizeof(wc), &nc));
    assert(na == nc && memcmp(wa, wc, na) == 0);
    for (i = 0; i < a.page_count * SONG_PROJECT_EVENTS_PER_PAGE; ++i)
        assert(a.events[i].type == 0u && a.events[i].flags == 0u &&
               a.events[i].position == 0u && a.events[i].duration == 0u &&
               a.events[i].param_a == 0u && a.events[i].param_b == 0u);
    for (i = 0; i < a.section_count; ++i) {
        assert(a.sections[i].start_bar < 48u);
        assert(a.sections[i].scene < 4u);
        if (i) {
            unsigned boundary = a.sections[i].start_bar;
            assert(boundary == (unsigned)a.sections[i - 1u].start_bar +
                               a.sections[i - 1u].length_bars);
            if (a.sections[i].scene != a.sections[i - 1u].scene)
                assert((boundary % SONG_PROJECT_BARS_PER_PAGE) == 0u);
        }
        if (a.sections[i].start_bar + a.sections[i].length_bars < b.length_bars)
            assert((a.sections[i].length_bars % 2u) == 0u);
        assert((a.sections[i].start_bar / 16u) ==
               ((a.sections[i].start_bar + a.sections[i].length_bars - 1u) / 16u));
        if (a.sections[i].length_bars <= 4u)
            assert(a.sections[i].role == SONG_PLANNER_ROLE_INTRO ||
                   a.sections[i].role == SONG_PLANNER_ROLE_BUILD ||
                   a.sections[i].role == SONG_PLANNER_ROLE_BREAKDOWN ||
                   a.sections[i].role == SONG_PLANNER_ROLE_RESOLUTION ||
                   a.sections[i].role == SONG_PLANNER_ROLE_OUTRO);
    }
    assert((unsigned)a.sections[a.section_count - 1u].start_bar +
           a.sections[a.section_count - 1u].length_bars == 48u);
}

static void test_all_archetypes_and_duration_edges(void)
{
    song_planner_brief_t b;
    song_project_t p;
    unsigned archetype;
    init_brief(&b);
    for (archetype = 0; archetype <= SONG_PROJECT_ARCHETYPE_MAX; ++archetype) {
        b.archetype = (uint8_t)archetype;
        b.length_bars = 1u;
        assert(song_planner_generate(&b, &p));
        assert(song_project_validate(&p));
        assert(p.archetype == archetype);
        assert(p.page_count == 1u && p.section_count == 1u);
        assert(p.sections[0].start_bar == 0u && p.sections[0].length_bars == 1u);
        b.length_bars = 96u;
        assert(song_planner_generate(&b, &p));
        assert(song_project_validate(&p));
        assert(p.page_count == 24u);
        assert((unsigned)p.sections[p.section_count - 1u].start_bar +
               p.sections[p.section_count - 1u].length_bars == 96u);
    }
}

static void test_sparse_scene_mask_and_failure_atomicity(void)
{
    song_planner_brief_t b;
    song_project_t p, before;
    init_brief(&b);
    b.scene_mask = 0x08u;
    b.scene_params[3] = params[3];
    b.scene_macros[3] = macros[3];
    assert(song_planner_generate(&b, &p));
    assert(song_project_validate(&p));
    {
        unsigned i;
        for (i = 0; i < p.section_count; ++i) assert(p.sections[i].scene == 3u);
    }
    memset(&p, 0x3C, sizeof(p));
    before = p;
    b.length_bars = 0u;
    assert(!song_planner_generate(&b, &p));
    assert(memcmp(&p, &before, sizeof(p)) == 0);
}

int main(void)
{
    test_determinism_and_validity();
    test_all_archetypes_and_duration_edges();
    test_sparse_scene_mask_and_failure_atomicity();
    puts("Song Planner tests passed");
    return 0;
}
