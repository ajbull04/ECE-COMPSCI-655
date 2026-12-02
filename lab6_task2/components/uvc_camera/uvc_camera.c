/**
 * @file uvc_camera.c
 * @brief Simple wrapper around the ESP-IDF USB Host Library and the
 *        usb_host_uvc driver. See uvc_camera.h for the API.
 *
 * Tasks created by this file:
 *  - uvc_cam: waits USB_START_DELAY_MS, installs the USB host and the UVC
 *    driver, then opens/closes the video stream when a camera is
 *    connected/disconnected.
 *  - usb_lib: handles the events of the USB Host Library.
 *  - the UVC driver's own background task, which calls the callbacks below.
 *
 * Received frames are passed to the application through a queue. A frame is
 * owned by the application until it is returned with
 * uvc_camera_release_frame().
 */

#include "uvc_camera.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/usb_host.h"

static const char *TAG = "uvc_camera";

#define USB_HOST_TASK_PRIORITY 15
#define NOTIFY_CONNECTED (1 << 0)
#define NOTIFY_DISCONNECTED (1 << 1)
#define CLOSE_WAIT_MS 2000

// Frames received from the driver and not yet taken by the application
static QueueHandle_t s_frames;
// Protects s_stream, s_connected, s_generation and s_frames_out
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_camera_task;

static uvc_host_stream_hdl_t s_stream;
static volatile bool s_connected;
static uint32_t s_generation;
static int s_frames_out; // frames currently borrowed by the application

static volatile bool s_usb_started;
static int64_t s_start_time_us;
static uvc_host_stream_format_t s_format;

// Information about the connected device, set in uvc_driver_event_cb()
static uint8_t s_dev_addr;
static uint8_t s_stream_index;
static size_t s_frame_info_num;

static volatile uint32_t s_underflows;
static volatile uint32_t s_errors;

// ---------------------------------------------------------------------------
// Huffman tables
// ---------------------------------------------------------------------------

// The standard Huffman tables of the JPEG specification (ITU-T T.81, Annex
// K.3) as one DHT segment: DC luminance, AC luminance, DC chrominance, AC
// chrominance.
// clang-format off
static const uint8_t STD_DHT_SEGMENT[420] = {
    0xFF, 0xC4, 0x01, 0xA2, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02,
    0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x10, 0x00, 0x02,
    0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00,
    0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31,
    0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91,
    0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33,
    0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43,
    0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57,
    0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73,
    0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A,
    0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4,
    0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
    0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2,
    0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0x01, 0x00, 0x03, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
    0x0B, 0x11, 0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05,
    0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04,
    0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22,
    0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33,
    0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25,
    0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36,
    0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A,
    0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66,
    0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A,
    0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94,
    0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
    0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA,
    0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4,
    0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7,
    0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA,
};
// clang-format on

/**
 * Many MJPEG cameras (including the Logitech C270) omit the Huffman tables
 * (DHT segment) and assume the standard tables. Insert the standard tables
 * in front of the start-of-scan (SOS) marker if the frame has no DHT segment.
 *
 * @return true if the frame is a complete JPEG image afterwards.
 */
static bool add_huffman_tables(uint8_t *data, size_t *len, size_t capacity) {
    if (*len < 4 || data[0] != 0xFF || data[1] != 0xD8) { // SOI marker
        return false;
    }
    size_t i = 2;
    while (i + 4 <= *len) {
        if (data[i] != 0xFF) {
            return false; // not a marker: corrupted frame
        }
        uint8_t marker = data[i + 1];
        if (marker == 0xFF) { // fill byte
            i++;
            continue;
        }
        if (marker == 0xC4) { // DHT already present
            return true;
        }
        if (marker == 0xDA) { // SOS: insert the tables here
            if (*len + sizeof(STD_DHT_SEGMENT) > capacity) {
                return false;
            }
            memmove(data + i + sizeof(STD_DHT_SEGMENT), data + i, *len - i);
            memcpy(data + i, STD_DHT_SEGMENT, sizeof(STD_DHT_SEGMENT));
            *len += sizeof(STD_DHT_SEGMENT);
            return true;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            i += 2; // markers without a length field
            continue;
        }
        size_t seg_len = ((size_t)data[i + 2] << 8) | data[i + 3];
        i += 2 + seg_len;
    }
    return false; // no SOS marker found
}

