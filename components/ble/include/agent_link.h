/**
 * @file agent_link.h
 * @brief Bluetooth data link to the companion program on the computer
 *
 * A private GATT service next to the keyboard one. The computer writes messages
 * to one characteristic and gets messages back as notifications on the other.
 * What the messages mean is up to main/agent_mode.c.
 */
#ifndef AGENT_LINK_H_
#define AGENT_LINK_H_

#include <stdbool.h>
#include <stdint.h>
#include "esp_gatts_api.h"

#define AGENT_LINK_APP_ID 0x4444
#define AGENT_LINK_MAX_MSG 180

/** Called from the Bluetooth task, so it must not block. */
typedef void (*agent_link_rx_cb_t)(const uint8_t *data, uint16_t length);

void agent_link_set_rx_callback(agent_link_rx_cb_t callback);

/** Is the companion program connected and listening? */
bool agent_link_ready(void);

/** Send a message to the companion program. Dropped if it is not listening. */
void agent_link_send(const uint8_t *data, uint16_t length);

/** GATT events for this service, forwarded by hid_device_le_prf.c */
void agent_link_gatts_event(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
							esp_ble_gatts_cb_param_t *param);
esp_gatt_if_t agent_link_gatts_if(void);

#endif
