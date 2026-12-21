/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 12D-1: bounded authored-event timeline scanner. */
#include "song_event_player.h"
#include "song_event_catalog.h"

static void song_event_player_zero(void *memory, unsigned size)
{
    uint8_t *p = (uint8_t *)memory;
    while (size--) *p++ = 0u;
}

void song_event_player_init(song_event_player_t *player)
{
    if (player) {
        song_event_player_zero(player, (unsigned)sizeof *player);
        player->start_armed = 1u;
    }
}

uint8_t song_event_player_state(const song_event_player_t *player,
                                unsigned event_index)
{
    if (!player || event_index >= SONG_PROJECT_MAX_EVENTS)
        return SONG_EVENT_PLAYER_PENDING;
    return player->state[event_index];
}

static uint64_t song_event_player_event_start(unsigned event_index,
                                               const song_project_event_t *event)
{
    unsigned page = event_index / SONG_PROJECT_EVENTS_PER_PAGE;
    unsigned page_slot = event_index % SONG_PROJECT_EVENTS_PER_PAGE;
    unsigned bar = page * SONG_PROJECT_BARS_PER_PAGE + page_slot / 4u;
    return (uint64_t)bar * 16u + (uint64_t)event->position;
}

static void song_event_player_cancel_active(song_event_player_t *player,
                                             song_event_player_result_t *result)
{
    unsigned i;
    for (i = 0u; i < SONG_PROJECT_MAX_EVENTS; ++i) {
        if (player->state[i] == SONG_EVENT_PLAYER_ACTIVE) {
            player->state[i] = SONG_EVENT_PLAYER_CANCELLED;
            ++result->cancelled;
        }
    }
}

static void song_event_player_scan(song_event_player_t *player,
                                   const song_project_t *project,
                                   uint8_t total_bars,
                                   uint64_t current_index,
                                   song_event_player_result_t *result)
{
    unsigned i;
    for (i = 0u; i < SONG_PROJECT_MAX_EVENTS; ++i) {
        const song_project_event_t *event = &project->events[i];
        uint64_t start_index, end_index;
        unsigned page = i / SONG_PROJECT_EVENTS_PER_PAGE;
        unsigned page_slot = i % SONG_PROJECT_EVENTS_PER_PAGE;
        unsigned event_bar = page * SONG_PROJECT_BARS_PER_PAGE + page_slot / 4u;

        if (player->state[i] == SONG_EVENT_PLAYER_ACTIVE) {
            start_index = song_event_player_event_start(i, event);
            end_index = start_index + (event->duration ? event->duration : 1u);
            if (current_index >= end_index) {
                player->state[i] = SONG_EVENT_PLAYER_COMPLETE;
                ++result->completed;
            }
            continue;
        }
        if (player->state[i] != SONG_EVENT_PLAYER_PENDING || event->type == 0u ||
            event_bar >= total_bars)
            continue;
        if ((event->flags & SONG_PROJECT_EVENT_FLAG_DISABLED) != 0u ||
            event->position >= 16u ||
            (event->flags & (uint8_t)~SONG_PROJECT_EVENT_FLAGS_MASK) != 0u ||
            !song_event_definition(event->type)) {
            player->state[i] = SONG_EVENT_PLAYER_SKIPPED;
            ++result->skipped;
            continue;
        }

        start_index = song_event_player_event_start(i, event);
        if (start_index < current_index) {
            player->state[i] = SONG_EVENT_PLAYER_SKIPPED;
            ++result->skipped;
        } else if (start_index == current_index) {
            player->state[i] = SONG_EVENT_PLAYER_ACTIVE;
            /* The project layout guarantees at most four records per bar. */
            if (result->started < SONG_EVENT_PLAYER_MAX_STARTS_PER_OPPORTUNITY)
                result->started_indices[result->started] = (uint16_t)i;
            ++result->started;
            /* Zero duration is treated as one grid unit, never as an instant. */
            if (current_index >= start_index + (event->duration ? event->duration : 1u)) {
                player->state[i] = SONG_EVENT_PLAYER_COMPLETE;
                ++result->completed;
            }
        }
    }
}

int song_event_player_update(song_event_player_t *player,
                             const song_project_t *project,
                             uint8_t transport_running,
                             uint8_t total_bars,
                             uint32_t local_bar,
                             uint8_t position,
                             uint32_t discontinuity,
                             uint8_t opportunity,
                             song_event_player_result_t *result)
{
    uint64_t current_index;
    if (!result)
        return 0;
    song_event_player_zero(result, (unsigned)sizeof *result);
    if (!player)
        return 0;

    player->last_started = 0u;
    player->last_completed = 0u;
    player->last_skipped = 0u;
    player->last_cancelled = 0u;

    if (!transport_running || !project) {
        song_event_player_cancel_active(player, result);
        if (player->initialized || !project)
            player->start_armed = 0u;
        player->initialized = 0u;
        player->last_cancelled = result->cancelled;
        return 1;
    }
    if (position >= 16u || local_bar >= total_bars) {
        song_event_player_cancel_active(player, result);
        player->initialized = 0u;
        result->discontinuity = 1u;
        player->last_cancelled = result->cancelled;
        return 1;
    }

    current_index = (uint64_t)local_bar * 16u + (uint64_t)position;
    if (!player->initialized || player->last_discontinuity != discontinuity) {
        uint8_t fresh_start = (uint8_t)(!player->initialized && player->start_armed);
        if (player->initialized)
            result->discontinuity = 1u;
        song_event_player_cancel_active(player, result);
        player->initialized = 1u;
        player->last_discontinuity = discontinuity;
        player->last_index = current_index;
        result->anchor = 1u;
        /* Only a fresh playback may start at position zero. Never fire an
         * event merely because playback was armed mid-bar or the clock jumped. */
        if (fresh_start && position == 0u)
            song_event_player_scan(player, project, total_bars,
                                   current_index, result);
        player->start_armed = 0u;
    } else if (current_index < player->last_index) {
        song_event_player_cancel_active(player, result);
        player->last_index = current_index;
        result->anchor = 1u;
        result->discontinuity = 1u;
    } else if (current_index > player->last_index && opportunity) {
        player->last_index = current_index;
        result->opportunity = 1u;
        song_event_player_scan(player, project, total_bars,
                               current_index, result);
    }

    /* Terminal records remain terminal for this playback pass. */
    player->last_started = result->started;
    player->last_completed = result->completed;
    player->last_skipped = result->skipped;
    player->last_cancelled = result->cancelled;
    return 1;
}
