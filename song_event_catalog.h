/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 11B: complete Song Mode Event Dictionary metadata.
 * This catalogue defines editor vocabulary and constraints. It does not claim
 * that every entry has a Stage 10 runtime executor. Grouped and structural
 * entries are not flattened into the two-byte event parameter payload. */
#pragma once
#include <stdint.h>

typedef enum {
    SONG_EVENT_FAMILY_A = 0, SONG_EVENT_FAMILY_B, SONG_EVENT_FAMILY_C,
    SONG_EVENT_FAMILY_D, SONG_EVENT_FAMILY_E, SONG_EVENT_FAMILY_F,
    SONG_EVENT_FAMILY_G
} song_event_family_t;

typedef enum {
    SONG_EVENT_PARAM_NONE = 0, SONG_EVENT_PARAM_SCALAR, SONG_EVENT_PARAM_PAIR,
    SONG_EVENT_PARAM_GROUPED, SONG_EVENT_PARAM_LATCH, SONG_EVENT_PARAM_STRUCTURAL
} song_event_param_model_t;

typedef enum {
    SONG_EVENT_BOUNDARY_NONE = 0, SONG_EVENT_BOUNDARY_SECTION,
    SONG_EVENT_BOUNDARY_PHRASE, SONG_EVENT_BOUNDARY_EXPLICIT_RELEASE,
    SONG_EVENT_BOUNDARY_LIVE, SONG_EVENT_BOUNDARY_BLUEPRINT,
    SONG_EVENT_BOUNDARY_PATTERN_CYCLE
} song_event_boundary_t;

typedef struct {
    uint8_t id;                 /* Stable event type; zero is the empty-slot marker. */
    uint8_t family;
    uint8_t parameter_model;
    uint8_t boundary;
    const char *name;
    const char *intent;
} song_event_definition_t;

enum {
    SONG_EVENT_ID_01 = 1, /* Family A: Add / remove point */
    SONG_EVENT_ID_02 = 2, /* Family A: Set point count */
    SONG_EVENT_ID_03 = 3, /* Reserved: retired Build / thin points; never reuse. */
    SONG_EVENT_ID_04 = 4, /* Family A: Change Function */
    SONG_EVENT_ID_05 = 5, /* Family A: Change Motion L1 */
    SONG_EVENT_ID_06 = 6, /* Family A: Change Rate */
    SONG_EVENT_ID_07 = 7, /* Family A: Change Spread */
    SONG_EVENT_ID_08 = 8, /* Family A: Change Energy */
    SONG_EVENT_ID_09 = 9, /* Family A: Change Envelope */
    SONG_EVENT_ID_10 = 10, /* Family A: Melodic activity up/down */
    SONG_EVENT_ID_11 = 11, /* Family A: Enable / reduce / intensify Evolve */
    SONG_EVENT_ID_12 = 12, /* Family B: Pulse character */
    SONG_EVENT_ID_13 = 13, /* Family B: Rhythm motion */
    SONG_EVENT_ID_14 = 14, /* Family B: Drum Voicing (Engine + Assignment) */
    SONG_EVENT_ID_15 = 15, /* Reserved: retired; merged into Event 14. Never reuse. */
    SONG_EVENT_ID_16 = 16, /* Family B: Phrase architecture */
    SONG_EVENT_ID_17 = 17, /* Family B: Pattern fill / ghost */
    SONG_EVENT_ID_18 = 18, /* Family B: Kick foundation */
    SONG_EVENT_ID_19 = 19, /* Family C: Mute / unmute voice */
    SONG_EVENT_ID_20 = 20, /* Family C: Establish groove */
    SONG_EVENT_ID_21 = 21, /* Family C: Open top end */
    SONG_EVENT_ID_22 = 22, /* Family C: Build percussion intensity */
    SONG_EVENT_ID_23 = 23, /* Family C: Break groove */
    SONG_EVENT_ID_24 = 24, /* Family C: Return with impact */
    SONG_EVENT_ID_25 = 25, /* Family C: Trigger project sample. */
    SONG_EVENT_ID_26 = 26, /* Family C: Pattern change */
    SONG_EVENT_ID_27 = 27, /* Family D: Layer presence */
    SONG_EVENT_ID_28 = 28, /* Family D: Layer prominence */
    SONG_EVENT_ID_29 = 29, /* Family D: Layer fade / crossfade */
    SONG_EVENT_ID_30 = 30, /* Family D: Register shift */
    SONG_EVENT_ID_31 = 31, /* Family D: Timbre movement */
    SONG_EVENT_ID_32 = 32, /* Family D: Note distribution */
    SONG_EVENT_ID_33 = 33, /* Family D: Harmonic structure */
    SONG_EVENT_ID_34 = 34, /* Family D: Sparse / Balanced / Full target */
    SONG_EVENT_ID_35 = 35, /* Family E: Activate / bypass route */
    SONG_EVENT_ID_36 = 36, /* Family E: LFO movement */
    SONG_EVENT_ID_37 = 37, /* Family E: Macro movement */
    SONG_EVENT_ID_38 = 38, /* Family E: Slow evolution */
    SONG_EVENT_ID_39 = 39, /* Family E: Rhythmic animation */
    SONG_EVENT_ID_40 = 40, /* Family E: Controlled instability */
    SONG_EVENT_ID_41 = 41, /* Family E: Modulation convergence / breakdown */
    SONG_EVENT_ID_42 = 42, /* Family F: Filter sweep */
    SONG_EVENT_ID_43 = 43, /* Family F: Delay throw */
    SONG_EVENT_ID_44 = 44, /* Family F: Reverb expansion */
    SONG_EVENT_ID_45 = 45, /* Family F: Harmonic distortion */
    SONG_EVENT_ID_46 = 46, /* Family F: Freeze On/Off latch */
    SONG_EVENT_ID_47 = 47, /* Reserved: retired; compressor remains performer-controlled. */
    SONG_EVENT_ID_48 = 48, /* Family G: Scene selection / transition */
    SONG_EVENT_ID_49 = 49, /* Family G: Repeat section */
    SONG_EVENT_ID_50 = 50, /* Family G: Extend / shorten section */
    SONG_EVENT_ID_51 = 51, /* Family G: Advance / hold / resume */
    SONG_EVENT_ID_52 = 52, /* Family G: Build / breakdown / return */
    SONG_EVENT_ID_53 = 53, /* Family G: Reorder / remove section */
    SONG_EVENT_ID_54 = 54, /* Family G: Manual scene adoption / replan */
    SONG_EVENT_ID_55 = 55, /* Family A: Change Reach */
    SONG_EVENT_ID_56 = 56, /* Family A: Change Envelope Rate */
    SONG_EVENT_ID_57 = 57, /* Family A: Change Contour */
    SONG_EVENT_ID_58 = 58, /* Family A: Change Motion L2 */
    SONG_EVENT_ID_59 = 59, /* Family F: Temporary filter type and cutoff */
    SONG_EVENT_CATALOGUE_COUNT = 59
};

extern const song_event_definition_t SONG_EVENT_CATALOGUE[SONG_EVENT_CATALOGUE_COUNT];
const song_event_definition_t *song_event_definition(uint8_t id);
const char *song_event_family_name(uint8_t family);
