/**
 * @file screens.h
 * @brief The screens outside the menu and agent mode, for either display
 */
#ifndef SCREENS_H_
#define SCREENS_H_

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

/** Nothing at all. The OLED is switched off, the backlight of the TFT cannot be. */
void screen_blank(void);

#endif
