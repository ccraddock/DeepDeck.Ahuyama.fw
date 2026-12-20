/**
 * @file wifi_link.c
 * @brief See wifi_link.h
 */
#include "wifi_link.h"
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/ssl.h"
#include "mbedtls/ssl_ciphersuites.h"
#include "mdns.h"
#include "nvs.h"

#include "agent_mode.h"
#include "keyboard_config.h"
#include "target_serial.h"

static const char *TAG = "wifi_link";

#define KEY_LEN 32
#define COMPUTERS 4
#define HANDSHAKE_MS 5000
#define IDLE_MS 90000 // a computer that says nothing for this long is gone
#define PAIRING_MS 180000
#define RETRY_MAX_MS 60000
#define PAIRING_NAME "pair" // what a computer calls itself to use the code
#define CODE_CHARS 20

#define MSG_PAIRED 0x90 // number of the key, the key

typedef struct
{
	uint8_t used;
	uint8_t key[KEY_LEN];
} computer_t;

static volatile bool enabled = false;
static volatile bool running = false;
static volatile bool connected = false;
static bool has_network = false;
static char address[16];
static esp_netif_t *netif;
static TaskHandle_t task;

static computer_t computers[COMPUTERS];
static uint8_t pairing_key[KEY_LEN];
static volatile bool drop_client = false;
static volatile pairing_t pairing = PAIRING_OFF;
static uint32_t pairing_since;

static SemaphoreHandle_t lock; // keys and pairing

// Only the task below uses the connection, others leave their messages here
typedef struct
{
	uint8_t length;
	uint8_t data[7];
} reply_t;

static QueueHandle_t replies;
static volatile bool client_open = false;

static uint32_t now_ms(void)
{
	return esp_log_timestamp();
}

// ------------------ Settings ------------------------------------------------

static void save(const char *space, const char *name, const void *data, size_t size)
{
	nvs_handle_t nvs;

	if (nvs_open(space, NVS_READWRITE, &nvs) == ESP_OK)
	{
		if (nvs_set_blob(nvs, name, data, size) != ESP_OK || nvs_commit(nvs) != ESP_OK)
		{
			ESP_LOGE(TAG, "could not save %s", name);
		}
		nvs_close(nvs);
	}
}

static bool load_network(wifi_config_t *config)
{
	nvs_handle_t nvs;
	size_t ssid_size = sizeof(config->sta.ssid), password_size = sizeof(config->sta.password);
	bool found = false;

	memset(config, 0, sizeof(*config));
	// Where the web interface used to keep them
	if (nvs_open("wifiCreds", NVS_READONLY, &nvs) == ESP_OK)
	{
		char ssid[33], password[65];

		ssid_size = sizeof(ssid);
		password_size = sizeof(password);
		if (nvs_get_str(nvs, "ssid", ssid, &ssid_size) == ESP_OK && ssid_size > 1 &&
			nvs_get_str(nvs, "pass", password, &password_size) == ESP_OK)
		{
			memcpy(config->sta.ssid, ssid, ssid_size - 1);
			memcpy(config->sta.password, password, password_size - 1);
			config->sta.threshold.authmode = password_size > 1 ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
			config->sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
			found = true;
		}
		mbedtls_platform_zeroize(password, sizeof(password));
		nvs_close(nvs);
	}
	return found;
}

bool wifi_link_set_network(const char *ssid, const char *password)
{
	nvs_handle_t nvs;
	bool ok = false;

	if (strlen(ssid) == 0 || strlen(ssid) > 32 || strlen(password) > 64 ||
		nvs_open("wifiCreds", NVS_READWRITE, &nvs) != ESP_OK)
	{
		return false;
	}
	ok = nvs_set_str(nvs, "ssid", ssid) == ESP_OK && nvs_set_str(nvs, "pass", password) == ESP_OK && nvs_commit(nvs) == ESP_OK;
	nvs_close(nvs);
	if (ok && running)
	{
		wifi_config_t config;

		has_network = load_network(&config);
		esp_wifi_set_config(WIFI_IF_STA, &config);
		mbedtls_platform_zeroize(&config, sizeof(config));
		esp_wifi_disconnect(); // connects again with the new one
		esp_wifi_connect();
	}
	return ok;
}

