#include "dht11.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_wifi.h"
#include "esp32s3_box_lcd_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs_flash.h"
#include "pin_config.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* Lab 5 Task 3 requires one Celsius/humidity sample every 30 seconds. */
#define SAMPLE_INTERVAL_MS 30000
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1

static const char *TAG = "lab5_task3";
static EventGroupHandle_t s_wifi_event_group;
static lv_disp_t *disp;
static int s_retry_num;

static void display_message(const char *text);

static void event_handler(void *arg, esp_event_base_t event_base,
                          int32_t event_id, void *event_data) {
  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
    esp_wifi_connect();
  } else if (event_base == WIFI_EVENT &&
             event_id == WIFI_EVENT_STA_DISCONNECTED) {
    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    if (s_retry_num < CONFIG_ESP_MAXIMUM_RETRY) {
      esp_wifi_connect();
      s_retry_num++;
      ESP_LOGI(TAG, "Retrying Wi-Fi connection");
    } else {
      xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
    }
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
    ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
    s_retry_num = 0;
    xEventGroupClearBits(s_wifi_event_group, WIFI_FAIL_BIT);
    xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
  }
}

static esp_err_t wifi_init_sta(void) {
  s_wifi_event_group = xEventGroupCreate();
  if (s_wifi_event_group == NULL) {
    return ESP_ERR_NO_MEM;
  }

  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  esp_netif_create_default_wifi_sta();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));
  ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                             &event_handler, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                             &event_handler, NULL));

  wifi_config_t wifi_config = {0};
  strlcpy((char *)wifi_config.sta.ssid, "DukeVisitor",
          sizeof(wifi_config.sta.ssid));
  // strlcpy((char *)wifi_config.sta.password, "Beturass1974?",
  //         sizeof(wifi_config.sta.password));

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
  ESP_ERROR_CHECK(esp_wifi_start());

  EventBits_t bits = xEventGroupWaitBits(
      s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE,
      portMAX_DELAY);

  if (bits & WIFI_CONNECTED_BIT) {
    ESP_LOGI(TAG, "Connected to Wi-Fi SSID: DukeVisitor" );
    return ESP_OK;
  }

  ESP_LOGE(TAG, "Failed to connect to Wi-Fi SSID: %s", CONFIG_ESP_WIFI_SSID);
  return ESP_FAIL;
}

static lv_disp_t *gui_setup(void) {
  gpio_config_t bk_gpio_config = {
      .mode = GPIO_MODE_OUTPUT,
      .pin_bit_mask = 1ULL << EXAMPLE_PIN_NUM_BK_LIGHT,
  };
  ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));

  spi_bus_config_t bus_config = {
      .sclk_io_num = EXAMPLE_PIN_NUM_SCLK,
      .mosi_io_num = EXAMPLE_PIN_NUM_MOSI,
      .miso_io_num = EXAMPLE_PIN_NUM_MISO,
      .quadwp_io_num = -1,
      .quadhd_io_num = -1,
      .max_transfer_sz = EXAMPLE_LCD_H_RES * 80 * sizeof(uint16_t),
  };
  ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO));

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
  gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_ON_LEVEL);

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
      .rotation = {.swap_xy = false, .mirror_x = true, .mirror_y = true},
  };
  return lvgl_port_add_disp(&disp_cfg);
}

static void display_message(const char *text) {
  lvgl_port_lock(0);
  lv_obj_t *scr = lv_disp_get_scr_act(disp);
  lv_obj_clean(scr);
  lv_obj_t *label = lv_label_create(scr);
  lv_label_set_text(label, text);
  lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_line_space(label, 4, 0);
  lv_obj_center(label);
  lvgl_port_unlock();
}

static esp_err_t read_dht11(float *temperature_f, float *humidity) {
  static bool has_last_reading = false;
  static float last_temperature_f;
  static float last_humidity;

  struct dht11_reading data = DHT11_read();
  if (data.status != DHT11_OK) {
    ESP_LOGE(TAG, "DHT11 read failed with status %d", data.status);
    if (!has_last_reading) {
      return ESP_FAIL;
    }
    *temperature_f = last_temperature_f;
    *humidity = last_humidity;
    ESP_LOGW(TAG, "Using last successful temperature and humidity reading");
    return ESP_OK;
  }

  *temperature_f = (float)data.temperature * 9.0f / 5.0f + 32.0f;
  *humidity = (float)data.humidity;
  last_temperature_f = *temperature_f;
  last_humidity = *humidity;
  has_last_reading = true;
  return ESP_OK;
}

static esp_err_t post_reading(float temperature_f, float humidity) {
  char payload[96];
  snprintf(payload, sizeof(payload),
           "{\"temp\":%.1f,\"humidity\":%.1f}", (double)temperature_f,
           (double)humidity);

  esp_http_client_config_t config = {
      .url = "http://18.117.229.130:5000/data",
      .method = HTTP_METHOD_POST,
      .timeout_ms = 10000,
  };
  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (client == NULL) {
    return ESP_ERR_NO_MEM;
  }

  esp_http_client_set_header(client, "Content-Type", "application/json");
  esp_http_client_set_post_field(client, payload, strlen(payload));
  esp_err_t err = esp_http_client_perform(client);
  int status = esp_http_client_get_status_code(client);

  if (err != ESP_OK) {
    ESP_LOGE(TAG, "POST failed: %s", esp_err_to_name(err));
  } else if (status < 200 || status >= 300) {
    ESP_LOGE(TAG, "Server returned HTTP status %d", status);
    err = ESP_FAIL;
  } else {
    ESP_LOGI(TAG, "Uploaded %s (HTTP %d)", payload, status);
  }

  esp_http_client_cleanup(client);
  return err;
}

void app_main(void) {
  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
      ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);

  disp = gui_setup();
  ESP_ERROR_CHECK(disp != NULL ? ESP_OK : ESP_ERR_NO_MEM);
  display_message("Connecting to Wi-Fi...");
  if (wifi_init_sta() != ESP_OK) {
    display_message("Wi-Fi connection failed");
    return;
  }

  DHT11_init(DIGITAL_TEMP_PIN);
  display_message("Waiting for DHT11...");

  while (true) {
    float temperature_f;
    float humidity;

    if (read_dht11(&temperature_f, &humidity) == ESP_OK) {
      char text[64];
      snprintf(text, sizeof(text), "Temp: %.1fF\nRH: %.1f%%",
               (double)temperature_f, (double)humidity);
      display_message(text);

      if (xEventGroupGetBits(s_wifi_event_group) & WIFI_CONNECTED_BIT) {
        post_reading(temperature_f, humidity);
      } else {
        ESP_LOGW(TAG, "Reading not uploaded because Wi-Fi is disconnected");
      }
    }

    vTaskDelay(pdMS_TO_TICKS(SAMPLE_INTERVAL_MS));
  }
}
