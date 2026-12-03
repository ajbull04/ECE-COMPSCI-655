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
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ili9342e_init_cmds.h"
#include "device_link.h"
#include "desk_audio.h"
#include "desk_companion.h"
#include "head_motion.h"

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
static SemaphoreHandle_t s_register_lock;
static atomic_bool s_ready;
// Protected by s_display_lock, shared with the voice face updates.
static enum { FACE_IDLE, FACE_AWAKE, FACE_SLEEPING, FACE_BUSY } s_face_mode;
static uint64_t s_last_activity_ms, s_awake_since_ms;
static const char *ACTIVITIES[] = {"idle","focusing","sleeping","listening","thinking","speaking","alarm","error"};
static atomic_int s_activity;
static bool s_focusing;
static unsigned s_expression, s_expression_phase;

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
    if (!s_register_lock || xSemaphoreTakeRecursive(s_register_lock, pdMS_TO_TICKS(1000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    uint8_t value;
    esp_err_t err = read_reg(device, reg, &value);
    if (err == ESP_OK) err = write_reg(device, reg, (value & ~clear) | set);
    xSemaphoreGiveRecursive(s_register_lock);
    return err;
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

esp_err_t desk_ui_log_port_power(void)
{
    if (!s_expander || !s_power) return ESP_ERR_INVALID_STATE;
    uint8_t p0, p1, dir0, dir1, mode0, mode1, status;
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x02, &p0), TAG, "Port P0 read failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x03, &p1), TAG, "Port P1 read failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x04, &dir0), TAG, "Port P0 direction read failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x05, &dir1), TAG, "Port P1 direction read failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x12, &mode0), TAG, "Port P0 mode read failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x13, &mode1), TAG, "Port P1 mode read failed");
    ESP_RETURN_ON_ERROR(read_reg(s_power, 0x00, &status), TAG, "Power status read failed");
    // M5Stack CoreS3/StackChan: AW9523 P0.1=BUS_OUT_EN, P1.7=BOOST_EN.
    // Direction bit 0 is output; LEDMODE bit 1 selects GPIO. Read only: changing
    // BUS_OUT_EN can change the board's power-input/output routing.
    bool bus_output = (p0 & 0x02) && !(dir0 & 0x02) && (mode0 & 0x02);
    bool boost_output = (p1 & 0x80) && !(dir1 & 0x80) && (mode1 & 0x80);
    ESP_LOGI(TAG, "PORT POWER CONTROLS: bus_output=%s boost_output=%s (not measured voltage)",
             bus_output ? "enabled" : "not-enabled", boost_output ? "enabled" : "not-enabled");
    ESP_LOGI(TAG, "PORT POWER REGISTERS: P0=%02x P1=%02x DIR0=%02x DIR1=%02x MODE0=%02x MODE1=%02x PMIC_STATUS=%02x",
             p0, p1, dir0, dir1, mode0, mode1, status);
    return ESP_OK;
}

