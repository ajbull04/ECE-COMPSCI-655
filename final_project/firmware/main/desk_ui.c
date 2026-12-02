// Native ESP-IDF display and touch bring-up for the StackChan CoreS3 head.
// Power/reset register setup follows Espressif's CoreS3 BSP reference.
// See docs/hardware-bringup.md for sources, limitations, and wiring.
#include "desk_ui.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ili9342e_init_cmds.h"
#include "device_link.h"
#include "desk_audio.h"

#define WIDTH 320
#define HEIGHT 240
#define STRIPE_HEIGHT 8
#define I2C_TIMEOUT_MS 100

static const char *TAG = "desk_ui";
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_power;
static i2c_master_dev_handle_t s_expander;
static i2c_master_dev_handle_t s_touch;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_draw_done;
static uint8_t *s_stripe;
static SemaphoreHandle_t s_display_lock;
static atomic_bool s_ready;

static esp_err_t read_reg(i2c_master_dev_handle_t device, uint8_t reg, uint8_t *value)
{
    return i2c_master_transmit_receive(device, &reg, 1, value, 1, I2C_TIMEOUT_MS);
}

static esp_err_t write_reg(i2c_master_dev_handle_t device, uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(device, data, sizeof(data), I2C_TIMEOUT_MS);
}

static esp_err_t update_reg(i2c_master_dev_handle_t device, uint8_t reg, uint8_t clear, uint8_t set)
{
    uint8_t value;
    ESP_RETURN_ON_ERROR(read_reg(device, reg, &value), TAG, "I2C register read failed");
    return write_reg(device, reg, (value & ~clear) | set);
}

static esp_err_t add_device(uint8_t address, i2c_master_dev_handle_t *handle)
{
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = 100000,
    };
    return i2c_master_bus_add_device(s_bus, &config, handle);
}

static bool draw_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *context)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(s_draw_done, &wake);
    return wake == pdTRUE;
}

static bool ellipse(int x, int y, int cx, int cy, int rx, int ry)
{
    int dx = x - cx, dy = y - cy;
    return dx * dx * ry * ry + dy * dy * rx * rx <= rx * rx * ry * ry;
}

