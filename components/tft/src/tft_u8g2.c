/**
 * @file tft_u8g2.c
 * @brief Lets u8g2 draw on the TFT
 *
 * The stock screens, fonts and settings menu are all written for u8g2. This
 * registers the TFT as a u8g2 display, so they work on it unchanged.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "tft_u8g2.h"
#include "tft_tasks.h"

#define TILE_SIZE 8
#define TILES_X (DISPLAY_WIDTH / TILE_SIZE)
#define TILES_Y (DISPLAY_HEIGHT / TILE_SIZE)

_Static_assert(DISPLAY_WIDTH % TILE_SIZE == 0 && DISPLAY_HEIGHT % TILE_SIZE == 0,
			   "u8g2 draws in 8x8 tiles, so both display dimensions must be multiples of 8");

// Black and white have the same bytes in either order, so no swap is needed.
#define COLOR_ON 0xFFFF
#define COLOR_OFF 0x0000

static const u8x8_display_info_t display_info = {
	.tile_width = TILES_X,
	.tile_height = TILES_Y,
	.pixel_width = DISPLAY_WIDTH,
	.pixel_height = DISPLAY_HEIGHT,
};

// Each tile is 8 bytes, one per column, with the top pixel in bit 0.
static void draw_tiles(const u8x8_tile_t *tile, uint8_t repeat)
{
	static hagl_color_t pixels[DISPLAY_WIDTH * TILE_SIZE];
	hagl_bitmap_t bitmap;
	uint16_t x = tile->x_pos;

	if (tile->cnt == 0 || tile->cnt > TILES_X || tile->y_pos >= TILES_Y)
	{
		return;
	}

	const uint16_t width = tile->cnt * TILE_SIZE;

	for (uint16_t col = 0; col < width; col++)
	{
		for (uint8_t row = 0; row < TILE_SIZE; row++)
		{
			pixels[row * width + col] = (tile->tile_ptr[col] >> row) & 1 ? COLOR_ON : COLOR_OFF;
		}
	}

	hagl_bitmap_init(&bitmap, width, TILE_SIZE, tft_display->depth, pixels);

	for (; repeat > 0 && x + tile->cnt <= TILES_X; repeat--, x += tile->cnt)
	{
		hagl_blit(tft_display, x * TILE_SIZE, tile->y_pos * TILE_SIZE, &bitmap);
	}
}

static uint8_t display_cb(u8x8_t *u8x8, uint8_t msg, uint8_t arg_int, void *arg_ptr)
{
	switch (msg)
	{
	case U8X8_MSG_DISPLAY_SETUP_MEMORY:
		u8x8_d_helper_display_setup_memory(u8x8, &display_info);
		return 1;
	case U8X8_MSG_DISPLAY_INIT: // init_tft() has already done it
		return 1;
	case U8X8_MSG_DISPLAY_SET_POWER_SAVE:
		// The backlight is not switchable, so blank the panel by clearing it.
		if (arg_int)
		{
			hagl_clear(tft_display);
		}
		return 1;
	case U8X8_MSG_DISPLAY_DRAW_TILE:
		draw_tiles((const u8x8_tile_t *)arg_ptr, arg_int);
		return 1;
	default:
		return 0;
	}
}

void tft_u8g2_setup(u8g2_t *u8g2, const u8g2_cb_t *rotation)
{
	static uint8_t buffer[TILES_X * TILES_Y * TILE_SIZE];

	u8g2_SetupDisplay(u8g2, display_cb, u8x8_cad_empty, u8x8_byte_empty, u8x8_dummy_cb);
	u8g2_SetupBuffer(u8g2, buffer, TILES_Y, u8g2_ll_hvline_vertical_top_lsb, rotation);
}
