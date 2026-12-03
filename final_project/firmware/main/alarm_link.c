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
#include "lamp_servo.h"
#include "desk_camera.h"
#include "head_motion.h"
#include "desk_presence.h"
#include "desk_companion.h"
#include <inttypes.h>
#include "esp_timer.h"

static const char *TAG = "desk_alarm";
static atomic_int s_result; // 0=pending, 1=played, -1=playback failed

void desk_alarm_complete(bool played)
{
    atomic_store(&s_result, played ? 1 : -1);
}

static esp_err_t request(const char *url, esp_http_client_method_t method, const char *payload, char *body, size_t capacity)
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
    if (esp_http_client_set_header(client, "Authorization", authorization) != ESP_OK) goto cleanup;
    if (payload && esp_http_client_set_header(client, "Content-Type", "application/json") != ESP_OK) goto cleanup;
    size_t payload_length = payload ? strlen(payload) : 0;
    if (esp_http_client_open(client, payload_length) != ESP_OK) goto cleanup;
    size_t sent = 0;
    while (sent < payload_length) {
        int count = esp_http_client_write(client, payload + sent, payload_length - sent);
        if (count <= 0) goto cleanup;
        sent += count;
    }
    if (esp_http_client_fetch_headers(client) < 0) goto cleanup;
    int status = esp_http_client_get_status_code(client);
    if (status == 404 || status == 409) {
        result = ESP_ERR_NOT_FOUND;
        goto cleanup;
    }
    if (status != 200) goto cleanup;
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

static void acknowledge_actuator(char *pending_id, const char *pending_ack)
{
    char url[256], body[128];
    int length = snprintf(url, sizeof(url), "%s/%s/ack", CONFIG_DESK_PI_ACTUATORS_URL, pending_id);
    if (length <= 0 || length >= sizeof(url)) return;
    esp_err_t result = request(url, HTTP_METHOD_POST, pending_ack, body, sizeof(body));
    if (result == ESP_OK || result == ESP_ERR_NOT_FOUND) {
        ESP_LOGI(TAG, "DEVICE ACK %s: %s; command will not be replayed",
                 result == ESP_OK ? "SENT" : "NO LONGER KNOWN BY PI", pending_id);
        pending_id[0] = '\0';
    }
}