// ------------------ Wi-Fi ---------------------------------------------------

static uint32_t retry_ms = 1000;
static uint32_t retry_at = 0; // 0 is not waiting

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
	{
		if (has_network)
		{
			esp_wifi_connect();
		}
	}
	else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
	{
		connected = false;
		if (has_network)
		{
			// The server task tries again later, less and less often
			retry_at = (now_ms() + retry_ms) | 1;
			retry_ms = retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : retry_ms * 2;
		}
		ESP_LOGI(TAG, "not connected, reason %d", ((wifi_event_sta_disconnected_t *)data)->reason);
	}
	else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
	{
		snprintf(address, sizeof(address), IPSTR, IP2STR(&((ip_event_got_ip_t *)data)->ip_info.ip));
		retry_ms = 1000;
		retry_at = 0;
		connected = true;
		ESP_LOGI(TAG, "connected, %lu bytes free", (unsigned long)esp_get_free_heap_size());
	}
}

static void check_retry(void)
{
	if (retry_at != 0 && (int32_t)(now_ms() - retry_at) >= 0)
	{
		retry_at = 0;
		esp_wifi_connect();
	}
}

static bool start_wifi(void)
{
	static bool prepared = false;
	wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
	wifi_config_t config;

	if (!prepared)
	{
		esp_netif_init();
		esp_event_loop_create_default();
		netif = esp_netif_create_default_wifi_sta();
		esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
		esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
		prepared = true;
	}
	if (esp_wifi_init(&init) != ESP_OK)
	{
		ESP_LOGE(TAG, "no memory for wifi");
		return false;
	}
	esp_wifi_set_storage(WIFI_STORAGE_RAM); // it is in NVS once already
	has_network = load_network(&config);
	esp_wifi_set_mode(WIFI_MODE_STA);
	esp_wifi_set_config(WIFI_IF_STA, &config);
	mbedtls_platform_zeroize(&config, sizeof(config));
	if (esp_wifi_start() != ESP_OK)
	{
		esp_wifi_deinit();
		return false;
	}
	if (mdns_init() == ESP_OK)
	{
		mdns_hostname_set("deepdeck");
		mdns_service_add("DeepDeck", "_deepdeck", "_tcp", WIFI_LINK_PORT, NULL, 0);
	}
	return true;
}

static void stop_wifi(void)
{
	mdns_free();
	has_network = false;
	retry_at = 0;
	esp_wifi_stop();
	esp_wifi_deinit();
	connected = false;
}

// ------------------ Pairing -------------------------------------------------

void wifi_link_pair(char code[WIFI_LINK_CODE_LEN + 1])
{
	// 32 of them, so 100 bits in all, and none that look alike
	static const char letters[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
	uint8_t random[CODE_CHARS];
	char plain[CODE_CHARS];
	int at = 0;

	esp_fill_random(random, sizeof(random));
	for (int i = 0; i < CODE_CHARS; i++)
	{
		plain[i] = letters[random[i] % 32];
		if (i > 0 && i % 4 == 0)
		{
			code[at++] = '-';
		}
		code[at++] = plain[i];
	}
	code[at] = '\0';

	xSemaphoreTake(lock, portMAX_DELAY);
	mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t *)"deepdeck pairing 1", 18,
					(const uint8_t *)plain, sizeof(plain), pairing_key);
	pairing = PAIRING_WAITING;
	pairing_since = now_ms();
	drop_client = true; // only one at a time, and this is for the new one
	xSemaphoreGive(lock);
	mbedtls_platform_zeroize(plain, sizeof(plain));
}

static void end_pairing(pairing_t how)
{
	mbedtls_platform_zeroize(pairing_key, sizeof(pairing_key));
	pairing = how;
}

