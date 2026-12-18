/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9D-A: production per-section budget accounting. */
#include "song_budget.h"

static void budget_clear_bytes(void *memory, unsigned size)
{
    unsigned char *p = (unsigned char *)memory;
    while (size--)
        *p++ = 0u;
}

static int budget_find_reservation(const song_budget_t *budget, uint32_t token)
{
    unsigned i;
    if (!budget || !token)
        return -1;
    for (i = 0u; i < SONG_BUDGET_MAX_RESERVATIONS; ++i) {
        if (budget->reservations[i].active &&
            budget->reservations[i].token == token)
            return (int)i;
    }
    return -1;
}

static uint32_t budget_next_token(song_budget_t *budget)
{
    unsigned attempt;
    for (attempt = 0u; attempt <= SONG_BUDGET_MAX_RESERVATIONS; ++attempt) {
        uint32_t candidate = budget->next_token++;
        if (!budget->next_token)
            budget->next_token = 1u;
        if (candidate && budget_find_reservation(budget, candidate) < 0)
            return candidate;
    }
    return 0u;
}

void song_budget_init(song_budget_t *budget)
{
    if (!budget)
        return;
    budget_clear_bytes(budget, (unsigned)sizeof *budget);
    budget->next_token = 1u;
    budget->initialized = 1u;
}

int song_budget_begin_section(song_budget_t *budget, uint8_t section_index,
                              const uint8_t limits[SONG_BUDGET_CLASS_COUNT])
{
    uint32_t next_token;
    if (!budget || !budget->initialized || !limits)
        return 0;

    /* Keep token generation monotonic across section resets so an old ticket
       cannot accidentally name a new reservation in the next section. */
    next_token = budget->next_token ? budget->next_token : 1u;
    budget_clear_bytes(budget->committed, (unsigned)sizeof budget->committed);
    budget_clear_bytes(budget->reserved, (unsigned)sizeof budget->reserved);
    budget_clear_bytes(budget->reservations, (unsigned)sizeof budget->reservations);
    budget->section_index = section_index;
    budget->limit[SONG_BUDGET_STRUCTURAL] = limits[SONG_BUDGET_STRUCTURAL];
    budget->limit[SONG_BUDGET_DEVELOPMENT] = limits[SONG_BUDGET_DEVELOPMENT];
    budget->limit[SONG_BUDGET_DETAIL] = limits[SONG_BUDGET_DETAIL];
    budget->next_token = next_token;
    return 1;
}

int song_budget_reserve(song_budget_t *budget,
                        const uint8_t cost[SONG_BUDGET_CLASS_COUNT],
                        uint32_t *token)
{
    unsigned i, slot;
    int nonzero = 0;
    uint32_t new_token;

    if (token)
        *token = 0u;
    if (!budget || !budget->initialized || !cost || !token)
        return 0;

    for (i = 0u; i < SONG_BUDGET_CLASS_COUNT; ++i) {
        uint16_t total;
        if (cost[i])
            nonzero = 1;
        total = (uint16_t)(budget->committed[i] + budget->reserved[i] + cost[i]);
        if (total > budget->limit[i])
            return 0;
    }
    if (!nonzero)
        return 0;

    for (slot = 0u; slot < SONG_BUDGET_MAX_RESERVATIONS; ++slot) {
        if (!budget->reservations[slot].active)
            break;
    }
    if (slot >= SONG_BUDGET_MAX_RESERVATIONS)
        return 0;

    new_token = budget_next_token(budget);
    if (!new_token)
        return 0;

    budget->reservations[slot].token = new_token;
    budget->reservations[slot].cost[0] = cost[0];
    budget->reservations[slot].cost[1] = cost[1];
    budget->reservations[slot].cost[2] = cost[2];
    budget->reservations[slot].active = 1u;
    for (i = 0u; i < SONG_BUDGET_CLASS_COUNT; ++i)
        budget->reserved[i] = (uint16_t)(budget->reserved[i] + cost[i]);
    *token = new_token;
    return 1;
}

int song_budget_commit(song_budget_t *budget, uint32_t token)
{
    unsigned i;
    int slot = budget_find_reservation(budget, token);
    song_budget_reservation_t *reservation;
    if (!budget || !budget->initialized || slot < 0)
        return 0;
    reservation = &budget->reservations[(unsigned)slot];
    for (i = 0u; i < SONG_BUDGET_CLASS_COUNT; ++i) {
        if (budget->reserved[i] < reservation->cost[i] ||
            (uint16_t)(budget->committed[i] + reservation->cost[i]) > budget->limit[i])
            return 0;
    }
    for (i = 0u; i < SONG_BUDGET_CLASS_COUNT; ++i) {
        budget->reserved[i] = (uint16_t)(budget->reserved[i] - reservation->cost[i]);
        budget->committed[i] = (uint16_t)(budget->committed[i] + reservation->cost[i]);
    }
    budget_clear_bytes(reservation, (unsigned)sizeof *reservation);
    return 1;
}

int song_budget_cancel(song_budget_t *budget, uint32_t token)
{
    unsigned i;
    int slot = budget_find_reservation(budget, token);
    song_budget_reservation_t *reservation;
    if (!budget || !budget->initialized || slot < 0)
        return 0;
    reservation = &budget->reservations[(unsigned)slot];
    for (i = 0u; i < SONG_BUDGET_CLASS_COUNT; ++i) {
        if (budget->reserved[i] < reservation->cost[i])
            return 0;
    }
    for (i = 0u; i < SONG_BUDGET_CLASS_COUNT; ++i)
        budget->reserved[i] = (uint16_t)(budget->reserved[i] - reservation->cost[i]);
    budget_clear_bytes(reservation, (unsigned)sizeof *reservation);
    return 1;
}

uint16_t song_budget_remaining(const song_budget_t *budget, unsigned budget_class)
{
    uint16_t used;
    if (!budget || !budget->initialized || budget_class >= SONG_BUDGET_CLASS_COUNT)
        return 0u;
    used = (uint16_t)(budget->committed[budget_class] + budget->reserved[budget_class]);
    if (used >= budget->limit[budget_class])
        return 0u;
    return (uint16_t)(budget->limit[budget_class] - used);
}

uint16_t song_budget_committed(const song_budget_t *budget, unsigned budget_class)
{
    if (!budget || !budget->initialized || budget_class >= SONG_BUDGET_CLASS_COUNT)
        return 0u;
    return budget->committed[budget_class];
}

uint16_t song_budget_reserved(const song_budget_t *budget, unsigned budget_class)
{
    if (!budget || !budget->initialized || budget_class >= SONG_BUDGET_CLASS_COUNT)
        return 0u;
    return budget->reserved[budget_class];
}
