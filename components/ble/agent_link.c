/**
 * @file agent_link.c
 * @brief See agent_link.h
 */
#include "agent_link.h"
#include <string.h>
#include "esp_gatt_common_api.h"
#include "esp_gatt_defs.h"
#include "esp_log.h"

static const char *TAG = "agent_link";

// d33bdeca-0000-4a1d-9c5e-a6e27de0c0de and up, least significant byte first
#define AGENT_UUID(n) {0xde, 0xc0, 0xe0, 0x7d, 0xe2, 0xa6, 0x5e, 0x9c, 0x1d, 0x4a, (n), 0x00, 0xca, 0xde, 0x3b, 0xd3}

static const uint8_t service_uuid[16] = AGENT_UUID(0);
static const uint8_t rx_uuid[16] = AGENT_UUID(1);
static const uint8_t tx_uuid[16] = AGENT_UUID(2);

static const uint16_t primary_service = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t char_declare = ESP_GATT_UUID_CHAR_DECLARE;
static const uint16_t client_config = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;
static const uint8_t prop_write = ESP_GATT_CHAR_PROP_BIT_WRITE;
static const uint8_t prop_notify = ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static const uint8_t ccc_default[2] = {0, 0};

enum
{
	IDX_SVC,
	IDX_RX_CHAR,
	IDX_RX_VAL,
	IDX_TX_CHAR,
	IDX_TX_VAL,
	IDX_TX_CCC,
	IDX_NB,
};

// Only a paired computer gets in: writing needs an encrypted connection.
static const esp_gatts_attr_db_t attributes[IDX_NB] = {
	[IDX_SVC] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&primary_service, ESP_GATT_PERM_READ, sizeof(service_uuid), sizeof(service_uuid), (uint8_t *)service_uuid}},
	[IDX_RX_CHAR] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&char_declare, ESP_GATT_PERM_READ, 1, 1, (uint8_t *)&prop_write}},
	[IDX_RX_VAL] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_128, (uint8_t *)rx_uuid, ESP_GATT_PERM_WRITE_ENCRYPTED, AGENT_LINK_MAX_MSG, 0, NULL}},
	[IDX_TX_CHAR] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&char_declare, ESP_GATT_PERM_READ, 1, 1, (uint8_t *)&prop_notify}},
	[IDX_TX_VAL] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_128, (uint8_t *)tx_uuid, ESP_GATT_PERM_READ_ENCRYPTED, AGENT_LINK_MAX_MSG, 0, NULL}},
	[IDX_TX_CCC] = {{ESP_GATT_AUTO_RSP}, {ESP_UUID_LEN_16, (uint8_t *)&client_config, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE_ENCRYPTED, 2, 2, (uint8_t *)ccc_default}},
};

static uint16_t handles[IDX_NB];
static esp_gatt_if_t link_if = ESP_GATT_IF_NONE;
static uint16_t link_conn;
static volatile bool listening = false;
static agent_link_rx_cb_t rx_callback = NULL;

void agent_link_set_rx_callback(agent_link_rx_cb_t callback)
{
	rx_callback = callback;
}

bool agent_link_ready(void)
{
	return listening;
}

esp_gatt_if_t agent_link_gatts_if(void)
{
	return link_if;
}

void agent_link_send(const uint8_t *data, uint16_t length)
{
	if (listening && length <= AGENT_LINK_MAX_MSG)
	{
		esp_ble_gatts_send_indicate(link_if, link_conn, handles[IDX_TX_VAL], length, (uint8_t *)data, false);
	}
}

void agent_link_gatts_event(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
							esp_ble_gatts_cb_param_t *param)
{
	switch (event)
	{
	case ESP_GATTS_REG_EVT:
		link_if = gatts_if;
		esp_ble_gatt_set_local_mtu(AGENT_LINK_MAX_MSG + 3);
		esp_ble_gatts_create_attr_tab(attributes, gatts_if, IDX_NB, 0);
		break;

	case ESP_GATTS_CREAT_ATTR_TAB_EVT:
		if (param->add_attr_tab.status != ESP_GATT_OK || param->add_attr_tab.num_handle != IDX_NB)
		{
			ESP_LOGE(TAG, "service failed, status 0x%x", param->add_attr_tab.status);
			break;
		}
		memcpy(handles, param->add_attr_tab.handles, sizeof(handles));
		esp_ble_gatts_start_service(handles[IDX_SVC]);
		ESP_LOGI(TAG, "service added, handle %d", handles[IDX_SVC]);
		break;

	case ESP_GATTS_CONNECT_EVT:
		link_conn = param->connect.conn_id;
		listening = false;
		break;

	case ESP_GATTS_DISCONNECT_EVT:
		listening = false;
		break;

	case ESP_GATTS_WRITE_EVT:
		if (param->write.is_prep)
		{
			break; // messages are sized to fit in one write
		}
		link_conn = param->write.conn_id;
		if (param->write.handle == handles[IDX_TX_CCC] && param->write.len == 2)
		{
			listening = param->write.value[0] & 1;
			ESP_LOGI(TAG, "companion %s", listening ? "connected" : "gone");
		}
		else if (param->write.handle == handles[IDX_RX_VAL] && rx_callback != NULL)
		{
			rx_callback(param->write.value, param->write.len);
		}
		break;

	default:
		break;
	}
}
