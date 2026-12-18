/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 9D-A targeted host tests. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "song_budget.h"

static void test_reserve_commit_and_ceiling(void)
{
    song_budget_t b;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = {2u, 3u, 4u};
    const uint8_t first[SONG_BUDGET_CLASS_COUNT] = {1u, 2u, 1u};
    const uint8_t second[SONG_BUDGET_CLASS_COUNT] = {1u, 1u, 3u};
    const uint8_t excess[SONG_BUDGET_CLASS_COUNT] = {1u, 0u, 0u};
    uint32_t a, c, rejected = 99u;

    song_budget_init(&b);
    assert(song_budget_begin_section(&b, 3u, limits));
    assert(song_budget_reserve(&b, first, &a));
    assert(a != 0u);
    assert(song_budget_reserved(&b, SONG_BUDGET_STRUCTURAL) == 1u);
    assert(song_budget_remaining(&b, SONG_BUDGET_DEVELOPMENT) == 1u);
    assert(song_budget_reserve(&b, second, &c));
    assert(c != a);
    assert(song_budget_remaining(&b, SONG_BUDGET_DETAIL) == 0u);
    assert(!song_budget_reserve(&b, excess, &rejected));
    assert(rejected == 0u);
    assert(song_budget_reserved(&b, SONG_BUDGET_STRUCTURAL) == 2u);
    assert(song_budget_commit(&b, c));
    assert(song_budget_committed(&b, SONG_BUDGET_STRUCTURAL) == 1u);
    assert(song_budget_committed(&b, SONG_BUDGET_DEVELOPMENT) == 1u);
    assert(song_budget_committed(&b, SONG_BUDGET_DETAIL) == 3u);
    assert(song_budget_reserved(&b, SONG_BUDGET_STRUCTURAL) == 1u);
    assert(!song_budget_commit(&b, c));
    assert(song_budget_cancel(&b, a));
    assert(song_budget_reserved(&b, SONG_BUDGET_STRUCTURAL) == 0u);
    assert(song_budget_remaining(&b, SONG_BUDGET_STRUCTURAL) == 1u);
    assert(!song_budget_cancel(&b, a));
}

static void test_cancel_releases_capacity(void)
{
    song_budget_t b;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = {1u, 0u, 2u};
    const uint8_t cost[SONG_BUDGET_CLASS_COUNT] = {1u, 0u, 2u};
    uint32_t token;
    song_budget_init(&b);
    assert(song_budget_begin_section(&b, 0u, limits));
    assert(song_budget_reserve(&b, cost, &token));
    assert(song_budget_remaining(&b, SONG_BUDGET_DETAIL) == 0u);
    assert(song_budget_cancel(&b, token));
    assert(song_budget_remaining(&b, SONG_BUDGET_STRUCTURAL) == 1u);
    assert(song_budget_remaining(&b, SONG_BUDGET_DETAIL) == 2u);
}

static void test_section_reset_invalidates_reservations(void)
{
    song_budget_t b;
    const uint8_t limits_a[SONG_BUDGET_CLASS_COUNT] = {2u, 2u, 2u};
    const uint8_t limits_b[SONG_BUDGET_CLASS_COUNT] = {1u, 1u, 1u};
    const uint8_t cost[SONG_BUDGET_CLASS_COUNT] = {1u, 0u, 0u};
    uint32_t old_token, new_token;
    song_budget_init(&b);
    assert(song_budget_begin_section(&b, 4u, limits_a));
    assert(song_budget_reserve(&b, cost, &old_token));
    assert(song_budget_begin_section(&b, 5u, limits_b));
    assert(b.section_index == 5u);
    assert(song_budget_reserved(&b, SONG_BUDGET_STRUCTURAL) == 0u);
    assert(!song_budget_cancel(&b, old_token));
    assert(song_budget_remaining(&b, SONG_BUDGET_STRUCTURAL) == 1u);
    assert(song_budget_reserve(&b, cost, &new_token));
    assert(new_token != old_token);
}

static void test_invalid_and_zero_cost_requests(void)
{
    song_budget_t b;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = {3u, 3u, 3u};
    const uint8_t zero[SONG_BUDGET_CLASS_COUNT] = {0u, 0u, 0u};
    const uint8_t cost[SONG_BUDGET_CLASS_COUNT] = {1u, 0u, 0u};
    uint32_t token = 7u;
    song_budget_init(&b);
    assert(!song_budget_begin_section(&b, 0u, 0));
    assert(song_budget_begin_section(&b, 0u, limits));
    assert(!song_budget_reserve(&b, zero, &token));
    assert(token == 0u);
    assert(!song_budget_reserve(&b, cost, 0));
    assert(!song_budget_commit(&b, 0u));
    assert(!song_budget_cancel(&b, 0u));
    assert(song_budget_remaining(&b, SONG_BUDGET_CLASS_COUNT) == 0u);
}

static void test_reservation_pool_is_bounded(void)
{
    song_budget_t b;
    const uint8_t limits[SONG_BUDGET_CLASS_COUNT] = {255u, 0u, 0u};
    const uint8_t cost[SONG_BUDGET_CLASS_COUNT] = {1u, 0u, 0u};
    uint32_t tokens[SONG_BUDGET_MAX_RESERVATIONS];
    uint32_t extra = 0u;
    unsigned i;
    song_budget_init(&b);
    assert(song_budget_begin_section(&b, 0u, limits));
    for (i = 0u; i < SONG_BUDGET_MAX_RESERVATIONS; ++i)
        assert(song_budget_reserve(&b, cost, &tokens[i]));
    assert(!song_budget_reserve(&b, cost, &extra));
    assert(extra == 0u);
    assert(song_budget_cancel(&b, tokens[3]));
    assert(song_budget_reserve(&b, cost, &extra));
    assert(extra != tokens[3]);
}

int main(void)
{
    test_reserve_commit_and_ceiling();
    test_cancel_releases_capacity();
    test_section_reset_invalidates_reservations();
    test_invalid_and_zero_cost_requests();
    test_reservation_pool_is_bounded();
    puts("Song Budget 9D-A tests passed");
    return 0;
}
