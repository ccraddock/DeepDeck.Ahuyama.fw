#include <string.h>
#include <inttypes.h>
#include <stdlib.h>
#include "nvs.h"
#include "server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/projdefs.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "keymap.h"
#include "nvs_flash.h"
#include <sys/param.h>
#include "esp_netif.h"
#include "esp_http_server.h"
#include "lwip/err.h"
#include "lwip/sys.h"
#include "cJSON.h"
#include "keyboard_config.h"
#include "nvs_keymaps.h"
#include "key_definitions.h"
#include "nvs_funcs.h"
#include "gesture_handles.h"
#include "deepdeck_tasks.h"   // screensaver_wake()
// #include "mdns.h"
#include "esp_vfs.h"

#define ROWS 4
#define COLS 4

static const char *REST_TAG = "portal-api";
static const char *TAG = "webserver";
extern SemaphoreHandle_t Wifi_initSemaphore;

/* Hold-to-use layer state, owned by keypress_handles.c. */
extern uint8_t layer_hold_flag;
extern uint8_t prev_layout;

#define REST_CHECK(a, str, goto_tag, ...)                                              \
	do                                                                                 \
	{                                                                                  \
		if (!(a))                                                                      \
		{                                                                              \
			ESP_LOGE(REST_TAG, "%s(%d): " str, __FUNCTION__, __LINE__, ##__VA_ARGS__); \
			goto goto_tag;                                                             \
		}                                                                              \
	} while (0)

#define CHECK_FILE_EXTENSION(filename, ext) (strcasecmp(&filename[strlen(filename) - strlen(ext)], ext) == 0)

typedef struct rest_server_context
{
	char base_path[ESP_VFS_PATH_MAX + 1];
	char scratch[SCRATCH_BUFSIZE];
} rest_server_context_t;

/* Colours cross the API as "#rrggbb". That is what <input type="color"> in the
 * web UI produces and consumes, so neither side has to convert. */
#define COLOR_HEX_LEN 8 // "#rrggbb" plus the terminator

static void color_to_hex(dd_key_color_t color, char *out)
{
	snprintf(out, COLOR_HEX_LEN, "#%02x%02x%02x", color.r, color.g, color.b);
}

static int hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/**
 * @brief Parse "#rrggbb" or "rrggbb" into a colour
 *
 * @return true if the whole string was a valid colour, false otherwise. On
 *         false the colour is left alone, so a caller can seed it with the
 *         current value and simply ignore a malformed or absent field.
 */
static bool hex_to_color(const char *hex, dd_key_color_t *color)
{
	uint8_t out[3] = {0, 0, 0};

	if (hex == NULL)
		return false;
	if (*hex == '#')
		hex++;

	for (int i = 0; i < 6; i++)
	{
		int digit = hex_digit(hex[i]);

		if (digit < 0)
			return false;

		if (i & 1)
			out[i / 2] |= digit;
		else
			out[i / 2] = digit << 4;
	}

	if (hex[6] != '\0')
		return false;

	color->r = out[0];
	color->g = out[1];
	color->b = out[2];
	return true;
}

/**
 * @brief Read the colours for one layer out of a request payload
 *
 * Both fields are optional: a client that does not know about colours leaves
 * whatever the layer already had. "layer_color" is a top level "#rrggbb", and
 * each key in row0..row3 may carry its own "color".
 */
static void fill_layer_colors(cJSON *payload, dd_layer *layer)
{
	cJSON *layer_color = cJSON_GetObjectItem(payload, "layer_color");

	if (cJSON_IsString(layer_color))
	{
		hex_to_color(layer_color->valuestring, &layer->layer_color);
	}

	for (int row = 0; row < ROWS; row++)
	{
		char row_name[6];
		cJSON *row_array;
		cJSON *key;
		int col = 0;

		snprintf(row_name, sizeof(row_name), "row%d", row);
		row_array = cJSON_GetObjectItemCaseSensitive(payload, row_name);

		cJSON_ArrayForEach(key, row_array)
		{
			cJSON *color;

			if (col >= COLS)
				break;

			color = cJSON_GetObjectItem(key, "color");
			if (cJSON_IsString(color))
			{
				hex_to_color(color->valuestring, &layer->key_map_colors[row][col]);
			}
			col++;
		}
	}

	layer->color_ver = DD_LAYER_COLOR_VER;
}

/* Largest request body accepted. A full layer with colors is about 1.5K. */
#define JSON_BODY_MAX 4096

/* Finish a request that has no body to send back. */
static esp_err_t reply(httpd_req_t *req, const char *status)
{
	httpd_resp_set_status(req, status);
	httpd_resp_send(req, NULL, 0);
	return ESP_OK;
}

/* Send a JSON tree as the whole response, and free it. */
static esp_err_t reply_json(httpd_req_t *req, cJSON *root)
{
	char *string = cJSON_PrintUnformatted(root);

	cJSON_Delete(root);
	if (string == NULL)
	{
		return reply(req, HTTPD_500);
	}
	httpd_resp_set_type(req, "application/json");
	httpd_resp_sendstr(req, string);
	free(string);
	return ESP_OK;
}

/**
 * @brief Read the whole request body and parse it as JSON
 *
 * httpd_req_recv() hands back whatever has arrived so far, which for a layer
 * is often less than the body, so this loops until it has all of it.
 *
 * @return the parsed payload, which the caller must cJSON_Delete(). NULL if
 *         the body was missing, too big or not JSON - a 400 has then already
 *         been sent, so the caller only has to return.
 */
static cJSON *read_json_body(httpd_req_t *req)
{
	cJSON *payload = NULL;
	char *buf = NULL;
	size_t received = 0;

	if (req->content_len > 0 && req->content_len <= JSON_BODY_MAX)
	{
		buf = malloc(req->content_len + 1);
	}

	while (buf != NULL && received < req->content_len)
	{
		int chunk = httpd_req_recv(req, buf + received, req->content_len - received);

		if (chunk <= 0)
		{
			free(buf);
			buf = NULL;
		}
		else
		{
			received += chunk;
		}
	}

	if (buf != NULL)
	{
		buf[received] = '\0';
		payload = cJSON_Parse(buf);
		free(buf);
	}

	if (payload == NULL)
	{
		ESP_LOGE(TAG, "Request body missing, too big or not JSON");
		reply(req, HTTPD_400);
	}
	return payload;
}

/* Copy a name from a payload. One too long for the field becomes "__", which
 * is what these handlers have always done, rather than overflowing it. */
static void copy_name(char *dst, size_t size, const char *src)
{
	strlcpy(dst, strlen(src) < size ? src : "__", size);
}

/* Index of the layer with this uuid, or -1. */
static int find_layer(const char *uuid)
{
	for (int pos = 0; pos < layers_num; pos++)
	{
		if (strcmp(key_layouts[pos].uuid_str, uuid) == 0)
		{
			return pos;
		}
	}
	return -1;
}

/* Index of the layer named by the "uuid" query parameter, or -1. */
static int layer_from_query(httpd_req_t *req)
{
	char query[64];
	char uuid[SHORT_UUID_STR_LEN];

	if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
		httpd_query_key_value(query, "uuid", uuid, sizeof(uuid)) != ESP_OK)
	{
		return -1;
	}
	return find_layer(uuid);
}