static esp_err_t render_face(const char *state)
{
    bool listening = strcmp(state, "listening") == 0;
    bool thinking = strcmp(state, "thinking") == 0;
    bool speaking = strcmp(state, "speaking") == 0;
    bool error = strcmp(state, "error") == 0;
    const uint16_t ink = error ? 0xf800 : thinking ? 0xf81f :
                         speaking ? 0xffe0 : listening ? 0x07e0 : 0x07ff;
    for (int top = 0; top < HEIGHT; top += STRIPE_HEIGHT) {
        for (int row = 0; row < STRIPE_HEIGHT; row++) {
            int y = top + row;
            for (int x = 0; x < WIDTH; x++) {
                bool eye = ellipse(x, y, 105, 95, 17, thinking ? 5 : listening ? 26 : 20) ||
                           ellipse(x, y, 215, 95, 17, thinking ? 5 : listening ? 26 : 20);
                if (error) {
                    int dx = abs(x - 105) < abs(x - 215) ? x - 105 : x - 215;
                    int dy = y - 95;
                    eye = abs(dx) < 20 && abs(dy) < 20 && abs(abs(dx) - abs(dy)) < 4;
                }
                // A smile at idle and an open mouth while listening.
                bool mouth = listening || speaking ?
                    (ellipse(x, y, 160, 161, 13, 18) && !ellipse(x, y, 160, 161, 8, 13)) :
                    (ellipse(x, y, 160, 141, 42, 29) && !ellipse(x, y, 160, 141, 37, 24) && y > 146);
                // Bottom bar also changes state, for easy hardware verification.
                bool bar = y >= 214 && y < 222 && x >= 60 && x < 260;
                uint16_t color = eye || mouth || bar ? ink : 0;
                size_t i = (row * WIDTH + x) * 2;
                s_stripe[i] = color >> 8;
                s_stripe[i + 1] = color & 0xff;
            }
        }
        ESP_RETURN_ON_ERROR(esp_lcd_panel_draw_bitmap(s_panel, 0, top, WIDTH,
                                                     top + STRIPE_HEIGHT, s_stripe), TAG, "LCD draw failed");
        // The DMA buffer must remain unchanged until its transfer completes.
        if (xSemaphoreTake(s_draw_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
            return ESP_ERR_TIMEOUT;
        }
    }
    return ESP_OK;
}

esp_err_t desk_ui_set_face(const char *state)
{
    if (!state || (strcmp(state, "idle") && strcmp(state, "listening") &&
                   strcmp(state, "thinking") && strcmp(state, "speaking") && strcmp(state, "error"))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready || !s_display_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_display_lock, pdMS_TO_TICKS(1500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = s_ready ? render_face(state) : ESP_ERR_INVALID_STATE;
    if (err != ESP_OK) {
        // Don't reuse a DMA buffer whose transfer may still be in flight.
        s_ready = false;
    } else {
        ESP_LOGI(TAG, "FACE APPLIED: %s", state);
    }
    xSemaphoreGive(s_display_lock);
    return err;
}

static void touch_task(void *unused)
{
    bool pressed = false;
    unsigned failures = 0;
    while (true) {
        uint8_t points = 0;
        esp_err_t err = read_reg(s_touch, 0x02, &points); // FT6336U TD_STATUS
        if (err == ESP_OK) {
            failures = 0;
            bool now_pressed = (points & 0x0f) > 0;
            if (pressed != now_pressed) {
                pressed = now_pressed;
#if CONFIG_DESK_AUDIO_TEST_ENABLE
                desk_audio_touch(pressed);
#elif CONFIG_DESK_DEVICE_LINK_ENABLE
                desk_link_touch(pressed);
#else
                ESP_LOGI(TAG, "LOCAL TOUCH TEST: %s", pressed ? "ptt_pressed" : "ptt_released");
                if (desk_ui_set_face(pressed ? "listening" : "idle") != ESP_OK) {
                    ESP_LOGE(TAG, "Display update failed; stopping local UI test");
                    break;
                }
#endif
            }
        } else if (++failures == 1 || failures % 100 == 0) {
            ESP_LOGW(TAG, "Touch read failed: %s", esp_err_to_name(err));
            // Avoid retaining a misleading listening face after the touch device fails.
            if (pressed) {
                pressed = false;
#if CONFIG_DESK_AUDIO_TEST_ENABLE
                desk_audio_touch(false);
#elif CONFIG_DESK_DEVICE_LINK_ENABLE
                desk_link_touch(false);
#else
                if (desk_ui_set_face("idle") != ESP_OK) {
                    break;
                }
#endif
            }
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    vTaskDelete(NULL);
}

esp_err_t desk_ui_start(void)
{
    const i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = GPIO_NUM_12,
        .scl_io_num = GPIO_NUM_11,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_config, &s_bus), TAG, "I2C init failed");
    ESP_RETURN_ON_ERROR(add_device(0x34, &s_power), TAG, "Power device setup failed");
    ESP_RETURN_ON_ERROR(add_device(0x58, &s_expander), TAG, "Expander setup failed");
    ESP_RETURN_ON_ERROR(add_device(0x38, &s_touch), TAG, "Touch device setup failed");

    uint8_t chip_id;
    ESP_RETURN_ON_ERROR(read_reg(s_power, 0x03, &chip_id), TAG, "AXP2101 not responding");
    ESP_LOGI(TAG, "Power controller ID: 0x%02x", chip_id);
    // AW9523: retain all unrelated pins. LCD reset=P1.1, touch reset=P0.0.
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x12, 0, 0x01), TAG, "P0 GPIO mode failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x13, 0, 0x02), TAG, "P1 GPIO mode failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x11, 0, 0x10), TAG, "P0 push-pull mode failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x02, 0x01, 0), TAG, "Touch reset low failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x03, 0x02, 0), TAG, "LCD reset low failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x04, 0x01, 0), TAG, "Touch output mode failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x05, 0x02, 0), TAG, "LCD output mode failed");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x02, 0, 0x01), TAG, "Touch reset release failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x03, 0, 0x02), TAG, "LCD reset release failed");
    vTaskDelay(pdMS_TO_TICKS(300));
    ESP_RETURN_ON_ERROR(write_reg(s_touch, 0x00, 0x00), TAG, "Touch work mode failed");
    uint8_t revision;
    ESP_RETURN_ON_ERROR(read_reg(s_touch, 0xa6, &revision), TAG, "Touch firmware ID read failed");
    ESP_LOGI(TAG, "Touch firmware ID: 0x%02x", revision);
    if (revision != 0x10 && revision != 0x12) {
        ESP_LOGW(TAG, "Unrecognized display revision; using ILI9342C defaults");
    }

    s_draw_done = xSemaphoreCreateBinary();
    s_display_lock = xSemaphoreCreateMutex();
    s_stripe = heap_caps_malloc(WIDTH * STRIPE_HEIGHT * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(s_draw_done && s_display_lock && s_stripe, ESP_ERR_NO_MEM, TAG, "LCD buffer allocation failed");
    const spi_bus_config_t spi = {
        .sclk_io_num = GPIO_NUM_36, .mosi_io_num = GPIO_NUM_37,
        .miso_io_num = -1, .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = WIDTH * STRIPE_HEIGHT * 2,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &spi, SPI_DMA_CH_AUTO), TAG, "LCD SPI failed");
    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = GPIO_NUM_3, .dc_gpio_num = GPIO_NUM_35,
        .spi_mode = 0, .pclk_hz = 20000000, .trans_queue_depth = 1,
        .on_color_trans_done = draw_done,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8,
    };
    esp_lcd_panel_io_handle_t io;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io),
                        TAG, "LCD IO failed");
    const ili9341_vendor_config_t revision_e = {
        .init_cmds = ili9342e_init_cmds,
        .init_cmds_size = sizeof(ili9342e_init_cmds) / sizeof(ili9342e_init_cmds[0]),
    };
    const esp_lcd_panel_dev_config_t panel = {
        .reset_gpio_num = -1,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 16,
        .vendor_config = revision == 0x12 ? (void *)&revision_e : NULL,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_ili9341(io, &panel, &s_panel), TAG, "LCD driver failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "LCD soft reset failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "LCD init failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, true), TAG, "LCD invert failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_panel, false), TAG, "LCD axes failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel, false, false), TAG, "LCD mirror failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "LCD enable failed");
    ESP_RETURN_ON_ERROR(render_face("idle"), TAG, "First frame failed");
    // AXP2101 DLDO1: 500 mV + 24 * 100 mV = 2.9 V, moderate backlight.
    ESP_RETURN_ON_ERROR(write_reg(s_power, 0x99, 24), TAG, "Backlight voltage failed");
    ESP_RETURN_ON_ERROR(update_reg(s_power, 0x90, 0, 0x80), TAG, "Backlight enable failed");
    s_ready = true;
    if (xTaskCreate(touch_task, "desk_touch", 4096, NULL, 4, NULL) != pdPASS) {
        s_ready = false;
        return ESP_ERR_NO_MEM;
    }
