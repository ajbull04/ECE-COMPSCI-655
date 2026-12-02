#include "device_link.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "desk_ui.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "network.h"
#include "desk_tls.h"

#define READY_BIT BIT0
#define RESET_BIT BIT1
#define MAX_MESSAGE 512

typedef enum { LINK_CONNECTED, LINK_DISCONNECTED, LINK_MESSAGE, LINK_TOUCH } link_kind_t;
typedef struct {
    link_kind_t kind;
    unsigned generation;
    bool pressed;
    char text[MAX_MESSAGE];
} link_message_t;

static const char *TAG = "desk_link";
static QueueHandle_t s_queue;
static EventGroupHandle_t s_flags;
static esp_websocket_client_handle_t s_client;
static atomic_uint s_generation;
static char s_headers[192];

static void enqueue(const link_message_t *message)
{
    if (xQueueSend(s_queue, message, 0) != pdTRUE) {
        xEventGroupClearBits(s_flags, READY_BIT);
        xEventGroupSetBits(s_flags, RESET_BIT);
    }
}

static void websocket_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    static char incoming[MAX_MESSAGE];
    static size_t received;
    const esp_websocket_event_data_t *event = data;
    link_message_t message = {.generation = atomic_load(&s_generation)};
    if (id == WEBSOCKET_EVENT_CONNECTED) {
        received = 0;
        message.generation = atomic_fetch_add(&s_generation, 1) + 1;
        message.kind = LINK_CONNECTED;
        xEventGroupClearBits(s_flags, READY_BIT);
        enqueue(&message);
    } else if (id == WEBSOCKET_EVENT_DISCONNECTED || id == WEBSOCKET_EVENT_CLOSED) {
        received = 0;
        message.generation = atomic_fetch_add(&s_generation, 1) + 1;
        xEventGroupClearBits(s_flags, READY_BIT);
        message.kind = LINK_DISCONNECTED;
        enqueue(&message);
    } else if (id == WEBSOCKET_EVENT_ERROR) {
        ESP_LOGW(TAG, "WebSocket error: HTTP=%d, socket_errno=%d",
                 event->error_handle.esp_ws_handshake_status_code,
                 event->error_handle.esp_transport_sock_errno);
    } else if (id == WEBSOCKET_EVENT_DATA && event->op_code == 0x01) {
        // The backend sends small unfragmented JSON frames. Handle chunks emitted
        // for one frame by the client; reject continuation frames/oversized input.
        if (event->payload_offset == 0) {
            received = 0;
        }
        if (!event->fin || event->payload_len < 0 || event->data_len < 0 ||
            event->payload_len >= MAX_MESSAGE || event->payload_offset != (int)received ||
            received + event->data_len >= MAX_MESSAGE) {
            xEventGroupSetBits(s_flags, RESET_BIT);
            return;
        }
        memcpy(incoming + received, event->data_ptr, event->data_len);
        received += event->data_len;
        if (received == (size_t)event->payload_len) {
            incoming[received] = '\0';
            message.kind = LINK_MESSAGE;
            memcpy(message.text, incoming, received + 1);
            enqueue(&message);
            received = 0;
        }
    } else if (id == WEBSOCKET_EVENT_DATA && event->op_code == 0x00) {
        xEventGroupSetBits(s_flags, RESET_BIT);
    }
}

static bool send_text(const char *text)
{
    if (!esp_websocket_client_is_connected(s_client)) {
        return false;
    }
    int length = strlen(text);
    if (esp_websocket_client_send_text(s_client, text, length, pdMS_TO_TICKS(2000)) != length) {
        xEventGroupSetBits(s_flags, RESET_BIT);
        return false;
    }
    return true;
}

static bool safe_identifier(const char *value, size_t minimum, size_t maximum)
{
    if (!value || strlen(value) < minimum || strlen(value) > maximum) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
        if (!(*p < 128 && (isalnum(*p) || *p == '_' || *p == '-'))) {
            return false;
        }
    }
    return true;
}

