#include <inttypes.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "network.h"

static const char *TAG = "desk_assistant";

void app_main(void)
{
    uint8_t wifi_mac[6];
    ESP_ERROR_CHECK(esp_read_mac(wifi_mac, ESP_MAC_WIFI_STA));

    ESP_LOGI(TAG, "Desk assistant native ESP-IDF firmware started");
    ESP_LOGI(TAG, "ESP-IDF version: %s", esp_get_idf_version());
    ESP_LOGI(TAG, "Wi-Fi station MAC: %02x:%02x:%02x:%02x:%02x:%02x",
             wifi_mac[0], wifi_mac[1], wifi_mac[2],
             wifi_mac[3], wifi_mac[4], wifi_mac[5]);
    ESP_LOGI(TAG, "Network test: display, audio, camera and motors are not initialized");
    desk_network_start();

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