#if CONFIG_DESK_AUDIO_TEST_ENABLE
    ESP_LOGI(TAG, "UI READY: touch events will control the local audio test");
#elif CONFIG_DESK_DEVICE_LINK_ENABLE
    ESP_LOGI(TAG, "UI READY: touch events will go through the backend");
#else
    ESP_LOGI(TAG, "LOCAL UI READY: hold the screen for listening face; release for idle");
#endif
    return ESP_OK;
}

i2c_master_bus_handle_t desk_ui_i2c_bus(void)
{
    return s_bus;
}

esp_err_t desk_ui_prepare_camera(void)
{
    if (!s_bus || !s_power || !s_expander) return ESP_ERR_INVALID_STATE;
    // Official CoreS3: ALDO3=3.3V; camera reset=AW9523 P1.0.
    ESP_RETURN_ON_ERROR(write_reg(s_power, 0x94, 28), TAG, "Camera supply voltage failed");
    ESP_RETURN_ON_ERROR(update_reg(s_power, 0x90, 0, 0x04), TAG, "Camera supply enable failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x13, 0, 0x01), TAG, "Camera GPIO mode failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x03, 0x01, 0), TAG, "Camera reset low failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x05, 0x01, 0), TAG, "Camera output mode failed");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x03, 0, 0x01), TAG, "Camera reset release failed");
    vTaskDelay(pdMS_TO_TICKS(50));
    return ESP_OK;
}

esp_err_t desk_ui_prepare_audio(void)
{
    ESP_RETURN_ON_FALSE(s_bus && s_ready, ESP_ERR_INVALID_STATE, TAG, "Head UI/bus must initialize before audio");
    // AXP2101 ALDO1 supplies the amplifier logic at 1.8 V; ALDO2 supplies
    // the microphone ADC at 3.3 V. Both regulators share enable register 0x90.
    ESP_RETURN_ON_ERROR(write_reg(s_power, 0x92, 13), TAG, "Speaker LDO voltage failed");
    ESP_RETURN_ON_ERROR(write_reg(s_power, 0x93, 28), TAG, "Microphone LDO voltage failed");
    ESP_RETURN_ON_ERROR(update_reg(s_power, 0x90, 0, 0x03), TAG, "Audio LDO enable failed");
    // AW9523 P0.2 is the shared audio reset/enable. Preserve touch/LCD pins.
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x12, 0, 0x04), TAG, "Audio GPIO mode failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x02, 0x04, 0), TAG, "Audio reset low failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x04, 0x04, 0), TAG, "Audio output mode failed");
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x02, 0, 0x04), TAG, "Audio reset release failed");
    vTaskDelay(pdMS_TO_TICKS(50));
    return ESP_OK;
}
