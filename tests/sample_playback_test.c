/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sample_playback.h"

#define TEST_SAMPLES 300u
#define TEST_CHECKPOINTS ((TEST_SAMPLES + 127u) / 128u)
#define TEST_ADPCM_BYTES ((TEST_SAMPLES + 1u) / 2u)
#define TEST_ADPCM_OFFSET (TEST_CHECKPOINTS * 4u)
static uint8_t bank_data[TEST_ADPCM_OFFSET + TEST_ADPCM_BYTES];
static int bank_ready;
static maths_sample_entry_t bank_entry;
static int16_t reference_samples[TEST_SAMPLES];

static const int16_t test_step[89] = {
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,
    107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,
    876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,
    4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,
    22385,24623,27086,29794,32767
};
static const int8_t test_index[8] = {-1,-1,-1,-1,2,4,6,8};

int maths_sample_bank_ready(void) { return bank_ready; }
uint8_t maths_sample_bank_count(void) { return bank_ready ? 1u : 0u; }
int maths_sample_bank_get(uint8_t slot, maths_sample_entry_t *entry)
{
    if (!bank_ready || slot != 0u || !entry) return 0;
    *entry = bank_entry;
    return 1;
}
int maths_sample_bank_read(uint32_t offset, uint8_t *dst, uint32_t length)
{
    if (!bank_ready || !dst || offset > sizeof bank_data ||
        length > sizeof bank_data - offset) return 0;
    memcpy(dst, bank_data + offset, length);
    return 1;
}

static int16_t ref_decode(uint8_t code, int32_t *pred, int32_t *idx)
{
    int32_t step = test_step[*idx], delta = step >> 3;
    if (code & 4u) delta += step;
    if (code & 2u) delta += step >> 1;
    if (code & 1u) delta += step >> 2;
    *pred = (code & 8u) ? *pred - delta : *pred + delta;
    if (*pred > 32767) *pred = 32767;
    if (*pred < -32768) *pred = -32768;
    *idx += test_index[code & 7u];
    if (*idx < 0) *idx = 0;
    if (*idx > 88) *idx = 88;
    return (int16_t)*pred;
}

static void install_test_sample(uint32_t sample_count, uint16_t rate)
{
    uint32_t i;
    int32_t pred = 0, idx = 0;
    memset(bank_data, 0, sizeof bank_data);
    memset(&bank_entry, 0, sizeof bank_entry);
    bank_entry.sample_count = sample_count;
    bank_entry.sample_rate = rate;
    bank_entry.root_note = 60u;
    bank_entry.checkpoint_offset = 0u;
    bank_entry.adpcm_offset = TEST_ADPCM_OFFSET;
    for (i = 0u; i < sample_count; ++i) {
        uint8_t code = (uint8_t)((i * 7u + (i >> 2) + 3u) & 15u);
        if ((i & 127u) == 0u) {
            uint32_t ck = (uint32_t)(uint16_t)pred | ((uint32_t)(uint16_t)idx << 16);
            bank_data[(i / 128u) * 4u] = (uint8_t)ck;
            bank_data[(i / 128u) * 4u + 1u] = (uint8_t)(ck >> 8);
            bank_data[(i / 128u) * 4u + 2u] = (uint8_t)(ck >> 16);
            bank_data[(i / 128u) * 4u + 3u] = (uint8_t)(ck >> 24);
        }
        if ((i & 1u) == 0u)
            bank_data[TEST_ADPCM_OFFSET + i / 2u] = code;
        else
            bank_data[TEST_ADPCM_OFFSET + i / 2u] |= (uint8_t)(code << 4);
        reference_samples[i] = ref_decode(code, &pred, &idx);
    }
    bank_ready = 1;
}

static void expect_near(float actual, float expected)
{
    assert(fabsf(actual - expected) < 0.00002f);
}

