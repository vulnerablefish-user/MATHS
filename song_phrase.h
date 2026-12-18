/* SPDX-License-Identifier: MPL-2.0 */
/* Shared phrase-length definition: used by the rhythm engine and Song Director. */
#pragma once
#include <stdint.h>

#define SONG_PHRASE_COUNT 7

static inline uint8_t song_phrase_length(int phrase)
{
    static const uint8_t lengths[SONG_PHRASE_COUNT] = {1u, 2u, 3u, 4u, 4u, 4u, 4u};
    if (phrase < 0 || phrase >= SONG_PHRASE_COUNT)
        return 1u;
    return lengths[phrase];
}
