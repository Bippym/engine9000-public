/*
 * The Amiga core's Paula audio (see libretro_host_amiga_audio.h). The exports are looked up once per loaded core.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "libretro_host_amiga_audio.h"
#include "libretro_host_internal.h"

typedef void (*libretro_host_amiga_audio_set_fn_t)(int enabled);
typedef size_t (*libretro_host_amiga_audio_get_fn_t)(e9k_debug_ami_audio_frame_t *out, size_t cap);

static void *libretro_host_amiga_audio_lib;
static libretro_host_amiga_audio_set_fn_t libretro_host_amiga_audio_set;
static libretro_host_amiga_audio_get_fn_t libretro_host_amiga_audio_get;
static int libretro_host_amiga_audio_users;
static e9k_debug_ami_audio_frame_t libretro_host_amiga_audio_frame;
static int libretro_host_amiga_audio_hasFrame;
static e9k_debug_ami_audio_frame_t libretro_host_amiga_audio_remote;
static int libretro_host_amiga_audio_remoteFrames;

static void
libretro_host_amiga_audio_addRemote(const e9k_debug_ami_audio_frame_t *f)
{
    e9k_debug_ami_audio_frame_t *r = &libretro_host_amiga_audio_remote;
    if (libretro_host_amiga_audio_remoteFrames == 0) {
        *r = *f;
        libretro_host_amiga_audio_remoteFrames = 1;
        return;
    }
    e9k_debug_ami_audio_frame_t prev = *r;
    *r = *f;
    for (int i = 0; i < E9K_DEBUG_AMI_AUDIO_CHANNELS; i++) {
        if (prev.ch[i].peak > r->ch[i].peak) {
            r->ch[i].peak = prev.ch[i].peak;
        }
        r->ch[i].loops += prev.ch[i].loops;
        r->ch[i].cpuWrites += prev.ch[i].cpuWrites;
    }
    if (prev.peakL > r->peakL) {
        r->peakL = prev.peakL;
    }
    if (prev.peakR > r->peakR) {
        r->peakR = prev.peakR;
    }
    libretro_host_amiga_audio_remoteFrames++;
}

static void
libretro_host_amiga_audio_resolve(void)
{
    if (libretro_host_amiga_audio_lib == libretro_host.lib) {
        return;
    }
    libretro_host_amiga_audio_lib = libretro_host.lib;
    libretro_host_amiga_audio_set = NULL;
    libretro_host_amiga_audio_get = NULL;
    libretro_host_amiga_audio_hasFrame = 0;
    if (!libretro_host.lib) {
        return;
    }
    libretro_host_amiga_audio_set = (libretro_host_amiga_audio_set_fn_t)
        libretro_host_loadSymbol("e9k_debug_amiga_set_audio_vis");
    libretro_host_amiga_audio_get = (libretro_host_amiga_audio_get_fn_t)
        libretro_host_loadSymbol("e9k_debug_amiga_get_audio_frame");
    if (libretro_host_amiga_audio_set && libretro_host_amiga_audio_users) {
        libretro_host_amiga_audio_set(1);
    }
}

bool
libretro_host_amiga_audioUse(int user, int on)
{
    int before = libretro_host_amiga_audio_users;
    if (on) {
        libretro_host_amiga_audio_users |= user;
    } else {
        libretro_host_amiga_audio_users &= ~user;
    }
    libretro_host_amiga_audio_resolve();
    if (!libretro_host_amiga_audio_set) {
        return false;
    }
    if (!before != !libretro_host_amiga_audio_users) {
        libretro_host_amiga_audio_set(libretro_host_amiga_audio_users ? 1 : 0);
        libretro_host_amiga_audio_hasFrame = 0;
    }
    if (user & LIBRETRO_HOST_AMIGA_AUDIO_USER_REMOTE) {
        libretro_host_amiga_audio_remoteFrames = 0;
    }
    return true;
}

int
libretro_host_amiga_audioInUse(int user)
{
    return user ? ((libretro_host_amiga_audio_users & user) ? 1 : 0) : (libretro_host_amiga_audio_users ? 1 : 0);
}

void
libretro_host_amiga_audioPoll(void)
{
    if (!libretro_host_amiga_audio_users) {
        return;
    }
    libretro_host_amiga_audio_resolve();
    if (!libretro_host_amiga_audio_get) {
        return;
    }
    if (libretro_host_amiga_audio_get(&libretro_host_amiga_audio_frame, sizeof(libretro_host_amiga_audio_frame)) ==
        sizeof(libretro_host_amiga_audio_frame)) {
        libretro_host_amiga_audio_hasFrame = 1;
        if (libretro_host_amiga_audio_users & LIBRETRO_HOST_AMIGA_AUDIO_USER_REMOTE) {
            libretro_host_amiga_audio_addRemote(&libretro_host_amiga_audio_frame);
        }
    }
}

int
libretro_host_amiga_audioTakeRemote(e9k_debug_ami_audio_frame_t *out)
{
    int n = libretro_host_amiga_audio_remoteFrames;
    if (n && out) {
        *out = libretro_host_amiga_audio_remote;
    }
    libretro_host_amiga_audio_remoteFrames = 0;
    return n;
}

const e9k_debug_ami_audio_frame_t *
libretro_host_amiga_audioLast(void)
{
    return libretro_host_amiga_audio_hasFrame ? &libretro_host_amiga_audio_frame : NULL;
}

double
libretro_host_amiga_audioChannelHz(const e9k_debug_ami_audio_frame_t *frame, int ch)
{
    if (!frame || ch < 0 || ch >= E9K_DEBUG_AMI_AUDIO_CHANNELS || frame->ch[ch].per == 0) {
        return 0.0;
    }
    uint32_t clock = frame->chipsetClock ? frame->chipsetClock : 3546895u;
    return (double)clock / (double)frame->ch[ch].per;
}

void
libretro_host_amiga_audioNoteName(unsigned period, char *out, int cap)
{
    static const char *names[12] = { "C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-" };
    if (!out || cap <= 0) {
        return;
    }
    if (period == 0) {
        snprintf(out, (size_t)cap, "---");
        return;
    }
    int semis = (int)floor(12.0 * log2(856.0 / (double)period) + 0.5);
    int octave = 1 + (int)floor((double)semis / 12.0);
    int idx = ((semis % 12) + 12) % 12;
    snprintf(out, (size_t)cap, "%s%d", names[idx], octave);
}
