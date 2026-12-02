#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs_flash.h"
#include <string.h>
#include <stdio.h>
#include <inttypes.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lvgl_port.h"
#include "lvgl.h"
#include "esp32s3_box_lcd_config.h"
#include <esp_http_server.h>
#include <driver/gpio.h>
#include "pin_config.h"
#include "dht11.h"


#define LED_GPIO 40
static const char *TAG = "WEB_SERVER";


/* FreeRTOS event group to signal when we are connected*/
static EventGroupHandle_t s_wifi_event_group;
static lv_disp_t *disp;
static void display_message(lv_disp_t *disp, const char *text);

/* The event group allows multiple bits for each event, but we only care about
 * two events:
 * - we are connected to the AP with an IP
 * - we failed to connect after the maximum amount of retries */
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1


char *TARGET_HOST = "www.duke.edu";

static int s_retry_num = 0;

static void event_handler(void *arg, esp_event_base_t event_base,
                          int32_t event_id, void *event_data) {
  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
    esp_wifi_connect();
  } else if (event_base == WIFI_EVENT &&
             event_id == WIFI_EVENT_STA_DISCONNECTED) {
    xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    display_message(disp, "Status: Failed\nTarget IP: N/A\nDelay: N/A");
    if (s_retry_num < CONFIG_ESP_MAXIMUM_RETRY) {
      esp_wifi_connect();
      s_retry_num++;
      ESP_LOGI(TAG, "retry to connect to the AP");
    } else {
      xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
    }
    ESP_LOGI(TAG, "connect to the AP fail");
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
    ESP_LOGI(TAG, "got ip:" IPSTR, IP2STR(&event->ip_info.ip));
    s_retry_num = 0;
    xEventGroupClearBits(s_wifi_event_group, WIFI_FAIL_BIT);
    xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
  }
}

esp_err_t wifi_init_sta() {
  esp_err_t ret_value = ESP_OK;
  s_wifi_event_group = xEventGroupCreate();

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

  wifi_config_t wifi_config = {
      .sta =
          {
              .ssid = "DukeVisitor"
              // .password = CONFIG_ESP_WIFI_PASSWORD
              // .threshold.authmode = WIFI_AUTH_OPEN,
          },
  };
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(ESP_IF_WIFI_STA, &wifi_config));
  ESP_ERROR_CHECK(esp_wifi_start());

  /* Waiting until either the connection is established (WIFI_CONNECTED_BIT) or
   * connection failed for the maximum number of re-tries (WIFI_FAIL_BIT). The
   * bits are set by event_handler() (see above) */
  EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                         WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                         pdFALSE, // xClearOnExit
                                         pdFALSE, // xWaitForAllBits
                                         portMAX_DELAY);

  /* xEventGroupWaitBits() returns the bits before the call returned, hence we
   * can test which event actually happened. */
  if (bits & WIFI_CONNECTED_BIT) {
    ESP_LOGI(TAG, "connected to ap SSID:%s password:%s", CONFIG_ESP_WIFI_SSID,
             CONFIG_ESP_WIFI_PASSWORD);
  } else if (bits & WIFI_FAIL_BIT) {
    ESP_LOGE(TAG, "Failed to connect to SSID:%s, password:%s",
             CONFIG_ESP_WIFI_SSID, CONFIG_ESP_WIFI_PASSWORD);
    ret_value = ESP_FAIL;
  } else {
    ESP_LOGE(TAG, "UNEXPECTED EVENT");
    ret_value = ESP_ERR_INVALID_STATE;
  }

  ESP_LOGI(TAG, "wifi_init_sta finished.");
  ESP_LOGI(TAG, "connect to ap SSID:%s", CONFIG_ESP_WIFI_SSID);
  // Keep the event group alive: Wi-Fi handlers still use it after connecting.
  return ret_value;
}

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
// Clear the previous screen and display the scan results from the top.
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

