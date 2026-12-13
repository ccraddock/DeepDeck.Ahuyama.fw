/**
 * @file screens_tft.c
 * @brief The screens in screens.h, for the TFT
 */
#include "keyboard_config.h"
#ifdef TFT_ENABLE
#include "screens.h"
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "agent_mode.h"
#include "nvs_keymaps.h"
#include "ui.h"

// In oled_tasks.c, 128x32
extern const unsigned char bitmap_deepdeck[];
extern const unsigned char bitmap_ahuyama[];

// ------------------ Start-up ------------------------------------------------

typedef struct
{
	const unsigned char *picture;
	uint32_t color;
	float shown; // 0 to 1
} splash_t;

static void draw_splash(const void *context)
{
	const splash_t *s = context;

	ui_fill(UI_BG);
	ui_bitmap(16, 44, 128, 32, s->picture, ui_mix(UI_BG, s->color, s->shown));
	ui_box(80 - 40 * s->shown, 92, 80 * s->shown, 3, 1.5f, ui_mix(UI_BG, UI_ACCENT, s->shown));
}

void screen_splash(void)
{
	splash_t s = {bitmap_deepdeck, UI_TEXT, 0};

	ui_invalidate();
	for (int i = 1; i <= 8; i++)
	{
		s.shown = i / 8.0f;
		ui_render(draw_splash, &s);
		vTaskDelay(pdMS_TO_TICKS(20));
	}
	vTaskDelay(pdMS_TO_TICKS(700));
	s.picture = bitmap_ahuyama;
	s.color = UI_ACCENT;
	ui_render(draw_splash, &s);
}

// ------------------ Layer ---------------------------------------------------

static uint32_t rgb(const dd_key_color_t *c)
{
	return (uint32_t)c->r << 16 | c->g << 8 | c->b;
}

// Layer colours are chosen for the lights, and many are too dark for a screen
static uint32_t bright(uint32_t color)
{
	const uint32_t r = color >> 16, g = color >> 8 & 0xFF, b = color & 0xFF;
	const uint32_t most = r > g ? (r > b ? r : b) : (g > b ? g : b);

	if (most == 0)
	{
		return UI_BLUE;
	}
	// A little white, so that pure blue can be seen
	return ui_mix((r * 255 / most) << 16 | (g * 255 / most) << 8 | (b * 255 / most), 0xFFFFFF, 0.15f);
}

typedef struct
{
	uint8_t layer;
	bool needs_user;
} layer_view_t;

static void draw_layer(const void *context)
{
	const layer_view_t *view = context;
	const uint8_t current = view->layer;
	const dd_layer *layer = &key_layouts[current];
	const uint32_t color = bright(rgb(&layer->layer_color));
	int count = 1, position = 0;

	for (int i = 0; i < layers_num; i++)
	{
		if (key_layouts[i].active)
		{
			position += i < current;
			count++; // one more than the layers, for the agents
		}
	}

	ui_fill(UI_BG);
	ui_header(layer->name, NULL);
	ui_dots(136, 9, count, position, color);
	if (view->needs_user)
	{
		ui_dot(133.5f, 9, 3.4f, UI_RED); // the last dot is the agents
	}

	for (int row = 0; row < MATRIX_ROWS; row++)
	{
		for (int col = 0; col < MATRIX_COLS; col++)
		{
			const int x = 5 + col * 38, y = 20 + row * 27;
			const uint32_t own = rgb(&layer->key_map_colors[row][col]);
			char name[sizeof(layer->key_map_names[0][0]) + 1];

			if (layer->key_map[row][col] == 0)
			{
				ui_box(x, y, 36, 24, 5, UI_CARD_OFF);
				continue;
			}
			// The saved names are not always terminated
			memcpy(name, layer->key_map_names[row][col], sizeof(name) - 1);
			name[sizeof(name) - 1] = '\0';
			ui_box(x, y, 36, 24, 5, ui_mix(UI_CARD, own ? bright(own) : color, 0.22f));
			ui_text(x + 18, y + 12, name, strlen(name) <= 2 ? &ui_font_bold : &ui_font_small, UI_TEXT, UI_CENTER, 34);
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

// ------------------ Waiting, sleeping, blank --------------------------------

static void draw_waiting(const void *context)
{
	static const int8_t sign[][2] = {{-9, -8}, {9, 8}, {0, 17}, {0, -17}, {9, -8}, {-9, 8}};
	const float t = *(const float *)context; // 0 to 1 and round again

	ui_fill(UI_BG);
	for (int i = 0; i < 2; i++)
	{
		const float wave = t + i * 0.5f - (t + i * 0.5f >= 1);
		ui_ring(80, 46, 22 + wave * 16, 1.6f, ui_mix(UI_BLUE, UI_BG, 0.35f + 0.65f * wave));
	}
	ui_dot(80, 46, 22, 0x1C2C58);
	for (int i = 0; i < 5; i++)
	{
		ui_line(80 + sign[i][0] * 0.8f, 46 + sign[i][1] * 0.8f, 80 + sign[i + 1][0] * 0.8f, 46 + sign[i + 1][1] * 0.8f, 2.4f, 0x8CB4FF);
	}
	ui_text(80, 98, "Waiting for a computer", &ui_font_bold, UI_TEXT, UI_CENTER, 0);
	ui_text(80, 114, "Bluetooth name: " GATTS_TAG, &ui_font_small, UI_DIM, UI_CENTER, 0);
}

void screen_waiting(void)
{
	const float t = (esp_log_timestamp() % 2400) / 2400.0f;

	ui_render(draw_waiting, &t);
}

static void draw_sleep(const void *context)
{
	ui_fill(UI_BG);
	ui_dot(80, 50, 18, UI_ACCENT);
	ui_dot(88, 44, 15, UI_BG); // leaves a moon
	ui_text(80, 92, "Going to sleep", &ui_font_bold, UI_TEXT, UI_CENTER, 0);
	ui_text(80, 108, "Press a key to wake me", &ui_font_small, UI_DIM, UI_CENTER, 0);
}

void screen_sleep(void)
{
	ui_invalidate();
	ui_render(draw_sleep, NULL);
}

static void draw_blank(const void *context)
{
	ui_fill(0);
}

void screen_blank(void)
{
	ui_render(draw_blank, NULL);
}
#endif