static esp_err_t enable_port_power_locked(void)
{
    uint8_t status, p0, dir0, mode0;
    ESP_RETURN_ON_ERROR(read_reg(s_power, 0x00, &status), TAG, "Power status read failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x02, &p0), TAG, "Bus output read failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x04, &dir0), TAG, "Bus direction read failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x12, &mode0), TAG, "Bus mode read failed");
    bool bus_already_on = (p0 & 0x02) && !(dir0 & 0x02) && (mode0 & 0x02);
    // AXP2101 status bit 3 reports battery presence. Do not change an unknown
    // power-input path on a battery-less board. This assembled StackChan has a
    // battery; still check it instead of assuming the supply topology.
    if (!bus_already_on && !(status & 0x08)) {
        ESP_LOGE(TAG, "PORT POWER REFUSED: battery not detected; leave bus routing unchanged");
        return ESP_ERR_INVALID_STATE;
    }
    // Native translation of M5Unified CoreS3/StackChan external-output setup:
    // BOOST_EN P1.7 first, then BUS_OUT_EN P0.1, preserving all other bits.
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x03, 0, 0x80), TAG, "Boost latch enable failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x13, 0, 0x80), TAG, "Boost GPIO mode failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x05, 0x80, 0), TAG, "Boost output direction failed");
    if (!bus_already_on) {
        // Start low before changing pin mode/direction. Precharge with bounded
        // pulses to limit inrush, following M5Unified's CoreS3 bus sequence.
        ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x02, 0x02, 0), TAG, "Bus initial latch failed");
        ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x12, 0, 0x02), TAG, "Bus GPIO mode failed");
        ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x04, 0x02, 0), TAG, "Bus output direction failed");
        ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x02, &p0), TAG, "Bus precharge latch read failed");
        uint8_t port0_off = p0 & ~0x02;
        for (int i = 0; i < 8; ++i) {
            // The register mutex holds other read/modify/write operations out;
            // use single writes here so reads don't lengthen each on-pulse.
            esp_err_t err = write_reg(s_expander, 0x02, port0_off | 0x02);
            if (err == ESP_OK) {
                esp_rom_delay_us(i * 16);
                err = write_reg(s_expander, 0x02, port0_off);
            }
            if (err != ESP_OK) {
                // Stop after any uncertain write. Do not claim power or motion
                // success, or blindly change the boost/input route on failure.
                ESP_LOGE(TAG, "PORT POWER: precharge write failed; output state unknown");
                return err;
            }
            esp_rom_delay_us(1000);
        }
        ESP_RETURN_ON_ERROR(write_reg(s_expander, 0x02, port0_off | 0x02), TAG, "Bus final enable failed");
    }
    uint8_t p1, dir1, mode1;
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x02, &p0), TAG, "Bus latch verification failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x03, &p1), TAG, "Boost latch verification failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x04, &dir0), TAG, "Bus direction verification failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x05, &dir1), TAG, "Boost direction verification failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x12, &mode0), TAG, "Bus mode verification failed");
    ESP_RETURN_ON_ERROR(read_reg(s_expander, 0x13, &mode1), TAG, "Boost mode verification failed");
    if (!(p0 & 0x02) || !(p1 & 0x80) || (dir0 & 0x02) || (dir1 & 0x80) ||
        !(mode0 & 0x02) || !(mode1 & 0x80)) return ESP_ERR_INVALID_STATE;
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_LOGI(TAG, "PORT POWER ENABLED: bus and boost controls verified; voltage not measured");
    return ESP_OK;
}

