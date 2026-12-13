/**
 * @file menu_ui.c
 * @brief The settings menu
 *
 * The left knob moves and picks. Holding it, or pressing the right one, goes
 * back. Only the drawing is different for the two screens.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "keyboard_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "agent_mode.h"
#include "deepdeck_tasks.h"
#include "menu.h"
#include "nvs_funcs.h"
#include "nvs_keymaps.h"
#include "wifi_link.h"
#ifdef TFT_ENABLE
#include "tft_demo.h"
#include "ui.h"
#else
#include "oled_ui.h"
#endif

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define ROWS 4 // of a list on the screen

static const char *TAG = "menu";
static QueueHandle_t events;

// ------------------ Knobs ---------------------------------------------------

void menu_event(menu_event_t event)
{
	if (events != NULL)
	{
		xQueueSend(events, &event, 0);
	}
}

static menu_event_t wait_event_for(int ms)
{
	menu_event_t event;

	return xQueueReceive(events, &event, ms > 0 ? pdMS_TO_TICKS(ms) : portMAX_DELAY) ? event : MENU_NONE;
}

static menu_event_t wait_event(void)
{
	return wait_event_for(0);
}

// Takes every turn waiting, so drawing never lags behind the knob
static int turns(menu_event_t event)
{
	int n = event == MENU_DOWN ? 1 : event == MENU_UP ? -1 : 0;

	while (xQueuePeek(events, &event, 0) && (event == MENU_DOWN || event == MENU_UP))
	{
		xQueueReceive(events, &event, 0);
		n += event == MENU_DOWN ? 1 : -1;
	}
	return n;
}

static int limit(int value, int low, int high)
{
	return value < low ? low : value > high ? high : value;
}

// ------------------ Home ----------------------------------------------------

typedef enum
{
	TILE_AGENTS,
	TILE_LAYERS,
	TILE_LIGHTS,
	TILE_SETTINGS,
	TILE_NUM
} tile_t;

// ------------------ Lists ---------------------------------------------------

typedef enum
{
	SHOW_NOTHING,
	SHOW_TEXT,	  // a value
	SHOW_COLOR,	  // a swatch
	SHOW_RAINBOW,
	SHOW_COLORS,  // the colours of the first keys of the current layer
	SHOW_STATES	  // the colours of the agents
} show_t;

typedef struct
{
	const char *name;
	show_t show;
	char value[20];
	uint32_t color;
} row_t;

typedef struct
{
	const char *title;
	const char *right;
	row_t *rows;
	int count;
	int selected;
	int first;	// on the screen
	int active; // gets a mark, -1 for none
	void (*update)(row_t *rows); // called twice a second, for values that change by themselves
} list_t;

#ifdef TFT_ENABLE
static void draw_list(const void *context)
{
	const list_t *list = context;

	ui_fill(UI_BG);
	ui_header(list->title, list->right);
	for (int i = list->first; i < list->count && i < list->first + ROWS; i++)
	{
		const row_t *row = &list->rows[i];
		const int y = 20 + (i - list->first) * 27;
		const bool on = i == list->selected;
		int text_x = 14;

		ui_box(5, y, 146, 24, 6, on ? UI_ACCENT_BG : UI_CARD);
		if (on)
		{
			ui_frame(5, y, 146, 24, 6, 1.6f, UI_ACCENT);
		}
		if (list->active >= 0)
		{
			if (i == list->active)
			{
				ui_dot(16, y + 12, 3, UI_BRIGHT_GREEN);
			}
			text_x = 25;
		}

		int room = 144 - text_x;
		switch (row->show)
		{
		case SHOW_TEXT:
			ui_text(143, y + 12, row->value, &ui_font_normal, on ? UI_ACCENT : UI_DIM, UI_RIGHT, 0);
			room -= (int)ui_text_width(row->value, &ui_font_normal) + 6;
			break;
		case SHOW_COLOR:
			ui_box(103, y + 7, 40, 10, 3, row->color);
			room = 100 - text_x;
			break;
		case SHOW_RAINBOW:
			ui_rainbow(103, y + 7, 40, 10);
			room = 100 - text_x;
			break;
		case SHOW_COLORS:
			for (int k = 0; k < 4; k++)
			{
				const dd_key_color_t *c = &key_layouts[current_layout].key_map_colors[k / MATRIX_COLS][k % MATRIX_COLS];
				const dd_key_color_t *l = &key_layouts[current_layout].layer_color;
				if (c->r == 0 && c->g == 0 && c->b == 0)
				{
					c = l; // the same rule as the lights
				}
				ui_box(103 + k * 10.6f, y + 7.5f, 8.4f, 9, 2.5f, (uint32_t)c->r << 16 | c->g << 8 | c->b);
			}
			room = 100 - text_x;
			break;
		case SHOW_STATES:
		{
			static const uint32_t states[] = {UI_GREEN, UI_BLUE, UI_BRIGHT_GREEN, UI_RED};
			for (int k = 0; k < COUNT(states); k++)
			{
				ui_dot(108 + k * 10.4f, y + 12, 3.6f, states[k]);
			}
			room = 100 - text_x;
			break;
		}
		default:
			break;
		}
		ui_text(text_x, y + 12, row->name, on ? &ui_font_bold : &ui_font_normal, UI_TEXT, UI_LEFT, room);
	}
	if (list->count > ROWS)
	{
		const float part = 105.0f / list->count;

		ui_box(154, 20, 2.5f, 105, 1.2f, UI_CARD);
		ui_box(154, 20 + part * list->first, 2.5f, part * ROWS, 1.2f, UI_DIM);
	}
}

static void draw_icon(tile_t tile, float x, float y, uint32_t c)
{
	switch (tile)
	{
	case TILE_AGENTS: // a robot
		ui_frame(x - 9, y - 5, 18, 14, 4, 2, c);
		ui_dot(x - 3.5f, y + 2, 1.7f, c);
		ui_dot(x + 3.5f, y + 2, 1.7f, c);
		ui_line(x, y - 9, x, y - 5, 2, c);
		ui_dot(x, y - 10, 1.8f, c);
		break;
	case TILE_LAYERS:
		ui_line(x - 10, y - 4, x, y - 9, 1.8f, c);
		ui_line(x, y - 9, x + 10, y - 4, 1.8f, c);
		for (int i = 0; i < 3; i++)
		{
			ui_line(x - 10, y - 4 + i * 5, x, y + 1 + i * 5, 1.8f, c);
			ui_line(x, y + 1 + i * 5, x + 10, y - 4 + i * 5, 1.8f, c);
		}
		break;
	case TILE_LIGHTS: // a bulb
		ui_ring(x, y - 3, 7, 2, c);
		ui_line(x - 3, y + 6, x + 3, y + 6, 2, c);
		ui_line(x - 1.5f, y + 9, x + 1.5f, y + 9, 2, c);
		break;
	default: // sliders
	{
		static const int8_t knob[] = {4, -4, 2};
		for (int i = 0; i < 3; i++)
		{
			const float row = y - 7 + i * 7;
			ui_line(x - 9, row, x + 9, row, 1.6f, c);
			ui_dot(x + knob[i], row, 2.8f, c);
		}
	}
	}
}

static void draw_home(const void *context)
{
	static const char *const names[TILE_NUM] = {"Agents", "Layers", "Lights", "Settings"};
	static const uint32_t colors[TILE_NUM] = {UI_ACCENT, 0x6EC8FF, 0xBE8CFF, 0x78E1AA};
	const int selected = *(const int *)context;

	ui_fill(UI_BG);
	ui_header("DeepDeck", agent_mode_on() ? "Agents" : key_layouts[current_layout].name);
	for (int i = 0; i < TILE_NUM; i++)
	{
		const int x = 6 + i % 2 * 76, y = 19 + i / 2 * 49;
		const bool on = i == selected;

		ui_box(x, y, 72, 46, 8, on ? UI_ACCENT_BG : UI_CARD);
		if (on)
		{
			ui_frame(x, y, 72, 46, 8, 1.6f, UI_ACCENT);
		}
		draw_icon(i, x + 36, y + 18, on ? UI_ACCENT : colors[i]);
		ui_text(x + 36, y + 37, names[i], on ? &ui_font_bold : &ui_font_normal, on ? UI_TEXT : 0xC8CEDA, UI_CENTER, 0);
	}
	ui_text(80, 122, "Press to open, hold to close", &ui_font_small, UI_DIM, UI_CENTER, 0);
}
#else
static void draw_list(const void *context)
{
	const list_t *list = context;

	ui_header(list->title, list->right);
	for (int i = list->first; i < list->count && i < list->first + ROWS; i++)
	{
		const row_t *row = &list->rows[i];
		const int y = 12 + (i - list->first) * 13;
		const int text_x = list->active >= 0 ? 10 : 3;
		int room = 121 - text_x;

		if (i == list->selected)
		{
			u8g2_DrawBox(&u8g2, 0, y, 124, 13);
			ui_inverse(true);
		}
		if (i == list->active)
		{
			u8g2_DrawDisc(&u8g2, 5, y + 6, 2, U8G2_DRAW_ALL);
		}
		if (row->show == SHOW_TEXT) // there are no colours to show
		{
			ui_text(121, y + 10, row->value, OLED_SMALL, UI_RIGHT, 0);
			room -= ui_text_width(row->value, OLED_SMALL) + 4;
		}
		ui_text(text_x, y + 10, row->name, OLED_NORMAL, UI_LEFT, room);
		ui_inverse(false);
	}
	if (list->count > ROWS)
	{
		u8g2_DrawBox(&u8g2, 126, 12 + 52 * list->first / list->count, 2, 52 * ROWS / list->count);
	}
}

static void draw_home(const void *context)
{
	row_t rows[TILE_NUM] = {{.name = "Agents"}, {.name = "Layers"}, {.name = "Lights"}, {.name = "Settings"}};
	const list_t list = {.title = "DeepDeck",
						 .right = agent_mode_on() ? "Agents" : key_layouts[current_layout].name,
						 .rows = rows,
						 .count = TILE_NUM,
						 .selected = *(const int *)context,
						 .active = -1};

	draw_list(&list);
}
#endif

// @return the row picked, or -1 to go back
static int run_list(list_t *list)
{
	while (1)
	{
		list->selected = limit(list->selected, 0, list->count - 1);
		list->first = limit(list->first, list->selected - ROWS + 1, list->selected);
		list->first = limit(list->first, 0, list->count > ROWS ? list->count - ROWS : 0);
		if (list->update != NULL)
		{
			list->update(list->rows);
		}
		ui_render(draw_list, list);

		const menu_event_t event = wait_event_for(list->update != NULL ? 500 : 0);
		if (event == MENU_SELECT)
		{
			return list->selected;
		}
		if (event == MENU_HOME)
		{
			return -1;
		}
		list->selected += turns(event);
	}
}

// ------------------ Lights --------------------------------------------------

static void load_lights(rgb_mode_t *mode)
{
	rgb_mode_defaults(mode); // loading only changes what has been saved
	nvs_load_led_mode(mode);
}

static void draw_brightness(const void *context)
{
	const int percent = *(const int *)context;
	char text[8];

	snprintf(text, sizeof(text), "%d", percent);
#ifdef TFT_ENABLE
	ui_fill(UI_BG);
	ui_header("Brightness", NULL);
	ui_arc(80, 68, 41, 8, 135, 405, 0x262C3A);
	ui_arc(80, 68, 41, 8, 135, 135 + 2.7f * percent, UI_ACCENT);
	ui_text(80, 64, text, &ui_font_huge, UI_TEXT, UI_CENTER, 0);
	ui_text(80, 87, "percent", &ui_font_normal, UI_DIM, UI_CENTER, 0);
	ui_text(80, 120, "Turn to set, press to save", &ui_font_small, UI_DIM, UI_CENTER, 0);
#else
	ui_header("Brightness", "percent");
	ui_text(64, 32, text, OLED_HUGE, UI_CENTER, 0);
	u8g2_DrawFrame(&u8g2, 12, 39, 104, 9);
	u8g2_DrawBox(&u8g2, 14, 41, percent, 5);
	ui_text(64, 61, "Turn, press to save", OLED_SMALL, UI_CENTER, 0);
#endif
}

static void run_brightness(void)
{
	rgb_mode_t mode;

	load_lights(&mode);
	const int before = limit(mode.brightness, 1, 100);
	int percent = before;

	while (1)
	{
		ui_render(draw_brightness, &percent);

		const menu_event_t event = wait_event();
		if (event == MENU_SELECT)
		{
			menu_set_brightness(percent);
			return;
		}
		if (event == MENU_HOME)
		{
			mode.brightness = before;
			xQueueSend(keyled_q, &mode, 0);
			return;
		}
		// Small steps at the bottom, where the difference shows
		for (int n = turns(event); n != 0; n -= n > 0 ? 1 : -1)
		{
			percent = limit(percent + (n > 0 ? (percent >= 10 ? 5 : 1) : (percent > 10 ? -5 : -1)), 1, 100);
		}
		// Seen on the keys at once, and only saved when picked
		mode.brightness = percent;
		xQueueSend(keyled_q, &mode, 0);
	}
}

static void run_lights(void)
{
	static const uint8_t modes[] = {RGB_MODE_OFF, RGB_MODE_PULSATING, RGB_MODE_PROGRESSIVE, RGB_MODE_SPARKS,
									RGB_MODE_SOLID, RGB_MODE_LAYER_COLOR, RGB_MODE_KEY_COLOR};
	rgb_mode_t mode;
	row_t rows[] = {
		{.name = "Brightness", .show = SHOW_TEXT},
		{.name = "Off"},
		{.name = "Pulsating"},
		{.name = "Progressive"},
		{.name = "Rainbow", .show = SHOW_RAINBOW},
		{.name = "Solid", .show = SHOW_COLOR},
		{.name = "Layer color", .show = SHOW_COLOR},
		{.name = "Key colors", .show = SHOW_COLORS},
	};
	list_t list = {.title = "Lights", .rows = rows, .count = COUNT(rows)};
	_Static_assert(sizeof(rows) / sizeof(rows[0]) == sizeof(modes) + 1, "One row for each mode, after the brightness");

	while (1)
	{
		const dd_key_color_t *layer = &key_layouts[current_layout].layer_color;

		load_lights(&mode);
		snprintf(rows[0].value, sizeof(rows[0].value), "%d%%", mode.brightness);
		rows[5].color = (uint32_t)mode.rgb[0] << 16 | mode.rgb[1] << 8 | mode.rgb[2];
		rows[6].color = (uint32_t)layer->r << 16 | layer->g << 8 | layer->b;
		list.active = 0;
		for (int i = 0; i < COUNT(modes); i++)
		{
			if (modes[i] == mode.mode)
			{
				list.active = i + 1;
			}
		}

		const int picked = run_list(&list);
		if (picked < 0)
		{
			return;
		}
		if (picked == 0)
		{
			run_brightness();
		}
		else
		{
			menu_send_rgb_mode(modes[picked - 1]);
		}
	}
}

// ------------------ Layers --------------------------------------------------

#define AGENTS_LAYER 0xFF

// @return true if one was picked
static bool run_layers(void)
{
	static row_t rows[16];
	uint8_t layers[16];
	list_t list = {.title = "Layers", .rows = rows, .active = -1};

	memset(rows, 0, sizeof(rows));
	for (int i = 0; i < layers_num && list.count < COUNT(rows) - 1; i++)
	{
		const dd_layer *layer = &key_layouts[i];

		if (!layer->active && i != current_layout)
		{
			continue;
		}
		if (i == current_layout && !agent_mode_on())
		{
			list.active = list.selected = list.count;
		}
		layers[list.count] = i;
		rows[list.count].name = layer->name;
		rows[list.count].show = SHOW_COLOR;
		rows[list.count++].color = (uint32_t)layer->layer_color.r << 16 | layer->layer_color.g << 8 | layer->layer_color.b;
	}

	if (agent_mode_on())
	{
		list.active = list.selected = list.count;
	}
	layers[list.count] = AGENTS_LAYER;
	rows[list.count].name = "Agents";
	rows[list.count].show = SHOW_STATES;
	list.count++;

	const int picked = run_list(&list);
	if (picked < 0)
	{
		return false;
	}
	if (layers[picked] == AGENTS_LAYER)
	{
		agent_mode_set(true);
		return true;
	}
	agent_mode_set(false);
	current_layout = layers[picked];
	xQueueSend(layer_recieve_q, &current_layout, 0);
	return true;
}

// ------------------ Settings ------------------------------------------------

static void minutes_text(char *text, size_t size, int seconds)
{
	if (seconds == 0)
	{
		snprintf(text, size, "Off");
	}
	else if (seconds < 60)
	{
		snprintf(text, size, "%d sec", seconds);
	}
	else
	{
		snprintf(text, size, "%d min", seconds / 60);
	}
}

// @return the choice, or -1 to leave it
static int run_times(const char *title, const uint16_t *seconds, int count, int current)
{
	row_t rows[6] = {0};
	list_t list = {.title = title, .rows = rows, .count = count};
	uint32_t closest = UINT32_MAX;

	for (int i = 0; i < count; i++)
	{
		const uint32_t difference = abs((int)seconds[i] - current);

		minutes_text(rows[i].value, sizeof(rows[i].value), seconds[i]);
		rows[i].name = rows[i].value;
		if (difference < closest)
		{
			closest = difference;
			list.active = list.selected = i;
		}
	}
	const int picked = run_list(&list);
	return picked < 0 ? -1 : seconds[picked];
}

#ifdef TFT_ENABLE
typedef struct
{
	uint32_t count, average_us, slowest_us;
} demo_result_t;

static void draw_demo_result(const void *context)
{
	const demo_result_t *r = context;
	const struct
	{
		const char *name;
		uint32_t value;
	} lines[] = {{"Average", r->average_us}, {"Slowest", r->slowest_us}};
	char text[16];

	ui_fill(UI_BG);
	ui_header("Image demo", NULL);
	for (int i = 0; i < COUNT(lines); i++)
	{
		const int y = 24 + i * 29;
		ui_box(5, y, 150, 25, 6, UI_CARD);
		ui_text(14, y + 12, lines[i].name, &ui_font_normal, UI_TEXT, UI_LEFT, 0);
		snprintf(text, sizeof(text), "%lu.%lu ms", (unsigned long)(lines[i].value / 1000), (unsigned long)(lines[i].value % 1000 / 100));
		ui_text(146, y + 12, text, &ui_font_bold, UI_ACCENT, UI_RIGHT, 0);
	}
	snprintf(text, sizeof(text), "%lu images", (unsigned long)r->count);
	ui_text(80, 93, text, &ui_font_normal, UI_DIM, UI_CENTER, 0);
	ui_text(80, 120, "Press to go back", &ui_font_small, UI_DIM, UI_CENTER, 0);
}

/* Flip through full screen images to show how fast the screen is. Turning the
 * left knob changes the speed and pressing it stops, then shows the timing. */
