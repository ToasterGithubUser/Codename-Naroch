#ifndef _INPUT_H
#define _INPUT_H 1

#include <stdint.h>

/* Keyboard scan codes, including the high-bit marker for extended keys. */
#define KEY_EXTENDED 0x0100

enum key_code {
    KEY_ESCAPE = 0x01,
    KEY_1 = 0x02,
    KEY_2 = 0x03,
    KEY_3 = 0x04,
    KEY_4 = 0x05,
    KEY_5 = 0x06,
    KEY_6 = 0x07,
    KEY_7 = 0x08,
    KEY_8 = 0x09,
    KEY_9 = 0x0A,
    KEY_0 = 0x0B,
    KEY_BACKSPACE = 0x0E,
    KEY_TAB = 0x0F,
    KEY_Q = 0x10,
    KEY_W = 0x11,
    KEY_E = 0x12,
    KEY_R = 0x13,
    KEY_T = 0x14,
    KEY_Y = 0x15,
    KEY_U = 0x16,
    KEY_I = 0x17,
    KEY_O = 0x18,
    KEY_P = 0x19,
    KEY_ENTER = 0x1C,
    KEY_LEFT_CTRL = 0x1D,
    KEY_A = 0x1E,
    KEY_S = 0x1F,
    KEY_D = 0x20,
    KEY_F = 0x21,
    KEY_G = 0x22,
    KEY_H = 0x23,
    KEY_J = 0x24,
    KEY_K = 0x25,
    KEY_L = 0x26,
    KEY_LEFT_SHIFT = 0x2A,
    KEY_Z = 0x2C,
    KEY_X = 0x2D,
    KEY_C = 0x2E,
    KEY_V = 0x2F,
    KEY_B = 0x30,
    KEY_N = 0x31,
    KEY_M = 0x32,
    KEY_RIGHT_SHIFT = 0x36,
    KEY_SPACE = 0x39,
    KEY_UP = KEY_EXTENDED | 0x48,
    KEY_LEFT = KEY_EXTENDED | 0x4B,
    KEY_RIGHT = KEY_EXTENDED | 0x4D,
    KEY_DOWN = KEY_EXTENDED | 0x50
};

struct key_event {
    uint16_t key;
    uint8_t pressed;
    uint8_t character;
    uint16_t dropped;
};

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 for an event, 0 when empty, and -1 on error. */
int key_poll(struct key_event* event);
/* Returns 1 if down, 0 if up, and -1 on error. */
int key_is_down(uint16_t key);

#ifdef __cplusplus
}
#endif

#endif
