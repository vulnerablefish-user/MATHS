/* SPDX-License-Identifier: MPL-2.0 */
/* MATHS Stage 3A: one-shot mono IMA ADPCM playback. The decoder/cache design
 * is adapted selectively from LOOM-8 app/dsp/sample.c (MPL-2.0;
 * Copyright (C) 2026 Charles Vestal). */
#define MANIFOLD_DSP_UNIT
#include "synth.h"
#include <string.h>

static const int16_t MATHS_IMA_STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
    598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878,
    2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767
};
static const int8_t MATHS_IMA_INDEX[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static uint16_t sample_playback_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
}

static int16_t sample_playback_ima(uint8_t code, int32_t *predictor, int32_t *index)
{
    int32_t step = MATHS_IMA_STEP[*index];
    int32_t delta = step >> 3;
    if (code & 4u) delta += step;
    if (code & 2u) delta += step >> 1;
    if (code & 1u) delta += step >> 2;
    *predictor = (code & 8u) ? *predictor - delta : *predictor + delta;
    if (*predictor > 32767) *predictor = 32767;
    if (*predictor < -32768) *predictor = -32768;
    *index += MATHS_IMA_INDEX[code & 7u];
    if (*index < 0) *index = 0;
    if (*index > 88) *index = 88;
    return (int16_t)*predictor;
}

/* Fill one 32-sample window plus its interpolation neighbour. Sequential
 * windows continue from the cached IMA state; jumps restart at a checkpoint.
 * Keep this decoder in XIP flash: the audio loop may call flash code, and
 * preserving the scarce .c1_text allocation is more important than a RAM copy. */
static int sample_playback_cache_fill(MathsSamplePlayback *p, uint32_t window)
{
    uint8_t checkpoint[4];
    uint8_t packed[17];
    uint32_t block, skip, count, bytes, i;
    int32_t predictor, index;
    maths_sample_playback_cache_t *c = &p->cache;

    if (c->valid && c->slot == p->slot && c->window == window)
        return 1;

    count = p->entry.sample_count - window;
    if (count > MATHS_SAMPLE_PLAYBACK_CACHE_SAMPLES)
        count = MATHS_SAMPLE_PLAYBACK_CACHE_SAMPLES;

    if (c->valid && c->slot == p->slot &&
        c->window + MATHS_SAMPLE_PLAYBACK_WINDOW == window) {
        /* The previous window's final sample is this window's first. */
        predictor = c->predictor;
        index = c->index;
        c->pcm[0] = c->pcm[MATHS_SAMPLE_PLAYBACK_WINDOW];
        bytes = count > 1u ? (count + 1u) / 2u : 0u;
        if (bytes && !maths_sample_bank_read(p->entry.adpcm_offset + window / 2u,
                                             packed, bytes))
            return 0;
        for (i = 1u; i < count; ++i) {
            uint8_t code = (uint8_t)((packed[i >> 1] >> ((i & 1u) * 4u)) & 15u);
            c->pcm[i] = sample_playback_ima(code, &predictor, &index);
        }
    } else {
        block = window & ~(MATHS_SAMPLE_CHECKPOINT_INTERVAL - 1u);
        skip = window - block;
        if (!maths_sample_bank_read(p->entry.checkpoint_offset +
                                    (block / MATHS_SAMPLE_CHECKPOINT_INTERVAL) * 4u,
                                    checkpoint, sizeof checkpoint))
            return 0;
        predictor = (int16_t)sample_playback_rd16(checkpoint);
        index = sample_playback_rd16(checkpoint + 2u);
        if (index > 88)
            return 0;
        /* A jump can skip at most 96 samples. Decode that prefix in 32-sample
         * pieces so the audio stack never needs a 65-byte compressed buffer. */
        for (i = 0u; i < skip; ) {
            uint32_t chunk = skip - i, k;
            if (chunk > MATHS_SAMPLE_PLAYBACK_WINDOW)
                chunk = MATHS_SAMPLE_PLAYBACK_WINDOW;
            bytes = chunk / 2u; /* skip and each chunk are multiples of 32 */
            if (!maths_sample_bank_read(p->entry.adpcm_offset + (block + i) / 2u,
                                        packed, bytes))
                return 0;
            for (k = 0u; k < chunk; ++k) {
                uint8_t code = (uint8_t)((packed[k >> 1] >> ((k & 1u) * 4u)) & 15u);
                (void)sample_playback_ima(code, &predictor, &index);
            }
            i += chunk;
        }
        bytes = (count + 1u) / 2u;
        if (bytes > sizeof packed ||
            !maths_sample_bank_read(p->entry.adpcm_offset + window / 2u,
                                    packed, bytes))
            return 0;
        for (i = 0u; i < count; ++i) {
            uint8_t code = (uint8_t)((packed[i >> 1] >> ((i & 1u) * 4u)) & 15u);
            c->pcm[i] = sample_playback_ima(code, &predictor, &index);
        }
    }

    for (i = count; i < MATHS_SAMPLE_PLAYBACK_CACHE_SAMPLES; ++i)
        c->pcm[i] = 0;
    c->window = window;
    c->slot = p->slot;
    c->predictor = (int16_t)predictor;
    c->index = (uint8_t)index;
    c->valid = 1u;
    return 1;
}

