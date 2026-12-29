/* SPDX-License-Identifier: MPL-2.0 */
#ifndef MATHS_SAMPLE_PLAYBACK_H
#define MATHS_SAMPLE_PLAYBACK_H

#include <stdint.h>
#include "sample_bank.h"

#define MATHS_SAMPLE_PLAYBACK_WINDOW 32u
#define MATHS_SAMPLE_PLAYBACK_CACHE_SAMPLES (MATHS_SAMPLE_PLAYBACK_WINDOW + 1u)
#define MATHS_SAMPLE_KICK_SLOT 0u
#define MATHS_SAMPLE_KICK_LEVEL 0.35f
#define MATHS_SAMPLE_SNARE_SLOT 1u
#define MATHS_SAMPLE_SNARE_LEVEL 0.35f
#define MATHS_SAMPLE_HAT_SLOT 2u
#define MATHS_SAMPLE_HAT_LEVEL 0.35f


typedef struct {
    uint32_t window;              /* first decoded sample, a multiple of 32 */
    uint32_t slot;                /* cache identity; avoids stale slot reuse */
    int16_t predictor;            /* IMA state after pcm[32] */
    uint8_t index;
    uint8_t valid;
    int16_t pcm[MATHS_SAMPLE_PLAYBACK_CACHE_SAMPLES];
} maths_sample_playback_cache_t;

_Static_assert(sizeof(maths_sample_playback_cache_t) == 80u,
               "MATHS sample playback cache must remain 80 bytes");

typedef struct {
    uint32_t adpcm_offset;
    uint32_t checkpoint_offset;
    uint32_t sample_count;
    uint16_t sample_rate;
    uint16_t block_align; /* bit 15 marks native IMA WAV; low 15 bits are alignment */
} maths_sample_playback_entry_t;

_Static_assert(sizeof(maths_sample_playback_entry_t) == 16u,
               "MATHS playback entry must remain 16 bytes");

typedef struct {
    maths_sample_playback_entry_t entry;
    float position;
    float increment;
    float gain;
    uint32_t delay;
    uint32_t decoder_next_window;
    int16_t decoder_predictor;
    int16_t decoder_last_sample;
    uint8_t slot;
    uint8_t active;
    uint8_t decoder_index;
    uint8_t decoder_valid;
    uint8_t low_cut;
    uint8_t high_cut;
    uint8_t hpf_enabled;
    uint8_t lpf_enabled;
    float hpf_b0, hpf_b1, hpf_b2, hpf_a1, hpf_a2;
    float lpf_b0, lpf_b1, lpf_b2, lpf_a1, lpf_a2;
    float hpf_z1, hpf_z2;
    float lpf_z1, lpf_z2;
} MathsSamplePlayback;

_Static_assert(sizeof(MathsSamplePlayback) == 104u,
               "MATHS per-lane playback state must remain 104 bytes");

void maths_sample_playback_cache_init(maths_sample_playback_cache_t *cache);
void maths_sample_playback_init(MathsSamplePlayback *playback);
void maths_sample_playback_stop(MathsSamplePlayback *playback);
void maths_sample_playback_set_filter(MathsSamplePlayback *playback,
                                      uint8_t low_cut, uint8_t high_cut);
void maths_sample_playback_trigger(MathsSamplePlayback *playback, uint8_t slot,
                                   float velocity, int delay,
                                   int16_t pitch_cents, float level,
                                   uint16_t start, uint16_t end);
void maths_sample_playback_mix(MathsSamplePlayback *playback,
                               maths_sample_playback_cache_t *cache,
                               float *left, float *right,
                               float *drum_left, float *drum_right, int n);

#endif