static void run_image_demo(void)
{
	static const uint16_t interval_ms[] = {1000, 500, 250, 100, 50, 0}; // 0 is as fast as they will draw
	int speed = 2;
	uint64_t total = 0;
	demo_result_t result = {0};
	menu_event_t event = MENU_NONE;

	while (event != MENU_SELECT && event != MENU_HOME)
	{
		const uint32_t started = esp_log_timestamp();
		const uint32_t took = tft_demo_draw(result.count++);

		total += took;
		result.slowest_us = took > result.slowest_us ? took : result.slowest_us;
		do
		{
			event = MENU_NONE;
			xQueueReceive(events, &event, 1); // waits too, so lower priority tasks get to run
			speed = limit(speed + turns(event), 0, COUNT(interval_ms) - 1);
		} while (event == MENU_NONE && esp_log_timestamp() - started < interval_ms[speed]);
	}
	result.average_us = total / result.count;
	ESP_LOGI(TAG, "%lu images, average %lu us, slowest %lu us", (unsigned long)result.count,
			 (unsigned long)result.average_us, (unsigned long)result.slowest_us);

	ui_invalidate();
	ui_render(draw_demo_result, &result);
	do
	{
		event = wait_event();
	} while (event != MENU_SELECT && event != MENU_HOME);
}
#endif

