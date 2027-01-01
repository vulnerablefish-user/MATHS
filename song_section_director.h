/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9A: Blueprint-driven Section Director state machine. */
#pragma once
#include <stdint.h>
#include "song_project.h"

typedef struct {
    uint8_t active;
    uint8_t section_index;
    uint8_t scene;              /* effective scene, including temporary manual override */
    uint8_t blueprint_scene;    /* scene assigned by the authoritative Blueprint */
    uint8_t role;
    uint8_t objectives[4];      /* Energy, Tension, Density, Motion: 0..3 */
    uint8_t section_start_bar;
    uint8_t section_length_bars;
    uint8_t bars_into_section;
    uint8_t manual_scene_override;
    uint8_t entered;            /* one-update pulse */
    uint8_t exited;             /* one-update pulse */
    uint8_t scene_transition_due;
    uint8_t transition_scene;
    uint8_t scene_pretransitioned;
} song_section_context_t;

typedef struct {
    uint8_t active;
    uint8_t current_section;
    uint8_t effective_scene;
    uint8_t blueprint_scene;
    uint8_t manual_scene_override;
    uint8_t last_bar;
    uint8_t pretransition_active;
    uint8_t pretransition_section;
    uint8_t pretransition_scene;
} song_section_director_t;

typedef struct {
    const song_project_t *project;
    uint8_t transport_running;
    uint8_t scene_busy;
    uint8_t bar;                /* zero-based position within the 96-bar Blueprint */
    uint8_t manual_scene_valid; /* pulse when performer recalls a scene */
    uint8_t manual_scene;       /* 0..3 */
} song_section_input_t;

/* Initialise/reset the Director. */
void song_section_director_init(song_section_director_t *director);

/* Update at application/control rate, never from audio-rate code.
 * The output describes the current section. entered/exited are one-call pulses.
 * Manual scene recall is a temporary override, cleared at the next section boundary.
 * Returns 1 when a valid active section context is available, otherwise 0. */
int song_section_director_update(song_section_director_t *director,
                                 const song_section_input_t *input,
                                 song_section_context_t *context);
