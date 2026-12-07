/*
 * Which build this is: upstream's release version, this fork's own version and the build stamp.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>

/* This fork's version (Bippym/engine9000-public): raise it by hand with each set of features. Upstream's
 * version comes from assets/release_minor.txt, as before. */
#define VERSION_FORK_NAME "Bippy"
#define VERSION_FORK "1.00"

/* "v0.66": upstream's release (assets/release_minor.txt + 1). */
const char *
version_upstream(void);

/* "Bippy v1.00" */
const char *
version_fork(void);

/* "e1ecdb8-dirty, 2026-12-06 21:30": the commit built (-dirty: with uncommitted changes) and when it was linked. */
const char *
version_build(void);

/* "v0.66 + Bippy v1.00" */
const char *
version_short(void);

/* "Version v0.66 | Bippy v1.00 (e1ecdb8-dirty, 2026-12-06 21:30)" */
const char *
version_full(void);
