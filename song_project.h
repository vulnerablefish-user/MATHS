/* SPDX-License-Identifier: MPL-2.0 */
/* MSP1 v5 Song Project persistent byte format; v3/v4 remain readable. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "sample_config.h"

#define SONG_PROJECT_MAGIC "MSP1"
#define SONG_PROJECT_VERSION 5u
#define SONG_PROJECT_VERSION_V4 4u
#define SONG_PROJECT_VERSION_V3 3u
#define SONG_PROJECT_PLAYBACK_ONCE 0u
#define SONG_PROJECT_PLAYBACK_LOOP 1u
#define SONG_PROJECT_ACTIVITY_SPARSE 0u
#define SONG_PROJECT_ACTIVITY_MODERATE 1u
#define SONG_PROJECT_ACTIVITY_BUSY 2u
#define SONG_PROJECT_ACTIVITY_DENSE 3u
#define SONG_PROJECT_FAMILY_FX       0x01u
#define SONG_PROJECT_FAMILY_LFOS     0x02u
#define SONG_PROJECT_FAMILY_RHYTHM   0x04u
#define SONG_PROJECT_FAMILY_DRUMS    0x08u
#define SONG_PROJECT_FAMILY_GENERATORS 0x10u
#define SONG_PROJECT_FAMILY_VOICE1   0x20u
#define SONG_PROJECT_FAMILY_VOICE2   0x40u
#define SONG_PROJECT_FAMILY_MASK     0x7Fu
#define SONG_PROJECT_HEADER_SIZE_V3 64u
#define SONG_PROJECT_HEADER_SIZE 104u
#define SONG_PROJECT_PAGE_SIZE 4u
#define SONG_PROJECT_EVENT_SIZE 7u
#define SONG_PROJECT_SECTION_SIZE 8u
#define SONG_PROJECT_MAX_PAGES 24u
#define SONG_PROJECT_BARS_PER_PAGE 4u
#define SONG_PROJECT_MAX_BARS (SONG_PROJECT_MAX_PAGES * SONG_PROJECT_BARS_PER_PAGE)
#define SONG_PROJECT_EVENTS_PER_PAGE 16u
#define SONG_PROJECT_MAX_EVENTS (SONG_PROJECT_MAX_PAGES * SONG_PROJECT_EVENTS_PER_PAGE)
#define SONG_PROJECT_MAX_SECTIONS 24u
#define SONG_PROJECT_MAX_SIZE_V3 (SONG_PROJECT_HEADER_SIZE_V3 + \
    2u * SONG_PROJECT_MAX_SECTIONS * SONG_PROJECT_SECTION_SIZE + \
    SONG_PROJECT_MAX_PAGES * SONG_PROJECT_PAGE_SIZE + \
    SONG_PROJECT_MAX_EVENTS * SONG_PROJECT_EVENT_SIZE)
#define SONG_PROJECT_MAX_SIZE (SONG_PROJECT_HEADER_SIZE + \
    2u * SONG_PROJECT_MAX_SECTIONS * SONG_PROJECT_SECTION_SIZE + \
    SONG_PROJECT_MAX_PAGES * SONG_PROJECT_PAGE_SIZE + \
    SONG_PROJECT_MAX_EVENTS * SONG_PROJECT_EVENT_SIZE)
#define SONG_PROJECT_STORAGE_MAX 3840u
#define SONG_PROJECT_ARCHETYPE_MAX 4u
#define SONG_PROJECT_SECTION_LOCKED 0x01u
#define SONG_PROJECT_SECTION_MANUAL 0x02u
#define SONG_PROJECT_SECTION_FLAGS_MASK 0x03u
#define SONG_PROJECT_EVENT_FLAG_DISABLED 0x01u
#define SONG_PROJECT_EVENT_FLAGS_MASK SONG_PROJECT_EVENT_FLAG_DISABLED

typedef struct {
    uint8_t scene;
    uint8_t objectives;
    uint8_t role;
    uint8_t flags;
} song_project_page_t;

typedef struct {
    uint8_t type;
    uint8_t flags;
    uint8_t position;
    uint16_t duration;
    uint8_t param_a;
    uint8_t param_b;
} song_project_event_t;

typedef struct {
    uint8_t start_bar;
    uint8_t length_bars;
    uint8_t scene;
    uint8_t role;
    uint8_t objectives;
    uint8_t flags;
    uint8_t reserved[2];
} song_project_section_t;

typedef struct {
    uint8_t source_slot;
    uint8_t flags;
    uint32_t source_fingerprint;
    uint32_t seed;
    uint8_t page_count;
    uint32_t revision;

    uint8_t archetype;
    uint8_t strategy;
    uint8_t generation_options;
    uint8_t generated_section_count;
    uint8_t section_count;
    uint8_t generation_flags;
    uint16_t planner_version;
    uint32_t generation_stream_seed;
    uint32_t structural_stream_seed;
    uint32_t gesture_stream_seed;
    uint32_t blueprint_revision;
    uint8_t muted_families;
    uint8_t mute_all;
    uint8_t activity_level;
    uint8_t playback_mode; /* Once (default) or Loop; persisted in v5 header byte 59. */

    song_project_section_t generated_sections[SONG_PROJECT_MAX_SECTIONS];
    song_project_section_t sections[SONG_PROJECT_MAX_SECTIONS];
    song_project_page_t pages[SONG_PROJECT_MAX_PAGES];
    song_project_event_t events[SONG_PROJECT_MAX_EVENTS];
    maths_sample_config_t sample_config;
} song_project_t;

