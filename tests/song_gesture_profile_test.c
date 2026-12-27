/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 12E-A host tests: profile catalogue and vocabulary integrity. */
#include <assert.h>
#include <stdio.h>
#include "song_gesture_profile.h"

static void test_catalogue_shape_and_lookup(void)
{
    static const uint8_t expected_ids[SONG_GESTURE_PROFILE_PILOT_COUNT] = {
        SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF,
        SONG_GESTURE_PROFILE_ID_REVERB_DAMP,
        SONG_GESTURE_PROFILE_ID_FILTER_RESONANCE,
        SONG_GESTURE_PROFILE_ID_DELAY_SEND,
        SONG_GESTURE_PROFILE_ID_REVERB_SEND,
        SONG_GESTURE_PROFILE_ID_REVERB_SIZE,
        SONG_GESTURE_PROFILE_ID_REVERB_MOD,
        SONG_GESTURE_PROFILE_ID_DELAY_TONE,
        SONG_GESTURE_PROFILE_ID_REVERB_PREDELAY,
        SONG_GESTURE_PROFILE_ID_FILTER_MORPH,
        SONG_GESTURE_PROFILE_ID_FUZZ_MIX,
        SONG_GESTURE_PROFILE_ID_DELAY_TO_REVERB,
        SONG_GESTURE_PROFILE_ID_LFO1_RATE,
        SONG_GESTURE_PROFILE_ID_RHYTHM_DENSITY,
        SONG_GESTURE_PROFILE_ID_DRUM2_SNAP,
        SONG_GESTURE_PROFILE_ID_GEN1_ENERGY,
        SONG_GESTURE_PROFILE_ID_VOICE1_BLOOM,
        SONG_GESTURE_PROFILE_ID_RHYTHM_EVOLVE,
        SONG_GESTURE_PROFILE_ID_COMPRESSOR_MIX,
        SONG_GESTURE_PROFILE_ID_FUZZ_SUSTAIN,
        SONG_GESTURE_PROFILE_ID_FUZZ_TONE,
        SONG_GESTURE_PROFILE_ID_COMPRESSOR_THRESHOLD,
        SONG_GESTURE_PROFILE_ID_COMPRESSOR_RATIO,
        SONG_GESTURE_PROFILE_ID_COMPRESSOR_ATTACK,
        SONG_GESTURE_PROFILE_ID_COMPRESSOR_RELEASE,
        SONG_GESTURE_PROFILE_ID_DELAY_TIME,
        SONG_GESTURE_PROFILE_ID_DELAY_FEEDBACK,
        SONG_GESTURE_PROFILE_ID_REVERB_DECAY,
        SONG_GESTURE_PROFILE_ID_COMPRESSOR_PUMP,
        SONG_GESTURE_PROFILE_ID_LFO2_RATE,
        SONG_GESTURE_PROFILE_ID_LFO3_RATE,
        SONG_GESTURE_PROFILE_ID_LFO4_RATE,
        SONG_GESTURE_PROFILE_ID_LFO5_RATE,
        SONG_GESTURE_PROFILE_ID_LFO6_RATE,
        SONG_GESTURE_PROFILE_ID_RHYTHM_SWING,
        SONG_GESTURE_PROFILE_ID_RHYTHM_FINE,
        SONG_GESTURE_PROFILE_ID_RHYTHM_THREES,
        SONG_GESTURE_PROFILE_ID_RHYTHM_TURN,
        SONG_GESTURE_PROFILE_ID_RHYTHM_GRIP,
        SONG_GESTURE_PROFILE_ID_DRUM1_DECAY,
        SONG_GESTURE_PROFILE_ID_DRUM2_BRIGHT,
        SONG_GESTURE_PROFILE_ID_DRUM2_ODDEVEN,
        SONG_GESTURE_PROFILE_ID_DRUM3_DECAY,
        SONG_GESTURE_PROFILE_ID_DRUM3_BRIGHT,
        SONG_GESTURE_PROFILE_ID_DRUM3_VOICE,
        SONG_GESTURE_PROFILE_ID_DRUM3_ODDEVEN,
        SONG_GESTURE_PROFILE_ID_DRUM4_VOICE,
        SONG_GESTURE_PROFILE_ID_GEN1_A,
        SONG_GESTURE_PROFILE_ID_GEN1_B,
        SONG_GESTURE_PROFILE_ID_GEN1_REACH,
        SONG_GESTURE_PROFILE_ID_GEN1_SPREAD,
        SONG_GESTURE_PROFILE_ID_GEN1_CONTOUR,
        SONG_GESTURE_PROFILE_ID_GEN2_A,
        SONG_GESTURE_PROFILE_ID_GEN2_B,
        SONG_GESTURE_PROFILE_ID_GEN2_REACH,
        SONG_GESTURE_PROFILE_ID_GEN2_SPREAD,
        SONG_GESTURE_PROFILE_ID_VOICE1_CENTER,
        SONG_GESTURE_PROFILE_ID_VOICE1_BAND,
        SONG_GESTURE_PROFILE_ID_VOICE1_TILT,
        SONG_GESTURE_PROFILE_ID_VOICE1_STRIDE,
        SONG_GESTURE_PROFILE_ID_VOICE1_WAVE,
        SONG_GESTURE_PROFILE_ID_VOICE1_PHASE,
        SONG_GESTURE_PROFILE_ID_VOICE1_SPIN,
        SONG_GESTURE_PROFILE_ID_VOICE1_TONE,
        SONG_GESTURE_PROFILE_ID_VOICE1_WIDTH,
        SONG_GESTURE_PROFILE_ID_VOICE1_PLUCK,
        SONG_GESTURE_PROFILE_ID_VOICE2_CENTER,
        SONG_GESTURE_PROFILE_ID_VOICE2_BAND,
        SONG_GESTURE_PROFILE_ID_VOICE2_TILT,
        SONG_GESTURE_PROFILE_ID_VOICE2_WAVE,
        SONG_GESTURE_PROFILE_ID_VOICE2_PHASE,
        SONG_GESTURE_PROFILE_ID_VOICE2_SPIN,
        SONG_GESTURE_PROFILE_ID_VOICE2_TONE,
        SONG_GESTURE_PROFILE_ID_VOICE2_WIDTH,
        SONG_GESTURE_PROFILE_ID_VOICE2_PLUCK,
        SONG_GESTURE_PROFILE_ID_VOICE2_BLOOM,
        SONG_GESTURE_PROFILE_ID_VOICE2_STRIDE,
        SONG_GESTURE_PROFILE_ID_VOICE2_ODDEVEN,
        SONG_GESTURE_PROFILE_ID_VOICE1_DEPTH,
        SONG_GESTURE_PROFILE_ID_VOICE2_DEPTH,
        SONG_GESTURE_PROFILE_ID_VOICE1_ODDEVEN,
        SONG_GESTURE_PROFILE_ID_VOICE1_WEIGHT,
        SONG_GESTURE_PROFILE_ID_VOICE2_WEIGHT,
        SONG_GESTURE_PROFILE_ID_RHYTHM_FORM,
        SONG_GESTURE_PROFILE_ID_RHYTHM_MOTION,
        SONG_GESTURE_PROFILE_ID_RHYTHM_FEEDBACK,
        SONG_GESTURE_PROFILE_ID_GEN1_RATE,
        SONG_GESTURE_PROFILE_ID_GEN1_BALANCE,
        SONG_GESTURE_PROFILE_ID_GEN2_RATE,
        SONG_GESTURE_PROFILE_ID_GEN2_BALANCE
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
    assert(song_gesture_profile_get(91u) == 0);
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

    {
        const song_gesture_profile_t *threes = song_gesture_profile_get(33u);
        const song_gesture_profile_t *turn = song_gesture_profile_get(34u);
        const song_gesture_profile_t *grip = song_gesture_profile_get(35u);
        const song_gesture_profile_t *kick = song_gesture_profile_get(36u);
        const song_gesture_profile_t *bright = song_gesture_profile_get(38u);
        const song_gesture_profile_t *odd_even = song_gesture_profile_get(39u);
        assert(threes && turn && grip && kick && bright && odd_even);
        assert(threes->transition == SONG_GESTURE_TRANSITION_INSTANT);
        assert(threes->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(grip->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(kick->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(bright->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(odd_even->role_mask == 0x00FEu);
    }
}

static void test_profile_lifecycle_and_role_settings(void)
{
    const song_gesture_profile_t *snap =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DRUM2_SNAP);
    const song_gesture_profile_t *generator =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN1_ENERGY);
    const song_gesture_profile_t *bloom =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_BLOOM);
    const song_gesture_profile_t *evolve =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_RHYTHM_EVOLVE);

    assert(snap && generator && bloom && evolve);
    assert(snap->transition == SONG_GESTURE_TRANSITION_INSTANT);
    assert(snap->duration_mode == SONG_GESTURE_DURATION_FIXED);
    assert(snap->duration_bars == 1u);
    assert(snap->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(snap->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
    assert(snap->role_mask == 0x00DFu);
    assert(snap->start_opportunity_mask ==
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED));
    assert(snap->minimum_spacing_bars == 1u);

    assert(generator->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(generator->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(generator->duration_bars == 0u);
    assert(generator->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(generator->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
    assert(generator->role_mask == 0x00FFu);
    assert(generator->start_opportunity_mask ==
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED));

    assert(bloom->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(bloom->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(bloom->duration_bars == 0u);
    assert(bloom->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(bloom->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
    assert(bloom->role_mask == 0x00FFu);
    assert(bloom->start_opportunity_mask ==
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED));

    assert(evolve->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(evolve->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(evolve->duration_bars == 0u);
    assert(evolve->completion == SONG_GESTURE_COMPLETION_SETTLE);
    assert(evolve->interaction == SONG_GESTURE_INTERACTION_EXCLUSIVE);
    assert(evolve->role_mask == 0x00DEu);
    assert(evolve->start_opportunity_mask ==
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED));
}

static void test_new_spatial_fx_profiles(void)
{
    const song_gesture_profile_t *size =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_REVERB_SIZE);
    const song_gesture_profile_t *mod =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_REVERB_MOD);
    const song_gesture_profile_t *tone =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DELAY_TONE);
    const uint32_t section_bar_phrase =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    assert(size && mod && tone);
    assert(size->role_mask == 0x00FEu && size->start_opportunity_mask == section_bar_phrase);
    assert(size->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(size->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(size->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(size->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(size->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(size->effects[2].direction == SONG_GESTURE_EFFECT_NONE && size->effects[3].direction == SONG_GESTURE_EFFECT_NONE);
    assert(size->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(size->duration_mode == SONG_GESTURE_DURATION_SECTION && size->duration_bars == 0u);
    assert(size->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(size->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE && size->minimum_spacing_bars == 0u);
    assert(mod->role_mask == 0x00FEu && mod->start_opportunity_mask == section_bar_phrase);
    assert(mod->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(mod->effects[0].direction == SONG_GESTURE_EFFECT_NONE);
    assert(mod->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE && mod->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(mod->effects[2].direction == SONG_GESTURE_EFFECT_NONE);
    assert(mod->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE && mod->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(mod->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(mod->duration_mode == SONG_GESTURE_DURATION_SECTION && mod->duration_bars == 0u);
    assert(mod->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(mod->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE && mod->minimum_spacing_bars == 0u);
    assert(tone->role_mask == 0x00FEu && tone->start_opportunity_mask == section_bar_phrase);
    assert(tone->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(tone->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE && tone->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(tone->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE && tone->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(tone->effects[2].direction == SONG_GESTURE_EFFECT_NONE && tone->effects[3].direction == SONG_GESTURE_EFFECT_NONE);
    assert(tone->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(tone->duration_mode == SONG_GESTURE_DURATION_SECTION && tone->duration_bars == 0u);
    assert(tone->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(tone->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE && tone->minimum_spacing_bars == 0u);
}
static void test_new_fx_profiles_9_to_12(void)
{
    const song_gesture_profile_t *predelay = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_REVERB_PREDELAY);
    const song_gesture_profile_t *morph = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_FILTER_MORPH);
    const song_gesture_profile_t *fuzz = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_FUZZ_MIX);
    const song_gesture_profile_t *to_reverb = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DELAY_TO_REVERB);
    const uint32_t opportunities = SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    assert(predelay && morph && fuzz && to_reverb);
    assert(predelay->role_mask == 0x00FEu && predelay->start_opportunity_mask == opportunities);
    assert(predelay->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(predelay->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(predelay->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(predelay->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(predelay->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(predelay->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(predelay->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
    assert(predelay->minimum_spacing_bars == 0u);

    assert(morph->role_mask == 0x00FEu && morph->start_opportunity_mask == opportunities);
    assert(morph->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(morph->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(morph->effects[1].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(morph->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(morph->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(morph->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(morph->interaction == SONG_GESTURE_INTERACTION_DEPENDENT);
    assert(morph->prerequisite_profile_id == SONG_GESTURE_PROFILE_ID_FILTER_CUTOFF);

    assert(fuzz->role_mask == 0x00FFu && fuzz->start_opportunity_mask == opportunities);
    assert(fuzz->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(fuzz->effects[0].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(fuzz->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(fuzz->transition == SONG_GESTURE_TRANSITION_INSTANT);
    assert(fuzz->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(fuzz->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(fuzz->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
    assert(fuzz->minimum_spacing_bars == 1u);

    assert(to_reverb->role_mask == 0x00FEu && to_reverb->start_opportunity_mask == opportunities);
    assert(to_reverb->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(to_reverb->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(to_reverb->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(to_reverb->effects[2].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(to_reverb->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(to_reverb->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(to_reverb->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(to_reverb->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(to_reverb->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
    assert(to_reverb->minimum_spacing_bars == 0u);
}

static void test_final_rhythm_and_generator_profiles(void)
{
    const song_gesture_profile_t *motion = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_RHYTHM_MOTION);
    const song_gesture_profile_t *feedback = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_RHYTHM_FEEDBACK);
    const song_gesture_profile_t *g1_rate = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN1_RATE);
    const song_gesture_profile_t *g1_balance = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN1_BALANCE);
    const song_gesture_profile_t *g2_rate = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN2_RATE);
    const song_gesture_profile_t *g2_balance = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN2_BALANCE);
    const song_gesture_profile_t *profiles[] = {
        motion, feedback, g1_rate, g1_balance, g2_rate, g2_balance
    };
    const uint32_t opportunities =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    unsigned i;

    assert(SONG_GESTURE_PROFILE_ID_RHYTHM_MOTION == 84u);
    assert(SONG_GESTURE_PROFILE_ID_RHYTHM_FEEDBACK == 85u);
    assert(SONG_GESTURE_PROFILE_ID_GEN1_RATE == 87u);
    assert(SONG_GESTURE_PROFILE_ID_GEN1_BALANCE == 88u);
    assert(SONG_GESTURE_PROFILE_ID_GEN2_RATE == 89u);
    assert(SONG_GESTURE_PROFILE_ID_GEN2_BALANCE == 90u);

    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i] != 0);
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == opportunities);
        assert(profiles[i]->transition == SONG_GESTURE_TRANSITION_GRADUAL);
        assert(profiles[i]->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(profiles[i]->duration_bars == 0u);
        assert(profiles[i]->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(profiles[i]->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(profiles[i]->minimum_spacing_bars == 1u);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }

    /* Motion affects rhythmic selection and lock coupling, not density alone. */
    assert(motion->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(motion->effects[0].direction == SONG_GESTURE_EFFECT_NONE);
    assert(motion->effects[2].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(motion->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(motion->character_mask & SONG_GESTURE_CHARACTER_CYCLICAL);

    /* Feedback rotates drum choices through recent-hit penalties; no direct
       Energy/Tension/Density/Motion relationship is asserted. */
    assert(feedback->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    for (i = 0u; i < SONG_GESTURE_PROFILE_OBJECTIVE_COUNT; ++i)
        assert(feedback->effects[i].direction == SONG_GESTURE_EFFECT_NONE);

    /* Rate is Motion-led; Generator 2 remains the restrained supporting layer. */
    assert(g1_rate->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(g1_rate->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(g1_rate->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(g2_rate->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(g2_rate->effects[3].strength == SONG_GESTURE_STRENGTH_SUBTLE);

    /* Balance redistributes note levels while preserving total layer energy. */
    assert(g1_balance->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(g1_balance->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(g2_balance->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(g2_balance->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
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

static void test_new_fx_profiles(void)
{
    const song_gesture_profile_t *damp =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_REVERB_DAMP);
    const song_gesture_profile_t *resonance =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_FILTER_RESONANCE);
    const song_gesture_profile_t *delay =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DELAY_SEND);
    const uint32_t section_bar_phrase =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;

    assert(damp && resonance && delay);

    assert(damp->role_mask == 0x00FEu);
    assert(damp->start_opportunity_mask == section_bar_phrase);
    assert(damp->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(damp->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(damp->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(damp->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(damp->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(damp->effects[2].direction == SONG_GESTURE_EFFECT_NONE);
    assert(damp->effects[3].direction == SONG_GESTURE_EFFECT_NONE);
    assert(damp->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(damp->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(damp->duration_bars == 0u);
    assert(damp->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(damp->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
    assert(damp->minimum_spacing_bars == 0u);

    assert(resonance->role_mask == 0x00FEu);
    assert(resonance->start_opportunity_mask == section_bar_phrase);
    assert(resonance->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(resonance->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(resonance->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(resonance->effects[1].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(resonance->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(resonance->effects[2].direction == SONG_GESTURE_EFFECT_NONE);
    assert(resonance->effects[3].direction == SONG_GESTURE_EFFECT_NONE);
    assert(resonance->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(resonance->duration_mode == SONG_GESTURE_DURATION_PHRASE);
    assert(resonance->duration_bars == 0u);
    assert(resonance->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(resonance->interaction == SONG_GESTURE_INTERACTION_EXCLUSIVE);
    assert(resonance->minimum_spacing_bars == 0u);

    assert(delay->role_mask == 0x00FFu);
    assert(delay->start_opportunity_mask ==
        (SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY |
         SONG_OPP_PHRASE_COMPLETED | SONG_OPP_SECTION_END_APPROACHING));
    assert(delay->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(delay->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(delay->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(delay->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(delay->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(delay->effects[2].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(delay->effects[2].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(delay->effects[3].direction == SONG_GESTURE_EFFECT_NONE);
    assert(delay->transition == SONG_GESTURE_TRANSITION_INSTANT);
    assert(delay->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(delay->duration_bars == 0u);
    assert(delay->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(delay->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
    assert(delay->minimum_spacing_bars == 0u);
}


static void test_new_fx_profiles_13_to_18(void)
{
    const song_gesture_profile_t *mix =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_COMPRESSOR_MIX);
    const song_gesture_profile_t *sustain =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_FUZZ_SUSTAIN);
    const song_gesture_profile_t *tone =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_FUZZ_TONE);
    const song_gesture_profile_t *threshold =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_COMPRESSOR_THRESHOLD);
    const song_gesture_profile_t *ratio =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_COMPRESSOR_RATIO);
    const song_gesture_profile_t *attack =
        song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_COMPRESSOR_ATTACK);
    const uint32_t section_bar_phrase =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    const song_gesture_profile_t *profiles[] = {
        mix, sustain, tone, threshold, ratio, attack
    };
    unsigned i;

    assert(mix && sustain && tone && threshold && ratio && attack);
    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == section_bar_phrase);
        assert(profiles[i]->transition == SONG_GESTURE_TRANSITION_GRADUAL);
        assert(profiles[i]->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(profiles[i]->duration_bars == 0u);
        assert(profiles[i]->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(profiles[i]->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(profiles[i]->minimum_spacing_bars == 0u);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }

    assert(mix->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(mix->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(mix->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(mix->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(mix->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);

    assert(sustain->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(sustain->effects[0].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(sustain->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(sustain->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(sustain->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);

    assert(tone->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(tone->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(tone->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);

    assert(threshold->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(threshold->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(threshold->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(threshold->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(threshold->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(threshold->effects[2].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(threshold->effects[2].strength == SONG_GESTURE_STRENGTH_SUBTLE);

    assert(ratio->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(ratio->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(ratio->effects[1].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(ratio->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(ratio->effects[2].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(ratio->effects[2].strength == SONG_GESTURE_STRENGTH_MODERATE);

    assert(attack->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(attack->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(attack->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(attack->effects[3].direction == SONG_GESTURE_EFFECT_VARIABLE);
}


static void test_new_fx_profiles_19_to_23_and_25(void)
{
    const song_gesture_profile_t *release = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_COMPRESSOR_RELEASE);
    const song_gesture_profile_t *time = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DELAY_TIME);
    const song_gesture_profile_t *feedback = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DELAY_FEEDBACK);
    const song_gesture_profile_t *decay = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_REVERB_DECAY);
    const song_gesture_profile_t *pump = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_COMPRESSOR_PUMP);
    const song_gesture_profile_t *lfo2 = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_LFO2_RATE);
    const uint32_t section_bar_phrase =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    const song_gesture_profile_t *profiles[] = { release, time, feedback, decay, pump, lfo2 };
    unsigned i;

    assert(release && time && feedback && decay && pump && lfo2);
    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == section_bar_phrase);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }
    assert(release->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(release->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(release->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(release->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(release->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(release->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);

    assert(time->transition == SONG_GESTURE_TRANSITION_INSTANT);
    assert(time->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(time->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(time->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
    assert(time->minimum_spacing_bars == 1u);
    assert(time->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);

    assert(feedback->effects[1].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(feedback->effects[2].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(feedback->minimum_spacing_bars == 1u);
    assert(feedback->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(feedback->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(feedback->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(feedback->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);

    assert(decay->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(decay->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(decay->duration_mode == SONG_GESTURE_DURATION_SECTION);
    assert(decay->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(decay->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);

    assert(pump->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(pump->effects[2].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(pump->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(pump->minimum_spacing_bars == 1u);

    assert(lfo2->transition == SONG_GESTURE_TRANSITION_GRADUAL);
    assert(lfo2->duration_mode == SONG_GESTURE_DURATION_FIXED);
    assert(lfo2->duration_bars == 4u);
    assert(lfo2->completion == SONG_GESTURE_COMPLETION_RESTORE);
    assert(lfo2->interaction == SONG_GESTURE_INTERACTION_EXCLUSIVE);
    assert(lfo2->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE);
}

static void test_new_drum_and_generator_profiles_40_to_45(void)
{
    const song_gesture_profile_t *decay = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DRUM3_DECAY);
    const song_gesture_profile_t *bright = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DRUM3_BRIGHT);
    const song_gesture_profile_t *voice3 = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DRUM3_VOICE);
    const song_gesture_profile_t *odd_even = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DRUM3_ODDEVEN);
    const song_gesture_profile_t *voice4 = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_DRUM4_VOICE);
    const song_gesture_profile_t *gen_a = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN1_A);
    const song_gesture_profile_t *profiles[] = { decay, bright, voice3, odd_even, voice4, gen_a };
    const uint32_t section_bar_phrase =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    unsigned i;

    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i] != 0);
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == section_bar_phrase);
        assert(profiles[i]->transition == SONG_GESTURE_TRANSITION_GRADUAL);
        assert(profiles[i]->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(profiles[i]->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(profiles[i]->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(profiles[i]->minimum_spacing_bars == 1u);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }
    assert(decay->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(decay->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(decay->character_mask & SONG_GESTURE_CHARACTER_RECEDING);
    assert(bright->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(bright->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(voice3->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(voice3->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(odd_even->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(odd_even->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(voice4->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(voice4->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(gen_a->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(gen_a->effects[0].direction == SONG_GESTURE_EFFECT_VARIABLE);
}


static void test_new_generator_profiles_46_47_49_52(void)
{
    const song_gesture_profile_t *b1 = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN1_B);
    const song_gesture_profile_t *reach = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN1_REACH);
    const song_gesture_profile_t *spread = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN1_SPREAD);
    const song_gesture_profile_t *contour = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN1_CONTOUR);
    const song_gesture_profile_t *a2 = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN2_A);
    const song_gesture_profile_t *b2 = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN2_B);
    const song_gesture_profile_t *profiles[] = { b1, reach, spread, contour, a2, b2 };
    const uint32_t section_bar_phrase =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    unsigned i;

    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i] != 0);
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == section_bar_phrase);
        assert(profiles[i]->transition == SONG_GESTURE_TRANSITION_GRADUAL);
        assert(profiles[i]->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(profiles[i]->duration_bars == 0u);
        assert(profiles[i]->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(profiles[i]->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(profiles[i]->minimum_spacing_bars == 1u);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }

    /* B controls remain subtle and Function-dependent. */
    assert(b1->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(b1->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(b1->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(b1->effects[3].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(a2->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(a2->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(a2->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(a2->effects[3].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(b2->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(b2->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(b2->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(b2->effects[3].strength == SONG_GESTURE_STRENGTH_SUBTLE);

    /* Reach expands the generator's influence radius across neighbouring notes. */
    assert(reach->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(reach->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(reach->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);

    /* Spread distributes points along the same motion, not across note space. */
    assert(spread->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(spread->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(spread->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);

    /* High Contour sharpens the envelope front and narrows its peak. */
    assert(contour->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(contour->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(contour->character_mask & SONG_GESTURE_CHARACTER_TRANSFORMATIVE);
}


static void test_new_generator_and_voice_profiles_53_to_57_76(void)
{
    const song_gesture_profile_t *g2_reach = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN2_REACH);
    const song_gesture_profile_t *g2_spread = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_GEN2_SPREAD);
    const song_gesture_profile_t *center = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_CENTER);
    const song_gesture_profile_t *band = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_BAND);
    const song_gesture_profile_t *tilt = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_TILT);
    const song_gesture_profile_t *stride = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_STRIDE);
    const song_gesture_profile_t *profiles[] = { g2_reach, g2_spread, center, band, tilt, stride };
    const uint32_t section_bar_phrase =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    unsigned i;

    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i] != 0);
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == section_bar_phrase);
        assert(profiles[i]->transition == SONG_GESTURE_TRANSITION_GRADUAL);
        assert(profiles[i]->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(profiles[i]->duration_bars == 0u);
        assert(profiles[i]->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(profiles[i]->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(profiles[i]->minimum_spacing_bars == 1u);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }
    /* Generator 2 mirrors the approved Generator 1 Reach and Spread policies. */
    assert(g2_reach->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(g2_reach->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(g2_reach->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(g2_spread->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(g2_spread->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(g2_spread->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);

    assert(center->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(center->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(center->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(band->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(band->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(band->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(tilt->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(tilt->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(tilt->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(stride->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(stride->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(stride->effects[2].strength == SONG_GESTURE_STRENGTH_SUBTLE);
}


static void test_voice1_wave_phase_spin_tone_width_pluck_profiles(void)
{
    const song_gesture_profile_t *wave = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_WAVE);
    const song_gesture_profile_t *phase = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_PHASE);
    const song_gesture_profile_t *spin = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_SPIN);
    const song_gesture_profile_t *tone = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_TONE);
    const song_gesture_profile_t *width = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_WIDTH);
    const song_gesture_profile_t *pluck = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_PLUCK);
    const song_gesture_profile_t *profiles[] = { wave, phase, spin, tone, width, pluck };
    const uint32_t section_bar_phrase =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    unsigned i;

    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i] != 0);
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == section_bar_phrase);
        assert(profiles[i]->transition == SONG_GESTURE_TRANSITION_GRADUAL);
        assert(profiles[i]->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(profiles[i]->duration_bars == 0u);
        assert(profiles[i]->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(profiles[i]->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(profiles[i]->minimum_spacing_bars == 1u);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }

    /* Wave is a more noticeable tension-building timbral change. */
    assert(wave->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(wave->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(wave->effects[1].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(wave->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);

    /* Phase is explicitly cyclical. */
    assert(phase->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(phase->character_mask & SONG_GESTURE_CHARACTER_CYCLICAL);

    /* Spin is among the stronger Motion-generating voice gestures. */
    assert(spin->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(spin->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(spin->effects[3].strength == SONG_GESTURE_STRENGTH_STRONG);

    /* Tone remains a timbral gesture, without a direct Energy effect. */
    assert(tone->effects[0].direction == SONG_GESTURE_EFFECT_NONE);

    /* Width is a meaningful spatial-motion gesture. */
    assert(width->effects[3].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(width->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);

    /* Pluck includes both punctuating Pluck and sustaining/gradual Bow characters. */
    assert(pluck->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(pluck->character_mask & SONG_GESTURE_CHARACTER_PUNCTUATING);
    assert(pluck->character_mask & SONG_GESTURE_CHARACTER_SUSTAINING);
    assert(pluck->character_mask & SONG_GESTURE_CHARACTER_GRADUAL);
}


static void test_voice2_center_band_tilt_wave_phase_spin_profiles(void)
{
    const song_gesture_profile_t *center = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_CENTER);
    const song_gesture_profile_t *band = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_BAND);
    const song_gesture_profile_t *tilt = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_TILT);
    const song_gesture_profile_t *wave = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_WAVE);
    const song_gesture_profile_t *phase = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_PHASE);
    const song_gesture_profile_t *spin = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_SPIN);
    const song_gesture_profile_t *profiles[] = { center, band, tilt, wave, phase, spin };
    const uint32_t opportunities = SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    unsigned i;
    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i] != 0);
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == opportunities);
        assert(profiles[i]->transition == SONG_GESTURE_TRANSITION_GRADUAL);
        assert(profiles[i]->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(profiles[i]->duration_bars == 0u);
        assert(profiles[i]->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(profiles[i]->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(profiles[i]->minimum_spacing_bars == 1u);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }
    /* Voice 2 Center is the more structural, high-context variant. */
    assert(center->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(center->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(center->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(center->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    /* Voice 2 Band is deliberately restrained. */
    assert(band->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(band->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(band->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    /* Tilt is more Motion-oriented than Voice 1 Tilt. */
    assert(tilt->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(tilt->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    /* Wave remains subtle as a supporting-layer gesture. */
    assert(wave->effects[1].direction == SONG_GESTURE_EFFECT_VARIABLE);
    assert(wave->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    /* Phase is lower-context and remains cyclical. */
    assert(phase->context_sensitivity == SONG_GESTURE_CONTEXT_LOW);
    assert(phase->character_mask & SONG_GESTURE_CHARACTER_CYCLICAL);
    /* Spin has moderate Motion to limit cumulative beating across layers. */
    assert(spin->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(spin->effects[3].direction == SONG_GESTURE_EFFECT_INCREASE);
    assert(spin->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
}


static void test_voice2_tone_width_pluck_bloom_stride_oddeven_profiles(void)
{
    const song_gesture_profile_t *tone = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_TONE);
    const song_gesture_profile_t *width = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_WIDTH);
    const song_gesture_profile_t *pluck = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_PLUCK);
    const song_gesture_profile_t *bloom = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_BLOOM);
    const song_gesture_profile_t *stride = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_STRIDE);
    const song_gesture_profile_t *odd_even = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_ODDEVEN);
    const song_gesture_profile_t *profiles[] = { tone, width, pluck, bloom, stride, odd_even };
    const uint32_t opportunities = SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    unsigned i;
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_CENTER == 66u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_SPIN == 71u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_TONE == 72u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_WIDTH == 73u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_PLUCK == 74u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_BLOOM == 79u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_STRIDE == 80u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_ODDEVEN == 81u);
    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i] != 0);
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == opportunities);
        assert(profiles[i]->transition == SONG_GESTURE_TRANSITION_GRADUAL);
        assert(profiles[i]->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(profiles[i]->duration_bars == 0u);
        assert(profiles[i]->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(profiles[i]->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(profiles[i]->minimum_spacing_bars == 1u);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }
    assert(tone->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(tone->effects[0].direction == SONG_GESTURE_EFFECT_NONE);
    assert(tone->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(width->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(width->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(pluck->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(pluck->character_mask & SONG_GESTURE_CHARACTER_PUNCTUATING);
    assert(pluck->character_mask & SONG_GESTURE_CHARACTER_SUSTAINING);
    assert(bloom->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(bloom->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(stride->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(stride->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(odd_even->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(odd_even->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
}


static void test_voice_depth_oddeven_weight_and_rhythm_form_profiles(void)
{
    const song_gesture_profile_t *v1_depth = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_DEPTH);
    const song_gesture_profile_t *v2_depth = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_DEPTH);
    const song_gesture_profile_t *v1_oe = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_ODDEVEN);
    const song_gesture_profile_t *v1_weight = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE1_WEIGHT);
    const song_gesture_profile_t *v2_weight = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_VOICE2_WEIGHT);
    const song_gesture_profile_t *rh_form = song_gesture_profile_get(SONG_GESTURE_PROFILE_ID_RHYTHM_FORM);
    const song_gesture_profile_t *profiles[] = {
        v1_depth, v2_depth, v1_oe, v1_weight, v2_weight, rh_form
    };
    const uint32_t opportunities =
        SONG_OPP_SECTION_ENTERED | SONG_OPP_BAR_BOUNDARY | SONG_OPP_PHRASE_COMPLETED;
    unsigned i;

    assert(SONG_GESTURE_PROFILE_ID_VOICE1_DEPTH == 65u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_DEPTH == 75u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE1_ODDEVEN == 77u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE1_WEIGHT == 78u);
    assert(SONG_GESTURE_PROFILE_ID_VOICE2_WEIGHT == 82u);
    assert(SONG_GESTURE_PROFILE_ID_RHYTHM_FORM == 83u);

    for (i = 0u; i < 6u; ++i) {
        assert(profiles[i] != 0);
        assert(profiles[i]->role_mask == 0x00FEu);
        assert(profiles[i]->start_opportunity_mask == opportunities);
        assert(profiles[i]->transition == SONG_GESTURE_TRANSITION_GRADUAL);
        assert(profiles[i]->duration_mode == SONG_GESTURE_DURATION_SECTION);
        assert(profiles[i]->duration_bars == 0u);
        assert(profiles[i]->completion == SONG_GESTURE_COMPLETION_RESTORE);
        assert(profiles[i]->interaction == SONG_GESTURE_INTERACTION_COMPATIBLE);
        assert(profiles[i]->minimum_spacing_bars == 1u);
        assert(profiles[i]->prerequisite_profile_id == 0u);
    }

    /* Both Depth profiles add undertones; Voice 2 has the more independent policy. */
    assert(v1_depth->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(v1_depth->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(v1_depth->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(v1_depth->effects[3].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(v2_depth->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(v2_depth->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(v2_depth->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(v2_depth->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(v2_depth->character_mask & SONG_GESTURE_CHARACTER_ACCUMULATIVE);

    /* Voice 1 Odd/Even is a moderate cyclical harmonic-colour gesture. */
    assert(v1_oe->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(v1_oe->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(v1_oe->character_mask & SONG_GESTURE_CHARACTER_CYCLICAL);

    /* Voice 2 Weight remains a restrained supporting-layer counterpart. */
    assert(v1_weight->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(v1_weight->effects[0].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(v1_weight->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(v2_weight->context_sensitivity == SONG_GESTURE_CONTEXT_MEDIUM);
    assert(v2_weight->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(v2_weight->effects[1].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(v2_weight->effects[3].strength == SONG_GESTURE_STRENGTH_SUBTLE);

    /* Form shapes long-cycle pulse weighting and timing behaviour, not density alone. */
    assert(rh_form->context_sensitivity == SONG_GESTURE_CONTEXT_HIGH);
    assert(rh_form->effects[0].strength == SONG_GESTURE_STRENGTH_SUBTLE);
    assert(rh_form->effects[1].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(rh_form->effects[2].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(rh_form->effects[3].strength == SONG_GESTURE_STRENGTH_MODERATE);
    assert(rh_form->character_mask & SONG_GESTURE_CHARACTER_CYCLICAL);
}

int main(void)
{
    test_catalogue_shape_and_lookup();
    test_profiles_preserve_contextual_effects();
    test_profile_lifecycle_and_role_settings();
    test_new_fx_profiles();
    test_new_spatial_fx_profiles();
    test_new_fx_profiles_9_to_12();
    test_new_fx_profiles_13_to_18();
    test_new_fx_profiles_19_to_23_and_25();
    test_new_drum_and_generator_profiles_40_to_45();
    test_new_generator_profiles_46_47_49_52();
    test_new_generator_and_voice_profiles_53_to_57_76();
    test_voice1_wave_phase_spin_tone_width_pluck_profiles();
    test_voice2_center_band_tilt_wave_phase_spin_profiles();
    test_voice2_tone_width_pluck_bloom_stride_oddeven_profiles();
    test_voice_depth_oddeven_weight_and_rhythm_form_profiles();
    test_final_rhythm_and_generator_profiles();
    test_validation_rejects_malformed_profiles();
    test_interaction_prerequisite_metadata_contract();
    puts("Song Gesture Profile 12E-C / 12E-J metadata tests passed");
    return 0;
}
