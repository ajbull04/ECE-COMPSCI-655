#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <esp_timer.h>
#include <stdio.h>
#include "pin_config.h"

#define LED BUZZER_PIN0
#define BUTTON BUTTON_PIN0
static volatile int64_t last_isr_us = 0; 

static void IRAM_ATTR button_isr(void *arg) {
  int64_t now = esp_timer_get_time();
  if (now - last_isr_us < 50000) {
    return;
  }
  last_isr_us = now;
  gpio_set_level(LED, gpio_get_level(BUTTON));
}

void app_main() {
  // Write your code her
  gpio_config_t io_conf1 = {
        .pin_bit_mask = (1ULL << LED),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_conf1);
    gpio_config_t io_conf2 = {
        .pin_bit_mask = (1ULL << BUTTON),
        .mode = GPIO_MODE_INPUT,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    gpio_config(&io_conf2);

    // Install ISR with default config
    gpio_install_isr_service(0);
    // Tie ISR handler to specific GPIO pin
    gpio_isr_handler_add(BUTTON, button_isr, (void*) BUTTON);   


}
