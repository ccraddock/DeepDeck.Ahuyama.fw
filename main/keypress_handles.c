/*
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA 02110-1301, USA.
 *
 * Copyright 2018 Gal Zaidenstein.
 */

#ifndef KEYPRESS_HANDLES_C
#define KEYPRESS_HANDLES_C
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "keymap.c"
#include "matrix.h"
#include "hal_ble.h"
#include "oled_tasks.h"
#include "nvs_keymaps.h"
#include "nvs_funcs.h"
#include "plugin_manager.h"
#include "rgb_led.h"
#include "gesture_handles.h"
#include "esp_timer.h"
#include <sys/lock.h>
// For screensaver_wake(). This file is both #included by deepdeck_tasks.c and
// listed in main/CMakeLists.txt, so it has to compile standalone as well.
#include "deepdeck_tasks.h"
#include "agent_mode.h"
#include "keypress_handles.h"

#define KEY_PRESS_TAG "KEY_PRESS"

uint16_t keycode = 0;

// Sizing the report for N-key rollover
uint8_t current_report[REPORT_LEN] = {0};

// Flag in order to know when to ignore layer change on layer hold
uint8_t layer_hold_flag = 0;
uint8_t prev_layout = 0;

// checking if a modifier key was pressed
uint16_t check_modifier(uint16_t key)
{

	uint8_t cur_mod = 0;
	// these are the modifier keys
	if ((KC_LCTRL <= key) && (key <= KC_RGUI))
	{
		cur_mod = (1 << (key - KC_LCTRL));
		return cur_mod;
	}
	return 0;
}

// checking if a led status key was pressed, returning current led status
uint16_t check_led_status(uint16_t key)
{

	switch (key)
	{
	case KC_NLCK:
		return 1;

	case KC_CAPS:
		return 2;

	case KC_SLCK:
		return 3;
	}
	return 0;
}

// what to do on a media key press
void media_control_send(uint16_t keycode)
{

	uint8_t media_state[2] = {0};
	if (keycode == KC_MEDIA_NEXT_TRACK)
	{
		media_state[1] = 10;
	}
	if (keycode == KC_MEDIA_PREV_TRACK)
	{
		media_state[1] = 11;
	}
	if (keycode == KC_MEDIA_STOP)
	{
		media_state[1] = 12;
	}
	if (keycode == KC_MEDIA_PLAY_PAUSE)
	{
		media_state[1] = 5;
	}
	if (keycode == KC_AUDIO_MUTE)
	{
		media_state[1] = 1;
	}
	if (keycode == KC_AUDIO_VOL_UP)
	{
		SET_BIT(media_state[0], 6);
	}
	if (keycode == KC_AUDIO_VOL_DOWN)
	{
		SET_BIT(media_state[0], 7);
	}

	xQueueSend(media_q, (void *)&media_state, (TickType_t)0);
}

void media_control_release(uint16_t keycode)
{
	uint8_t media_state[2] = {0};
	xQueueSend(media_q, (void *)&media_state, (TickType_t)0);
}

// used for debouncing
static uint32_t millis()
{
	return esp_timer_get_time() / 1000;
}

uint32_t prev_time = 0;
// adjust current layer
void layer_adjust(uint16_t keycode)
{
	uint32_t cur_time = millis();
	if (cur_time - prev_time > DEBOUNCE)
	{
		if (layer_hold_flag == 0)
		{
			/* The layers go round in a circle, with the agents after the last
			 * one. Layers that are switched off are skipped. */
			const bool agents = agent_mode_on();
			int next = agents && keycode == LOWER ? layers_num : current_layout;

			if (keycode == DEFAULT || (agents && keycode == RAISE))
			{
				next = 0;
			}
			else if (keycode == RAISE || keycode == LOWER)
			{
				const int step = keycode == RAISE ? 1 : -1;
				do
				{
					next += step;
				} while (next >= 0 && next < layers_num && !key_layouts[next].active);
			}
			if (next < 0 || next >= layers_num)
			{
				agent_mode_set(!agents); // there may be no other layer
			}
			else
			{
				current_layout = next;
				agent_mode_set(false);
			}
#ifdef OLED_ENABLE
			xQueueSend(layer_recieve_q, &current_layout, (TickType_t)0);
#endif

#ifdef RGB_LEDS
			rgb_mode_t led_mode;
			rgb_mode_defaults(&led_mode);
			nvs_load_led_mode(&led_mode);
			xQueueSend(keyled_q, &led_mode, 0);

#endif
			ESP_LOGI(KEY_PRESS_TAG, "Layer modified!, Current layer: %d",
					 current_layout);
		}
	}
	prev_time = cur_time;
}

