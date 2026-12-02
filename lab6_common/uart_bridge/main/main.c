/**
 * @file main.c
 * @brief UART-to-USB bridge: turns an ESP32-S3-BOX-3 (on the DOCK) into a
 *        USB-to-UART adapter for reading the UART0 console of another board.
 *
 * Wiring (header J5 of both DOCKs):
 *
 *     Target board (UART0)        Bridge board (this firmware)
 *     GPIO43 (U0TXD)   -------->  GPIO11 (UART1 RX)
 *     GPIO44 (U0RXD)   <--------  GPIO12 (UART1 TX)
 *     GND              ---------  GND
 *
 * Do not connect the 3V3 pins: each board is powered by its own USB port.
 * Everything received on GPIO11 is sent to the computer over the USB-C port
 * of the bridge board, and everything received from the computer is sent out
 * on GPIO12.
 */

#include <stdint.h>

#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define BRIDGE_UART UART_NUM_1
#define BRIDGE_RX_PIN 11 // connect to the TX pin (GPIO43) of the target
#define BRIDGE_TX_PIN 12 // connect to the RX pin (GPIO44) of the target
#define BRIDGE_BAUD 115200
#define BUF_SIZE 1024

// Target -> computer
static void uart_to_usb_task(void *arg) {
    static uint8_t buf[BUF_SIZE];
    while (true) {
        int len = uart_read_bytes(BRIDGE_UART, buf, sizeof(buf), pdMS_TO_TICKS(10));
        if (len > 0) {
            // Drop the data if no computer reads it, instead of blocking
            usb_serial_jtag_write_bytes(buf, len, pdMS_TO_TICKS(50));
        }
    }
}

// Computer -> target
static void usb_to_uart_task(void *arg) {
    static uint8_t buf[BUF_SIZE];
    while (true) {
        int len = usb_serial_jtag_read_bytes(buf, sizeof(buf), pdMS_TO_TICKS(10));
        if (len > 0) {
            uart_write_bytes(BRIDGE_UART, buf, len);
        }
    }
}

void app_main(void) {
    usb_serial_jtag_driver_config_t usb_config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb_config.tx_buffer_size = 4096;
    // The computer sends faster than the UART can transmit, and the driver drops
    // data when this buffer is full. When flashing, esptool sends one block of up
    // to 16 kB (up to 32 kB after SLIP encoding) and waits for the answer, so the
    // buffer must hold a whole block.
    usb_config.rx_buffer_size = 64 * 1024;
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb_config));

    uart_config_t uart_config = {
        .baud_rate = BRIDGE_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(BRIDGE_UART, 8192, 4096, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(BRIDGE_UART, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(BRIDGE_UART, BRIDGE_TX_PIN, BRIDGE_RX_PIN, UART_PIN_NO_CHANGE,
                                 UART_PIN_NO_CHANGE));

    xTaskCreate(uart_to_usb_task, "uart_to_usb", 4096, NULL, 10, NULL);
    xTaskCreate(usb_to_uart_task, "usb_to_uart", 4096, NULL, 10, NULL);
}
