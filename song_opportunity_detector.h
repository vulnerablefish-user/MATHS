/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9B-1: deterministic structural opportunity detection. */
#pragma once
#include <stdint.h>
#include "song_section_director.h"

enum {
    SONG_OPP_NONE                    = 0u,
    SONG_OPP_SECTION_ENTERED         = 1u << 0,
    SONG_OPP_BAR_BOUNDARY            = 1u << 1,
    SONG_OPP_PHRASE_COMPLETED        = 1u << 2,
    SONG_OPP_SECTION_END_APPROACHING = 1u << 3,
    SONG_OPP_TRANSPORT_RESYNC        = 1u << 4
};

typedef struct {
    uint8_t transport_running;
    uint8_t scene_busy;
    uint32_t bar;                   /* absolute, zero-based DSP transport bar */
    int phrase_index;               /* effective pint(P_RH_PHRASE) value */
    const song_section_context_t *section;
} song_opportunity_input_t;

typedef struct {
    uint8_t initialized;
    uint8_t phrase_index;
    uint8_t section_active;
    uint8_t section_index;
    uint8_t section_end_reported;
    uint32_t last_bar;
    uint32_t phrase_serial;       /* identity of the current phrase instance */
    uint32_t phrase_start_bar;    /* absolute bar where this instance began */
} song_opportunity_detector_t;

void song_opportunity_detector_init(song_opportunity_detector_t *detector);

/* Called at application/control rate. Returns a bitmask of simultaneous
 * opportunities. Discontinuities re-anchor state and never replay missed bars. */
uint32_t song_opportunity_detector_update(song_opportunity_detector_t *detector,
                                          const song_opportunity_input_t *input);
