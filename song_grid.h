/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 10C: 16-opportunity-per-bar transport grid. */
#pragma once
#include <stdint.h>
#define SONG_GRID_SLOTS_PER_BAR 16u
typedef struct {
    uint8_t initialized;
    uint8_t last_slot;
    uint32_t last_bar;
    uint32_t discontinuity;
} song_grid_t;
typedef struct {
    uint8_t opportunity;
    uint8_t bar_boundary;
    uint8_t slot;
    uint32_t bar;
    uint32_t skipped;
    uint64_t index;
} song_grid_result_t;
void song_grid_init(song_grid_t *grid);
/* First poll, stop, discontinuity, and backwards movement only re-anchor.
 * Forward jumps emit exactly the latest opportunity; no backlog is kept. */
int song_grid_update(song_grid_t *grid, uint8_t transport_running,
                     uint32_t bar, float tau, uint32_t discontinuity,
                     song_grid_result_t *result);
