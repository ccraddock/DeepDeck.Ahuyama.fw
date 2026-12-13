/**
 * @file oled_ui.h
 * @brief Text and screens for the OLED
 *
 * The same way of working as ui.h has for the TFT: a screen is one function
 * that draws everything, and ui_render() shows it. Only call these from
 * oled_task, u8g2 is not thread safe.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef OLED_UI_H_
#define OLED_UI_H_

#include <stdbool.h>
#include "u8g2.h"
#include "oled_tasks.h"

#define OLED_W 128
#define OLED_H 64

#define OLED_TINY u8g2_font_4x6_tf
#define OLED_SMALL u8g2_font_5x7_tf
#define OLED_NORMAL u8g2_font_6x10_tf
#define OLED_LARGE u8g2_font_courB12_tf
#define OLED_HUGE u8g2_font_courB18_tf

typedef enum
{
	UI_LEFT,
	UI_CENTER,
	UI_RIGHT
} ui_align_t;

/** Draw a screen. It is only sent if it changed. Switches the panel on. */
void ui_render(void (*draw)(const void *context), const void *context);

/** Something else has drawn on the panel, so send the next screen anyway */
void ui_invalidate(void);

/** Switch the panel off, until the next ui_render() */
void ui_off(void);

/** Text with its baseline at y. Cut off with dots if it is wider than max_width, 0 for no limit */
void ui_text(int x, int y, const char *text, const uint8_t *font, ui_align_t align, int max_width);
int ui_text_width(const char *text, const uint8_t *font);

/**
 * Text over several lines, broken at spaces where possible. The last one gets dots.
 * @param lines at most this many @param draw false only counts
 * @return lines the whole text needs, so more than lines if it did not fit
 */
int ui_paragraph(int x, int y, int width, int line_height, int lines, const char *text, const uint8_t *font, bool draw);

/** Title with a line below it, 11 pixels in all */
void ui_header(const char *title, const char *right);

/** Draw black on white from here on, or the other way round again */
void ui_inverse(bool on);

#endif
