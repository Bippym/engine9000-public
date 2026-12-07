/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#pragma once

#include <stdint.h>

#include "e9ui_component.h"

e9ui_component_t *
memory_makeComponent(void);

void
memory_restorePersistentState(void);

/* Scrolls the memory panel to show addr (its 16-byte row at the top). */
void
memory_showAddress(uint32_t addr);
