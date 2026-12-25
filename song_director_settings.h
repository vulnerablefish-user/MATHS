/* SPDX-License-Identifier: MPL-2.0 */
/* Per-project Song Gesture Director settings and candidate family map. */
#pragma once
#include <stdint.h>
#include "song_project.h"

/* Candidate IDs are deliberately classified explicitly: family ranges are disjoint.
 * Returns zero for unknown IDs so callers can fail closed. */
static inline uint8_t song_director_candidate_family(uint8_t id)
{
    switch (id) {
    case 1u:     case 2u:     case 3u:     case 4u:     case 5u:     case 6u:     case 7u:     case 8u:     case 9u:     case 10u:     case 11u:     case 12u:     case 13u:     case 14u:     case 15u:     case 16u:     case 17u:     case 18u:     case 19u:     case 20u:     case 21u:     case 22u: return SONG_PROJECT_FAMILY_FX;
    case 23u:     case 24u:     case 25u:     case 26u:     case 27u:     case 28u: return SONG_PROJECT_FAMILY_LFOS;
    case 29u:     case 30u:     case 31u:     case 32u:     case 33u:     case 34u:     case 82u:     case 83u:     case 84u:     case 85u: return SONG_PROJECT_FAMILY_RHYTHM;
    case 35u:     case 36u:     case 37u:     case 38u:     case 39u:     case 40u:     case 41u:     case 42u:     case 43u: return SONG_PROJECT_FAMILY_DRUMS;
    case 44u:     case 45u:     case 46u:     case 47u:     case 48u:     case 49u:     case 50u:     case 51u:     case 52u:     case 53u:     case 86u:     case 87u:     case 88u:     case 89u:     case 90u: return SONG_PROJECT_FAMILY_GENERATORS;
    case 54u:     case 55u:     case 56u:     case 57u:     case 58u:     case 59u:     case 60u:     case 61u:     case 62u:     case 63u:     case 64u:     case 75u:     case 76u:     case 77u: return SONG_PROJECT_FAMILY_VOICE1;
    case 65u:     case 66u:     case 67u:     case 68u:     case 69u:     case 70u:     case 71u:     case 72u:     case 73u:     case 74u:     case 78u:     case 79u:     case 80u:     case 81u: return SONG_PROJECT_FAMILY_VOICE2;
    default: return 0u;
    }
}

static inline int song_director_candidate_muted(const song_project_t *p, uint8_t id)
{
    uint8_t family;
    if (!p) return 1;
    family = song_director_candidate_family(id);
    if (!family) return 1;
    return p->mute_all || ((p->muted_families & family) != 0u);
}
