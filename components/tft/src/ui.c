/**
 * @file ui.c
 * @brief See ui.h
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "keyboard_config.h"
#ifdef TFT_ENABLE // the OLED has its own, with the same names
#include "ui.h"
#include <math.h>
#include <string.h>
#include "tft_tasks.h"

#define STRIP_H 16
#define STRIPS (UI_H / STRIP_H)

_Static_assert(DISPLAY_WIDTH == UI_W && DISPLAY_HEIGHT == UI_H, "The screens are laid out for 160x128");

static uint16_t strip[STRIP_H][UI_W];
static int top; // screen row of the strip's first row
static uint32_t sent[STRIPS];

void ui_invalidate(void)
{
	memset(sent, 0, sizeof(sent));
}

void ui_render(void (*draw)(const void *context), const void *context)
{
	for (int i = 0; i < STRIPS; i++)
	{
		uint32_t hash = 2166136261u;

		top = i * STRIP_H;
		draw(context);

		for (int y = 0; y < STRIP_H; y++)
		{
			for (int x = 0; x < UI_W; x++)
			{
				hash = (hash ^ strip[y][x]) * 16777619u;
				strip[y][x] = __builtin_bswap16(strip[y][x]); // the panel takes the high byte first
			}
		}
		hash |= 1; // 0 means unknown
		if (hash != sent[i])
		{
			hagl_bitmap_t bitmap;

			hagl_bitmap_init(&bitmap, UI_W, STRIP_H, tft_display->depth, (void *)strip);
			hagl_blit(tft_display, 0, top, &bitmap);
			sent[i] = hash;
		}
	}
}

static inline uint16_t to_565(uint32_t c)
{
	return (c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x001F);
}

// alpha 0 to 32. Both halves of the colour are blended in one go.
static inline void blend(uint16_t *pixel, uint16_t color, uint32_t alpha)
{
	if (alpha >= 32)
	{
		*pixel = color;
	}
	else if (alpha > 0)
	{
		const uint32_t mask = 0x07E0F81F;
		const uint32_t under = (*pixel | (uint32_t)*pixel << 16) & mask;
		const uint32_t over = (color | (uint32_t)color << 16) & mask;
		const uint32_t mixed = (under + ((over - under) * alpha >> 5)) & mask;

		*pixel = mixed | mixed >> 16;
	}
}

// How much of a pixel is covered, from the distance of its middle to the edge
static inline void cover(uint16_t *pixel, uint16_t color, float distance)
{
	if (distance <= -0.5f)
	{
		*pixel = color;
	}
	else if (distance < 0.5f)
	{
		blend(pixel, color, (uint32_t)((0.5f - distance) * 32.0f + 0.5f));
	}
}

// The pixels of the strip a shape can touch. False if there are none.
static bool clip(float x0, float y0, float x1, float y1, int *left, int *first, int *right, int *last)
{
	*left = x0 < 1 ? 0 : (int)(x0 - 1);
	*right = x1 + 1 >= UI_W ? UI_W - 1 : (int)(x1 + 1);
	*first = y0 - 1 < top ? top : (int)(y0 - 1);
	*last = y1 + 1 >= top + STRIP_H ? top + STRIP_H - 1 : (int)(y1 + 1);
	return *left <= *right && *first <= *last;
}

uint32_t ui_mix(uint32_t a, uint32_t b, float t)
{
	uint32_t out = 0;

	for (int shift = 0; shift < 24; shift += 8)
	{
		const float from = a >> shift & 0xFF, to = b >> shift & 0xFF;
		out |= (uint32_t)(from + (to - from) * t + 0.5f) << shift;
	}
	return out;
}

void ui_fill(uint32_t color)
{
	const uint16_t c = to_565(color);

	for (int y = 0; y < STRIP_H; y++)
	{
		for (int x = 0; x < UI_W; x++)
		{
			strip[y][x] = c;
		}
	}
}

// width 0 is filled
static void box(float x, float y, float w, float h, float radius, float width, uint32_t color)
{
	const uint16_t c = to_565(color);
	const float half_w = w / 2, half_h = h / 2, middle_x = x + half_w, middle_y = y + half_h;
	int left, first, right, last;

	if (!clip(x, y, x + w, y + h, &left, &first, &right, &last))
	{
		return;
	}
	for (int py = first; py <= last; py++)
	{
		const float dy = fabsf(py + 0.5f - middle_y) - half_h + radius;

		for (int px = left; px <= right; px++)
		{
			const float dx = fabsf(px + 0.5f - middle_x) - half_w + radius;
			float d = (dx > 0 && dy > 0 ? sqrtf(dx * dx + dy * dy) : fmaxf(dx, dy)) - radius;

			if (width > 0)
			{
				d = fmaxf(d, -d - width);
			}
			cover(&strip[py - top][px], c, d);
		}
	}
}

void ui_box(float x, float y, float w, float h, float radius, uint32_t color)
{
	box(x, y, w, h, radius, 0, color);
}

void ui_frame(float x, float y, float w, float h, float radius, float width, uint32_t color)
{
	box(x, y, w, h, radius, width, color);
}

void ui_dot(float x, float y, float radius, uint32_t color)
{
	box(x - radius, y - radius, radius * 2, radius * 2, radius, 0, color);
}

void ui_ring(float x, float y, float radius, float width, uint32_t color)
{
	box(x - radius, y - radius, radius * 2, radius * 2, radius, width, color);
}

void ui_line(float x0, float y0, float x1, float y1, float width, uint32_t color)
{
	const uint16_t c = to_565(color);
	const float r = width / 2, dx = x1 - x0, dy = y1 - y0, length = dx * dx + dy * dy;
	int left, first, right, last;

	if (!clip(fminf(x0, x1) - r, fminf(y0, y1) - r, fmaxf(x0, x1) + r, fmaxf(y0, y1) + r, &left, &first, &right, &last))
	{
		return;
	}
	for (int py = first; py <= last; py++)
	{
		for (int px = left; px <= right; px++)
		{
			const float ax = px + 0.5f - x0, ay = py + 0.5f - y0;
			float t = length > 0 ? (ax * dx + ay * dy) / length : 0;

			t = t < 0 ? 0 : t > 1 ? 1 : t;
			const float ex = ax - t * dx, ey = ay - t * dy;
			cover(&strip[py - top][px], c, sqrtf(ex * ex + ey * ey) - r);
		}
	}
}

void ui_arc(float x, float y, float radius, float width, float from, float to, uint32_t color)
{
	const uint16_t c = to_565(color);
	const float to_rad = (float)M_PI / 180.0f;
	const float r = radius - width / 2, half = (to - from) / 2 * to_rad, turn = (from + to) / 2 * to_rad;
	// Turned so the arc's middle points right, which makes both ends the same
	const float tc = cosf(turn), ts = sinf(turn), end_x = r * cosf(half), end_y = r * sinf(half);
	int left, first, right, last;

	if (to <= from || !clip(x - radius, y - radius, x + radius, y + radius, &left, &first, &right, &last))
	{
		return;
	}
	for (int py = first; py <= last; py++)
	{
		for (int px = left; px <= right; px++)
		{
			const float ax = px + 0.5f - x, ay = py + 0.5f - y;
			const float d = sqrtf(ax * ax + ay * ay);

			if (fabsf(d - r) > width / 2 + 1)
			{
				continue;
			}
			const float bx = ax * tc + ay * ts, by = fabsf(ay * tc - ax * ts);
			const bool inside = atan2f(by, bx) <= half;
			const float ex = bx - end_x, ey = by - end_y;

			cover(&strip[py - top][px], c, (inside ? fabsf(d - r) : sqrtf(ex * ex + ey * ey)) - width / 2);
		}
	}
}

void ui_bitmap(int x, int y, int w, int h, const unsigned char *bits, uint32_t color)
{
	const uint16_t c = to_565(color);
	const int stride = (w + 7) / 8;

	for (int py = y < top ? top : y; py < y + h && py < top + STRIP_H; py++)
	{
		for (int px = 0; px < w; px++)
		{
			if (bits[(py - y) * stride + px / 8] & (0x80 >> (px & 7)))
			{
				strip[py - top][x + px] = c;
			}
		}
	}
}

void ui_dots(int right, int y, int count, int current, uint32_t color)
{
	for (int i = 0; i < count; i++)
	{
		ui_dot(right - 2.5f - (count - 1 - i) * 8, y, i == current ? 2.6f : 1.8f, i == current ? color : 0x404658);
	}
}

void ui_rainbow(int x, int y, int w, int h)
{
	for (int px = 0; px < w; px++)
	{
		const float hue = px * 6.0f / w;
		const float part[3] = {fabsf(hue - 3) - 1, 2 - fabsf(hue - 2), 2 - fabsf(hue - 4)};
		uint32_t color = 0;

		for (int i = 0; i < 3; i++)
		{
			const float v = part[i] < 0 ? 0 : part[i] > 1 ? 1 : part[i];
			color = color << 8 | (uint32_t)(40 + 215 * v);
		}
		for (int py = y < top ? top : y; py < y + h && py < top + STRIP_H; py++)
		{
			strip[py - top][x + px] = to_565(color);
		}
	}
}

static const ui_glyph_t *glyph_of(const ui_font_t *font, char c)
{
	const uint8_t code = (uint8_t)c;

	if (code < font->first || code > font->last)
	{
		return &font->glyphs[font->first == ' ' ? '?' - ' ' : 0];
	}
	return &font->glyphs[code - font->first];
}

static int width_of(const char *text, int length, const ui_font_t *font)
{
	int width = 0;

	for (int i = 0; i < length; i++)
	{
		width += glyph_of(font, text[i])->advance;
	}
	return width;
}

float ui_text_width(const char *text, const ui_font_t *font)
{
	return width_of(text, strlen(text), font) / 4.0f;
}

// pen is in quarter pixels
static void draw_glyph(const ui_font_t *font, const ui_glyph_t *g, int pen, int baseline, uint16_t color)
{
	const int start = pen + g->x;
	const uint8_t *data = font->data + g->offset;

	for (int row = 0; row < g->h; row++)
	{
		const int y = baseline + g->y + row - top;

		if (y < 0 || y >= STRIP_H)
		{
			continue;
		}
		for (int px = start >> 2; px * 4 < start + g->w; px++)
		{
			uint32_t sum = 0; // of four values up to 15

			for (int q = 0; q < 4; q++)
			{
				const int column = px * 4 + q - start;

				if (column >= 0 && column < g->w)
				{
					const int at = row * g->w + column;
					sum += at & 1 ? data[at >> 1] & 15 : data[at >> 1] >> 4;
				}
			}
			if (px >= 0 && px < UI_W)
			{
				blend(&strip[y][px], color, (sum * 32 + 30) / 60);
			}
		}
	}
}

static void draw_run(int pen, int baseline, const char *text, int length, const ui_font_t *font, uint16_t color)
{
	for (int i = 0; i < length; i++)
	{
		const ui_glyph_t *g = glyph_of(font, text[i]);

		draw_glyph(font, g, pen, baseline, color);
		pen += g->advance;
	}
}

void ui_text(float x, int y, const char *text, const ui_font_t *font, uint32_t color, ui_align_t align, int max_width)
{
	int length = strlen(text);
	int width = width_of(text, length, font);
	const int dots = width_of("..", 2, font);
	const bool cut = max_width > 0 && width > max_width * 4;
	int pen = (int)(x * 4);

	if (cut)
	{
		while (length > 0 && width + dots > max_width * 4)
		{
			width -= glyph_of(font, text[--length])->advance;
		}
		width += dots;
	}
	if (align != UI_LEFT)
	{
		pen -= align == UI_CENTER ? width / 2 : width;
	}
	const int baseline = y + (font->x_height + 2) / 2;

	draw_run(pen, baseline, text, length, font, to_565(color));
	if (cut)
	{
		draw_run(pen + width - dots, baseline, "..", 2, font, to_565(color));
	}
}

void ui_paragraph(int x, int y, int width, int line_height, int lines, const char *text, const ui_font_t *font, uint32_t color)
{
	for (int line = 0; line < lines && *text; line++, y += line_height)
	{
		int fits = 0, used = 0, at_space = 0;

		if (line == lines - 1)
		{
			ui_text(x, y, text, font, color, UI_LEFT, width);
			return;
		}
		while (text[fits] && used + glyph_of(font, text[fits])->advance <= width * 4)
		{
			used += glyph_of(font, text[fits])->advance;
			if (text[fits++] == ' ')
			{
				at_space = fits;
			}
		}
		// Break at a space, unless that leaves most of the line empty
		if (text[fits] && text[fits] != ' ' && at_space > fits / 2)
		{
			fits = at_space;
		}
		draw_run(x * 4, y + (font->x_height + 2) / 2, text, fits, font, to_565(color));
		text += fits;
		while (*text == ' ')
		{
			text++;
		}
	}
}

void ui_header(const char *title, const char *right)
{
	static const uint8_t sign[][2] = {{145, 5}, {151, 12}, {148, 15}, {148, 2}, {151, 5}, {145, 12}};

	ui_text(7, 9, title, &ui_font_bold, UI_TEXT, UI_LEFT, 0);
	if (right != NULL)
	{
		ui_text(138, 9, right, &ui_font_small, UI_DIM, UI_RIGHT, 126 - (int)ui_text_width(title, &ui_font_bold));
	}
	for (int i = 0; i < 5; i++)
	{
		ui_line(sign[i][0], sign[i][1], sign[i + 1][0], sign[i + 1][1], 1.2f, UI_BLUE);
	}
}
#endif
