// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

#include <stdint.h>
#include <stdio.h>
#include "badge_bsp_input_hooks.h"
#include "bsp/i2c.h"
#include "bsp/input.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "tca8418.h"
#include "why2025_hardware.h"

static char const* TAG = "BSP INPUT";

static QueueHandle_t           event_queue       = NULL;
static bool                    prev_button_state = false;
static tca8418_handle_t        tca8418_handle    = {0};
static uint32_t                active_modifiers  = 0;
static bool                    super_used        = false;
static i2c_master_bus_handle_t i2c_handle;

typedef enum {
    WHY2025_KEY_ESC       = 1,
    WHY2025_KEY_F1        = 2,
    WHY2025_KEY_F2        = 3,
    WHY2025_KEY_F3        = 4,
    WHY2025_KEY_F4        = 5,
    WHY2025_KEY_F5        = 6,
    WHY2025_KEY_F6        = 7,
    WHY2025_KEY_BACKSPACE = 8,
    WHY2025_KEY_0         = 9,

    WHY2025_KEY_MINUS = 10,
    WHY2025_KEY_GRAVE = 11,
    WHY2025_KEY_1     = 12,
    WHY2025_KEY_2     = 13,
    WHY2025_KEY_3     = 14,
    WHY2025_KEY_4     = 15,
    WHY2025_KEY_5     = 16,
    WHY2025_KEY_6     = 17,
    WHY2025_KEY_7     = 18,
    WHY2025_KEY_8     = 19,

    WHY2025_KEY_9   = 20,
    WHY2025_KEY_TAB = 21,
    WHY2025_KEY_Q   = 22,
    WHY2025_KEY_W   = 23,
    WHY2025_KEY_E   = 24,
    WHY2025_KEY_R   = 25,
    WHY2025_KEY_T   = 26,
    WHY2025_KEY_Y   = 27,
    WHY2025_KEY_U   = 28,
    WHY2025_KEY_I   = 29,
    WHY2025_KEY_O   = 30,

    WHY2025_KEY_FN = 31,
    WHY2025_KEY_A  = 32,
    WHY2025_KEY_S  = 33,
    WHY2025_KEY_D  = 34,
    WHY2025_KEY_F  = 35,
    WHY2025_KEY_G  = 36,
    WHY2025_KEY_H  = 37,
    WHY2025_KEY_J  = 38,
    WHY2025_KEY_K  = 39,
    WHY2025_KEY_L  = 40,

    WHY2025_KEY_LEFT_SHIFT = 41,
    WHY2025_KEY_Z          = 42,
    WHY2025_KEY_X          = 43,
    WHY2025_KEY_C          = 44,
    WHY2025_KEY_V          = 45,
    WHY2025_KEY_B          = 46,
    WHY2025_KEY_N          = 47,
    WHY2025_KEY_M          = 48,
    WHY2025_KEY_COMMA      = 49,
    WHY2025_KEY_DOT        = 50,

    WHY2025_KEY_LEFT        = 51,
    WHY2025_KEY_DOWN        = 52,
    WHY2025_KEY_RIGHT       = 53,
    WHY2025_KEY_SLASH       = 54,
    WHY2025_KEY_UP          = 55,
    WHY2025_KEY_RIGHT_SHIFT = 56,
    WHY2025_KEY_SEMICOLON   = 57,
    WHY2025_KEY_APOSTROPHE  = 58,
    WHY2025_KEY_ENTER       = 59,
    WHY2025_KEY_EQUAL       = 60,

    WHY2025_KEY_CTRL         = 61,
    WHY2025_KEY_SUPER        = 62,
    WHY2025_KEY_LEFT_ALT     = 63,
    WHY2025_KEY_BACKSLASH    = 64,
    WHY2025_KEY_SPACE        = 65,
    WHY2025_KEY_RIGHT_ALT    = 68,
    WHY2025_KEY_P            = 69,
    WHY2025_KEY_LEFT_BRACKET = 70,

    WHY2025_KEY_RIGHT_BRACKET = 80,

} WHY2025_keys_t;

typedef struct {
    char        ascii;           // Character entered by the key, '\0' if the key doesn't enter text
    char        ascii_shift;     // Character entered with shift
    char const* utf8;            // UTF-8 text entered by the key
    char const* utf8_shift;      // UTF-8 text entered with shift
    char const* utf8_alt;        // UTF-8 text entered with right alt
    char const* utf8_shift_alt;  // UTF-8 text entered with shift and right alt
} why2025_key_text_t;