/**
 * @brief Read a layer's name, keys, encoder and gesture maps from a payload
 *
 * The maps are looked up by field name. They used to be copied in whatever
 * order and quantity the client sent them, so an extra field wrote past the
 * end of the array and a reordered one landed on the wrong action.
 *
 * @return false if anything is missing or of the wrong type. The layer may be
 *         partly filled in by then, so the caller must not store it.
 */
static bool fill_layer(cJSON *payload, dd_layer *layer)
{
	cJSON *name = cJSON_GetObjectItem(payload, "name");

	if (!cJSON_IsString(name))
	{
		return false;
	}
	copy_name(layer->name, sizeof(layer->name), name->valuestring);

	for (int row = 0; row < ROWS; row++)
	{
		char row_name[6];
		cJSON *row_array;

		snprintf(row_name, sizeof(row_name), "row%d", row);
		row_array = cJSON_GetObjectItemCaseSensitive(payload, row_name);

		for (int col = 0; col < COLS; col++)
		{
			cJSON *key = cJSON_GetArrayItem(row_array, col);
			cJSON *key_name = cJSON_GetObjectItem(key, "name");
			cJSON *key_code = cJSON_GetObjectItem(key, "key_code");

			if (!cJSON_IsString(key_name) || !cJSON_IsNumber(key_code))
			{
				return false;
			}
			copy_name(layer->key_map_names[row][col],
					  sizeof(layer->key_map_names[row][col]), key_name->valuestring);
			layer->key_map[row][col] = key_code->valueint;
		}
	}

	cJSON *left = cJSON_GetObjectItem(payload, "left_encoder_map");
	cJSON *right = cJSON_GetObjectItem(payload, "right_encoder_map");

	for (int i = 0; i < ENCODER_SIZE; i++)
	{
		cJSON *left_item = cJSON_GetObjectItem(left, encoder_items_names[i]);
		cJSON *right_item = cJSON_GetObjectItem(right, encoder_items_names[i]);

		if (!cJSON_IsNumber(left_item) || !cJSON_IsNumber(right_item))
		{
			return false;
		}
		layer->left_encoder_map[i] = left_item->valueint;
		layer->right_encoder_map[i] = right_item->valueint;
	}

	cJSON *gestures = cJSON_GetObjectItem(payload, "gesture_map");

	for (int i = 0; i < GESTURE_SIZE; i++)
	{
		cJSON *item = cJSON_GetObjectItem(gestures, gesture_items_names[i]);

		if (!cJSON_IsNumber(item))
		{
			return false;
		}
		layer->gesture_map[i] = item->valueint;
	}

	layer->active = cJSON_IsTrue(cJSON_GetObjectItem(payload, "active"));
	return true;
}

/**
 * @brief Read a macro from a payload
 *
 * @param max_keycode highest keycode the caller will accept
 * @return false if a field is missing, of the wrong type, or the keycode is
 *         not a macro keycode
 */
static bool fill_macro(cJSON *payload, dd_macros *macro, int max_keycode)
{
	cJSON *name = cJSON_GetObjectItem(payload, "name");
	cJSON *keycode = cJSON_GetObjectItem(payload, "keycode");
	cJSON *key = cJSON_GetObjectItem(payload, "key");

	if (!cJSON_IsString(name) || !cJSON_IsNumber(keycode) || !cJSON_IsArray(key) ||
		keycode->valueint < MACRO_BASE_VAL || keycode->valueint > max_keycode)
	{
		return false;
	}

	memset(macro, 0, sizeof(*macro));
	copy_name(macro->name, sizeof(macro->name), name->valuestring);
	macro->keycode = keycode->valueint;

	for (int i = 0; i < MACRO_LEN; i++)
	{
		cJSON *item = cJSON_GetArrayItem(key, i);

		if (cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint <= 1000)
		{
			macro->key[i] = item->valueint;
		}
	}
	return true;
}

