/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 12E-A: compact, immutable pilot gesture catalogue. */
#include "song_gesture_profile.h"

#define SONG_GESTURE_PILOT_ROLES 0x00FFu
#define SONG_GESTURE_PILOT_OPPORTUNITIES \
    (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | \
     SONG_OPP_PHRASE_COMPLETED | SONG_OPP_SECTION_END_APPROACHING)
#define EFFECT(direction_value, strength_value) \
    { (direction_value), (strength_value) }
#define NO_EFFECT EFFECT(SONG_GESTURE_EFFECT_NONE, SONG_GESTURE_STRENGTH_NONE)
#define NEUTRAL_EFFECT EFFECT(SONG_GESTURE_EFFECT_NEUTRAL, SONG_GESTURE_STRENGTH_NONE)

/* Stage 12E-C pilot scaffold only. Revisit each profile after hardware testing. */
#define PILOT_LIFECYCLE \
    SONG_GESTURE_TRANSITION_INSTANT, SONG_GESTURE_DURATION_FIXED, 4u, \
    SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_EXCLUSIVE, 0u, 0u

/* Objective order matches song_section_context_t: Energy, Tension, Density, Motion.
 * Role/opportunity masks are intentionally permissive for the first pilot. */
static const song_gesture_profile_t song_gesture_pilot_profiles[] = {
    {
        SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF, "Filter Cutoff",
        SONG_GESTURE_PILOT_ROLES, SONG_GESTURE_PILOT_OPPORTUNITIES,
        {
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_MODERATE),
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            NO_EFFECT, NO_EFFECT
        },
        SONG_GESTURE_CONTEXT_HIGH,
        SONG_GESTURE_CHARACTER_TRANSFORMATIVE | SONG_GESTURE_CHARACTER_GRADUAL |
            SONG_GESTURE_CHARACTER_ABRUPT,
        SONG_GESTURE_TRANSITION_GRADUAL, SONG_GESTURE_DURATION_FIXED, 4u,
        SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_EXCLUSIVE, 0u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_REVERB_DAMP, "Reverb Damp",
        0x00FEu,
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED),
        {
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            NO_EFFECT, NO_EFFECT
        },
        SONG_GESTURE_CONTEXT_MEDIUM,
        SONG_GESTURE_CHARACTER_SUSTAINING | SONG_GESTURE_CHARACTER_TRANSFORMATIVE |
            SONG_GESTURE_CHARACTER_RECEDING,
        SONG_GESTURE_TRANSITION_GRADUAL, SONG_GESTURE_DURATION_SECTION, 0u,
        SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_COMPATIBLE, 0u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_FILTER_RESONANCE, "Filter Resonance",
        0x00FEu,
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED),
        {
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_MODERATE),
            NO_EFFECT, NO_EFFECT
        },
        SONG_GESTURE_CONTEXT_HIGH,
        SONG_GESTURE_CHARACTER_TRANSFORMATIVE | SONG_GESTURE_CHARACTER_GRADUAL |
            SONG_GESTURE_CHARACTER_ABRUPT,
        SONG_GESTURE_TRANSITION_GRADUAL, SONG_GESTURE_DURATION_PHRASE, 0u,
        SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_EXCLUSIVE, 0u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_DELAY_SEND, "Delay Send",
        SONG_GESTURE_PILOT_ROLES, SONG_GESTURE_PILOT_OPPORTUNITIES,
        {
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_MODERATE),
            NO_EFFECT
        },
        SONG_GESTURE_CONTEXT_HIGH,
        SONG_GESTURE_CHARACTER_SUSTAINING | SONG_GESTURE_CHARACTER_ACCUMULATIVE |
            SONG_GESTURE_CHARACTER_TRANSFORMATIVE,
        SONG_GESTURE_TRANSITION_INSTANT, SONG_GESTURE_DURATION_SECTION, 0u,
        SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_COMPATIBLE, 0u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_REVERB_SEND, "Reverb Send",
        SONG_GESTURE_PILOT_ROLES, SONG_GESTURE_PILOT_OPPORTUNITIES,
        {
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            NO_EFFECT
        },
        SONG_GESTURE_CONTEXT_HIGH,
        SONG_GESTURE_CHARACTER_SUSTAINING | SONG_GESTURE_CHARACTER_TRANSFORMATIVE,
        SONG_GESTURE_TRANSITION_GRADUAL, SONG_GESTURE_DURATION_FIXED, 4u,
        SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_EXCLUSIVE, 0u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_LFO1_RATE, "LFO 1 Rate",
        SONG_GESTURE_PILOT_ROLES,
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED),
        {
            NO_EFFECT,
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            NO_EFFECT,
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_MODERATE)
        },
        SONG_GESTURE_CONTEXT_HIGH,
        SONG_GESTURE_CHARACTER_TRANSFORMATIVE | SONG_GESTURE_CHARACTER_GRADUAL |
            SONG_GESTURE_CHARACTER_ABRUPT,
        SONG_GESTURE_TRANSITION_GRADUAL, SONG_GESTURE_DURATION_FIXED, 4u,
        SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_EXCLUSIVE, 0u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_RHYTHM_DENSITY, "Rhythm Density",
        0x005Eu,
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED),
        {
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_MODERATE),
            NO_EFFECT,
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_STRONG),
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_MODERATE)
        },
        SONG_GESTURE_CONTEXT_MEDIUM,
        SONG_GESTURE_CHARACTER_ACCUMULATIVE | SONG_GESTURE_CHARACTER_RECEDING |
            SONG_GESTURE_CHARACTER_PUNCTUATING,
        SONG_GESTURE_TRANSITION_GRADUAL, SONG_GESTURE_DURATION_FIXED, 4u,
        SONG_GESTURE_COMPLETION_SETTLE, SONG_GESTURE_INTERACTION_EXCLUSIVE, 0u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_DRUM2_SNAP, "Drum 2 Snap",
        0x00DFu,
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED),
        {
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_MODERATE),
            NO_EFFECT, NO_EFFECT,
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE)
        },
        SONG_GESTURE_CONTEXT_MEDIUM,
        SONG_GESTURE_CHARACTER_PUNCTUATING | SONG_GESTURE_CHARACTER_TRANSFORMATIVE |
            SONG_GESTURE_CHARACTER_ABRUPT,
        SONG_GESTURE_TRANSITION_INSTANT, SONG_GESTURE_DURATION_FIXED, 1u,
        SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_COMPATIBLE, 1u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_GEN1_ENERGY, "Generator 1 Energy",
        SONG_GESTURE_PILOT_ROLES,
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED),
        {
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_STRONG),
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            NO_EFFECT,
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE)
        },
        SONG_GESTURE_CONTEXT_HIGH,
        SONG_GESTURE_CHARACTER_ACCUMULATIVE | SONG_GESTURE_CHARACTER_TRANSFORMATIVE |
            SONG_GESTURE_CHARACTER_GRADUAL | SONG_GESTURE_CHARACTER_ABRUPT,
        SONG_GESTURE_TRANSITION_GRADUAL, SONG_GESTURE_DURATION_SECTION, 0u,
        SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_COMPATIBLE, 0u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_VOICE1_BLOOM, "Voice 1 Bloom",
        SONG_GESTURE_PILOT_ROLES,
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED),
        {
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_MODERATE),
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            NO_EFFECT
        },
        SONG_GESTURE_CONTEXT_HIGH,
        SONG_GESTURE_CHARACTER_TRANSFORMATIVE | SONG_GESTURE_CHARACTER_SUSTAINING |
            SONG_GESTURE_CHARACTER_GRADUAL,
        SONG_GESTURE_TRANSITION_GRADUAL, SONG_GESTURE_DURATION_SECTION, 0u,
        SONG_GESTURE_COMPLETION_RESTORE, SONG_GESTURE_INTERACTION_COMPATIBLE, 0u, 0u
    },
    {
        SONG_GESTURE_PROFILE_ID_RHYTHM_EVOLVE, "Rhythm Evolve",
        0x00DEu,
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED),
        {
            NO_EFFECT,
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            EFFECT(SONG_GESTURE_EFFECT_VARIABLE, SONG_GESTURE_STRENGTH_SUBTLE),
            EFFECT(SONG_GESTURE_EFFECT_INCREASE, SONG_GESTURE_STRENGTH_MODERATE)
        },
        SONG_GESTURE_CONTEXT_HIGH,
        SONG_GESTURE_CHARACTER_CYCLICAL | SONG_GESTURE_CHARACTER_ACCUMULATIVE |
            SONG_GESTURE_CHARACTER_TRANSFORMATIVE,
        SONG_GESTURE_TRANSITION_GRADUAL, SONG_GESTURE_DURATION_SECTION, 0u,
        SONG_GESTURE_COMPLETION_SETTLE, SONG_GESTURE_INTERACTION_EXCLUSIVE, 0u, 0u
    }
};

