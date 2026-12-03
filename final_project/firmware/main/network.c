#include "network.h"

#include <string.h>

#include "cJSON.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs_flash.h"
#include "desk_tls.h"

#define CONNECTED_BIT BIT0
#define RETRY_BIT BIT1

static const char *TAG = "desk_network";
static EventGroupHandle_t s_network_events;

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        xEventGroupSetBits(s_network_events, RETRY_BIT);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;
        xEventGroupClearBits(s_network_events, CONNECTED_BIT);
        xEventGroupSetBits(s_network_events, RETRY_BIT);
        ESP_LOGW(TAG, "Wi-Fi disconnected, reason=%u; will retry", event->reason);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = data;
        xEventGroupClearBits(s_network_events, RETRY_BIT);
        xEventGroupSetBits(s_network_events, CONNECTED_BIT);
        ESP_LOGI(TAG, "StackChan IP: " IPSTR, IP2STR(&event->ip_info.ip));
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            ESP_LOGI(TAG, "Wi-Fi link: RSSI=%d dBm, channel=%u, AP=%02x:%02x:%02x:%02x:%02x:%02x; power saving disabled",
                     ap.rssi, ap.primary, ap.bssid[0], ap.bssid[1], ap.bssid[2],
                     ap.bssid[3], ap.bssid[4], ap.bssid[5]);
        }
        desk_tls_start_time_sync();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        xEventGroupClearBits(s_network_events, CONNECTED_BIT);
        ESP_LOGW(TAG, "IP address lost; waiting for DHCP");
    }
}

void desk_network_start(void)
{
    if (CONFIG_DESK_WIFI_SSID[0] == '\0') {
        ESP_LOGW(TAG, "Wi-Fi disabled: configure Desk assistant settings in idf.py menuconfig");
        return;
    }
    const size_t ssid_length = strlen(CONFIG_DESK_WIFI_SSID);
    const size_t password_length = strlen(CONFIG_DESK_WIFI_PASSWORD);
    if (ssid_length > 32 || password_length > 63 ||
        (password_length > 0 && password_length < 8)) {
        ESP_LOGE(TAG, "Invalid Wi-Fi settings: SSID max 32 bytes; password empty or 8-63 bytes");
        return;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    s_network_events = xEventGroupCreate();
    ESP_ERROR_CHECK(s_network_events ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_sta() ? ESP_OK : ESP_ERR_NO_MEM);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));

    wifi_config_t config = {0};
    // Campus SSIDs have many APs. Check all channels and rank candidates by
    // signal rather than stopping the scan on the first acceptable match.
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    memcpy(config.sta.ssid, CONFIG_DESK_WIFI_SSID, ssid_length);
    memcpy(config.sta.password, CONFIG_DESK_WIFI_PASSWORD, password_length);
    config.sta.threshold.authmode = password_length ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    config.sta.pmf_cfg.capable = true;
    config.sta.pmf_cfg.required = false;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    ESP_ERROR_CHECK(esp_wifi_start());
    // This desk device needs prompt inbound audio and command traffic. Keeping
    // the radio awake also removes AP/modem-sleep buffering from network diagnosis.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_LOGI(TAG, "Wi-Fi station started; scan all channels and prefer strongest AP (password is not logged)");
}

bool desk_network_connected(void)
{
    return s_network_events && (xEventGroupGetBits(s_network_events) & CONNECTED_BIT);
}

void desk_network_retry(void)
{
    if (!s_network_events) {
        return;
    }
    // Called at five-second intervals, so failures do not trigger a tight retry loop.
    EventBits_t bits = xEventGroupClearBits(s_network_events, RETRY_BIT);
    if ((bits & RETRY_BIT) && !(bits & CONNECTED_BIT)) {
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            xEventGroupSetBits(s_network_events, RETRY_BIT);
            ESP_LOGW(TAG, "Wi-Fi connection attempt: %s", esp_err_to_name(err));
        }
    }
}

bool desk_probe_pi(void)
{
    esp_http_client_config_t config = {
        .url = CONFIG_DESK_PI_HEALTH_URL,
        .timeout_ms = 5000,
        .disable_auto_redirect = true,
        .cert_pem = desk_tls_certificate(),
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGE(TAG, "Could not create HTTP client");
        return false;
    }
    bool healthy = false;
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Cannot reach Pi: %s; check server, IP and network access", esp_err_to_name(err));
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi link at failed health check: RSSI=%d dBm, channel=%u",
                     ap.rssi, ap.primary);
        }
        goto cleanup;
    }
    if (esp_http_client_fetch_headers(client) < 0) {
        ESP_LOGW(TAG, "Could not read Pi response headers");
        goto cleanup;
    }
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGW(TAG, "Pi health request returned HTTP %d (expected 200)", status);
        goto cleanup;
    }
    char body[256];
    int length = esp_http_client_read_response(client, body, sizeof(body) - 1);
    if (length <= 0 || !esp_http_client_is_complete_data_received(client)) {
        ESP_LOGW(TAG, "Pi health response missing, incomplete, or too large");
        goto cleanup;
    }
    body[length] = '\0';
    cJSON *json = cJSON_ParseWithLength(body, length + 1);
    const cJSON *state = cJSON_GetObjectItemCaseSensitive(json, "status");
    const cJSON *protocol = cJSON_GetObjectItemCaseSensitive(json, "protocol");
    healthy = cJSON_IsString(state) && strcmp(state->valuestring, "ok") == 0 &&
              cJSON_IsNumber(protocol) && protocol->valuedouble == 1;
    cJSON_Delete(json);
    if (healthy) {
        ESP_LOGI(TAG, "PI HEALTH CHECK PASSED: backend protocol 1");
    } else {
        ESP_LOGW(TAG, "Response is not our backend health JSON; check URL or network sign-in");
    }

cleanup:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return healthy;
}