/**
 * @brief Handler for Wifi Connection
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t connect_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "connect handler");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *payload = read_json_body(req);
	if (payload == NULL)
	{
		return ESP_OK;
	}

	cJSON *ssid = cJSON_GetObjectItem(payload, "ssid");
	cJSON *pass = cJSON_GetObjectItem(payload, "pass");

	/* wifi_config_t has room for 32 and 64 bytes. Whatever is stored here is
	 * copied into it on every boot, so anything longer must never reach NVS:
	 * it would overflow the stack before the device could be reached again. */
	if (!cJSON_IsString(ssid) || !cJSON_IsString(pass) ||
		ssid->valuestring[0] == '\0' ||
		strlen(ssid->valuestring) > 32 || strlen(pass->valuestring) > 64)
	{
		cJSON_Delete(payload);
		return reply(req, HTTPD_400);
	}

	printf("WIFI SSID \"%s\"\n", ssid->valuestring);
	printf("WIFI PASS \"%s\"\n", pass->valuestring);

	nvs_flash_init();
	nvs_handle_t nvs;
	nvs_open("wifiCreds", NVS_READWRITE, &nvs);
	nvs_set_str(nvs, "ssid", ssid->valuestring);
	nvs_set_str(nvs, "pass", pass->valuestring);
	nvs_close(nvs);
	ESP_LOGI("nvs", "Wifi Credentials Saved");

	cJSON_Delete(payload);
	reply(req, HTTPD_200);

	wifi_reset = true;
	xSemaphoreGive(Wifi_initSemaphore);
	return ESP_OK;
}

esp_err_t config_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP GET  --> /api/config");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *monitor = cJSON_CreateObject();

	cJSON_AddStringToObject(monitor, "ssid", "ssid");
	cJSON_AddStringToObject(monitor, "FWVersion", FIRMWARE_VERSION);
	cJSON_AddStringToObject(monitor, "Mac", "MAC");

	return reply_json(req, monitor);
}

/**
 *
 *
 * END POINTS MACROS
 *
 *
 *
 */

/**
 * @brief Read DeepDeck macros
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t get_macros_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP GET MACROS INFO --> /api/macros");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *macro_object = cJSON_CreateObject();
	cJSON *array = cJSON_AddArrayToObject(macro_object, "macros");

	for (int index = 0; index < total_macros; ++index)
	{
		cJSON *macro_data = cJSON_CreateObject();
		cJSON *macro_key;

		cJSON_AddItemToArray(array, macro_data);
		cJSON_AddStringToObject(macro_data, "name", user_macros[index].name);
		cJSON_AddNumberToObject(macro_data, "keycode", user_macros[index].keycode);

		macro_key = cJSON_AddArrayToObject(macro_data, "key");
		for (int i = 0; i < MACRO_LEN; i++)
		{
			cJSON_AddItemToArray(macro_key, cJSON_CreateNumber(user_macros[index].key[i]));
		}
	}

	return reply_json(req, macro_object);
}

/**
 * @brief Create new macro
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t create_macro_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP POST CREATE MACRO --> /api/macros");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *payload = read_json_body(req);
	if (payload == NULL)
	{
		return ESP_OK;
	}

	dd_macros new_macro;
	bool valid = fill_macro(payload, &new_macro, MACRO_HOLD_MAX_VAL);

	cJSON_Delete(payload);
	if (!valid)
	{
		return reply(req, HTTPD_400);
	}

	esp_err_t error = nvs_create_new_macro(new_macro);
	if (error != ESP_OK)
	{
		ESP_LOGE(TAG, "nvs_create_new_macro error %s", esp_err_to_name(error));
	}
	return reply(req, error == ESP_OK ? HTTPD_200 : HTTPD_400);
}

/**
 * @brief Update a macro url handler object
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t update_macro_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP UPDATE MACRO --> /api/macros");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *payload = read_json_body(req);
	if (payload == NULL)
	{
		return ESP_OK;
	}

	/* Only a macro that exists can be updated: the keycode picks the NVS key
	 * to overwrite, and the slot in user_macros that the key scan reads. */
	dd_macros new_macro;
	bool valid = fill_macro(payload, &new_macro, MACRO_BASE_VAL + total_macros - 1);

	cJSON_Delete(payload);
	if (!valid)
	{
		return reply(req, HTTPD_400);
	}

	esp_err_t error = nvs_update_macro(new_macro);
	if (error != ESP_OK)
	{
		ESP_LOGE(TAG, "nvs_update_macro error %s", esp_err_to_name(error));
	}
	return reply(req, error == ESP_OK ? HTTPD_200 : HTTPD_400);
}

/**
 * @brief Restore default macros
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t restore_default_macro_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP RESTORE DEFAULT MACROS --> /api/macros/restore");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	return reply(req, nvs_restore_default_macros() == ESP_OK ? HTTPD_200 : HTTPD_400);
}

/**
 * ENPOINTS LAYERS
 *
 */