typedef struct {
    bsp_input_scancode_t       scancode;        // BSP_INPUT_SCANCODE_NONE if the key code isn't used
    bsp_input_navigation_key_t navigation_key;  // BSP_INPUT_NAVIGATION_KEY_NONE if the key sends no navigation events
    uint32_t                   modifier;        // Modifier flag of a modifier key, 0 for other keys
    why2025_key_text_t         text;
    // Codes sent instead of scancode and navigation_key when the key is pressed while the function key is held,
    // BSP_INPUT_SCANCODE_NONE if the function key doesn't change the key
    bsp_input_scancode_t       fn_scancode;
    bsp_input_navigation_key_t fn_navigation_key;
} why2025_key_t;

// Keyboard layout, indexed by TCA8418 key code. Matches the Tanmatsu keyboard.
static why2025_key_t const key_map[] = {
    [WHY2025_KEY_ESC]         = {.scancode = BSP_INPUT_SCANCODE_ESC, .navigation_key = BSP_INPUT_NAVIGATION_KEY_ESC},
    [WHY2025_KEY_F1]          = {.scancode = BSP_INPUT_SCANCODE_F1, .navigation_key = BSP_INPUT_NAVIGATION_KEY_F1},
    [WHY2025_KEY_F2]          = {.scancode = BSP_INPUT_SCANCODE_F2, .navigation_key = BSP_INPUT_NAVIGATION_KEY_F2},
    [WHY2025_KEY_F3]          = {.scancode = BSP_INPUT_SCANCODE_F3, .navigation_key = BSP_INPUT_NAVIGATION_KEY_F3},
    [WHY2025_KEY_F4]          = {.scancode = BSP_INPUT_SCANCODE_F4, .navigation_key = BSP_INPUT_NAVIGATION_KEY_F4},
    [WHY2025_KEY_F5]          = {.scancode = BSP_INPUT_SCANCODE_F5, .navigation_key = BSP_INPUT_NAVIGATION_KEY_F5},
    [WHY2025_KEY_F6]          = {.scancode = BSP_INPUT_SCANCODE_F6, .navigation_key = BSP_INPUT_NAVIGATION_KEY_F6},
    [WHY2025_KEY_BACKSPACE]   = {.scancode       = BSP_INPUT_SCANCODE_BACKSPACE,
                                 .navigation_key = BSP_INPUT_NAVIGATION_KEY_BACKSPACE,
                                 .text           = {'\b', '\b', "\b", "\b", "\b", "\b"}},
    [WHY2025_KEY_0]           = {.scancode = BSP_INPUT_SCANCODE_0, .text = {'0', ')', "0", ")", "’", "̊"}},
    [WHY2025_KEY_MINUS]       = {.scancode = BSP_INPUT_SCANCODE_MINUS, .text = {'-', '_', "-", "_", "¥", "̣"}},
    [WHY2025_KEY_GRAVE]       = {.scancode = BSP_INPUT_SCANCODE_GRAVE, .text = {'`', '~', "`", "~", "`", "~"}},
    [WHY2025_KEY_1]           = {.scancode = BSP_INPUT_SCANCODE_1, .text = {'1', '!', "1", "!", "¡", "¹"}},
    [WHY2025_KEY_2]           = {.scancode = BSP_INPUT_SCANCODE_2, .text = {'2', '@', "2", "@", "²", "̋"}},
    [WHY2025_KEY_3]           = {.scancode = BSP_INPUT_SCANCODE_3, .text = {'3', '#', "3", "#", "³", "̄"}},
    [WHY2025_KEY_4]           = {.scancode = BSP_INPUT_SCANCODE_4, .text = {'4', '$', "4", "$", "¤", "£"}},
    [WHY2025_KEY_5]           = {.scancode = BSP_INPUT_SCANCODE_5, .text = {'5', '%', "5", "%", "€", "¸"}},
    [WHY2025_KEY_6]           = {.scancode = BSP_INPUT_SCANCODE_6, .text = {'6', '^', "6", "^", "¼", "̂"}},
    [WHY2025_KEY_7]           = {.scancode = BSP_INPUT_SCANCODE_7, .text = {'7', '&', "7", "&", "½", "̛"}},
    [WHY2025_KEY_8]           = {.scancode = BSP_INPUT_SCANCODE_8, .text = {'8', '*', "8", "*", "¾", "̨"}},
    [WHY2025_KEY_9]           = {.scancode = BSP_INPUT_SCANCODE_9, .text = {'9', '(', "9", "(", "‘", "̆"}},
    [WHY2025_KEY_TAB]         = {.scancode       = BSP_INPUT_SCANCODE_TAB,
                                 .navigation_key = BSP_INPUT_NAVIGATION_KEY_TAB,
                                 .text           = {'\t', '\t', "\t", "\t", "\t", "\t"}},
    [WHY2025_KEY_Q]           = {.scancode = BSP_INPUT_SCANCODE_Q, .text = {'q', 'Q', "q", "Q", "ä", "Ä"}},
    [WHY2025_KEY_W]           = {.scancode = BSP_INPUT_SCANCODE_W, .text = {'w', 'W', "w", "W", "å", "Å"}},
    [WHY2025_KEY_E]           = {.scancode = BSP_INPUT_SCANCODE_E, .text = {'e', 'E', "e", "E", "é", "É"}},
    [WHY2025_KEY_R]           = {.scancode = BSP_INPUT_SCANCODE_R, .text = {'r', 'R', "r", "R", "®", "™"}},
    [WHY2025_KEY_T]           = {.scancode = BSP_INPUT_SCANCODE_T, .text = {'t', 'T', "t", "T", "þ", "Þ"}},
    [WHY2025_KEY_Y]           = {.scancode = BSP_INPUT_SCANCODE_Y, .text = {'y', 'Y', "y", "Y", "ü", "Ü"}},
    [WHY2025_KEY_U]           = {.scancode = BSP_INPUT_SCANCODE_U, .text = {'u', 'U', "u", "U", "ú", "Ú"}},
    [WHY2025_KEY_I]           = {.scancode = BSP_INPUT_SCANCODE_I, .text = {'i', 'I', "i", "I", "í", "Í"}},
    [WHY2025_KEY_O]           = {.scancode = BSP_INPUT_SCANCODE_O, .text = {'o', 'O', "o", "O", "ó", "Ó"}},
    [WHY2025_KEY_FN]          = {.scancode = BSP_INPUT_SCANCODE_FN, .modifier = BSP_INPUT_MODIFIER_FUNCTION},
    [WHY2025_KEY_A]           = {.scancode = BSP_INPUT_SCANCODE_A, .text = {'a', 'A', "a", "A", "á", "Á"}},
    [WHY2025_KEY_S]           = {.scancode = BSP_INPUT_SCANCODE_S, .text = {'s', 'S', "s", "S", "ß", "§"}},
    [WHY2025_KEY_D]           = {.scancode = BSP_INPUT_SCANCODE_D, .text = {'d', 'D', "d", "D", "ð", "Ð"}},
    [WHY2025_KEY_F]           = {.scancode = BSP_INPUT_SCANCODE_F, .text = {'f', 'F', "f", "F", "ë", "Ë"}},
    [WHY2025_KEY_G]           = {.scancode = BSP_INPUT_SCANCODE_G, .text = {'g', 'G', "g", "G", "g", "G"}},
    [WHY2025_KEY_H]           = {.scancode = BSP_INPUT_SCANCODE_H, .text = {'h', 'H', "h", "H", "h", "H"}},
    [WHY2025_KEY_J]           = {.scancode = BSP_INPUT_SCANCODE_J, .text = {'j', 'J', "j", "J", "ï", "Ï"}},
    [WHY2025_KEY_K]           = {.scancode = BSP_INPUT_SCANCODE_K, .text = {'k', 'K', "k", "K", "œ", "Œ"}},
    [WHY2025_KEY_L]           = {.scancode = BSP_INPUT_SCANCODE_L, .text = {'l', 'L', "l", "L", "ø", "L"}},
    [WHY2025_KEY_LEFT_SHIFT]  = {.scancode = BSP_INPUT_SCANCODE_LEFTSHIFT, .modifier = BSP_INPUT_MODIFIER_SHIFT_L},
    [WHY2025_KEY_Z]           = {.scancode = BSP_INPUT_SCANCODE_Z, .text = {'z', 'Z', "z", "Z", "æ", "Æ"}},
    [WHY2025_KEY_X]           = {.scancode = BSP_INPUT_SCANCODE_X, .text = {'x', 'X', "x", "X", "·", " ̵"}},
    [WHY2025_KEY_C]           = {.scancode = BSP_INPUT_SCANCODE_C, .text = {'c', 'C', "c", "C", "©", "¢"}},
    [WHY2025_KEY_V]           = {.scancode = BSP_INPUT_SCANCODE_V, .text = {'v', 'V', "v", "V", "v", "V"}},
    [WHY2025_KEY_B]           = {.scancode = BSP_INPUT_SCANCODE_B, .text = {'b', 'B', "b", "B", "b", "B"}},
    [WHY2025_KEY_N]           = {.scancode = BSP_INPUT_SCANCODE_N, .text = {'n', 'N', "n", "N", "ñ", "Ñ"}},
    [WHY2025_KEY_M]           = {.scancode = BSP_INPUT_SCANCODE_M, .text = {'m', 'M', "m", "M", "µ", "±"}},
    [WHY2025_KEY_COMMA]       = {.scancode = BSP_INPUT_SCANCODE_COMMA, .text = {',', '<', ",", "<", "̧", "̌"}},
    [WHY2025_KEY_DOT]         = {.scancode = BSP_INPUT_SCANCODE_DOT, .text = {'.', '>', ".", ">", "̇", "̌"}},
    [WHY2025_KEY_LEFT]        = {.scancode          = BSP_INPUT_SCANCODE_ESCAPED_GREY_LEFT,
                                 .navigation_key    = BSP_INPUT_NAVIGATION_KEY_LEFT,
                                 .fn_scancode       = BSP_INPUT_SCANCODE_ESCAPED_GREY_HOME,
                                 .fn_navigation_key = BSP_INPUT_NAVIGATION_KEY_HOME},
    [WHY2025_KEY_DOWN]        = {.scancode          = BSP_INPUT_SCANCODE_ESCAPED_GREY_DOWN,
                                 .navigation_key    = BSP_INPUT_NAVIGATION_KEY_DOWN,
                                 .fn_scancode       = BSP_INPUT_SCANCODE_ESCAPED_GREY_PGDN,
                                 .fn_navigation_key = BSP_INPUT_NAVIGATION_KEY_PGDN},
    [WHY2025_KEY_RIGHT]       = {.scancode          = BSP_INPUT_SCANCODE_ESCAPED_GREY_RIGHT,
                                 .navigation_key    = BSP_INPUT_NAVIGATION_KEY_RIGHT,
                                 .fn_scancode       = BSP_INPUT_SCANCODE_ESCAPED_GREY_END,
                                 .fn_navigation_key = BSP_INPUT_NAVIGATION_KEY_END},
    [WHY2025_KEY_SLASH]       = {.scancode = BSP_INPUT_SCANCODE_SLASH, .text = {'/', '?', "/", "?", "¿", "̉"}},
    [WHY2025_KEY_UP]          = {.scancode          = BSP_INPUT_SCANCODE_ESCAPED_GREY_UP,
                                 .navigation_key    = BSP_INPUT_NAVIGATION_KEY_UP,
                                 .fn_scancode       = BSP_INPUT_SCANCODE_ESCAPED_GREY_PGUP,
                                 .fn_navigation_key = BSP_INPUT_NAVIGATION_KEY_PGUP},
    [WHY2025_KEY_RIGHT_SHIFT] = {.scancode = BSP_INPUT_SCANCODE_RIGHTSHIFT, .modifier = BSP_INPUT_MODIFIER_SHIFT_R},
    [WHY2025_KEY_SEMICOLON]   = {.scancode = BSP_INPUT_SCANCODE_SEMICOLON, .text = {';', ':', ";", ":", "̨", "̈"}},
    [WHY2025_KEY_APOSTROPHE]  = {.scancode = BSP_INPUT_SCANCODE_APOSTROPHE, .text = {'\'', '"', "'", "\"", "́", "̈"}},
    [WHY2025_KEY_ENTER]     = {.scancode = BSP_INPUT_SCANCODE_ENTER, .navigation_key = BSP_INPUT_NAVIGATION_KEY_RETURN},
    [WHY2025_KEY_EQUAL]     = {.scancode = BSP_INPUT_SCANCODE_EQUAL, .text = {'=', '+', "=", "+", "̋", "̛"}},
    [WHY2025_KEY_CTRL]      = {.scancode = BSP_INPUT_SCANCODE_LEFTCTRL, .modifier = BSP_INPUT_MODIFIER_CTRL_L},
    [WHY2025_KEY_SUPER]     = {.scancode = BSP_INPUT_SCANCODE_ESCAPED_LEFTMETA, .modifier = BSP_INPUT_MODIFIER_SUPER_L},
    [WHY2025_KEY_LEFT_ALT]  = {.scancode = BSP_INPUT_SCANCODE_LEFTALT, .modifier = BSP_INPUT_MODIFIER_ALT_L},
    [WHY2025_KEY_BACKSLASH] = {.scancode = BSP_INPUT_SCANCODE_BACKSLASH, .text = {'\\', '|', "\\", "|", "¬", "¦"}},
    [WHY2025_KEY_SPACE]     = {.scancode       = BSP_INPUT_SCANCODE_SPACE,
                               .navigation_key = BSP_INPUT_NAVIGATION_KEY_SPACE_M,
                               .text           = {' ', ' ', " ", " ", " ", " "}},
    [WHY2025_KEY_RIGHT_ALT] = {.scancode = BSP_INPUT_SCANCODE_ESCAPED_RALT, .modifier = BSP_INPUT_MODIFIER_ALT_R},
    [WHY2025_KEY_P]         = {.scancode = BSP_INPUT_SCANCODE_P, .text = {'p', 'P', "p", "P", "ö", "Ö"}},
    [WHY2025_KEY_LEFT_BRACKET]  = {.scancode = BSP_INPUT_SCANCODE_LEFTBRACE, .text = {'[', '{', "[", "{", "«", "“"}},
    [WHY2025_KEY_RIGHT_BRACKET] = {.scancode = BSP_INPUT_SCANCODE_RIGHTBRACE, .text = {']', '}', "]", "}", "»", "”"}},
};

