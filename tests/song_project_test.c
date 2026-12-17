/* Host tests for the MSP1 storage container. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../song_project.h"

static void fill_project(song_project_t *p, unsigned pages)
{
    unsigned i;
    memset(p, 0, sizeof(*p));
    p->source_slot = 63u;
    p->source_fingerprint = 0x1234ABCDu;
    p->seed = 0xDEADBEEFu;
    p->page_count = (uint8_t)pages;
    p->revision = 7u;
    for (i = 0; i < pages; ++i) {
        p->pages[i].scene = (uint8_t)(i % 4u);
        p->pages[i].objectives = (uint8_t)(i & 0xFFu);
        p->pages[i].role = (uint8_t)(i + 1u);
    }
    /* A few representative non-empty event records; IDs remain catalogue-neutral. */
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

int main(void)
{
    song_project_t a, b;
    uint8_t bytes[SONG_PROJECT_STORAGE_MAX];
    size_t written = 0u, expected;
    unsigned i;

    /* Standard CRC-32 test vector, checksum-field masking disabled by using <28 bytes. */
    {
        static const uint8_t vector[] = "123456789";
        assert(song_project_crc32(vector, 9u) == 0xCBF43926u);
    }

    /* Source-patch fingerprints hash every byte (no MSP1 checksum-field masking). */
    {
        static const uint8_t source_a[] = {0x32u, 0x50u, 0x4Eu, 0x4Du, 1u, 2u, 3u, 4u};
        uint8_t source_b[sizeof source_a];
        uint32_t fp = song_project_source_fingerprint(source_a, sizeof source_a);
        assert(fp != 0u);
        assert(fp == song_project_source_fingerprint(source_a, sizeof source_a));
        memcpy(source_b, source_a, sizeof source_a);
        source_b[7] ^= 0x01u;
        assert(fp != song_project_source_fingerprint(source_b, sizeof source_b));
        fill_project(&a, 1u);
        assert(song_project_set_source(&a, 12u, fp));
        assert(song_project_source_matches(&a, 12u, fp));
        assert(!song_project_source_matches(&a, 13u, fp));
        assert(!song_project_source_matches(&a, 12u, fp ^ 1u));
        assert(!song_project_set_source(&a, 64u, fp));
    }

    fill_project(&a, 1u);
    expected = song_project_encoded_size(1u);
    assert(expected == 40u + 4u + 16u * 7u);
    assert(song_project_encode(&a, bytes, sizeof(bytes), &written));
    assert(written == expected);
    assert(song_project_decode(bytes, written, &b));
    assert(b.source_slot == a.source_slot);
    assert(b.source_fingerprint == a.source_fingerprint);
    assert(b.seed == a.seed && b.revision == a.revision);
    assert(b.page_count == a.page_count);
    assert(b.pages[0].objectives == a.pages[0].objectives);
    assert(b.pages[0].role == a.pages[0].role);
    assert(b.events[0].duration == a.events[0].duration);
    assert(b.events[1].flags == a.events[1].flags);

    fill_project(&a, SONG_PROJECT_MAX_PAGES);
    expected = SONG_PROJECT_MAX_SIZE;
    assert(expected == 2824u);
    assert(expected <= SONG_PROJECT_STORAGE_MAX);
    assert(song_project_encode(&a, bytes, sizeof(bytes), &written));
    assert(written == expected);
    assert(song_project_decode(bytes, written, &b));
    assert(b.page_count == SONG_PROJECT_MAX_PAGES);

    /* Reject short output capacity without writing a partial image. */
    assert(!song_project_encode(&a, bytes, expected - 1u, &written));
    assert(written == 0u);

    /* Corruption, invalid version, lengths, scene refs, and empty-slot garbage. */
    bytes[100] ^= 0x01u;
    assert(!song_project_decode(bytes, written = expected, &b));
    assert(song_project_encode(&a, bytes, sizeof(bytes), &written));
    bytes[4] = 2u;
    assert(!song_project_decode(bytes, written, &b));
    assert(song_project_encode(&a, bytes, sizeof(bytes), &written));
    bytes[18] = 25u;
    assert(!song_project_decode(bytes, written, &b));
    fill_project(&a, 1u);
    a.pages[0].scene = 4u;
    assert(!song_project_encode(&a, bytes, sizeof(bytes), &written));
    fill_project(&a, 1u);
    a.events[3].position = 1u; /* Empty slot must be all-zero. */
    assert(!song_project_encode(&a, bytes, sizeof(bytes), &written));

    /* Check every reserved header byte is enforced, even with a recomputed CRC. */
    fill_project(&a, 1u);
    assert(song_project_encode(&a, bytes, sizeof(bytes), &written));
    bytes[32] = 1u;
    /* Recompute CRC exactly as the format does. */
    for (i = 28u; i < 32u; ++i) bytes[i] = 0u;
    {
        uint32_t crc = song_project_crc32(bytes, written);
        bytes[28] = (uint8_t)crc; bytes[29] = (uint8_t)(crc >> 8);
        bytes[30] = (uint8_t)(crc >> 16); bytes[31] = (uint8_t)(crc >> 24);
    }
    assert(!song_project_decode(bytes, written, &b));

    puts("MSP1 Song Project tests: PASS");
    return 0;
}