static void expire_pairing(void)
{
	if (pairing == PAIRING_WAITING && now_ms() - pairing_since > PAIRING_MS)
	{
		xSemaphoreTake(lock, portMAX_DELAY);
		end_pairing(PAIRING_EXPIRED);
		xSemaphoreGive(lock);
	}
}

void wifi_link_stop_pairing(void)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	end_pairing(PAIRING_OFF);
	xSemaphoreGive(lock);
}

pairing_t wifi_link_pairing(void)
{
	return pairing;
}

int wifi_link_computers(void)
{
	int count = 0;

	for (int i = 0; i < COMPUTERS; i++)
	{
		count += computers[i].used;
	}
	return count;
}

bool wifi_link_full(void)
{
	return wifi_link_computers() == COMPUTERS;
}

void wifi_link_forget_computers(void)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	mbedtls_platform_zeroize(computers, sizeof(computers));
	save("wifi_link", "computers", computers, sizeof(computers));
	end_pairing(PAIRING_OFF);
	drop_client = true;
	xSemaphoreGive(lock);
}

// ------------------ TLS -----------------------------------------------------

static int tls_random(void *context, unsigned char *out, size_t length)
{
	esp_fill_random(out, length); // real randomness, because the radio is on
	return 0;
}

static int tls_send(void *context, const unsigned char *data, size_t length)
{
	const int n = send(*(int *)context, data, length, 0);

	return n >= 0 ? n : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

// Waits a little at most, so one task can do everything
static int tls_receive(void *context, unsigned char *data, size_t length)
{
	const int n = recv(*(int *)context, data, length, 0);

	if (n < 0)
	{
		return errno == EAGAIN || errno == EWOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
	}
	return n;
}

typedef struct
{
	int computer; // -1 for nobody
	bool with_code;
} who_t;

// The name is "pair", or the number of the computer's key
static int tls_find_key(void *context, mbedtls_ssl_context *ssl, const unsigned char *name, size_t length)
{
	who_t *who = context;
	int result = MBEDTLS_ERR_SSL_UNKNOWN_IDENTITY;

	who->computer = -1;
	who->with_code = false;
	xSemaphoreTake(lock, portMAX_DELAY);
	if (length == strlen(PAIRING_NAME) && memcmp(name, PAIRING_NAME, length) == 0)
	{
		if (pairing == PAIRING_WAITING && now_ms() - pairing_since <= PAIRING_MS)
		{
			who->with_code = true;
			result = mbedtls_ssl_set_hs_psk(ssl, pairing_key, KEY_LEN);
		}
	}
	else if (length == 1 && name[0] >= '0' && name[0] < '0' + COMPUTERS && computers[name[0] - '0'].used)
	{
		who->computer = name[0] - '0';
		result = mbedtls_ssl_set_hs_psk(ssl, computers[who->computer].key, KEY_LEN);
	}
	xSemaphoreGive(lock);
	return result;
}

static bool write_message(mbedtls_ssl_context *ssl, const uint8_t *data, uint8_t length)
{
	uint8_t out[1 + 255];
	const uint32_t started = now_ms();
	size_t done = 0;

	out[0] = length;
	memcpy(out + 1, data, length);
	while (done < length + 1u)
	{
		const int n = mbedtls_ssl_write(ssl, out + done, length + 1 - done);

		if (n > 0)
		{
			done += n;
		}
		else if ((n != MBEDTLS_ERR_SSL_WANT_WRITE && n != MBEDTLS_ERR_SSL_WANT_READ) || now_ms() - started > 2000)
		{
			return false;
		}
	}
	return true;
}

// Never waits: the keys are read by the task that sends "control is off"
void wifi_link_send(const uint8_t *data, uint16_t length)
{
	reply_t reply;

	if (client_open && length <= sizeof(reply.data))
	{
		reply.length = length;
		memcpy(reply.data, data, length);
		xQueueSend(replies, &reply, 0);
	}
}

// The code was right: give the computer a key of its own
static bool add_computer(mbedtls_ssl_context *ssl)
{
	uint8_t message[2 + KEY_LEN] = {MSG_PAIRED};
	int slot = 0;
	bool ok = false;

	xSemaphoreTake(lock, portMAX_DELAY);
	while (slot < COMPUTERS && computers[slot].used)
	{
		slot++;
	}
	// The code works once, also if this does not
	if (pairing == PAIRING_WAITING && slot < COMPUTERS)
	{
		esp_fill_random(computers[slot].key, KEY_LEN);
		message[1] = slot;
		memcpy(message + 2, computers[slot].key, KEY_LEN);
		ok = write_message(ssl, message, sizeof(message));
		if (ok)
		{
			computers[slot].used = 1;
			save("wifi_link", "computers", computers, sizeof(computers));
		}
		else
		{
			mbedtls_platform_zeroize(computers[slot].key, KEY_LEN);
		}
	}
	end_pairing(ok ? PAIRING_DONE : PAIRING_EXPIRED);
	xSemaphoreGive(lock);
	mbedtls_platform_zeroize(message, sizeof(message));
	ESP_LOGI(TAG, "pairing %s", ok ? "done" : "failed");
	return ok;
}

static void read_messages(mbedtls_ssl_context *ssl)
{
	uint8_t buffer[1 + 255];
	size_t have = 0;
	uint32_t last = now_ms();

	while (enabled && connected && !drop_client && now_ms() - last < IDLE_MS)
	{
		reply_t reply;

		while (xQueueReceive(replies, &reply, 0))
		{
			if (!write_message(ssl, reply.data, reply.length))
			{
				return;
			}
		}
#ifdef TARGET_SERIAL
		// What the computer on the USB cable wrote to its serial port
		static uint8_t output[1 + TARGET_SERIAL_CHUNK] = {MSG_OUTPUT};
		const size_t taken = target_serial_take(output + 1, TARGET_SERIAL_CHUNK);

		if (taken > 0 && !write_message(ssl, output, 1 + taken))
		{
			return;
		}
#endif
		// Returns after a moment if there is nothing, see serve()
		const int n = mbedtls_ssl_read(ssl, buffer + have, sizeof(buffer) - have);

		expire_pairing();
		if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE)
		{
			continue;
		}
		if (n <= 0)
		{
			break;
		}
		have += n;
		last = now_ms();
		while (have > 0 && have > buffer[0])
		{
			const size_t size = buffer[0] + 1u;

			agent_mode_remote(buffer + 1, buffer[0]);
			memmove(buffer, buffer + size, have - size);
			have -= size;
		}
	}
}