static void test_decoder_and_cache_windows(void)
{
    MathsSamplePlayback p;
    float left[140] = {0}, right[140] = {0};
    static const uint32_t probes[] = {0u, 1u, 31u, 32u, 63u, 64u, 95u, 96u, 127u, 128u, 129u, 139u};
    unsigned k;
    install_test_sample(TEST_SAMPLES, 44100u);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f);
    assert(p.active);
    maths_sample_playback_mix(&p, left, right, 0, 0, 140);
    for (k = 0u; k < sizeof probes / sizeof probes[0]; ++k) {
        uint32_t i = probes[k];
        expect_near(left[i], (float)reference_samples[i] / 32768.f);
        expect_near(right[i], left[i]);
    }
    assert(p.active);
}

static void test_checkpoint_seek(void)
{
    MathsSamplePlayback p;
    float left[1] = {0}, right[1] = {0};
    install_test_sample(TEST_SAMPLES, 44100u);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f);
    p.position = 128.f;             /* force a non-sequential checkpoint refill */
    p.cache.valid = 0u;
    maths_sample_playback_mix(&p, left, right, 0, 0, 1);
    expect_near(left[0], (float)reference_samples[128] / 32768.f);
}

static void test_fractional_pitch_interpolation_and_stem_mix(void)
{
    MathsSamplePlayback p;
    float left[4] = {0}, right[4] = {0}, drum_l[4] = {0}, drum_r[4] = {0};
    float s0, s1, s2;
    install_test_sample(TEST_SAMPLES, 22050u);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f);
    assert(p.increment > 0.499f && p.increment < 0.501f);
    maths_sample_playback_mix(&p, left, right, drum_l, drum_r, 4);
    s0 = (float)reference_samples[0] / 32768.f;
    s1 = (float)reference_samples[1] / 32768.f;
    s2 = (float)reference_samples[2] / 32768.f;
    expect_near(left[0], s0);
    expect_near(left[1], (s0 + s1) * 0.5f);
    expect_near(left[2], s1);
    expect_near(left[3], (s1 + s2) * 0.5f);
    expect_near(right[1], left[1]);
    expect_near(drum_l[1], left[1]);
    expect_near(drum_r[1], left[1]);

    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 1200, 1.f);
    assert(p.increment > 0.999f && p.increment < 1.001f);
}

static void test_delay_retrigger_and_one_shot_end(void)
{
    MathsSamplePlayback p;
    float left[20] = {0}, right[20] = {0};
    float first;
    install_test_sample(8u, 44100u);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 3, 0, 1.f);
    maths_sample_playback_mix(&p, left, right, 0, 0, 5);
    assert(left[0] == 0.f && left[1] == 0.f && left[2] == 0.f);
    expect_near(left[3], (float)reference_samples[0] / 32768.f);
    first = left[3];
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f);
    memset(left, 0, sizeof left);
    memset(right, 0, sizeof right);
    maths_sample_playback_mix(&p, left, right, 0, 0, 1);
    expect_near(left[0], first);
    memset(left, 0, sizeof left);
    memset(right, 0, sizeof right);
    maths_sample_playback_mix(&p, left, right, 0, 0, 20);
    assert(!p.active);
    for (int i = 7; i < 20; ++i) assert(left[i] == 0.f);
}

static void test_missing_bank_is_silent(void)
{
    MathsSamplePlayback p;
    float left[4] = {0}, right[4] = {0};
    bank_ready = 0;
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f);
    assert(!p.active);
    maths_sample_playback_mix(&p, left, right, 0, 0, 4);
    for (int i = 0; i < 4; ++i) assert(left[i] == 0.f && right[i] == 0.f);
}

int main(void)
{
    test_decoder_and_cache_windows();
    test_checkpoint_seek();
    test_fractional_pitch_interpolation_and_stem_mix();
    test_delay_retrigger_and_one_shot_end();
    test_missing_bank_is_silent();
    puts("MATHS sample playback Stage 3A: OK");
    return 0;
}
