/**
 * @file agent_mode.c
 * @brief See agent_mode.h
 */
#include "agent_mode.h"
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs.h"

#include "agent_link.h"
#include "hal_ble.h"
#include "keypress_handles.h"
#include "nvs_keymaps.h"
#include "keyboard_config.h"
#include "matrix.h"
#include "menu.h"
#include "oled_tasks.h"
#include "rgb_led.h"
#include "wifi_link.h"
#ifdef TFT_ENABLE
#include "ui.h"
#else
#include "oled_ui.h"
#endif

static const char *TAG = "agent";

// Messages from the computer. Byte 0 is the type.
#define MSG_AGENT 0x01	   // slot, state, name
#define MSG_DETAIL 0x02	   // slot, question id, kind, title, 0, text
#define MSG_CLEAR 0x03	   // remove every agent
#define MSG_WIFI 0x09	   // network name, 0, password
#define MSG_HEARTBEAT 0x04 // whole minutes the computer has been idle
#define MSG_PROMPT 0x06	   // index, text
#define MSG_GO 0x07		   // sequence: the window is ready for the action asked for
#define MSG_NOTE 0x08	   // text, instead of MSG_GO if it is not
#define MSG_MOUSE 0x12	   // sequence, buttons, then (x, y, wheel) steps
#define MSG_KEYS 0x13	   // sequence, then (modifiers, key) pairs
// Messages to the computer
#define MSG_SELECT 0x81	 // slot
#define MSG_CONTROL 0x82 // is agent control on, seconds left (2 bytes)
#define MSG_ACTION 0x83	 // sequence, slot, action, question id
#define MSG_ACK 0x84	 // sequence, 1 if it was done
// 0x85 is MSG_OUTPUT, from target_serial.h, sent by wifi_link.c

#define HEARTBEAT_TIMEOUT_MS 15000
#define CONTROL_TIME_MS (5 * 60 * 1000)
#define BUTTON_HOLD_MAX_MS 3000
#define KEY_STEP_MS 12
#define ACTION_WAIT_MS 4000
#define NOTE_MS 4000
#define DICTATE_MAX_MS 120000

#define TITLE_LEN 25
#define TEXT_LEN 121
#define PROMPTS 3
#define LAYER_SLOT (MATRIX_COLS - 1) // the layer key, never an agent
#define PROMPT_LEN 81

typedef struct
{
	bool remote; // came over Wi-Fi
	uint8_t length;
	uint8_t data[AGENT_LINK_MAX_MSG];
} message_t;

typedef struct
{
	uint8_t state;
	char name[AGENT_NAME_LEN];
	// What it is asking, while it needs the user
	uint8_t question; // changes with every question
	uint8_t kind;
	char title[TITLE_LEN];
	char text[TEXT_LEN];
} agent_t;

typedef enum
{
	ASK_NOTHING,
	ASK_PERMISSION, // yes or no
	ASK_OTHER,		// has to be read and answered in the window
	ASK_NUM
} ask_t;

// Things a key can do to an agent. The numbers are part of the protocol.
typedef enum
{
	DO_NOTHING,
	DO_APPROVE,
	DO_ENTER,
	DO_REJECT,
	DO_STOP,
	DO_DICTATE,
	DO_PROMPT,
	// These stay on the DeepDeck
	DO_SHOW_PROMPTS,
	DO_BACK
} action_t;

typedef enum
{
	VIEW_ALL,
	VIEW_ONE,
	VIEW_PROMPTS
} view_t;

/* An action waits here until the computer says the agent's window is in front.
 * Only a key press puts one here, so the computer cannot make one up. */
typedef struct
{
	action_t action;
	uint8_t sequence;
	uint8_t prompt;
	uint32_t since;
} pending_t;

static QueueHandle_t messages;
static agent_t agents[AGENT_SLOTS];
static volatile int8_t selected = -1;
static volatile view_t view = VIEW_ALL;
static volatile bool is_on = false;
static volatile bool ignore_held = false; // keys that were down before it was on
static char prompts[PROMPTS][PROMPT_LEN];
static volatile pending_t pending;
static char note[40];
static volatile uint32_t note_since;
static volatile bool dictate_held = false;
static bool space_down = false;
static uint32_t space_since;
static volatile bool changed = true;

static volatile bool control_on = false;
static uint32_t control_started;
static bool buttons_down = false;
static uint32_t last_mouse;

static volatile uint32_t last_input;
static uint32_t last_wiggle;
static uint32_t last_heartbeat;
static uint8_t host_idle_min = 0;
static bool host_alive = false;
static uint8_t wiggle_min = 0;

static uint32_t now_ms(void)
{
	return esp_log_timestamp();
}

// ------------------ Reports to the computer ---------------------------------

static void send_keys(uint8_t modifiers, uint8_t key)
{
	uint8_t report[REPORT_LEN] = {0};

	report[0] = modifiers;
	report[MOD_LED_BYTES] = key;
	xQueueSend(keyboard_q, report, pdMS_TO_TICKS(100));
}