// ---------------------------------------------------------------------------
// Callbacks (called from the tasks of the UVC driver)
// ---------------------------------------------------------------------------

static bool frame_cb(const uvc_host_frame_t *frame, void *user_ctx) {
    uvc_host_frame_t *f = (uvc_host_frame_t *)frame;
    if (xQueueSendToBack(s_frames, &f, 0) != pdPASS) {
        return true; // queue full: return the frame to the driver immediately
    }
    return false; // the frame is returned later by uvc_camera_release_frame()
}

static void stream_event_cb(const uvc_host_stream_event_data_t *event, void *user_ctx) {
    switch (event->type) {
    case UVC_HOST_DEVICE_DISCONNECTED:
        ESP_LOGI(TAG, "Camera disconnected");
        s_connected = false;
        xTaskNotify(s_camera_task, NOTIFY_DISCONNECTED, eSetBits);
        break;
    case UVC_HOST_FRAME_BUFFER_UNDERFLOW:
        // All frame buffers are borrowed or queued, so the camera's frame is
        // dropped. This is normal while the application waits for a button press.
        s_underflows++;
        break;
    case UVC_HOST_FRAME_BUFFER_OVERFLOW:
    case UVC_HOST_TRANSFER_ERROR:
        // Rate-limited to keep the log readable
        if ((s_errors++ % 100) == 0) {
            ESP_LOGW(TAG, "Stream error (type %d, %lu so far)", (int)event->type,
                     (unsigned long)s_errors);
        }
        break;
    default:
        break;
    }
}

static void uvc_driver_event_cb(const uvc_host_driver_event_data_t *event, void *user_ctx) {
    if (event->type == UVC_HOST_DRIVER_EVENT_DEVICE_CONNECTED) {
        ESP_LOGI(TAG, "Camera connected (address %d, stream index %d)",
                 event->device_connected.dev_addr, event->device_connected.uvc_stream_index);
        if (event->device_connected.uvc_stream_index != 0 || s_connected) {
            return; // only the first stream of one camera is used
        }
        s_dev_addr = event->device_connected.dev_addr;
        s_stream_index = event->device_connected.uvc_stream_index;
        s_frame_info_num = event->device_connected.frame_info_num;
        // Do not open the stream here: this callback runs in the driver's task
        xTaskNotify(s_camera_task, NOTIFY_CONNECTED, eSetBits);
    }
}

// ---------------------------------------------------------------------------
// Opening and closing the stream (called from the uvc_cam task)
// ---------------------------------------------------------------------------

static float interval_to_fps(uint32_t interval_100ns) {
    return interval_100ns ? 10000000.0f / (float)interval_100ns : 0.0f;
}

