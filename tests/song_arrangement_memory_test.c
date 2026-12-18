/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9D-B targeted host tests. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "song_arrangement_memory.h"

static song_project_section_t section_make(uint8_t scene, uint8_t role,
                                            uint8_t start, uint8_t length,
                                            uint8_t repeat_ref)
{
    song_project_section_t s;
    memset(&s, 0, sizeof s);
    s.scene = scene;
    s.role = role;
    s.start_bar = start;
    s.length_bars = length;
    s.repeat_ref = repeat_ref;
    return s;
}

static void test_initial_state_and_invalid_inputs(void)
{
    song_arrangement_memory_t m;
    uint32_t last = 0u;
    song_memory_gesture_record_t g;
    song_memory_section_record_t s;
    memset(&m, 0xA5, sizeof m);
    song_memory_init(&m);
    assert(m.initialized);
    assert(m.gesture_count == 0u && m.section_count == 0u);
    assert(!song_memory_record_gesture(&m, 0u, 0u, 0u, 0u, 1u));
    assert(!song_memory_record_gesture(&m, 1u, 0u, 0u, 0u, 0u));
    assert(!song_memory_record_section(&m, 0u, 0, 0u));
    assert(!song_memory_gesture_last_bar(&m, 1u, &last));
    assert(!song_memory_get_gesture(&m, 0u, &g));
    assert(!song_memory_get_section(&m, 0u, &s));
}

static void test_gesture_context_window_and_last_bar(void)
{
    song_arrangement_memory_t m;
    uint32_t last = 0u;
    song_memory_gesture_record_t r;
    song_memory_init(&m);
    assert(song_memory_record_gesture(&m, 7u, 10u, 1u, 2u, 1u));
    assert(song_memory_record_gesture(&m, 7u, 14u, 2u, 2u, 2u));
    assert(song_memory_record_gesture(&m, 8u, 15u, 2u, 3u, 2u));
    assert(song_memory_gesture_count(&m, 7u, 15u, 5u,
                                     SONG_MEMORY_ANY_ROLE, 0u) == 2u);
    assert(song_memory_gesture_count(&m, 7u, 15u, 2u, 2u, 2u) == 1u);
    assert(song_memory_gesture_count(&m, 7u, 15u, 2u, 3u, 0u) == 0u);
    assert(song_memory_gesture_last_bar(&m, 7u, &last));
    assert(last == 14u);
    assert(song_memory_get_gesture(&m, 0u, &r));
    assert(r.absolute_bar == 10u && r.candidate_id == 7u);
}

static void test_structural_repeat_and_scene_history(void)
{
    song_arrangement_memory_t m;
    song_project_section_t a = section_make(0u, 1u, 0u, 4u,
                                             SONG_PROJECT_NO_REPEAT);
    song_project_section_t b = section_make(2u, 2u, 4u, 8u, 0u);
    song_memory_section_record_t r;
    song_memory_init(&m);
    assert(song_memory_record_section(&m, 0u, &a, 100u));
    assert(song_memory_record_section(&m, 1u, &b, 104u));
    assert(song_memory_repeat_count(&m, 0u) == 1u);
    assert(song_memory_scene_count(&m, 0u) == 1u);
    assert(song_memory_scene_count(&m, 2u) == 1u);
    assert(song_memory_get_section(&m, 1u, &r));
    assert(r.absolute_bar == 104u && r.repeat_ref == 0u);
    assert(r.section_index == 1u && r.length_bars == 8u);
}

static void test_ring_rollover_is_chronological(void)
{
    song_arrangement_memory_t m;
    song_memory_gesture_record_t g;
    song_memory_section_record_t section_record;
    song_project_section_t s;
    unsigned i;
    song_memory_init(&m);
    s = section_make(1u, 2u, 0u, 4u, SONG_PROJECT_NO_REPEAT);
    for (i = 0u; i < SONG_MEMORY_GESTURE_CAPACITY + 3u; ++i)
        assert(song_memory_record_gesture(&m, (uint8_t)(i + 1u), i,
                                          0u, 2u, 1u));
    for (i = 0u; i < SONG_MEMORY_SECTION_CAPACITY + 2u; ++i)
        assert(song_memory_record_section(&m, (uint8_t)i, &s, i * 4u));
    assert(m.gesture_count == SONG_MEMORY_GESTURE_CAPACITY);
    assert(m.section_count == SONG_MEMORY_SECTION_CAPACITY);
    assert(song_memory_get_gesture(&m, 0u, &g));
    assert(g.candidate_id == 4u && g.absolute_bar == 3u);
    assert(song_memory_get_gesture(&m, SONG_MEMORY_GESTURE_CAPACITY - 1u, &g));
    assert(g.candidate_id == 11u && g.absolute_bar == 10u);
    assert(song_memory_get_section(&m, 0u, &section_record));
    assert(section_record.section_index == 2u);
    assert(section_record.absolute_bar == 8u);
    assert(song_memory_get_section(&m, SONG_MEMORY_SECTION_CAPACITY - 1u,
                                   &section_record));
    assert(section_record.section_index == 9u);
    assert(section_record.absolute_bar == 36u);
}

static void test_reset_and_read_only_queries(void)
{
    song_arrangement_memory_t m;
    song_project_section_t s = section_make(3u, 4u, 0u, 4u,
                                             SONG_PROJECT_NO_REPEAT);
    uint8_t before_write, before_count;
    song_memory_init(&m);
    assert(song_memory_record_gesture(&m, 9u, 50u, 3u, 4u, 4u));
    assert(song_memory_record_section(&m, 3u, &s, 50u));
    before_write = m.gesture_write;
    before_count = m.gesture_count;
    assert(song_memory_gesture_count(&m, 9u, 50u, 0u,
                                     SONG_MEMORY_ANY_ROLE, 0u) == 1u);
    assert(m.gesture_write == before_write && m.gesture_count == before_count);
    song_memory_reset(&m);
    assert(m.initialized && m.gesture_count == 0u && m.section_count == 0u);
    assert(song_memory_gesture_count(&m, 9u, 50u, 100u,
                                     SONG_MEMORY_ANY_ROLE, 0u) == 0u);
}

int main(void)
{
    test_initial_state_and_invalid_inputs();
    test_gesture_context_window_and_last_bar();
    test_structural_repeat_and_scene_history();
    test_ring_rollover_is_chronological();
    test_reset_and_read_only_queries();
    puts("Song Arrangement Memory 9D-B tests passed");
    return 0;
}
