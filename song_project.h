/* SPDX-License-Identifier: MPL-2.0 */
/* MSP1 Song Project persistent byte format.
 * This module deliberately knows nothing about patch-slot allocation or the
 * event catalogue. It validates the stable container and record structure.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define SONG_PROJECT_MAGIC "MSP1"
#define SONG_PROJECT_VERSION 1u
#define SONG_PROJECT_HEADER_SIZE 40u
#define SONG_PROJECT_PAGE_SIZE 4u
#define SONG_PROJECT_EVENT_SIZE 7u
#define SONG_PROJECT_MAX_PAGES 24u
#define SONG_PROJECT_EVENTS_PER_PAGE 16u
#define SONG_PROJECT_MAX_EVENTS (SONG_PROJECT_MAX_PAGES * SONG_PROJECT_EVENTS_PER_PAGE)
#define SONG_PROJECT_MAX_SIZE (SONG_PROJECT_HEADER_SIZE + \
    SONG_PROJECT_MAX_PAGES * SONG_PROJECT_PAGE_SIZE + \
    SONG_PROJECT_MAX_EVENTS * SONG_PROJECT_EVENT_SIZE)
#define SONG_PROJECT_STORAGE_MAX 3840u

typedef struct {
    uint8_t scene;
    uint8_t objectives; /* 2 bits each: Energy, Tension, Density, Motion */
    uint8_t role;       /* Explicit role value; catalogue is defined separately. */
    uint8_t flags;      /* Must be zero until flags are assigned. */
} song_project_page_t;

typedef struct {
    uint8_t type;       /* 0 = empty; nonzero IDs assigned with the event catalogue. */
    uint8_t flags;      /* Event-specific flags; semantic validation is deferred. */
    uint8_t position;   /* 0..255; 64 positions per bar, four bars per page. */
    uint16_t duration;  /* Little-endian on disk; 0 means instantaneous. */
    uint8_t param_a;
    uint8_t param_b;
} song_project_event_t;

typedef struct {
    uint8_t source_slot;       /* 0..63 */
    uint8_t flags;             /* Reserved; must be zero in version 1. */
    uint32_t source_fingerprint;
    uint32_t seed;
    uint8_t page_count;        /* 1..24 */
    uint32_t revision;
    song_project_page_t pages[SONG_PROJECT_MAX_PAGES];
    song_project_event_t events[SONG_PROJECT_MAX_EVENTS];
} song_project_t;

/* Local byte helpers avoid requiring libc string.h in the firmware build. */
static inline void song_project_bytes_zero(uint8_t *dst, size_t length)
{
    size_t i;
    for (i = 0; i < length; ++i)
        dst[i] = 0u;
}

static inline void song_project_bytes_copy(uint8_t *dst, const uint8_t *src,
                                           size_t length)
{
    size_t i;
    for (i = 0; i < length; ++i)
        dst[i] = src[i];
}

