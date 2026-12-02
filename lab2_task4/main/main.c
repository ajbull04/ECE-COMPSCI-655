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
#include "esp_adc/adc_oneshot.h" // ADC oneshot driver
#include <stdio.h>
#include <stdatomic.h>
#include <inttypes.h>
#include <string.h>

static const char *TAG = "lab2_task4";
static lv_disp_t *disp;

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
  lvgl_port_init(&lvgl_cfg);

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

  return disp;
}

// GPIO 12 on ESP32-S3 is ADC2 channel 1, matching Task 3's wiring.
static adc_oneshot_unit_handle_t adc2_handle;
static esp_timer_handle_t sample_timer;
static atomic_uint pending_samples = 0;
static atomic_bool reset_requested = false;
static lv_obj_t *log_label;
static uint32_t sample_counter;

#define MAX_LOG_LINES 12
#define LOG_LINE_SIZE 64
static char log_lines[MAX_LOG_LINES][LOG_LINE_SIZE];
static unsigned line_count;
static unsigned visible_lines;

static void temperature_adc_init(void) {
  adc_oneshot_unit_init_cfg_t init_config = {.unit_id = ADC_UNIT_2};
  ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc2_handle));
  adc_oneshot_chan_cfg_t config = {
      .bitwidth = ADC_BITWIDTH_12,
      .atten = ADC_ATTEN_DB_12,
  };
  ESP_ERROR_CHECK(adc_oneshot_config_channel(
      adc2_handle, ADC_CHANNEL_1, &config));
}

static esp_err_t read_temperature(float *temperature_f) {
  int raw;
  esp_err_t err = adc_oneshot_read(adc2_handle, ADC_CHANNEL_1, &raw);
  if (err != ESP_OK) {
    return err;
  }
  // Use the lab's specified 3600 mV approximation.
  float millivolts = raw * 3600.0f / 4095.0f;
  *temperature_f = ((millivolts - 500.0f) / 10.0f) * 9.0f / 5.0f + 32.0f;
  ESP_LOGI(TAG, "Raw: %d, voltage: %.1f mV, temperature: %.1f F",
           raw, (double)millivolts, (double)*temperature_f);
  return ESP_OK;
}

static void sample_timer_callback(void *arg) {
  atomic_fetch_add(&pending_samples, 1);
}

static void IRAM_ATTR button_isr_handler(void *arg) {
  static int64_t last_press_us = -200000;
  int64_t now = esp_timer_get_time();
  if (now - last_press_us < 200000) {
    return;
  }
  last_press_us = now;
  atomic_store(&reset_requested, true);
}

static void log_display_init(void) {
  lvgl_port_lock(0);
  lv_obj_t *scr = lv_disp_get_scr_act(disp);
  lv_obj_clean(scr);
  log_label = lv_label_create(scr);
  lv_obj_set_style_text_font(log_label, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_line_space(log_label, 4, 0);
  lv_obj_set_width(log_label, EXAMPLE_LCD_H_RES - 20);
  lv_label_set_long_mode(log_label, LV_LABEL_LONG_CLIP);
  lv_obj_align(log_label, LV_ALIGN_TOP_LEFT, 10, 10);
  lv_label_set_text(log_label, "");
  lv_obj_update_layout(scr);
  int line_height = lv_font_montserrat_14.line_height;
  int spacing = lv_obj_get_style_text_line_space(log_label, 0);
  visible_lines = (lv_obj_get_height(scr) - 20 + spacing) /
                  (line_height + spacing);
  if (visible_lines < 1) visible_lines = 1;
  if (visible_lines > MAX_LOG_LINES) visible_lines = MAX_LOG_LINES;
  lvgl_port_unlock();
}

static void append_log_line(const char *line) {
  if (line_count == visible_lines) {
    memmove(log_lines[0], log_lines[1],
            (line_count - 1) * sizeof(log_lines[0]));
    line_count--;
  }
  snprintf(log_lines[line_count++], LOG_LINE_SIZE, "%s", line);

  char text[MAX_LOG_LINES * LOG_LINE_SIZE];
  size_t used = 0;
  text[0] = '\0';
  for (unsigned i = 0; i < line_count; ++i) {
    used += snprintf(text + used, sizeof(text) - used,
                     "%s%s", i == 0 ? "" : "\n", log_lines[i]);
  }
  lvgl_port_lock(0);
  lv_label_set_text(log_label, text);
  lvgl_port_unlock();
}

void app_main(void) {
  // Initialize GUI and get display handle
  disp = gui_setup();
  ESP_ERROR_CHECK(disp != NULL ? ESP_OK : ESP_ERR_NO_MEM);
  log_display_init();
  temperature_adc_init();

  // Rising-edge button event, with external bias as in the existing wiring.
  gpio_config_t button_config = {
      .pin_bit_mask = 1ULL << BUTTON_PIN0,
      .mode = GPIO_MODE_INPUT,
      .intr_type = GPIO_INTR_POSEDGE,
  };
  ESP_ERROR_CHECK(gpio_config(&button_config));
  ESP_ERROR_CHECK(gpio_install_isr_service(0));
  ESP_ERROR_CHECK(gpio_isr_handler_add(BUTTON_PIN0, button_isr_handler, NULL));

  esp_timer_create_args_t timer_args = {
      .callback = sample_timer_callback,
      .name = "temperature_1hz",
  };
  ESP_ERROR_CHECK(esp_timer_create(&timer_args, &sample_timer));
  ESP_ERROR_CHECK(esp_timer_start_periodic(sample_timer, 1000000));

  while (true) {
    if (atomic_exchange(&reset_requested, false)) {
      sample_counter = 0;
      line_count = 0;
      atomic_exchange(&pending_samples, 0);
      lvgl_port_lock(0);
      lv_label_set_text(log_label, "");
      lvgl_port_unlock();
    }

    unsigned samples = atomic_exchange(&pending_samples, 0);
    for (unsigned i = 0; i < samples; ++i) {
      // Give a reset priority over any queued measurements.
      if (atomic_load(&reset_requested)) break;
      sample_counter++;
      float temperature_f;
      esp_err_t err = read_temperature(&temperature_f);
      char line[LOG_LINE_SIZE];
      if (err == ESP_OK) {
        snprintf(line, sizeof(line), "Temp #%" PRIu32 ": %.1f °F",
                 sample_counter, (double)temperature_f);
      } else {
        ESP_LOGE(TAG, "ADC read failed: %s", esp_err_to_name(err));
        snprintf(line, sizeof(line), "Temp #%" PRIu32 ": ADC error",
                 sample_counter);
      }
      append_log_line(line);
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}
