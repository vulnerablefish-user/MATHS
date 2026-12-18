/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9D-B: bounded, passive Arrangement Memory. */
#pragma once
#include <stdint.h>
#include "song_project.h"

#define SONG_MEMORY_GESTURE_CAPACITY 8u
#define SONG_MEMORY_SECTION_CAPACITY 8u
#define SONG_MEMORY_ANY_ROLE 0xFFu

typedef struct {
    uint32_t absolute_bar;
    uint32_t opportunities;
    uint8_t candidate_id;
    uint8_t section_index;
    uint8_t section_role;
} song_memory_gesture_record_t;

typedef struct {
    uint32_t absolute_bar;
    uint8_t section_index;
    uint8_t scene;
    uint8_t role;
    uint8_t start_bar;
    uint8_t length_bars;
    uint8_t repeat_ref;
} song_memory_section_record_t;

typedef struct {
    uint8_t initialized;
    uint8_t gesture_write;
    uint8_t gesture_count;
    uint8_t section_write;
    uint8_t section_count;
    song_memory_gesture_record_t gestures[SONG_MEMORY_GESTURE_CAPACITY];
    song_memory_section_record_t sections[SONG_MEMORY_SECTION_CAPACITY];
} song_arrangement_memory_t;

/* Initialise a new project's memory. No dynamic allocation. */
void song_memory_init(song_arrangement_memory_t *memory);
/* Explicitly clear both histories, retaining a valid initialized state. */
void song_memory_reset(song_arrangement_memory_t *memory);

/* Record only a final accepted Director decision, after eligibility/budget checks.
 * Candidate ID zero and an empty opportunity mask are rejected. */
int song_memory_record_gesture(song_arrangement_memory_t *memory,
                               uint8_t candidate_id,
                               uint32_t absolute_bar,
                               uint8_t section_index,
                               uint8_t section_role,
                               uint32_t opportunities);

/* Record a genuine section entry using the authoritative Blueprint section.
 * Repeated updates within the same section must not call this again. */
int song_memory_record_section(song_arrangement_memory_t *memory,
                               uint8_t section_index,
                               const song_project_section_t *section,
                               uint32_t absolute_bar);

/* Read-only queries. Window is inclusive: age <= window_bars.
 * Unsigned bar subtraction supports normal 32-bit counter wrap. */
uint8_t song_memory_gesture_count(const song_arrangement_memory_t *memory,
                                  uint8_t candidate_id,
                                  uint32_t now_bar,
                                  uint32_t window_bars,
                                  uint8_t role_filter,
                                  uint32_t opportunity_filter);
int song_memory_gesture_last_bar(const song_arrangement_memory_t *memory,
                                 uint8_t candidate_id,
                                 uint32_t *absolute_bar);
uint8_t song_memory_repeat_count(const song_arrangement_memory_t *memory,
                                 uint8_t source_section_index);
uint8_t song_memory_scene_count(const song_arrangement_memory_t *memory,
                                uint8_t scene);

/* Chronological copy-out access: oldest retained record is index zero.
 * Returns zero for invalid index/state/output. */
int song_memory_get_gesture(const song_arrangement_memory_t *memory,
                            uint8_t chronological_index,
                            song_memory_gesture_record_t *record);
int song_memory_get_section(const song_arrangement_memory_t *memory,
                            uint8_t chronological_index,
                            song_memory_section_record_t *record);
