/**
 * @file target_serial.c
 * @brief See target_serial.h
 */
#include "target_serial.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "agent_mode.h"
#include "keyboard_config.h"

static const char *TAG = "target_serial";

#define PORT UART_NUM_0
#define UART_RX_BUFFER 1024
#define WAITING_BYTES 2048 // what the Wi-Fi task has not sent yet

static StreamBufferHandle_t waiting;

static void target_serial_task(void *arg)
{
	uint8_t buffer[128];

	while (true)
	{
		const int n = uart_read_bytes(PORT, buffer, sizeof(buffer), pdMS_TO_TICKS(20));

		if (n > 0 && agent_control_active())
		{
			// When the computer writes faster than Wi-Fi sends, the rest is lost
			xStreamBufferSend(waiting, buffer, n, 0);
		}
	}
}

void target_serial_init(void)
{
	if (waiting != NULL)
	{
		return;
	}
	// The baud rate, pins and log output stay as the console set them up
	esp_err_t result = uart_driver_install(PORT, UART_RX_BUFFER, 0, 0, NULL, 0);

	if (result != ESP_OK)
	{
		ESP_LOGE(TAG, "UART0 driver: %s", esp_err_to_name(result));
		return;
	}
	waiting = xStreamBufferCreate(WAITING_BYTES, 1);
	if (waiting == NULL || xTaskCreate(target_serial_task, "target serial", MEM_TARGET_SERIAL_TASK, NULL,
									   PRIOR_TARGET_SERIAL_TASK, NULL) != pdPASS)
	{
		ESP_LOGE(TAG, "no memory");
	}
}

size_t target_serial_take(uint8_t *out, size_t max)
{
	return waiting != NULL ? xStreamBufferReceive(waiting, out, max, 0) : 0;
}

void target_serial_clear(void)
{
	if (waiting != NULL)
	{
		xStreamBufferReset(waiting);
	}
}
