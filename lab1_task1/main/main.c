#include <driver/gpio.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdbool.h>
#include <stdio.h>
#include "pin_config.h"

#define LED1 LED_PIN0
#define LED2 LED_PIN1

static volatile bool led1_on = false; 
static volatile bool led2_on = false; 

static void your_interupt_function1(void* arg) {
    // do something here
    led1_on = !led1_on;
    gpio_set_level(LED1, led1_on);
}
static void your_interupt_function2(void* arg) {
    // do something here
    led2_on = !led2_on;
    gpio_set_level(LED2, led2_on);
}

void app_main() {
    // Create a timer
    gpio_config_t io_conf1 = {
        .pin_bit_mask = (1ULL << LED1),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_conf1);
    gpio_config_t io_conf2 = {
        .pin_bit_mask = (1ULL << LED2),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io_conf2);

    esp_timer_create_args_t timer1_args = {
        .callback = &your_interupt_function1,
        .name = "timer1",
    };
    esp_timer_create_args_t timer2_args = {
        .callback = &your_interupt_function2,
        .name = "timer2",
    };
    esp_timer_handle_t timer1;
    esp_timer_handle_t timer2;
    esp_timer_create(&timer1_args, &timer1);
    esp_timer_start_periodic(timer1, 500*1000);
    esp_timer_create(&timer2_args, &timer2);
    esp_timer_start_periodic(timer2, 1000*1000);

    // make sure to release the resources at the end
    // esp_timer_stop(timer);
    // esp_timer_delete(timer);
}  