#define WHY2025_NUM_KEY_CODES (sizeof(key_map) / sizeof(key_map[0]))

static bool key_state[WHY2025_NUM_KEY_CODES] = {0};  // Pressed state of each key, indexed by TCA8418 key code

// Whether each key was pressed while the function key was held and has function key codes. Kept until the key is
// released, so that the release sends the same codes as the press even when the function key is released first.
static bool key_fn[WHY2025_NUM_KEY_CODES] = {0};

static bsp_input_scancode_t key_scancode(size_t code) {
    return key_fn[code] ? key_map[code].fn_scancode : key_map[code].scancode;
}

static bsp_input_navigation_key_t key_navigation_key(size_t code) {
    return key_fn[code] ? key_map[code].fn_navigation_key : key_map[code].navigation_key;
}

static void send_navigation_event(bsp_input_navigation_key_t key, bool state, uint32_t modifiers) {
    bsp_input_event_t event = {
        .type                      = INPUT_EVENT_TYPE_NAVIGATION,
        .args_navigation.key       = key,
        .args_navigation.modifiers = modifiers,
        .args_navigation.state     = state,
    };
    // Offer to hooks first; if consumed, don't queue
    if (!bsp_input_hooks_process(&event)) {
        xQueueSend(event_queue, &event, 0);
    }
}

