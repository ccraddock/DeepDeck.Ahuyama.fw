/**
 * @file target_serial.h
 * @brief What the computer on the USB cable writes to its serial port, for the
 *        computer paired over Wi-Fi
 *
 * The DeepDeck types on a computer over Bluetooth. If its USB cable is plugged
 * into that same computer, the CP2102N on the board is a serial port there
 * (/dev/ttyUSB0 on Linux) wired to UART0. A program on the computer typing the
 * commands can then have each one write its output to that port and read it
 * back: this passes it on as MSG_OUTPUT over wifi_link.
 *
 * Only while agent control is on. Anything arriving at other times is thrown
 * away, so that nothing written to the port before then is sent later.
 *
 * UART0 is also where the log goes, at CONFIG_ESP_CONSOLE_UART_BAUDRATE, and the
 * computer has to use the same speed: stty -F /dev/ttyUSB0 115200 raw -echo -hupcl
 */
#ifndef TARGET_SERIAL_H_
#define TARGET_SERIAL_H_

#include <stddef.h>
#include <stdint.h>

/** Message to the paired computer: 0x85, then the bytes as they came */
#define MSG_OUTPUT 0x85

/** Largest output message body, so a message stays under 255 bytes */
#define TARGET_SERIAL_CHUNK 200

/** Start reading UART0. Call once. */
void target_serial_init(void);

/** Take what has arrived, up to max bytes. Does not wait. @return bytes taken */
size_t target_serial_take(uint8_t *out, size_t max);

/** Drop what has arrived, for a new connection */
void target_serial_clear(void);

#endif
