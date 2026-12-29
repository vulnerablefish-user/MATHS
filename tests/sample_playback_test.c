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
static uint8_t bank_data[8192u];
static int bank_ready;
static unsigned checkpoint_read_count;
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
    if (!bank_ready || slot > 3u || !entry) return 0;
    *entry = bank_entry;
    return 1;
}
int maths_sample_bank_read(uint32_t offset, uint8_t *dst, uint32_t length)
{
    if (!bank_ready || !dst || offset > sizeof bank_data ||
        length > sizeof bank_data - offset) return 0;
    if (offset < bank_entry.adpcm_offset) checkpoint_read_count++;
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
    bank_entry.encoding = 0u;
    bank_entry.block_align = 0u;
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

#define NATIVE_BLOCK_ALIGN 64u
#define NATIVE_SAMPLES_PER_BLOCK (((NATIVE_BLOCK_ALIGN - 4u) * 2u) + 1u)
#define NATIVE_BLOCK_COUNT 3u
#define NATIVE_SAMPLE_COUNT (NATIVE_SAMPLES_PER_BLOCK * NATIVE_BLOCK_COUNT)
#define NATIVE_CHECKPOINT_COUNT ((NATIVE_SAMPLE_COUNT + 127u) / 128u)
#define NATIVE_CHECKPOINT_OFFSET 0u
#define NATIVE_ADPCM_OFFSET (NATIVE_CHECKPOINT_COUNT * 4u)
static int16_t native_reference[NATIVE_SAMPLE_COUNT];

static void install_native_ima_sample(void)
{
    uint32_t block, local, global = 0u;
    int32_t predictor = 0, index = 0;
    memset(bank_data, 0, sizeof bank_data);
    memset(&bank_entry, 0, sizeof bank_entry);
    bank_entry.sample_count = NATIVE_SAMPLE_COUNT;
    bank_entry.sample_rate = 44100u;
    bank_entry.root_note = 60u;
    bank_entry.encoding = MATHS_SAMPLE_ENTRY_FLAG_NATIVE_IMA_WAV;
    bank_entry.block_align = NATIVE_BLOCK_ALIGN;
    bank_entry.checkpoint_offset = NATIVE_CHECKPOINT_OFFSET;
    bank_entry.adpcm_offset = NATIVE_ADPCM_OFFSET;

    for (block = 0u; block < NATIVE_BLOCK_COUNT; ++block) {
        uint32_t base = NATIVE_ADPCM_OFFSET + block * NATIVE_BLOCK_ALIGN;
        predictor = -12000 + (int32_t)block * 9000;
        index = 12 + (int32_t)block * 7;
        bank_data[base] = (uint8_t)predictor;
        bank_data[base + 1u] = (uint8_t)((uint32_t)predictor >> 8);
        bank_data[base + 2u] = (uint8_t)index;
        bank_data[base + 3u] = 0u;
        for (local = 0u; local < NATIVE_BLOCK_ALIGN - 4u; ++local)
            bank_data[base + 4u + local] = (uint8_t)(local * 37u + block * 53u + 0x96u);
        for (local = 0u; local < NATIVE_SAMPLES_PER_BLOCK; ++local, ++global) {
            uint32_t ck;
            if (local == 0u) {
                predictor = (int16_t)((uint16_t)bank_data[base] |
                                      (uint16_t)bank_data[base + 1u] << 8);
                index = bank_data[base + 2u];
            }
            if ((global & 127u) == 0u) {
                ck = (uint32_t)(uint16_t)predictor | ((uint32_t)(uint16_t)index << 16);
                bank_data[NATIVE_CHECKPOINT_OFFSET + (global / 128u) * 4u] = (uint8_t)ck;
                bank_data[NATIVE_CHECKPOINT_OFFSET + (global / 128u) * 4u + 1u] = (uint8_t)(ck >> 8);
                bank_data[NATIVE_CHECKPOINT_OFFSET + (global / 128u) * 4u + 2u] = (uint8_t)(ck >> 16);
                bank_data[NATIVE_CHECKPOINT_OFFSET + (global / 128u) * 4u + 3u] = (uint8_t)(ck >> 24);
            }
            if (local == 0u) {
                native_reference[global] = (int16_t)predictor;
            } else {
                uint32_t nibble = local - 1u;
                uint8_t packed = bank_data[base + 4u + nibble / 2u];
                uint8_t code = (uint8_t)((packed >> ((nibble & 1u) * 4u)) & 15u);
                native_reference[global] = ref_decode(code, &predictor, &index);
            }
        }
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
    maths_sample_playback_cache_t cache;
    float left[140] = {0}, right[140] = {0};
    static const uint32_t probes[] = {0u, 1u, 31u, 32u, 63u, 64u, 95u, 96u, 127u, 128u, 129u, 139u};
    unsigned k;
    install_test_sample(TEST_SAMPLES, 44100u);
    maths_sample_playback_cache_init(&cache);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    assert(p.active);
    maths_sample_playback_mix(&p, &cache, left, right, 0, 0, 140);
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
    maths_sample_playback_cache_t cache;
    float left[1] = {0}, right[1] = {0};
    install_test_sample(TEST_SAMPLES, 44100u);
    maths_sample_playback_cache_init(&cache);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    p.position = 128.f;             /* force a non-sequential checkpoint refill */
    cache.valid = 0u;
    maths_sample_playback_mix(&p, &cache, left, right, 0, 0, 1);
    expect_near(left[0], (float)reference_samples[128] / 32768.f);
}

static void test_start_end_trim(void)
{
    MathsSamplePlayback p;
    maths_sample_playback_cache_t cache;
    float left[4] = {0}, right[4] = {0};
    uint32_t first;
    install_test_sample(TEST_SAMPLES, 44100u);
    maths_sample_playback_cache_init(&cache);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f, 16384u, 32768u);
    assert(p.active);
    first = (uint32_t)p.position;
    assert(first >= 74u && first <= 75u);
    assert(p.entry.sample_count >= 149u && p.entry.sample_count <= 151u);
    maths_sample_playback_mix(&p, &cache, left, right, 0, 0, 4);
    expect_near(left[0], (float)reference_samples[first] / 32768.f);
    expect_near(left[1], (float)reference_samples[first + 1u] / 32768.f);
}

static void test_fractional_pitch_interpolation_and_stem_mix(void)
{
    MathsSamplePlayback p;
    maths_sample_playback_cache_t cache;
    float left[4] = {0}, right[4] = {0}, drum_l[4] = {0}, drum_r[4] = {0};
    float s0, s1, s2;
    install_test_sample(TEST_SAMPLES, 22050u);
    maths_sample_playback_cache_init(&cache);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    assert(p.increment > 0.499f && p.increment < 0.501f);
    maths_sample_playback_mix(&p, &cache, left, right, drum_l, drum_r, 4);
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

    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 1200, 1.f, 0u, 0xFFFFu);
    assert(p.increment > 0.999f && p.increment < 1.001f);
}