// ------------------ Wi-Fi ---------------------------------------------------

typedef struct
{
	char code[WIFI_LINK_CODE_LEN + 1];
	pairing_t state;
	bool connected;
} pair_view_t;

#ifdef TFT_ENABLE
static void draw_pairing(const void *context)
{
	const pair_view_t *view = context;
	char line[16];

	ui_fill(UI_BG);
	ui_header("Pair a computer", NULL);
	if (view->state == PAIRING_WAITING)
	{
		ui_text(80, 27, view->connected ? "Run this on the computer:" : "Waiting for Wi-Fi...", &ui_font_small, UI_DIM, UI_CENTER, 0);
		ui_text(80, 40, "deepdeck-remote pair", &ui_font_normal, UI_TEXT, UI_CENTER, 0);
		ui_text(80, 56, "and type this code:", &ui_font_small, UI_DIM, UI_CENTER, 0);
		ui_box(8, 65, 144, 42, 6, UI_ACCENT_BG);
		ui_frame(8, 65, 144, 42, 6, 1.6f, UI_ACCENT);
		snprintf(line, sizeof(line), "%.15s", view->code); // three groups and then two
		ui_text(80, 77, line, &ui_font_bold, UI_TEXT, UI_CENTER, 0);
		ui_text(80, 95, view->code + 15, &ui_font_bold, UI_TEXT, UI_CENTER, 0);
		ui_text(80, 119, "Works once, for 3 minutes", &ui_font_small, UI_DIM, UI_CENTER, 0);
		return;
	}
	ui_dot(80, 54, 18, view->state == PAIRING_DONE ? UI_GREEN : UI_RED);
	if (view->state == PAIRING_DONE)
	{
		ui_line(72, 54, 78, 60, 3, UI_TEXT);
		ui_line(78, 60, 89, 48, 3, UI_TEXT);
	}
	else
	{
		ui_line(74, 48, 86, 60, 3, UI_TEXT);
		ui_line(86, 48, 74, 60, 3, UI_TEXT);
	}
	ui_text(80, 88, view->state == PAIRING_DONE ? "Paired" : "Not paired", &ui_font_bold, UI_TEXT, UI_CENTER, 0);
	ui_text(80, 119, "Press to go back", &ui_font_small, UI_DIM, UI_CENTER, 0);
}
#else
static void draw_pairing(const void *context)
{
	const pair_view_t *view = context;
	char line[16];

	ui_header("Pair a computer", NULL);
	if (view->state == PAIRING_WAITING)
	{
		ui_text(64, 19, view->connected ? "Run this and type the code:" : "Waiting for Wi-Fi...", OLED_TINY, UI_CENTER, 0);
		ui_text(64, 29, "deepdeck-remote pair", OLED_NORMAL, UI_CENTER, 0);
		u8g2_DrawFrame(&u8g2, 0, 31, 128, 25);
		snprintf(line, sizeof(line), "%.15s", view->code); // three groups and then two
		ui_text(64, 42, line, u8g2_font_7x13B_tf, UI_CENTER, 0);
		ui_text(64, 53, view->code + 15, u8g2_font_7x13B_tf, UI_CENTER, 0);
		ui_text(64, 63, "Works once, for 3 minutes", OLED_TINY, UI_CENTER, 0);
		return;
	}
	ui_text(64, 36, view->state == PAIRING_DONE ? "Paired" : "Not paired", OLED_LARGE, UI_CENTER, 0);
	ui_text(64, 61, "Press to go back", OLED_SMALL, UI_CENTER, 0);
}
#endif

