/**
 * @file screens_tft.h
 * @brief The colour screens outside the menu and agent mode
 */
#ifndef SCREENS_TFT_H_
#define SCREENS_TFT_H_

#include <stdbool.h>
#include <stdint.h>

/** The start-up pictures. Takes about a second. */
void screen_splash(void);

/** The current layer with the names of its keys */
void screen_layer(void);

/** No computer connected. Call it often, it moves. */
void screen_waiting(void);

/** Shown just before deep sleep */
void screen_sleep(void);

/** Nothing at all. The backlight cannot be switched off. */
void screen_blank(void);

#endif