// ------------------ Reports -------------------------------------------------

/* What the computer was last told is held down. Anything else that presses keys,
 * like the knobs, adds to it and goes back to it, so it does not let go of them. */
static uint8_t sent_report[REPORT_LEN] = {0};
static _lock_t sent_lock; // or a knob could bring back a key that was just let go

static void add_key(uint8_t report[REPORT_LEN], uint16_t key)
{
	const uint8_t mod = check_modifier(key);

	report[0] |= mod;
	for (int i = MOD_LED_BYTES; mod == 0 && key != KC_NO && i < REPORT_LEN; i++)
	{
		if (report[i] == (uint8_t)key)
		{
			break; // another key has it down already
		}
		if (report[i] == 0)
		{
			report[i] = key;
			break;
		}
	}
}

// @param action a key or a macro. Other actions type nothing
static void add_action(uint8_t report[REPORT_LEN], uint16_t action)
{
	if (action >= MACRO_BASE_VAL && action <= MACRO_HOLD_MAX_VAL)
	{
		/* Only total_macros of these have a macro behind them. The rest do
		 * nothing, because cut down to 8 bits they would type something. */
		for (int i = 0; i < MACRO_LEN && action - MACRO_BASE_VAL < total_macros; i++)
		{
			const uint16_t key = user_macros[action - MACRO_BASE_VAL].key[i];

			if (key == KC_NO)
			{
				break;
			}
			add_key(report, key);
		}
	}
	else if (!(action > LAYER_ADJUST_MIN && action < LAYER_ADJUST_MAX) &&
			 !(action >= LAYER_HOLD_BASE_VAL && action <= LAYER_HOLD_MAX_VAL))
	{
		add_key(report, action);
	}
}

void keypress_send(const uint8_t report[REPORT_LEN])
{
	_lock_acquire(&sent_lock);
	memcpy(sent_report, report, REPORT_LEN);
	xQueueSend(keyboard_q, sent_report, (TickType_t)0);
	_lock_release(&sent_lock);
}

void keypress_tap(uint16_t action)
{
	uint8_t report[REPORT_LEN];

	_lock_acquire(&sent_lock);
	memcpy(report, sent_report, REPORT_LEN);
	add_action(report, action);
	xQueueSend(keyboard_q, report, (TickType_t)0);
	xQueueSend(keyboard_q, sent_report, (TickType_t)0);
	_lock_release(&sent_lock);
}

uint8_t matrix_prev_state[MATRIX_ROWS][MATRIX_COLS] = {0};

/* What each key meant when it went down. The layer can change while a key is
 * held - a layer key, or the API following the focused app - and a release
 * read from the new layer left the old key's modifiers and macro keys stuck. */
static uint16_t pressed_keycode[MATRIX_ROWS][MATRIX_COLS];

