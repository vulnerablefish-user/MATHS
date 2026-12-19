#ifndef MATHS_SONG_CLOCK_H
#define MATHS_SONG_CLOCK_H

#include <stdint.h>

/* Coherent DSP clock snapshot for main-loop Song Mode scheduling. */
typedef struct {
    uint32_t bar;
    float tau;
    uint8_t transport;
    uint32_t discontinuity;
} song_clock_snapshot_t;

/* Read the latest completed DSP clock snapshot. Main-loop use only. */
void song_clock_read(song_clock_snapshot_t *out);

#endif /* MATHS_SONG_CLOCK_H */
