/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9B-1 host tests. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "song_opportunity_detector.h"

static song_section_context_t section_make(unsigned index, unsigned start,
                                           unsigned length, unsigned into)
{
    song_section_context_t s;
    memset(&s, 0, sizeof s);
    s.active = 1u;
    s.section_index = (uint8_t)index;
    s.section_start_bar = (uint8_t)start;
    s.section_length_bars = (uint8_t)length;
    s.bars_into_section = (uint8_t)into;
    return s;
}

static uint32_t update(song_opportunity_detector_t *d, uint32_t bar,
                       int phrase, const song_section_context_t *section,
                       int running, int busy)
{
    song_opportunity_input_t in;
    memset(&in, 0, sizeof in);
    in.transport_running = (uint8_t)running;
    in.scene_busy = (uint8_t)busy;
    in.bar = bar;
    in.phrase_index = phrase;
    in.section = section;
    return song_opportunity_detector_update(d, &in);
}

static void test_phrase_lengths_and_instance_grid(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(0u, 0u, 12u, 0u);
    song_opportunity_detector_init(&d);
    (void)update(&d, 0u, 1, &s, 1, 0); /* two-bar phrase */
    assert(update(&d, 1u, 1, &s, 1, 0) & SONG_OPP_BAR_BOUNDARY);
    assert(update(&d, 2u, 1, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED);
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 2u);

    song_opportunity_detector_init(&d);
    (void)update(&d, 0u, 2, &s, 1, 0); /* three-bar phrase */
    assert(!(update(&d, 1u, 2, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED));
    assert(!(update(&d, 2u, 2, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED));
    assert(update(&d, 3u, 2, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED);

    song_opportunity_detector_init(&d);
    (void)update(&d, 3u, 3, &s, 1, 0); /* four-bar phrase instance starts at bar 3 */
    assert(!(update(&d, 4u, 3, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED));
    assert(d.phrase_serial == 1u && d.phrase_start_bar == 3u);
    assert(!(update(&d, 5u, 3, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED));
    assert(!(update(&d, 6u, 3, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED));
    assert(update(&d, 7u, 3, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED);
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 7u);
}

static void test_phrase_completion_is_relative_to_instance_start(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(0u, 0u, 12u, 0u);
    song_opportunity_detector_init(&d);

    /* A two-bar phrase begins off the global bar-zero grid at bar five. */
    (void)update(&d, 5u, 1, &s, 1, 0);
    assert(d.phrase_serial == 1u && d.phrase_start_bar == 5u);
    assert(update(&d, 6u, 1, &s, 1, 0) & SONG_OPP_BAR_BOUNDARY);
    assert(update(&d, 7u, 1, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED);
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 7u);
}

static void test_phrase_edit_does_not_suppress_following_bar(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(0u, 0u, 12u, 0u);
    song_opportunity_detector_init(&d);

    /* Change from a two-bar phrase to a one-bar phrase between bar edges. */
    (void)update(&d, 5u, 1, &s, 1, 0);
    (void)update(&d, 5u, 0, &s, 1, 0);
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 5u);
    assert(update(&d, 6u, 0, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED);
    assert(d.phrase_serial == 3u && d.phrase_start_bar == 6u);
}

static void test_phrase_edit_on_bar_boundary_starts_fresh_instance(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(0u, 0u, 12u, 0u);
    song_opportunity_detector_init(&d);

    (void)update(&d, 5u, 0, &s, 1, 0);
    /* Phrase changes on the same poll that observes the next bar. */
    assert(!(update(&d, 6u, 1, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED));
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 6u);
    assert(!(update(&d, 7u, 1, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED));
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 6u);
    assert(update(&d, 8u, 1, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED);
    assert(d.phrase_serial == 3u && d.phrase_start_bar == 8u);
}

static void test_one_bar_phrase_completes_each_bar(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(0u, 0u, 8u, 0u);
    song_opportunity_detector_init(&d);
    (void)update(&d, 0u, 0, &s, 1, 0);
    assert(update(&d, 1u, 0, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED);
    assert(update(&d, 2u, 0, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED);
}

static void test_phrase_change_does_not_fake_completion(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(0u, 0u, 8u, 0u);
    song_opportunity_detector_init(&d);
    (void)update(&d, 0u, 1, &s, 1, 0);
    assert(!(update(&d, 2u, 2, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED));
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 2u);
    assert(update(&d, 3u, 2, &s, 1, 0) & SONG_OPP_BAR_BOUNDARY);
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 2u);
}

static void test_phrase_change_starts_new_instance_immediately(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(0u, 0u, 8u, 0u);
    song_opportunity_detector_init(&d);
    (void)update(&d, 5u, 1, &s, 1, 0);
    assert(d.phrase_serial == 1u && d.phrase_start_bar == 5u);
    (void)update(&d, 5u, 2, &s, 1, 0);
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 5u);
    assert(!(update(&d, 6u, 2, &s, 1, 0) & SONG_OPP_PHRASE_COMPLETED));
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 5u);
}

static void test_discontinuity_resynchronises(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(0u, 0u, 8u, 0u);
    uint32_t e;
    song_opportunity_detector_init(&d);
    (void)update(&d, 10u, 1, &s, 1, 0);
    e = update(&d, 13u, 1, &s, 1, 0);
    assert(e & SONG_OPP_TRANSPORT_RESYNC);
    assert(!(e & SONG_OPP_BAR_BOUNDARY));
    assert(!(e & SONG_OPP_PHRASE_COMPLETED));
    assert(d.phrase_serial == 2u && d.phrase_start_bar == 13u);
    e = update(&d, 14u, 1, &s, 1, 0);
    assert(e & SONG_OPP_BAR_BOUNDARY);
}

static void test_section_entry_and_final_bar_once(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(1u, 4u, 4u, 0u);
    uint32_t e;
    song_opportunity_detector_init(&d);
    s.entered = 1u;
    e = update(&d, 4u, 0, &s, 1, 0);
    assert(e & SONG_OPP_SECTION_ENTERED);
    s.entered = 0u;
    s.bars_into_section = 2u;
    (void)update(&d, 6u, 0, &s, 1, 0);
    s.bars_into_section = 3u;
    e = update(&d, 7u, 0, &s, 1, 0);
    assert(e & SONG_OPP_SECTION_END_APPROACHING);
    e = update(&d, 7u, 0, &s, 1, 0);
    assert(!(e & SONG_OPP_SECTION_END_APPROACHING));
}

static void test_busy_stop_and_reentry(void)
{
    song_opportunity_detector_t d;
    song_section_context_t s = section_make(0u, 0u, 4u, 0u);
    uint32_t e;
    song_opportunity_detector_init(&d);
    (void)update(&d, 0u, 0, &s, 1, 1);
    e = update(&d, 1u, 0, &s, 1, 1);
    assert(!(e & SONG_OPP_SECTION_ENTERED));
    (void)update(&d, 1u, 0, &s, 0, 0);
    e = update(&d, 1u, 0, &s, 1, 0);
    assert(e & SONG_OPP_SECTION_ENTERED);
}

int main(void)
{
    test_phrase_lengths_and_instance_grid();
    test_phrase_completion_is_relative_to_instance_start();
    test_phrase_edit_does_not_suppress_following_bar();
    test_phrase_edit_on_bar_boundary_starts_fresh_instance();
    test_one_bar_phrase_completes_each_bar();
    test_phrase_change_does_not_fake_completion();
    test_phrase_change_starts_new_instance_immediately();
    test_discontinuity_resynchronises();
    test_section_entry_and_final_bar_once();
    test_busy_stop_and_reentry();
    puts("Song Opportunity Detector 9B-1 tests passed");
    return 0;
}
