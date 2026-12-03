#include "audio_transport.h"
#include "audio_limits.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "desk_tls.h"
#include "esp_crc.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "network.h"

static const char *TAG = "desk_audio_net";

#if CONFIG_DESK_AUDIO_ECHO_ENABLE
esp_err_t desk_audio_echo(int16_t *pcm, size_t samples)
{
    if (!pcm || !samples || samples > DESK_RECORD_SAMPLES || !desk_network_connected()) {
        ESP_LOGW(TAG, "Audio upload needs a non-empty clip and connected Wi-Fi");
        return ESP_ERR_INVALID_STATE;
    }
    if (!desk_tls_certificate() || !desk_tls_clock_ready() ||
        strncmp(CONFIG_DESK_PI_AUDIO_ECHO_URL, "https://", 8) != 0) {
        ESP_LOGE(TAG, "Audio requires a paired TLS certificate, valid clock, and https:// URL");
        return ESP_ERR_INVALID_STATE;
    }
    size_t token_length = strlen(CONFIG_DESK_DEVICE_TOKEN);
    if (token_length < 24 || token_length > 128 || strpbrk(CONFIG_DESK_DEVICE_TOKEN, "\r\n")) {
        ESP_LOGE(TAG, "Invalid device token; run pairing helper");
        return ESP_ERR_INVALID_ARG;
    }
    const size_t bytes = samples * sizeof(int16_t);
    const uint32_t before = esp_crc32_le(0, (const uint8_t *)pcm, bytes);
    const esp_http_client_config_t config = {
        .url = CONFIG_DESK_PI_AUDIO_ECHO_URL,
        .method = HTTP_METHOD_POST,
        .cert_pem = desk_tls_certificate(),
        .timeout_ms = 15000,
        .disable_auto_redirect = true,
        .buffer_size = 2048,
        .buffer_size_tx = 2048,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_ERR_NO_MEM;
    esp_err_t result = ESP_FAIL;
    char authorization[160];
    snprintf(authorization, sizeof(authorization), "Bearer %s", CONFIG_DESK_DEVICE_TOKEN);
    if (esp_http_client_set_header(client, "Authorization", authorization) != ESP_OK ||
        esp_http_client_set_header(client, "Content-Type", "application/octet-stream") != ESP_OK ||
        esp_http_client_set_header(client, "X-Audio-Format", "pcm_s16le_16000_mono") != ESP_OK) {
        goto cleanup;
    }
    ESP_LOGI(TAG, "HTTPS AUDIO UPLOAD: %u bytes", (unsigned)bytes);
    result = esp_http_client_open(client, bytes);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "HTTPS connection failed: %s; check certificate, time, IP, and Pi server", esp_err_to_name(result));
        goto cleanup;
    }
    result = ESP_FAIL;
    size_t sent = 0;
    while (sent < bytes) {
        int written = esp_http_client_write(client, (const char *)pcm + sent, bytes - sent);
        if (written <= 0) {
            ESP_LOGE(TAG, "Audio upload failed before completion");
            goto cleanup;
        }
        sent += written;
    }
    if (esp_http_client_fetch_headers(client) < 0) goto cleanup;
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGE(TAG, "Pi audio endpoint returned HTTP %d", status);
        goto cleanup;
    }
    if (esp_http_client_get_content_length(client) != (int64_t)bytes) {
        ESP_LOGE(TAG, "Pi echo length did not match the uploaded clip");
        goto cleanup;
    }
    size_t received = 0;
    while (received < bytes) {
        int length = esp_http_client_read(client, (char *)pcm + received, bytes - received);
        if (length <= 0) {
            ESP_LOGE(TAG, "Pi audio response was incomplete");
            goto cleanup;
        }
        received += length;
    }
    if (!esp_http_client_is_complete_data_received(client) ||
        before != esp_crc32_le(0, (const uint8_t *)pcm, bytes)) {
        ESP_LOGE(TAG, "Audio echo checksum mismatch");
        goto cleanup;
    }
    ESP_LOGI(TAG, "HTTPS AUDIO ECHO VERIFIED: %u bytes, CRC32=%08" PRIx32, (unsigned)bytes, before);
    result = ESP_OK;