static void send_mouse(uint8_t buttons, int8_t x, int8_t y, int8_t wheel)
{
	uint8_t report[HID_MOUSE_IN_RPT_LEN] = {buttons, (uint8_t)x, (uint8_t)y, (uint8_t)wheel};

	xQueueSend(mouse_q, report, pdMS_TO_TICKS(100));
	buttons_down = buttons != 0;
	last_mouse = now_ms();
}

// ------------------ Agent control -------------------------------------------

static void control_report(void)
{
	uint32_t left = 0;

	if (control_on)
	{
		const uint32_t used = now_ms() - control_started;
		left = used < CONTROL_TIME_MS ? (CONTROL_TIME_MS - used) / 1000 : 0;
	}
	const uint8_t message[] = {MSG_CONTROL, control_on, left & 0xFF, left >> 8};

	agent_link_send(message, sizeof(message));
	wifi_link_send(message, sizeof(message));
	rgb_notification_alert = control_on;
	changed = true;
}

void agent_control_start(void)
{
	control_started = now_ms();
	control_on = true;
	ESP_LOGW(TAG, "agent control on");
	control_report();
}

static void control_stop(const char *why)
{
	if (control_on)
	{
		control_on = false;
		ESP_LOGW(TAG, "agent control off: %s", why);
		control_report();
	}
}

bool agent_control_active(void)
{
	return control_on;
}

void agent_mode_user_input(void)
{
	last_input = now_ms();
	control_stop("key or knob used");
}

// Every step checks control_on again, so a key press stops it half way through.
static bool do_input(const message_t *m)
{
	if (m->data[0] == MSG_KEYS)
	{
		for (uint8_t i = 2; i + 1 < m->length && control_on; i += 2)
		{
			send_keys(m->data[i], m->data[i + 1]);
			vTaskDelay(pdMS_TO_TICKS(KEY_STEP_MS));
			send_keys(0, 0);
			vTaskDelay(pdMS_TO_TICKS(KEY_STEP_MS));
		}
	}
	else if (control_on && m->length >= 3)
	{
		send_mouse(m->data[2], 0, 0, 0);
		for (uint8_t i = 3; i + 2 < m->length && control_on; i += 3)
		{
			send_mouse(m->data[2], (int8_t)m->data[i], (int8_t)m->data[i + 1], (int8_t)m->data[i + 2]);
			vTaskDelay(pdMS_TO_TICKS(KEY_STEP_MS));
		}
	}
	return control_on;
}

// ------------------ Actions -------------------------------------------------

static void set_note(const char *text, size_t length)
{
	if (length > sizeof(note) - 1)
	{
		length = sizeof(note) - 1;
	}
	memcpy(note, text, length);
	note[length] = '\0';
	note_since = now_ms();
	changed = true;
}

// What the six keys of the single agent screen do at the moment
static void get_actions(const agent_t *agent, action_t actions[6])
{
	const bool needs = agent->state == AGENT_NEEDS;
	const bool permission = needs && agent->kind == ASK_PERMISSION;

	actions[0] = permission ? DO_APPROVE : DO_ENTER;
	actions[1] = permission ? DO_REJECT : DO_NOTHING;
	actions[2] = agent->state == AGENT_BUSY ? DO_STOP : DO_NOTHING;
	actions[3] = needs ? DO_NOTHING : DO_DICTATE;
	actions[4] = needs || prompts[0][0] == '\0' ? DO_NOTHING : DO_SHOW_PROMPTS;
	actions[5] = DO_BACK;
}

// Ask the computer to bring up the window. It answers with MSG_GO or MSG_NOTE.
static void request(action_t action, uint8_t prompt)
{
	const int8_t slot = selected;

	if (slot < 0)
	{
		return;
	}
	pending.action = DO_NOTHING;
	pending.sequence++;
	pending.prompt = prompt;
	pending.since = now_ms();
	pending.action = action;

	const uint8_t message[] = {MSG_ACTION, pending.sequence, slot, action, agents[slot].question};
	if (agent_link_ready())
	{
		agent_link_send(message, sizeof(message));
	}
	else
	{
		pending.action = DO_NOTHING;
		set_note("No link to the computer", 23);
	}
}

// US layout. @return false if there is no key for it
static bool key_for(char c, uint8_t *modifiers, uint8_t *key)
{
	static const char plain[] = "1234567890\n\x1b\b\t -=[]\\\x01;'`,./";
	static const char shifted[] = "!@#$%^&*()\x01\x01\x01\x01\x01_+{}|\x01:\"~<>?";
	const char *at;

	*modifiers = 0;
	if (c >= 'a' && c <= 'z')
	{
		*key = 4 + c - 'a';
	}
	else if (c >= 'A' && c <= 'Z')
	{
		*modifiers = 2;
		*key = 4 + c - 'A';
	}
	else if (c >= ' ' && (at = strchr(plain, c)) != NULL)
	{
		*key = 0x1E + (at - plain);
	}
	else if (c >= ' ' && (at = strchr(shifted, c)) != NULL)
	{
		*modifiers = 2;
		*key = 0x1E + (at - shifted);
	}
	else
	{
		return false;
	}
	return true;
}

static void tap(uint8_t modifiers, uint8_t key)
{
	send_keys(modifiers, key);
	vTaskDelay(pdMS_TO_TICKS(KEY_STEP_MS));
	send_keys(0, 0);
	vTaskDelay(pdMS_TO_TICKS(KEY_STEP_MS));
}

