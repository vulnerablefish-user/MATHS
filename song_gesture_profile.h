/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 12E-A: static musical profiles for the Song Gesture Director. */
#pragma once
#include <stdint.h>
#include "song_opportunity_detector.h"

#define SONG_GESTURE_PROFILE_OBJECTIVE_COUNT 4u
#define SONG_GESTURE_PROFILE_ROLE_COUNT 8u
#define SONG_GESTURE_PROFILE_PILOT_COUNT 90u

enum {
    SONG_GESTURE_OBJECTIVE_ENERGY = 0u,
    SONG_GESTURE_OBJECTIVE_TENSION = 1u,
    SONG_GESTURE_OBJECTIVE_DENSITY = 2u,
    SONG_GESTURE_OBJECTIVE_MOTION = 3u
};

/* Stable catalogue IDs. These are catalogue identities, not provider indices. */
enum {
    SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF = 1u,
    SONG_GESTURE_PROFILE_ID_REVERB_DAMP = 2u,
    SONG_GESTURE_PROFILE_ID_FILTER_RESONANCE = 3u,
    SONG_GESTURE_PROFILE_ID_DELAY_SEND = 4u,
    SONG_GESTURE_PROFILE_ID_REVERB_SEND = 5u,
    SONG_GESTURE_PROFILE_ID_REVERB_SIZE = 6u,
    SONG_GESTURE_PROFILE_ID_REVERB_MOD = 7u,
    SONG_GESTURE_PROFILE_ID_DELAY_TONE = 10u,
    SONG_GESTURE_PROFILE_ID_REVERB_PREDELAY = 8u,
    SONG_GESTURE_PROFILE_ID_FILTER_MORPH = 9u,
    SONG_GESTURE_PROFILE_ID_FUZZ_MIX = 11u,
    SONG_GESTURE_PROFILE_ID_DELAY_TO_REVERB = 12u,
    SONG_GESTURE_PROFILE_ID_COMPRESSOR_MIX = 13u,
    SONG_GESTURE_PROFILE_ID_FUZZ_SUSTAIN = 14u,
    SONG_GESTURE_PROFILE_ID_FUZZ_TONE = 15u,
    SONG_GESTURE_PROFILE_ID_COMPRESSOR_THRESHOLD = 16u,
    SONG_GESTURE_PROFILE_ID_COMPRESSOR_RATIO = 17u,
    SONG_GESTURE_PROFILE_ID_COMPRESSOR_ATTACK = 18u,
    SONG_GESTURE_PROFILE_ID_COMPRESSOR_RELEASE = 19u,
    SONG_GESTURE_PROFILE_ID_DELAY_TIME = 20u,
    SONG_GESTURE_PROFILE_ID_DELAY_FEEDBACK = 21u,
    SONG_GESTURE_PROFILE_ID_REVERB_DECAY = 22u,
    SONG_GESTURE_PROFILE_ID_COMPRESSOR_PUMP = 23u,
    SONG_GESTURE_PROFILE_ID_LFO1_RATE = 24u,
    SONG_GESTURE_PROFILE_ID_LFO2_RATE = 25u,
    SONG_GESTURE_PROFILE_ID_LFO3_RATE = 26u,
    SONG_GESTURE_PROFILE_ID_LFO4_RATE = 27u,
    SONG_GESTURE_PROFILE_ID_LFO5_RATE = 28u,
    SONG_GESTURE_PROFILE_ID_LFO6_RATE = 29u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_DENSITY = 30u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_SWING = 31u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_FINE = 32u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_THREES = 33u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_TURN = 34u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_GRIP = 35u,
    SONG_GESTURE_PROFILE_ID_DRUM1_DECAY = 36u,
    SONG_GESTURE_PROFILE_ID_DRUM2_SNAP = 37u,
    SONG_GESTURE_PROFILE_ID_DRUM2_BRIGHT = 38u,
    SONG_GESTURE_PROFILE_ID_DRUM2_ODDEVEN = 39u,
    SONG_GESTURE_PROFILE_ID_DRUM3_DECAY = 40u,
    SONG_GESTURE_PROFILE_ID_DRUM3_BRIGHT = 41u,
    SONG_GESTURE_PROFILE_ID_DRUM3_VOICE = 42u,
    SONG_GESTURE_PROFILE_ID_DRUM3_ODDEVEN = 43u,
    SONG_GESTURE_PROFILE_ID_DRUM4_VOICE = 44u,
    SONG_GESTURE_PROFILE_ID_GEN1_A = 45u,
    SONG_GESTURE_PROFILE_ID_GEN1_B = 46u,
    SONG_GESTURE_PROFILE_ID_GEN1_REACH = 47u,
    SONG_GESTURE_PROFILE_ID_GEN1_SPREAD = 49u,
    SONG_GESTURE_PROFILE_ID_GEN1_CONTOUR = 50u,
    SONG_GESTURE_PROFILE_ID_GEN2_A = 51u,
    SONG_GESTURE_PROFILE_ID_GEN2_B = 52u,
    SONG_GESTURE_PROFILE_ID_GEN2_REACH = 53u,
    SONG_GESTURE_PROFILE_ID_GEN2_SPREAD = 54u,
    SONG_GESTURE_PROFILE_ID_VOICE1_CENTER = 55u,
    SONG_GESTURE_PROFILE_ID_VOICE1_BAND = 56u,
    SONG_GESTURE_PROFILE_ID_VOICE1_TILT = 57u,
    SONG_GESTURE_PROFILE_ID_VOICE1_STRIDE = 76u,
    SONG_GESTURE_PROFILE_ID_VOICE1_WAVE = 58u,
    SONG_GESTURE_PROFILE_ID_VOICE1_PHASE = 59u,
    SONG_GESTURE_PROFILE_ID_VOICE1_SPIN = 60u,
    SONG_GESTURE_PROFILE_ID_VOICE1_TONE = 61u,
    SONG_GESTURE_PROFILE_ID_VOICE1_WIDTH = 63u,
    SONG_GESTURE_PROFILE_ID_VOICE1_PLUCK = 64u,
    SONG_GESTURE_PROFILE_ID_GEN1_ENERGY = 48u,
    SONG_GESTURE_PROFILE_ID_VOICE1_BLOOM = 62u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_EVOLVE = 86u,
    SONG_GESTURE_PROFILE_ID_VOICE2_CENTER = 66u,
    SONG_GESTURE_PROFILE_ID_VOICE2_BAND = 67u,
    SONG_GESTURE_PROFILE_ID_VOICE2_TILT = 68u,
    SONG_GESTURE_PROFILE_ID_VOICE2_WAVE = 69u,
    SONG_GESTURE_PROFILE_ID_VOICE2_PHASE = 70u,
    SONG_GESTURE_PROFILE_ID_VOICE2_SPIN = 71u,
    SONG_GESTURE_PROFILE_ID_VOICE2_TONE = 72u,
    SONG_GESTURE_PROFILE_ID_VOICE2_WIDTH = 73u,
    SONG_GESTURE_PROFILE_ID_VOICE2_PLUCK = 74u,
    SONG_GESTURE_PROFILE_ID_VOICE2_BLOOM = 79u,
    SONG_GESTURE_PROFILE_ID_VOICE2_STRIDE = 80u,
    SONG_GESTURE_PROFILE_ID_VOICE2_ODDEVEN = 81u,
    SONG_GESTURE_PROFILE_ID_VOICE1_DEPTH = 65u,
    SONG_GESTURE_PROFILE_ID_VOICE2_DEPTH = 75u,
    SONG_GESTURE_PROFILE_ID_VOICE1_ODDEVEN = 77u,
    SONG_GESTURE_PROFILE_ID_VOICE1_WEIGHT = 78u,
    SONG_GESTURE_PROFILE_ID_VOICE2_WEIGHT = 82u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_FORM = 83u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_MOTION = 84u,
    SONG_GESTURE_PROFILE_ID_RHYTHM_FEEDBACK = 85u,
    SONG_GESTURE_PROFILE_ID_GEN1_RATE = 87u,
    SONG_GESTURE_PROFILE_ID_GEN1_BALANCE = 88u,
    SONG_GESTURE_PROFILE_ID_GEN2_RATE = 89u,
    SONG_GESTURE_PROFILE_ID_GEN2_BALANCE = 90u
};

