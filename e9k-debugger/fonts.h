/*
 * Fonts chosen by the user: one for the interface, one for code (source, disassembly, memory, registers,
 * stack, console), each with a size. The defaults are the theme's own.
 *
 * See COPYING for license details
 */

#pragma once

#include <stddef.h>
#include <stdio.h>

typedef enum fonts_role {
    fonts_role_ui = 0,
    fonts_role_code,
    fonts_role_count
} fonts_role_t;

#define FONTS_SIZE_DEFAULT 16
#define FONTS_SIZE_MIN 10
#define FONTS_SIZE_MAX 24
#define FONTS_SPEC_MAX 1024
#define FONTS_CHOICES_MAX 32

/* A font is named by a choice's id ("" is the default), or by the full path of a font file. */
typedef struct fonts_setting {
    char spec[FONTS_SPEC_MAX];
    int size;
} fonts_setting_t;

typedef struct fonts_choice {
    const char *id;
    const char *label;
} fonts_choice_t;

const char *
fonts_roleName(fonts_role_t role);

const fonts_setting_t *
fonts_get(fonts_role_t role);

/* Checks the font (it opens; for code, every character has the same width) and stores it. 0, with the reason in
   err, when it cannot be used. Nothing on screen changes until fonts_apply. */
int
fonts_set(fonts_role_t role, const char *spec, int size, char *err, size_t errCap);

/* Only committed settings are saved in the config, so a font being tried on the Fonts page is not. */
void
fonts_commit(void);

/* Back to the committed settings. 1 if anything changed (then fonts_apply shows it). */
int
fonts_revert(void);

/* Loads the stored fonts and lays the windows out again. A font that no longer opens is drawn with the default,
   with a console message; the setting is kept. */
void
fonts_apply(void);

/* Once the window exists: fonts_apply, unless everything is at its default. */
void
fonts_applyConfig(void);

/* The bundled fonts, then the installed ones this role can use. */
int
fonts_listChoices(fonts_role_t role, fonts_choice_t *out, int cap);

/* The id of the choice with this id or label (case ignored), or NULL. */
const char *
fonts_findChoice(fonts_role_t role, const char *name);

/* A setting's font as the user knows it: a label, or the file's path. */
const char *
fonts_describe(const char *spec);

int
fonts_isFile(const char *spec);

void
fonts_resetConfig(void);

void
fonts_persistConfig(FILE *f);

void
fonts_loadConfigProperty(const char *prop, const char *value);
