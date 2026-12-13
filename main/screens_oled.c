/**
 * @file screens_oled.c
 * @brief The screens in screens.h, for the OLED
 */
#include "keyboard_config.h"
#ifndef TFT_ENABLE
#include "screens.h"
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "agent_mode.h"
#include "battery_monitor.h"
#include "nvs_keymaps.h"
#include "oled_ui.h"

// In oled_tasks.c, 128x32
extern const unsigned char bitmap_deepdeck[];
extern const unsigned char bitmap_ahuyama[];

static void draw_splash(const void *context)
{
	u8g2_DrawBitmap(&u8g2, 0, 16, 16, 32, context);
}

void screen_splash(void)
{
	ui_invalidate();
	ui_render(draw_splash, bitmap_deepdeck);
	vTaskDelay(pdMS_TO_TICKS(1000));
	ui_render(draw_splash, bitmap_ahuyama);
}

typedef struct
{
	uint8_t layer;
	bool needs_user;
} layer_view_t;

static void draw_layer(const void *context)
{
	const layer_view_t *view = context;
	const dd_layer *layer = &key_layouts[view->layer];
	const uint8_t *font = OLED_HUGE;

	ui_text(0, 6, GATTS_TAG, OLED_SMALL, UI_LEFT, 0);
	if (view->needs_user)
	{
		u8g2_DrawBox(&u8g2, 60, 0, 68, 9);
		ui_inverse(true);
		ui_text(94, 7, "Agent asks", OLED_SMALL, UI_CENTER, 0);
		ui_inverse(false);
	}
	else
	{
#ifdef BATT_STAT
		char text[8];
		const uint32_t level = get_battery_level(); // more than 100 is charging
		snprintf(text, sizeof(text), "%lu%%", (unsigned long)(level > 100 ? 100 : level));
		ui_text(OLED_W, 6, text, OLED_SMALL, UI_RIGHT, 0);
#else
		ui_text(OLED_W, 6, oled_wifi_status(), OLED_SMALL, UI_RIGHT, 0);
#endif
	}

	if (ui_text_width(layer->name, font) > OLED_W)
	{
		font = ui_text_width(layer->name, OLED_LARGE) > OLED_W ? OLED_NORMAL : OLED_LARGE;
	}
	ui_text(0, 28, layer->name, font, UI_LEFT, 0);

	for (int row = 0; row < MATRIX_ROWS; row++)
	{
		for (int col = 0; col < MATRIX_COLS; col++)
		{
			char name[sizeof(layer->key_map_names[0][0]) + 1];

			// The saved names are not always terminated
			memcpy(name, layer->key_map_names[row][col], sizeof(name) - 1);
			name[sizeof(name) - 1] = '\0';
			ui_text(col * 32, 42 + row * 7, name, OLED_SMALL, UI_LEFT, 31);
		}
	}
}

void screen_layer(void)
{
	const layer_view_t view = {current_layout, agent_mode_needs_user()}; // other tasks can change them

	if (view.layer < layers_num)
	{
		ui_render(draw_layer, &view);
	}
}

static void draw_waiting(const void *context)
{
	const int step = *(const int *)context;

	ui_header("DeepDeck", NULL);
	ui_text(64, 28, "Waiting for", OLED_NORMAL, UI_CENTER, 0);
	ui_text(64, 39, "a computer", OLED_NORMAL, UI_CENTER, 0);
	for (int i = 0; i < 3; i++)
	{
		u8g2_DrawDisc(&u8g2, 56 + i * 8, 47, i == step ? 2 : 1, U8G2_DRAW_ALL);
	}
	ui_text(64, 62, "Bluetooth: " GATTS_TAG, OLED_SMALL, UI_CENTER, 0);
}

void screen_waiting(void)
{
	const int step = esp_log_timestamp() / 500 % 3;

	ui_render(draw_waiting, &step);
}

static void draw_sleep(const void *context)
{
	ui_text(64, 30, "Going to sleep", OLED_NORMAL, UI_CENTER, 0);
	ui_text(64, 46, "Press a key to wake me", OLED_SMALL, UI_CENTER, 0);
}

void screen_sleep(void)
{
	ui_render(draw_sleep, NULL);
}

void screen_blank(void)
{
	ui_off();
}
#endif
