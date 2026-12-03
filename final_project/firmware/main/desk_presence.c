#include "desk_presence.h"
#include "desk_ui.h"
#include "desk_companion.h"
#include "presence_policy.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "desk_presence";
#if CONFIG_DESK_PRESENCE_ENABLE
static portMUX_TYPE s_snapshot_lock = portMUX_INITIALIZER_UNLOCKED;
static enum { PIR_ERROR, PIR_WARMUP, PIR_READY } s_status = PIR_ERROR;
static bool s_motion;
static int64_t s_last_motion_ms = -1, s_last_sample_ms;

static void report_sample(bool ready, bool motion, int64_t now)
{
    portENTER_CRITICAL(&s_snapshot_lock);
    s_status = ready ? PIR_READY : PIR_WARMUP;
    s_motion = ready && motion;
    s_last_sample_ms = now;
    if (s_motion) s_last_motion_ms = now;
    portEXIT_CRITICAL(&s_snapshot_lock);
}

static void report_error(void)
{
    portENTER_CRITICAL(&s_snapshot_lock);
    s_status = PIR_ERROR;
    s_motion = false;
    portEXIT_CRITICAL(&s_snapshot_lock);
}

static void presence_task(void *unused)
{
    desk_presence_policy_t policy;
    desk_presence_policy_init(&policy, esp_timer_get_time() / 1000,
        gpio_get_level(GPIO_NUM_18) != 0,
        (uint64_t)CONFIG_DESK_PRESENCE_WARMUP_SECONDS * 1000,
        (uint64_t)CONFIG_DESK_PRESENCE_COOLDOWN_SECONDS * 1000);
    bool was_ready = false, was_motion = false;
    while (true) {
        uint64_t now = esp_timer_get_time() / 1000;
        bool arrival = desk_presence_policy_step(&policy, now, gpio_get_level(GPIO_NUM_18) != 0);
        report_sample(policy.ready, policy.motion, now);
        if (policy.ready && !was_ready) {
            ESP_LOGI(TAG, "PIR READY: wait for two quiet seconds, then approach the sensor");
            was_ready = true;
        }
        if (policy.ready) {
            if (policy.motion != was_motion) {
                ESP_LOGI(TAG, "PIR SIGNAL: %s", policy.motion ? "motion" : "quiet");
                was_motion = policy.motion;
            }
            if (arrival) {
                ESP_LOGI(TAG, "MOTION DETECTED: arrival wake; microphone remains push-to-talk");
                desk_companion_event("arrival");
                if(!strcmp(desk_ui_activity(),"sleeping")) desk_companion_cue("curious");
            }
            esp_err_t err = desk_ui_presence_tick(policy.motion, arrival,
                                                  CONFIG_DESK_PRESENCE_IDLE_SECONDS);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Presence display update failed: %s; stopping presence task", esp_err_to_name(err));
                report_error();
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    vTaskDelete(NULL);
}
#endif

desk_presence_snapshot_t desk_presence_snapshot(void)
{
    desk_presence_snapshot_t snapshot = {.state = "disabled", .last_motion_age_ms = -1};
#if CONFIG_DESK_PRESENCE_ENABLE
    portENTER_CRITICAL(&s_snapshot_lock);
    int status = s_status;
    bool motion = s_motion;
    int64_t last_motion = s_last_motion_ms, last_sample = s_last_sample_ms;
    portEXIT_CRITICAL(&s_snapshot_lock);
    int64_t now = esp_timer_get_time() / 1000;
    if (status != PIR_ERROR && now - last_sample > 5000) status = PIR_ERROR;
    snapshot.state = status == PIR_READY ? "ready" : status == PIR_WARMUP ? "warming_up" : "error";
    if (status == PIR_READY) {
        snapshot.motion = motion;
        snapshot.last_motion_age_ms = last_motion < 0 ? -1 : now - last_motion;
    }
#endif
    return snapshot;
}

esp_err_t desk_presence_start(void)
{
#if CONFIG_DESK_PRESENCE_ENABLE
    // Unit PIR: white DOUT is active-high. PORT.C white is GPIO18; yellow
    // GPIO17 is unused. Shared supply initialization is idempotent.
    const gpio_config_t config = {.pin_bit_mask = 1ULL << GPIO_NUM_18,
        .mode = GPIO_MODE_INPUT, .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE, .intr_type = GPIO_INTR_DISABLE};
    esp_err_t err = gpio_config(&config);
    if (err != ESP_OK) return err;
    err = desk_ui_enable_port_power();
    if (err != ESP_OK) return err;
    report_sample(false, false, esp_timer_get_time() / 1000);
    if (xTaskCreate(presence_task, "desk_presence", 4096, NULL, 3, NULL) != pdPASS) {
        report_error();
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "PIR STARTED: PORT.C GPIO18 (white), warmup=%ds, cooldown=%ds, face sleep=%ds",
        CONFIG_DESK_PRESENCE_WARMUP_SECONDS, CONFIG_DESK_PRESENCE_COOLDOWN_SECONDS,
        CONFIG_DESK_PRESENCE_IDLE_SECONDS);
#else
    ESP_LOGI(TAG, "PIR presence wake disabled");
#endif
    return ESP_OK;
}