static void do_action(action_t action, uint8_t prompt)
{
	uint8_t modifiers, key;

	switch (action)
	{
	case DO_APPROVE: // the first choice is "Yes"
	case DO_ENTER:
		tap(0, 0x28);
		break;
	case DO_REJECT:
	case DO_STOP:
		tap(0, 0x29); // Esc
		break;
	case DO_DICTATE:
		send_keys(0, 0x2C); // the space bar, until the key is let go
		space_down = true;
		space_since = now_ms();
		break;
	case DO_PROMPT: // typed but not sent, that takes another press
		for (const char *c = prompts[prompt]; *c; c++)
		{
			if (key_for(*c, &modifiers, &key))
			{
				tap(modifiers, key);
			}
		}
		break;
	default:
		break;
	}
	ESP_LOGI(TAG, "action %d done", action);
}

// ------------------ Messages ------------------------------------------------

static void on_receive(const uint8_t *data, uint16_t length)
{
	message_t m;

	if (length == 0 || length > sizeof(m.data))
	{
		return;
	}
	m.length = length;
	memcpy(m.data, data, length);
	m.remote = false;
	// The computer waits for each reply, so the queue only fills if it misbehaves
	xQueueSend(messages, &m, 0);
}

void agent_mode_remote(const uint8_t *data, uint16_t length)
{
	message_t m;

	if (length < 2 || length > sizeof(m.data) || (data[0] != MSG_KEYS && data[0] != MSG_MOUSE))
	{
		return;
	}
	m.length = length;
	memcpy(m.data, data, length);
	m.remote = true;
	xQueueSend(messages, &m, 0);
}

void agent_mode_remote_hello(void)
{
	control_report();
}

static void forget_agents(void)
{
	memset(agents, 0, sizeof(agents));
	selected = -1;
	view = VIEW_ALL;
	pending.action = DO_NOTHING;
	changed = true;
}

static void handle(const message_t *m)
{
	switch (m->data[0])
	{
	case MSG_AGENT:
		if (m->length >= 3 && m->data[1] < AGENT_SLOTS && m->data[1] != LAYER_SLOT && m->data[2] < AGENT_STATE_NUM)
		{
			agent_t *agent = &agents[m->data[1]];
			size_t n = m->length - 3;

			if (n > AGENT_NAME_LEN - 1)
			{
				n = AGENT_NAME_LEN - 1;
			}
			memcpy(agent->name, &m->data[3], n);
			agent->name[n] = '\0';
			agent->state = m->data[2];
			if (agent->state == AGENT_NONE && selected == m->data[1])
			{
				selected = -1;
				view = VIEW_ALL;
			}
			changed = true;
		}
		break;

	case MSG_DETAIL:
		if (m->length >= 5 && m->data[1] < AGENT_SLOTS && m->data[3] < ASK_NUM)
		{
			agent_t *agent = &agents[m->data[1]];
			const char *title = (const char *)&m->data[4];
			const size_t room = m->length - 4;
			const size_t title_length = strnlen(title, room);

			agent->question = m->data[2];
			agent->kind = m->data[3];
			snprintf(agent->title, sizeof(agent->title), "%.*s", (int)title_length, title);
			snprintf(agent->text, sizeof(agent->text), "%.*s",
					 title_length < room ? (int)(room - title_length - 1) : 0, title + title_length + 1);
			changed = true;
		}
		break;

	case MSG_PROMPT:
		if (m->length >= 2 && m->data[1] < PROMPTS)
		{
			snprintf(prompts[m->data[1]], PROMPT_LEN, "%.*s", m->length - 2, (const char *)&m->data[2]);
			changed = true;
		}
		break;

	case MSG_WIFI:
	{
		char text[100];
		const size_t size = m->length - 1;

		if (size < sizeof(text))
		{
			memcpy(text, &m->data[1], size);
			text[size] = '\0';
			const size_t name = strlen(text);
			const bool ok = name < size && wifi_link_set_network(text, text + name + 1);
			ESP_LOGI(TAG, "wifi network %s", ok ? "saved" : "not saved");
			memset(text, 0, sizeof(text));
		}
		break;
	}

	case MSG_GO:
		if (m->length >= 2 && pending.action != DO_NOTHING && m->data[1] == pending.sequence &&
			now_ms() - pending.since < ACTION_WAIT_MS)
		{
			const action_t action = pending.action;

			pending.action = DO_NOTHING; // once only
			do_action(action, pending.prompt);
		}
		break;

	case MSG_NOTE:
		pending.action = DO_NOTHING;
		set_note((const char *)&m->data[1], m->length - 1);
		break;

	case MSG_CLEAR:
		forget_agents();
		break;

	case MSG_HEARTBEAT:
		if (!host_alive)
		{
			control_report(); // it has just started, so tell it where things are
		}
		host_alive = true;
		last_heartbeat = now_ms();
		host_idle_min = m->length > 1 ? m->data[1] : 0;
		break;

	case MSG_KEYS:
	case MSG_MOUSE:
		if (m->length >= 2)
		{
			// The program on this computer checks this itself, with a message
			const bool allowed = !m->remote || (!agent_mode_needs_user() && halBLEIsConnected() != 0);
			const uint8_t done = allowed && do_input(m);
			const uint8_t reply[] = {MSG_ACK, m->data[1], done};

			if (m->remote)
			{
				wifi_link_send(reply, sizeof(reply));
			}
			else
			{
				agent_link_send(reply, sizeof(reply));
			}
		}
		break;

	default:
		break;
	}
}