static void send_keyboard_event(char ascii, char const* utf8, uint32_t modifiers) {
    bsp_input_event_t event = {
        .type                    = INPUT_EVENT_TYPE_KEYBOARD,
        .args_keyboard.ascii     = ascii,
        .args_keyboard.modifiers = modifiers,
    };
    strlcpy(event.args_keyboard.utf8, utf8, sizeof(event.args_keyboard.utf8));
    // Offer to hooks first; if consumed, don't queue
    if (!bsp_input_hooks_process(&event)) {
        xQueueSend(event_queue, &event, 0);
    }
}

static void send_action_event(bsp_input_action_type_t action, bool state) {
    bsp_input_event_t event = {
        .type              = INPUT_EVENT_TYPE_ACTION,
        .args_action.type  = action,
        .args_action.state = state,
    };
    // Offer to hooks first; if consumed, don't queue
    if (!bsp_input_hooks_process(&event)) {
        xQueueSend(event_queue, &event, 0);
    }
}

static void send_scancode_event(bsp_input_scancode_t scancode, bool state) {
    bsp_input_event_t event = {
        .type                    = INPUT_EVENT_TYPE_SCANCODE,
        .args_scancode.scancode  = scancode | (state ? 0 : BSP_INPUT_SCANCODE_RELEASE_MODIFIER),
        .args_scancode.modifiers = active_modifiers,
    };
    // Offer to hooks first; if consumed, don't queue
    if (!bsp_input_hooks_process(&event)) {
        xQueueSend(event_queue, &event, 0);
    }
}