esp_err_t desk_ui_enable_port_power(void)
{
    if (!s_expander || !s_power || !s_register_lock) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTakeRecursive(s_register_lock, pdMS_TO_TICKS(1000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    esp_err_t err = enable_port_power_locked();
    xSemaphoreGiveRecursive(s_register_lock);
    return err;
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
    bool sleeping = strcmp(state, "sleeping") == 0;
    bool awake = strcmp(state, "awake") == 0;
    bool focused = strcmp(state, "focusing") == 0;
    bool alarm = strcmp(state, "alarm") == 0;
    const uint16_t ink = sleeping ? 0x2104 : alarm ? 0xffe0 : awake ? 0x07e0 : error ? 0xf800 : thinking ? 0xf81f :
                         speaking ? 0xffe0 : listening ? 0x07e0 : 0x07ff;
    for (int top = 0; top < HEIGHT; top += STRIPE_HEIGHT) {
        for (int row = 0; row < STRIPE_HEIGHT; row++) {
            int y = top + row;
            for (int x = 0; x < WIDTH; x++) {
                int eye_height = sleeping ? 2 : thinking ? 5 : focused ? 8 : listening || awake ? 26 : 20;
                int left_height = eye_height, right_height = eye_height, glance = 0;
                if (s_expression && !sleeping && !alarm) {
                    left_height = right_height = s_expression_phase == 1 ? 2 :
                        s_expression == 1 ? 27 : s_expression == 2 ? 8 : s_expression == 4 ? 10 : 20;
                    if (s_expression == 3 && s_expression_phase!=1) { left_height = 9; right_height = 19; }
                    if (s_expression == 5) { glance = s_expression_phase == 2 ? 8 : -5; if(s_expression_phase==1) right_height=20; }
                }
                bool eye = ellipse(x, y, 105+glance, 95, 17, left_height) ||
                           ellipse(x, y, 215+glance, 95, 17, right_height);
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
                static const uint16_t expression_colors[] = {0x07ff,0x07ff,0x7bef,0xf81f,0x07e0,0xfc1f};
                uint16_t eye_ink = s_expression && !sleeping && !alarm ? expression_colors[s_expression] : ink;
                uint16_t color = eye ? eye_ink : mouth || bar ? ink : 0;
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
                   strcmp(state, "thinking") && strcmp(state, "speaking") && strcmp(state, "error") &&
                   strcmp(state, "focusing") && strcmp(state,"alarm"))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready || !s_display_lock) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_display_lock, pdMS_TO_TICKS(1500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (!strcmp(state,"idle") && s_focusing) state="focusing";
    for (int i=0;i<8;i++) if(!strcmp(state,ACTIVITIES[i])) atomic_store(&s_activity,i);
    esp_err_t err = s_ready ? render_face(state) : ESP_ERR_INVALID_STATE;
    if (err != ESP_OK) {
        // Don't reuse a DMA buffer whose transfer may still be in flight.
        s_ready = false;
    } else {
        s_face_mode = !strcmp(state,"idle") || !strcmp(state,"focusing") ? FACE_IDLE : FACE_BUSY;
        s_last_activity_ms = esp_timer_get_time() / 1000;
        ESP_LOGI(TAG, "FACE APPLIED: %s", state);
    }
    xSemaphoreGive(s_display_lock);
    return err;
}

const char *desk_ui_activity(void) { return ACTIVITIES[atomic_load(&s_activity)]; }

void desk_ui_note_interaction(void)
{
    if(!s_ready) return;
    if(s_display_lock && xSemaphoreTake(s_display_lock,pdMS_TO_TICKS(100))==pdTRUE) {
        s_last_activity_ms=esp_timer_get_time()/1000;
        if(s_ready && !strcmp(desk_ui_activity(),"sleeping")) {
            atomic_store(&s_activity,s_focusing?1:0); s_face_mode=FACE_IDLE;
            if(render_face(desk_ui_activity())!=ESP_OK) s_ready=false;
        }
        xSemaphoreGive(s_display_lock);
    }
}

esp_err_t desk_ui_expression(const char *expression, unsigned phase)
{
    static const char *names[]={"none","curious","focused","confused","delighted","playful"};
    unsigned code=0;
    for(unsigned i=0;i<6;i++) if(expression&&!strcmp(expression,names[i])) code=i;
    if (!s_ready || !s_display_lock) return ESP_ERR_INVALID_STATE;
    if(xSemaphoreTake(s_display_lock,pdMS_TO_TICKS(100))!=pdTRUE) return ESP_ERR_TIMEOUT;
    s_expression=code; s_expression_phase=phase;
    esp_err_t err=s_ready?render_face(desk_ui_activity()):ESP_ERR_INVALID_STATE;
    if(err!=ESP_OK) s_ready=false;
    xSemaphoreGive(s_display_lock);
    return err;
}

esp_err_t desk_ui_set_focusing(bool focusing)
{
    if(!s_ready||!s_display_lock) return ESP_ERR_INVALID_STATE;
    if(xSemaphoreTake(s_display_lock,pdMS_TO_TICKS(100))!=pdTRUE) return ESP_ERR_TIMEOUT;
    s_focusing=focusing;
    const char *current=desk_ui_activity();
    esp_err_t err=s_ready?ESP_OK:ESP_ERR_INVALID_STATE;
    if(s_ready && (!strcmp(current,"idle")||!strcmp(current,"focusing")||!strcmp(current,"sleeping"))) {
        atomic_store(&s_activity,focusing?1:0); s_face_mode=FACE_IDLE;
        err=render_face(desk_ui_activity());
        if(err!=ESP_OK) s_ready=false;
    }
    xSemaphoreGive(s_display_lock);
    return err;
}

esp_err_t desk_ui_presence_tick(bool motion, bool arrival, unsigned idle_seconds)
{
    if (!s_ready || !s_display_lock) return ESP_ERR_INVALID_STATE;
    // Presence feedback is lower priority than an active voice/display update.
    if (xSemaphoreTake(s_display_lock, pdMS_TO_TICKS(100)) != pdTRUE) return ESP_OK;
    uint64_t now = esp_timer_get_time() / 1000;
    if (motion) s_last_activity_ms = now;
    const char *target = NULL;
#if CONFIG_DESK_AUDIO_TEST_ENABLE
    bool idle = desk_audio_idle();
#if CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
    idle = idle && !desk_head_busy();
#endif
#else
    bool idle = true;
#endif
    if (idle && s_face_mode != FACE_BUSY && !s_focusing) {
        if ((motion && s_face_mode == FACE_SLEEPING)
#if !CONFIG_DESK_COMPANION_ENABLE
            || (arrival && s_face_mode != FACE_AWAKE)
#endif
            )
            target = "awake";
        else if (now - s_last_activity_ms >= (uint64_t)idle_seconds * 1000) {
            if (s_face_mode != FACE_SLEEPING) target = "sleeping";
        } else if (s_face_mode == FACE_AWAKE && now - s_awake_since_ms >= 2000)
            target = "idle";
    }
    esp_err_t err = ESP_OK;
    if (target) {
        err = s_ready ? render_face(target) : ESP_ERR_INVALID_STATE;
        if (err != ESP_OK) s_ready = false;
        else {
            s_face_mode = strcmp(target, "awake") == 0 ? FACE_AWAKE :
                          strcmp(target, "sleeping") == 0 ? FACE_SLEEPING : FACE_IDLE;
            if (s_face_mode == FACE_AWAKE) s_awake_since_ms = now;
            atomic_store(&s_activity,s_face_mode==FACE_SLEEPING?2:0);
            ESP_LOGI(TAG, "PRESENCE FACE: %s", target);
        }
    }
    xSemaphoreGive(s_display_lock);
#if CONFIG_DESK_COMPANION_ENABLE
    if(err==ESP_OK && target && !strcmp(target,"sleeping")) desk_companion_interrupt();
#endif
    return err;
}

static void touch_task(void *unused)
{
    bool pressed = false;
#if CONFIG_DESK_COMPANION_ENABLE
    bool talking=false;
    int64_t pressed_at=0;
#endif
    unsigned failures = 0;
    while (true) {
        uint8_t points = 0;
        esp_err_t err = read_reg(s_touch, 0x02, &points); // FT6336U TD_STATUS
        if (err == ESP_OK) {
            failures = 0;
            bool now_pressed = (points & 0x0f) > 0;
            if (pressed != now_pressed) {
                pressed = now_pressed;
#if CONFIG_DESK_COMPANION_ENABLE
                desk_companion_touch(pressed);
                if(pressed) pressed_at=esp_timer_get_time()/1000;
                else {
                    if(talking) desk_audio_touch(false);
                    else desk_companion_tap();
                    talking=false;
                }
#elif CONFIG_DESK_AUDIO_TEST_ENABLE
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
#if CONFIG_DESK_COMPANION_ENABLE
            if(pressed&&!talking&&esp_timer_get_time()/1000-pressed_at>=250) {
                talking=true;
                desk_companion_event("talk");
                desk_audio_touch(true);
            }
#endif
        } else if (++failures == 1 || failures % 100 == 0) {
            ESP_LOGW(TAG, "Touch read failed: %s", esp_err_to_name(err));
            // Avoid retaining a misleading listening face after the touch device fails.
            if (pressed) {
                pressed = false;
#if CONFIG_DESK_COMPANION_ENABLE
                talking=false;
#endif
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
    s_register_lock = xSemaphoreCreateRecursiveMutex();
    if (!s_register_lock) return ESP_ERR_NO_MEM;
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
    s_last_activity_ms = esp_timer_get_time() / 1000;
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

esp_err_t desk_ui_prepare_camera(bool cycle_camera_supply)
{
    if (!s_bus || !s_power || !s_expander) return ESP_ERR_INVALID_STATE;
    // Official Espressif CoreS3 BSP enables BLDO1 + BLDO2 + ALDO3 (mask 0x34).
    // Retain other rail enables and the existing auxiliary voltage settings.
    // Camera reset/enable is AW9523 P1.0; don't change LCD/touch/audio outputs.
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x13, 0, 0x01), TAG, "Camera GPIO mode failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x03, 0x01, 0), TAG, "Camera reset low failed");
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x05, 0x01, 0), TAG, "Camera output mode failed");
    if (cycle_camera_supply) {
        // Only cycle ALDO3. BLDO1/2 may supply other board circuitry.
        ESP_RETURN_ON_ERROR(update_reg(s_power, 0x90, 0x04, 0), TAG, "Camera supply off failed");
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    ESP_RETURN_ON_ERROR(write_reg(s_power, 0x94, 28), TAG, "Camera supply voltage failed");
    ESP_RETURN_ON_ERROR(update_reg(s_power, 0x90, 0, 0x34), TAG, "Camera rail enables failed");
    vTaskDelay(pdMS_TO_TICKS(20));
    ESP_RETURN_ON_ERROR(update_reg(s_expander, 0x03, 0, 0x01), TAG, "Camera reset release failed");
    vTaskDelay(pdMS_TO_TICKS(150));
    uint8_t enabled, aldo3, bldo1, bldo2;
    ESP_RETURN_ON_ERROR(read_reg(s_power, 0x90, &enabled), TAG, "Camera enable readback failed");
    ESP_RETURN_ON_ERROR(read_reg(s_power, 0x94, &aldo3), TAG, "Camera ALDO3 readback failed");
    ESP_RETURN_ON_ERROR(read_reg(s_power, 0x96, &bldo1), TAG, "Camera BLDO1 readback failed");
    ESP_RETURN_ON_ERROR(read_reg(s_power, 0x97, &bldo2), TAG, "Camera BLDO2 readback failed");
    esp_err_t probe = i2c_master_probe(s_bus, 0x21, I2C_TIMEOUT_MS);
    ESP_LOGI(TAG, "CAMERA POWER: enable=0x%02x ALDO3=0x%02x BLDO1=0x%02x BLDO2=0x%02x; I2C 0x21=%s",
             enabled, aldo3, bldo1, bldo2, esp_err_to_name(probe));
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