static void test_sample_lane_filters(void)
{
    MathsSamplePlayback dry, wet;
    maths_sample_playback_cache_t dry_cache, wet_cache;
    float dry_l[64] = {0}, dry_r[64] = {0};
    float wet_l[64] = {0}, wet_r[64] = {0};
    float stem_l[64] = {0}, stem_r[64] = {0};
    float difference = 0.f;
    float hpf_state, lpf_state;
    unsigned i;

    install_test_sample(TEST_SAMPLES, 44100u);
    maths_sample_playback_cache_init(&dry_cache);
    maths_sample_playback_cache_init(&wet_cache);
    maths_sample_playback_init(&dry);
    maths_sample_playback_init(&wet);
    maths_sample_playback_set_filter(&wet, 48u, 96u);
    assert(wet.hpf_enabled && wet.lpf_enabled);
    assert(isfinite(wet.hpf_b0) && isfinite(wet.hpf_a2));
    assert(isfinite(wet.lpf_b0) && isfinite(wet.lpf_a2));
    assert(wet.hpf_a2 > 0.f && wet.hpf_a2 < 1.f);
    assert(wet.lpf_a2 > 0.f && wet.lpf_a2 < 1.f);

    maths_sample_playback_trigger(&dry, 0u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    maths_sample_playback_trigger(&wet, 1u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    maths_sample_playback_mix(&dry, &dry_cache, dry_l, dry_r, 0, 0, 64);
    maths_sample_playback_mix(&wet, &wet_cache, wet_l, wet_r, stem_l, stem_r, 64);
    for (i = 0u; i < 64u; ++i) {
        difference += fabsf(wet_l[i] - dry_l[i]);
        expect_near(wet_r[i], wet_l[i]);
        expect_near(stem_l[i], wet_l[i]);
        expect_near(stem_r[i], wet_l[i]);
        assert(isfinite(wet_l[i]));
    }
    assert(difference > 0.001f);
    hpf_state = wet.hpf_z1;
    lpf_state = wet.lpf_z1;
    assert(hpf_state != 0.f || wet.hpf_z2 != 0.f);
    assert(lpf_state != 0.f || wet.lpf_z2 != 0.f);
    maths_sample_playback_set_filter(&wet, 48u, 96u);
    expect_near(wet.hpf_z1, hpf_state); /* same values do not rebuild/reset coefficients */
    expect_near(wet.lpf_z1, lpf_state);
    maths_sample_playback_set_filter(&wet, 49u, 96u);
    assert(wet.hpf_z1 == 0.f && wet.hpf_z2 == 0.f);
    expect_near(wet.lpf_z1, lpf_state); /* changing HPF leaves LPF state independent */

    /* Zero is a true bypass; it must return to the decoder's unfiltered output. */
    maths_sample_playback_set_filter(&wet, 0u, 0u);
    assert(!wet.hpf_enabled && !wet.lpf_enabled);
    memset(wet_l, 0, sizeof wet_l);
    memset(wet_r, 0, sizeof wet_r);
    memset(stem_l, 0, sizeof stem_l);
    memset(stem_r, 0, sizeof stem_r);
    maths_sample_playback_trigger(&wet, 1u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    maths_sample_playback_mix(&wet, &wet_cache, wet_l, wet_r, stem_l, stem_r, 64);
    for (i = 0u; i < 64u; ++i)
        expect_near(wet_l[i], dry_l[i]);
}

static void test_four_lane_filter_state_isolation(void)
{
    MathsSamplePlayback lane[4];
    maths_sample_playback_cache_t cache;
    float left[4][64] = {{0}};
    float right[4][64] = {{0}};
    static const uint8_t cutoff[4] = {16u, 32u, 48u, 64u};
    unsigned i, j;

    install_test_sample(TEST_SAMPLES, 44100u);
    maths_sample_playback_cache_init(&cache);
    for (i = 0u; i < 4u; ++i) {
        maths_sample_playback_init(&lane[i]);
        maths_sample_playback_set_filter(&lane[i], cutoff[i], 0u);
        maths_sample_playback_trigger(&lane[i], (uint8_t)i, 1.f, 0, 0, 1.f,
                                      0u, 0xFFFFu);
        maths_sample_playback_mix(&lane[i], &cache, left[i], right[i], 0, 0, 64);
        assert(lane[i].hpf_enabled && !lane[i].lpf_enabled);
        assert(lane[i].hpf_z1 != 0.f || lane[i].hpf_z2 != 0.f);
    }
    for (i = 0u; i < 4u; ++i) {
        for (j = i + 1u; j < 4u; ++j) {
            assert(lane[i].hpf_z1 != lane[j].hpf_z1 ||
                   lane[i].hpf_z2 != lane[j].hpf_z2);
            assert(left[i][20] != left[j][20]);
        }
    }
}

static void test_filter_coefficient_table_and_updates(void)
{
    MathsSamplePlayback p;
    unsigned value;
    maths_sample_playback_init(&p);
    for (value = 1u; value <= 127u; ++value) {
        maths_sample_playback_set_filter(&p, (uint8_t)value, (uint8_t)value);
        assert(p.hpf_enabled && p.lpf_enabled);
        assert(isfinite(p.hpf_b0) && isfinite(p.hpf_b1));
        assert(isfinite(p.hpf_a1) && isfinite(p.hpf_a2));
        assert(isfinite(p.lpf_b0) && isfinite(p.lpf_b1));
        assert(isfinite(p.lpf_a1) && isfinite(p.lpf_a2));
        assert(p.hpf_a2 > -1.f && p.hpf_a2 < 1.f);
        assert(p.lpf_a2 > -1.f && p.lpf_a2 < 1.f);
    }
    p.hpf_z1 = 0.25f; p.hpf_z2 = -0.5f;
    p.lpf_z1 = 0.75f; p.lpf_z2 = -0.125f;
    maths_sample_playback_set_filter(&p, 127u, 127u);
    assert(p.hpf_z1 == 0.25f && p.hpf_z2 == -0.5f);
    assert(p.lpf_z1 == 0.75f && p.lpf_z2 == -0.125f);
    maths_sample_playback_set_filter(&p, 126u, 127u);
    assert(p.hpf_z1 == 0.f && p.hpf_z2 == 0.f);
    assert(p.lpf_z1 == 0.75f && p.lpf_z2 == -0.125f);
    maths_sample_playback_set_filter(&p, 0u, 0u);
    assert(!p.hpf_enabled && !p.lpf_enabled);
}

static void test_delay_retrigger_and_one_shot_end(void)
{
    MathsSamplePlayback p;
    maths_sample_playback_cache_t cache;
    float left[20] = {0}, right[20] = {0};
    float first;
    install_test_sample(8u, 44100u);
    maths_sample_playback_cache_init(&cache);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 3, 0, 1.f, 0u, 0xFFFFu);
    maths_sample_playback_mix(&p, &cache, left, right, 0, 0, 5);
    assert(left[0] == 0.f && left[1] == 0.f && left[2] == 0.f);
    expect_near(left[3], (float)reference_samples[0] / 32768.f);
    first = left[3];
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    memset(left, 0, sizeof left);
    memset(right, 0, sizeof right);
    maths_sample_playback_mix(&p, &cache, left, right, 0, 0, 1);
    expect_near(left[0], first);
    memset(left, 0, sizeof left);
    memset(right, 0, sizeof right);
    maths_sample_playback_mix(&p, &cache, left, right, 0, 0, 20);
    assert(!p.active);
    for (int i = 7; i < 20; ++i) assert(left[i] == 0.f);
}


static void test_four_simultaneous_lanes_share_cache(void)
{
    MathsSamplePlayback kick, snare, hat, tom;
    maths_sample_playback_cache_t cache;
    float left[128] = {0}, right[128] = {0};
    float drum_l[128] = {0}, drum_r[128] = {0};
    uint32_t i;

    install_test_sample(TEST_SAMPLES, 44100u);
    maths_sample_playback_cache_init(&cache);
    maths_sample_playback_init(&kick);
    maths_sample_playback_init(&snare);
    maths_sample_playback_init(&hat);
    maths_sample_playback_init(&tom);
    maths_sample_playback_trigger(&kick, 0u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    maths_sample_playback_trigger(&snare, 1u, 0.5f, 0, 0, 1.f, 0u, 0xFFFFu);
    maths_sample_playback_trigger(&hat, 2u, 0.25f, 0, 0, 1.f, 0u, 0xFFFFu);
    maths_sample_playback_trigger(&tom, 3u, 0.125f, 0, 0, 1.f, 0u, 0xFFFFu);
    assert(kick.active && snare.active && hat.active && tom.active);

    maths_sample_playback_mix(&kick, &cache, left, right, drum_l, drum_r, 64);
    maths_sample_playback_mix(&snare, &cache, left, right, drum_l, drum_r, 64);
    maths_sample_playback_mix(&hat, &cache, left, right, drum_l, drum_r, 64);
    maths_sample_playback_mix(&tom, &cache, left, right, drum_l, drum_r, 64);
    for (i = 0u; i < 64u; ++i) {
        float expected = 1.875f * (float)reference_samples[i] / 32768.f;
        expect_near(left[i], expected);
        expect_near(right[i], expected);
        expect_near(drum_l[i], expected);
        expect_near(drum_r[i], expected);
    }

    /* Restarting kick must not steal any of the three continuing decoder states. */
    checkpoint_read_count = 0u;
    maths_sample_playback_trigger(&kick, 0u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    maths_sample_playback_mix(&kick, &cache, left + 64, right + 64,
                              drum_l + 64, drum_r + 64, 64);
    maths_sample_playback_mix(&snare, &cache, left + 64, right + 64,
                              drum_l + 64, drum_r + 64, 64);
    maths_sample_playback_mix(&hat, &cache, left + 64, right + 64,
                              drum_l + 64, drum_r + 64, 64);
    maths_sample_playback_mix(&tom, &cache, left + 64, right + 64,
                              drum_l + 64, drum_r + 64, 64);
    assert(checkpoint_read_count == 1u); /* only restarted kick needs a checkpoint */
    for (i = 64u; i < 128u; ++i) {
        float expected = ((float)reference_samples[i - 64u] +
                          0.875f * (float)reference_samples[i]) / 32768.f;
        expect_near(left[i], expected);
        expect_near(right[i], expected);
        expect_near(drum_l[i], expected);
        expect_near(drum_r[i], expected);
    }
}

static void test_native_ima_blocks_reset_and_seek(void)
{
    MathsSamplePlayback p;
    maths_sample_playback_cache_t cache;
    float left[260] = {0}, right[260] = {0};
    uint32_t i;
    install_native_ima_sample();
    maths_sample_playback_cache_init(&cache);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    assert(p.active);
    maths_sample_playback_mix(&p, &cache, left, right, 0, 0, 260);
    for (i = 0u; i < 260u; ++i) {
        expect_near(left[i], (float)native_reference[i] / 32768.f);
        expect_near(right[i], left[i]);
    }

    /* A nonsequential seek starts from the preceding 128-sample checkpoint
     * and crosses a WAV block reset before producing the requested sample. */
    memset(left, 0, sizeof left);
    memset(right, 0, sizeof right);
    p.position = 250.f;
    p.decoder_valid = 0u;
    cache.valid = 0u;
    maths_sample_playback_mix(&p, &cache, left, right, 0, 0, 1);
    expect_near(left[0], (float)native_reference[250] / 32768.f);
}

static void test_missing_bank_is_silent(void)
{
    MathsSamplePlayback p;
    maths_sample_playback_cache_t cache;
    float left[4] = {0}, right[4] = {0};
    bank_ready = 0;
    maths_sample_playback_cache_init(&cache);
    maths_sample_playback_init(&p);
    maths_sample_playback_trigger(&p, 0u, 1.f, 0, 0, 1.f, 0u, 0xFFFFu);
    assert(!p.active);
    maths_sample_playback_mix(&p, &cache, left, right, 0, 0, 4);
    for (int i = 0; i < 4; ++i) assert(left[i] == 0.f && right[i] == 0.f);
}

int main(void)
{
    test_decoder_and_cache_windows();
    test_checkpoint_seek();
    test_start_end_trim();
    test_fractional_pitch_interpolation_and_stem_mix();
    test_sample_lane_filters();
    test_four_lane_filter_state_isolation();
    test_filter_coefficient_table_and_updates();
    test_delay_retrigger_and_one_shot_end();
    test_four_simultaneous_lanes_share_cache();
    test_native_ima_blocks_reset_and_seek();
    test_missing_bank_is_silent();
    puts("MATHS sample playback Stage 4B filters: OK");
    return 0;
}
