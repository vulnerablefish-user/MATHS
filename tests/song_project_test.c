/* Host tests for the MSP1 v2 Song Project container. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../song_project.h"

static void fill_section(song_project_section_t *s, unsigned start, unsigned length,
                         unsigned scene, unsigned role)
{
    memset(s, 0, sizeof(*s));
    s->start_bar = (uint8_t)start;
    s->length_bars = (uint8_t)length;
    s->scene = (uint8_t)scene;
    s->role = (uint8_t)role;
    s->objectives = 0xE4u;
    s->repeat_ref = SONG_PROJECT_NO_REPEAT;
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
    p->generated_section_count = 2u;
    p->section_count = 3u;
    fill_section(&p->generated_sections[0], 0u, 8u, 0u, 1u);
    fill_section(&p->generated_sections[1], 8u, 8u, 1u, 2u);
    fill_section(&p->sections[0], 0u, 4u, 0u, 1u);
    fill_section(&p->sections[1], 4u, 6u, 1u, 2u);
    fill_section(&p->sections[2], 10u, 8u, 2u, 3u);
    p->sections[1].flags = SONG_PROJECT_SECTION_LOCKED;
    p->sections[2].repeat_ref = 0u;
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
    assert(expected == 64u + 5u * 8u + 4u + 16u * 7u);
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    assert(written == expected && song_project_wire_valid(bytes, written));
    assert(song_project_decode(bytes, written, &b));
    assert(b.source_slot == a.source_slot && b.source_fingerprint == a.source_fingerprint);
    assert(b.seed == a.seed && b.revision == a.revision);
    assert(b.archetype == a.archetype && b.strategy == a.strategy);
    assert(b.generation_stream_seed == a.generation_stream_seed);
    assert(b.gesture_stream_seed == a.gesture_stream_seed);
    assert(b.blueprint_revision == a.blueprint_revision);
    assert(b.generated_section_count == a.generated_section_count);
    assert(b.section_count == a.section_count);
    assert(b.sections[2].repeat_ref == 0u);
    assert(b.sections[1].flags == SONG_PROJECT_SECTION_LOCKED);
    assert(b.events[0].duration == a.events[0].duration);
    assert(b.events[1].flags == a.events[1].flags);

    fill_project(&a, SONG_PROJECT_MAX_PAGES);
    a.generated_section_count = SONG_PROJECT_MAX_SECTIONS;
    a.section_count = SONG_PROJECT_MAX_SECTIONS;
    for (i = 0; i < SONG_PROJECT_MAX_SECTIONS; ++i) {
        fill_section(&a.generated_sections[i], i * 4u, 1u, i % 4u, i);
        fill_section(&a.sections[i], i * 4u, 1u, i % 4u, i);
    }
    expected = SONG_PROJECT_MAX_SIZE;
    assert(expected == 3232u && expected <= SONG_PROJECT_STORAGE_MAX);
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
    bytes[4] = 3u;
    assert(!song_project_wire_valid(bytes, written));
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[64u + 1u] = 0u;
    fix_crc(bytes, written);
    assert(!song_project_wire_valid(bytes, written));
    assert(song_project_encode(&a, bytes, sizeof bytes, &written));
    bytes[56] = 1u;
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
    a.sections[2].repeat_ref = 3u;
    assert(!song_project_validate(&a));
    fill_project(&a, 1u);
    a.archetype = 5u;
    assert(!song_project_validate(&a));

    puts("MSP1 v2 Song Project tests: PASS");
    return 0;
}