static unsigned song_gesture_profile_array_count(void)
{
    return (unsigned)(sizeof song_gesture_pilot_profiles /
                      sizeof song_gesture_pilot_profiles[0]);
}

const song_gesture_profile_t *song_gesture_profile_get(uint8_t id)
{
    unsigned i;
    for (i = 0u; i < song_gesture_profile_array_count(); ++i) {
        if (song_gesture_pilot_profiles[i].id == id)
            return &song_gesture_pilot_profiles[i];
    }
    return 0;
}

unsigned song_gesture_profile_count(void)
{
    return song_gesture_profile_array_count();
}

const song_gesture_profile_t *song_gesture_profile_at(unsigned index)
{
    if (index >= song_gesture_profile_array_count())
        return 0;
    return &song_gesture_pilot_profiles[index];
}

int song_gesture_profile_validate(const song_gesture_profile_t *profile)
{
    unsigned i;
    uint32_t valid_opportunities = SONG_OPP_SECTION_ENTERED |
        SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED |
        SONG_OPP_SECTION_END_APPROACHING | SONG_OPP_TRANSPORT_RESYNC;
    uint8_t valid_characters = SONG_GESTURE_CHARACTER_GRADUAL |
        SONG_GESTURE_CHARACTER_ABRUPT | SONG_GESTURE_CHARACTER_ACCUMULATIVE |
        SONG_GESTURE_CHARACTER_RECEDING | SONG_GESTURE_CHARACTER_PUNCTUATING |
        SONG_GESTURE_CHARACTER_SUSTAINING | SONG_GESTURE_CHARACTER_TRANSFORMATIVE |
        SONG_GESTURE_CHARACTER_CYCLICAL;

    if (!profile || !profile->id || !profile->name[0] ||
        !profile->role_mask ||
        (profile->role_mask & (uint16_t)~0x00FFu) ||
        !profile->start_opportunity_mask ||
        (profile->start_opportunity_mask & ~valid_opportunities) ||
        profile->context_sensitivity > SONG_GESTURE_CONTEXT_HIGH ||
        !profile->character_mask || (profile->character_mask & (uint8_t)~valid_characters) ||
        !profile->transition || !profile->duration_mode ||
        !profile->completion || !profile->interaction ||
        profile->transition > SONG_GESTURE_TRANSITION_GRADUAL ||
        profile->duration_mode > SONG_GESTURE_DURATION_CONDITION ||
        profile->completion > SONG_GESTURE_COMPLETION_SETTLE ||
        profile->interaction > SONG_GESTURE_INTERACTION_DEPENDENT)
        return 0;

    /* Dependent profiles must identify their prerequisite explicitly.
     * Other interaction policies must not carry prerequisite metadata. */
    if (profile->interaction == SONG_GESTURE_INTERACTION_DEPENDENT) {
        if (!profile->prerequisite_profile_id)
            return 0;
    } else if (profile->prerequisite_profile_id) {
        return 0;
    }

    if (profile->duration_mode == SONG_GESTURE_DURATION_FIXED) {
        if (!profile->duration_bars)
            return 0;
    } else if (profile->duration_bars) {
        return 0;
    }

    for (i = 0u; i < SONG_GESTURE_PROFILE_OBJECTIVE_COUNT; ++i) {
        uint8_t direction = profile->effects[i].direction;
        uint8_t strength = profile->effects[i].strength;
        if (direction > SONG_GESTURE_EFFECT_VARIABLE ||
            strength > SONG_GESTURE_STRENGTH_STRONG)
            return 0;
        if ((direction == SONG_GESTURE_EFFECT_NONE ||
             direction == SONG_GESTURE_EFFECT_NEUTRAL) !=
            (strength == SONG_GESTURE_STRENGTH_NONE))
            return 0;
    }
    return 1;
}

int song_gesture_profile_catalogue_validate(void)
{
    unsigned i, j;
    for (i = 0u; i < song_gesture_profile_array_count(); ++i) {
        const song_gesture_profile_t *profile = &song_gesture_pilot_profiles[i];
        if (!song_gesture_profile_validate(profile))
            return 0;
        for (j = i + 1u; j < song_gesture_profile_array_count(); ++j) {
            if (profile->id == song_gesture_pilot_profiles[j].id)
                return 0;
        }
        if (profile->interaction == SONG_GESTURE_INTERACTION_DEPENDENT) {
            const song_gesture_profile_t *prerequisite =
                song_gesture_profile_get(profile->prerequisite_profile_id);
            if (!prerequisite || prerequisite->id == profile->id ||
                !song_gesture_profile_validate(prerequisite) ||
                prerequisite->interaction == SONG_GESTURE_INTERACTION_DEPENDENT)
                return 0;
        }
    }
    return song_gesture_profile_array_count() == SONG_GESTURE_PROFILE_PILOT_COUNT;
}