/** Select the MJPEG mode closest to UVC_CAMERA_WIDTH x UVC_CAMERA_HEIGHT. */
static bool select_format(uvc_host_stream_format_t *format) {
    size_t num = s_frame_info_num;
    if (num == 0) {
        return false;
    }
    uvc_host_frame_info_t *list =
        (uvc_host_frame_info_t *)calloc(num, sizeof(uvc_host_frame_info_t));
    if (list == NULL) {
        return false;
    }
    bool found = false;
    if (uvc_host_get_frame_list(s_dev_addr, s_stream_index, (uvc_host_frame_info_t(*)[])list,
                                &num) == ESP_OK) {
        const long target = (long)UVC_CAMERA_WIDTH * UVC_CAMERA_HEIGHT;
        long best_diff = 0;
        for (size_t i = 0; i < num; i++) {
            ESP_LOGI(TAG, "  mode %u: format %d, %ux%u @ %.1f fps", (unsigned)i,
                     (int)list[i].format, list[i].h_res, list[i].v_res,
                     interval_to_fps(list[i].default_interval));
            if (list[i].format != UVC_VS_FORMAT_MJPEG) {
                continue;
            }
            long diff = labs((long)list[i].h_res * (long)list[i].v_res - target);
            if (!found || diff < best_diff) {
                found = true;
                best_diff = diff;
                format->h_res = list[i].h_res;
                format->v_res = list[i].v_res;
                format->fps = interval_to_fps(list[i].default_interval);
                format->format = UVC_VS_FORMAT_MJPEG;
            }
        }
    }
    free(list);
    return found;
}

static void open_stream(void) {
    uvc_host_stream_format_t format;
    if (!select_format(&format)) {
        ESP_LOGE(TAG, "The camera does not support MJPEG");
        return;
    }

    uvc_host_stream_config_t config;
    memset(&config, 0, sizeof(config));
    config.event_cb = stream_event_cb;
    config.frame_cb = frame_cb;
    config.usb.dev_addr = s_dev_addr;
    config.usb.vid = UVC_HOST_ANY_VID;
    config.usb.pid = UVC_HOST_ANY_PID;
    config.usb.uvc_stream_index = s_stream_index;
    config.vs_format = format;
    config.advanced.number_of_frame_buffers = UVC_CAMERA_FRAME_BUFFERS;
    config.advanced.frame_size = 0; // maximum frame size reported by the camera
    config.advanced.frame_heap_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    config.advanced.number_of_urbs = 4;
    config.advanced.urb_size = 10 * 1024;

    uvc_host_stream_hdl_t stream = NULL;
    esp_err_t err = uvc_host_stream_open(&config, pdMS_TO_TICKS(5000), &stream);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open the stream: %s", esp_err_to_name(err));
        return;
    }
    err = uvc_host_stream_start(stream);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start the stream: %s", esp_err_to_name(err));
        uvc_host_stream_close(stream);
        return;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_stream = stream;
    s_format = format;
    s_connected = true;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "Streaming MJPEG %ux%u @ %.1f fps", format.h_res, format.v_res, format.fps);
}

static void close_stream(void) {
    s_connected = false;

    // Give the application some time to return the frames it still holds
    for (int t = 0; t < CLOSE_WAIT_MS / 10 && s_frames_out > 0; t++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_frames_out > 0) {
        ESP_LOGW(TAG, "%d frame(s) not returned before closing", s_frames_out);
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    xQueueReset(s_frames); // the queued frames belong to the closed stream
    if (s_stream != NULL) {
        uvc_host_stream_close(s_stream);
        s_stream = NULL;
    }
    s_frames_out = 0;
    s_generation++; // frames of the closed stream must not be returned
    xSemaphoreGive(s_lock);
}

// ---------------------------------------------------------------------------
// Tasks
// ---------------------------------------------------------------------------

static void usb_lib_task(void *arg) {
    while (true) {
        uint32_t event_flags;
        usb_host_lib_handle_events(portMAX_DELAY, &event_flags);
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            usb_host_device_free_all();
        }
    }
}

