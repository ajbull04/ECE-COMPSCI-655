#include <inttypes.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "network.h"
#include "desk_ui.h"
#include "device_link.h"
#include "desk_audio.h"
#include "desk_tls.h"
#include "alarm_link.h"
#include "lamp_servo.h"
#include "head_motion.h"
#include "desk_presence.h"
#include "desk_companion.h"
#include "desk_nfc.h"

static const char *TAG = "desk_assistant";

void app_main(void)
{
    desk_tls_init_clock();
    uint8_t wifi_mac[6];
    ESP_ERROR_CHECK(esp_read_mac(wifi_mac, ESP_MAC_WIFI_STA));

    ESP_LOGI(TAG, "Desk assistant native ESP-IDF firmware started");
    ESP_LOGI(TAG, "ESP-IDF version: %s", esp_get_idf_version());
    ESP_LOGI(TAG, "Wi-Fi station MAC: %02x:%02x:%02x:%02x:%02x:%02x",
             wifi_mac[0], wifi_mac[1], wifi_mac[2],
             wifi_mac[3], wifi_mac[4], wifi_mac[5]);
    ESP_LOGI(TAG, "Native desk assistant: camera and head motion follow their configured modes");
#if CONFIG_DESK_UI_ENABLE
    esp_err_t ui_error = desk_ui_start();
    if (ui_error != ESP_OK) {
        ESP_LOGE(TAG, "Local UI initialization failed: %s; network test will continue", esp_err_to_name(ui_error));
    }
#endif
#if CONFIG_DESK_AUDIO_TEST_ENABLE
    esp_err_t audio_error = desk_audio_start();
    if (audio_error != ESP_OK) {
        ESP_LOGE(TAG, "Local audio initialization failed: %s", esp_err_to_name(audio_error));
        desk_ui_set_face("error");
    }
#endif
    desk_network_start();
#if CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
    esp_err_t lamp_error = desk_lamp_start();
    if (lamp_error != ESP_OK) ESP_LOGE(TAG, "Lamp servo initialization failed: %s", esp_err_to_name(lamp_error));
    esp_err_t head_error = desk_head_start();
    if (head_error != ESP_OK) ESP_LOGE(TAG, "Head unavailable: %s", esp_err_to_name(head_error));
    esp_err_t companion_error=desk_companion_start();
    if(companion_error!=ESP_OK) ESP_LOGE(TAG,"Companion unavailable: %s",esp_err_to_name(companion_error));
    esp_err_t nfc_error=desk_nfc_start();
    if(nfc_error!=ESP_OK) ESP_LOGW(TAG,"NFC unavailable: %s",esp_err_to_name(nfc_error));
    esp_err_t presence_error = desk_presence_start();
    if (presence_error != ESP_OK) ESP_LOGE(TAG, "PIR unavailable: %s", esp_err_to_name(presence_error));
    if (audio_error == ESP_OK) {
        ESP_ERROR_CHECK(desk_alarm_start());
    }
#endif
#if CONFIG_DESK_DEVICE_LINK_ENABLE && !CONFIG_DESK_AUDIO_TEST_ENABLE
    esp_err_t link_error = desk_link_start();
    if (link_error != ESP_OK) {
        ESP_LOGE(TAG, "Backend link startup failed: %s", esp_err_to_name(link_error));
    }
#endif

    uint32_t heartbeat = 0;
    bool was_connected = false;
    TickType_t last_probe = 0;
    while (true) {
        desk_network_retry();
        bool connected = desk_network_connected();
        TickType_t now = xTaskGetTickCount();
        if (connected && (!was_connected || now - last_probe >= pdMS_TO_TICKS(30000))) {
            desk_probe_pi();
            last_probe = xTaskGetTickCount();
        }
        was_connected = connected;
        ESP_LOGI(TAG, "Firmware alive, heartbeat=%" PRIu32 ", free_heap=%" PRIu32,
                 heartbeat++, esp_get_free_heap_size());
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