/* Move the mouse one pixel and back when nothing has happened for a while, so
 * the computer stays awake. If the companion program is running it knows about
 * the computer's other keyboards and mice too, and both have to be idle. */
static void wiggle_check(uint32_t now)
{
	const uint32_t wait = wiggle_min * 60000u;

	if (wiggle_min == 0 || halBLEIsConnected() == 0 || control_on ||
		now - last_input < wait || now - last_wiggle < wait ||
		(host_alive && host_idle_min < wiggle_min))
	{
		return;
	}
	last_wiggle = now;
	ESP_LOGI(TAG, "mouse wiggle");
	send_mouse(0, 1, 0, 0);
	vTaskDelay(pdMS_TO_TICKS(50));
	send_mouse(0, -1, 0, 0);
}

static void agent_task(void *pvParameters)
{
	static message_t m; // too big for the stack

	while (1)
	{
		if (xQueueReceive(messages, &m, pdMS_TO_TICKS(space_down ? 20 : 200)))
		{
			handle(&m);
		}

		const uint32_t now = now_ms();

		if (control_on && now - control_started >= CONTROL_TIME_MS)
		{
			control_stop("time is up");
		}
		if (space_down && (!dictate_held || now - space_since > DICTATE_MAX_MS))
		{
			send_keys(0, 0);
			space_down = false;
		}
		if (buttons_down && (!control_on || now - last_mouse > BUTTON_HOLD_MAX_MS))
		{
			send_mouse(0, 0, 0, 0); // never leave a button held
		}
		if (host_alive && (!agent_link_ready() || now - last_heartbeat > HEARTBEAT_TIMEOUT_MS))
		{
			// Old states are worse than none
			host_alive = false;
			forget_agents();
			control_stop("companion program gone");
		}
		wiggle_check(now);
	}
}

// ------------------ Keys, lights and screen ---------------------------------

static void pick_prompt(uint8_t index)
{
	if (index < PROMPTS && prompts[index][0] != '\0')
	{
		request(DO_PROMPT, index);
	}
	if (index >= PROMPTS || prompts[index][0] != '\0')
	{
		view = VIEW_ONE;
		changed = true;
	}
}

static void key_pressed(uint8_t row, uint8_t col)
{
	const uint8_t slot = row * MATRIX_COLS + col;

	if (slot == LAYER_SLOT)
	{
		layer_adjust(LAYER_NEXT);
	}
	else if (view == VIEW_ALL)
	{
		if (agents[slot].state != AGENT_NONE)
		{
			const uint8_t message[] = {MSG_SELECT, slot};

			selected = slot;
			note_since = 0;
			view = VIEW_ONE;
			changed = true;
			agent_link_send(message, sizeof(message));
			ESP_LOGI(TAG, "selected %d", slot);
		}
	}
	else if (view == VIEW_PROMPTS && col < 3)
	{
		pick_prompt(row); // the screen has one line for each row of keys
	}
	else if (row < 2 && col < 3 && selected >= 0)
	{
		action_t actions[6];

		get_actions(&agents[selected], actions);
		const action_t action = actions[row * 3 + col];
		switch (action)
		{
		case DO_NOTHING:
			break;
		case DO_BACK:
			view = VIEW_ALL;
			changed = true;
			break;
		case DO_SHOW_PROMPTS:
			view = VIEW_PROMPTS;
			changed = true;
			break;
		default:
			dictate_held = action == DO_DICTATE;
			request(action, 0);
		}
	}
}

void agent_mode_set(bool on)
{
	if (on && !is_on)
	{
		ignore_held = true;
		view = VIEW_ALL;
		current_layout = 0; // for the knobs, and it is the next layer
		changed = true;
	}
	is_on = on;
	if (!on)
	{
		dictate_held = false;
		pending.action = DO_NOTHING;
	}
	if (deepdeck_status != S_SETTINGS) // the menu does it when it closes
	{
		deepdeck_status = on ? S_AGENTS : S_NORMAL;
	}
}

bool agent_mode_on(void)
{
	return is_on;
}

bool agent_mode_needs_user(void)
{
	for (int i = 0; i < AGENT_SLOTS; i++)
	{
		if (agents[i].state == AGENT_NEEDS)
		{
			return true;
		}
	}
	return false;
}

void agent_mode_scan_keys(void)
{
	static uint8_t previous[MATRIX_ROWS][MATRIX_COLS];

	scan_matrix();
	if (ignore_held)
	{
		ignore_held = false;
		memcpy(previous, MATRIX_STATE, sizeof(previous));
	}
	for (uint8_t row = 0; row < MATRIX_ROWS; row++)
	{
		for (uint8_t col = 0; col < MATRIX_COLS; col++)
		{
			const uint8_t down = MATRIX_STATE[row][col];

			if (down && !previous[row][col])
			{
				agent_mode_user_input();
				key_pressed(row, col);
			}
			else if (!down && previous[row][col] && row == 1 && col == 0)
			{
				dictate_held = false;
			}
			previous[row][col] = down;
		}
	}
}

