/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#pragma once

#include <SDL.h>
#include <stdio.h>
#include <stdint.h>

int
amiga_custom_ui_init(void);

void
amiga_custom_ui_shutdown(void);

void
amiga_custom_ui_toggle(void);

int
amiga_custom_ui_isOpen(void);

int
amiga_custom_ui_getBlitterVisDecay(void);

int
amiga_custom_ui_getEstimateFpsEnabled(void);

int
amiga_custom_ui_getCopperLimitEnabled(void);

int
amiga_custom_ui_getCopperLimitRange(int *outStart, int *outEnd);

void
amiga_custom_ui_setCopperLimitRange(int start, int end);

int
amiga_custom_ui_getBplptrBlockEnabled(void);

int
amiga_custom_ui_getBplptrLineLimitRange(int *outStart, int *outEnd);

void
amiga_custom_ui_setBplptrLineLimitRange(int start, int end);

void
amiga_custom_ui_render(void);

void
amiga_custom_ui_persistConfig(FILE *file);

int
amiga_custom_ui_loadConfigProperty(const char *prop, const char *value);

/* Paula channel n (0-3) audible; shared by the custom chip window and the AUDIO window (amiga_audio_vis.c). */
int
amiga_custom_ui_getAudioChannelEnabled(int audioChannelIndex);

void
amiga_custom_ui_setAudioChannelEnabled(int audioChannelIndex, int enabled);

/* Sprite channel n (0-7) drawn; shared by the custom chip window and the SPRITES window (amiga_sprites_ui.c). */
int
amiga_custom_ui_getSpriteChannelEnabled(int spriteIndex);

void
amiga_custom_ui_setSpriteChannelEnabled(int spriteIndex, int enabled);

/* Bitplane n (0-7) drawn; shared by the custom chip window and the PLANES window (amiga_planes_ui.c). */
int
amiga_custom_ui_getBitplaneEnabled(int bitplaneIndex);

void
amiga_custom_ui_setBitplaneEnabled(int bitplaneIndex, int enabled);

/* The Blitter Visualiser (the core's blitter debug, in overlay mode); the PLANES window's Blits tab needs it. */
int
amiga_custom_ui_getBlitterVisEnabled(void);

void
amiga_custom_ui_setBlitterVisEnabled(int enabled);
