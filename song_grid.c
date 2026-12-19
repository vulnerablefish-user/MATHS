/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 10C: deterministic 16th-note grid detector. */
#include "song_grid.h"
static void song_grid_clear(void *memory, unsigned size)
{
    uint8_t *p = (uint8_t *)memory;
    while (size--) *p++ = 0u;
}
void song_grid_init(song_grid_t *grid)
{
    if (grid) song_grid_clear(grid, (unsigned)sizeof *grid);
}
static uint8_t song_grid_slot(float tau)
{
    unsigned slot;
    if (!(tau >= 0.0f)) tau = 0.0f;
    if (tau >= 1.0f) tau = 0.99999994f;
    slot = (unsigned)(tau * (float)SONG_GRID_SLOTS_PER_BAR);
    if (slot >= SONG_GRID_SLOTS_PER_BAR) slot = SONG_GRID_SLOTS_PER_BAR - 1u;
    return (uint8_t)slot;
}
static void song_grid_anchor(song_grid_t *grid, uint32_t bar,
                             uint8_t slot, uint32_t discontinuity)
{
    grid->initialized = 1u;
    grid->last_bar = bar;
    grid->last_slot = slot;
    grid->discontinuity = discontinuity;
}
int song_grid_update(song_grid_t *grid, uint8_t transport_running,
                     uint32_t bar, float tau, uint32_t discontinuity,
                     song_grid_result_t *result)
{
    uint8_t slot;
    uint64_t previous_index, current_index, delta;
    if (!result) return 0;
    song_grid_clear(result, (unsigned)sizeof *result);
    if (!grid) return 0;
    if (!transport_running) {
        grid->initialized = 0u;
        return 1;
    }
    slot = song_grid_slot(tau);
    current_index = (uint64_t)bar * (uint64_t)SONG_GRID_SLOTS_PER_BAR + (uint64_t)slot;
    if (!grid->initialized || grid->discontinuity != discontinuity) {
        song_grid_anchor(grid, bar, slot, discontinuity);
        return 1;
    }
    previous_index = (uint64_t)grid->last_bar *
                     (uint64_t)SONG_GRID_SLOTS_PER_BAR + (uint64_t)grid->last_slot;
    if (current_index <= previous_index) {
        if (current_index < previous_index)
            song_grid_anchor(grid, bar, slot, discontinuity);
        return 1;
    }
    delta = current_index - previous_index;
    {
        uint8_t crossed_bar = (uint8_t)(bar != grid->last_bar);
        song_grid_anchor(grid, bar, slot, discontinuity);
        result->opportunity = 1u;
        result->bar_boundary = crossed_bar;
    }
    result->slot = slot;
    result->bar = bar;
    result->index = current_index;
    if (delta > 1u) {
        uint64_t missed = delta - 1u;
        result->skipped = missed > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)missed;
    }
    return 1;
}
