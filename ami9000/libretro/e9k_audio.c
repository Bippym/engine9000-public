/*
 * Paula audio for the debugger (see e9k_audio.h). Off until the debugger asks for it; then each output sample
 * updates the channels' peaks (a few compares), and the output stream feeds the level meters and a ring of its
 * newest samples for the spectrum. e9k_debug_amiga_get_audio_frame hands over a frame and starts the next.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "e9k_audio.h"
#include "e9k_debug.h"

#include "libretro.h"

#include "sysconfig.h"
#include "sysdeps.h"
#include "options.h"
#include "custom.h"

#include <string.h>

#define E9K_DEBUG_EXPORT RETRO_API

extern int audio_channel_mask;

E9K_DEBUG_EXPORT int
e9k_debug_amiga_read_timing(e9k_debug_ami_timing_t *out);

int e9k_audio_on = 0;

static int32_t e9k_audio_peak[E9K_DEBUG_AMI_AUDIO_CHANNELS];
static uint32_t e9k_audio_loops[E9K_DEBUG_AMI_AUDIO_CHANNELS];
static uint32_t e9k_audio_cpuWrites[E9K_DEBUG_AMI_AUDIO_CHANNELS];
static int32_t e9k_audio_peakL;
static int32_t e9k_audio_peakR;
static int16_t e9k_audio_ring[E9K_DEBUG_AMI_AUDIO_SAMPLES];
static uint32_t e9k_audio_ringPos;
static uint32_t e9k_audio_ringFill;
static uint64_t e9k_audio_frameNo;

static void
e9k_audio_resetFrame(void)
{
    memset(e9k_audio_peak, 0, sizeof(e9k_audio_peak));
    memset(e9k_audio_loops, 0, sizeof(e9k_audio_loops));
    memset(e9k_audio_cpuWrites, 0, sizeof(e9k_audio_cpuWrites));
    e9k_audio_peakL = 0;
    e9k_audio_peakR = 0;
}

void
e9k_audio_channels(const int *outputs4)
{
    for (int i = 0; i < E9K_DEBUG_AMI_AUDIO_CHANNELS; i++) {
        /* sample (-128..127) times volume (0..64): about +-8192 */
        int32_t v = outputs4[i] < 0 ? -outputs4[i] : outputs4[i];
        v *= 4;
        if (v > 32767) {
            v = 32767;
        }
        if (v > e9k_audio_peak[i]) {
            e9k_audio_peak[i] = v;
        }
    }
}

void
e9k_audio_irq(int nr)
{
    if (nr >= 0 && nr < E9K_DEBUG_AMI_AUDIO_CHANNELS) {
        e9k_audio_loops[nr]++;
    }
}

void
e9k_audio_cpuDat(int nr)
{
    if (nr >= 0 && nr < E9K_DEBUG_AMI_AUDIO_CHANNELS) {
        e9k_audio_cpuWrites[nr]++;
    }
}

void
e9k_audio_output(const int16_t *data, int32_t samples)
{
    if (!data) {
        return;
    }
    for (int32_t i = 0; i + 1 < samples; i += 2) {
        int32_t l = data[i];
        int32_t r = data[i + 1];
        int32_t al = l < 0 ? -l : l;
        int32_t ar = r < 0 ? -r : r;
        if (al > 32767) {
            al = 32767;
        }
        if (ar > 32767) {
            ar = 32767;
        }
        if (al > e9k_audio_peakL) {
            e9k_audio_peakL = al;
        }
        if (ar > e9k_audio_peakR) {
            e9k_audio_peakR = ar;
        }
        e9k_audio_ring[e9k_audio_ringPos] = (int16_t)((l + r) / 2);
        e9k_audio_ringPos = (e9k_audio_ringPos + 1) % E9K_DEBUG_AMI_AUDIO_SAMPLES;
        if (e9k_audio_ringFill < E9K_DEBUG_AMI_AUDIO_SAMPLES) {
            e9k_audio_ringFill++;
        }
    }
}

E9K_DEBUG_EXPORT void
e9k_debug_amiga_set_audio_vis(int enabled)
{
    e9k_audio_resetFrame();
    e9k_audio_ringPos = 0;
    e9k_audio_ringFill = 0;
    memset(e9k_audio_ring, 0, sizeof(e9k_audio_ring));
    e9k_audio_on = enabled ? 1 : 0;
}

E9K_DEBUG_EXPORT size_t
e9k_debug_amiga_get_audio_frame(e9k_debug_ami_audio_frame_t *out, size_t cap)
{
    if (!out || cap < sizeof(*out) || !e9k_audio_on) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->frameNo = e9k_audio_frameNo++;
    unsigned long adk = adkcon | (adkcon >> 4);
    for (int i = 0; i < E9K_DEBUG_AMI_AUDIO_CHANNELS; i++) {
        e9k_debug_ami_audio_channel_t *ch = &out->ch[i];
        uint32_t lc = 0;
        uint32_t pt = 0;
        int len = 0;
        int per = 0;
        int vol = 0;
        uint16_t dat = 0;
        audio_e9k_readChannel(i, &lc, &pt, &len, &per, &vol, &dat);
        ch->peak = e9k_audio_peak[i];
        ch->lc = lc;
        ch->pt = pt;
        ch->len = (uint16_t)len;
        ch->per = (uint16_t)(per > 65535 ? 0 : per);
        ch->vol = (uint8_t)vol;
        ch->dat = dat;
        ch->loops = e9k_audio_loops[i];
        ch->cpuWrites = e9k_audio_cpuWrites[i];
        ch->dma = ((dmacon & DMA_MASTER) && (dmacon & (1 << i))) ? 1 : 0;
        ch->muted = (audio_channel_mask & (1 << i)) ? 0 : 1;
        ch->attached = ((adk >> i) & 1) ? 1 : 0;
    }
    out->peakL = e9k_audio_peakL;
    out->peakR = e9k_audio_peakR;
    out->sampleRate = (uint32_t)currprefs.sound_freq;
    e9k_debug_ami_timing_t timing;
    if (e9k_debug_amiga_read_timing(&timing)) {
        out->chipsetClock = timing.chipsetClock;
    }
    uint32_t n = e9k_audio_ringFill;
    uint32_t start = (e9k_audio_ringPos + E9K_DEBUG_AMI_AUDIO_SAMPLES - n) % E9K_DEBUG_AMI_AUDIO_SAMPLES;
    for (uint32_t i = 0; i < n; i++) {
        out->mixedSamples[i] = e9k_audio_ring[(start + i) % E9K_DEBUG_AMI_AUDIO_SAMPLES];
    }
    out->mixedSampleCount = n;
    e9k_audio_resetFrame();
    return sizeof(*out);
}