bool agent_mode_knob(uint8_t knob, encoder_state_t event)
{
	if (view == VIEW_ALL || selected < 0)
	{
		return false; // the knobs keep doing what the layer says
	}
	const int8_t step = event == ENC_UP ? 1 : event == ENC_DOWN ? -1 : 0;

	if (event == ENC_BUT_SHORT_PRESS && (knob == 1 || view == VIEW_PROMPTS))
	{
		view = view == VIEW_PROMPTS ? VIEW_ONE : VIEW_ALL;
		changed = true;
	}
	else if (event == ENC_BUT_SHORT_PRESS)
	{
		const uint8_t message[] = {MSG_SELECT, selected};
		agent_link_send(message, sizeof(message));
	}
	else if (step != 0 && knob == 1)
	{
		send_mouse(0, 0, 0, -step); // clockwise scrolls down
	}
	else if (step != 0 && view == VIEW_ONE)
	{
		int slot = selected;

		do
		{
			slot = (slot + step + AGENT_SLOTS) % AGENT_SLOTS;
		} while (agents[slot].state == AGENT_NONE && slot != selected);
		selected = slot;
		note_since = 0;
		pending.action = DO_NOTHING;
		changed = true;
	}
	return true;
}

static const uint8_t action_lights[][3] = {
	[DO_NOTHING] = {0, 0, 0},
	[DO_APPROVE] = {0, 255, 0},
	[DO_ENTER] = {60, 60, 60},
	[DO_REJECT] = {255, 0, 0},
	[DO_STOP] = {255, 60, 0},
	[DO_DICTATE] = {110, 0, 255},
	[DO_PROMPT] = {0, 60, 255},
	[DO_SHOW_PROMPTS] = {0, 60, 255},
	[DO_BACK] = {30, 30, 30},
};

static bool key_lights(uint8_t rgb[RGB_LED_KEYBOARD_NUMBER][3])
{
	static const uint8_t colors[AGENT_STATE_NUM][3] = {
		[AGENT_NONE] = {0, 0, 0},
		[AGENT_IDLE] = {0, 50, 0},
		[AGENT_BUSY] = {0, 60, 255},
		[AGENT_DONE] = {0, 255, 0},
		[AGENT_NEEDS] = {255, 0, 0},
	};
	const int8_t slot = selected;
	const view_t shown = view;

	if (deepdeck_status != S_AGENTS)
	{
		return false;
	}

	// 25% to 100% and back, once a second
	const uint32_t t = now_ms() % 1000;
	const uint32_t pulse = 25 + (t < 500 ? t : 1000 - t) * 75 / 500;

	memset(rgb, 0, RGB_LED_KEYBOARD_NUMBER * 3);
	memset(rgb[LAYER_SLOT], 40, 3);
	if (shown == VIEW_ONE && slot >= 0)
	{
		action_t actions[6];

		get_actions(&agents[slot], actions);
		for (uint8_t i = 0; i < 6; i++)
		{
			memcpy(rgb[i / 3 * MATRIX_COLS + i % 3], action_lights[actions[i]], 3);
		}
		return true;
	}
	if (shown == VIEW_PROMPTS)
	{
		for (uint8_t i = 0; i < RGB_LED_KEYBOARD_NUMBER; i++)
		{
			if (i % MATRIX_COLS == 3)
			{
				continue; // the screen has three columns
			}
			const uint8_t row = i / MATRIX_COLS;
			const action_t action = row >= PROMPTS ? DO_BACK : prompts[row][0] ? DO_PROMPT : DO_NOTHING;

			memcpy(rgb[i], action_lights[action], 3);
		}
		return true;
	}

	for (uint8_t i = 0; i < AGENT_SLOTS && i < RGB_LED_KEYBOARD_NUMBER; i++)
	{
		const uint8_t state = agents[i].state;

		if (i == LAYER_SLOT)
		{
			continue;
		}
		for (uint8_t c = 0; c < 3; c++)
		{
			rgb[i][c] = colors[state][c] * (state == AGENT_NEEDS ? pulse : 100) / 100;
		}
	}
	return true;
}

// A copy, so nothing changes half way down the screen
typedef struct
{
	agent_t agents[AGENT_SLOTS];
	char prompts[PROMPTS][PROMPT_LEN];
	char note[sizeof(note)];
	int8_t selected;
	view_t view;
	bool linked;
} snapshot_t;

#ifdef TFT_ENABLE
static const uint32_t state_colors[AGENT_STATE_NUM] = {UI_CARD_OFF, UI_GREEN, UI_BLUE, UI_BRIGHT_GREEN, UI_RED};

