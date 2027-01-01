/* Host tests for the MSP1 v5 Song Project container and v3/v4 compatibility. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../song_project.h"
#include "../song_director_settings.h"

static void fill_section(song_project_section_t *s, unsigned start, unsigned length,
                         unsigned scene, unsigned role)
{
    memset(s, 0, sizeof(*s));
    s->start_bar = (uint8_t)start;
    s->length_bars = (uint8_t)length;
    s->scene = (uint8_t)scene;
    s->role = (uint8_t)role;
    s->objectives = 0xE4u;
}

static void fill_project(song_project_t *p, unsigned pages)
{
    unsigned i;
    memset(p, 0, sizeof(*p));
    p->source_slot = 63u;
    p->source_fingerprint = 0x1234ABCDu;
    p->seed = 0xDEADBEEFu;
    p->page_count = (uint8_t)pages;
    p->revision = 7u;
    p->archetype = 2u;
    p->strategy = 3u;
    p->generation_options = 0x5Au;
    p->planner_version = 0x0102u;
    p->generation_stream_seed = 0x11112222u;
    p->structural_stream_seed = 0x33334444u;
    p->gesture_stream_seed = 0x55556666u;
    p->blueprint_revision = 9u;
    p->muted_families = SONG_PROJECT_FAMILY_FX | SONG_PROJECT_FAMILY_VOICE2;
    p->mute_all = 0u;
    p->activity_level = SONG_PROJECT_ACTIVITY_MODERATE;
    maths_sample_config_defaults(&p->sample_config);
    p->sample_config.lane[0].slot = 3u;
    p->sample_config.lane[0].level = 96u;
    p->sample_config.lane[0].pitch_cents = -700;
    p->sample_config.lane[0].start = 1200u;
    p->sample_config.lane[0].end = 60000u;
    p->generated_section_count = 2u;
    p->section_count = 3u;
    fill_section(&p->generated_sections[0], 0u, 8u, 0u, 1u);
    fill_section(&p->generated_sections[1], 8u, 8u, 1u, 2u);
    fill_section(&p->sections[0], 0u, 4u, 0u, 1u);
    fill_section(&p->sections[1], 4u, 6u, 1u, 2u);
    fill_section(&p->sections[2], 10u, 8u, 2u, 3u);
    p->sections[1].flags = SONG_PROJECT_SECTION_LOCKED;
    for (i = 0; i < pages; ++i) {
        p->pages[i].scene = (uint8_t)(i % 4u);
        p->pages[i].objectives = (uint8_t)(i & 0xFFu);
        p->pages[i].role = (uint8_t)(i + 1u);
    }
    p->events[0].type = 1u;
    p->events[0].position = 255u;
    p->events[0].duration = 0x1234u;
    p->events[0].param_a = 9u;
    p->events[0].param_b = 10u;
    p->events[1].type = 2u;
    p->events[1].flags = 3u;
    p->events[1].position = 64u;
    p->events[1].duration = 256u;
}

static void fix_crc(uint8_t *bytes, size_t length)
{
    uint32_t crc;
    bytes[28] = bytes[29] = bytes[30] = bytes[31] = 0u;
    crc = song_project_crc32(bytes, length);
    song_project_put_u32(bytes + 28u, crc);
}

int main(void)
{
    song_project_t a, b, sentinel;
    uint8_t bytes[SONG_PROJECT_STORAGE_MAX];
    size_t written = 0u, expected;
    unsigned i;

    {
        static const uint8_t vector[] = "123456789";
        assert(song_project_crc32(vector, 9u) == 0xCBF43926u);
    }
    {
        static const uint8_t source_a[] = {0x32u, 0x50u, 0x4Eu, 0x4Du, 1u, 2u, 3u, 4u};
        uint8_t source_b[sizeof source_a];
        uint32_t fp = song_project_source_fingerprint(source_a, sizeof source_a);
        assert(fp != 0u);
        assert(fp == song_project_source_fingerprint(source_a, sizeof source_a));
        memcpy(source_b, source_a, sizeof source_a);
        source_b[7] ^= 1u;
        assert(fp != song_project_source_fingerprint(source_b, sizeof source_b));
        fill_project(&a, 1u);
        assert(song_project_set_source(&a, 12u, fp));
        assert(song_project_source_matches(&a, 12u, fp));
        assert(!song_project_source_matches(&a, 13u, fp));
        assert(!song_project_source_matches(&a, 12u, fp ^ 1u));
        assert(!song_project_set_source(&a, 64u, fp));
    }

    fill_project(&a, 1u);
    expected = song_project_encoded_size_for(&a);
    assert(expected == 104u + 5u * 8u + 4u + 16u * 7u);
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    assert(written == expected && song_project_wire_valid(bytes, written));
    assert(song_project_decode(bytes, written, &b));
    assert(b.source_slot == a.source_slot && b.source_fingerprint == a.source_fingerprint);
    assert(b.seed == a.seed && b.revision == a.revision);
    assert(b.archetype == a.archetype && b.strategy == a.strategy);
    assert(b.generation_stream_seed == a.generation_stream_seed);
    assert(b.gesture_stream_seed == a.gesture_stream_seed);
    assert(b.blueprint_revision == a.blueprint_revision);
    assert(b.muted_families == a.muted_families);
    assert(b.mute_all == a.mute_all);
    assert(b.activity_level == a.activity_level);
    assert(b.playback_mode == a.playback_mode);
    assert(b.sample_config.lane[0].slot == a.sample_config.lane[0].slot);
    assert(b.sample_config.lane[0].level == a.sample_config.lane[0].level);
    assert(b.sample_config.lane[0].pitch_cents == a.sample_config.lane[0].pitch_cents);
    assert(b.sample_config.lane[0].start == a.sample_config.lane[0].start);
    assert(b.sample_config.lane[0].end == a.sample_config.lane[0].end);
    assert(b.generated_section_count == a.generated_section_count);
    assert(b.section_count == a.section_count);
    assert(b.sections[1].flags == SONG_PROJECT_SECTION_LOCKED);
    assert(b.events[0].duration == a.events[0].duration);
    assert(b.events[1].flags == a.events[1].flags);

    /* v3 projects remain readable, default to Once, and receive disabled sample-lane defaults. */
    {
        uint8_t legacy[SONG_PROJECT_STORAGE_MAX];
        size_t legacy_length = written - (SONG_PROJECT_HEADER_SIZE - SONG_PROJECT_HEADER_SIZE_V3);
        memcpy(legacy, bytes, SONG_PROJECT_HEADER_SIZE_V3);
        memcpy(legacy + SONG_PROJECT_HEADER_SIZE_V3,
               bytes + SONG_PROJECT_HEADER_SIZE, written - SONG_PROJECT_HEADER_SIZE);
        song_project_put_u16(legacy + 4u, SONG_PROJECT_VERSION_V3);
        song_project_put_u16(legacy + 6u, SONG_PROJECT_HEADER_SIZE_V3);
        song_project_put_u16(legacy + 22u, (uint16_t)legacy_length);
        fix_crc(legacy, legacy_length);
        assert(song_project_wire_valid(legacy, legacy_length));
        assert(song_project_decode(legacy, legacy_length, &b));
        assert(b.sample_config.lane[0].slot == 0xFFu);
        assert(b.sample_config.lane[0].level == 0u);
        assert(b.sample_config.lane[0].start == 0u);
        assert(b.sample_config.lane[0].end == 0xFFFFu);
        assert(b.playback_mode == SONG_PROJECT_PLAYBACK_ONCE);
    }

    /* Settings-only persistence must leave the stored Blueprint untouched,
       even when the working project contains unsaved Blueprint B. */
    {
        uint8_t before[SONG_PROJECT_STORAGE_MAX];
        uint8_t updated[SONG_PROJECT_STORAGE_MAX];
        song_project_t working, stored_after;
        size_t length;
        fill_project(&a, 1u);                 /* persisted Blueprint A */
        assert(song_project_encode(&a, before, sizeof before, &length));
        memcpy(updated, before, length);
        working = a;                          /* unsaved Blueprint B */
        working.sections[0].scene = 3u;
        working.pages[0].scene = 3u;
        working.events[0].param_a = 99u;
        working.revision++;
        working.blueprint_revision++;
        working.muted_families = SONG_PROJECT_FAMILY_DRUMS;
        working.mute_all = 1u;
        working.activity_level = SONG_PROJECT_ACTIVITY_DENSE;
        assert(song_project_wire_update_director_settings(
            updated, length, working.muted_families,
            working.mute_all, working.activity_level));
        memcpy(updated, before, length);
        assert(!song_project_wire_update_director_settings(
            updated, length, 0x80u, 0u, SONG_PROJECT_ACTIVITY_SPARSE));
        memcpy(updated, before, length);
        assert(!song_project_wire_update_director_settings(
            updated, length, 0u, 2u, SONG_PROJECT_ACTIVITY_SPARSE));
        memcpy(updated, before, length);
        assert(!song_project_wire_update_director_settings(
            updated, length, 0u, 0u, 4u));
        memcpy(updated, before, length);
        assert(song_project_wire_update_director_settings(
            updated, length, working.muted_families,
            working.mute_all, working.activity_level));
        assert(song_project_decode(updated, length, &stored_after));
        assert(stored_after.sections[0].scene == a.sections[0].scene);
        assert(stored_after.pages[0].scene == a.pages[0].scene);
        assert(stored_after.events[0].param_a == a.events[0].param_a);
        assert(stored_after.revision == a.revision);
        assert(stored_after.blueprint_revision == a.blueprint_revision);
        assert(stored_after.muted_families == working.muted_families);
        assert(stored_after.mute_all == working.mute_all);
        assert(stored_after.activity_level == working.activity_level);
        for (i = 0u; i < length; ++i)
            if (!((i >= 28u && i < 32u) || (i >= 56u && i <= 58u)))
                assert(updated[i] == before[i]);
    }

    fill_project(&a, SONG_PROJECT_MAX_PAGES);
    a.generated_section_count = SONG_PROJECT_MAX_SECTIONS;
    a.section_count = SONG_PROJECT_MAX_SECTIONS;
    for (i = 0; i < SONG_PROJECT_MAX_SECTIONS; ++i) {
        fill_section(&a.generated_sections[i], i * 4u, 1u, i % 4u, i);
        fill_section(&a.sections[i], i * 4u, 1u, i % 4u, i);
    }
    expected = SONG_PROJECT_MAX_SIZE;
    assert(expected == 3272u && expected <= SONG_PROJECT_STORAGE_MAX);
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    assert(written == expected && song_project_decode(bytes, written, &b));
    assert(b.page_count == SONG_PROJECT_MAX_PAGES);
    assert(b.generated_section_count == SONG_PROJECT_MAX_SECTIONS);
    assert(b.section_count == SONG_PROJECT_MAX_SECTIONS);
    assert(!song_project_encode(&a, bytes, expected - 1u, &written));
    assert(written == 0u);

    /* Optional original plan: zero generated sections remains valid. */
    fill_project(&a, 1u);
    a.generated_section_count = 0u;
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    assert(song_project_decode(bytes, written, &b));
    assert(b.generated_section_count == 0u);

    /* Corruption, unsupported version, malformed section table and reserved bytes. */
    fill_project(&a, 1u);
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[100] ^= 1u;
    assert(!song_project_wire_valid(bytes, written));
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[4] = 6u; /* v6 is not supported. */
    assert(!song_project_wire_valid(bytes, written));
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[4] = 2u; /* v2 is intentionally not accepted by this v4 format. */
    assert(!song_project_wire_valid(bytes, written));
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[SONG_PROJECT_HEADER_SIZE + 1u] = 0u;
    fix_crc(bytes, written);
    assert(!song_project_wire_valid(bytes, written));
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[59] = 2u; /* Only Once and Loop are valid in v5. */
    fix_crc(bytes, written);
    assert(!song_project_wire_valid(bytes, written));
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[56] = 0x80u;
    fix_crc(bytes, written);
    assert(!song_project_wire_valid(bytes, written));
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[57] = 2u;
    fix_crc(bytes, written);
    assert(!song_project_wire_valid(bytes, written));
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[58] = 4u;
    fix_crc(bytes, written);
    assert(!song_project_wire_valid(bytes, written));

    /* Decode failure must leave the caller's object untouched. */
    fill_project(&a, 1u);
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    memset(&sentinel, 0xA5, sizeof sentinel);
    b = sentinel;
    bytes[100] ^= 1u;
    assert(!song_project_decode(bytes, written, &b));
    assert(memcmp(&b, &sentinel, sizeof b) == 0);

    /* Invalid in-memory bounds and overlapping sections are rejected. */
    fill_project(&a, 1u);
    a.sections[1].start_bar = 3u;
    assert(!song_project_validate(&a));
    fill_project(&a, 1u);
    a.sections[0].length_bars = 0u;
    assert(!song_project_validate(&a));
    fill_project(&a, 1u);
    a.sections[0].reserved[0] = 1u;
    assert(!song_project_validate(&a));
    fill_project(&a, 1u);
    a.archetype = 5u;
    assert(!song_project_validate(&a));

    /* Every candidate belongs to exactly one family; unknown IDs fail closed. */
    {
        unsigned id;
        unsigned counts[8] = {0u};
        for (id = 1u; id <= 90u; ++id) {
            uint8_t family = song_director_candidate_family((uint8_t)id);
            unsigned bit, found = 0u;
            for (bit = 0u; bit < 7u; ++bit)
                if (family == (uint8_t)(1u << bit)) { ++counts[bit]; ++found; }
            assert(found == 1u);
        }
        assert(song_director_candidate_family(0u) == 0u);
        assert(song_director_candidate_family(91u) == 0u);
        assert(counts[0] == 22u && counts[1] == 6u && counts[2] == 10u);
        assert(counts[3] == 9u && counts[4] == 15u && counts[5] == 14u && counts[6] == 14u);
        fill_project(&a, 1u);
        assert(song_director_candidate_muted(&a, 1u));
        assert(!song_director_candidate_muted(&a, 29u));
        a.mute_all = 1u;
        assert(song_director_candidate_muted(&a, 29u));
        a.mute_all = 0u;
        assert(song_director_candidate_muted(&a, 65u) == 1);
        assert(song_director_candidate_muted(&a, 90u) == 0);
        assert(song_director_candidate_muted(&a, 91u) == 1);
    }
    puts("MSP1 v5 Song Project / v3-v4 compatibility tests: PASS");
    return 0;
}
