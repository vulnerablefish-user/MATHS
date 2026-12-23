/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "song_planner.h"
#include "song_blueprint.h"
#include "song_event_catalog.h"

static uint16_t params[4][4];
static int8_t macros[4][1];

static void make_project(song_project_t *p, uint8_t bars)
{
    song_planner_brief_t b;
    unsigned i;
    memset(&b, 0, sizeof(b));
    b.source_slot = 3u; b.source_fingerprint = 0x1234ABCDu;
    b.seed = 0x87654321u; b.length_bars = bars; b.scene_mask = 0x0Fu;
    b.archetype = SONG_PLANNER_ARCHETYPE_TRADITIONAL;
    b.strategy_profile = SONG_PLANNER_PROFILE_GROOVE;
    b.parameter_count = 4u; b.macro_count = 1u;
    for (i = 0; i < 4u; ++i) { b.scene_params[i] = params[i]; b.scene_macros[i] = macros[i]; }
    assert(song_planner_generate(&b, p));
    assert(song_blueprint_validate(p));
}

static void test_edit_and_roundtrip(void)
{
    song_project_t p, decoded;
    song_project_section_t generated[SONG_PROJECT_MAX_SECTIONS];
    uint8_t bytes[SONG_PROJECT_MAX_SIZE], bytes2[SONG_PROJECT_MAX_SIZE];
    size_t written = 0u, written2 = 0u;
    unsigned original_count;
    make_project(&p, 48u);
    memcpy(generated, p.generated_sections, sizeof(generated));
    original_count = p.section_count;
    assert(song_blueprint_set_section(&p, 1u, 2u, 5u, 0x39u, 0u, 0u));
    assert(p.sections[1].scene == 2u && p.sections[1].role == 5u);
    assert(p.revision == 2u && p.blueprint_revision == 2u);
    assert(song_blueprint_split_section(&p, 1u, 2u, 3u, 4u, 0x55u));
    assert(p.section_count == original_count + 1u);
    assert(song_blueprint_validate(&p));
    assert(song_blueprint_resize_section(&p, 0u,
           (uint8_t)(p.sections[0].length_bars + 1u)));
    assert(song_blueprint_validate(&p));
    assert(song_blueprint_remove_section(&p, 1u));
    assert(p.section_count == original_count);
    assert(song_blueprint_validate(&p));
    assert(memcmp(generated, p.generated_sections, sizeof(generated)) == 0);
    assert(song_project_encode(&p, bytes, sizeof(bytes), &written));
    assert(song_project_decode(bytes, written, &decoded));
    assert(song_blueprint_validate(&decoded));
    assert(decoded.sections[1].repeat_count == p.sections[1].repeat_count);
    assert(song_project_encode(&decoded, bytes2, sizeof(bytes2), &written2));
    assert(written == written2 && memcmp(bytes, bytes2, written) == 0);
}

static void test_event48_is_blueprint_scene_assignment(void)
{
    song_project_t p, before;
    song_project_section_t expected;
    const song_event_definition_t *definition;
    uint8_t index = 0u, scene;

    make_project(&p, 48u);
    assert(p.section_count > 0u);
    before = p;
    expected = before.sections[index];
    scene = (uint8_t)((p.sections[index].scene + 1u) % 4u);
    expected.scene = scene;
    assert(song_blueprint_set_section(&p, index, scene,
           p.sections[index].role, p.sections[index].objectives,
           p.sections[index].flags, p.sections[index].repeat_ref));

    /* Only the selected section scene changes; every other field and
     * every other section remains intact. Revisions advance atomically. */
    assert(memcmp(&p.sections[index], &expected, sizeof(expected)) == 0);
    assert(p.revision == before.revision + 1u);
    assert(p.blueprint_revision == before.blueprint_revision + 1u);
    assert(song_blueprint_validate(&p));
    {
        unsigned i;
        for (i = 1u; i < p.section_count; ++i)
            assert(memcmp(&p.sections[i], &before.sections[i],
                          sizeof(p.sections[i])) == 0);
    }

    definition = song_event_definition(48u);
    assert(definition != 0);
    assert(definition->family == SONG_EVENT_FAMILY_G);
    assert(definition->parameter_model == SONG_EVENT_PARAM_STRUCTURAL);
    assert(definition->boundary == SONG_EVENT_BOUNDARY_BLUEPRINT);
    assert(strcmp(definition->name, "Section scene assignment") == 0);
}

