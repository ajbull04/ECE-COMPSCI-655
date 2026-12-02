// ------ ESP-IDF and LVGL includes ------
#include "driver/gpio.h"       // GPIO driver for controlling LCD backlight
#include "driver/spi_master.h" // SPI master driver for LCD communication
#include "esp_err.h"           // Error handling macros and types
#include "esp_lcd_panel_io.h"  // LCD panel IO abstraction
#include "esp_lcd_panel_ops.h" // LCD panel operations (reset, mirror, etc.)
#include "esp_log.h"           // Logging utilities
#include "esp_lvgl_port.h"     // ESP LVGL port component
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h" // LVGL graphics library
#include "pin_config.h"
#include "esp_adc/adc_oneshot.h"// ADC driver
#include <stdio.h>
#include <stdatomic.h>

static const char *TAG = "lab2_task3";
static adc_oneshot_unit_handle_t adc2_handle;
static atomic_bool read_requested = false;

#define BUTTON_DEBOUNCE_US 200000
#define ADC_MAX_RAW 4095.0f
#define ADC_MAX_MV 3600.0f // Lab 2's specified approximation, not calibration.

// Board-specific pin and display configuration
#include "esp32s3_box_lcd_config.h"

// GUI setup function
static lv_disp_t *gui_setup(void) {
  // LCD backlight control pin configuration
  ESP_LOGI(TAG, "Turn off LCD backlight");
  gpio_config_t bk_gpio_config = {.mode = GPIO_MODE_OUTPUT,
                                  .pin_bit_mask = 1ULL
                                                  << EXAMPLE_PIN_NUM_BK_LIGHT};
  ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));

  // Configure and initialize the SPI bus for LCD communication
  ESP_LOGI(TAG, "Initialize SPI bus");
  spi_bus_config_t bus_config = {
      .sclk_io_num = EXAMPLE_PIN_NUM_SCLK,
      .mosi_io_num = EXAMPLE_PIN_NUM_MOSI,
      .miso_io_num = EXAMPLE_PIN_NUM_MISO,
      .quadwp_io_num = -1,
      .quadhd_io_num = -1,
      .max_transfer_sz = EXAMPLE_LCD_H_RES * 80 * sizeof(uint16_t),
  };
  ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO));

  // Set up the panel IO (SPI interface to the LCD)
  ESP_LOGI(TAG, "Install panel IO");
  esp_lcd_panel_io_handle_t io_handle = NULL;
  esp_lcd_panel_io_spi_config_t io_config = {
      .dc_gpio_num = EXAMPLE_PIN_NUM_LCD_DC,
      .cs_gpio_num = EXAMPLE_PIN_NUM_LCD_CS,
      .pclk_hz = EXAMPLE_LCD_PIXEL_CLOCK_HZ,
      .lcd_cmd_bits = EXAMPLE_LCD_CMD_BITS,
      .lcd_param_bits = EXAMPLE_LCD_PARAM_BITS,
      .spi_mode = 0,
      .trans_queue_depth = 10,
  };
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST,
                                           &io_config, &io_handle));
  // Set up the LCD panel driver (ILI9341)
  ESP_LOGI(TAG, "Install ILI9341 panel driver");
  esp_lcd_panel_handle_t panel_handle = NULL;
  esp_lcd_panel_dev_config_t panel_config = {
      .reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST,
      .flags.reset_active_high = 1,
      .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
      .bits_per_pixel = 16,
  };
  ESP_ERROR_CHECK(
      esp_lcd_new_panel_ili9341(io_handle, &panel_config, &panel_handle));
  ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle)); // Reset the panel
  ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));  // Initialize the panel
  ESP_ERROR_CHECK(
      esp_lcd_panel_disp_on_off(panel_handle, true)); // Turn on display

  // Turn on the LCD backlight
  ESP_LOGI(TAG, "Turn on LCD backlight");
  gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_ON_LEVEL);

  // LVGL initialization using port component
  ESP_LOGI(TAG, "Initialize LVGL library");
  const lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
  ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

  const lvgl_port_display_cfg_t disp_cfg = {
      .io_handle = io_handle,
      .panel_handle = panel_handle,
      .buffer_size = EXAMPLE_LCD_H_RES * EXAMPLE_LVGL_DRAW_BUF_LINES,
      .double_buffer = true,
      .hres = EXAMPLE_LCD_H_RES,
      .vres = EXAMPLE_LCD_V_RES,
      .monochrome = false,
      .flags = {.swap_bytes = true},
      .rotation = {
          .swap_xy = false,
          .mirror_x = true,
          .mirror_y = true,
      }};
  lv_disp_t *disp = lvgl_port_add_disp(&disp_cfg);

  ESP_ERROR_CHECK(disp != NULL ? ESP_OK : ESP_ERR_NO_MEM);
  return disp;
}

