/* SPDX-License-Identifier: MPL-2.0 */
#ifndef MATHS_SAMPLE_PLAYBACK_H
#define MATHS_SAMPLE_PLAYBACK_H

#include <stdint.h>
#include "sample_bank.h"

#define MATHS_SAMPLE_PLAYBACK_WINDOW 32u
#define MATHS_SAMPLE_PLAYBACK_CACHE_SAMPLES (MATHS_SAMPLE_PLAYBACK_WINDOW + 1u)
#define MATHS_SAMPLE_KICK_SLOT 0u
#define MATHS_SAMPLE_KICK_LEVEL 0.35f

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
    maths_sample_entry_t entry;
    maths_sample_playback_cache_t cache;
    float position;
    float increment;
    float gain;
    uint32_t delay;
    uint8_t slot;
    uint8_t active;
    uint8_t reserved[2];
} MathsSamplePlayback;

_Static_assert(sizeof(MathsSamplePlayback) == 128u,
               "MATHS single-lane playback state must remain 128 bytes");

void maths_sample_playback_init(MathsSamplePlayback *playback);
void maths_sample_playback_stop(MathsSamplePlayback *playback);
void maths_sample_playback_trigger(MathsSamplePlayback *playback, uint8_t slot,
                                   float velocity, int delay,
                                   int16_t pitch_cents, float level);
void maths_sample_playback_mix(MathsSamplePlayback *playback,
                               float *left, float *right,
                               float *drum_left, float *drum_right, int n);

#endif
