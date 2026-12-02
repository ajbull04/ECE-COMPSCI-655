#include "alarm_link.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "desk_audio.h"
#include "desk_tls.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "network.h"

static const char *TAG = "desk_alarm";
static atomic_int s_result; // 0=pending, 1=played, -1=playback failed

void desk_alarm_complete(bool played)
{
    atomic_store(&s_result, played ? 1 : -1);
}

static esp_err_t request(const char *url, esp_http_client_method_t method, char *body, size_t capacity)
{
    if (!desk_network_connected() || !desk_tls_clock_ready() || !desk_tls_certificate() ||
        strncmp(url, "https://", 8) != 0) return ESP_ERR_INVALID_STATE;
    const size_t token_length = strlen(CONFIG_DESK_DEVICE_TOKEN);
    if (token_length < 24 || token_length > 128 || strpbrk(CONFIG_DESK_DEVICE_TOKEN, "\r\n")) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_http_client_config_t config = {
        .url = url, .method = method, .cert_pem = desk_tls_certificate(),
        .timeout_ms = 4000, .disable_auto_redirect = true,
        .buffer_size = 1024, .buffer_size_tx = 1024,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_ERR_NO_MEM;
    esp_err_t result = ESP_FAIL;
    char authorization[160];
    snprintf(authorization, sizeof(authorization), "Bearer %s", CONFIG_DESK_DEVICE_TOKEN);
    if (esp_http_client_set_header(client, "Authorization", authorization) != ESP_OK ||
        esp_http_client_open(client, 0) != ESP_OK || esp_http_client_fetch_headers(client) < 0) goto cleanup;
    if (esp_http_client_get_status_code(client) != 200) goto cleanup;
    int64_t length = esp_http_client_get_content_length(client);
    if (length <= 0 || length >= capacity) goto cleanup;
    size_t received = 0;
    while (received < (size_t)length) {
        int count = esp_http_client_read(client, body + received, length - received);
        if (count <= 0) goto cleanup;
        received += count;
    }
    body[received] = '\0';
    if (esp_http_client_is_complete_data_received(client)) result = ESP_OK;
cleanup:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return result;
}

static bool valid_id(const char *id)
{
    if (!id || strlen(id) != 36) return false;
    for (size_t i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (id[i] != '-') return false;
        } else if (!strchr("0123456789abcdef", id[i])) return false;
    }
    return true;
}

static void alarm_task(void *unused)
{
    char pending[37] = {0};
    unsigned failures = 0;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        // This task never touches audio codecs. The audio worker owns playback.
        if (!desk_network_connected() || !desk_audio_idle()) continue;
        char body[128];
        if (pending[0]) {
            int result = atomic_load(&s_result);
            if (result == 0) continue;
            if (result < 0) {
                pending[0] = '\0'; // Leave unacknowledged on Pi for a later retry.
                continue;
            }
            char url[256];
            // Paired base URL has no trailing slash.
            int size = snprintf(url, sizeof(url), "%s/%s/ack", CONFIG_DESK_PI_ALARMS_URL, pending);
            if (size <= 0 || size >= sizeof(url)) continue;
            if (request(url, HTTP_METHOD_POST, body, sizeof(body)) == ESP_OK) {
                ESP_LOGI(TAG, "ALARM ACK SENT: %s", pending);
                pending[0] = '\0';
                failures = 0;
            } else if (++failures % 15 == 1) {
                ESP_LOGW(TAG, "Alarm played; acknowledgment pending (will retry without replay)");
            }
            continue;
        }
        char url[256];
        int size = snprintf(url, sizeof(url), "%s/next", CONFIG_DESK_PI_ALARMS_URL);
        if (size <= 0 || size >= sizeof(url)) continue;
        if (request(url, HTTP_METHOD_GET, body, sizeof(body)) != ESP_OK) {
            if (++failures % 15 == 1) ESP_LOGW(TAG, "Alarm poll failed; check Pi HTTPS server");
            continue;
        }
        failures = 0;
        cJSON *json = cJSON_Parse(body);
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(json, "alarm_id");
        if (cJSON_IsString(id) && valid_id(id->valuestring)) {
            atomic_store(&s_result, 0);
            if (desk_audio_request_alarm()) {
                memcpy(pending, id->valuestring, sizeof(pending));
                ESP_LOGI(TAG, "ALARM RECEIVED: %s", pending);
            }
        }
        cJSON_Delete(json);
    }
}

esp_err_t desk_alarm_start(void)
{
    return xTaskCreate(alarm_task, "desk_alarm", 12288, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