void maths_sample_playback_init(MathsSamplePlayback *p)
{
    if (!p)
        return;
    memset(p, 0, sizeof *p);
    p->cache.window = 0xFFFFFFFFu;
    p->cache.slot = 0xFFFFFFFFu;
}

void maths_sample_playback_stop(MathsSamplePlayback *p)
{
    if (!p)
        return;
    p->active = 0u;
    p->delay = 0u;
    p->cache.valid = 0u;
}

void maths_sample_playback_trigger(MathsSamplePlayback *p, uint8_t slot,
                                   float velocity, int delay,
                                   int16_t pitch_cents, float level)
{
    if (!p)
        return;
    maths_sample_playback_stop(p);
    if (slot >= MATHS_SAMPLE_BANK_SLOTS ||
        !maths_sample_bank_get(slot, &p->entry) ||
        !p->entry.sample_count || !p->entry.sample_rate)
        return;

    if (velocity < 0.f) velocity = 0.f;
    if (velocity > 1.f) velocity = 1.f;
    if (level < 0.f) level = 0.f;
    if (level > 1.f) level = 1.f;
    if (pitch_cents < -2400) pitch_cents = -2400;
    if (pitch_cents > 2400) pitch_cents = 2400;
    if (delay < 0) delay = 0;
    if (delay >= SUB) delay = SUB - 1;

    p->slot = slot;
    p->position = 0.f;
    p->increment = ((float)p->entry.sample_rate / SR) *
                   powf(2.f, (float)pitch_cents / 1200.f);
    p->gain = velocity * level;
    p->delay = (uint32_t)delay;
    p->active = (uint8_t)(p->increment > 0.f && p->gain > 0.f);
    p->cache.valid = 0u;
}

void maths_sample_playback_mix(MathsSamplePlayback *p,
                                       float *left, float *right,
                                       float *drum_left, float *drum_right, int n)
{
    int i;
    if (!p || !p->active || !left || !right || n <= 0)
        return;

    for (i = 0; i < n; ++i) {
        uint32_t sample_index, window, offset;
        float fraction, a, b, value;
        if (p->delay) {
            --p->delay;
            continue;
        }
        if (p->position >= (float)p->entry.sample_count) {
            p->active = 0u;
            break;
        }
        sample_index = (uint32_t)p->position;
        window = sample_index & ~(MATHS_SAMPLE_PLAYBACK_WINDOW - 1u);
        if (!sample_playback_cache_fill(p, window)) {
            p->active = 0u;
            break;
        }
        offset = sample_index - p->cache.window;
        if (offset >= MATHS_SAMPLE_PLAYBACK_WINDOW) {
            p->active = 0u;
            break;
        }
        fraction = p->position - (float)sample_index;
        a = (float)p->cache.pcm[offset];
        b = (float)p->cache.pcm[offset + 1u];
        value = (a + (b - a) * fraction) * (1.f / 32768.f) * p->gain;
        left[i] += value;
        right[i] += value;
        if (drum_left) drum_left[i] += value;
        if (drum_right) drum_right[i] += value;
        p->position += p->increment;
    }
}
