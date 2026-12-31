/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "song_event_catalog.h"

int main(void)
{
    const song_event_definition_t *event;
    assert(SONG_EVENT_ID_25 == 25);
    event = song_event_definition(SONG_EVENT_ID_25);
    assert(event != 0);
    assert(event->family == SONG_EVENT_FAMILY_C);
    assert(event->parameter_model == SONG_EVENT_PARAM_SCALAR);
    assert(event->boundary == SONG_EVENT_BOUNDARY_NONE);
    assert(strcmp(event->name, "Sample trigger") == 0);
    assert(song_event_definition(26u) != 0);
    assert(song_event_definition(35u) != 0);
    /* The sparse IDs 51, 53 and 54 must retain their holes so the later
     * catalogue entries remain addressable by stable ID. */
    assert(song_event_definition(51u) == 0);
    assert(song_event_definition(53u) == 0);
    assert(song_event_definition(54u) == 0);
    assert(song_event_definition(55u) != 0);
    assert(song_event_definition(56u) != 0);
    assert(song_event_definition(57u) != 0);
    assert(song_event_definition(58u) != 0);
    event = song_event_definition(SONG_EVENT_ID_59);
    assert(event != 0);
    assert(event->family == SONG_EVENT_FAMILY_F);
    assert(event->parameter_model == SONG_EVENT_PARAM_PAIR);
    assert(event->boundary == SONG_EVENT_BOUNDARY_NONE);
    assert(strcmp(event->name, "Temporary filter") == 0);
    puts("Song Event catalogue sample-trigger and temporary-filter tests passed");
    return 0;
}
