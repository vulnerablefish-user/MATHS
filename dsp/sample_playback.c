/* SPDX-License-Identifier: MPL-2.0 */
/* MATHS Stage 3A: one-shot mono IMA ADPCM playback. The decoder/cache design
 * is adapted selectively from LOOM-8 app/dsp/sample.c (MPL-2.0;
 * Copyright (C) 2026 Charles Vestal). */
#define MANIFOLD_DSP_UNIT
#include "synth.h"
#include "sample_config.h"
#include "sample_filter_coeffs.h"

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

/* Select precomputed Butterworth coefficients. This may run in the audio
 * interrupt when controls or a patch change, so it performs table copies only. */
void maths_sample_playback_set_filter(MathsSamplePlayback *p,
                                      uint8_t low_cut, uint8_t high_cut)
{
    const maths_sample_filter_coeff_t *c;
    if (!p) return;
    if (low_cut > MATHS_SAMPLE_CUTOFF_MAX) low_cut = MATHS_SAMPLE_CUTOFF_MAX;
    if (high_cut > MATHS_SAMPLE_CUTOFF_MAX) high_cut = MATHS_SAMPLE_CUTOFF_MAX;
    if (p->low_cut != low_cut) {
        if (low_cut) {
            c = &MATHS_SAMPLE_HPF_COEFFS[low_cut - 1u];
            p->hpf_b0 = c->b0; p->hpf_b1 = c->b1; p->hpf_b2 = c->b0;
            p->hpf_a1 = c->a1; p->hpf_a2 = c->a2;
        }
        p->low_cut = low_cut;
        p->hpf_enabled = (uint8_t)(low_cut != 0u);
        p->hpf_z1 = p->hpf_z2 = 0.f;
    }
    if (p->high_cut != high_cut) {
        if (high_cut) {
            c = &MATHS_SAMPLE_LPF_COEFFS[high_cut - 1u];
            p->lpf_b0 = c->b0; p->lpf_b1 = c->b1; p->lpf_b2 = c->b0;
            p->lpf_a1 = c->a1; p->lpf_a2 = c->a2;
        }
        p->high_cut = high_cut;
        p->lpf_enabled = (uint8_t)(high_cut != 0u);
        p->lpf_z1 = p->lpf_z2 = 0.f;
    }
}

