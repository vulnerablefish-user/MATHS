/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9D-A: bounded per-section gesture budget accounting. */
#pragma once
#include <stdint.h>

#define SONG_BUDGET_CLASS_COUNT 3u
#define SONG_BUDGET_MAX_RESERVATIONS 8u

typedef enum {
    SONG_BUDGET_STRUCTURAL = 0,
    SONG_BUDGET_DEVELOPMENT = 1,
    SONG_BUDGET_DETAIL = 2
} song_budget_class_t;

typedef struct {
    uint32_t token;
    uint8_t cost[SONG_BUDGET_CLASS_COUNT];
    uint8_t active;
} song_budget_reservation_t;

typedef struct {
    uint8_t initialized;
    uint8_t section_index;
    uint8_t limit[SONG_BUDGET_CLASS_COUNT];
    uint16_t committed[SONG_BUDGET_CLASS_COUNT];
    uint16_t reserved[SONG_BUDGET_CLASS_COUNT];
    uint32_t next_token;
    song_budget_reservation_t reservations[SONG_BUDGET_MAX_RESERVATIONS];
} song_budget_t;

/* Initialise once before beginning the first section. */
void song_budget_init(song_budget_t *budget);

/* Begin a section with explicit Structural/Development/Detail ceilings.
 * This resets section usage and invalidates any outstanding reservations.
 * Call only on a genuine section entry, not on every opportunity. */
int song_budget_begin_section(song_budget_t *budget, uint8_t section_index,
                              const uint8_t limits[SONG_BUDGET_CLASS_COUNT]);

/* Reserve a non-zero three-class cost before scheduling/accepting a gesture.
 * On failure, returns 0 and writes token 0. */
int song_budget_reserve(song_budget_t *budget,
                        const uint8_t cost[SONG_BUDGET_CLASS_COUNT],
                        uint32_t *token);

/* Commit a reservation when the accepted gesture starts execution. */
int song_budget_commit(song_budget_t *budget, uint32_t token);

/* Cancel an unstarted reservation and return its capacity. */
int song_budget_cancel(song_budget_t *budget, uint32_t token);

/* Read-only accounting queries. Invalid state/class returns zero. */
uint16_t song_budget_remaining(const song_budget_t *budget, unsigned budget_class);
uint16_t song_budget_committed(const song_budget_t *budget, unsigned budget_class);
uint16_t song_budget_reserved(const song_budget_t *budget, unsigned budget_class);
