#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pin_config.h"

#define LED LED_PIN0
#define BUZZ BUZZER_PIN0
#define BUTTON BUTTON_PIN0
static volatile int64_t last_isr_us = 0; 
esp_timer_handle_t timer;
static volatile bool led_on = false; 
static volatile int mode = 0;

static void your_interupt_function(void* arg) {
    // do something here
    led_on = !led_on;
    gpio_set_level(LED, led_on);
}

static void IRAM_ATTR button_isr(void *arg) {
  int64_t now = esp_timer_get_time();
  if (now - last_isr_us < 50000) {
    return;
  }
  last_isr_us = now;
  gpio_set_level(BUZZ, gpio_get_level(BUTTON));
  if(!gpio_get_level(BUTTON)){
    mode+=1;
    if (mode % 4 == 1){
      esp_timer_start_periodic(timer, 1000*1000);
    } else if(mode % 4 == 2){
      esp_timer_stop(timer);
      esp_timer_start_periodic(timer, 500*1000);
    } else if (mode % 4 == 3){
      esp_timer_stop(timer);
      esp_timer_start_periodic(timer, 250*1000);
    } else{
      esp_timer_stop(timer);
    }
  }
}

void app_main() {
  // Write your code her
  gpio_config_t io_conf1 = {
        .pin_bit_mask = (1ULL << LED),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_conf1);
    gpio_config_t io_conf3 = {
        .pin_bit_mask = (1ULL << BUZZ),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_conf3);
    gpio_config_t io_conf2 = {
        .pin_bit_mask = (1ULL << BUTTON),
        .mode = GPIO_MODE_INPUT,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    gpio_config(&io_conf2);
    esp_timer_create_args_t timer_args = {
        .callback = &your_interupt_function,
        .name = "timer1",
    };
    esp_timer_create(&timer_args, &timer);

    // Install ISR with default config
    gpio_install_isr_service(0);
    // Tie ISR handler to specific GPIO pin
    gpio_isr_handler_add(BUTTON, button_isr, (void*) BUTTON);   


}
