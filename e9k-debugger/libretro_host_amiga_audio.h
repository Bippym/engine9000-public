/*
 * The Amiga core's Paula audio for the AUDIO window and the remote `audio` command (ami9000/libretro/e9k_audio.c).
 * Gathering is on while any user wants it; each emulated frame's audio is fetched once (target_amiga_onVblank) and
 * kept for all of them.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdbool.h>

#include "e9k-lib.h"

#define LIBRETRO_HOST_AMIGA_AUDIO_USER_WINDOW 1
#define LIBRETRO_HOST_AMIGA_AUDIO_USER_REMOTE 2

/* Start or stop wanting the audio for one user; false if the core has no audio support. */
bool
libretro_host_amiga_audioUse(int user, int on);

/* Whether a user (0: anyone) wants the audio. */
int
libretro_host_amiga_audioInUse(int user);

/* Once per emulated frame: fetch the frame's audio from the core while anyone wants it. */
void
libretro_host_amiga_audioPoll(void);

/* The frames since the last call, for the remote: peaks the highest, loops and CPU writes added up, registers and
 * samples the newest. Returns how many frames (0: none since the last call; *out unchanged). */
int
libretro_host_amiga_audioTakeRemote(e9k_debug_ami_audio_frame_t *out);

/* The newest fetched frame; NULL before the first. */
const e9k_debug_ami_audio_frame_t *
libretro_host_amiga_audioLast(void);

/* A channel's sample rate in Hz (chipset clock / period); 0 without a period. */
double
libretro_host_amiga_audioChannelHz(const e9k_debug_ami_audio_frame_t *frame, int ch);

/* A period as a ProTracker note name (856: C-1, 428: C-2, 214: C-3), nearest semitone; "---" without a period. */
void
libretro_host_amiga_audioNoteName(unsigned period, char *out, int cap);