// Use the lab example: ADC1 channel 0 is GPIO 1 on ESP32-S3.
static void temperature_adc_init(void) {

    // 1. Initialize the ADC Unit Handle
    adc_oneshot_unit_init_cfg_t init_config = {
        .unit_id = ADC_UNIT_2,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc2_handle));

    // 2. Configure the Channel (attached to the handle)
    adc_oneshot_chan_cfg_t config = {
        .bitwidth = ADC_BITWIDTH_12,
        .atten = ADC_ATTEN_DB_12,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc2_handle, ADC_CHANNEL_1, &config));

    // // 3. Read using the handle
    // int raw;
    // adc_oneshot_read(adc1_handle, ADC_CHANNEL_0, &raw);
    // printf("New Raw: %d\n", raw);
}

static esp_err_t read_temperature(float *temperature_f) {
    int raw;
    esp_err_t err = adc_oneshot_read(adc2_handle, ADC_CHANNEL_1, &raw);
    if (err != ESP_OK) {
        return err;
    }

    float millivolts = raw * ADC_MAX_MV / ADC_MAX_RAW;
    float temperature_c = (millivolts - 500.0f) / 10.0f;
    *temperature_f = temperature_c * 9.0f / 5.0f + 32.0f;
    ESP_LOGI(TAG, "Raw: %d, voltage: %.1f mV, temperature: %.1f F",
             raw, (double)millivolts, (double)*temperature_f);
    return ESP_OK;
}

// Clear the previous screen and replace it with a single centered message.
static void display_message(lv_disp_t *disp, const char *text) {
    lvgl_port_lock(0);
    lv_obj_t *scr = lv_disp_get_scr_act(disp);
    lv_obj_clean(scr);
    lv_obj_t *label = lv_label_create(scr);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_center(label);
    lvgl_port_unlock();
}

// Request a reading; the main loop performs the ADC and LCD operations.
static void IRAM_ATTR button_isr_handler(void *arg) {
    static int64_t last_press_us = -BUTTON_DEBOUNCE_US;
    int64_t now = esp_timer_get_time();
    if (now - last_press_us < BUTTON_DEBOUNCE_US) {
        return;
    }
    last_press_us = now;

    atomic_store(&read_requested, true);
}

void app_main(void) {
    temperature_adc_init();
    lv_disp_t *disp = gui_setup();
    display_message(disp, "Press button to read temperature");

    gpio_config_t button_config = {
        .pin_bit_mask = 1ULL << BUTTON_PIN0,
        .mode = GPIO_MODE_INPUT,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&button_config));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(
        BUTTON_PIN0, button_isr_handler, disp));

    while (true) {

        if (atomic_exchange(&read_requested, false)) {
            float temperature_f;
            esp_err_t err = read_temperature(&temperature_f);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "ADC read failed: %s", esp_err_to_name(err));
                display_message(disp, "ADC read failed. Press to retry.");
            } else {
                char text[64];
                snprintf(text, sizeof(text), "Temp: %.1f °F", (double)temperature_f);
                display_message(disp, text);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

}