/**
 * @brief Get the layer url handler object
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t get_layer_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP GET LAYER INFO --> /api/layers");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	int pos = layer_from_query(req);
	if (pos < 0)
	{
		ESP_LOGE(TAG, "No layer with the uuid in the query");
		return reply(req, HTTPD_400);
	}

	const dd_layer *layer = &key_layouts[pos];
	char color_hex[COLOR_HEX_LEN];
	cJSON *layer_object = cJSON_CreateObject();

	cJSON_AddStringToObject(layer_object, "name", layer->name);
	cJSON_AddBoolToObject(layer_object, "active", layer->active);
	color_to_hex(layer->layer_color, color_hex);
	cJSON_AddStringToObject(layer_object, "layer_color", color_hex);

	for (int row = 0; row < MATRIX_ROWS; row++)
	{
		char row_name[7];
		cJSON *row_array;

		snprintf(row_name, sizeof(row_name), "row%d", row);
		row_array = cJSON_AddArrayToObject(layer_object, row_name);

		for (int col = 0; col < MATRIX_COLS; col++)
		{
			cJSON *key = cJSON_CreateObject();

			cJSON_AddStringToObject(key, "name", layer->key_map_names[row][col]);
			cJSON_AddNumberToObject(key, "key_code", layer->key_map[row][col]);
			color_to_hex(layer->key_map_colors[row][col], color_hex);
			cJSON_AddStringToObject(key, "color", color_hex);
			cJSON_AddItemToArray(row_array, key);
		}
	}

	cJSON *left = cJSON_AddObjectToObject(layer_object, "left_encoder_map");
	cJSON *right = cJSON_AddObjectToObject(layer_object, "right_encoder_map");

	for (int i = 0; i < ENCODER_SIZE; i++)
	{
		cJSON_AddNumberToObject(left, encoder_items_names[i], layer->left_encoder_map[i]);
		cJSON_AddNumberToObject(right, encoder_items_names[i], layer->right_encoder_map[i]);
	}

	cJSON *gestures = cJSON_AddObjectToObject(layer_object, "gesture_map");

	for (int i = 0; i < GESTURE_SIZE; i++)
	{
		cJSON_AddNumberToObject(gestures, gesture_items_names[i], layer->gesture_map[i]);
	}

	return reply_json(req, layer_object);
}

/**
 * @brief Get the layerName url handler object
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t get_layerName_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP GET  --> /api/layers/layer_names");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *monitor = cJSON_CreateObject();
	cJSON *layers = cJSON_AddArrayToObject(monitor, "data");

	for (int index = 0; index < layers_num; ++index)
	{
		cJSON *layer_data = cJSON_CreateObject();

		cJSON_AddItemToArray(layers, layer_data);
		cJSON_AddStringToObject(layer_data, "name", key_layouts[index].name);
		cJSON_AddNumberToObject(layer_data, "pos", index);
		cJSON_AddBoolToObject(layer_data, "active", key_layouts[index].active);
		cJSON_AddStringToObject(layer_data, "uuid", key_layouts[index].uuid_str);
	}

	return reply_json(req, monitor);
}

/**
 * @brief Delete layer
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t delete_layer_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP DELETE LAYER --> /api/layers");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	if (layers_num == 1)
	{
		ESP_LOGE(TAG, "Only one layer. Cannot delete.");
		return reply(req, HTTPD_500);
	}

	int pos = layer_from_query(req);
	if (pos < 0)
	{
		ESP_LOGE(TAG, "UUID of element to delete not found");
		return reply(req, HTTPD_400);
	}

	esp_err_t res = nvs_delete_layer(pos);

#ifdef OLED_ENABLE
	xQueueSend(layer_recieve_q, &current_layout,
			   (TickType_t)0);
#endif

	return reply(req, res == ESP_OK ? HTTPD_200 : HTTPD_400);
}

esp_err_t options_handler(httpd_req_t *req)
{
	// Set CORS headers
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "POST, GET, PUT, DELETE, OPTIONS");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	// Respond with a 204 status (No Content)
	httpd_resp_set_status(req, "204");
	httpd_resp_send(req, NULL, 0);

	return ESP_OK;
}

esp_err_t options_restore_handler(httpd_req_t *req)
{
	// Set CORS headers
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "PUT");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	// Respond with a 204 status (No Content)
	httpd_resp_set_status(req, "204");
	httpd_resp_send(req, NULL, 0);

	return ESP_OK;
}


/**
 * @brief Update layer
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t update_layer_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP PUT --> /api/layers");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *payload = read_json_body(req);
	if (payload == NULL)
	{
		return ESP_OK;
	}

	cJSON *layer_uuid = cJSON_GetObjectItem(payload, "uuid");
	int pos = cJSON_IsString(layer_uuid) ? find_layer(layer_uuid->valuestring) : -1;
	dd_layer temp_layout;

	/* Start from the layer as it is stored. nvs_write_layer() below persists the
	 * whole struct, so every field the payload does not carry has to already
	 * hold the right value. */
	if (pos >= 0)
	{
		temp_layout = key_layouts[pos];
	}

	if (pos < 0 || !fill_layer(payload, &temp_layout))
	{
		ESP_LOGE(TAG, "UUID not found, or the layer is incomplete");
		cJSON_Delete(payload);
		return reply(req, HTTPD_400);
	}

	fill_layer_colors(payload, &temp_layout);
	cJSON_Delete(payload);

	nvs_write_layer(temp_layout, pos);
	reply(req, HTTPD_200);

	current_layout = 0;
#ifdef OLED_ENABLE
	xQueueSend(layer_recieve_q, &current_layout,
			   (TickType_t)0);
#endif

#ifdef RGB_LEDS
	rgb_mode_t led_mode;
	rgb_mode_defaults(&led_mode);
	nvs_load_led_mode(&led_mode);
	xQueueSend(keyled_q, &led_mode, 0);
#endif

	return ESP_OK;
}

