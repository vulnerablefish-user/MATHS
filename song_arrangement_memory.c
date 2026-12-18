/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9D-B: production bounded Arrangement Memory. */
#include "song_arrangement_memory.h"

static void memory_clear_bytes(void *memory, unsigned size)
{
    uint8_t *p = (uint8_t *)memory;
    while (size--)
        *p++ = 0u;
}

void song_memory_init(song_arrangement_memory_t *memory)
{
    if (!memory)
        return;
    memory_clear_bytes(memory, (unsigned)sizeof *memory);
    memory->initialized = 1u;
}

void song_memory_reset(song_arrangement_memory_t *memory)
{
    if (!memory)
        return;
    song_memory_init(memory);
}

int song_memory_record_gesture(song_arrangement_memory_t *memory,
                               uint8_t candidate_id,
                               uint32_t absolute_bar,
                               uint8_t section_index,
                               uint8_t section_role,
                               uint32_t opportunities)
{
    song_memory_gesture_record_t *record;
    if (!memory || !memory->initialized || !candidate_id || !opportunities)
        return 0;
    record = &memory->gestures[memory->gesture_write];
    record->absolute_bar = absolute_bar;
    record->opportunities = opportunities;
    record->candidate_id = candidate_id;
    record->section_index = section_index;
    record->section_role = section_role;
    memory->gesture_write =
        (uint8_t)((memory->gesture_write + 1u) % SONG_MEMORY_GESTURE_CAPACITY);
    if (memory->gesture_count < SONG_MEMORY_GESTURE_CAPACITY)
        ++memory->gesture_count;
    return 1;
}

int song_memory_record_section(song_arrangement_memory_t *memory,
                               uint8_t section_index,
                               const song_project_section_t *section,
                               uint32_t absolute_bar)
{
    song_memory_section_record_t *record;
    if (!memory || !memory->initialized || !section ||
        section->length_bars == 0u || section->scene >= 4u)
        return 0;
    record = &memory->sections[memory->section_write];
    record->absolute_bar = absolute_bar;
    record->section_index = section_index;
    record->scene = section->scene;
    record->role = section->role;
    record->start_bar = section->start_bar;
    record->length_bars = section->length_bars;
    record->repeat_ref = section->repeat_ref;
    memory->section_write =
        (uint8_t)((memory->section_write + 1u) % SONG_MEMORY_SECTION_CAPACITY);
    if (memory->section_count < SONG_MEMORY_SECTION_CAPACITY)
        ++memory->section_count;
    return 1;
}

static uint8_t gesture_oldest_index(const song_arrangement_memory_t *memory)
{
    return (uint8_t)((memory->gesture_write + SONG_MEMORY_GESTURE_CAPACITY -
                      memory->gesture_count) % SONG_MEMORY_GESTURE_CAPACITY);
}

static uint8_t section_oldest_index(const song_arrangement_memory_t *memory)
{
    return (uint8_t)((memory->section_write + SONG_MEMORY_SECTION_CAPACITY -
                      memory->section_count) % SONG_MEMORY_SECTION_CAPACITY);
}

uint8_t song_memory_gesture_count(const song_arrangement_memory_t *memory,
                                  uint8_t candidate_id,
                                  uint32_t now_bar,
                                  uint32_t window_bars,
                                  uint8_t role_filter,
                                  uint32_t opportunity_filter)
{
    unsigned i;
    uint8_t count = 0u;
    uint8_t oldest;
    if (!memory || !memory->initialized || !candidate_id)
        return 0u;
    oldest = gesture_oldest_index(memory);
    for (i = 0u; i < memory->gesture_count; ++i) {
        uint8_t slot = (uint8_t)((oldest + i) % SONG_MEMORY_GESTURE_CAPACITY);
        const song_memory_gesture_record_t *r = &memory->gestures[slot];
        uint32_t age = now_bar - r->absolute_bar;
        if (r->candidate_id != candidate_id || age > window_bars)
            continue;
        if (role_filter != SONG_MEMORY_ANY_ROLE &&
            r->section_role != role_filter)
            continue;
        if (opportunity_filter &&
            !(r->opportunities & opportunity_filter))
            continue;
        ++count;
    }
    return count;
}

int song_memory_gesture_last_bar(const song_arrangement_memory_t *memory,
                                 uint8_t candidate_id,
                                 uint32_t *absolute_bar)
{
    unsigned i;
    uint8_t oldest;
    int found = 0;
    uint32_t newest_bar = 0u;
    if (!memory || !memory->initialized || !candidate_id || !absolute_bar)
        return 0;
    oldest = gesture_oldest_index(memory);
    for (i = 0u; i < memory->gesture_count; ++i) {
        uint8_t slot = (uint8_t)((oldest + i) % SONG_MEMORY_GESTURE_CAPACITY);
        const song_memory_gesture_record_t *r = &memory->gestures[slot];
        if (r->candidate_id == candidate_id) {
            /* The most recently recorded matching item is the final one in
               chronological order, including equal-bar decisions. */
            newest_bar = r->absolute_bar;
            found = 1;
        }
    }
    if (!found)
        return 0;
    *absolute_bar = newest_bar;
    return 1;
}

uint8_t song_memory_repeat_count(const song_arrangement_memory_t *memory,
                                 uint8_t source_section_index)
{
    unsigned i;
    uint8_t count = 0u;
    uint8_t oldest;
    if (!memory || !memory->initialized)
        return 0u;
    oldest = section_oldest_index(memory);
    for (i = 0u; i < memory->section_count; ++i) {
        uint8_t slot = (uint8_t)((oldest + i) % SONG_MEMORY_SECTION_CAPACITY);
        if (memory->sections[slot].repeat_ref == source_section_index)
            ++count;
    }
    return count;
}

uint8_t song_memory_scene_count(const song_arrangement_memory_t *memory,
                                uint8_t scene)
{
    unsigned i;
    uint8_t count = 0u;
    uint8_t oldest;
    if (!memory || !memory->initialized || scene >= 4u)
        return 0u;
    oldest = section_oldest_index(memory);
    for (i = 0u; i < memory->section_count; ++i) {
        uint8_t slot = (uint8_t)((oldest + i) % SONG_MEMORY_SECTION_CAPACITY);
        if (memory->sections[slot].scene == scene)
            ++count;
    }
    return count;
}

int song_memory_get_gesture(const song_arrangement_memory_t *memory,
                            uint8_t chronological_index,
                            song_memory_gesture_record_t *record)
{
    uint8_t slot;
    if (!memory || !memory->initialized || !record ||
        chronological_index >= memory->gesture_count)
        return 0;
    slot = (uint8_t)((gesture_oldest_index(memory) + chronological_index) %
                     SONG_MEMORY_GESTURE_CAPACITY);
    *record = memory->gestures[slot];
    return 1;
}

int song_memory_get_section(const song_arrangement_memory_t *memory,
                            uint8_t chronological_index,
                            song_memory_section_record_t *record)
{
    uint8_t slot;
    if (!memory || !memory->initialized || !record ||
        chronological_index >= memory->section_count)
        return 0;
    slot = (uint8_t)((section_oldest_index(memory) + chronological_index) %
                     SONG_MEMORY_SECTION_CAPACITY);
    *record = memory->sections[slot];
    return 1;
}