// Called by the ping task after a reply or timeout; LVGL is locked by the helper.
void display_ping_result(const char *target_ip, uint32_t delay_ms, bool replied) {
  char text[160];
  bool connected = (xEventGroupGetBits(s_wifi_event_group) & WIFI_CONNECTED_BIT) != 0;
  if (replied) {
    snprintf(text, sizeof(text),
             "Status: %s\nTarget IP: %s\nDelay: %" PRIu32 " ms",
             connected ? "Connected" : "Failed", target_ip, delay_ms);
  } else {
    snprintf(text, sizeof(text), "Status: %s\nTarget IP: %s\nDelay: Timeout",
             connected ? "Connected" : "Failed", target_ip);
  }
  display_message(disp, text);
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

/* ---------------------------------------------------
* 1. URI Handler Functions
* --------------------------------------------------- */

// Handler for the "/on" GET request
esp_err_t temp_handler(httpd_req_t *req) {
    float temperature_f;
    float humidity;

    read_dht11(&temperature_f, &humidity); 
    httpd_resp_set_type(req, "text/plain; charset=utf-8");

    char text[32];
    snprintf(text, sizeof(text), "%.1f °F", temperature_f);
    httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);// Send response to browser

    ESP_LOGI(TAG, "Turned ON");
    return ESP_OK;
}

// Handler for the "/off" GET request
esp_err_t humid_handler(httpd_req_t *req) {
    float temperature_f;
    float humidity;

    read_dht11(&temperature_f, &humidity);

    char text[32];
    snprintf(text, sizeof(text), "%.1f %%", humidity);
    httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN); // Send response to browser

    ESP_LOGI(TAG, "Turned OFF");
    return ESP_OK;
}

/* ---------------------------------------------------
* 2. URI Routing Structures
* --------------------------------------------------- */

httpd_uri_t uri_on = {
    .uri      = "/temp",
    .method   = HTTP_GET,
    .handler  = temp_handler,
    .user_ctx = NULL
};

httpd_uri_t uri_off = {
    .uri      = "/humid",
    .method   = HTTP_GET,
    .handler  = humid_handler,
    .user_ctx = NULL
};

/* ---------------------------------------------------
* 3. Server Startup Function
* --------------------------------------------------- */

httpd_handle_t start_webserver(void) {
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    // Initialize the GPIO pin
    gpio_reset_pin(LED_GPIO);
    gpio_set_direction(LED_GPIO, GPIO_MODE_OUTPUT);

    ESP_LOGI(TAG, "Starting server on port: '%d'", config.server_port);

    // Attempt to start the server
    if (httpd_start(&server, &config) == ESP_OK) {
        // If successful, register the URI handlers
        httpd_register_uri_handler(server, &uri_on);
        httpd_register_uri_handler(server, &uri_off);
        return server;
    }

    ESP_LOGI(TAG, "Error starting server!");
    return NULL;
}


void app_main() {
  // Initialize NVS
  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
      ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);

  disp = gui_setup();
  ESP_ERROR_CHECK(disp != NULL ? ESP_OK : ESP_ERR_NO_MEM);
  display_message(disp, "Status: Connecting\nTarget IP: N/A\nDelay: N/A");

  // Initialize WiFi
  if (wifi_init_sta() != ESP_OK) {
    ESP_LOGE(TAG, "Connection failed");
    display_message(disp, "Status: Failed\nTarget IP: N/A\nDelay: N/A");
    while (1) {
      vTaskDelay(1);
    }
  }

  DHT11_init(DIGITAL_TEMP_PIN);

  esp_netif_ip_info_t ip_info;
  esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  ESP_ERROR_CHECK(esp_netif_get_ip_info(netif, &ip_info));
  char text[64];
  snprintf(text, sizeof(text), "Status: Connected\nDevice IP: " IPSTR,
           IP2STR(&ip_info.ip));
  display_message(disp, text);
  start_webserver();
  
}