/**
 * @brief Create a new layer
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t create_layer_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP POST  Create Layer --> /api/layers");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *payload = read_json_body(req);
	if (payload == NULL)
	{
		return ESP_OK;
	}

	/* Zeroed rather than left on the stack, so any field the payload does not
	 * carry is written to NVS as 0 instead of as stack garbage. */
	dd_layer new_layer;
	memset(&new_layer, 0, sizeof(new_layer));

	/* A uuid already in use is refused: every other request finds its layer by
	 * uuid, so a second layer with the same one could never be reached. */
	cJSON *layer_uuid = cJSON_GetObjectItem(payload, "uuid");

	if (!cJSON_IsString(layer_uuid) ||
		strlen(layer_uuid->valuestring) >= sizeof(new_layer.uuid_str) ||
		find_layer(layer_uuid->valuestring) >= 0 ||
		!fill_layer(payload, &new_layer))
	{
		ESP_LOGE(TAG, "UUID missing, too long or in use, or the layer is incomplete");
		cJSON_Delete(payload);
		return reply(req, HTTPD_400);
	}
	strcpy(new_layer.uuid_str, layer_uuid->valuestring);

	/* Give the layer a color before reading the payload, so a client that does
	 * not send colors still gets a visible layer rather than a black one. */
	dd_layer_set_default_colors(&new_layer, layers_num);
	fill_layer_colors(payload, &new_layer);
	cJSON_Delete(payload);

	current_layout = 0;
	esp_err_t res = nvs_create_new_layer(new_layer);

	// TODO: Handle error -> maximum number of layers reached
	reply(req, res == ESP_OK ? HTTPD_200 : HTTPD_400);

#ifdef RGB_LEDS
	if (res == ESP_OK)
	{
		rgb_mode_t led_mode;
		rgb_mode_defaults(&led_mode);
		nvs_load_led_mode(&led_mode);
		xQueueSend(keyled_q, &led_mode, 0);
	}
#endif

#ifdef OLED_ENABLE
	xQueueSend(layer_recieve_q, &current_layout,
			   (TickType_t)0);
#endif
	return ESP_OK;
}

/**
 * @brief Restore Default Layouts
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t restore_default_layer_url_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP POST  Restore Default Layouts --> /api/layers/restore");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	esp_err_t error = nvs_restore_default_layers();
	if (error == ESP_OK)
	{
		// Restore macros as well
		error = nvs_restore_default_macros();
	}
	reply(req, error == ESP_OK ? HTTPD_200 : HTTPD_400);

	current_layout = 0;
#ifdef OLED_ENABLE
	xQueueSend(layer_recieve_q, &current_layout,
			   (TickType_t)0);
#endif

#ifdef RGB_LEDS
	rgb_mode_t led_mode;
	rgb_mode_defaults(&led_mode);
	nvs_load_led_mode(&led_mode);
	xQueueSend(keyled_q, &led_mode, 0);
#endif

	return ESP_OK;
}

/* Answer with the layer that is showing. */
static esp_err_t reply_active_layer(httpd_req_t *req)
{
	cJSON *root = cJSON_CreateObject();
	uint8_t pos = current_layout;

	if (pos < layers_num)
	{
		cJSON_AddNumberToObject(root, "pos", pos);
		cJSON_AddStringToObject(root, "name", key_layouts[pos].name);
		cJSON_AddStringToObject(root, "uuid", key_layouts[pos].uuid_str);
	}
	cJSON_AddNumberToObject(root, "count", layers_num);
	return reply_json(req, root);
}

/**
 * @brief Report which layer is currently active
 *
 * A companion app needs this to re-assert after the device reboots: the active
 * layer is not persisted anywhere and resets to 0 on every power-on.
 */
esp_err_t get_active_layer_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP GET ACTIVE LAYER --> /api/layers/active");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	return reply_active_layer(req);
}

/**
 * @brief Switch the active layer, by "uuid" or by "name"
 *
 * Name is offered, ignoring case, because uuids are regenerated by
 * PUT /api/layers/restore and a name is what a person puts in a config file.
 * Where two layers share a name, the first one wins.
 *
 * Does what a physical layer key does: the OLED redraws and the LEDs reload.
 * It also wakes the screen, or the new layer would be drawn on a blanked panel.
 */
esp_err_t set_active_layer_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP PUT ACTIVE LAYER --> /api/layers/active");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *payload = read_json_body(req);
	if (payload == NULL)
	{
		return ESP_OK;
	}

	cJSON *uuid = cJSON_GetObjectItem(payload, "uuid");
	cJSON *name = cJSON_GetObjectItem(payload, "name");
	int pos = cJSON_IsString(uuid) ? find_layer(uuid->valuestring) : -1;

	for (int i = 0; pos < 0 && cJSON_IsString(name) && i < layers_num; i++)
	{
		if (strcasecmp(key_layouts[i].name, name->valuestring) == 0)
		{
			pos = i;
		}
	}
	cJSON_Delete(payload);

	if (pos < 0)
	{
		return reply(req, "404 Not Found");
	}

	/* An inactive layer is skipped by the keypad's own cycling, so selecting one
	 * here would leave you somewhere you cannot predictably get out of. */
	if (!key_layouts[pos].active)
	{
		return reply(req, "409 Conflict");
	}

	if (layer_hold_flag)
	{
		/* A hold-layer key is down. Leave what it is showing alone and change
		 * where its release returns to, or the release would undo this. */
		prev_layout = pos;
	}
	else if (pos != current_layout)
	{
		/* Only on a real change: a companion app sends one of these for every
		 * change of focus, and waking the screen each time would mean the
		 * screensaver never got its idle time. */
		current_layout = pos;
#ifdef OLED_ENABLE
		xQueueSend(layer_recieve_q, &current_layout, (TickType_t)0);
#endif
#ifdef RGB_LEDS
		rgb_mode_t led_mode;
		rgb_mode_defaults(&led_mode);
		nvs_load_led_mode(&led_mode);
		xQueueSend(keyled_q, &led_mode, 0);
#endif
		screensaver_wake();
		ESP_LOGI(TAG, "layer set by API: %d (%s)", pos, key_layouts[pos].name);
	}

	return reply_active_layer(req);
}