static inline int song_project_bytes_equal(const uint8_t *a, const uint8_t *b,
                                           size_t length)
{
    size_t i;
    for (i = 0; i < length; ++i)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static inline uint16_t song_project_get_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t song_project_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void song_project_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static inline void song_project_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Standard reflected CRC-32 (poly 0xEDB88320), with bytes 28..31 treated
 * as zero so the checksum field can be verified without a second buffer. */
static inline uint32_t song_project_crc32(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    unsigned bit;
    for (i = 0; i < length; ++i) {
        uint8_t b = (i >= 28u && i < 32u) ? 0u : data[i];
        crc ^= b;
        for (bit = 0; bit < 8u; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc ^ 0xFFFFFFFFu;
}

/* Fingerprint the exact canonical MNP2 bytes stored for a source patch.
 * Unlike the MSP1 container CRC above, this hashes every byte unchanged. */
static inline uint32_t song_project_source_fingerprint(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    unsigned bit;
    if (!data || length == 0u)
        return 0u;
    for (i = 0; i < length; ++i) {
        crc ^= data[i];
        for (bit = 0; bit < 8u; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc ^ 0xFFFFFFFFu;
}

/* A link is valid only for the same logical slot and exact saved patch image. */
static inline int song_project_source_matches(const song_project_t *project,
                                               uint8_t slot, uint32_t fingerprint)
{
    return project && slot < 64u && project->source_slot == slot &&
           project->source_fingerprint == fingerprint;
}

static inline int song_project_set_source(song_project_t *project,
                                           uint8_t slot, uint32_t fingerprint)
{
    if (!project || slot >= 64u)
        return 0;
    project->source_slot = slot;
    project->source_fingerprint = fingerprint;
    return 1;
}

static inline size_t song_project_encoded_size(uint8_t page_count)
{
    if (page_count == 0u || page_count > SONG_PROJECT_MAX_PAGES)
        return 0u;
    return SONG_PROJECT_HEADER_SIZE +
           (size_t)page_count * SONG_PROJECT_PAGE_SIZE +
           (size_t)page_count * SONG_PROJECT_EVENTS_PER_PAGE * SONG_PROJECT_EVENT_SIZE;
}

/* Validate in-memory structure before encoding. The event type catalogue and
 * role enumeration are intentionally not frozen by this storage foundation. */
static inline int song_project_validate(const song_project_t *project)
{
    size_t i, n;
    if (!project || project->source_slot >= 64u || project->flags != 0u)
        return 0;
    n = song_project_encoded_size(project->page_count);
    if (!n || n > SONG_PROJECT_STORAGE_MAX)
        return 0;
    for (i = 0; i < project->page_count; ++i) {
        if (project->pages[i].scene >= 4u || project->pages[i].flags != 0u)
            return 0;
    }
    for (i = 0; i < (size_t)project->page_count * SONG_PROJECT_EVENTS_PER_PAGE; ++i) {
        const song_project_event_t *e = &project->events[i];
        if (e->type == 0u &&
            (e->flags != 0u || e->position != 0u || e->duration != 0u ||
             e->param_a != 0u || e->param_b != 0u))
            return 0;
    }
    return 1;
}

static inline int song_project_encode(const song_project_t *project, uint8_t *out,
                               size_t capacity, size_t *written)
{
    size_t length, i, offset;
    if (written) *written = 0u;
    if (!out || !song_project_validate(project))
        return 0;
    length = song_project_encoded_size(project->page_count);
    if (capacity < length)
        return 0;

    song_project_bytes_zero(out, length);
    song_project_bytes_copy(out, (const uint8_t *)SONG_PROJECT_MAGIC, 4u);
    song_project_put_u16(out + 4u, SONG_PROJECT_VERSION);
    song_project_put_u16(out + 6u, SONG_PROJECT_HEADER_SIZE);
    out[8] = project->source_slot;
    out[9] = project->flags;
    song_project_put_u32(out + 10u, project->source_fingerprint);
    song_project_put_u32(out + 14u, project->seed);
    out[18] = project->page_count;
    out[19] = SONG_PROJECT_EVENT_SIZE;
    song_project_put_u16(out + 20u,
        (uint16_t)(project->page_count * SONG_PROJECT_EVENTS_PER_PAGE));
    song_project_put_u16(out + 22u, (uint16_t)length);
    song_project_put_u32(out + 24u, project->revision);
    /* 28..31 checksum; 32..39 reserved and kept zero. */

    offset = SONG_PROJECT_HEADER_SIZE;
    for (i = 0; i < project->page_count; ++i, offset += SONG_PROJECT_PAGE_SIZE) {
        out[offset] = project->pages[i].scene;
        out[offset + 1u] = project->pages[i].objectives;
        out[offset + 2u] = project->pages[i].role;
        out[offset + 3u] = project->pages[i].flags;
    }
    for (i = 0; i < (size_t)project->page_count * SONG_PROJECT_EVENTS_PER_PAGE;
         ++i, offset += SONG_PROJECT_EVENT_SIZE) {
        const song_project_event_t *e = &project->events[i];
        out[offset] = e->type;
        out[offset + 1u] = e->flags;
        out[offset + 2u] = e->position;
        song_project_put_u16(out + offset + 3u, e->duration);
        out[offset + 5u] = e->param_a;
        out[offset + 6u] = e->param_b;
    }
    song_project_put_u32(out + 28u, song_project_crc32(out, length));
    if (written) *written = length;
    return 1;
}

/* Validate an MSP1 byte image without allocating a song_project_t.
 * Used by the storage-pool boot classifier, before an object is loaded. */
static inline int song_project_wire_valid(const uint8_t *data, size_t length)
{
    size_t expected, i, offset, event_count;
    if (!data || length < SONG_PROJECT_HEADER_SIZE ||
        length > SONG_PROJECT_STORAGE_MAX)
        return 0;
    if (!song_project_bytes_equal(data, (const uint8_t *)SONG_PROJECT_MAGIC, 4u) ||
        song_project_get_u16(data + 4u) != SONG_PROJECT_VERSION ||
        song_project_get_u16(data + 6u) != SONG_PROJECT_HEADER_SIZE ||
        data[9] != 0u || data[19] != SONG_PROJECT_EVENT_SIZE)
        return 0;
    if (data[8] >= 64u || data[18] == 0u ||
        data[18] > SONG_PROJECT_MAX_PAGES)
        return 0;
    expected = song_project_encoded_size(data[18]);
    if (length != expected ||
        song_project_get_u16(data + 20u) !=
            (uint16_t)(data[18] * SONG_PROJECT_EVENTS_PER_PAGE) ||
        song_project_get_u16(data + 22u) != expected)
        return 0;
    if (song_project_get_u32(data + 28u) != song_project_crc32(data, length))
        return 0;
    for (i = 32u; i < SONG_PROJECT_HEADER_SIZE; ++i)
        if (data[i] != 0u)
            return 0;

    offset = SONG_PROJECT_HEADER_SIZE;
    for (i = 0; i < data[18]; ++i, offset += SONG_PROJECT_PAGE_SIZE) {
        if (data[offset] >= 4u || data[offset + 3u] != 0u)
            return 0;
    }
    event_count = (size_t)data[18] * SONG_PROJECT_EVENTS_PER_PAGE;
    for (i = 0; i < event_count; ++i, offset += SONG_PROJECT_EVENT_SIZE) {
        if (data[offset] == 0u &&
            (data[offset + 1u] != 0u || data[offset + 2u] != 0u ||
             song_project_get_u16(data + offset + 3u) != 0u ||
             data[offset + 5u] != 0u || data[offset + 6u] != 0u))
            return 0;
    }
    return 1;
}

static inline int song_project_decode(const uint8_t *data, size_t length,
                               song_project_t *project)
{
    size_t expected, i, offset, event_count;
    if (!data || !project || length < SONG_PROJECT_HEADER_SIZE ||
        length > SONG_PROJECT_STORAGE_MAX)
        return 0;
    if (!song_project_bytes_equal(data, (const uint8_t *)SONG_PROJECT_MAGIC, 4u) ||
        song_project_get_u16(data + 4u) != SONG_PROJECT_VERSION ||
        song_project_get_u16(data + 6u) != SONG_PROJECT_HEADER_SIZE ||
        data[9] != 0u || data[19] != SONG_PROJECT_EVENT_SIZE)
        return 0;
    if (data[8] >= 64u || data[18] == 0u ||
        data[18] > SONG_PROJECT_MAX_PAGES)
        return 0;
    expected = song_project_encoded_size(data[18]);
    if (length != expected || song_project_get_u16(data + 20u) !=
        (uint16_t)(data[18] * SONG_PROJECT_EVENTS_PER_PAGE) ||
        song_project_get_u16(data + 22u) != expected)
        return 0;
    if (song_project_get_u32(data + 28u) != song_project_crc32(data, length))
        return 0;
    for (i = 32u; i < SONG_PROJECT_HEADER_SIZE; ++i)
        if (data[i] != 0u) return 0;

    /* Validate wire records before touching the caller's object. This avoids
     * a second ~3 KB temporary project on the main-loop stack. */
    offset = SONG_PROJECT_HEADER_SIZE;
    for (i = 0; i < data[18]; ++i, offset += SONG_PROJECT_PAGE_SIZE) {
        if (data[offset] >= 4u || data[offset + 3u] != 0u)
            return 0;
    }
    event_count = (size_t)data[18] * SONG_PROJECT_EVENTS_PER_PAGE;
    for (i = 0; i < event_count; ++i, offset += SONG_PROJECT_EVENT_SIZE) {
        if (data[offset] == 0u &&
            (data[offset + 1u] != 0u || data[offset + 2u] != 0u ||
             song_project_get_u16(data + offset + 3u) != 0u ||
             data[offset + 5u] != 0u || data[offset + 6u] != 0u))
            return 0;
    }

    song_project_bytes_zero((uint8_t *)project, sizeof(*project));
    project->source_slot = data[8];
    project->flags = data[9];
    project->source_fingerprint = song_project_get_u32(data + 10u);
    project->seed = song_project_get_u32(data + 14u);
    project->page_count = data[18];
    project->revision = song_project_get_u32(data + 24u);
    offset = SONG_PROJECT_HEADER_SIZE;
    for (i = 0; i < project->page_count; ++i, offset += SONG_PROJECT_PAGE_SIZE) {
        project->pages[i].scene = data[offset];
        project->pages[i].objectives = data[offset + 1u];
        project->pages[i].role = data[offset + 2u];
        project->pages[i].flags = data[offset + 3u];
    }
    for (i = 0; i < event_count; ++i, offset += SONG_PROJECT_EVENT_SIZE) {
        song_project_event_t *e = &project->events[i];
        e->type = data[offset];
        e->flags = data[offset + 1u];
        e->position = data[offset + 2u];
        e->duration = song_project_get_u16(data + offset + 3u);
        e->param_a = data[offset + 5u];
        e->param_b = data[offset + 6u];
    }
    return song_project_validate(project);
}
