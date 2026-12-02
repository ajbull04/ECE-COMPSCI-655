// ------ ESP-IDF and LVGL includes ------
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include <stdio.h>
#include <string.h>

// JPEG decoder (esp_new_jpeg)
#include "esp_jpeg_dec.h"

// USB camera wrapper (components/uvc_camera)
#include "uvc_camera.h"

// Board-specific pin and display configuration
#include "esp32s3_box_lcd_config.h"
#include "pin_config.h"

static const char *TAG = "lab6";

static lv_display_t *disp;
static lv_obj_t *canvas;
static lv_obj_t *status_label;
static uint16_t *pixels;
static uint16_t *decode_pixels;
static unsigned capture_count = 0;

static void button_isr_handler(void *arg) {
    // Ignore further edges until this press has been handled and released.
    gpio_intr_disable((gpio_num_t)BUTTON_PIN0);
    BaseType_t task_woken = pdFALSE;
    vTaskNotifyGiveFromISR((TaskHandle_t)arg, &task_woken);
    if (task_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

// Update the text without removing the captured image.
static void display_status(const char *text) {
    lvgl_port_lock(0);
    lv_label_set_text(status_label, text);
    lvgl_port_unlock();
}

static void capture_frame(void) {
    uvc_camera_frame_t cam = {};
    if (!uvc_camera_get_fresh_frame(&cam, pdMS_TO_TICKS(2000))) {
        display_status("No camera frame. Try again.");
        return;
    }

    // Save the size before releasing the camera's borrowed buffer.
    size_t jpeg_size = cam.frame->data_len;
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t decoder = NULL;
    jpeg_error_t err = jpeg_dec_open(&config, &decoder);
    if (err != JPEG_ERR_OK) {
        uvc_camera_release_frame(&cam);
        display_status("Could not open JPEG decoder");
        return;
    }

    jpeg_dec_io_t io = {};
    io.inbuf = cam.frame->data;
    io.inbuf_len = (int)jpeg_size;
    jpeg_dec_header_info_t info = {};
    err = jpeg_dec_parse_header(decoder, &io, &info);
    bool correct_size = info.width == UVC_CAMERA_WIDTH &&
                        info.height == UVC_CAMERA_HEIGHT;
    double decode_ms = 0;
    if (err == JPEG_ERR_OK && correct_size) {
        // Decode separately so LVGL can keep displaying the previous image.
        io.outbuf = (uint8_t *)decode_pixels;
        int64_t start = esp_timer_get_time();
        err = jpeg_dec_process(decoder, &io);
        decode_ms = (esp_timer_get_time() - start) / 1000.0;
    }
    jpeg_error_t close_err = jpeg_dec_close(decoder);
    uvc_camera_release_frame(&cam);

    char text[128];
    if (err != JPEG_ERR_OK || close_err != JPEG_ERR_OK) {
        snprintf(text, sizeof(text), "JPEG error: %d (close: %d)", err, close_err);
        display_status(text);
        return;
    }
    if (!correct_size) {
        snprintf(text, sizeof(text), "Unsupported image: %ux%u (need 320x240)",
                 (unsigned)info.width, (unsigned)info.height);
        display_status(text);
        return;
    }

    capture_count++;
    snprintf(text, sizeof(text), "#%u  %ux%u  JPEG %.1f kB  decode %.0f ms",
             capture_count, (unsigned)info.width, (unsigned)info.height,
             jpeg_size / 1024.0, decode_ms);
    lvgl_port_lock(0);
    memcpy(pixels, decode_pixels, UVC_CAMERA_WIDTH * UVC_CAMERA_HEIGHT * 2);
    lv_obj_invalidate(canvas);
    lv_label_set_text(status_label, text);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "%s", text);
}

// GUI setup function: initializes the LCD and LVGL, returns the display handle
static lv_display_t *gui_setup(void) {
    ESP_LOGI(TAG, "Turn off LCD backlight");

    gpio_config_t bk_gpio_config = {};
    bk_gpio_config.mode = GPIO_MODE_OUTPUT;
    bk_gpio_config.pin_bit_mask = 1ULL << EXAMPLE_PIN_NUM_BK_LIGHT;
    ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));

    ESP_LOGI(TAG, "Initialize SPI bus");

    spi_bus_config_t bus_config = {};
    bus_config.sclk_io_num = EXAMPLE_PIN_NUM_SCLK;
    bus_config.mosi_io_num = EXAMPLE_PIN_NUM_MOSI;
    bus_config.miso_io_num = EXAMPLE_PIN_NUM_MISO;
    bus_config.quadwp_io_num = -1;
    bus_config.quadhd_io_num = -1;
    bus_config.max_transfer_sz = EXAMPLE_LCD_H_RES * 80 * sizeof(uint16_t);
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO));

    ESP_LOGI(TAG, "Install panel IO");

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {};
    io_config.cs_gpio_num = EXAMPLE_PIN_NUM_LCD_CS;
    io_config.dc_gpio_num = EXAMPLE_PIN_NUM_LCD_DC;
    io_config.spi_mode = 0;
    io_config.pclk_hz = EXAMPLE_LCD_PIXEL_CLOCK_HZ;
    io_config.trans_queue_depth = 10;
    io_config.lcd_cmd_bits = EXAMPLE_LCD_CMD_BITS;
    io_config.lcd_param_bits = EXAMPLE_LCD_PARAM_BITS;
    ESP_ERROR_CHECK(
        esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io_handle));

    ESP_LOGI(TAG, "Install ILI9341 panel driver");

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_dev_config_t panel_config = {};
    panel_config.reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST;
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
    panel_config.bits_per_pixel = 16;
    panel_config.flags.reset_active_high = 1;
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io_handle, &panel_config, &panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

    ESP_LOGI(TAG, "Turn on LCD backlight");

    gpio_set_level((gpio_num_t)EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_ON_LEVEL);

    ESP_LOGI(TAG, "Initialize LVGL library");

    const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

    lvgl_port_display_cfg_t disp_cfg = {};
    disp_cfg.io_handle = io_handle;
    disp_cfg.panel_handle = panel_handle;
    disp_cfg.buffer_size = EXAMPLE_LCD_H_RES * EXAMPLE_LVGL_DRAW_BUF_LINES;
    disp_cfg.double_buffer = true;
    disp_cfg.hres = EXAMPLE_LCD_H_RES;
    disp_cfg.vres = EXAMPLE_LCD_V_RES;
    disp_cfg.monochrome = false;
    disp_cfg.rotation.swap_xy = false;
    disp_cfg.rotation.mirror_x = true;
    disp_cfg.rotation.mirror_y = true;
    disp_cfg.flags.swap_bytes = true;
    return lvgl_port_add_disp(&disp_cfg);
}

