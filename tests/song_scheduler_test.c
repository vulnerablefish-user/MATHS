/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stdio.h>
#include "song_scheduler.h"

static song_scheduler_context_t context_make(void)
{
    song_scheduler_context_t c = {1u, 1u, 2u, 7u, 11u, 3u};
    return c;
}
static song_scheduler_decision_t decision_make(uint32_t token, uint8_t id)
{
    song_scheduler_decision_t d = {1u, id, token};
    return d;
}
static song_grid_result_t grid_make(uint8_t opportunity, uint64_t index)
{
    song_grid_result_t g;
    g.opportunity = opportunity; g.bar_boundary = 0u;
    g.slot = (uint8_t)(index % SONG_GRID_SLOTS_PER_BAR);
    g.bar = (uint32_t)(index / SONG_GRID_SLOTS_PER_BAR);
    g.skipped = 0u; g.index = index;
    return g;
}
static void test_wait_then_start(void)
{
    song_scheduler_t s; song_scheduler_result_t r;
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t d = decision_make(41u, 5u);
    song_grid_result_t none = grid_make(0u, 0u), cell = grid_make(1u, 18u);
    song_scheduler_init(&s);
    assert(song_scheduler_accept(&s, &d, &c, &none, &r));
    assert(s.pending && !r.start_ready);
    assert(!song_scheduler_finish(&s, 41u));
    assert(song_scheduler_update(&s, &c, &cell, &r));
    assert(r.start_ready && r.start_token == 41u && r.candidate_id == 5u);
    assert(r.grid_index == 18u);
}
static void test_same_poll_start(void)
{
    song_scheduler_t s; song_scheduler_result_t r;
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t d = decision_make(42u, 6u);
    song_grid_result_t cell = grid_make(1u, 32u);
    song_scheduler_init(&s);
    assert(song_scheduler_accept(&s, &d, &c, &cell, &r));
    assert(r.start_ready && r.start_token == 42u && r.grid_index == 32u);
}
static void test_start_once_and_finish_once(void)
{
    song_scheduler_t s; song_scheduler_result_t r;
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t d = decision_make(43u, 7u);
    song_grid_result_t cell = grid_make(1u, 48u);
    song_scheduler_init(&s);
    assert(song_scheduler_accept(&s, &d, &c, &cell, &r) && r.start_ready);
    assert(song_scheduler_update(&s, &c, &cell, &r) && !r.start_ready);
    assert(song_scheduler_finish(&s, 43u) && !s.pending);
    assert(!song_scheduler_finish(&s, 43u));
}
static void test_context_expiry(void)
{
    song_scheduler_t s; song_scheduler_result_t r;
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t d = decision_make(44u, 8u);
    song_grid_result_t none = grid_make(0u, 0u);
    song_scheduler_init(&s);
    assert(song_scheduler_accept(&s, &d, &c, &none, &r));
    c.phrase_serial++;
    assert(song_scheduler_update(&s, &c, &none, &r));
    assert(r.cancelled && r.cancel_token == 44u && s.pending);
    assert(song_scheduler_update(&s, &c, &none, &r));
    assert(r.cancelled && r.cancel_token == 44u && s.pending);
    assert(song_scheduler_cancel_confirm(&s, 44u) && !s.pending);
    assert(!song_scheduler_cancel_confirm(&s, 44u));
    assert(song_scheduler_accept(&s, &d, &c, &none, &r));
    c.section_index++;
    assert(song_scheduler_update(&s, &c, &none, &r) && r.cancelled && s.pending);
    assert(song_scheduler_cancel_confirm(&s, 44u) && !s.pending);
    assert(song_scheduler_accept(&s, &d, &c, &none, &r));
    c.discontinuity++;
    assert(song_scheduler_update(&s, &c, &none, &r) && r.cancelled && s.pending);
    assert(song_scheduler_cancel_confirm(&s, 44u) && !s.pending);
    assert(song_scheduler_accept(&s, &d, &c, &none, &r));
    c.project_generation++;
    assert(song_scheduler_update(&s, &c, &none, &r) && r.cancelled && s.pending);
    assert(song_scheduler_cancel_confirm(&s, 44u) && !s.pending);
}
static void test_stop_and_section_exit(void)
{
    song_scheduler_t s; song_scheduler_result_t r;
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t d = decision_make(45u, 9u);
    song_grid_result_t none = grid_make(0u, 0u);
    song_scheduler_init(&s);
    assert(song_scheduler_accept(&s, &d, &c, &none, &r));
    c.transport_running = 0u;
    assert(song_scheduler_update(&s, &c, &none, &r) && r.cancelled && s.pending);
    assert(song_scheduler_cancel_confirm(&s, 45u) && !s.pending);
    c = context_make();
    assert(song_scheduler_accept(&s, &d, &c, &none, &r));
    c.section_active = 0u;
    assert(song_scheduler_update(&s, &c, &none, &r) && r.cancelled && s.pending);
    assert(song_scheduler_cancel_confirm(&s, 45u) && !s.pending);
}
static void test_supersede_cancel_before_accept(void)
{
    song_scheduler_t s; song_scheduler_result_t r;
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t old_d = decision_make(46u, 10u);
    song_scheduler_decision_t new_d = decision_make(47u, 11u);
    song_grid_result_t none = grid_make(0u, 0u);
    song_scheduler_init(&s);
    assert(song_scheduler_accept(&s, &old_d, &c, &none, &r));
    assert(!song_scheduler_accept(&s, &new_d, &c, &none, &r));
    assert(song_scheduler_cancel(&s, &r) && r.cancel_token == 46u);
    assert(s.pending && !song_scheduler_accept(&s, &new_d, &c, &none, &r));
    assert(song_scheduler_cancel(&s, &r) && r.cancelled && r.cancel_token == 46u);
    assert(song_scheduler_cancel_confirm(&s, 46u) && !s.pending);
    assert(song_scheduler_accept(&s, &new_d, &c, &none, &r));
    assert(s.pending && s.reservation_token == 47u);
}
static void test_failed_start_cancels(void)
{
    song_scheduler_t s; song_scheduler_result_t r;
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t d = decision_make(48u, 12u);
    song_grid_result_t cell = grid_make(1u, 64u);
    song_scheduler_init(&s);
    assert(song_scheduler_accept(&s, &d, &c, &cell, &r) && r.start_ready);
    assert(song_scheduler_cancel(&s, &r) && r.cancel_token == 48u && s.pending);
    assert(!song_scheduler_finish(&s, 48u));
    assert(song_scheduler_cancel_confirm(&s, 48u) && !s.pending);
}
static void test_pool_independent_reservations(void)
{
    song_scheduler_pool_t pool;
    song_scheduler_result_t accepted, results[SONG_SCHEDULER_POOL_CAPACITY];
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t a = decision_make(101u, 21u);
    song_scheduler_decision_t b = decision_make(102u, 22u);
    song_grid_result_t none = grid_make(0u, 0u);
    song_grid_result_t cell = grid_make(1u, 80u);

    song_scheduler_pool_init(&pool);
    assert(song_scheduler_pool_accept(&pool, &a, &c, &none, &accepted));
    assert(!accepted.start_ready);
    assert(song_scheduler_pool_accept(&pool, &b, &c, &none, &accepted));
    assert(song_scheduler_pool_pending_count(&pool) == 2u);
    assert(!song_scheduler_pool_accept(&pool, &a, &c, &none, &accepted));

    assert(song_scheduler_pool_update(&pool, &c, &cell, results));
    assert(results[0].start_ready && results[0].start_token == 101u);
    assert(results[1].start_ready && results[1].start_token == 102u);
    assert(song_scheduler_pool_finish(&pool, 101u));
    assert(song_scheduler_pool_pending_count(&pool) == 1u);
    assert(song_scheduler_pool_cancel(&pool, 102u, &accepted));
    assert(accepted.cancelled && accepted.cancel_token == 102u);
    assert(song_scheduler_pool_cancel_confirm(&pool, 102u));
    assert(song_scheduler_pool_pending_count(&pool) == 0u);
}

