/* SPDX-License-Identifier: MPL-2.0 */
/* Stage 8C: bounded, atomic Arrangement Blueprint editing operations. */
#pragma once
#include <stdint.h>
#include "song_project.h"

/* Blueprint validation checks event record IDs, flags and timing. Event
 * execution capability remains separate from catalogue membership. */
int song_blueprint_validate(const song_project_t *project);
int song_blueprint_set_section(song_project_t *project, uint8_t index,
                               uint8_t scene, uint8_t role, uint8_t objectives,
                               uint8_t flags, uint8_t repeat_ref);
/* Number of additional plays for the section's existing repeat_ref. */
int song_blueprint_set_repeat_count(song_project_t *project, uint8_t index,
                                    uint8_t repeat_count);
int song_blueprint_resize_section(song_project_t *project, uint8_t index,
                                  uint8_t new_length_bars);
/* Split one section. The new right-hand section receives the supplied metadata. */
int song_blueprint_split_section(song_project_t *project, uint8_t index,
                                 uint8_t left_length_bars, uint8_t scene,
                                 uint8_t role, uint8_t objectives);
/* Merge removed section into its previous neighbour, or into the next one
 * when removing section zero. References to the removed section are cleared. */
int song_blueprint_remove_section(song_project_t *project, uint8_t index);
