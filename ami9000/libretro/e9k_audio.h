/*
 * Paula audio for the debugger's AUDIO window: each channel's level and registers, the output's level and its newest
 * samples, gathered per frame while the debugger switches it on (e9k_debug_amiga_set_audio_vis).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>

extern int e9k_audio_on;

/* After each output sample (audio.c, after the sample handler): each channel's output, sample times volume. */
void
e9k_audio_channels(const int *outputs4);

/* An audio interrupt was raised for channel nr (audio.c setirq). */
void
e9k_audio_irq(int nr);

/* The CPU wrote AUDxDAT (audio.c AUDxDAT). */
void
e9k_audio_cpuDat(int nr);

/* The output on its way to the frontend (libretro-core.c retro_audio_queue): interleaved left/right. */
void
e9k_audio_output(const int16_t *data, int32_t samples);

/* audio.c: a channel's registers and state. */
void
audio_e9k_readChannel(int nr, uint32_t *lc, uint32_t *pt, int *len, int *per, int *vol, uint16_t *dat);
