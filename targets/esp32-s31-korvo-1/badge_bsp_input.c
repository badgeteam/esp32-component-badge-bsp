// SPDX-License-Identifier: MIT

#include <stdbool.h>
#include "bsp/input.h"

// The other input functions are provided by the stub implementation.

bool bsp_input_needs_on_screen_keyboard(void) {
    // The board has no keyboard
    return true;
}
