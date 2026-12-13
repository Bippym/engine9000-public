/*
 * Which build this is: the release version and the build stamp.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>

/* "v0.66": the release (assets/release_minor.txt + 1). */
const char *
version_upstream(void);

/* "e1ecdb8-dirty, 2026-12-06 21:30": the commit built (-dirty: with uncommitted changes) and when it was linked. */
const char *
version_build(void);

/* "v0.66" */
const char *
version_short(void);

/* "Version v0.66 (e1ecdb8-dirty, 2026-12-06 21:30)" */
const char *
version_full(void);