static void run_pairing(void)
{
	static pair_view_t view;
	menu_event_t event;

	if (wifi_link_full())
	{
		row_t back[] = {{.name = "Forget them first"}};
		list_t full = {.title = "No room for more", .rows = back, .count = COUNT(back), .active = -1};

		run_list(&full);
		return;
	}
	wifi_link_enable(true);
	wifi_link_pair(view.code);
	do
	{
		view.state = wifi_link_pairing();
		view.connected = wifi_link_connected();
		ui_render(draw_pairing, &view);
		event = wait_event_for(500);
	} while (event != MENU_SELECT && event != MENU_HOME);
	wifi_link_stop_pairing();
	memset(&view, 0, sizeof(view));
}

static void update_wifi(row_t *rows)
{
	wifi_link_status(rows[0].value, sizeof(rows[0].value));
	snprintf(rows[2].value, sizeof(rows[2].value), "%d", wifi_link_computers());
}

static void run_wifi(void)
{
	row_t rows[] = {
		{.name = "Wi-Fi", .show = SHOW_TEXT},
		{.name = "Pair a computer"},
		{.name = "Computers", .show = SHOW_TEXT},
	};
	list_t list = {.title = "Wi-Fi", .rows = rows, .count = COUNT(rows), .active = -1, .update = update_wifi};

	while (1)
	{
		switch (run_list(&list))
		{
		case 0:
			wifi_link_enable(!wifi_link_enabled());
			break;
		case 1:
			run_pairing();
			break;
		case 2:
			if (wifi_link_computers() > 0)
			{
				row_t choices[] = {{.name = "Keep them"}, {.name = "Forget them all"}};
				list_t ask = {.title = "Paired computers", .rows = choices, .count = COUNT(choices), .active = -1};

				if (run_list(&ask) == 1)
				{
					wifi_link_forget_computers();
				}
			}
			break;
		default:
			return;
		}
	}
}

