/**
 * @file ui.h
 * @brief Smooth shapes and text for the TFT
 *
 * A screen is one function that draws everything from back to front. ui_render()
 * calls it once for each strip of the screen, so it must draw the same thing
 * every time: copy anything another task might change first.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef UI_H_
#define UI_H_

#include <stdbool.h>
#include <stdint.h>

#define UI_W 160
#define UI_H 128

// Colours are 0xRRGGBB
#define UI_BG 0x101018
#define UI_CARD 0x202030
#define UI_CARD_OFF 0x181820
#define UI_TEXT 0xEBEFF6
#define UI_DIM 0x8B95A8
#define UI_ACCENT 0xFFB02E
#define UI_ACCENT_BG 0x342C1A
#define UI_GREEN 0x2EA056
#define UI_BRIGHT_GREEN 0x34EB78
#define UI_BLUE 0x4084FF
#define UI_RED 0xFF4848

typedef struct
{
	uint16_t offset;
	uint8_t w, h;	 // w in quarter pixels
	int8_t x, y;	 // x in quarter pixels, y from the baseline
	uint8_t advance; // in quarter pixels
} ui_glyph_t;

typedef struct
{
	const uint8_t *data;
	const ui_glyph_t *glyphs;
	uint8_t first, last;
	uint8_t x_height;
} ui_font_t;

extern const ui_font_t ui_font_small, ui_font_normal, ui_font_bold, ui_font_huge;

typedef enum
{
	UI_LEFT,
	UI_CENTER,
	UI_RIGHT
} ui_align_t;

/** Draw a screen. Only strips that changed are sent to the panel. */
void ui_render(void (*draw)(const void *context), const void *context);

/** Something else has drawn on the panel, so send every strip next time. */
void ui_invalidate(void);

void ui_fill(uint32_t color);
void ui_box(float x, float y, float w, float h, float radius, uint32_t color);
/** An outline that stays inside the box */
void ui_frame(float x, float y, float w, float h, float radius, float width, uint32_t color);
void ui_line(float x0, float y0, float x1, float y1, float width, uint32_t color);
void ui_dot(float x, float y, float radius, uint32_t color);
void ui_ring(float x, float y, float radius, float width, uint32_t color);
/** Part of a ring, clockwise. Degrees, 0 is to the right and 90 is down. */
void ui_arc(float x, float y, float radius, float width, float from, float to, uint32_t color);
/** One bit for each pixel, rows padded to bytes, first pixel in the top bit */
void ui_bitmap(int x, int y, int w, int h, const unsigned char *bits, uint32_t color);
/** A row of dots ending at right, for pages that follow each other */
void ui_dots(int right, int y, int count, int current, uint32_t color);
/** A horizontal rainbow */
void ui_rainbow(int x, int y, int w, int h);

/** Text centred on y. Cut off with dots if it is wider than max_width, 0 for no limit. */
void ui_text(float x, int y, const char *text, const ui_font_t *font, uint32_t color, ui_align_t align, int max_width);
float ui_text_width(const char *text, const ui_font_t *font);
/** Text over several lines, broken at spaces where possible. The last one gets dots. */
void ui_paragraph(int x, int y, int width, int line_height, int lines, const char *text, const ui_font_t *font, uint32_t color);

/** Title bar with the Bluetooth sign */
void ui_header(const char *title, const char *right);

/** Colour between two, t from 0 to 1 */
uint32_t ui_mix(uint32_t a, uint32_t b, float t);

#endif