/**
 * @brief Report the proximity wake settings
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t get_proximity_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP GET PROXIMITY --> /api/proximity");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	bool enabled = false;
	uint8_t threshold = 0;

#ifdef PROXIMITY_WAKE
	proximity_wake_get(&enabled, &threshold);
#endif

	cJSON *root = cJSON_CreateObject();
	if (root == NULL)
	{
		httpd_resp_set_status(req, HTTPD_400);
		httpd_resp_send(req, NULL, 0);
		return ESP_OK;
	}

#ifdef PROXIMITY_WAKE
	cJSON_AddBoolToObject(root, "supported", true);
#else
	cJSON_AddBoolToObject(root, "supported", false);
#endif
	cJSON_AddBoolToObject(root, "enabled", enabled);
	cJSON_AddNumberToObject(root, "threshold", threshold);

	/* Reference points measured on the hardware, so a client can label its
	 * control sensibly instead of guessing at the useful range. */
	cJSON_AddNumberToObject(root, "min", 5);
	cJSON_AddNumberToObject(root, "max", 40);
	cJSON_AddNumberToObject(root, "noise_floor", 9);
	cJSON_AddNumberToObject(root, "hand_near", 12);

	return reply_json(req, root);
}

/**
 * @brief Change the proximity wake settings
 *
 * Accepts either or both of "enabled" and "threshold"; anything absent keeps
 * its current value.
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t set_proximity_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP POST PROXIMITY --> /api/proximity");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	cJSON *payload = read_json_body(req);
	if (payload == NULL)
	{
		return ESP_OK;
	}

	bool enabled = false;
	uint8_t threshold = 0;

#ifdef PROXIMITY_WAKE
	proximity_wake_get(&enabled, &threshold);

	cJSON *json_enabled = cJSON_GetObjectItem(payload, "enabled");
	if (cJSON_IsBool(json_enabled))
	{
		enabled = cJSON_IsTrue(json_enabled);
	}

	cJSON *json_threshold = cJSON_GetObjectItem(payload, "threshold");
	if (cJSON_IsNumber(json_threshold))
	{
		int value = json_threshold->valueint;

		if (value < 1)
		{
			value = 1;
		}
		if (value > 255)
		{
			value = 255;
		}
		threshold = (uint8_t)value;
	}

	proximity_wake_set(enabled, threshold);
	nvs_save_proximity_wake(enabled, threshold);
#endif

	cJSON_Delete(payload);

	cJSON *root = cJSON_CreateObject();

	cJSON_AddBoolToObject(root, "enabled", enabled);
	cJSON_AddNumberToObject(root, "threshold", threshold);

	return reply_json(req, root);
}

/**
 * @brief Report the current LED settings
 *
 * Without this a client has no way to find out the current mode, brightness or
 * colour, so its controls would start from whatever it guessed and the first
 * save would overwrite settings made on the device itself.
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t get_keyboard_led_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP GET LED SETTINGS --> /api/led");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");

	rgb_mode_t led_mode;
	rgb_mode_defaults(&led_mode);
	nvs_load_led_mode(&led_mode);

	cJSON *led_object = cJSON_CreateObject();
	if (led_object == NULL)
	{
		httpd_resp_set_status(req, HTTPD_400);
		httpd_resp_send(req, NULL, 0);
		return ESP_OK;
	}

	cJSON_AddNumberToObject(led_object, "mode", led_mode.mode);
	cJSON_AddNumberToObject(led_object, "H", led_mode.H);
	cJSON_AddNumberToObject(led_object, "S", led_mode.S);
	cJSON_AddNumberToObject(led_object, "V", led_mode.V);
	cJSON_AddNumberToObject(led_object, "speed", led_mode.speed);
	cJSON_AddNumberToObject(led_object, "brightness", led_mode.brightness);

	cJSON *rgb = cJSON_CreateArray();
	for (int i = 0; i < 3; i++)
	{
		cJSON_AddItemToArray(rgb, cJSON_CreateNumber(led_mode.rgb[i]));
	}
	cJSON_AddItemToObject(led_object, "rgb", rgb);

	/* Same "#rrggbb" spelling the layer colours use, so a colour input can bind
	 * to it directly. */
	char color_hex[COLOR_HEX_LEN];
	dd_key_color_t solid = {led_mode.rgb[0], led_mode.rgb[1], led_mode.rgb[2]};
	color_to_hex(solid, color_hex);
	cJSON_AddStringToObject(led_object, "color", color_hex);

	return reply_json(req, led_object);
}

/**
 * @brief Change Keyboard LED Color
 *
 * @param req
 * @return esp_err_t
 */