// ESP-IDF calls app_main() from C, so it must not get a C++ (mangled) name
extern "C" void app_main(void) {
    // Initialize the LCD and LVGL. Use the display handle `disp` to create
    // LVGL objects, and hold the LVGL lock (lvgl_port_lock/unlock) around
    // every LVGL call from your own tasks.
    disp = gui_setup();
    ESP_ERROR_CHECK(disp ? ESP_OK : ESP_ERR_NO_MEM);

    // Allocate once and reuse for every button press, as in Task 1.
    const size_t image_bytes = UVC_CAMERA_WIDTH * UVC_CAMERA_HEIGHT * 2;
    pixels = (uint16_t *)heap_caps_aligned_alloc(16, image_bytes, MALLOC_CAP_SPIRAM);
    decode_pixels = (uint16_t *)heap_caps_aligned_alloc(16, image_bytes, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(pixels && decode_pixels ? ESP_OK : ESP_ERR_NO_MEM);
    memset(pixels, 0, image_bytes);

    lvgl_port_lock(0);
    canvas = lv_canvas_create(lv_display_get_screen_active(disp));
    lv_canvas_set_buffer(canvas, pixels, UVC_CAMERA_WIDTH, UVC_CAMERA_HEIGHT,
                         LV_COLOR_FORMAT_RGB565);
    // Create the label after the canvas so it appears on top of the image.
    status_label = lv_label_create(lv_display_get_screen_active(disp));
    lv_obj_set_width(status_label, EXAMPLE_LCD_H_RES);
    lv_label_set_long_mode(status_label, LV_LABEL_LONG_WRAP);
    lv_obj_align(status_label, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_set_style_bg_color(status_label, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(status_label, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(status_label, lv_color_white(), 0);
    lvgl_port_unlock();

    // GPIO40: external button between the pin and 3V3, active high.
    gpio_config_t button_config = {};
    button_config.pin_bit_mask = 1ULL << BUTTON_PIN0;
    button_config.mode = GPIO_MODE_INPUT;
    button_config.pull_down_en = GPIO_PULLDOWN_ENABLE;
    button_config.pull_up_en = GPIO_PULLUP_DISABLE;
    button_config.intr_type = GPIO_INTR_POSEDGE;
    ESP_ERROR_CHECK(gpio_config(&button_config));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add((gpio_num_t)BUTTON_PIN0,
                                       button_isr_handler, xTaskGetCurrentTaskHandle()));
    ESP_ERROR_CHECK(uvc_camera_start());

    int64_t last_status = -1000000;
    while (true) {
        // Sleep until the interrupt signals a press, or refresh status after a timeout.
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100)) > 0) {
            vTaskDelay(pdMS_TO_TICKS(30));
            if (gpio_get_level((gpio_num_t)BUTTON_PIN0) == 1) {
                capture_frame();
                // Leave capture errors visible before refreshing camera status.
                last_status = esp_timer_get_time() + 2000000;
            }
            // Require 30 ms of stable release before accepting another press.
            int released_samples = 0;
            while (released_samples < 3) {
                vTaskDelay(pdMS_TO_TICKS(10));
                released_samples = gpio_get_level((gpio_num_t)BUTTON_PIN0) == 0
                                       ? released_samples + 1 : 0;
            }
            ESP_ERROR_CHECK(gpio_intr_enable((gpio_num_t)BUTTON_PIN0));
        }
        int64_t now = esp_timer_get_time();
        // Until the first capture, show startup / camera connection status.
        if (capture_count == 0 && now - last_status >= 1000000) {
            char status[128];
            uvc_camera_describe(status, sizeof(status));
            display_status(status);
            last_status = now;
        }
    }
}