static void serve(int socket, const mbedtls_ssl_config *config, who_t *who)
{
	mbedtls_ssl_context ssl;
	const struct timeval wait = {.tv_usec = 20000};
	const struct timeval send_wait = {.tv_sec = 2};
	const int yes = 1;
	const uint32_t started = now_ms();
	int result;

	setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
	setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &send_wait, sizeof(send_wait));
	setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));

	mbedtls_ssl_init(&ssl);
	drop_client = false; // before the key is looked up, so forgetting it always counts
	who->computer = -1;
	who->with_code = false;
	result = mbedtls_ssl_setup(&ssl, config);
	if (result == 0)
	{
		mbedtls_ssl_set_bio(&ssl, &socket, tls_send, tls_receive, NULL);
		do
		{
			result = mbedtls_ssl_handshake(&ssl);
		} while ((result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE) &&
				 now_ms() - started < HANDSHAKE_MS);
	}
	if (result != 0)
	{
		ESP_LOGW(TAG, "refused a connection, -0x%x", -result);
		vTaskDelay(pdMS_TO_TICKS(500)); // no hurry for whoever is guessing
	}
	else if (!who->with_code || add_computer(&ssl))
	{
		ESP_LOGI(TAG, "computer connected, %lu bytes free, %lu at least", (unsigned long)esp_get_free_heap_size(),
				 (unsigned long)esp_get_minimum_free_heap_size());
		xQueueReset(replies);
#ifdef TARGET_SERIAL
		target_serial_clear();
#endif
		client_open = true;
		agent_mode_remote_hello();
		read_messages(&ssl);
		client_open = false;
		mbedtls_ssl_close_notify(&ssl);
		ESP_LOGI(TAG, "computer gone");
	}
	mbedtls_ssl_free(&ssl);
}