static void test_pool_context_cancels_independently(void)
{
    song_scheduler_pool_t pool;
    song_scheduler_result_t accepted, results[SONG_SCHEDULER_POOL_CAPACITY];
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t a = decision_make(111u, 31u);
    song_scheduler_decision_t b = decision_make(112u, 32u);
    song_grid_result_t none = grid_make(0u, 0u);

    song_scheduler_pool_init(&pool);
    assert(song_scheduler_pool_accept(&pool, &a, &c, &none, &accepted));
    assert(song_scheduler_pool_accept(&pool, &b, &c, &none, &accepted));
    c.phrase_serial++;
    assert(song_scheduler_pool_update(&pool, &c, &none, results));
    assert(results[0].cancelled && results[0].cancel_token == 111u);
    assert(results[1].cancelled && results[1].cancel_token == 112u);
    assert(song_scheduler_pool_cancel_confirm(&pool, 111u));
    assert(song_scheduler_pool_cancel_confirm(&pool, 112u));
    assert(song_scheduler_pool_pending_count(&pool) == 0u);
}

static void test_pool_capacity_and_token_isolation(void)
{
    song_scheduler_pool_t pool;
    song_scheduler_result_t r;
    song_scheduler_context_t c = context_make();
    song_scheduler_decision_t d;
    song_grid_result_t none = grid_make(0u, 0u);
    unsigned i;

    song_scheduler_pool_init(&pool);
    for (i = 0u; i < SONG_SCHEDULER_POOL_CAPACITY; ++i) {
        d = decision_make(200u + i, (uint8_t)(40u + i));
        assert(song_scheduler_pool_accept(&pool, &d, &c, &none, &r));
    }
    assert(song_scheduler_pool_pending_count(&pool) == SONG_SCHEDULER_POOL_CAPACITY);
    d = decision_make(299u, 60u);
    assert(!song_scheduler_pool_accept(&pool, &d, &c, &none, &r));
    assert(song_scheduler_pool_pending_count(&pool) == SONG_SCHEDULER_POOL_CAPACITY);
    assert(!song_scheduler_pool_finish(&pool, 999u));
    for (i = 0u; i < SONG_SCHEDULER_POOL_CAPACITY; ++i)
        assert(song_scheduler_pool_cancel(&pool, 200u + i, &r) && r.cancelled);
    for (i = 0u; i < SONG_SCHEDULER_POOL_CAPACITY; ++i)
        assert(song_scheduler_pool_cancel_confirm(&pool, 200u + i));
    assert(song_scheduler_pool_pending_count(&pool) == 0u);
}

int main(void)
{
    test_wait_then_start(); test_same_poll_start(); test_start_once_and_finish_once();
    test_context_expiry(); test_stop_and_section_exit();
    test_supersede_cancel_before_accept(); test_failed_start_cancels();
    test_pool_independent_reservations();
    test_pool_context_cancels_independently();
    test_pool_capacity_and_token_isolation();
    puts("Song scheduler tests passed");
    return 0;
}
