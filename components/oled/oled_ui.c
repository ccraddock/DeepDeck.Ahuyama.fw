/**
 * @file oled_ui.c
 * @brief See oled_ui.h
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "keyboard_config.h"
#ifndef TFT_ENABLE
#include "oled_ui.h"
#include <string.h>

static uint8_t shown[OLED_W * OLED_H / 8]; // what the panel has
static bool valid = false;
static bool is_off = false;

void ui_invalidate(void)
{
	valid = false;
}

void ui_render(void (*draw)(const void *context), const void *context)
{
	uint8_t *buffer = u8g2_GetBufferPtr(&u8g2);

	u8g2_ClearBuffer(&u8g2);
	ui_inverse(false);
	u8g2_SetFontPosBaseline(&u8g2);
	draw(context);
	if (!valid || memcmp(buffer, shown, sizeof(shown)) != 0)
	{
		u8g2_SendBuffer(&u8g2);
		memcpy(shown, buffer, sizeof(shown));
		valid = true;
	}
	if (is_off)
	{
		u8g2_SetPowerSave(&u8g2, 0);
		is_off = false;
	}
}

void ui_off(void)
{
	if (!is_off)
	{
		u8g2_SetPowerSave(&u8g2, 1);
		is_off = true;
	}
}

void ui_inverse(bool on)
{
	u8g2_SetDrawColor(&u8g2, on ? 0 : 1);
	u8g2_SetFontMode(&u8g2, 1); // only the letters, not a box around them
}

// Measured one character at a time, because u8g2 wraps round at 256 pixels
static int width_of(const char *text, int length)
{
	int width = 0;

	for (int i = 0; i < length; i++)
	{
		width += u8g2_GetGlyphWidth(&u8g2, (uint8_t)text[i]);
	}
	return width;
}

int ui_text_width(const char *text, const uint8_t *font)
{
	u8g2_SetFont(&u8g2, font);
	return width_of(text, strlen(text));
}

static int draw_run(int x, int y, const char *text, int length)
{
	for (int i = 0; i < length; i++)
	{
		x += u8g2_DrawGlyph(&u8g2, x, y, (uint8_t)text[i]);
	}
	return x;
}

void ui_text(int x, int y, const char *text, const uint8_t *font, ui_align_t align, int max_width)
{
	int length = strlen(text);

	u8g2_SetFont(&u8g2, font);
	int width = width_of(text, length);
	const bool cut = max_width > 0 && width > max_width;

	if (cut)
	{
		const int dots = width_of("..", 2);

		while (length > 0 && width + dots > max_width)
		{
			length--;
			width = width_of(text, length);
		}
		width += dots;
	}
	if (align != UI_LEFT)
	{
		x -= align == UI_CENTER ? width / 2 : width;
	}
	x = draw_run(x, y, text, length);
	if (cut)
	{
		draw_run(x, y, "..", 2);
	}
}

int ui_paragraph(int x, int y, int width, int line_height, int lines, const char *text, const uint8_t *font, bool draw)
{
	int line = 0;

	u8g2_SetFont(&u8g2, font);
	for (; *text; line++, y += line_height)
	{
		int fits = 0, used = 0, at_space = 0;

		while (text[fits] && (used += u8g2_GetGlyphWidth(&u8g2, (uint8_t)text[fits])) <= width)
		{
			if (text[fits++] == ' ')
			{
				at_space = fits;
			}
		}
		if (draw && line == lines - 1 && text[fits])
		{
			ui_text(x, y, text, font, UI_LEFT, width); // the rest, with dots
			return lines + 1;
		}
		// Break at a space, unless that leaves most of the line empty
		if (text[fits] && text[fits] != ' ' && at_space > fits / 2)
		{
			fits = at_space;
		}
		if (fits == 0)
		{
			fits = 1; // never stand still
		}
		if (draw && line < lines)
		{
			draw_run(x, y, text, fits);
		}
		text += fits;
		while (*text == ' ')
		{
			text++;
		}
	}
	return line;
}

void ui_header(const char *title, const char *right)
{
	ui_text(0, 8, title, OLED_NORMAL, UI_LEFT, 0);
	if (right != NULL)
	{
		ui_text(OLED_W, 8, right, OLED_SMALL, UI_RIGHT, OLED_W - 4 - ui_text_width(title, OLED_NORMAL));
	}
	u8g2_DrawHLine(&u8g2, 0, 10, OLED_W);
}
#endif
