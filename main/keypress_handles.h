
#ifndef INC_KEYPRESS_HANDLES_H
#define INC_KEYPRESS_HANDLES_H

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "keyboard_config.h"



// LOWER and RAISE in keymap.c, for code that does not include it
#define LAYER_PREVIOUS 401
#define LAYER_NEXT 402

void layer_adjust(uint16_t keycode);
void media_control_release(uint16_t keycode);
void media_control_send(uint16_t keycode);
uint16_t check_modifier(uint16_t key);

/** Tell the computer what is held down, and remember it */
void keypress_send(const uint8_t report[REPORT_LEN]);
/** Press and release a key or macro, and leave alone what is held down */
void keypress_tap(uint16_t action);


#endif // INC_KEYPRESS_HANDLES_H