static float sample_playback_filter(MathsSamplePlayback *p, float x)
{
    if (p->hpf_enabled) {
        float y = p->hpf_b0 * x + p->hpf_z1;
        p->hpf_z1 = p->hpf_b1 * x - p->hpf_a1 * y + p->hpf_z2;
        p->hpf_z2 = p->hpf_b2 * x - p->hpf_a2 * y;
        x = y;
    }
    if (p->lpf_enabled) {
        float y = p->lpf_b0 * x + p->lpf_z1;
        p->lpf_z1 = p->lpf_b1 * x - p->lpf_a1 * y + p->lpf_z2;
        p->lpf_z2 = p->lpf_b2 * x - p->lpf_a2 * y;
        x = y;
    }
    return x;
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

/* Decode a range of native Microsoft IMA WAV samples. Checkpoints store the
 * predictor/index state immediately before the sample at their global index.
 * In each mono WAV block, sample zero is the header predictor; subsequent
 * samples consume low-nibble-first codes beginning at byte four. */
static int sample_playback_native_range(MathsSamplePlayback *p, uint32_t first,
                                        uint32_t count, int32_t *predictor,
                                        int32_t *index, int16_t *output,
                                        uint8_t *packed)
{
    uint32_t block_align = p->entry.block_align & 0x7FFFu;
    uint32_t samples_per_block = (block_align - 4u) * 2u + 1u;
    while (count) {
        uint32_t block = first / samples_per_block;
        uint32_t local = first - block * samples_per_block;
        uint32_t block_offset = p->entry.adpcm_offset + block * block_align;
        if (local == 0u) {
            uint8_t header[4];
            if (!maths_sample_bank_read(block_offset, header, sizeof header))
                return 0;
            *predictor = (int16_t)sample_playback_rd16(header);
            *index = header[2];
            if (*index > 88 || header[3] != 0u)
                return 0;
            if (output)
                *output++ = (int16_t)*predictor;
            ++first;
            --count;
            continue;
        }
        {
            uint32_t run = samples_per_block - local;
            uint32_t nibble = local - 1u;
            uint32_t phase = nibble & 1u;
            uint32_t bytes, i;
            if (run > count)
                run = count;
            if (run > MATHS_SAMPLE_PLAYBACK_WINDOW)
                run = MATHS_SAMPLE_PLAYBACK_WINDOW;
            bytes = (phase + run + 1u) / 2u;
            if (bytes > 17u ||
                !maths_sample_bank_read(block_offset + 4u + nibble / 2u,
                                        packed, bytes))
                return 0;
            for (i = 0u; i < run; ++i) {
                uint32_t at = phase + i;
                uint8_t code = (uint8_t)((packed[at >> 1] >> ((at & 1u) * 4u)) & 15u);
                int16_t sample = sample_playback_ima(code, predictor, index);
                if (output)
                    *output++ = sample;
            }
            first += run;
            count -= run;
        }
    }
    return 1;
}

/* Fill one 32-sample window plus its interpolation neighbour. Sequential
 * windows continue from the cached IMA state; jumps restart at a checkpoint.
 * Keep this decoder in XIP flash: the audio loop may call flash code, and
 * preserving the scarce .c1_text allocation is more important than a RAM copy. */
static int sample_playback_cache_fill(MathsSamplePlayback *p,
                                      maths_sample_playback_cache_t *c,
                                      uint32_t window)
{
    uint8_t checkpoint[4];
    uint8_t packed[17];
    uint32_t block, skip, count, bytes, i;
    int32_t predictor, index;
    if (!c)
        return 0;

    if (c->valid && c->slot == p->slot && c->window == window)
        return 1;

    count = p->entry.sample_count - window;
    if (count > MATHS_SAMPLE_PLAYBACK_CACHE_SAMPLES)
        count = MATHS_SAMPLE_PLAYBACK_CACHE_SAMPLES;

    if (p->entry.block_align & 0x8000u) {
        if (p->decoder_valid && p->decoder_next_window == window) {
            predictor = p->decoder_predictor;
            index = p->decoder_index;
            c->pcm[0] = p->decoder_last_sample;
            if (count > 1u &&
                !sample_playback_native_range(p, window + 1u, count - 1u,
                                              &predictor, &index, c->pcm + 1u, packed))
                return 0;
        } else {
            block = window & ~(MATHS_SAMPLE_CHECKPOINT_INTERVAL - 1u);
            skip = window - block;
            if (!maths_sample_bank_read(p->entry.checkpoint_offset +
                                        (block / MATHS_SAMPLE_CHECKPOINT_INTERVAL) * 4u,
                                        checkpoint, sizeof checkpoint))
                return 0;
            predictor = (int16_t)sample_playback_rd16(checkpoint);
            index = sample_playback_rd16(checkpoint + 2u);
            if (index > 88 ||
                !sample_playback_native_range(p, block, skip, &predictor, &index, 0, packed) ||
                !sample_playback_native_range(p, window, count,
                                              &predictor, &index, c->pcm, packed))
                return 0;
        }
        goto cache_filled;
    }

    if (p->decoder_valid && p->decoder_next_window == window) {
        /* Continue this lane's IMA stream after another lane used the shared cache. */
        predictor = p->decoder_predictor;
        index = p->decoder_index;
        c->pcm[0] = p->decoder_last_sample;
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

cache_filled:
    for (i = count; i < MATHS_SAMPLE_PLAYBACK_CACHE_SAMPLES; ++i)
        c->pcm[i] = 0;
    c->window = window;
    c->slot = p->slot;
    c->predictor = (int16_t)predictor;
    c->index = (uint8_t)index;
    p->decoder_next_window = window + MATHS_SAMPLE_PLAYBACK_WINDOW;
    p->decoder_predictor = (int16_t)predictor;
    p->decoder_index = (uint8_t)index;
    p->decoder_last_sample = c->pcm[MATHS_SAMPLE_PLAYBACK_WINDOW];
    p->decoder_valid = 1u;
    c->valid = 1u;
    return 1;
}

void maths_sample_playback_cache_init(maths_sample_playback_cache_t *c)
{
    if (!c) return;
    c->window = 0xFFFFFFFFu;
    c->slot = 0xFFFFFFFFu;
    c->predictor = 0;
    c->index = 0u;
    c->valid = 0u;
}

void maths_sample_playback_init(MathsSamplePlayback *p)
{
    if (!p)
        return;
    {
        uint8_t *bytes = (uint8_t *)p;
        uint32_t i;
        for (i = 0; i < (uint32_t)sizeof *p; ++i)
            bytes[i] = 0u;
    }
    p->slot = 0xFFu;
    p->low_cut = 0xFFu;
    p->high_cut = 0xFFu;
    maths_sample_playback_set_filter(p, 0u, 0u);
}

void maths_sample_playback_stop(MathsSamplePlayback *p)
{
    if (!p)
        return;
    p->active = 0u;
    p->delay = 0u;
    p->decoder_valid = 0u;
}

void maths_sample_playback_trigger(MathsSamplePlayback *p, uint8_t slot,
                                   float velocity, int delay,
                                   int16_t pitch_cents, float level,
                                   uint16_t start, uint16_t end)
{
    maths_sample_entry_t entry;
    if (!p)
        return;
    maths_sample_playback_stop(p);
    if (slot >= MATHS_SAMPLE_BANK_SLOTS ||
        !maths_sample_bank_get(slot, &entry) ||
        !entry.sample_count || !entry.sample_rate)
        return;
    p->entry.adpcm_offset = entry.adpcm_offset;
    p->entry.checkpoint_offset = entry.checkpoint_offset;
    p->entry.sample_count = entry.sample_count;
    p->entry.sample_rate = entry.sample_rate;
    p->entry.block_align = entry.encoding == MATHS_SAMPLE_ENTRY_FLAG_NATIVE_IMA_WAV ?
                           (uint16_t)(entry.block_align | 0x8000u) : 0u;

    if (velocity < 0.f) velocity = 0.f;
    if (velocity > 1.f) velocity = 1.f;
    if (level < 0.f) level = 0.f;
    if (level > 1.f) level = 1.f;
    if (pitch_cents < -2400) pitch_cents = -2400;
    if (pitch_cents > 2400) pitch_cents = 2400;
    if (delay < 0) delay = 0;
    if (delay >= SUB) delay = SUB - 1;

    {
        uint32_t whole = entry.sample_count / 65535u;
        uint32_t remainder = entry.sample_count % 65535u;
        uint32_t first = whole * start + (remainder * start) / 65535u;
        uint32_t last = end == 0xFFFFu ? entry.sample_count :
            whole * end + (remainder * end) / 65535u;
        if (first >= entry.sample_count) first = entry.sample_count - 1u;
        if (last > entry.sample_count) last = entry.sample_count;
        if (last <= first) last = first + 1u;
        p->position = (float)first;
        p->entry.sample_count = last;
    }
    p->slot = slot;
    p->increment = ((float)p->entry.sample_rate / SR) *
                   powf(2.f, (float)pitch_cents / 1200.f);
    p->gain = velocity * level;
    p->delay = (uint32_t)delay;
    p->hpf_z1 = p->hpf_z2 = 0.f;
    p->lpf_z1 = p->lpf_z2 = 0.f;
    p->active = (uint8_t)(p->increment > 0.f && p->gain > 0.f);
}

void maths_sample_playback_mix(MathsSamplePlayback *p,
                               maths_sample_playback_cache_t *cache,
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
        if (!sample_playback_cache_fill(p, cache, window)) {
            p->active = 0u;
            break;
        }
        offset = sample_index - cache->window;
        if (offset >= MATHS_SAMPLE_PLAYBACK_WINDOW) {
            p->active = 0u;
            break;
        }
        fraction = p->position - (float)sample_index;
        a = (float)cache->pcm[offset];
        b = (float)cache->pcm[offset + 1u];
        value = (a + (b - a) * fraction) * (1.f / 32768.f);
        if (p->hpf_enabled || p->lpf_enabled)
            value = sample_playback_filter(p, value);
        value *= p->gain;
        left[i] += value;
        right[i] += value;
        if (drum_left) drum_left[i] += value;
        if (drum_right) drum_right[i] += value;
        p->position += p->increment;
    }
}
