/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stdio.h>
#include "song_event_catalog.h"

int main(void)
{
    assert(SONG_EVENT_ID_25 == 25);
    assert(song_event_definition(SONG_EVENT_ID_25) == 0);
    assert(song_event_definition(26u) != 0);
    assert(song_event_definition(35u) != 0);
    puts("Retired Song Event 25 test passed");
    return 0;
}
