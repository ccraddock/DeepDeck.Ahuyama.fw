/**
 * @file agent_mode.h
 * @brief Coding agents on the keys, agent control of keyboard and mouse, and
 *        the mouse wiggle
 *
 * The companion program in host/ sends the state of each agent over
 * components/ble/agent_link. In agent mode every key is one agent: the light
 * shows its state, and pressing it asks the computer to bring it up. The key in
 * the top right corner stays the layer key.
 */
#ifndef AGENT_MODE_H_
#define AGENT_MODE_H_

#include <stdbool.h>
#include <stdint.h>
#include "rotary_encoder.h"

#define AGENT_SLOTS 16
#define AGENT_NAME_LEN 21

typedef enum
{
	AGENT_NONE = 0,
	AGENT_IDLE,
	AGENT_BUSY,
	AGENT_DONE,	 // finished, not looked at yet
	AGENT_NEEDS, // waiting for the user
	AGENT_STATE_NUM
} agent_state_t;

/** Start the link and the task. Call after halBLEInit() and init_oled(). */
void agent_mode_init(void);

/** Scan the keys and report presses, instead of typing. For agent mode. */
void agent_mode_scan_keys(void);

/**
 * Offer a knob event to agent mode. @param knob 0 is the left one
 * @return false if the layer should have it
 */
bool agent_mode_knob(uint8_t knob, encoder_state_t event);

/**
 * The agents are one more layer, after the last one, that only exists while
 * this is on. It is not in key_layouts, because nothing about it is stored.
 */
void agent_mode_set(bool on);
bool agent_mode_on(void);

/** Is any agent waiting for the user? */
bool agent_mode_needs_user(void);

/**
 * A message from a paired computer over Wi-Fi, see wifi_link.h. It can type and
 * use the mouse while agent control is on and no agent is waiting for an
 * answer, and nothing else.
 */
void agent_mode_remote(const uint8_t *data, uint16_t length);
/** Tell a computer that just connected whether agent control is on */
void agent_mode_remote_hello(void);

/** Draw the agent screen if anything on it has changed. @param force always,
 * after something else was on the screen */
void agent_mode_draw(bool force);

/** A real key or knob was used: stop agent control, restart the idle time. */
void agent_mode_user_input(void);

/**
 * Let the computer type and use the mouse through the DeepDeck for a few
 * minutes. Only ever called from the menu: there is no message that does this,
 * so an agent cannot switch it on by itself.
 */
void agent_control_start(void);
bool agent_control_active(void);
/** The countdown, drawn once a second. @param force the screen has to be redrawn */
void agent_control_draw(bool force);

/** Minutes without activity before the mouse is wiggled, 0 is off. Stored. */
void mouse_wiggle_set(uint8_t minutes);
uint8_t mouse_wiggle_get(void);

#endif
