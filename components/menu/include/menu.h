// Copyright 2020 Espressif Systems (Shanghai) PTE LTD
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.


#ifndef MENU_H
#define MENU_H

#include "esp_err.h"
#include "u8g2.h"
#include "oled_tasks.h"
#include "rotary_encoder.h"
#include "rgb_led.h"

/** 
 * @brief DeepDeck Status 
 * 
 */
typedef enum {
	S_NORMAL = 0,
    S_SETTINGS,
    S_SCREENSAVER,
    S_AGENTS // each key is a coding agent, see main/agent_mode.h
	
} deepdeck_status_t;

typedef enum {
    MENU_NONE,
	MENU_SELECT,
    MENU_HOME,
    MENU_UP,
    MENU_DOWN,
    MENU_PREV,
    MENU_NEXT
	
} menu_event_t;

extern deepdeck_status_t deepdeck_status;

/** @brief Pass a knob event to the menu */
void menu_command(encoder_state_t encoder_action);
void menu_event(menu_event_t event);

/** @brief Show the menu until it is closed */
void menu_screen(void);

/* Change a setting and store it */
void menu_set_screensaver(uint16_t seconds);
void menu_set_brightness(uint8_t percent);
void menu_send_rgb_mode(uint8_t mode);

#endif
