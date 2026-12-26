/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 10C: single-pending-decision lifecycle scheduler. */
#include "song_scheduler.h"

static void scheduler_clear(void *memory, unsigned size)
{
    uint8_t *p = (uint8_t *)memory;
    while (size--) *p++ = 0u;
}
static void result_clear(song_scheduler_result_t *r)
{
    scheduler_clear(r, (unsigned)sizeof *r);
}
void song_scheduler_init(song_scheduler_t *s)
{
    if (s) scheduler_clear(s, (unsigned)sizeof *s);
}
static int context_matches(const song_scheduler_t *s,
                           const song_scheduler_context_t *c)
{
    return c->transport_running && c->section_active &&
           c->section_index == s->section_index &&
           c->phrase_serial == s->phrase_serial &&
           c->discontinuity == s->discontinuity &&
           c->project_generation == s->project_generation;
}
static void report_cancel(song_scheduler_t *s, song_scheduler_result_t *r)
{
    /* Repeat the request until the caller confirms Director cancellation. */
    s->cancel_requested = 1u;
    r->cancelled = 1u;
    r->cancel_token = s->reservation_token;
}
static void report_start(song_scheduler_t *s, const song_grid_result_t *g,
                         song_scheduler_result_t *r)
{
    if (!s->pending || s->start_reported || !g || !g->opportunity) return;
    s->start_reported = 1u;
    r->start_ready = 1u;
    r->candidate_id = s->candidate_id;
    r->start_token = s->reservation_token;
    r->grid_index = g->index;
}
int song_scheduler_update(song_scheduler_t *s,
                          const song_scheduler_context_t *c,
                          const song_grid_result_t *g,
                          song_scheduler_result_t *r)
{
    if (!r) return 0;
    result_clear(r);
    if (!s || !c) return 0;
    if (!s->pending) return 1;
    if (s->cancel_requested || !context_matches(s, c)) {
        report_cancel(s, r);
        return 1;
    }
    report_start(s, g, r);
    return 1;
}
int song_scheduler_accept(song_scheduler_t *s,
                          const song_scheduler_decision_t *d,
                          const song_scheduler_context_t *c,
                          const song_grid_result_t *g,
                          song_scheduler_result_t *r)
{
    if (!r) return 0;
    result_clear(r);
    if (!s || !d || !c || s->pending || !d->valid ||
        !d->reservation_token || !d->candidate_id ||
        !c->transport_running || !c->section_active || !c->phrase_serial)
        return 0;
    s->pending = 1u;
    s->start_reported = 0u;
    s->candidate_id = d->candidate_id;
    s->section_index = c->section_index;
    s->reservation_token = d->reservation_token;
    s->phrase_serial = c->phrase_serial;
    s->discontinuity = c->discontinuity;
    s->project_generation = c->project_generation;
    /* A decision accepted on a grid poll may start on that observed cell. */
    report_start(s, g, r);
    return 1;
}
int song_scheduler_cancel(song_scheduler_t *s, song_scheduler_result_t *r)
{
    if (!r) return 0;
    result_clear(r);
    if (!s || !s->pending) return 0;
    report_cancel(s, r);
    return 1;
}
int song_scheduler_cancel_confirm(song_scheduler_t *s, uint32_t token)
{
    if (!s || !s->pending || !s->cancel_requested || !token ||
        s->reservation_token != token) return 0;
    scheduler_clear(s, (unsigned)sizeof *s);
    return 1;
}
int song_scheduler_finish(song_scheduler_t *s, uint32_t token)
{
    if (!s || !s->pending || s->cancel_requested || !token ||
        s->reservation_token != token || !s->start_reported) return 0;
    scheduler_clear(s, (unsigned)sizeof *s);
    return 1;
}

/* Stage 12E-I-A6: pool operations are token-addressed. A result is returned
 * per slot by update so simultaneous opportunities cannot overwrite each
 * other's start/cancel notification. */
song_scheduler_t *song_scheduler_pool_find_token(song_scheduler_pool_t *pool,
                                                 uint32_t token)
{
    unsigned i;
    if (!pool || !token) return (song_scheduler_t *)0;
    for (i = 0u; i < SONG_SCHEDULER_POOL_CAPACITY; ++i) {
        song_scheduler_t *s = &pool->slots[i];
        if (s->pending && s->reservation_token == token)
            return s;
    }
    return (song_scheduler_t *)0;
}

void song_scheduler_pool_init(song_scheduler_pool_t *pool)
{
    unsigned i;
    if (!pool) return;
    for (i = 0u; i < SONG_SCHEDULER_POOL_CAPACITY; ++i)
        song_scheduler_init(&pool->slots[i]);
}

unsigned song_scheduler_pool_pending_count(const song_scheduler_pool_t *pool)
{
    unsigned i, count = 0u;
    if (!pool) return 0u;
    for (i = 0u; i < SONG_SCHEDULER_POOL_CAPACITY; ++i)
        if (pool->slots[i].pending) ++count;
    return count;
}

int song_scheduler_pool_accept(song_scheduler_pool_t *pool,
                               const song_scheduler_decision_t *decision,
                               const song_scheduler_context_t *context,
                               const song_grid_result_t *grid,
                               song_scheduler_result_t *result)
{
    unsigned i;
    if (result) result_clear(result);
    if (!pool || !decision || !decision->reservation_token ||
        song_scheduler_pool_find_token(pool, decision->reservation_token))
        return 0;
    for (i = 0u; i < SONG_SCHEDULER_POOL_CAPACITY; ++i) {
        if (!pool->slots[i].pending)
            return song_scheduler_accept(&pool->slots[i], decision,
                                         context, grid, result);
    }
    if (result) result_clear(result);
    return 0;
}

int song_scheduler_pool_update_slot(song_scheduler_pool_t *pool, unsigned slot,
                                    const song_scheduler_context_t *context,
                                    const song_grid_result_t *grid,
                                    song_scheduler_result_t *result)
{
    if (!pool || slot >= SONG_SCHEDULER_POOL_CAPACITY || !context || !result)
        return 0;
    return song_scheduler_update(&pool->slots[slot], context, grid, result);
}

int song_scheduler_pool_update(song_scheduler_pool_t *pool,
                               const song_scheduler_context_t *context,
                               const song_grid_result_t *grid,
                               song_scheduler_result_t results[SONG_SCHEDULER_POOL_CAPACITY])
{
    unsigned i;
    if (!pool || !context || !results) return 0;
    for (i = 0u; i < SONG_SCHEDULER_POOL_CAPACITY; ++i)
        if (!song_scheduler_pool_update_slot(pool, i, context, grid, &results[i]))
            return 0;
    return 1;
}

int song_scheduler_pool_cancel(song_scheduler_pool_t *pool, uint32_t token,
                               song_scheduler_result_t *result)
{
    song_scheduler_t *s;
    if (result) result_clear(result);
    s = song_scheduler_pool_find_token(pool, token);
    return s ? song_scheduler_cancel(s, result) : 0;
}

int song_scheduler_pool_cancel_confirm(song_scheduler_pool_t *pool, uint32_t token)
{
    song_scheduler_t *s = song_scheduler_pool_find_token(pool, token);
    return s ? song_scheduler_cancel_confirm(s, token) : 0;
}

int song_scheduler_pool_finish(song_scheduler_pool_t *pool, uint32_t token)
{
    song_scheduler_t *s = song_scheduler_pool_find_token(pool, token);
    return s ? song_scheduler_finish(s, token) : 0;
}
