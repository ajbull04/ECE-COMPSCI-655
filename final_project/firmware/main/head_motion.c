// Native SCSCL protocol for the StackChan body's two feedback servos.
// Reference: official StackChan-BSP (MIT), UART1 TX6/RX7, big-endian SCSCL words.
#include "head_motion.h"
#include "companion_policy.h"
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include "desk_ui.h"
#include "driver/uart.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs.h"

static const char *TAG = "desk_head";
static bool s_ready;
static atomic_uint s_gesture_generation;
void desk_head_cancel_gesture(void) { atomic_fetch_add(&s_gesture_generation,1); }
unsigned desk_head_gesture_generation(void) { return atomic_load(&s_gesture_generation); }
#if CONFIG_DESK_HEAD_ENABLE
static int s_zero[2];
static SemaphoreHandle_t s_motion_lock;
static bool s_cancellable;
static unsigned s_expected_generation;
static bool cancelled(void) { return s_cancellable && atomic_load(&s_gesture_generation)!=s_expected_generation; }

static esp_err_t exchange(uint8_t id, uint8_t instruction, const uint8_t *args,
                          size_t count, uint8_t *output, size_t expected)
{
    if(cancelled()) return ESP_ERR_INVALID_STATE;
    uint8_t packet[24] = {0xff, 0xff, id, count + 2, instruction};
    if (count > 16) return ESP_ERR_INVALID_ARG;
    memcpy(packet + 5, args, count);
    uint8_t sum = id + count + 2 + instruction;
    for (size_t i = 0; i < count; i++) sum += args[i];
    packet[5 + count] = (uint8_t)~sum;
    uart_flush_input(UART_NUM_1);
    if (uart_write_bytes(UART_NUM_1, packet, count + 6) != count + 6) return ESP_FAIL;
    if (uart_wait_tx_done(UART_NUM_1, pdMS_TO_TICKS(50)) != ESP_OK) return ESP_FAIL;
    uint8_t input[96];
    size_t used = 0;
    TickType_t start = xTaskGetTickCount();
    while (xTaskGetTickCount() - start < pdMS_TO_TICKS(200)) {
        if(cancelled()) return ESP_ERR_INVALID_STATE;
        if (used == sizeof(input)) used = 0;
        int got = uart_read_bytes(UART_NUM_1, input + used, sizeof(input) - used, pdMS_TO_TICKS(10));
        if (got <= 0) continue;
        used += got;
        for (size_t i = 0; i + 6 + expected <= used; i++) {
            if (input[i] != 0xff || input[i+1] != 0xff || input[i+2] != id ||
                input[i+3] != expected + 2 || input[i+4] != 0) continue;
            uint8_t checksum = 0;
            for (size_t j = i + 2; j < i + 6 + expected; j++) checksum += input[j];
            if (checksum != 0xff) continue;
            if (expected) memcpy(output, input + i + 5, expected);
            return ESP_OK;
        }
    }
    return ESP_ERR_TIMEOUT;
}

static esp_err_t read_position(int id, int *position)
{
    uint8_t request[] = {56, 2}, response[2];
    esp_err_t result = exchange(id, 2, request, sizeof(request), response, 2);
    if (result != ESP_OK) return result;
    *position = (response[0] << 8) | response[1];
    return *position <= 1000 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t torque(int id, bool enabled)
{
    uint8_t args[] = {40, enabled ? 1 : 0};
    return exchange(id, 3, args, sizeof(args), NULL, 0);
}

static esp_err_t goal(int id, int position)
{
    // Bounded joint position, 800 ms travel parameter and 120 ticks/s speed.
    uint8_t args[] = {42, position >> 8, position & 255, 3, 32, 0, 120};
    return exchange(id, 3, args, sizeof(args), NULL, 0);
}

static esp_err_t update(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t mask)
{
    uint8_t value;
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(dev, &reg, 1, &value, 1, 100), TAG, "Body power read failed");
    uint8_t data[] = {reg, value | mask};
    return i2c_master_transmit(dev, data, 2, 100);
}
#endif