static void service_actuator(char *pending_id, char *pending_ack)
{
    char url[256], body[1024];
    if (pending_id[0]) {
        acknowledge_actuator(pending_id, pending_ack);
        return;
    }
    int length = snprintf(url, sizeof(url), "%s/poll", CONFIG_DESK_PI_ACTUATORS_URL);
    if (length <= 0 || length >= sizeof(url)) return;
    desk_presence_snapshot_t presence = desk_presence_snapshot();
    bool presence_ready = strcmp(presence.state, "ready") == 0;
    char motion_age[32] = "null";
    if (presence_ready && presence.last_motion_age_ms >= 0)
        snprintf(motion_age, sizeof(motion_age), "%" PRId64, presence.last_motion_age_ms);
    char companion[1024]; uint32_t last_event=0;
    if(desk_companion_payload(companion,sizeof(companion),&last_event)<0) return;
    char capabilities[1536];
    length = snprintf(capabilities, sizeof(capabilities), "{\"servo_enabled\":%s,\"calibrated\":%s,\"camera_enabled\":%s,\"head_enabled\":%s,"
             "\"presence\":{\"state\":\"%s\",\"motion\":%s,\"last_motion_age_ms\":%s},\"companion\":%s}",
             desk_lamp_enabled() ? "true" : "false", desk_lamp_calibrated() ? "true" : "false",
             desk_camera_enabled() ? "true" : "false", desk_head_enabled() ? "true" : "false",
             presence.state, presence_ready ? (presence.motion ? "true" : "false") : "null", motion_age, companion);
    if (length <= 0 || length >= sizeof(capabilities)) return;
    int64_t poll_started=esp_timer_get_time()/1000;
    if (request(url, HTTP_METHOD_POST, capabilities, body, sizeof(body)) != ESP_OK) return;
    cJSON *json = cJSON_Parse(body);
    if(!json) return;
    desk_companion_ack_events(last_event);
    desk_companion_context(cJSON_GetObjectItemCaseSensitive(json,"companion"),esp_timer_get_time()/1000-poll_started);
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(json, "command_id");
    const cJSON *action = cJSON_GetObjectItemCaseSensitive(json, "action");
    if (!cJSON_IsString(id) || !valid_id(id->valuestring)) {
        cJSON_Delete(json);
        return;
    }
    // Consume each command once. Retry only the resulting ACK, never the motion.
    memcpy(pending_id, id->valuestring, 37);
    desk_companion_interrupt(); // Requested physical actions preempt decorative gestures.
    esp_err_t result = ESP_ERR_INVALID_ARG;
    const char *error = "bad_command";
    if (cJSON_IsString(action) && strcmp(action->valuestring, "camera_capture") == 0) {
        result = desk_camera_upload(pending_id);
        error = "camera_failed";
    } else if (cJSON_IsString(action) && strcmp(action->valuestring, "head_move") == 0) {
        const cJSON *yaw = cJSON_GetObjectItemCaseSensitive(json, "yaw");
        const cJSON *pitch = cJSON_GetObjectItemCaseSensitive(json, "pitch");
        if (cJSON_IsNumber(yaw) && cJSON_IsNumber(pitch) &&
            yaw->valuedouble == yaw->valueint && pitch->valuedouble == pitch->valueint &&
            yaw->valuedouble >= -30 && yaw->valuedouble <= 30 &&
            pitch->valuedouble >= 5 && pitch->valuedouble <= 35) {
            result = desk_head_move(yaw->valueint, pitch->valueint);
        }
        error = "head_failed";
    } else if (!desk_lamp_enabled()) {
        error = "servo_disabled";
    } else if (cJSON_IsString(action) && strcmp(action->valuestring, "servo_test") == 0) {
        const cJSON *angle = cJSON_GetObjectItemCaseSensitive(json, "angle");
        if (cJSON_IsNumber(angle) && angle->valuedouble == angle->valueint &&
            angle->valuedouble >= 0 && angle->valuedouble <= 180) {
            result = desk_lamp_test(angle->valueint);
            error = result == ESP_ERR_INVALID_ARG ? "bad_angle" : "motion_failed";
        }
    } else if (cJSON_IsString(action) && strcmp(action->valuestring, "set_desk_light") == 0) {
        const cJSON *state = cJSON_GetObjectItemCaseSensitive(json, "state");
        if (!desk_lamp_calibrated()) {
            error = "not_calibrated";
        } else if (cJSON_IsString(state) &&
                   (strcmp(state->valuestring, "on") == 0 || strcmp(state->valuestring, "off") == 0)) {
            result = desk_lamp_set(strcmp(state->valuestring, "on") == 0);
            error = "motion_failed";
        }
    }
    snprintf(pending_ack, 96, "{\"status\":\"%s\",\"error\":\"%s\"}",
             result == ESP_OK ? "ok" : "error", result == ESP_OK ? "none" : error);
    ESP_LOGI(TAG, "DEVICE COMMAND %s: action=%s id=%s", result == ESP_OK ? "COMPLETE" : "FAILED",
             cJSON_IsString(action) ? action->valuestring : "invalid", pending_id);
    cJSON_Delete(json);
    acknowledge_actuator(pending_id, pending_ack);
}

static void alarm_task(void *unused)
{
    char pending[37] = {0};
    char motion_id[37] = {0}, motion_ack[96] = {0};
    unsigned failures = 0;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        if (!desk_network_connected()) continue;
        // Servo work must continue while AI is waiting for its tool result.
        // It uses LEDC, not audio codecs; microphone/speaker remain with the audio worker.
        service_actuator(motion_id, motion_ack);
        if (!desk_audio_idle()) continue;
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
            if (request(url, HTTP_METHOD_POST, NULL, body, sizeof(body)) == ESP_OK) {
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
        if (request(url, HTTP_METHOD_GET, NULL, body, sizeof(body)) != ESP_OK) {
            if (++failures % 15 == 1) ESP_LOGW(TAG, "Alarm poll failed; check Pi HTTPS server");
            continue;
        }
        failures = 0;
        cJSON *json = cJSON_Parse(body);
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(json, "alarm_id");
        if (cJSON_IsString(id) && valid_id(id->valuestring)) {
            atomic_store(&s_result, 0);
            desk_companion_interrupt();
            if (desk_audio_request_alarm(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json,"focus_complete")))) {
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