static void handle_keyboard_text_entry(why2025_key_text_t const* text, uint32_t modifiers) {
    char        value_ascii = (modifiers & BSP_INPUT_MODIFIER_SHIFT) ? text->ascii_shift : text->ascii;
    char const* value_utf8  = (modifiers & BSP_INPUT_MODIFIER_ALT_R)
                                  ? ((modifiers & BSP_INPUT_MODIFIER_SHIFT) ? text->utf8_shift_alt : text->utf8_alt)
                                  : ((modifiers & BSP_INPUT_MODIFIER_SHIFT) ? text->utf8_shift : text->utf8);
    bsp_input_event_t event = {
        .type                    = INPUT_EVENT_TYPE_KEYBOARD,
        .args_keyboard.ascii     = value_ascii,
        .args_keyboard.modifiers = modifiers,
    };
    if (value_utf8) {
        strlcpy(event.args_keyboard.utf8, value_utf8, sizeof(event.args_keyboard.utf8));
    } else {
        event.args_keyboard.utf8[0] = value_ascii;
        event.args_keyboard.utf8[1] = 0;
    }
    xQueueSend(event_queue, &event, 0);
}

static void tca8418_cad_callback(tca8418_handle_t* handle) {
    ESP_LOGI(TAG, "Ctrl-Alt-Del key sequence detected\r\n");
}

