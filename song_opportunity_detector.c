/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9B-1: production opportunity detector; also compiled by host tests. */
#include "song_opportunity_detector.h"
#include "song_phrase.h"

static void detector_clear(song_opportunity_detector_t *d)
{
    unsigned char *p = (unsigned char *)d;
    unsigned n = (unsigned)sizeof *d;
    while (n--)
        *p++ = 0u;
}

void song_opportunity_detector_init(song_opportunity_detector_t *d)
{
    if (d)
        detector_clear(d);
}

static void detector_begin_phrase(song_opportunity_detector_t *d, uint32_t bar)
{
    ++d->phrase_serial;
    if (d->phrase_serial == 0u)
        ++d->phrase_serial;
    d->phrase_start_bar = bar;
}

static void detector_remember_section(song_opportunity_detector_t *d,
                                      const song_section_context_t *s)
{
    if (!s || !s->active) {
        d->section_active = 0u;
        d->section_end_reported = 0u;
        return;
    }
    if (!d->section_active || d->section_index != s->section_index) {
        d->section_active = 1u;
        d->section_index = s->section_index;
        d->section_end_reported = 0u;
    }
}

uint32_t song_opportunity_detector_update(song_opportunity_detector_t *d,
                                          const song_opportunity_input_t *in)
{
    uint32_t events = SONG_OPP_NONE;
    int phrase_changed;

    if (!d || !in)
        return SONG_OPP_NONE;

    if (!in->transport_running) {
        song_opportunity_detector_init(d);
        return SONG_OPP_NONE;
    }

    /* A busy scene transition makes the section context temporarily unsuitable
       for new section opportunities. Keep transport/phrase tracking alive. */
    if (!d->initialized) {
        d->initialized = 1u;
        d->last_bar = in->bar;
        d->phrase_index = (uint8_t)(in->phrase_index >= 0 &&
                                    in->phrase_index < SONG_PHRASE_COUNT ?
                                    in->phrase_index : 0);
        d->phrase_serial = 1u;
        d->phrase_start_bar = in->bar;
        if (!in->scene_busy && in->section && in->section->active) {
            detector_remember_section(d, in->section);
            events |= SONG_OPP_SECTION_ENTERED;
            if (in->section->section_length_bars > 0u &&
                in->section->bars_into_section + 1u == in->section->section_length_bars) {
                d->section_end_reported = 1u;
                events |= SONG_OPP_SECTION_END_APPROACHING;
            }
        }
        return events;
    }

    phrase_changed = (in->phrase_index < 0 || in->phrase_index >= SONG_PHRASE_COUNT) ?
                     (d->phrase_index != 0u) :
                     (d->phrase_index != (uint8_t)in->phrase_index);

    /* A phrase-type edit establishes a new instance immediately. If it is
       observed on the same poll as a bar advance, anchoring at in->bar means
       the new instance has not yet completed a bar. */
    if (phrase_changed)
        detector_begin_phrase(d, in->bar);

    if (in->bar == d->last_bar + 1u) {
        uint8_t length = song_phrase_length((int)d->phrase_index);
        uint32_t bars_in_phrase = in->bar - d->phrase_start_bar;

        events |= SONG_OPP_BAR_BOUNDARY;
        /* Measure completion from this phrase instance's own start, not
           from the transport's global bar-zero grid. A phrase edit observed
           on this same poll starts at in->bar, so it cannot complete here. */
        if (bars_in_phrase >= (uint32_t)length) {
            events |= SONG_OPP_PHRASE_COMPLETED;
            detector_begin_phrase(d, in->bar);
        }
    } else if (in->bar != d->last_bar) {
        events |= SONG_OPP_TRANSPORT_RESYNC;
        /* A jump/reposition starts a fresh context, never a completion. */
        if (!phrase_changed)
            detector_begin_phrase(d, in->bar);
    }

    d->last_bar = in->bar;
    if (in->phrase_index >= 0 && in->phrase_index < SONG_PHRASE_COUNT)
        d->phrase_index = (uint8_t)in->phrase_index;
    else
        d->phrase_index = 0u;

    if (in->scene_busy)
        return events;
    if (!in->section || !in->section->active) {
        detector_remember_section(d, 0);
        return events;
    }

    if (!d->section_active || d->section_index != in->section->section_index ||
        in->section->entered) {
        events |= SONG_OPP_SECTION_ENTERED;
        detector_remember_section(d, in->section);
    }

    if (in->section->section_length_bars > 0u &&
        in->section->bars_into_section + 1u == in->section->section_length_bars &&
        !d->section_end_reported) {
        events |= SONG_OPP_SECTION_END_APPROACHING;
        d->section_end_reported = 1u;
    } else if (in->section->bars_into_section + 1u < in->section->section_length_bars) {
        d->section_end_reported = 0u;
    }

    return events;
}
