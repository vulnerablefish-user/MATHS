/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 12E-A host tests: profile catalogue and vocabulary integrity. */
#include <assert.h>
#include <stdio.h>
#include "song_gesture_profile.h"

static void test_catalogue_shape_and_lookup(void)
{
    static const uint8_t expected_ids[SONG_GESTURE_PROFILE_PILOT_COUNT] = {
        SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF,
        SONG_GESTURE_PROFILE_ID_REVERB_SEND,
        SONG_GESTURE_PROFILE_ID_LFO1_RATE,
        SONG_GESTURE_PROFILE_ID_RHYTHM_DENSITY,
        SONG_GESTURE_PROFILE_ID_DRUM2_SNAP,
        SONG_GESTURE_PROFILE_ID_GEN1_ENERGY,
        SONG_GESTURE_PROFILE_ID_VOICE1_BLOOM,
        SONG_GESTURE_PROFILE_ID_RHYTHM_EVOLVE
    };
    unsigned i;

    assert(song_gesture_profile_count() == SONG_GESTURE_PROFILE_PILOT_COUNT);
    assert(song_gesture_profile_catalogue_validate());
    for (i = 0u; i < SONG_GESTURE_PROFILE_PILOT_COUNT; ++i) {
        const song_gesture_profile_t *by_index = song_gesture_profile_at(i);
        const song_gesture_profile_t *by_id = song_gesture_profile_get(expected_ids[i]);
        assert(by_index != 0);
        assert(by_id == by_index);
        assert(by_index->id == expected_ids[i]);
        assert(song_gesture_profile_validate(by_index));
    }
    assert(song_gesture_profile_at(SONG_GESTURE_PROFILE_PILOT_COUNT) == 0);
    assert(song_gesture_profile_get(0u) == 0);
    assert(song_gesture_profile_get(23u) == 0);
    assert(song_gesture_profile_get(29u) == 0);
}