static void tca8418_overflow_callback(tca8418_handle_t* handle) {
    ESP_LOGW(TAG, "key event FIFO overflow\r\n");
}

static void tca8418_lock_callback(tca8418_handle_t* handle) {
    ESP_LOGI(TAG, "keypad lock state changed\r\n");
}

static void tca8418_gpi_callback(tca8418_handle_t* handle) {
    ESP_LOGI(TAG, "GPI state changed\r\n");
}

static void tca8418_key_callback(tca8418_handle_t* handle) {
    // Drain the key event FIFO (up to 10 entries deep)
    for (int i = 0; i < 10; i++) {
        bool    pressed = false;
        uint8_t code    = 0;
        if (tca8418_get_key_event_a(handle, &pressed, &code) != ESP_OK || code == 0) {
            break;
        }
        ESP_DRAM_LOGI(TAG, "key event %d\r\n", code);

        if (code >= WHY2025_NUM_KEY_CODES || key_map[code].scancode == BSP_INPUT_SCANCODE_NONE) {
            ESP_LOGW(TAG, "Unmapped key pressed: %u", code);
            continue;
        }

        why2025_key_t const* key = &key_map[code];
        key_state[code]          = pressed;

        if (pressed) {
            active_modifiers |= key->modifier;
        } else {
            active_modifiers &= ~key->modifier;
        }

        // The super key is used as a modifier once another key is held while it is held
        for (size_t other = 0; other < WHY2025_NUM_KEY_CODES; other++) {
            if (other != WHY2025_KEY_SUPER && key_state[other]) {
                super_used = true;
            }
        }

        // Pressing and releasing the super key without using it as a modifier sends a super navigation key
        if (code == WHY2025_KEY_SUPER) {
            if (pressed) {
                super_used = false;
            } else if (!super_used) {
                send_navigation_event(BSP_INPUT_NAVIGATION_KEY_SUPER, true, active_modifiers);
                send_navigation_event(BSP_INPUT_NAVIGATION_KEY_SUPER, false, active_modifiers);
            }
        }

        // Arrow keys send page up, home, page down and end when pressed while the function key is held
        if (pressed) {
            key_fn[code] =
                (active_modifiers & BSP_INPUT_MODIFIER_FUNCTION) && key->fn_scancode != BSP_INPUT_SCANCODE_NONE;
        }

        send_scancode_event(key_scancode(code), pressed);

        bsp_input_navigation_key_t navigation_key = key_navigation_key(code);
        if (navigation_key != BSP_INPUT_NAVIGATION_KEY_NONE) {
            send_navigation_event(navigation_key, pressed, active_modifiers);
        }

        if (pressed && key->text.ascii != '\0') {
            handle_keyboard_text_entry(&key->text, active_modifiers);
        }
    }
}