typedef enum {
    SONG_GESTURE_EFFECT_NONE = 0u,    /* no mapped relationship asserted */
    SONG_GESTURE_EFFECT_NEUTRAL = 1u, /* explicitly not expected to change */
    SONG_GESTURE_EFFECT_INCREASE = 2u,
    SONG_GESTURE_EFFECT_DECREASE = 3u,
    SONG_GESTURE_EFFECT_VARIABLE = 4u /* context-dependent / non-monotonic */
} song_gesture_effect_direction_t;

typedef enum {
    SONG_GESTURE_STRENGTH_NONE = 0u,
    SONG_GESTURE_STRENGTH_SUBTLE = 1u,
    SONG_GESTURE_STRENGTH_MODERATE = 2u,
    SONG_GESTURE_STRENGTH_STRONG = 3u
} song_gesture_effect_strength_t;

typedef struct {
    uint8_t direction; /* effect of moving the gesture control in its positive direction */
    uint8_t strength;  /* qualitative expected effect, not a parameter delta */
} song_gesture_objective_effect_t;

typedef enum {
    SONG_GESTURE_CONTEXT_LOW = 0u,
    SONG_GESTURE_CONTEXT_MEDIUM = 1u,
    SONG_GESTURE_CONTEXT_HIGH = 2u
} song_gesture_context_sensitivity_t;