// checking the state of each key in the matrix
uint8_t *check_key_state(dd_layer *keymap)
{
	scan_matrix();
	for (uint8_t pad = 0; pad < KEYPADS; pad++)
	{

		uint8_t matrix_state[MATRIX_ROWS][MATRIX_COLS] = {0};
		memcpy(matrix_state, matrix_states[pad], sizeof(matrix_state));

		for (uint8_t col = (MATRIX_COLS * pad); col < ((pad + 1) * (MATRIX_COLS)); col++)
		{
			for (uint8_t row = 0; row < MATRIX_ROWS; row++)
			{

				// if there are no changes on this matrix position, skip to next position
				if (matrix_state[row][col] == matrix_prev_state[row][col])
					continue;

				/* Wake on the physical key, not on the HID report changing.
				 * key_reports() also wakes the screen, but only when the report
				 * it is about to send differs from the last one - so a key that
				 * produces no HID output never woke it. The layer keys are the
				 * obvious case: layer_adjust() handles them internally and the
				 * report comes out identical. */
				screensaver_wake();

#ifdef RGB_LEDS
				rgb_key_led_press(row, col); // report the pressed key
#endif

				if (matrix_state[row][col - MATRIX_COLS * pad] == 1)
				{
					pressed_keycode[row][col] = keymap->key_map[row][col];
				}
				keycode = pressed_keycode[row][col];
				// ESP_LOGW("---", "keycode: %d", keycode);
				// //checking if the keycode is transparent
				// if (keycode == KC_TRNS) {
				// 	if (current_layout == 0) {
				// 		keycode = *default_layouts[MAX_LAYER][row][col];
				// 	} else {
				// 		keycode =
				// 				*default_layouts[current_layout - 1][row][col];
				// 	}
				// }

				if (matrix_state[row][col - MATRIX_COLS * pad] == 1)
				{

					// DISABLE PLUGIN_LAUNCHER. -> TODO ADJUST PLUGIN_BASE_VAL.
					//  // checking for function
					//  if (keycode >= PLUGIN_BASE_VAL)
					//  {
					//  	plugin_launcher(keycode);
					//  	continue;
					//  }

					// checking for layer hold
					if ((keycode >= LAYER_HOLD_BASE_VAL) && (keycode <= LAYER_HOLD_MAX_VAL))
					{
						/* A hold key can outlive the layer it points at, so check
						 * the target still exists before indexing key_layouts. */
						if (layer_hold_flag == 0 && (keycode - LAYER_HOLD_BASE_VAL) < layers_num)
						{
							prev_layout = current_layout;
							current_layout = (keycode - LAYER_HOLD_BASE_VAL);
							layer_hold_flag = 1;
#ifdef OLED_ENABLE
							xQueueSend(layer_recieve_q, &current_layout,
									   (TickType_t)0);
#endif
							ESP_LOGI(KEY_PRESS_TAG,
									 "Layer modified!, Current layer: %d",
									 current_layout);
						}

						continue;
					}

					// checking for layer adjust keycodes
					// if ((keycode >= LAYERS_BASE_VAL) && (keycode < MACRO_BASE_VAL))
					if ((keycode > LAYER_ADJUST_MIN) && (keycode < LAYER_ADJUST_MAX))
					{
						// ESP_LOGW("---", "adjust");
						layer_adjust(keycode);
						continue;
					}

					// checking for media control keycodes
					if ((keycode >= KC_MEDIA_NEXT_TRACK) && (keycode <= KC_AUDIO_VOL_DOWN))
					{
						media_control_send(keycode);
					}

					// checking for system control keycodes
					//				if((keycode>=0XA8)&&(keycode<=0XA7)){
					//					system_control(keycode);
					//					continue;
					//				}

				}
				if (matrix_state[row][col - MATRIX_COLS * pad] == 0)
				{

					// Checking for layer hold release. keycode is what was pressed.
					if ((keycode >= LAYER_HOLD_BASE_VAL) && (keycode <= LAYER_HOLD_MAX_VAL) && (layer_hold_flag == 1))
					{
						// Back to where the hold started, which is not always layer 0
						current_layout = prev_layout;
						layer_hold_flag = 0;
#ifdef OLED_ENABLE
						xQueueSend(layer_recieve_q, &current_layout,
								   (TickType_t)0);
#endif
						ESP_LOGI(KEY_PRESS_TAG,
								 "Layer modified!, Current layer: %d ",
								 current_layout);
					}

					// checking for media control keycodes
					if ((keycode >= KC_MEDIA_NEXT_TRACK) && (keycode <= KC_AUDIO_VOL_DOWN))
					{
						media_control_release(keycode);
					}
				}
			}
		}
		memcpy(matrix_prev_state, matrix_state, sizeof(matrix_state));
	}

	/* Built from everything that is held, every time. Keeping it up to date with
	 * each press and release went wrong when a macro and a key, or two macros,
	 * had a modifier in common or wanted the same place. */
	memset(current_report, 0, sizeof(current_report));
	for (uint8_t row = 0; row < MATRIX_ROWS; row++)
	{
		for (uint8_t col = 0; col < MATRIX_COLS; col++)
		{
			if (matrix_prev_state[row][col] == 1)
			{
				add_action(current_report, pressed_keycode[row][col]);
				current_report[1] |= check_led_status(pressed_keycode[row][col]);
			}
		}
	}
	return current_report;
}

#endif