esp_err_t why_keyboard_reset_and_init() {
    esp_err_t res = tca8418_initialize(&tca8418_handle, i2c_handle, BSP_KBD_RST, BSP_KBD_INT);
    if (res != ESP_OK) {
        return res;
    }

    // Use all row and column pins as keypad (key scan) pins
    ESP_RETURN_ON_ERROR(tca8418_set_kp_gpio1(&tca8418_handle, true, true, true, true, true, true, true, true), TAG,
                        "Failed to configure keypad rows");
    ESP_RETURN_ON_ERROR(tca8418_set_kp_gpio2(&tca8418_handle, true, true, true, true, true, true, true, true), TAG,
                        "Failed to configure keypad columns 0-7");
    ESP_RETURN_ON_ERROR(tca8418_set_kp_gpio3(&tca8418_handle, true, true), TAG,
                        "Failed to configure keypad columns 8-9");

    ESP_RETURN_ON_ERROR(tca8418_set_cad_callback(&tca8418_handle, tca8418_cad_callback), TAG,
                        "Failed to set CAD callback");
    ESP_RETURN_ON_ERROR(tca8418_set_lock_callback(&tca8418_handle, tca8418_lock_callback), TAG,
                        "Failed to set lock callback");
    ESP_RETURN_ON_ERROR(tca8418_set_gpi_callback(&tca8418_handle, tca8418_gpi_callback), TAG,
                        "Failed to set GPI callback");
    ESP_RETURN_ON_ERROR(tca8418_set_overflow_callback(&tca8418_handle, tca8418_overflow_callback), TAG,
                        "Failed to set overflow callback");
    ESP_RETURN_ON_ERROR(tca8418_set_key_callback(&tca8418_handle, tca8418_key_callback), TAG,
                        "Failed to set key callback");

    // Enable all interrupt sources (overflow, keypad lock, GPI, key events)
    ESP_RETURN_ON_ERROR(tca8418_set_cfg(&tca8418_handle, false, false, false, false, true, true, true, true), TAG,
                        "Failed to configure TCA8418 interrupts");
    return ESP_OK;
}

esp_err_t bsp_input_initialize(void) {
    if (event_queue == NULL) {
        event_queue = xQueueCreate(32, sizeof(bsp_input_event_t));
        ESP_RETURN_ON_FALSE(event_queue, ESP_ERR_NO_MEM, TAG, "Failed to create input event queue");
    }

    bsp_i2c_primary_bus_get_handle(&i2c_handle);
    return why_keyboard_reset_and_init();
}

esp_err_t bsp_input_get_queue(QueueHandle_t* out_queue) {
    if (out_queue == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (event_queue == NULL) {
        return ESP_FAIL;
    }
    *out_queue = event_queue;
    return ESP_OK;
}

bool bsp_input_needs_on_screen_keyboard(void) {
    return false;
}

esp_err_t bsp_input_get_backlight_brightness(uint8_t* out_percentage) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_input_set_backlight_brightness(uint8_t percentage) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_input_read_navigation_key(bsp_input_navigation_key_t key, bool* out_state) {
    if (out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_state = false;
    if (key == BSP_INPUT_NAVIGATION_KEY_SUPER) {
        *out_state = key_state[WHY2025_KEY_SUPER];
    } else if (key != BSP_INPUT_NAVIGATION_KEY_NONE) {
        for (size_t code = 0; code < WHY2025_NUM_KEY_CODES; code++) {
            if (key_state[code] && key_navigation_key(code) == key) {
                *out_state = true;
            }
        }
    }
    return ESP_OK;
}

esp_err_t bsp_input_read_scancode(bsp_input_scancode_t key, bool* out_state) {
    if (out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_state = false;
    if (key != BSP_INPUT_SCANCODE_NONE) {
        for (size_t code = 0; code < WHY2025_NUM_KEY_CODES; code++) {
            if (key_state[code] && key_scancode(code) == key) {
                *out_state = true;
            }
        }
    }
    return ESP_OK;
}

esp_err_t bsp_input_read_action(bsp_input_action_type_t action, bool* out_state) {
    return ESP_ERR_NOT_SUPPORTED;
}