bool desk_head_enabled(void) { return s_ready; }

esp_err_t desk_head_start(void)
{
#if CONFIG_DESK_HEAD_ENABLE
    s_motion_lock=xSemaphoreCreateMutex();
    if(!s_motion_lock) return ESP_ERR_NO_MEM;
    const i2c_device_config_t power_config = {.dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x6f, .scl_speed_hz = 100000};
    i2c_master_dev_handle_t power;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(desk_ui_i2c_bus(), &power_config, &power), TAG, "Body expander setup failed");
    uint8_t version_reg = 2, version = 0;
    esp_err_t err = i2c_master_transmit_receive(power, &version_reg, 1, &version, 1, 100);
    if (err != ESP_OK || !version || version == 0xff) {
        i2c_master_bus_rm_device(power);
        return ESP_ERR_NOT_FOUND;
    }
    // PY32 IO0=VM_EN; preserve all other body pins, LEDs, and touch configuration.
    err = update(power, 3, 1);
    if (err == ESP_OK) err = update(power, 9, 1);
    if (err == ESP_OK) err = update(power, 5, 1);
    i2c_master_bus_rm_device(power);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(200));
    const uart_config_t uart = {.baud_rate = 1000000, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    ESP_RETURN_ON_ERROR(uart_driver_install(UART_NUM_1, 1024, 0, 0, NULL, 0), TAG, "Head UART install failed");
    ESP_RETURN_ON_ERROR(uart_param_config(UART_NUM_1, &uart), TAG, "Head UART config failed");
    ESP_RETURN_ON_ERROR(uart_set_pin(UART_NUM_1, 6, 7, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), TAG, "Head UART pins failed");
    s_zero[0] = 460; s_zero[1] = 620; // Official BSP factory fallback, not rewritten.
    nvs_handle_t nvs;
    if (nvs_open("servo", NVS_READONLY, &nvs) == ESP_OK) {
        int32_t zero;
        if (nvs_get_i32(nvs, "zero_pos_1", &zero) == ESP_OK && zero >= 0 && zero <= 1000) s_zero[0] = zero;
        if (nvs_get_i32(nvs, "zero_pos_2", &zero) == ESP_OK && zero >= 0 && zero <= 1000) s_zero[1] = zero;
        nvs_close(nvs);
    }
    for (int id = 1; id <= 2; id++) {
        int position;
        ESP_RETURN_ON_ERROR(read_position(id, &position), TAG, "No valid joint feedback; head stays disabled");
        // Reject continuous-rotation mode rather than rewriting EEPROM limits.
        uint8_t args[] = {9, 4}, limits[4];
        ESP_RETURN_ON_ERROR(exchange(id, 2, args, sizeof(args), limits, 4), TAG, "Joint limits read failed");
        if (!(limits[0] || limits[1] || limits[2] || limits[3])) return ESP_ERR_INVALID_STATE;
        ESP_RETURN_ON_ERROR(torque(id, false), TAG, "Initial torque release failed");
        ESP_LOGI(TAG, "HEAD JOINT %d: position=%d zero=%d", id, position, s_zero[id-1]);
    }
    s_ready = true;
    ESP_LOGI(TAG, "HEAD READY: feedback verified; no boot pose commanded; yaw -30..30 pitch 5..35");
#else
    ESP_LOGI(TAG, "Head motion disabled; snapshots remain available independently");
#endif
    return ESP_OK;
}