static void draw_all(const void *context)
{
	const snapshot_t *s = context;
	char right[24] = "";
	int count = 0, needs = 0;

	for (int i = 0; i < AGENT_SLOTS; i++)
	{
		count += s->agents[i].state != AGENT_NONE;
		needs += s->agents[i].state == AGENT_NEEDS;
	}
	if (needs > 0)
	{
		snprintf(right, sizeof(right), needs == 1 ? "%d needs you" : "%d need you", needs);
	}

	ui_fill(UI_BG);
	ui_header("Agents", right);
	ui_box(119, 20, 36, 24, 5, UI_CARD);
	ui_text(137, 32, "layer", &ui_font_small, UI_DIM, UI_CENTER, 0);
	if (count == 0)
	{
		ui_text(80, 66, s->linked ? "No agents running" : "No link to the computer", &ui_font_bold, UI_TEXT, UI_CENTER, 0);
		ui_text(80, 84, s->linked ? "Start Claude or Codex in a terminal" : "Is the DeepDeck program running?",
				&ui_font_small, UI_DIM, UI_CENTER, 0);
		return;
	}
	for (int i = 0; i < AGENT_SLOTS; i++)
	{
		const agent_t *agent = &s->agents[i];
		const int x = 5 + i % 4 * 38, y = 20 + i / 4 * 27;
		const uint32_t color = state_colors[agent->state];

		if (i == LAYER_SLOT)
		{
			continue;
		}
		if (agent->state == AGENT_NONE)
		{
			ui_box(x, y, 36, 24, 5, UI_CARD_OFF);
			continue;
		}
		ui_box(x, y, 36, 24, 5, ui_mix(UI_CARD, color, 0.22f));
		if (agent->state == AGENT_NEEDS)
		{
			ui_frame(x, y, 36, 24, 5, 1.6f, color);
		}
		ui_dot(x + 18, y + 7, 3, color);
		ui_text(x + 18, y + 17, agent->name, &ui_font_small, UI_TEXT, UI_CENTER, 32);
	}
}

static void draw_one(const void *context)
{
	static const struct
	{
		const char *name;
		uint32_t color;
	} buttons[] = {
		[DO_NOTHING] = {"", UI_CARD_OFF},
		[DO_APPROVE] = {"Approve", UI_GREEN},
		[DO_ENTER] = {"Enter", 0x464E60},
		[DO_REJECT] = {"Reject", 0xC83438},
		[DO_STOP] = {"Stop", 0xB8561E},
		[DO_DICTATE] = {"Dictate", 0x57399C},
		[DO_PROMPT] = {"", UI_CARD},
		[DO_SHOW_PROMPTS] = {"Prompts", 0x2A4F96},
		[DO_BACK] = {"Back", UI_CARD},
	};
	static const char *const states[AGENT_STATE_NUM] = {"", "Idle", "Busy", "Finished", "Needs you"};
	static const char *const says[AGENT_STATE_NUM] = {"", "Ready for something to do", "Working on it",
													  "Finished, have a look", "Waiting for your answer"};
	const snapshot_t *s = context;
	const agent_t *agent = &s->agents[s->selected];
	const uint32_t color = state_colors[agent->state];
	const bool asks = agent->state == AGENT_NEEDS && agent->kind != ASK_NOTHING;
	action_t actions[6];

	ui_fill(UI_BG);
	ui_box(0, -8, UI_W, 27, 0, ui_mix(UI_BG, color, 0.28f));
	ui_dot(11, 9.5f, 3.5f, color);
	ui_text(153, 9, states[agent->state], &ui_font_small, ui_mix(color, 0xFFFFFF, 0.45f), UI_RIGHT, 0);
	ui_text(19, 9, agent->name, &ui_font_bold, UI_TEXT, UI_LEFT,
			128 - (int)ui_text_width(states[agent->state], &ui_font_small));

	if (asks)
	{
		ui_text(7, 27, agent->title, &ui_font_small, UI_DIM, UI_LEFT, 146);
		ui_box(6, 34, 148, 38, 5, UI_CARD);
		ui_paragraph(12, 42, 137, 11, 3, agent->text, &ui_font_small, UI_TEXT);
	}
	else
	{
		ui_box(6, 25, 148, 43, 5, UI_CARD);
		ui_text(80, 46, says[agent->state], &ui_font_normal, UI_TEXT, UI_CENTER, 140);
	}

	get_actions(agent, actions);
	for (int i = 0; i < 6; i++)
	{
		const int x = 6 + i % 3 * 50, y = 77 + i / 3 * 23;
		const bool off = actions[i] == DO_NOTHING;

		ui_box(x, y, 48, 20, 5, buttons[actions[i]].color);
		if (!off)
		{
			ui_text(x + 24, y + 10, buttons[actions[i]].name, &ui_font_normal, 0xFFFFFF, UI_CENTER, 46);
		}
	}
	if (s->note[0] != '\0')
	{
		// Over the question, because it is about the key just pressed
		ui_box(4, 21, 152, 52, 5, UI_ACCENT_BG);
		ui_frame(4, 21, 152, 52, 5, 1.6f, UI_ACCENT);
		ui_paragraph(14, 43, 132, 13, 2, s->note, &ui_font_normal, UI_TEXT);
	}
}