static void test_event_record_validation(void)
{
    song_project_t p;
    make_project(&p, 16u);
    p.events[0].type = 1u;
    p.events[0].flags = SONG_PROJECT_EVENT_FLAG_DISABLED;
    p.events[0].position = 0u;
    p.events[0].duration = 16u;
    assert(song_blueprint_validate(&p));
    p.events[0].type = 59u;
    assert(!song_blueprint_validate(&p));
    p.events[0].type = 1u; p.events[0].position = 16u;
    assert(!song_blueprint_validate(&p));
    p.events[0].position = 0u; p.events[0].duration = 0u;
    assert(!song_blueprint_validate(&p));
    p.events[0].duration = 16u; p.events[0].flags = 0x02u;
    assert(!song_blueprint_validate(&p));
}

static void test_rejections_are_atomic(void)
{
    song_project_t p, before;
    make_project(&p, 48u);
    before = p;
    assert(!song_blueprint_split_section(&p, 0u, 0u, 0u, 0u, 0u));
    assert(memcmp(&p, &before, sizeof(p)) == 0);
    assert(!song_blueprint_set_section(&p, 0u, 4u, 0u, 0u, 0u,
                                       SONG_PROJECT_NO_REPEAT));
    assert(memcmp(&p, &before, sizeof(p)) == 0);
    assert(!song_blueprint_remove_section(&p, 255u));
    assert(memcmp(&p, &before, sizeof(p)) == 0);
    assert(!song_blueprint_resize_section(&p, 0u, 0u));
    assert(memcmp(&p, &before, sizeof(p)) == 0);
}

static void test_boundaries_and_repeat_reference_remap(void)
{
    song_project_t p;
    make_project(&p, 48u);
    p.sections[2].repeat_ref = 0u;
    assert(song_blueprint_validate(&p));
    assert(song_blueprint_split_section(&p, 0u, 1u, p.sections[0].scene,
                                        p.sections[0].role, p.sections[0].objectives));
    assert(p.sections[3].repeat_ref == 0u);
    assert(song_blueprint_remove_section(&p, 1u));
    assert(song_blueprint_validate(&p));
    assert((unsigned)p.sections[p.section_count - 1u].start_bar +
           p.sections[p.section_count - 1u].length_bars == 48u);
}

static void test_capacity_and_duration_limits(void)
{
    song_project_t p, before;
    unsigned i, index;
    make_project(&p, 96u);
    while (p.section_count < SONG_PROJECT_MAX_SECTIONS) {
        for (index = 0; index < p.section_count; ++index)
            if (p.sections[index].length_bars > 1u) break;
        assert(index < p.section_count);
        assert(song_blueprint_split_section(&p, (uint8_t)index, 1u,
               p.sections[index].scene, p.sections[index].role,
               p.sections[index].objectives));
    }
    assert(song_blueprint_validate(&p));
    before = p;
    for (i = 0; i < p.section_count; ++i) {
        if (p.sections[i].length_bars > 1u) {
            assert(!song_blueprint_split_section(&p, (uint8_t)i, 1u,
                   p.sections[i].scene, p.sections[i].role, p.sections[i].objectives));
            break;
        }
    }
    assert(memcmp(&p, &before, sizeof(p)) == 0);
    assert(!song_blueprint_resize_section(&p, 0u, 255u));
    assert(memcmp(&p, &before, sizeof(p)) == 0);
}

static void test_repeat_count_storage_and_atomicity(void)
{
    song_project_t p, before, decoded;
    uint8_t bytes[SONG_PROJECT_MAX_SIZE];
    size_t written = 0u;
    make_project(&p, 32u);
    assert(p.sections[1].repeat_count == 0u);
    assert(song_blueprint_set_repeat_count(&p, 1u, 3u));
    assert(p.sections[1].repeat_count == 3u);
    assert(song_blueprint_validate(&p));
    assert(song_project_encode(&p, bytes, sizeof(bytes), &written));
    assert(song_project_decode(bytes, written, &decoded));
    assert(decoded.sections[1].repeat_count == 3u);
    before = p;
    assert(!song_blueprint_set_repeat_count(&p, 255u, 4u));
    assert(memcmp(&p, &before, sizeof(p)) == 0);
}

int main(void)
{
    test_edit_and_roundtrip();
    test_event48_is_blueprint_scene_assignment();
    test_event_record_validation();
    test_rejections_are_atomic();
    test_boundaries_and_repeat_reference_remap();
    test_repeat_count_storage_and_atomicity();
    test_capacity_and_duration_limits();
    puts("Song Blueprint editing tests passed");
    return 0;
}
