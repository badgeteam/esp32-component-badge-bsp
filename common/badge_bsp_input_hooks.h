// Board support package API: Input hook system
// SPDX-FileCopyrightText: 2025 Rene Schickbauer
// SPDX-License-Identifier: MIT

#pragma once

#include "bsp/input.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// Maximum number of input hooks
#define BSP_INPUT_MAX_HOOKS 8

// Initialize the input hook system
void bsp_input_hooks_initialize(void);

// Process an event through all registered hooks
// Returns true if any hook consumed the event (should not be queued)
// Must not be called from ISR context. Events generated from within a hook
// callback are not offered to the hooks again (returns false).
bool bsp_input_hooks_process(bsp_input_event_t* event);