esp_err_t change_keyboard_led_handler(httpd_req_t *req)
{
	ESP_LOGI(TAG, "HTTP POST  CHANGE LED MODE --> /api/led");

	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");
	/* Start from what is already stored rather than from zero. The web UI's LED
	 * control posts only {"mode": n}, so a zeroed struct meant that changing
	 * mode also wrote saturation, value, speed and brightness back as 0 - which
	 * left the animated modes black and stopped the pulsating mode decaying. */
	rgb_mode_t led_mode;
	rgb_mode_defaults(&led_mode);
	nvs_load_led_mode(&led_mode);

	cJSON *payload = read_json_body(req);
	if (payload == NULL)
	{
		return ESP_OK;
	}

	cJSON *mode = cJSON_GetObjectItem(payload, "mode");
	if (cJSON_IsNumber(mode))
	{
		led_mode.mode = mode->valueint;
	}

	cJSON *hue = cJSON_GetObjectItem(payload, "H");
	if (cJSON_IsNumber(hue))
	{
		led_mode.H = hue->valueint;
	}
	cJSON *saturation = cJSON_GetObjectItem(payload, "S");
	if (cJSON_IsNumber(saturation))
	{
		led_mode.S = saturation->valueint;
	}
	cJSON *value = cJSON_GetObjectItem(payload, "V");
	if (cJSON_IsNumber(value))
	{
		led_mode.V = value->valueint;
	}

	cJSON *speed = cJSON_GetObjectItem(payload, "speed");
	if (cJSON_IsNumber(speed))
	{
		led_mode.speed = speed->valueint;
	}

	/* Global dimming, 0 to 100 percent. Applies to every mode. */
	cJSON *brightness = cJSON_GetObjectItem(payload, "brightness");
	if (cJSON_IsNumber(brightness))
	{
		int level = brightness->valueint;

		if (level < 0)
			level = 0;
		if (level > 100)
			level = 100;

		led_mode.brightness = level;
	}

	/* Read the colour whenever it is offered, rather than only for the two
	 * modes that use it, so setting a colour and the mode that shows it can be
	 * done in either order. Anything not sent keeps its stored value. */
	cJSON *rgb_color = cJSON_GetObjectItem(payload, "rgb");
	if (cJSON_IsArray(rgb_color))
	{
		for (int i = 0; i < 3; i++)
		{
			cJSON *item = cJSON_GetArrayItem(rgb_color, i);

			if (cJSON_IsNumber(item))
			{
				led_mode.rgb[i] = item->valueint;
			}
		}
	}

	/* "#rrggbb" is accepted too, so a colour input can post what it holds
	 * without the caller taking it apart first. */
	cJSON *hex_color = cJSON_GetObjectItem(payload, "color");
	if (cJSON_IsString(hex_color))
	{
		dd_key_color_t solid = {led_mode.rgb[0], led_mode.rgb[1], led_mode.rgb[2]};

		if (hex_to_color(hex_color->valuestring, &solid))
		{
			led_mode.rgb[0] = solid.r;
			led_mode.rgb[1] = solid.g;
			led_mode.rgb[2] = solid.b;
		}
	}

	cJSON_Delete(payload);
	nvs_save_led_mode(led_mode);

	xQueueSend(keyled_q, &led_mode, 0);

	return reply(req, HTTPD_200);
}

/////////////////////////////////////////////////////////////////////////////////////////////
/* Set HTTP response content type according to file extension */
static esp_err_t set_content_type_from_file(httpd_req_t *req, const char *filepath)
{
	const char *type = "text/plain";
	if (CHECK_FILE_EXTENSION(filepath, ".html"))
	{
		type = "text/html";
	}
	else if (CHECK_FILE_EXTENSION(filepath, ".js"))
	{
		type = "application/javascript";
	}
	else if (CHECK_FILE_EXTENSION(filepath, ".css"))
	{
		type = "text/css";
	}
	else if (CHECK_FILE_EXTENSION(filepath, ".png"))
	{
		type = "image/png";
	}
	else if (CHECK_FILE_EXTENSION(filepath, ".ico"))
	{
		type = "image/x-icon";
	}
	else if (CHECK_FILE_EXTENSION(filepath, ".svg"))
	{
		type = "text/xml";
	}
	else if (CHECK_FILE_EXTENSION(filepath, ".gzip"))
	{
		type = "application/x-gzip";
	}

	return httpd_resp_set_type(req, type);
}

/* Send HTTP response with the contents of the requested file */
static esp_err_t rest_common_get_handler(httpd_req_t *req)
{

	char filepath[FILE_PATH_MAX];

	rest_server_context_t *rest_context = (rest_server_context_t *)req->user_ctx;
	strlcpy(filepath, rest_context->base_path, sizeof(filepath));

	ESP_LOGI(REST_TAG, "URI %s", req->uri);

	if (req->uri[strlen(req->uri) - 1] == '/')
	{
		strlcat(filepath, "/index.html", sizeof(filepath));
	}
	else
	{
		strlcat(filepath, req->uri, sizeof(filepath));
	}

	set_content_type_from_file(req, filepath);

	int fd = open(filepath, O_RDONLY, 0);
	if (fd == -1)
	{
		strlcat(filepath, ".gz", sizeof(filepath));
		fd = open(filepath, O_RDONLY, 0);
		if (fd == -1)
		{
			ESP_LOGE(REST_TAG, "Failed to open file : %s", filepath);
			/* Respond with 500 Internal Server Error */
			httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to read existing file");
			return ESP_FAIL;
		}
		httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
	}

	char *chunk = rest_context->scratch;
	ssize_t read_bytes;
	do
	{
		/* Read file in chunks into the scratch buffer */
		read_bytes = read(fd, chunk, SCRATCH_BUFSIZE);
		if (read_bytes == -1)
		{
			ESP_LOGE(REST_TAG, "Failed to read file : %s", filepath);
		}
		else if (read_bytes > 0)
		{
			/* Send the buffer contents as HTTP response chunk */
			if (httpd_resp_send_chunk(req, chunk, read_bytes) != ESP_OK)
			{
				close(fd);
				ESP_LOGE(REST_TAG, "File sending failed!");
				/* Abort sending file */
				httpd_resp_sendstr_chunk(req, NULL);
				/* Respond with 500 Internal Server Error */
				httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to send file");
				return ESP_FAIL;
			}
		}
	} while (read_bytes > 0);
	/* Close file after sending complete */
	close(fd);
	ESP_LOGI(REST_TAG, "File sending complete");
	/* Respond with an empty chunk to signal HTTP response completion */
	httpd_resp_send_chunk(req, NULL, 0);
	return ESP_OK;
}

/**
 * @brief
 *
 * @return httpd_handle_t
 */