static void draw_prompts(const void *context)
{
	const snapshot_t *s = context;

	ui_fill(UI_BG);
	ui_header("Prompts", s->agents[s->selected].name);
	for (int i = 0; i <= PROMPTS; i++)
	{
		const int y = 20 + i * 27;
		const bool back = i == PROMPTS;

		ui_box(5, y, 150, 24, 6, back || s->prompts[i][0] ? UI_CARD : UI_CARD_OFF);
		if (back)
		{
			ui_text(80, y + 12, "Back", &ui_font_normal, UI_DIM, UI_CENTER, 0);
		}
		else if (ui_text_width(s->prompts[i], &ui_font_small) > 136)
		{
			ui_paragraph(12, y + 7, 138, 10, 2, s->prompts[i], &ui_font_small, UI_TEXT);
		}
		else
		{
			ui_text(12, y + 12, s->prompts[i], &ui_font_small, UI_TEXT, UI_LEFT, 138);
		}
	}
}
#else
static void cell_text(int x, int y, const char *text, const uint8_t *font)
{
	char part[7]; // what fits, dots would leave even less of it

	snprintf(part, sizeof(part), "%.6s", text);
	ui_text(x + 16, y, part, font, UI_CENTER, 0);
}

// One cell for each key
static void draw_all(const void *context)
{
	static const char *const states[AGENT_STATE_NUM] = {"", "idle", "busy", "done", "ASKS"};
	const snapshot_t *s = context;
	int count = 0;

	for (int i = 0; i < AGENT_SLOTS; i++)
	{
		count += s->agents[i].state != AGENT_NONE;
	}
	if (count == 0)
	{
		ui_header("Agents", "layer >");
		ui_text(64, 33, s->linked ? "No agents running" : "No link to computer", OLED_NORMAL, UI_CENTER, 0);
		ui_text(64, 50, s->linked ? "Start Claude or Codex" : "Is its program running?", OLED_SMALL, UI_CENTER, 0);
		return;
	}
	for (int i = 0; i < AGENT_SLOTS; i++)
	{
		const agent_t *agent = &s->agents[i];
		const int x = i % 4 * 32, y = i / 4 * 16;

		if (i == LAYER_SLOT)
		{
			cell_text(x, y + 10, "layer", OLED_TINY);
		}
		else if (agent->state == AGENT_NONE)
		{
			u8g2_DrawPixel(&u8g2, x + 16, y + 8);
		}
		else
		{
			if (agent->state == AGENT_NEEDS)
			{
				u8g2_DrawBox(&u8g2, x, y, 32, 15);
				ui_inverse(true);
			}
			cell_text(x, y + 7, agent->name, OLED_SMALL);
			cell_text(x, y + 14, states[agent->state], OLED_TINY);
			ui_inverse(false);
		}
	}
}

static void draw_one(const void *context)
{
	static const char *const buttons[] = {
		[DO_NOTHING] = "",
		[DO_APPROVE] = "Approve",
		[DO_ENTER] = "Enter",
		[DO_REJECT] = "Reject",
		[DO_STOP] = "Stop",
		[DO_DICTATE] = "Dictate",
		[DO_PROMPT] = "",
		[DO_SHOW_PROMPTS] = "Prompts",
		[DO_BACK] = "Back",
	};
	static const char *const states[AGENT_STATE_NUM] = {"", "Idle", "Busy", "Finished", "Needs you"};
	static const char *const says[AGENT_STATE_NUM] = {"", "Ready", "Working on it", "Have a look", "Waiting for you"};
	const snapshot_t *s = context;
	const agent_t *agent = &s->agents[s->selected];
	action_t actions[6];

	if (agent->state == AGENT_NEEDS)
	{
		u8g2_DrawBox(&u8g2, 0, 0, OLED_W, 10);
		ui_inverse(true);
	}
	ui_text(126, 8, states[agent->state], OLED_SMALL, UI_RIGHT, 0);
	ui_text(2, 8, agent->name, OLED_NORMAL, UI_LEFT, 120 - ui_text_width(states[agent->state], OLED_SMALL));
	ui_inverse(false);

	if (agent->state == AGENT_NEEDS && agent->kind != ASK_NOTHING)
	{
		// As large as it fits, because it has to be read before it is approved
		ui_text(0, 17, agent->title, OLED_TINY, UI_LEFT, OLED_W);
		if (ui_paragraph(0, 25, OLED_W, 8, 3, agent->text, OLED_SMALL, false) <= 3)
		{
			ui_paragraph(0, 25, OLED_W, 8, 3, agent->text, OLED_SMALL, true);
		}
		else
		{
			ui_paragraph(0, 23, OLED_W, 6, 4, agent->text, OLED_TINY, true);
		}
	}
	else
	{
		u8g2_DrawHLine(&u8g2, 0, 10, OLED_W);
		ui_text(64, 30, says[agent->state], OLED_NORMAL, UI_CENTER, 0);
	}

	get_actions(agent, actions);
	for (int i = 0; i < 6; i++)
	{
		const int x = i % 3 * 43, y = 43 + i / 3 * 11;

		if (actions[i] != DO_NOTHING)
		{
			u8g2_DrawFrame(&u8g2, x, y, 42, 10);
			ui_text(x + 21, y + 8, buttons[actions[i]], OLED_SMALL, UI_CENTER, 0);
		}
	}
	if (s->note[0] != '\0')
	{
		// Over the question, because it is about the key just pressed
		u8g2_DrawBox(&u8g2, 0, 11, OLED_W, 31);
		ui_inverse(true);
		ui_paragraph(4, 24, 120, 12, 2, s->note, OLED_NORMAL, true);
		ui_inverse(false);
	}
}

