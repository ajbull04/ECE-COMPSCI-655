#include "desk_camera.h"
#include <stdio.h>
#include <string.h>
#include "desk_tls.h"
#include "desk_ui.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#if CONFIG_DESK_CAMERA_ENABLE
#include "esp_camera.h"
#endif

static const char *TAG = "desk_camera";

bool desk_camera_enabled(void)
{
#if CONFIG_DESK_CAMERA_ENABLE
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) >= 1024 * 1024;
#else
    return false;
#endif
}

esp_err_t desk_camera_upload(const char *command_id)
{
#if CONFIG_DESK_CAMERA_ENABLE
    if (!desk_camera_enabled()) return ESP_ERR_NO_MEM;
    esp_err_t err = desk_ui_prepare_camera(false);
    if (err != ESP_OK) return err;
    const camera_config_t camera = {
        .pin_pwdn = -1, .pin_reset = -1, .pin_xclk = -1,
        .pin_sccb_sda = -1, .pin_sccb_scl = -1, .sccb_i2c_port = I2C_NUM_0,
        .pin_d0 = 39, .pin_d1 = 40, .pin_d2 = 41, .pin_d3 = 42,
        .pin_d4 = 15, .pin_d5 = 16, .pin_d6 = 48, .pin_d7 = 47,
        .pin_vsync = 46, .pin_href = 38, .pin_pclk = 45,
        .xclk_freq_hz = 20000000, .ledc_timer = LEDC_TIMER_0, .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_RGB565, .frame_size = FRAMESIZE_QVGA,
        .jpeg_quality = 15, .fb_count = 1, .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
    };
    err = esp_camera_init(&camera);
    if (err == ESP_ERR_NOT_SUPPORTED || err == ESP_ERR_CAMERA_NOT_DETECTED) {
        // esp_camera_init already deinitializes on a failed sensor probe.
        // Retry detection once, before capturing/uploading, without repeating any
        // head/lamp motion or starting another cloud request.
        ESP_LOGW(TAG, "Camera detection failed (%s); one camera-only supply/reset recovery",
                 esp_err_to_name(err));
        err = desk_ui_prepare_camera(true);
        if (err == ESP_OK) err = esp_camera_init(&camera);
    }
    if (err != ESP_OK) return err;
    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor) {
        sensor->set_hmirror(sensor, CONFIG_DESK_CAMERA_MIRROR);
        sensor->set_vflip(sensor, CONFIG_DESK_CAMERA_FLIP);
    }
    // Drop startup exposures, then capture the requested view. No idle stream.
    camera_fb_t *frame = NULL;
    for (int i = 0; i < 3; i++) {
        frame = esp_camera_fb_get();
        if (!frame) break;
        if (i < 2) { esp_camera_fb_return(frame); frame = NULL; }
    }
    esp_http_client_handle_t client = NULL;
    err = ESP_FAIL;
    if (!frame || frame->len != 320 * 240 * 2) goto cleanup;
    char url[256], authorization[160];
    int length = snprintf(url, sizeof(url), "%s/frames/%s", CONFIG_DESK_PI_CAMERA_URL, command_id);
    if (length <= 0 || length >= sizeof(url)) goto cleanup;
    snprintf(authorization, sizeof(authorization), "Bearer %s", CONFIG_DESK_DEVICE_TOKEN);
    const esp_http_client_config_t config = {
        .url = url, .method = HTTP_METHOD_POST, .cert_pem = desk_tls_certificate(),
        .timeout_ms = 8000, .disable_auto_redirect = true, .buffer_size = 1024,
    };
    client = esp_http_client_init(&config);
    if (!client || !desk_tls_certificate() || strncmp(url, "https://", 8)) goto cleanup;
    if (esp_http_client_set_header(client, "Authorization", authorization) != ESP_OK ||
        esp_http_client_set_header(client, "Content-Type", "application/octet-stream") != ESP_OK ||
        esp_http_client_set_header(client, "X-Camera-Format", "rgb565be_320x240") != ESP_OK ||
        esp_http_client_open(client, frame->len) != ESP_OK) goto cleanup;
    size_t sent = 0;
    while (sent < frame->len) {
        int written = esp_http_client_write(client, (const char *)frame->buf + sent, frame->len - sent);
        if (written <= 0) goto cleanup;
        sent += written;
    }
    if (esp_http_client_fetch_headers(client) < 0 || esp_http_client_get_status_code(client) != 200) goto cleanup;
    ESP_LOGI(TAG, "CAMERA SNAPSHOT UPLOADED: %u bytes RGB565 320x240", (unsigned)sent);
    err = ESP_OK;
cleanup:
    if (client) { esp_http_client_close(client); esp_http_client_cleanup(client); }
    if (frame) { memset(frame->buf, 0, frame->len); esp_camera_fb_return(frame); }
    esp_camera_deinit();
    return err;
#else
    ESP_LOGW(TAG, "Camera disabled; configure snapshot mode first");
    return ESP_ERR_INVALID_STATE;
#endif
}