static inline void song_project_bytes_zero(uint8_t *dst, size_t length)
{
    size_t i;
    for (i = 0; i < length; ++i) dst[i] = 0u;
}

static inline void song_project_bytes_copy(uint8_t *dst, const uint8_t *src, size_t length)
{
    size_t i;
    for (i = 0; i < length; ++i) dst[i] = src[i];
}

static inline int song_project_bytes_equal(const uint8_t *a, const uint8_t *b, size_t length)
{
    size_t i;
    for (i = 0; i < length; ++i) if (a[i] != b[i]) return 0;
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
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static inline void song_project_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* CRC field bytes 28..31 are treated as zero. */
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

static inline uint32_t song_project_source_fingerprint(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    unsigned bit;
    if (!data || length == 0u) return 0u;
    for (i = 0; i < length; ++i) {
        crc ^= data[i];
        for (bit = 0; bit < 8u; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc ^ 0xFFFFFFFFu;
}

static inline int song_project_source_matches(const song_project_t *project,
                                               uint8_t slot, uint32_t fingerprint)
{
    return project && slot < 64u && project->source_slot == slot &&
           project->source_fingerprint == fingerprint;
}

static inline int song_project_set_source(song_project_t *project,
                                           uint8_t slot, uint32_t fingerprint)
{
    if (!project || slot >= 64u) return 0;
    project->source_slot = slot;
    project->source_fingerprint = fingerprint;
    return 1;
}

static inline size_t song_project_encoded_size(uint8_t page_count,
                                                uint8_t generated_count,
                                                uint8_t section_count)
{
    if (page_count == 0u || page_count > SONG_PROJECT_MAX_PAGES ||
        generated_count > SONG_PROJECT_MAX_SECTIONS ||
        section_count == 0u || section_count > SONG_PROJECT_MAX_SECTIONS)
        return 0u;
    return SONG_PROJECT_HEADER_SIZE +
        ((size_t)generated_count + section_count) * SONG_PROJECT_SECTION_SIZE +
        (size_t)page_count * SONG_PROJECT_PAGE_SIZE +
        (size_t)page_count * SONG_PROJECT_EVENTS_PER_PAGE * SONG_PROJECT_EVENT_SIZE;
}

static inline int song_project_sections_valid(const song_project_section_t *sections,
                                               uint8_t count)
{
    size_t i;
    unsigned previous_end = 0u;
    if (count > SONG_PROJECT_MAX_SECTIONS) return 0;
    for (i = 0; i < count; ++i) {
        const song_project_section_t *s = &sections[i];
        unsigned end = (unsigned)s->start_bar + (unsigned)s->length_bars;
        if (s->length_bars == 0u || s->start_bar >= SONG_PROJECT_MAX_BARS ||
            end > SONG_PROJECT_MAX_BARS || s->scene >= 4u ||
            (s->flags & (uint8_t)~SONG_PROJECT_SECTION_FLAGS_MASK) != 0u ||
            (i != 0u && s->start_bar < previous_end))
            return 0;
        if (s->reserved[0] != 0u || s->reserved[1] != 0u) return 0;
        previous_end = end;
    }
    return 1;
}

static inline int song_project_validate(const song_project_t *p)
{
    size_t i, n, event_count;
    if (!p || p->source_slot >= 64u || p->flags != 0u ||
        p->archetype > SONG_PROJECT_ARCHETYPE_MAX || p->generation_flags != 0u ||
        (p->muted_families & (uint8_t)~SONG_PROJECT_FAMILY_MASK) != 0u ||
        p->mute_all > 1u || p->activity_level > SONG_PROJECT_ACTIVITY_DENSE ||
         p->playback_mode > SONG_PROJECT_PLAYBACK_LOOP ||
        !maths_sample_config_valid(&p->sample_config))
        return 0;
    n = song_project_encoded_size(p->page_count, p->generated_section_count, p->section_count);
    if (!n || n > SONG_PROJECT_STORAGE_MAX ||
        !song_project_sections_valid(p->generated_sections, p->generated_section_count) ||
        !song_project_sections_valid(p->sections, p->section_count))
        return 0;
    for (i = 0; i < p->page_count; ++i)
        if (p->pages[i].scene >= 4u || p->pages[i].flags != 0u) return 0;
    event_count = (size_t)p->page_count * SONG_PROJECT_EVENTS_PER_PAGE;
    for (i = 0; i < event_count; ++i) {
        const song_project_event_t *e = &p->events[i];
        if (e->type == 0u &&
            (e->flags != 0u || e->position != 0u || e->duration != 0u ||
             e->param_a != 0u || e->param_b != 0u)) return 0;
    }
    return 1;
}

static inline void song_project_write_section(uint8_t *out,
                                               const song_project_section_t *s)
{
    out[0] = s->start_bar; out[1] = s->length_bars; out[2] = s->scene;
    out[3] = s->role; out[4] = s->objectives; out[5] = s->flags;
    out[6] = 0u; out[7] = 0u;
}

static inline void song_project_read_section(song_project_section_t *s,
                                               const uint8_t *in)
{
    s->start_bar = in[0]; s->length_bars = in[1]; s->scene = in[2];
    s->role = in[3]; s->objectives = in[4]; s->flags = in[5];
    s->reserved[0] = 0u; s->reserved[1] = 0u; /* discard legacy repeat metadata */
}

static inline size_t song_project_encoded_size_for(const song_project_t *p)
{
    return p ? song_project_encoded_size(p->page_count, p->generated_section_count,
                                         p->section_count) : 0u;
}

static inline void song_project_write_sample_config(uint8_t *out,
                                                       const maths_sample_config_t *config)
{
    unsigned i;
    for (i = 0u; i < MATHS_SAMPLE_LANE_COUNT; ++i) {
        const maths_sample_lane_config_t *lane = &config->lane[i];
        uint8_t *dst = out + i * MATHS_SAMPLE_LANE_CONFIG_BYTES;
        dst[0] = lane->slot; dst[1] = lane->level;
        song_project_put_u16(dst + 2u, (uint16_t)lane->pitch_cents);
        dst[4] = lane->low_cut; dst[5] = lane->high_cut;
        song_project_put_u16(dst + 6u, lane->start);
        song_project_put_u16(dst + 8u, lane->end);
    }
}

static inline void song_project_read_sample_config(maths_sample_config_t *config,
                                                      const uint8_t *in)
{
    unsigned i;
    for (i = 0u; i < MATHS_SAMPLE_LANE_COUNT; ++i) {
        maths_sample_lane_config_t *lane = &config->lane[i];
        const uint8_t *src = in + i * MATHS_SAMPLE_LANE_CONFIG_BYTES;
        lane->slot = src[0]; lane->level = src[1];
        lane->pitch_cents = (int16_t)song_project_get_u16(src + 2u);
        lane->low_cut = src[4]; lane->high_cut = src[5];
        lane->start = song_project_get_u16(src + 6u);
        lane->end = song_project_get_u16(src + 8u);
    }
}

static inline int song_project_encode(const song_project_t *p, uint8_t *out,
                                      size_t capacity, size_t *written)
{
    size_t length, i, offset, event_count;
    if (written) *written = 0u;
    if (!out || !song_project_validate(p)) return 0;
    length = song_project_encoded_size_for(p);
    if (capacity < length) return 0;
    song_project_bytes_zero(out, length);
    song_project_bytes_copy(out, (const uint8_t *)SONG_PROJECT_MAGIC, 4u);
    song_project_put_u16(out + 4u, SONG_PROJECT_VERSION);
    song_project_put_u16(out + 6u, SONG_PROJECT_HEADER_SIZE);
    out[8] = p->source_slot; out[9] = p->flags;
    song_project_put_u32(out + 10u, p->source_fingerprint);
    song_project_put_u32(out + 14u, p->seed);
    out[18] = p->page_count; out[19] = SONG_PROJECT_EVENT_SIZE;
    song_project_put_u16(out + 20u, (uint16_t)(p->page_count * SONG_PROJECT_EVENTS_PER_PAGE));
    song_project_put_u16(out + 22u, (uint16_t)length);
    song_project_put_u32(out + 24u, p->revision);
    out[32] = p->archetype; out[33] = p->strategy; out[34] = p->generation_options;
    out[35] = p->generated_section_count; out[36] = p->section_count;
    out[37] = p->generation_flags;
    song_project_put_u16(out + 38u, p->planner_version);
    song_project_put_u32(out + 40u, p->generation_stream_seed);
    song_project_put_u32(out + 44u, p->structural_stream_seed);
    song_project_put_u32(out + 48u, p->gesture_stream_seed);
    song_project_put_u32(out + 52u, p->blueprint_revision);
    out[56] = p->muted_families;
    out[57] = p->mute_all;
    out[58] = p->activity_level;
    out[59] = p->playback_mode;
    /* 60..63 reserved zero; 28..31 CRC. */
    offset = SONG_PROJECT_HEADER_SIZE;
    for (i = 0; i < p->generated_section_count; ++i, offset += SONG_PROJECT_SECTION_SIZE)
        song_project_write_section(out + offset, &p->generated_sections[i]);
    for (i = 0; i < p->section_count; ++i, offset += SONG_PROJECT_SECTION_SIZE)
        song_project_write_section(out + offset, &p->sections[i]);
    for (i = 0; i < p->page_count; ++i, offset += SONG_PROJECT_PAGE_SIZE) {
        out[offset] = p->pages[i].scene; out[offset + 1u] = p->pages[i].objectives;
        out[offset + 2u] = p->pages[i].role; out[offset + 3u] = p->pages[i].flags;
    }
    event_count = (size_t)p->page_count * SONG_PROJECT_EVENTS_PER_PAGE;
    for (i = 0; i < event_count; ++i, offset += SONG_PROJECT_EVENT_SIZE) {
        const song_project_event_t *e = &p->events[i];
        out[offset] = e->type; out[offset + 1u] = e->flags; out[offset + 2u] = e->position;
        song_project_put_u16(out + offset + 3u, e->duration);
        out[offset + 5u] = e->param_a; out[offset + 6u] = e->param_b;
    }
    song_project_write_sample_config(out + SONG_PROJECT_HEADER_SIZE_V3, &p->sample_config);
    song_project_put_u32(out + 28u, song_project_crc32(out, length));
    if (written) *written = length;
    return 1;
}

static inline int song_project_wire_valid(const uint8_t *data, size_t length)
{
    size_t expected, i, offset, event_count;
    uint8_t pages, generated, sections;
    uint16_t version, header_size;
    if (!data || length < SONG_PROJECT_HEADER_SIZE_V3 || length > SONG_PROJECT_STORAGE_MAX)
        return 0;
    version = song_project_get_u16(data + 4u);
    header_size = song_project_get_u16(data + 6u);
    if (!song_project_bytes_equal(data, (const uint8_t *)SONG_PROJECT_MAGIC, 4u) ||
        !((version == SONG_PROJECT_VERSION_V3 && header_size == SONG_PROJECT_HEADER_SIZE_V3) ||
          ((version == SONG_PROJECT_VERSION_V4 || version == SONG_PROJECT_VERSION) &&
           header_size == SONG_PROJECT_HEADER_SIZE)) ||
        data[9] != 0u || data[19] != SONG_PROJECT_EVENT_SIZE || length < header_size)
        return 0;
    pages = data[18]; generated = data[35]; sections = data[36];
    if (data[8] >= 64u || pages == 0u || pages > SONG_PROJECT_MAX_PAGES ||
        generated > SONG_PROJECT_MAX_SECTIONS || sections == 0u ||
        sections > SONG_PROJECT_MAX_SECTIONS || data[32] > SONG_PROJECT_ARCHETYPE_MAX ||
        data[37] != 0u)
        return 0;
    expected = song_project_encoded_size(pages, generated, sections) - SONG_PROJECT_HEADER_SIZE + header_size;
    if (length != expected ||
        song_project_get_u16(data + 20u) != (uint16_t)(pages * SONG_PROJECT_EVENTS_PER_PAGE) ||
        song_project_get_u16(data + 22u) != expected ||
        song_project_get_u32(data + 28u) != song_project_crc32(data, length))
        return 0;
    if ((data[56] & (uint8_t)~SONG_PROJECT_FAMILY_MASK) != 0u ||
        data[57] > 1u || data[58] > SONG_PROJECT_ACTIVITY_DENSE) return 0;
    if (version == SONG_PROJECT_VERSION) {
        if (data[59] > SONG_PROJECT_PLAYBACK_LOOP) return 0;
        for (i = 60u; i < SONG_PROJECT_HEADER_SIZE_V3; ++i)
            if (data[i] != 0u) return 0;
    } else {
        for (i = 59u; i < SONG_PROJECT_HEADER_SIZE_V3; ++i)
            if (data[i] != 0u) return 0;
    }
    if (version >= SONG_PROJECT_VERSION_V4) {
        maths_sample_config_t config;
        song_project_read_sample_config(&config, data + SONG_PROJECT_HEADER_SIZE_V3);
        if (!maths_sample_config_valid(&config)) return 0;
    }
    offset = header_size;
    for (i = 0; i < (size_t)generated + sections; ++i, offset += SONG_PROJECT_SECTION_SIZE) {
        unsigned end = (unsigned)data[offset] + (unsigned)data[offset + 1u];
        size_t local = (i < generated) ? i : i - generated;
        if (data[offset + 1u] == 0u || data[offset] >= SONG_PROJECT_MAX_BARS ||
            end > SONG_PROJECT_MAX_BARS || data[offset + 2u] >= 4u ||
            (data[offset + 5u] & (uint8_t)~SONG_PROJECT_SECTION_FLAGS_MASK) != 0u)
            return 0;
        if (local != 0u) {
            size_t prev = offset - SONG_PROJECT_SECTION_SIZE;
            unsigned prev_end = (unsigned)data[prev] + (unsigned)data[prev + 1u];
            if (data[offset] < prev_end) return 0;
        }
    }
    for (i = 0; i < pages; ++i, offset += SONG_PROJECT_PAGE_SIZE)
        if (data[offset] >= 4u || data[offset + 3u] != 0u) return 0;
    event_count = (size_t)pages * SONG_PROJECT_EVENTS_PER_PAGE;
    for (i = 0; i < event_count; ++i, offset += SONG_PROJECT_EVENT_SIZE)
        if (data[offset] == 0u &&
            (data[offset + 1u] != 0u || data[offset + 2u] != 0u ||
             song_project_get_u16(data + offset + 3u) != 0u ||
             data[offset + 5u] != 0u || data[offset + 6u] != 0u))
            return 0;
    return 1;
}

/* Settings-only wire update: preserve every project byte except the three
 * settings fields and the CRC. Caller must perform persistent identity checks. */
static inline int song_project_wire_update_director_settings(
    uint8_t *data, size_t length, uint8_t muted_families,
    uint8_t mute_all, uint8_t activity_level)
{
    if (!data || !song_project_wire_valid(data, length) ||
        (muted_families & (uint8_t)~SONG_PROJECT_FAMILY_MASK) != 0u ||
        mute_all > 1u || activity_level > SONG_PROJECT_ACTIVITY_DENSE)
        return 0;
    data[56] = muted_families;
    data[57] = mute_all;
    data[58] = activity_level;
    data[28] = data[29] = data[30] = data[31] = 0u;
    song_project_put_u32(data + 28u, song_project_crc32(data, length));
    return song_project_wire_valid(data, length);
}

static inline int song_project_decode(const uint8_t *data, size_t length,
                                      song_project_t *p)
{
    size_t offset, i, event_count;
    uint8_t pages, generated, sections;
    if (!p || !song_project_wire_valid(data, length)) return 0;
    pages = data[18]; generated = data[35]; sections = data[36];
    song_project_bytes_zero((uint8_t *)p, sizeof(*p));
    p->source_slot = data[8]; p->flags = data[9];
    p->source_fingerprint = song_project_get_u32(data + 10u);
    p->seed = song_project_get_u32(data + 14u);
    p->page_count = pages; p->revision = song_project_get_u32(data + 24u);
    p->archetype = data[32]; p->strategy = data[33]; p->generation_options = data[34];
    p->generated_section_count = generated; p->section_count = sections;
    p->generation_flags = data[37]; p->planner_version = song_project_get_u16(data + 38u);
    p->generation_stream_seed = song_project_get_u32(data + 40u);
    p->structural_stream_seed = song_project_get_u32(data + 44u);
    p->gesture_stream_seed = song_project_get_u32(data + 48u);
    p->blueprint_revision = song_project_get_u32(data + 52u);
    p->muted_families = data[56];
    p->mute_all = data[57];
    p->activity_level = data[58];
    p->playback_mode = song_project_get_u16(data + 4u) == SONG_PROJECT_VERSION ?
                       data[59] : SONG_PROJECT_PLAYBACK_ONCE;
    maths_sample_config_defaults(&p->sample_config);
    if (song_project_get_u16(data + 4u) >= SONG_PROJECT_VERSION_V4)
        song_project_read_sample_config(&p->sample_config, data + SONG_PROJECT_HEADER_SIZE_V3);
    offset = song_project_get_u16(data + 6u);
    for (i = 0; i < generated; ++i, offset += SONG_PROJECT_SECTION_SIZE)
        song_project_read_section(&p->generated_sections[i], data + offset);
    for (i = 0; i < sections; ++i, offset += SONG_PROJECT_SECTION_SIZE)
        song_project_read_section(&p->sections[i], data + offset);
    for (i = 0; i < pages; ++i, offset += SONG_PROJECT_PAGE_SIZE) {
        p->pages[i].scene = data[offset]; p->pages[i].objectives = data[offset + 1u];
        p->pages[i].role = data[offset + 2u]; p->pages[i].flags = data[offset + 3u];
    }
    event_count = (size_t)pages * SONG_PROJECT_EVENTS_PER_PAGE;
    for (i = 0; i < event_count; ++i, offset += SONG_PROJECT_EVENT_SIZE) {
        song_project_event_t *e = &p->events[i];
        e->type = data[offset]; e->flags = data[offset + 1u]; e->position = data[offset + 2u];
        e->duration = song_project_get_u16(data + offset + 3u);
        e->param_a = data[offset + 5u]; e->param_b = data[offset + 6u];
    }
    return song_project_validate(p);
}
