#pragma once

/**
 * @file uvc_camera.h
 * @brief Simple wrapper around the ESP-IDF USB Host Library and the
 *        usb_host_uvc driver for capturing MJPEG frames from a USB camera.
 *
 * Typical use:
 *
 *     uvc_camera_start();
 *     ...
 *     uvc_camera_frame_t cam;
 *     if (uvc_camera_get_fresh_frame(&cam, pdMS_TO_TICKS(2000))) {
 *         // cam.frame->data points to cam.frame->data_len bytes of JPEG data
 *         uvc_camera_release_frame(&cam);
 *     }
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "usb/uvc_host.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The USB host is started this long after uvc_camera_start(). Until then, the
 * USB-C port of the ESP32-S3-BOX-3 keeps working as the USB serial port, so
 * that you can press RESET and run `idf.py flash` within this window.
 */
#ifndef USB_START_DELAY_MS
#define USB_START_DELAY_MS 5000
#endif

/** Requested video mode. The closest MJPEG mode is used if it is not supported. */
#define UVC_CAMERA_WIDTH 320
#define UVC_CAMERA_HEIGHT 240

/** Number of frame buffers owned by the driver. */
#define UVC_CAMERA_FRAME_BUFFERS 3

/** A frame borrowed from the driver. */
typedef struct {
    uvc_host_frame_t *frame; /*!< frame->data, frame->data_len: JPEG data */
    uint32_t generation;     /*!< Internal: identifies the camera session */
} uvc_camera_frame_t;

/**
 * @brief Start the USB host and the UVC driver in the background.
 *
 * Returns immediately. The USB host is started after USB_START_DELAY_MS, and a
 * camera can be plugged in at any time (also later, or again after it was
 * unplugged).
 *
 * @return ESP_OK on success, or an error if the background task could not be
 *         created. Further calls have no effect.
 */
esp_err_t uvc_camera_start(void);

/** @brief Check whether a camera is connected and streaming. */
bool uvc_camera_connected(void);

/**
 * @brief Get the next frame in order (for continuous video).
 *
 * @param[out] cam     The borrowed frame. Return it with uvc_camera_release_frame().
 * @param[in]  timeout Maximum time to wait for a frame.
 * @return true if a frame was received, false on timeout.
 */
bool uvc_camera_get_frame(uvc_camera_frame_t *cam, TickType_t timeout);

/**
 * @brief Discard the queued frames and wait for a new frame (for a single
 *        capture). The frame shows the scene after the call.
 *
 * @param[out] cam     The borrowed frame. Return it with uvc_camera_release_frame().
 * @param[in]  timeout Maximum time to wait for a frame.
 * @return true if a frame was received, false on timeout.
 */
bool uvc_camera_get_fresh_frame(uvc_camera_frame_t *cam, TickType_t timeout);

/** @brief Return a frame to the driver. Safe to call after the camera was unplugged. */
void uvc_camera_release_frame(uvc_camera_frame_t *cam);

/**
 * @brief Write a one-line status report of the camera (e.g., for the LCD).
 *
 * Examples: "USB host starts in 3 s", "Waiting for a camera...",
 * "MJPEG 320x240 @ 30.0 fps".
 *
 * @param[out] buf Output buffer.
 * @param[in]  len Size of the output buffer (64 bytes are enough).
 */
void uvc_camera_describe(char *buf, size_t len);

#ifdef __cplusplus
}
#endif
