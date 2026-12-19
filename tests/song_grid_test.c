/* SPDX-License-Identifier: MPL-2.0 */
#include <assert.h>
#include <stdint.h>
#include "song_grid.h"
static void test_anchor_and_single_steps(void)
{
    song_grid_t g; song_grid_result_t o; song_grid_init(&g);
    assert(song_grid_update(&g,1u,10u,0.01f,4u,&o) && !o.opportunity);
    assert(song_grid_update(&g,1u,10u,0.07f,4u,&o));
    assert(o.opportunity && o.slot==1u && o.bar==10u && o.index==161u && o.skipped==0u);
    assert(!o.bar_boundary);
    assert(song_grid_update(&g,1u,10u,0.09f,4u,&o) && !o.opportunity);
}
static void test_bar_boundary(void)
{
    song_grid_t g; song_grid_result_t o; song_grid_init(&g);
    assert(song_grid_update(&g,1u,3u,0.99f,0u,&o));
    assert(song_grid_update(&g,1u,4u,0.01f,0u,&o));
    assert(o.opportunity && o.bar_boundary && o.bar==4u && o.slot==0u && o.index==64u && o.skipped==0u);
}
static void test_skipped_cells_still_report_bar_boundary(void)
{
    song_grid_t grid;
    song_grid_result_t out;
    song_grid_init(&grid);
    assert(song_grid_update(&grid, 1u, 5u, 0.90f, 9u, &out));
    /* Poll misses the bar's slot-zero cell and observes slot two instead. */
    assert(song_grid_update(&grid, 1u, 6u, 0.15f, 9u, &out));
    assert(out.opportunity && out.bar == 6u && out.slot == 2u);
    assert(out.bar_boundary);
    assert(out.skipped == 3u);
}

static void test_latest_only_after_jump(void)
{
    song_grid_t g; song_grid_result_t o; song_grid_init(&g);
    assert(song_grid_update(&g,1u,2u,0.01f,7u,&o));
    assert(song_grid_update(&g,1u,2u,0.51f,7u,&o));
    assert(o.opportunity && o.slot==8u && o.index==40u && o.skipped==7u);
    assert(song_grid_update(&g,1u,2u,0.51f,7u,&o) && !o.opportunity);
}
static void test_discontinuity_reanchors(void)
{
    song_grid_t g; song_grid_result_t o; song_grid_init(&g);
    assert(song_grid_update(&g,1u,12u,0.50f,1u,&o));
    assert(song_grid_update(&g,1u,0u,0.00f,2u,&o) && !o.opportunity);
    assert(song_grid_update(&g,1u,0u,0.07f,2u,&o) && o.opportunity && o.index==1u);
}
static void test_stop_restart_and_backward_reanchor(void)
{
    song_grid_t g; song_grid_result_t o; song_grid_init(&g);
    assert(song_grid_update(&g,1u,8u,0.50f,3u,&o));
    assert(song_grid_update(&g,0u,8u,0.50f,4u,&o) && !o.opportunity);
    assert(song_grid_update(&g,1u,0u,0.00f,5u,&o) && !o.opportunity);
    assert(song_grid_update(&g,1u,0u,0.20f,5u,&o) && o.opportunity);
    assert(song_grid_update(&g,1u,0u,0.05f,5u,&o) && !o.opportunity);
    assert(song_grid_update(&g,1u,0u,0.12f,5u,&o) && o.opportunity && o.slot==1u);
}
static void test_bad_tau_and_nulls(void)
{
    song_grid_t g; song_grid_result_t o; song_grid_init(&g);
    assert(!song_grid_update(&g,1u,0u,0.0f,0u,0));
    assert(!song_grid_update(0,1u,0u,0.0f,0u,&o));
    assert(song_grid_update(&g,1u,1u,-1.0f,0u,&o) && !o.opportunity);
    assert(song_grid_update(&g,1u,1u,1.0f,0u,&o) && o.opportunity && o.slot==15u);
}
int main(void)
{
    test_anchor_and_single_steps(); test_bar_boundary();
    test_skipped_cells_still_report_bar_boundary(); test_latest_only_after_jump();
    test_discontinuity_reanchors(); test_stop_restart_and_backward_reanchor();
    test_bad_tau_and_nulls(); return 0;
}