enum {
    SONG_GESTURE_CHARACTER_GRADUAL       = 1u << 0,
    SONG_GESTURE_CHARACTER_ABRUPT        = 1u << 1,
    SONG_GESTURE_CHARACTER_ACCUMULATIVE  = 1u << 2,
    SONG_GESTURE_CHARACTER_RECEDING      = 1u << 3,
    SONG_GESTURE_CHARACTER_PUNCTUATING   = 1u << 4,
    SONG_GESTURE_CHARACTER_SUSTAINING    = 1u << 5,
    SONG_GESTURE_CHARACTER_TRANSFORMATIVE= 1u << 6,
    SONG_GESTURE_CHARACTER_CYCLICAL      = 1u << 7
};

typedef enum {
    SONG_GESTURE_TRANSITION_UNSET = 0u,
    SONG_GESTURE_TRANSITION_INSTANT = 1u,
    SONG_GESTURE_TRANSITION_GRADUAL = 2u
} song_gesture_transition_t;

typedef enum {
    SONG_GESTURE_DURATION_UNSET = 0u,
    SONG_GESTURE_DURATION_FIXED = 1u,
    SONG_GESTURE_DURATION_PHRASE = 2u,
    SONG_GESTURE_DURATION_SECTION = 3u,
    SONG_GESTURE_DURATION_CONDITION = 4u
} song_gesture_duration_mode_t;

typedef enum {
    SONG_GESTURE_COMPLETION_UNSET = 0u,
    SONG_GESTURE_COMPLETION_HOLD = 1u,
    SONG_GESTURE_COMPLETION_RESTORE = 2u,
    SONG_GESTURE_COMPLETION_SETTLE = 3u
} song_gesture_completion_t;

typedef enum {
    SONG_GESTURE_INTERACTION_UNSET = 0u,
    SONG_GESTURE_INTERACTION_COMPATIBLE = 1u,
    SONG_GESTURE_INTERACTION_EXCLUSIVE = 2u,
    SONG_GESTURE_INTERACTION_DEPENDENT = 3u
} song_gesture_interaction_t;

typedef struct {
    uint8_t id;
    char name[24];
    uint16_t role_mask;          /* provisional; bit N corresponds to Section role N */
    uint32_t start_opportunity_mask; /* broad pilot eligibility, not a final timing policy */
    song_gesture_objective_effect_t effects[SONG_GESTURE_PROFILE_OBJECTIVE_COUNT];
    uint8_t context_sensitivity;
    uint8_t character_mask;
    uint8_t transition;          /* pilot scaffold: INSTANT; revisit per profile */
    uint8_t duration_mode;       /* pilot scaffold: FIXED; revisit per profile */
    uint8_t duration_bars;       /* used only for FIXED duration */
    uint8_t completion;          /* pilot scaffold: RESTORE; revisit per profile */
    uint8_t interaction;         /* pilot scaffold: EXCLUSIVE; revisit per profile */
    uint8_t minimum_spacing_bars;/* zero delegates spacing to existing repeat policy */
    uint8_t prerequisite_profile_id; /* required only by DEPENDENT */
} song_gesture_profile_t;

/* Profiles are immutable firmware knowledge; lookup is on-demand and allocates
 * no catalogue array or runtime storage. Effect direction describes positive
 * movement of the gesture's own control; Stage B will invert monotonic effects
 * when planning a negative movement. */
const song_gesture_profile_t *song_gesture_profile_get(uint8_t id);
unsigned song_gesture_profile_count(void);
const song_gesture_profile_t *song_gesture_profile_at(unsigned index);
int song_gesture_profile_validate(const song_gesture_profile_t *profile);
int song_gesture_profile_catalogue_validate(void);
