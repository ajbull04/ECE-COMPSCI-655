#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/gpio.h>
#include "pin_config.h"

#define LED_PIN LED_PIN0

void app_main() {
    // Configure the LED pin
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LED_PIN),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_conf);

    while (1) {
        // S
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(50);

        // O 
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(100);
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(100);
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(100);

        // S 
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 0);
        vTaskDelay(50);
        gpio_set_level(LED_PIN, 1);
        vTaskDelay(50);
    

    }
}