// @return true if the menu should close
static bool run_settings(void)
{
	enum
	{
		CONTROL,
		WIGGLE,
		WIFI,
#ifdef SCREENSAVER_SECS
		SCREEN_OFF,
#endif
		DEMO,
		ROW_NUM
	};
	static const uint16_t wiggle_times[] = {0, 60, 240, 600};
	row_t rows[ROW_NUM] = {
		[CONTROL] = {.name = "Agent control", .show = SHOW_TEXT, .value = "5 min"},
		[WIGGLE] = {.name = "Mouse wiggle", .show = SHOW_TEXT},
		[WIFI] = {.name = "Wi-Fi", .show = SHOW_TEXT},
#ifdef SCREENSAVER_SECS
		[SCREEN_OFF] = {.name = "Screen off", .show = SHOW_TEXT},
#endif
#ifdef TFT_ENABLE
		[DEMO] = {.name = "Image demo"},
#else
		[DEMO] = {.name = "DancingBerlin"},
#endif
	};
	list_t list = {.title = "Settings", .right = FIRMWARE_VERSION, .rows = rows, .count = ROW_NUM, .active = -1};

	while (1)
	{
		int value;

		minutes_text(rows[WIGGLE].value, sizeof(rows[WIGGLE].value), mouse_wiggle_get() * 60);
#ifdef SCREENSAVER_SECS
		static const uint16_t screen_times[] = {0, 30, 60, 600, 1800};
		minutes_text(rows[SCREEN_OFF].value, sizeof(rows[SCREEN_OFF].value), screensaver_get_timeout_sec());
#endif
		snprintf(rows[WIFI].value, sizeof(rows[WIFI].value), wifi_link_enabled() ? "On" : "Off");
		switch (run_list(&list))
		{
		case WIFI:
			run_wifi();
			break;
		case CONTROL:
			// Closes the menu too, because using a knob again stops it
			agent_control_start();
			return true;
		case WIGGLE:
			value = run_times("Mouse wiggle", wiggle_times, COUNT(wiggle_times), mouse_wiggle_get() * 60);
			if (value >= 0)
			{
				mouse_wiggle_set(value / 60);
			}
			break;
#ifdef SCREENSAVER_SECS
		case SCREEN_OFF:
			value = run_times("Screen off", screen_times, COUNT(screen_times), screensaver_get_timeout_sec());
			if (value >= 0)
			{
				menu_set_screensaver(value);
			}
			break;
#endif
		case DEMO:
#ifdef TFT_ENABLE
			run_image_demo();
#else
			berlinDance();
#endif
			ui_invalidate();
			break;
		default:
			return false;
		}
	}
}

// ------------------ Menu ----------------------------------------------------

void menu_screen(void)
{
	static int selected = TILE_AGENTS; // where it was last time
	const uint32_t opened = esp_log_timestamp();

	if (events == NULL)
	{
		events = xQueueCreate(16, sizeof(menu_event_t));
	}
	xQueueReset(events);
	ui_invalidate();

	while (1)
	{
		ui_render(draw_home, &selected);

		const menu_event_t event = wait_event();
		if (event == MENU_HOME)
		{
			// Opening it takes holding both knobs, and the second one counts too
			if (esp_log_timestamp() - opened > 1500)
			{
				return;
			}
		}
		else if (event == MENU_SELECT)
		{
			switch (selected)
			{
			case TILE_AGENTS:
				agent_mode_set(true);
				return;
			case TILE_LAYERS:
				if (run_layers())
				{
					return;
				}
				break;
			case TILE_LIGHTS:
				run_lights();
				break;
			default:
				if (run_settings())
				{
					return;
				}
			}
		}
		else
		{
			selected = limit(selected + turns(event), 0, TILE_NUM - 1);
		}
	}
}
