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
    puts("Song Event 25 sample-trigger catalogue test passed");
    return 0;
}