static void test_profiles_preserve_contextual_effects(void)
{
    const song_gesture_profile_t *filter =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF);
    const song_gesture_profile_t *reverb =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_REVERB_SEND);
    const song_gesture_profile_t *lfo =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_LFO1_RATE);
    const song_gesture_profile_t *density =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_RHYTHM_DENSITY);
    const song_gesture_profile_t *snap =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DRUM2_SNAP);
    const song_gesture_profile_t *generator =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN1_ENERGY);
    const song_gesture_profile_t *bloom =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_BLOOM);
    const song_gesture_profile_t *evolve =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_RHYTHM_EVOLVE);

    assert(filter && reverb && lfo && density && snap && generator && bloom && evolve);
    /* Objective slots are Energy, Tension, Density, Motion. */
    assert(filter->effects[0].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(filter->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(reverb->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(reverb->effects[2].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(lfo->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(lfo->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(density->effects[2].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(density->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(snap->effects[0].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(generator->effects[0].strength == SONG_GESTURE_STRENGTH_STRONG);
    assert(bloom->effects[0].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(evolve->effects[0].direction == SONG_GESTURE_EFFECT_NONE);
    assert(evolve->effects[0].strength == SONG_GESTURE_STRENGTH_NONE);
    assert(evolve->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(evolve->effects[2].direction == SONG_GESTURE_EFFECT_VARIABLE);
}

static void test_profile_lifecycle_and_role_settings(void)
{
    unsigned i;
    const song_gesture_profile_t *filter =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF);
    const song_gesture_profile_t *reverb =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_REVERB_SEND);
    const song_gesture_profile_t *lfo =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_LFO1_RATE);
    const song_gesture_profile_t *density =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_RHYTHM_DENSITY);

    assert(filter && reverb && lfo && density);
    assert(filter->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(filter->duration_mode == SONG_GESTURE_DURATION_FIXED);
    assert(filter->duration_bars == 4u);
    assert(filter->completion == SONG_GESTURE_COMPLETION_RESTORE);

    assert(reverb->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(reverb->duration_mode == SONG_GESTURE_DURATION_FIXED);
    assert(reverb->duration_bars == 4u);
    assert(reverb->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(reverb->interaction == SONG_GESTURE_INTERACTION_EXCLUSIVE);
    assert(reverb->role_mask == 0x00FFu);
    assert(reverb->start_opportunity_mask ==
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY |
         SONG_OPP_PHRASE_COMPLETED | SONG_OPP_SECTION_END_APPROACHING));

    assert(lfo->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(lfo->duration_mode == SONG_GESTURE_DURATION_FIXED);
    assert(lfo->duration_bars == 4u);
    assert(lfo->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(lfo->interaction == SONG_GESTURE_INTERACTION_EXCLUSIVE);
    assert(lfo->role_mask == 0x00FFu);
    assert(lfo->start_opportunity_mask ==
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY |
         SONG_OPP_PHRASE_COMPLETED));

    assert(density->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(density->duration_mode == SONG_GESTURE_DURATION_FIXED);
    assert(density->duration_bars == 4u);
    assert(density->completion == SONG_GESTURE_COMPLETION_SETTLE);
    assert(density->interaction == SONG_GESTURE_INTERACTION_EXCLUSIVE);
    /* Roles: Establishment, Development, Build, Peak, Resolution.
     * Intro, Breakdown and Outro are excluded as sparse-role contexts. */
    assert(density->role_mask == 0x005Eu);
    assert(density->start_opportunity_mask ==
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY |
         SONG_OPP_PHRASE_COMPLETED));

    for (i = 0u; i < song_gesture_profile_count(); ++i) {
        const song_gesture_profile_t *profile = song_gesture_profile_at(i);
        assert(profile != 0);
        assert(profile->minimum_spacing_bars == 0u);
        assert(profile->role_mask != 0u);
        assert(profile->start_opportunity_mask != 0u);
        if (profile->id != SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF &&
            profile->id != SONG_GESTURE_PROFILE_ID_REVERB_SEND &&
            profile->id != SONG_GESTURE_PROFILE_ID_LFO1_RATE &&
            profile->id != SONG_GESTURE_PROFILE_ID_RHYTHM_DENSITY) {
            assert(profile->transition == SONG_GESTURE_TRANSITION_INSTANT);
            assert(profile->duration_mode == SONG_GESTURE_DURATION_FIXED);
            assert(profile->duration_bars == 4u);
            assert(profile->completion == SONG_GESTURE_COMPLETION_RESTORE);
            assert(profile->interaction == SONG_GESTURE_INTERACTION_EXCLUSIVE);
            assert(profile->role_mask == 0x00FFu);
        }
    }
}

static void test_validation_rejects_malformed_profiles(void)
{
    song_gesture_profile_t bad;
    const song_gesture_profile_t *valid =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF);
    assert(valid != 0);
    bad = *valid;
    bad.id = 0u;
    assert(!song_gesture_profile_validate(&bad));
    bad = *valid;
    bad.effects[0].strength = SONG_GESTURE_STRENGTH_NONE;
    assert(!song_gesture_profile_validate(&bad));
    bad = *valid;
    bad.duration_mode = SONG_GESTURE_DURATION_FIXED;
    bad.duration_bars = 0u;
    assert(!song_gesture_profile_validate(&bad));
    bad = *valid;
    bad.transition = SONG_GESTURE_TRANSITION_UNSET;
    assert(!song_gesture_profile_validate(&bad));
    bad = *valid;
    bad.duration_mode = SONG_GESTURE_DURATION_UNSET;
    bad.duration_bars = 0u;
    assert(!song_gesture_profile_validate(&bad));
    bad = *valid;
    bad.completion = SONG_GESTURE_COMPLETION_UNSET;
    assert(!song_gesture_profile_validate(&bad));
    bad = *valid;
    bad.interaction = SONG_GESTURE_INTERACTION_UNSET;
    assert(!song_gesture_profile_validate(&bad));
    bad = *valid;
    bad.start_opportunity_mask = 0x80000000u;
    assert(!song_gesture_profile_validate(&bad));
    bad = *valid;
    bad.role_mask = 0x0100u;
    assert(!song_gesture_profile_validate(&bad));
}

static void test_interaction_prerequisite_metadata_contract(void)
{
    song_gesture_profile_t profile;
    const song_gesture_profile_t *valid =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF);

    assert(valid != 0);

    /* A nonzero prerequisite identifier is sufficient at profile level.
     * Catalogue validation separately checks that the referenced profile
     * exists, is distinct, valid, and is not itself dependent. */
    profile = *valid;
    profile.interaction = SONG_GESTURE_INTERACTION_DEPENDENT;
    profile.prerequisite_profile_id = SONG_GESTURE_PROFILE_ID_REVERB_SEND;
    assert(song_gesture_profile_validate(&profile));

    profile.prerequisite_profile_id = 0u;
    assert(!song_gesture_profile_validate(&profile));

    /* Non-dependent policies must not carry prerequisite metadata. */
    profile = *valid;
    profile.interaction = SONG_GESTURE_INTERACTION_COMPATIBLE;
    profile.prerequisite_profile_id = SONG_GESTURE_PROFILE_ID_REVERB_SEND;
    assert(!song_gesture_profile_validate(&profile));
    profile.prerequisite_profile_id = 0u;
    assert(song_gesture_profile_validate(&profile));

    profile = *valid;
    profile.interaction = SONG_GESTURE_INTERACTION_EXCLUSIVE;
    profile.prerequisite_profile_id = SONG_GESTURE_PROFILE_ID_REVERB_SEND;
    assert(!song_gesture_profile_validate(&profile));
    profile.prerequisite_profile_id = 0u;
    assert(song_gesture_profile_validate(&profile));

    /* Values beyond the remaining policy catalogue are rejected. */
    profile = *valid;
    profile.interaction =
        (uint8_t)(SONG_GESTURE_INTERACTION_DEPENDENT + 1u);
    assert(!song_gesture_profile_validate(&profile));
}

int main(void)
{
    test_catalogue_shape_and_lookup();
    test_profiles_preserve_contextual_effects();
    test_profile_lifecycle_and_role_settings();
    test_validation_rejects_malformed_profiles();
    test_interaction_prerequisite_metadata_contract();
    puts("Song Gesture Profile 12E-C / 12E-J metadata tests passed");
    return 0;
}