// One line for each row of keys
static void draw_prompts(const void *context)
{
	const snapshot_t *s = context;

	for (int i = 0; i < PROMPTS; i++)
	{
		const int y = i * 17;

		if (s->prompts[i][0] != '\0')
		{
			ui_paragraph(0, y + 7, OLED_W, 8, 2, s->prompts[i], OLED_SMALL, true);
		}
		u8g2_DrawHLine(&u8g2, 0, y + 16, OLED_W);
	}
	ui_text(64, 61, "Back", OLED_NORMAL, UI_CENTER, 0);
}
#endif

void agent_mode_draw(bool force)
{
	static snapshot_t s;
	const bool note_on = note_since != 0 && now_ms() - note_since < NOTE_MS;

	if (pending.action != DO_NOTHING && now_ms() - pending.since >= ACTION_WAIT_MS)
	{
		pending.action = DO_NOTHING;
		set_note("The computer did not answer", 27);
	}
	if (!changed && !force && (s.note[0] != '\0') == note_on)
	{
		return;
	}
	changed = false;
	if (force)
	{
		ui_invalidate();
	}

	memcpy(s.agents, agents, sizeof(s.agents));
	memcpy(s.prompts, prompts, sizeof(s.prompts));
	snprintf(s.note, sizeof(s.note), "%s", note_on ? note : "");
	s.selected = selected;
	s.view = s.selected >= 0 ? view : VIEW_ALL;
	s.linked = host_alive;
	ui_render(s.view == VIEW_ONE ? draw_one : s.view == VIEW_PROMPTS ? draw_prompts : draw_all, &s);
}

static void draw_control(const void *context)
{
	const uint32_t left = *(const uint32_t *)context;
	char text[24];

	snprintf(text, sizeof(text), "%lu:%02lu", (unsigned long)(left / 60), (unsigned long)(left % 60));
#ifdef TFT_ENABLE
	ui_fill(0x3C0E14);
	ui_box(3, 3, 154, 122, 8, 0x180E14);
	ui_frame(3, 3, 154, 122, 8, 2, UI_RED);
	ui_text(80, 18, "AGENT CONTROL", &ui_font_bold, 0xFF7878, UI_CENTER, 0);
	ui_text(80, 34, "An agent can type and click", &ui_font_small, UI_TEXT, UI_CENTER, 0);
	ui_text(80, 63, text, &ui_font_huge, UI_TEXT, UI_CENTER, 0);
	ui_box(16, 87, 128, 5, 2.5f, 0x3C222A);
	if (left > 5)
	{
		ui_box(16, 87, 128.0f * left * 1000 / CONTROL_TIME_MS, 5, 2.5f, UI_RED);
	}
	ui_text(80, 107, "Press any key to stop", &ui_font_normal, UI_TEXT, UI_CENTER, 0);
#else
	u8g2_DrawBox(&u8g2, 0, 0, OLED_W, 12);
	ui_inverse(true);
	ui_text(64, 10, "AGENT CONTROL", u8g2_font_7x13B_tf, UI_CENTER, 0);
	ui_inverse(false);
	ui_text(64, 36, text, OLED_HUGE, UI_CENTER, 0);
	u8g2_DrawBox(&u8g2, 0, 42, OLED_W * left * 1000 / CONTROL_TIME_MS, 3);
	ui_text(64, 60, "Any key stops it", OLED_NORMAL, UI_CENTER, 0);
#endif
}

void agent_control_draw(bool force)
{
	static uint32_t shown;
	const uint32_t used = now_ms() - control_started;
	const uint32_t left = used < CONTROL_TIME_MS ? (CONTROL_TIME_MS - used + 999) / 1000 : 0;

	if (force)
	{
		ui_invalidate();
	}
	if (force || left != shown)
	{
		shown = left;
		ui_render(draw_control, &left);
	}
}

// ------------------ Settings ------------------------------------------------

void mouse_wiggle_set(uint8_t minutes)
{
	nvs_handle_t nvs;

	wiggle_min = minutes;
	last_wiggle = now_ms();
	if (nvs_open("agent", NVS_READWRITE, &nvs) == ESP_OK)
	{
		if (nvs_set_u8(nvs, "wiggle", minutes) != ESP_OK || nvs_commit(nvs) != ESP_OK)
		{
			ESP_LOGE(TAG, "could not save the wiggle time");
		}
		nvs_close(nvs);
	}
}

uint8_t mouse_wiggle_get(void)
{
	return wiggle_min;
}

void agent_mode_init(void)
{
	nvs_handle_t nvs;

	if (nvs_open("agent", NVS_READONLY, &nvs) == ESP_OK)
	{
		nvs_get_u8(nvs, "wiggle", &wiggle_min);
		nvs_close(nvs);
	}
	messages = xQueueCreate(8, sizeof(message_t));
	xTaskCreate(agent_task, "agent", MEM_AGENT_TASK, NULL, PRIOR_AGENT_TASK, NULL);
	rgb_key_override = key_lights;
	agent_link_set_rx_callback(on_receive);
	wifi_link_init();
}
