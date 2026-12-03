// External Servo Kit 180 on PORT.B: yellow signal=GPIO9. No Arduino.
#include "lamp_servo.h"
#include "desk_ui.h"

#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "desk_lamp";
static bool s_ready;

#if CONFIG_DESK_LAMP_SERVO_ENABLE
#define SERVO_TIMER LEDC_TIMER_1
#define SERVO_CHANNEL LEDC_CHANNEL_2
#define SERVO_MODE LEDC_LOW_SPEED_MODE

static bool valid_angle(int angle)
{
    return angle >= CONFIG_DESK_LAMP_MIN_ANGLE && angle <= CONFIG_DESK_LAMP_MAX_ANGLE;
}

static esp_err_t move(int angle, int hold_ms)
{
    if (!valid_angle(angle)) return ESP_ERR_INVALID_ARG;
    // Manufacturer: 50 Hz, 500..2500 us across 0..180 degrees.
    uint32_t pulse_us = 500 + (2000 * angle + 90) / 180;
    uint32_t duty = (pulse_us * 16384UL + 10000) / 20000;
    ESP_RETURN_ON_ERROR(ledc_set_duty(SERVO_MODE, SERVO_CHANNEL, duty), TAG, "Set servo duty failed");
    ESP_RETURN_ON_ERROR(ledc_update_duty(SERVO_MODE, SERVO_CHANNEL), TAG, "Update servo PWM failed");
    ESP_LOGI(TAG, "SERVO PWM: GPIO9 frequency=%lu Hz pulse=%lu us duty=%lu (driver values, not measured output)",
             (unsigned long)ledc_get_freq(SERVO_MODE, SERVO_TIMER),
             (unsigned long)pulse_us, (unsigned long)ledc_get_duty(SERVO_MODE, SERVO_CHANNEL));
    vTaskDelay(pdMS_TO_TICKS(hold_ms));
    return ESP_OK;
}

static esp_err_t release(esp_err_t result)
{
    // Stop holding torque after a bounded move; don't keep pressing the switch.
    esp_err_t stopped = ledc_stop(SERVO_MODE, SERVO_CHANNEL, 0);
    return result == ESP_OK ? stopped : result;
}
#endif

esp_err_t desk_lamp_start(void)
{
#if CONFIG_DESK_LAMP_SERVO_ENABLE
    if (CONFIG_DESK_LAMP_MIN_ANGLE >= CONFIG_DESK_LAMP_MAX_ANGLE ||
#if !CONFIG_DESK_LAMP_DIRECT
        !valid_angle(CONFIG_DESK_LAMP_REST_ANGLE) ||
#endif
        CONFIG_DESK_LAMP_ON_ANGLE == CONFIG_DESK_LAMP_OFF_ANGLE ||
        !valid_angle(CONFIG_DESK_LAMP_ON_ANGLE) ||
        !valid_angle(CONFIG_DESK_LAMP_OFF_ANGLE)) return ESP_ERR_INVALID_ARG;
    const ledc_timer_config_t timer = {
        .speed_mode = SERVO_MODE, .timer_num = SERVO_TIMER,
        .duty_resolution = LEDC_TIMER_14_BIT, .freq_hz = 50, .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "Servo timer configuration failed");
    const ledc_channel_config_t channel = {
        .gpio_num = 9, .speed_mode = SERVO_MODE, .channel = SERVO_CHANNEL,
        .timer_sel = SERVO_TIMER, .intr_type = LEDC_INTR_DISABLE, .duty = 0, .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel), TAG, "Servo pin configuration failed");
    // Configure a quiet PWM output before applying power. Don't advertise servo
    // readiness when the board's external-power setup failed.
    ESP_RETURN_ON_ERROR(desk_ui_enable_port_power(), TAG, "Grove power enable failed");
    s_ready = true;
    ESP_LOGI(TAG, "SERVO READY: PORT.B GPIO9, 50 Hz, motion bounds %d..%d degrees; calibrated=%s",
             CONFIG_DESK_LAMP_MIN_ANGLE, CONFIG_DESK_LAMP_MAX_ANGLE,
             desk_lamp_calibrated() ? "yes" : "no");
    ESP_LOGI(TAG, "No boot PWM movement command; shared Grove bus power enabled");
    esp_err_t power_info = desk_ui_log_port_power();
    if (power_info != ESP_OK) ESP_LOGW(TAG, "Port power diagnostic unavailable: %s", esp_err_to_name(power_info));
#else
    ESP_LOGI(TAG, "External lamp servo disabled; enable test mode before calibration");
#endif
    return ESP_OK;
}

bool desk_lamp_enabled(void)
{
    return s_ready;
}

bool desk_lamp_calibrated(void)
{
#if CONFIG_DESK_LAMP_SERVO_ENABLE && CONFIG_DESK_LAMP_CALIBRATED
    return s_ready;
#else
    return false;
#endif
}

esp_err_t desk_lamp_test(int angle)
{
#if CONFIG_DESK_LAMP_SERVO_ENABLE
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    ESP_LOGI(TAG, "SERVO TEST: requested angle=%d", angle);
    esp_err_t power_info = desk_ui_log_port_power();
    if (power_info != ESP_OK) ESP_LOGW(TAG, "Port power diagnostic unavailable: %s", esp_err_to_name(power_info));
    esp_err_t result = release(move(angle, 600));
    ESP_LOGI(TAG, "SERVO TEST %s", result == ESP_OK ? "COMPLETE" : "FAILED");
    return result;
#else
    return ESP_ERR_INVALID_STATE;
#endif
}

esp_err_t desk_lamp_set(bool on)
{
#if CONFIG_DESK_LAMP_SERVO_ENABLE
    if (!desk_lamp_calibrated()) return ESP_ERR_INVALID_STATE;
    int target = on ? CONFIG_DESK_LAMP_ON_ANGLE : CONFIG_DESK_LAMP_OFF_ANGLE;
#if CONFIG_DESK_LAMP_DIRECT
    ESP_LOGI(TAG, "LAMP ENDPOINT: requested=%s target=%d; no rest movement", on ? "on" : "off",target);
    esp_err_t result = move(target,600);
#else
    ESP_LOGI(TAG, "LAMP PRESS: requested=%s target=%d rest=%d", on ? "on" : "off",
             target, CONFIG_DESK_LAMP_REST_ANGLE);
    esp_err_t result = move(CONFIG_DESK_LAMP_REST_ANGLE, 300);
    if (result == ESP_OK) result = move(target, 400);
    if (result == ESP_OK) result = move(CONFIG_DESK_LAMP_REST_ANGLE, 300);
#endif
    result = release(result);
    ESP_LOGI(TAG, "LAMP ACTION %s; lamp power is not sensed", result == ESP_OK ? "COMPLETE" : "FAILED");
    return result;
#else
    return ESP_ERR_INVALID_STATE;
#endif
}