#if CONFIG_DESK_HEAD_ENABLE
static esp_err_t move_raw(const int targets[2], int tolerance)
{
    int position;
    for (int id = 1; id <= 2; id++) {
        if (read_position(id, &position) != ESP_OK) return ESP_FAIL;
    }
    esp_err_t err = torque(1, true);
    if (err == ESP_OK) err = torque(2, true);
    if (err == ESP_OK) err = goal(1, targets[0]);
    if (err == ESP_OK) err = goal(2, targets[1]);
    bool reached = false;
    for (int attempt = 0; attempt < 100 && err == ESP_OK; attempt++) {
        if(cancelled()) { err=ESP_ERR_INVALID_STATE; break; }
        vTaskDelay(pdMS_TO_TICKS(25));
        int yaw_pos, pitch_pos;
        err = read_position(1, &yaw_pos);
        if (err == ESP_OK) err = read_position(2, &pitch_pos);
        if (err == ESP_OK && abs(yaw_pos - targets[0]) <= tolerance && abs(pitch_pos - targets[1]) <= tolerance) {
            reached = true; break;
        }
    }
    return err == ESP_OK && reached ? ESP_OK : ESP_FAIL;
}

static void release_head(void)
{
    s_cancellable=false;
    torque(1,false); torque(2,false);
}
#endif

esp_err_t desk_head_move(int yaw, int pitch)
{
#if CONFIG_DESK_HEAD_ENABLE
    if (!s_ready || yaw < -30 || yaw > 30 || pitch < 5 || pitch > 35) return ESP_ERR_INVALID_ARG;
    int targets[] = {s_zero[0] + yaw * 16 / 5, s_zero[1] + pitch * 16 / 5};
    if (targets[0] < 0 || targets[0] > 1000 || targets[1] < 0 || targets[1] > 1000) return ESP_ERR_INVALID_ARG;
    desk_head_cancel_gesture();
    if(xSemaphoreTake(s_motion_lock,pdMS_TO_TICKS(1500))!=pdTRUE) return ESP_ERR_TIMEOUT;
    s_cancellable=false;
    esp_err_t err=move_raw(targets,10);
    release_head();
    xSemaphoreGive(s_motion_lock);
    ESP_LOGI(TAG,"HEAD MOVE %s: yaw=%d pitch=%d",err==ESP_OK?"VERIFIED":"FAILED",yaw,pitch);
    return err;
#else
    return ESP_ERR_INVALID_STATE;
#endif
}

esp_err_t desk_head_gesture(int yaw_offset, int pitch_offset, unsigned generation)
{
#if CONFIG_DESK_HEAD_ENABLE
    if(!s_ready || yaw_offset < -5 || yaw_offset > 5 || pitch_offset < -5 || pitch_offset > 5 ||
       generation!=atomic_load(&s_gesture_generation)) return ESP_ERR_INVALID_STATE;
    if(xSemaphoreTake(s_motion_lock,0)!=pdTRUE) return ESP_ERR_TIMEOUT;
    s_cancellable=true; s_expected_generation=generation;
    int base[2], targets[2];
    esp_err_t err=read_position(1,&base[0]);
    if(err==ESP_OK) err=read_position(2,&base[1]);
    if(err==ESP_OK && !desk_gesture_targets(s_zero,base,yaw_offset,pitch_offset,targets)) {
        ESP_LOGW(TAG,"HEAD GESTURE SKIPPED: starting pose %d/%d is outside permitted band; use requested camera pose 0/15 before testing",base[0],base[1]);
        err=ESP_ERR_INVALID_ARG;
    }
    // Two-degree offsets are smaller than the camera move's ten-tick tolerance.
    // Use tighter feedback so a small gesture cannot "finish" without moving.
    if(err==ESP_OK) err=move_raw(targets,2);
    for(int i=0;i<10 && err==ESP_OK;i++) {
        if(cancelled()) { err=ESP_ERR_INVALID_STATE; break; }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if(err==ESP_OK && !cancelled()) err=move_raw(base,2);
    release_head();
    xSemaphoreGive(s_motion_lock);
    ESP_LOGI(TAG,"HEAD GESTURE %s: relative yaw=%d pitch=%d; no queued replay",
             err==ESP_OK?"COMPLETE":"DROPPED/INTERRUPTED",yaw_offset,pitch_offset);
    return err;
#else
    return ESP_ERR_INVALID_STATE;
#endif
}