static const char *json_string(const cJSON *object, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

static bool handle_message(const char *text, unsigned generation)
{
    cJSON *json = cJSON_Parse(text);
    const char *type = json_string(json, "type");
    bool valid = true;
    bool ready = xEventGroupGetBits(s_flags) & READY_BIT;
    if (type && strcmp(type, "hello_ack") == 0 && !ready) {
        const cJSON *protocol = cJSON_GetObjectItemCaseSensitive(json, "protocol");
        const char *device = json_string(json, "device_id");
        valid = device && strcmp(device, CONFIG_DESK_DEVICE_ID) == 0 &&
                cJSON_IsNumber(protocol) && protocol->valuedouble == 1;
        if (valid && generation == atomic_load(&s_generation) &&
            esp_websocket_client_is_connected(s_client)) {
            xEventGroupSetBits(s_flags, READY_BIT);
            desk_ui_set_face("idle");
            ESP_LOGI(TAG, "BACKEND LINK READY: %s, protocol 1", CONFIG_DESK_DEVICE_ID);
        }
    } else if (type && strcmp(type, "command") == 0 && ready) {
        const char *id = json_string(json, "command_id");
        const char *name = json_string(json, "name");
        const cJSON *args = cJSON_GetObjectItemCaseSensitive(json, "args");
        const char *state = json_string(args, "state");
        valid = safe_identifier(id, 1, 64);
        if (valid) {
            esp_err_t result = ESP_ERR_NOT_SUPPORTED;
            if (name && strcmp(name, "set_face") == 0 && state) {
                result = desk_ui_set_face(state);
            }
            // Never acknowledge an old command on a newly reconnected session.
            if (generation == atomic_load(&s_generation) &&
                (xEventGroupGetBits(s_flags) & READY_BIT)) {
                char ack[192];
                snprintf(ack, sizeof(ack), "{\"type\":\"ack\",\"command_id\":\"%s\",\"status\":\"%s\"}",
                         id, result == ESP_OK ? "ok" : "error");
                if (send_text(ack)) {
                    ESP_LOGI(TAG, "BACKEND COMMAND: %s -> %s (ack=%s)",
                             name ? name : "unknown", state ? state : "unknown",
                             result == ESP_OK ? "ok" : "error");
                }
            }
        }
    } else if (!(type && strcmp(type, "heartbeat_ack") == 0 && ready)) {
        valid = false;
    }
    cJSON_Delete(json);
    return valid;
}

static void link_task(void *unused)
{
    desk_ui_set_face("error");
    while (!desk_network_connected()) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    snprintf(s_headers, sizeof(s_headers), "Authorization: Bearer %s\r\n", CONFIG_DESK_DEVICE_TOKEN);
    const esp_websocket_client_config_t config = {
        .uri = CONFIG_DESK_PI_WEBSOCKET_URL,
        .headers = s_headers,
        .task_stack = 6144,
        .buffer_size = MAX_MESSAGE,
        .reconnect_timeout_ms = 5000,
        .network_timeout_ms = 5000,
        .ping_interval_sec = 20,
        .pingpong_timeout_sec = 30,
        .enable_close_reconnect = true,
        .cert_pem = desk_tls_certificate(),
    };
    s_client = esp_websocket_client_init(&config);
    if (!s_client || esp_websocket_register_events(s_client, WEBSOCKET_EVENT_ANY, websocket_event, NULL) != ESP_OK ||
        esp_websocket_client_start(s_client) != ESP_OK) {
        ESP_LOGE(TAG, "Could not start device WebSocket client");
        vTaskDelete(NULL);
        return;
    }
    bool awaiting_hello = false;
    TickType_t hello_started = 0, last_heartbeat = 0, last_reply = 0;
    while (true) {
        if (xEventGroupGetBits(s_flags) & RESET_BIT) {
            xEventGroupClearBits(s_flags, READY_BIT);
            esp_websocket_client_stop(s_client);
            atomic_fetch_add(&s_generation, 1);
            xQueueReset(s_queue);
            xEventGroupClearBits(s_flags, RESET_BIT);
            awaiting_hello = false;
            desk_ui_set_face("error");
            ESP_LOGW(TAG, "Resetting backend session after protocol or send failure");
            vTaskDelay(pdMS_TO_TICKS(1000));
            if (esp_websocket_client_start(s_client) != ESP_OK) {
                ESP_LOGE(TAG, "WebSocket restart failed");
                break;
            }
        }
        link_message_t message;
        if (xQueueReceive(s_queue, &message, pdMS_TO_TICKS(100)) == pdTRUE &&
            message.generation == atomic_load(&s_generation)) {
            if (message.kind == LINK_CONNECTED) {
                char hello[160];
                snprintf(hello, sizeof(hello), "{\"type\":\"hello\",\"protocol\":1,\"device_id\":\"%s\"}",
                         CONFIG_DESK_DEVICE_ID);
                awaiting_hello = send_text(hello);
                hello_started = xTaskGetTickCount();
            } else if (message.kind == LINK_DISCONNECTED) {
                xEventGroupClearBits(s_flags, READY_BIT);
                awaiting_hello = false;
                desk_ui_set_face("error");
                ESP_LOGW(TAG, "Backend disconnected; waiting to reconnect");
            } else if (message.kind == LINK_MESSAGE) {
                if (!handle_message(message.text, message.generation)) {
                    xEventGroupSetBits(s_flags, RESET_BIT);
                } else {
                    last_reply = xTaskGetTickCount();
                    if (xEventGroupGetBits(s_flags) & READY_BIT) {
                        awaiting_hello = false;
                    }
                }
            } else if (message.kind == LINK_TOUCH && (xEventGroupGetBits(s_flags) & READY_BIT)) {
                const char *event = message.pressed ? "ptt_pressed" : "ptt_released";
                char request[80];
                snprintf(request, sizeof(request), "{\"type\":\"event\",\"name\":\"%s\"}", event);
                if (send_text(request)) {
                    ESP_LOGI(TAG, "TOUCH SENT TO PI: %s", event);
                }
            }
        }
        TickType_t now = xTaskGetTickCount();
        if (awaiting_hello && now - hello_started > pdMS_TO_TICKS(10000)) {
            xEventGroupSetBits(s_flags, RESET_BIT);
        }
        if (xEventGroupGetBits(s_flags) & READY_BIT) {
            if (!desk_network_connected() || now - last_reply > pdMS_TO_TICKS(45000)) {
                xEventGroupClearBits(s_flags, READY_BIT);
                xEventGroupSetBits(s_flags, RESET_BIT);
            } else if (now - last_heartbeat >= pdMS_TO_TICKS(20000)) {
                send_text("{\"type\":\"event\",\"name\":\"heartbeat\"}");
                last_heartbeat = now;
            }
        }
    }
    xEventGroupClearBits(s_flags, READY_BIT);
    desk_ui_set_face("error");
    vTaskDelete(NULL);
}

esp_err_t desk_link_start(void)
{
    if (!safe_identifier(CONFIG_DESK_DEVICE_ID, 1, 64) ||
        !safe_identifier(CONFIG_DESK_DEVICE_TOKEN, 24, 128)) {
        ESP_LOGE(TAG, "Configure a valid device ID and pairing token in Desk assistant menuconfig");
        desk_ui_set_face("error");
        return ESP_ERR_INVALID_ARG;
    }
    const char *scheme = desk_tls_certificate() ? "wss://" : "ws://";
    if (strncmp(CONFIG_DESK_PI_WEBSOCKET_URL, scheme, strlen(scheme)) != 0) {
        ESP_LOGE(TAG, "Device endpoint scheme does not match paired TLS configuration");
        return ESP_ERR_INVALID_ARG;
    }
    s_queue = xQueueCreate(16, sizeof(link_message_t));
    s_flags = xEventGroupCreate();
    if (!s_queue || !s_flags) {
        return ESP_ERR_NO_MEM;
    }
    return xTaskCreate(link_task, "desk_link", 6144, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void desk_link_touch(bool pressed)
{
    if (!s_flags || !(xEventGroupGetBits(s_flags) & READY_BIT)) {
        ESP_LOGW(TAG, "Touch ignored: backend link is not ready");
        return;
    }
    const link_message_t message = {
        .kind = LINK_TOUCH,
        .generation = atomic_load(&s_generation),
        .pressed = pressed,
    };
    enqueue(&message);
}
