/**
 * @file tft_demo.c
 * @brief Full screen images for the image demo in the settings menu
 *
 * The files in images/ are raw 160x128 RGB565 pixels, high byte first, which is
 * what the panel takes, so they go from flash to the screen unconverted.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "tft_demo.h"
#include "tft_tasks.h"
#include "esp_timer.h"

_Static_assert(DISPLAY_WIDTH == 160 && DISPLAY_HEIGHT == 128,
			   "The demo images are made for a 160x128 screen");

extern const uint8_t sunset[] asm("_binary_sunset_rgb565_start");
extern const uint8_t swirl[] asm("_binary_swirl_rgb565_start");
extern const uint8_t testcard[] asm("_binary_testcard_rgb565_start");
extern const unsigned char tft_bitmap_parrot[];

uint32_t tft_demo_draw(uint32_t index)
{
	static const uint8_t *const images[] = {sunset, swirl, tft_bitmap_parrot, testcard};
	hagl_bitmap_t bitmap;

	// hagl only reads from the buffer, it just does not say so
	hagl_bitmap_init(&bitmap, DISPLAY_WIDTH, DISPLAY_HEIGHT, tft_display->depth,
					 (void *)images[index % (sizeof(images) / sizeof(images[0]))]);

	const int64_t start = esp_timer_get_time();
	hagl_blit(tft_display, 0, 0, &bitmap);
	return (uint32_t)(esp_timer_get_time() - start);
}