static void camera_task(void *arg) {
    // Keep the USB serial port available for flashing during the first seconds
    vTaskDelay(pdMS_TO_TICKS(USB_START_DELAY_MS));

    ESP_LOGI(TAG, "Starting the USB host (the USB serial port is disconnected "
                  "now, the console continues on UART0)");
    // Give the USB serial port time to send the log above before the USB pins
    // are switched to the USB host
    vTaskDelay(pdMS_TO_TICKS(100));
    const usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LOWMED,
    };
    ESP_ERROR_CHECK(usb_host_install(&host_config));
    BaseType_t created =
        xTaskCreate(usb_lib_task, "usb_lib", 4096, NULL, USB_HOST_TASK_PRIORITY, NULL);
    assert(created == pdPASS);

    const uvc_host_driver_config_t driver_config = {
        .driver_task_stack_size = 4 * 1024,
        .driver_task_priority = USB_HOST_TASK_PRIORITY + 1,
        .xCoreID = tskNO_AFFINITY,
        .create_background_task = true,
        .event_cb = uvc_driver_event_cb,
        .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(uvc_host_install(&driver_config));
    s_usb_started = true;
    ESP_LOGI(TAG, "Waiting for a camera...");

    while (true) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, portMAX_DELAY);
        if (bits & NOTIFY_DISCONNECTED) {
            close_stream();
        }
        if ((bits & NOTIFY_CONNECTED) && s_stream == NULL) {
            open_stream();
        }
    }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

esp_err_t uvc_camera_start(void) {
    if (s_camera_task != NULL) {
        ESP_LOGW(TAG, "uvc_camera_start() was already called");
        return ESP_OK;
    }
    s_frames = xQueueCreate(UVC_CAMERA_FRAME_BUFFERS, sizeof(uvc_host_frame_t *));
    s_lock = xSemaphoreCreateMutex();
    if (s_frames == NULL || s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_start_time_us = esp_timer_get_time();
    if (xTaskCreate(camera_task, "uvc_cam", 4096, NULL, USB_HOST_TASK_PRIORITY - 2,
                    &s_camera_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool uvc_camera_connected(void) {
    return s_connected;
}

bool uvc_camera_get_frame(uvc_camera_frame_t *cam, TickType_t timeout) {
    cam->frame = NULL;
    uvc_host_frame_t *frame = NULL;
    if (s_frames == NULL || xQueueReceive(s_frames, &frame, timeout) != pdPASS) {
        return false;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_connected) {
        xSemaphoreGive(s_lock); // the stream is being closed
        return false;
    }
    s_frames_out++;
    cam->frame = frame;
    cam->generation = s_generation;
    xSemaphoreGive(s_lock);

    if (!add_huffman_tables(frame->data, &frame->data_len, frame->data_buffer_len)) {
        ESP_LOGW(TAG, "Incomplete JPEG frame (%u bytes)", (unsigned)frame->data_len);
    }
    return true;
}

bool uvc_camera_get_fresh_frame(uvc_camera_frame_t *cam, TickType_t timeout) {
    if (s_frames == NULL) {
        cam->frame = NULL;
        return false;
    }
    // Return the queued frames, which were captured before this call
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uvc_host_frame_t *old = NULL;
    while (xQueueReceive(s_frames, &old, 0) == pdPASS) {
        if (s_connected && s_stream != NULL) {
            uvc_host_frame_return(s_stream, old);
        }
    }
    xSemaphoreGive(s_lock);
    return uvc_camera_get_frame(cam, timeout);
}

void uvc_camera_release_frame(uvc_camera_frame_t *cam) {
    if (cam == NULL || cam->frame == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (cam->generation == s_generation && s_stream != NULL) {
        uvc_host_frame_return(s_stream, cam->frame);
        s_frames_out--;
    }
    xSemaphoreGive(s_lock);
    cam->frame = NULL;
}

void uvc_camera_describe(char *buf, size_t len) {
    if (!s_usb_started) {
        int64_t elapsed_ms = (esp_timer_get_time() - s_start_time_us) / 1000;
        int remaining_s = (int)((USB_START_DELAY_MS - elapsed_ms + 999) / 1000);
        snprintf(buf, len, "USB host starts in %d s", remaining_s > 0 ? remaining_s : 0);
    } else if (!s_connected) {
        snprintf(buf, len, "Waiting for a camera...");
    } else {
        snprintf(buf, len, "MJPEG %ux%u @ %.1f fps", s_format.h_res, s_format.v_res, s_format.fps);
    }
}
