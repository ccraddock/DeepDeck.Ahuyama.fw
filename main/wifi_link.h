/**
 * @file wifi_link.h
 * @brief Typing and mouse commands from paired computers, over Wi-Fi
 *
 * Off until switched on in the menu. A computer is paired with a code from the
 * DeepDeck's screen, and from then on uses a key of its own. Everything goes
 * through TLS 1.2 with that key (ECDHE-PSK), so each side proves it has it.
 *
 * What a computer can do this way is only what agent_mode_remote() lets
 * through, and that needs agent control, which is switched on in the menu.
 *
 * Inside TLS each message is one length byte and then the message. They are the
 * ones in agent_mode.c.
 */
#ifndef WIFI_LINK_H_
#define WIFI_LINK_H_

#include <stdbool.h>
#include <stdint.h>

#define WIFI_LINK_PORT 7723
#define WIFI_LINK_CODE_LEN 24 // ABCD-EFGH-JKLM-NPQR-STUV

typedef enum
{
	PAIRING_OFF,
	PAIRING_WAITING,
	PAIRING_DONE,
	PAIRING_EXPIRED
} pairing_t;

/** Start, if it was on. Call once, after NVS is ready. */
void wifi_link_init(void);

/** Stored */
void wifi_link_enable(bool on);
bool wifi_link_enabled(void);

/** "Off", "Connecting", an address and so on. @param text at least 20 characters */
void wifi_link_status(char *text, int size);
bool wifi_link_connected(void);

/** Store the network to use, and connect to it if it is on */
bool wifi_link_set_network(const char *ssid, const char *password);

/** Let one new computer in for three minutes. @param code gets what to show */
void wifi_link_pair(char code[WIFI_LINK_CODE_LEN + 1]);
void wifi_link_stop_pairing(void);
pairing_t wifi_link_pairing(void);

int wifi_link_computers(void);
void wifi_link_forget_computers(void);

/** No room for another computer */
bool wifi_link_full(void);

/** A short message to the computer that is connected, if any. Does not wait */
void wifi_link_send(const uint8_t *data, uint16_t length);

#endif
