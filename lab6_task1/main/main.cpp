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

// JPEG decoder (esp_new_jpeg)
#include "esp_jpeg_dec.h"

// Object detection (coco_detect, ESP-DL)
#include "coco_detect.hpp"
#include "dl_image.hpp"
#include "dl_image_jpeg.hpp"

// Names of the 80 COCO categories
#include "coco_labels.h"

// Board-specific pin and display configuration
#include "esp32s3_box_lcd_config.h"
#include "pin_config.h"

static const char *TAG = "lab6";
extern const uint8_t test_image_start[] asm("_binary_test_image_jpg_start");
extern const uint8_t test_image_end[] asm("_binary_test_image_jpg_end");

static lv_display_t *disp;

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
static void display_message(lv_disp_t *disp, const char *text) {
    lvgl_port_lock(0);
    lv_obj_t *scr = lv_disp_get_scr_act(disp);
    lv_obj_clean(scr);
    lv_obj_t *label = lv_label_create(scr);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_line_space(label, 4, 0);
    lv_obj_set_size(label, EXAMPLE_LCD_H_RES - 16, EXAMPLE_LCD_V_RES - 16);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    lv_obj_align(label, LV_ALIGN_TOP_LEFT, 8, 8);
    lvgl_port_unlock();
}

// ESP-IDF calls app_main() from C, so it must not get a C++ (mangled) name
extern "C" void app_main(void) {
    // Initialize the LCD and LVGL. Use the display handle `disp` to create
    // LVGL objects, and hold the LVGL lock (lvgl_port_lock/unlock) around
    // every LVGL call from your own tasks.
    disp = gui_setup();

    // Write your code here. The test image main/test_image.jpg is embedded into
    // the firmware (see main/CMakeLists.txt); declare test_image_start and
    // test_image_end to access it.

    // Once at startup: the decoder requires a 16-byte aligned output buffer,
    // i.e., its address must be a multiple of 16.
    uint16_t *pixels = (uint16_t *)heap_caps_aligned_alloc(16, 320 * 240 * 2, MALLOC_CAP_SPIRAM);

    static lv_obj_t *canvas;

    // Once at startup (disp is the display handle from the template's display setup):
    lvgl_port_lock(0);
    canvas = lv_canvas_create(lv_display_get_screen_active(disp));
    lv_canvas_set_buffer(canvas, pixels, 320, 240, LV_COLOR_FORMAT_RGB565);
    lvgl_port_unlock();

    // For each image:
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;   // one uint16_t per pixel, little-endian
                                                        // (low byte first, as in the ESP32-S3 memory)

    jpeg_dec_handle_t decoder = NULL;
    jpeg_dec_open(&config, &decoder);

    jpeg_dec_io_t io = {};
    io.inbuf = (uint8_t *)test_image_start;              // cast: test_image_start is const
    io.inbuf_len = (int)(test_image_end - test_image_start);
    jpeg_dec_header_info_t info;
    jpeg_dec_parse_header(decoder, &io, &info);          // info.width, info.height

    io.outbuf = (uint8_t *)pixels;
    jpeg_dec_process(decoder, &io);
    jpeg_dec_close(decoder);

    // After each decode:
    lvgl_port_lock(0);
    lv_obj_invalidate(canvas);
    lvgl_port_unlock();

    // Once at startup: creating the detector loads the model.
    COCODetect *detector = new COCODetect();
    detector->set_score_thr(0.4f);
    detector->set_nms_thr(0.7f);

    // For each inference:

    dl::image::img_t img = {};
    img.data = pixels;
    img.width = 320;
    img.height = 240;
    img.pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565LE;

    int64_t start = esp_timer_get_time();
    std::list<dl::detect::result_t> &results = detector->run(img);
    int64_t end = esp_timer_get_time();
    int ct = 0;

    for (auto &r : results) {
        r.limit_box(320, 240);   // clip the box to the image
        // r.category : index of the category, 0..79 (see coco_labels.h)
        // r.score    : score (confidence) of the detection, 0..1
        // r.box      : [x1, y1, x2, y2] in the coordinates of img
        ct++;
        char text[100];
        snprintf(text, sizeof(text),"%s  %.2f%%", coco_labels[r.category], r.score);

        ESP_LOGI(TAG, "%s [(%d,%d),(%d,%d)]",text,r.box[0],r.box[1],r.box[2],r.box[3]);

        int x1 = r.box[0], y1 = r.box[1], x2 = r.box[2], y2 = r.box[3];
        lv_color_t color = lv_color_hex(0xFF5050);   // choose any color, e.g., one per category

        lvgl_port_lock(0);
        lv_layer_t layer;
        lv_canvas_init_layer(canvas, &layer);

        // The bounding box: a rectangle with a 2-pixel border and no fill
        lv_draw_rect_dsc_t box_dsc;
        lv_draw_rect_dsc_init(&box_dsc);
        box_dsc.bg_opa = LV_OPA_TRANSP;
        box_dsc.border_color = color;
        box_dsc.border_width = 2;
        lv_area_t box_area = {x1, y1, x2, y2};
        lv_draw_rect(&layer, &box_dsc, &box_area);

        // The size of the caption in pixels
        lv_point_t size;
        lv_text_get_size(&size, text, &lv_font_montserrat_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int tx = x1, ty = (y1 >= size.y + 2) ? y1 - size.y - 2 : y1;   // above the box if there is room

        // The background of the caption: a filled rectangle in the color of the box
        lv_draw_rect_dsc_t bg_dsc;
        lv_draw_rect_dsc_init(&bg_dsc);
        bg_dsc.bg_color = color;
        bg_dsc.bg_opa = LV_OPA_COVER;
        lv_area_t bg_area = {tx, ty, tx + size.x + 3, ty + size.y + 1};
        lv_draw_rect(&layer, &bg_dsc, &bg_area);

        // The caption
        lv_draw_label_dsc_t text_dsc;
        lv_draw_label_dsc_init(&text_dsc);
        text_dsc.font = &lv_font_montserrat_12;
        text_dsc.color = lv_color_white();
        text_dsc.text = text;
        text_dsc.text_local = 1;   // LVGL keeps its own copy of the string
        lv_area_t text_area = {tx + 2, ty, tx + 2 + size.x, ty + size.y};
        lv_draw_label(&layer, &text_dsc, &text_area);

        lv_canvas_finish_layer(canvas, &layer);   // render into the canvas buffer
        lvgl_port_unlock();
    }
    vTaskDelay(pdMS_TO_TICKS(10000));
    
    char text[100];
    snprintf(text, sizeof(text),"YOLO11n: {%d} object(s) in {%.1f} s", ct, (end - start) / 1000000.0);
    display_message(disp,text);
    
    
}