cleanup:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return result;
}
#endif

#if CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
esp_err_t desk_audio_assistant(const int16_t *pcm, size_t samples,
                              desk_audio_begin_fn begin, desk_audio_write_fn write)
{
    if (!pcm || samples < 1600 || samples > DESK_RECORD_SAMPLES || !desk_network_connected() ||
        !desk_tls_certificate() || !desk_tls_clock_ready() ||
        strncmp(CONFIG_DESK_PI_AUDIO_ASSISTANT_URL, "https://", 8) != 0) {
        ESP_LOGE(TAG, "AI voice needs a 100 ms clip, Wi-Fi, and paired HTTPS");
        return ESP_ERR_INVALID_STATE;
    }
    size_t token_length = strlen(CONFIG_DESK_DEVICE_TOKEN);
    if (token_length < 24 || token_length > 128 || strpbrk(CONFIG_DESK_DEVICE_TOKEN, "\r\n")) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_http_client_config_t config = {
        .url = CONFIG_DESK_PI_AUDIO_ASSISTANT_URL,
        .method = HTTP_METHOD_POST, .cert_pem = desk_tls_certificate(),
        .timeout_ms = 170000, .disable_auto_redirect = true,
        .buffer_size = 2048, .buffer_size_tx = 2048,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return ESP_ERR_NO_MEM;
    esp_err_t result = ESP_FAIL;
    char authorization[160];
    snprintf(authorization, sizeof(authorization), "Bearer %s", CONFIG_DESK_DEVICE_TOKEN);
    if (esp_http_client_set_header(client, "Authorization", authorization) != ESP_OK ||
        esp_http_client_set_header(client, "Content-Type", "application/octet-stream") != ESP_OK ||
        esp_http_client_set_header(client, "X-Audio-Format", "pcm_s16le_16000_mono") != ESP_OK) goto cleanup;
    const size_t bytes = samples * sizeof(int16_t);
    ESP_LOGI(TAG, "AI VOICE: uploading %u bytes; waiting for Pi/OpenAI", (unsigned)bytes);
    if (esp_http_client_open(client, bytes) != ESP_OK) goto cleanup;
    size_t sent = 0;
    while (sent < bytes) {
        int n = esp_http_client_write(client, (const char *)pcm + sent, bytes - sent);
        if (n <= 0) goto cleanup;
        sent += n;
    }
    if (esp_http_client_fetch_headers(client) < 0) goto cleanup;
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGE(TAG, "AI endpoint HTTP %d; inspect Pi logs (429=busy, 502=cloud/config error)", status);
        goto cleanup;
    }
    const int64_t length = esp_http_client_get_content_length(client);
    if (length <= 0 || length % 2 || length > 24000 * 2 * 30) {
        ESP_LOGE(TAG, "AI reply has an invalid length");
        goto cleanup;
    }
    // Contract of /audio/assistant: raw 24 kHz mono signed 16-bit PCM.
    if (begin() != ESP_OK) goto cleanup;
    int16_t chunk[256];
    size_t received = 0;
    while (received < (size_t)length) {
        size_t wanted = (size_t)length - received;
        if (wanted > sizeof(chunk)) wanted = sizeof(chunk);
        size_t filled = 0;
        // TCP reads may end on odd byte boundaries; assemble whole samples.
        while (filled < wanted) {
            int n = esp_http_client_read(client, (char *)chunk + filled, wanted - filled);
            if (n <= 0) goto cleanup;
            filled += n;
        }
        if (write(chunk, wanted / sizeof(int16_t)) != ESP_OK) goto cleanup;
        received += wanted;
    }
    if (!esp_http_client_is_complete_data_received(client)) goto cleanup;
    ESP_LOGI(TAG, "AI VOICE PLAYBACK COMPLETE: %u bytes at 24000 Hz", (unsigned)received);
    result = ESP_OK;
cleanup:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return result;
}
#endif