httpd_handle_t start_webserver(const char *base_path)
{
	REST_CHECK(base_path, "wrong base path", err);
	rest_server_context_t *rest_context = calloc(1, sizeof(rest_server_context_t));
	REST_CHECK(rest_context, "No memory for rest context", err);
	strlcpy(rest_context->base_path, base_path, sizeof(rest_context->base_path));

	httpd_handle_t server = NULL;
	httpd_config_t config = HTTPD_DEFAULT_CONFIG();
	/* Was exactly 20 with all 20 slots used, and httpd_register_uri_handler's
	 * return value is checked nowhere - so a 21st handler failed silently with
	 * ESP_ERR_HTTPD_HANDLERS_FULL and the endpoint simply 404'd. */
	config.max_uri_handlers = 32;
	config.stack_size = 1024 * 10;
	config.uri_match_fn = httpd_uri_match_wildcard;

	// Start the httpd server
	// ESP_ERROR_CHECK(httpd_start(&server, &config));
	REST_CHECK(httpd_start(&server, &config) == ESP_OK, "Start server failed", err_start);

	ESP_LOGI(TAG, "Starting server on port: '%d'", config.server_port);

	httpd_uri_t connect_url = {.uri = "/api/connect", .method = HTTP_POST, .handler = connect_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &connect_url);

	httpd_uri_t get_config_url = {.uri = "/api/config", .method = HTTP_GET, .handler = config_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &get_config_url);

	////////LED
	httpd_uri_t get_led_color_url = {.uri = "/api/led", .method = HTTP_GET, .handler = get_keyboard_led_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &get_led_color_url);

	httpd_uri_t change_led_color_url = {.uri = "/api/led", .method = HTTP_POST, .handler = change_keyboard_led_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &change_led_color_url);
	httpd_uri_t change_led_color_url__ = {.uri = "/api/led", .method = HTTP_OPTIONS, .handler = options_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &change_led_color_url__);

	///////LAYERS

	httpd_uri_t get_layer_url = {.uri = "/api/layers", .method = HTTP_GET, .handler = get_layer_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &get_layer_url);
	httpd_uri_t get_layerName_url = {.uri = "/api/layers/layer_names", .method = HTTP_GET, .handler = get_layerName_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &get_layerName_url);
	httpd_uri_t delete_layer_url = {.uri = "/api/layers", .method = HTTP_DELETE, .handler = delete_layer_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &delete_layer_url);
	httpd_uri_t create_layer_url = {.uri = "/api/layers", .method = HTTP_POST, .handler = create_layer_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &create_layer_url);
	httpd_uri_t layer_options_url = {.uri = "/api/layers", .method = HTTP_OPTIONS, .handler = options_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &layer_options_url);

	httpd_uri_t update_layer_url = {.uri = "/api/layers", .method = HTTP_PUT, .handler = update_layer_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &update_layer_url);

	httpd_uri_t restore_default_layer_url = {.uri = "/api/layers/restore", .method = HTTP_PUT, .handler = restore_default_layer_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &restore_default_layer_url);
	httpd_uri_t layer_restore_options_url = {.uri = "/api/layers/restore", .method = HTTP_OPTIONS, .handler = options_restore_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &layer_restore_options_url);

	// MACROS
	httpd_uri_t get_macros_url = {.uri = "/api/macros", .method = HTTP_GET, .handler = get_macros_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &get_macros_url);
	httpd_uri_t create_macro_url = {.uri = "/api/macros", .method = HTTP_POST, .handler = create_macro_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &create_macro_url);
	httpd_uri_t update_macro_url = {.uri = "/api/macros", .method = HTTP_PUT, .handler = update_macro_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &update_macro_url);
	httpd_uri_t option_macros_url = {.uri = "/api/macros", .method = HTTP_OPTIONS, .handler = options_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &option_macros_url);
	httpd_uri_t restore_all_macro_url = {.uri = "/api/macros/restore", .method = HTTP_POST, .handler = restore_default_macro_url_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &restore_all_macro_url);

	/* Must be registered before the wildcard catch-all below, which is matched
	 * with httpd_uri_match_wildcard and would otherwise shadow any new GET
	 * subpath. That is why /api/layers/layer_names works and a later-registered
	 * GET would not. */
	httpd_uri_t get_active_layer_url = {.uri = "/api/layers/active", .method = HTTP_GET, .handler = get_active_layer_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &get_active_layer_url);
	httpd_uri_t set_active_layer_url = {.uri = "/api/layers/active", .method = HTTP_PUT, .handler = set_active_layer_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &set_active_layer_url);
	httpd_uri_t option_active_layer_url = {.uri = "/api/layers/active", .method = HTTP_OPTIONS, .handler = options_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &option_active_layer_url);

	httpd_uri_t get_proximity_url = {.uri = "/api/proximity", .method = HTTP_GET, .handler = get_proximity_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &get_proximity_url);
	httpd_uri_t set_proximity_url = {.uri = "/api/proximity", .method = HTTP_POST, .handler = set_proximity_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &set_proximity_url);
	httpd_uri_t option_proximity_url = {.uri = "/api/proximity", .method = HTTP_OPTIONS, .handler = options_handler, .user_ctx = NULL};
	httpd_register_uri_handler(server, &option_proximity_url);

	/* URI handler for getting web server files */
	httpd_uri_t common_get_uri = {
		.uri = "/*",
		//.uri = "/esp-portal/*",
		.method = HTTP_GET,
		.handler = rest_common_get_handler,
		.user_ctx = rest_context};
	httpd_register_uri_handler(server, &common_get_uri);

	return server;
err_start:
	free(rest_context);
err:
	return NULL;
}
/**
 * @brief
 *
 * @param server
 */
void stop_webserver(httpd_handle_t server)
{
	// Stop the httpd server
	httpd_stop(server);
}