static int open_server(void)
{
	const struct sockaddr_in any = {.sin_family = AF_INET, .sin_port = htons(WIFI_LINK_PORT)};
	const int yes = 1;
	const int server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

	if (server >= 0)
	{
		setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
		if (bind(server, (const struct sockaddr *)&any, sizeof(any)) != 0 || listen(server, 1) != 0)
		{
			close(server);
			return -1;
		}
	}
	return server;
}

static void wifi_link_task(void *arg)
{
	static const int ciphers[] = {MBEDTLS_TLS_ECDHE_PSK_WITH_CHACHA20_POLY1305_SHA256, 0};
	static mbedtls_ssl_config config;
	static who_t who;

	mbedtls_ssl_config_init(&config);
	ESP_ERROR_CHECK(mbedtls_ssl_config_defaults(&config, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT));
	mbedtls_ssl_conf_min_tls_version(&config, MBEDTLS_SSL_VERSION_TLS1_2);
	mbedtls_ssl_conf_max_tls_version(&config, MBEDTLS_SSL_VERSION_TLS1_2);
	mbedtls_ssl_conf_ciphersuites(&config, ciphers);
	mbedtls_ssl_conf_rng(&config, tls_random, NULL);
	mbedtls_ssl_conf_psk_cb(&config, tls_find_key, &who);

	while (1)
	{
		if (!enabled)
		{
			ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
			continue;
		}
		if (!start_wifi())
		{
			enabled = false;
			continue;
		}
		running = true;
		const int server = open_server();

		while (enabled && server >= 0)
		{
			fd_set waiting;
			struct timeval half_second = {.tv_usec = 500000};

			check_retry();
			expire_pairing();
			FD_ZERO(&waiting);
			FD_SET(server, &waiting);
			if (select(server + 1, &waiting, NULL, NULL, &half_second) > 0)
			{
				const int socket = accept(server, NULL, NULL);

				if (socket >= 0)
				{
					serve(socket, &config, &who);
					close(socket);
				}
			}
		}
		if (server >= 0)
		{
			close(server);
		}
		running = false;
		stop_wifi();
		ESP_LOGI(TAG, "off, %lu bytes free", (unsigned long)esp_get_free_heap_size());
	}
}

// ------------------ For the menu --------------------------------------------

void wifi_link_enable(bool on)
{
	const uint8_t value = on;

	enabled = on;
	save("wifi_link", "on", &value, 1);
	if (on && task == NULL)
	{
		// Uses half of it, mostly for the elliptic curves
		xTaskCreate(wifi_link_task, "wifi link", 1024 * 6, NULL, 3, &task);
	}
	else if (task != NULL)
	{
		xTaskNotifyGive(task);
	}
}

bool wifi_link_enabled(void)
{
	return enabled;
}

bool wifi_link_connected(void)
{
	return connected;
}

void wifi_link_status(char *text, int size)
{
	snprintf(text, size, "%s", !enabled ? "Off" : connected ? address : running && !has_network ? "No network" : "Connecting");
}

void wifi_link_init(void)
{
	nvs_handle_t nvs;
	uint8_t on = 0;
	size_t size = sizeof(computers), on_size = 1;

	lock = xSemaphoreCreateMutex();
	replies = xQueueCreate(8, sizeof(reply_t));
#ifdef TARGET_SERIAL
	target_serial_init();
#endif
	if (nvs_open("wifi_link", NVS_READONLY, &nvs) == ESP_OK)
	{
		if (nvs_get_blob(nvs, "computers", computers, &size) != ESP_OK || size != sizeof(computers))
		{
			memset(computers, 0, sizeof(computers));
		}
		nvs_get_blob(nvs, "on", &on, &on_size);
		nvs_close(nvs);
	}
	if (on)
	{
		wifi_link_enable(true);
	}
}
