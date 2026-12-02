// ------ ESP-IDF and LVGL includes ------
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "pin_config.h"
#include <stdio.h>
#include <stdatomic.h>
// MPU6050
#include "mpu6050.h"
#include "unity.h"

// Board-specific pin and display configuration
#include "esp32s3_box_lcd_config.h"

static const char *TAG = "lab3_task4";

#define I2C_MASTER_NUM I2C_NUM_0  /*!< I2C port number for master dev */
#define I2C_MASTER_FREQ_HZ 400000 /*!< I2C master clock frequency */
#define MPU6050_I2C_SDA 13
#define MPU6050_I2C_SCL 42
static atomic_bool read_requested = false;
#define WINDOW_SIZE 10
#define SAMPLE_PERIOD_US 100000
static esp_timer_handle_t sample_timer;

typedef struct {
    mpu6050_acce_value_t acceleration;
    mpu6050_gyro_value_t rotation;
} imu_reading_t;

static imu_reading_t readings[WINDOW_SIZE];
static unsigned next_reading;
static unsigned reading_count;

static mpu6050_handle_t mpu6050_dev = NULL;
static lv_disp_t *disp;

static void i2c_bus_init(void) {
  i2c_config_t conf;
  conf.mode = I2C_MODE_MASTER;
  conf.sda_io_num = (gpio_num_t)MPU6050_I2C_SDA;
  conf.sda_pullup_en = GPIO_PULLUP_ENABLE;
  conf.scl_io_num = (gpio_num_t)MPU6050_I2C_SCL;
  conf.scl_pullup_en = GPIO_PULLUP_ENABLE;
  conf.master.clk_speed = I2C_MASTER_FREQ_HZ;
  conf.clk_flags = I2C_SCLK_SRC_FLAG_FOR_NOMAL;

  esp_err_t ret = i2c_param_config(I2C_MASTER_NUM, &conf);
  TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, ret, "I2C config returned error");

  ret = i2c_driver_install(I2C_MASTER_NUM, conf.mode, 0, 0, 0);
  TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, ret, "I2C install returned error");
}

// MPU6050 sensor setup function
static void mpu6050_setup(void) {
  i2c_bus_init();
  mpu6050_dev = mpu6050_create(I2C_MASTER_NUM, 0x68u);
  ESP_ERROR_CHECK(mpu6050_dev != NULL ? ESP_OK : ESP_ERR_NO_MEM);
  ESP_ERROR_CHECK(mpu6050_config(mpu6050_dev, ACCE_FS_4G, GYRO_FS_500DPS));
  ESP_ERROR_CHECK(mpu6050_wake_up(mpu6050_dev));
  ESP_LOGI(TAG, "MPU6050 sensor initialized");
}

// GUI setup function
static lv_disp_t *gui_setup(void) {
  ESP_LOGI(TAG, "Turn off LCD backlight");
  gpio_config_t bk_gpio_config = {.mode = GPIO_MODE_OUTPUT,
                                  .pin_bit_mask = 1ULL
                                                  << EXAMPLE_PIN_NUM_BK_LIGHT};
  ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));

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
  ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
  ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
  ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

  ESP_LOGI(TAG, "Turn on LCD backlight");
  gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_ON_LEVEL);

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

static esp_err_t read_mpu(mpu6050_acce_value_t  *acceleration, mpu6050_gyro_value_t  *rotation) {
    mpu6050_acce_value_t acceleration_data;
    mpu6050_gyro_value_t rotation_data;
    esp_err_t err = mpu6050_get_gyro(mpu6050_dev, &rotation_data);
    if (err != ESP_OK) return err;
    err = mpu6050_get_acce(mpu6050_dev, &acceleration_data);
    if (err != ESP_OK) return err;

    *acceleration =  acceleration_data;
    *rotation = rotation_data;
    ESP_LOGI(TAG, "Read");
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

// The timer requests a sample; the main loop performs I2C and LCD work.
static void sample_timer_callback(void *arg) {
    atomic_store(&read_requested, true);
}

static bool moving_average(mpu6050_acce_value_t *acceleration,
                           mpu6050_gyro_value_t *rotation) {
    // Replace the oldest reading, then wrap around after the tenth slot.
    readings[next_reading].acceleration = *acceleration;
    readings[next_reading].rotation = *rotation;
    next_reading = (next_reading + 1) % WINDOW_SIZE;
    if (reading_count < WINDOW_SIZE) reading_count++;
    if (reading_count < WINDOW_SIZE) return false;

    mpu6050_acce_value_t acc_sum = {0};
    mpu6050_gyro_value_t gyro_sum = {0};
    for (unsigned i = 0; i < WINDOW_SIZE; i++) {
        acc_sum.acce_x += readings[i].acceleration.acce_x;
        acc_sum.acce_y += readings[i].acceleration.acce_y;
        acc_sum.acce_z += readings[i].acceleration.acce_z;
        gyro_sum.gyro_x += readings[i].rotation.gyro_x;
        gyro_sum.gyro_y += readings[i].rotation.gyro_y;
        gyro_sum.gyro_z += readings[i].rotation.gyro_z;
    }
    acceleration->acce_x = acc_sum.acce_x / WINDOW_SIZE;
    acceleration->acce_y = acc_sum.acce_y / WINDOW_SIZE;
    acceleration->acce_z = acc_sum.acce_z / WINDOW_SIZE;
    rotation->gyro_x = gyro_sum.gyro_x / WINDOW_SIZE;
    rotation->gyro_y = gyro_sum.gyro_y / WINDOW_SIZE;
    rotation->gyro_z = gyro_sum.gyro_z / WINDOW_SIZE;
    return true;
}

void app_main(void) {
  // Initialize GUI and get display handle
  disp = gui_setup();

  // Initialize MPU6050 sensor
  mpu6050_setup();
  display_message(disp, "Collecting 10 readings...");
  esp_timer_create_args_t timer_args = {
      .callback = sample_timer_callback,
      .name = "imu_10hz",
  };
  ESP_ERROR_CHECK(esp_timer_create(&timer_args, &sample_timer));
  ESP_ERROR_CHECK(esp_timer_start_periodic(sample_timer, SAMPLE_PERIOD_US));

    while (true) {

        if (atomic_exchange(&read_requested, false)) {
            mpu6050_acce_value_t acceleration;
            mpu6050_gyro_value_t rotation;
            esp_err_t err = read_mpu(&acceleration, &rotation);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Read failed: %s", esp_err_to_name(err));
                display_message(disp, "Read failed. Retrying...");
            } else if (moving_average(&acceleration, &rotation)) {
                char text[160];
                snprintf(text, sizeof(text),
                         "X_acc %.1f, X_gyro %.1f\n"
                         "Y_acc %.1f, Y_gyro %.1f\n"
                         "Z_acc %.1f, Z_gyro %.1f",
                         (double)acceleration.acce_x, (double)rotation.gyro_x,
                         (double)acceleration.acce_y, (double)rotation.gyro_y,
                         (double)acceleration.acce_z, (double)rotation.gyro_z);
                display_message(disp, text);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
