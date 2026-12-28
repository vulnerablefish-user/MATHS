/* SPDX-License-Identifier: MPL-2.0 */
/* Persistent settings for three drum sample lanes plus the project-triggered
 * Event Sample lane. Exactly 10 bytes per lane / 40 bytes total on the
 * patch and project wire formats. */
#ifndef MATHS_SAMPLE_CONFIG_H
#define MATHS_SAMPLE_CONFIG_H

#include <stdint.h>

#define MATHS_SAMPLE_LANE_COUNT       4u
#define MATHS_SAMPLE_EVENT_LANE       3u
#define MATHS_SAMPLE_LANE_CONFIG_BYTES 10u
#define MATHS_SAMPLE_CONFIG_BYTES      (MATHS_SAMPLE_LANE_COUNT * MATHS_SAMPLE_LANE_CONFIG_BYTES)
#define MATHS_SAMPLE_PITCH_MIN_CENTS  (-2400)
#define MATHS_SAMPLE_PITCH_MAX_CENTS  2400
#define MATHS_SAMPLE_LEVEL_MAX        127u
#define MATHS_SAMPLE_CUTOFF_MAX       127u
#define MATHS_SAMPLE_CUTOFF_BYPASS    0u
#define MATHS_SAMPLE_POSITION_MIN     0u
#define MATHS_SAMPLE_POSITION_MAX     65535u

enum { MATHS_SAMPLE_FIELD_SLOT, MATHS_SAMPLE_FIELD_LEVEL, MATHS_SAMPLE_FIELD_PITCH,
       MATHS_SAMPLE_FIELD_LOW_CUT, MATHS_SAMPLE_FIELD_HIGH_CUT,
       MATHS_SAMPLE_FIELD_START, MATHS_SAMPLE_FIELD_END };

typedef struct {
    uint8_t slot;             /* 0..31; 0xFF means disabled */
    uint8_t level;            /* 0..127 */
    int16_t pitch_cents;      /* -2400..+2400 */
    uint8_t low_cut;          /* 0 bypass; 1..127 logarithmic control */
    uint8_t high_cut;         /* 0 bypass; 1..127 logarithmic control */
    uint16_t start;           /* normalized 0..65535 */
    uint16_t end;             /* normalized; 0xFFFF denotes the exact sample end */
} maths_sample_lane_config_t;

typedef struct {
    maths_sample_lane_config_t lane[MATHS_SAMPLE_LANE_COUNT];
} maths_sample_config_t;

static inline void maths_sample_config_defaults(maths_sample_config_t *config)
{
    unsigned i;
    if (!config) return;
    for (i = 0; i < MATHS_SAMPLE_LANE_COUNT; ++i) {
        config->lane[i].slot = 0xFFu;
        config->lane[i].level = 0u;
        config->lane[i].pitch_cents = 0;
        config->lane[i].low_cut = 0u;
        config->lane[i].high_cut = 0u;
        config->lane[i].start = 0u;
        config->lane[i].end = 0xFFFFu;
    }
}

static inline int maths_sample_lane_config_valid(const maths_sample_lane_config_t *lane)
{
    if (!lane || (lane->slot != 0xFFu && lane->slot >= 32u) ||
        lane->level > MATHS_SAMPLE_LEVEL_MAX ||
        lane->pitch_cents < MATHS_SAMPLE_PITCH_MIN_CENTS ||
        lane->pitch_cents > MATHS_SAMPLE_PITCH_MAX_CENTS ||
        lane->low_cut > MATHS_SAMPLE_CUTOFF_MAX ||
        lane->high_cut > MATHS_SAMPLE_CUTOFF_MAX || lane->start >= lane->end)
        return 0;
    return 1;
}

static inline int maths_sample_config_valid(const maths_sample_config_t *config)
{
    unsigned i;
    if (!config) return 0;
    for (i = 0; i < MATHS_SAMPLE_LANE_COUNT; ++i)
        if (!maths_sample_lane_config_valid(&config->lane[i])) return 0;
    return 1;
}

_Static_assert(sizeof(maths_sample_lane_config_t) == MATHS_SAMPLE_LANE_CONFIG_BYTES,
               "sample lane config must remain 10 bytes");
_Static_assert(sizeof(maths_sample_config_t) == MATHS_SAMPLE_CONFIG_BYTES,
               "sample config must remain 40 bytes");

#endif
