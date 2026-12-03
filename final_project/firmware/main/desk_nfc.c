// NFC-A tag-presence input, not card identification or NDEF/block access.
// Register sequence adapted from M5Stack M5Unit-NFC (MIT), ST25R3916.
// Copyright (c) 2025 M5Stack Technology CO LTD. See third_party/M5Unit-NFC-LICENSE.
#include "desk_nfc.h"
#include "desk_companion.h"
#include "desk_ui.h"
#include "companion_policy.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>

static atomic_bool s_ready;
bool desk_nfc_ready(void) { return atomic_load(&s_ready); }

#if CONFIG_DESK_COMPANION_NFC_ENABLE
static const char *TAG="desk_nfc";
static i2c_master_dev_handle_t s_nfc;

static esp_err_t write_reg(uint8_t reg,uint8_t value)
{
    uint8_t data[]={reg,value};
    return i2c_master_transmit(s_nfc,data,2,30);
}
static esp_err_t write_b(uint8_t reg,uint8_t value)
{
    uint8_t data[]={0xfb,reg,value};
    return i2c_master_transmit(s_nfc,data,3,30);
}
static esp_err_t command(uint8_t cmd) { return i2c_master_transmit(s_nfc,&cmd,1,30); }
static esp_err_t read_bytes(uint8_t reg,uint8_t *value,size_t length)
{
    uint8_t cmd=reg|0x40;
    return i2c_master_transmit_receive(s_nfc,&cmd,1,value,length,30);
}
static esp_err_t modify(uint8_t reg,uint8_t clear,uint8_t set)
{
    uint8_t value;
    esp_err_t err=read_bytes(reg,&value,1);
    return err==ESP_OK?write_reg(reg,(value&~clear)|set):err;
}

static esp_err_t initialize(void)
{
    uint8_t identity;
    esp_err_t err=read_bytes(0x3f,&identity,1);
    if(err!=ESP_OK || (identity>>3)!=5 || !(identity&7)) return ESP_ERR_NOT_FOUND;
    if(command(0xc2)!=ESP_OK || command(0xc1)!=ESP_OK) return ESP_FAIL;
    uint8_t protection[]={0xfc,0x04,0x10};
    if(i2c_master_transmit(s_nfc,protection,3,30)!=ESP_OK) return ESP_FAIL;
    // 3.3 V supply, disabled MCU clock, AAT enabled, ISO14443A at 106 kbit/s.
    static const uint8_t registers[][2]={
        {0x00,0x07},{0x01,0xa4},{0x28,0xd0},{0x2a,0x13},{0x2b,0x02},
        {0x08,0x50},{0x29,0x5f},{0x26,0x82},{0x27,0x82},
        {0x16,0},{0x17,0},{0x18,0},{0x19,0},{0x02,0x83}};
    for(unsigned i=0;i<sizeof(registers)/sizeof(registers[0]);i++)
        if(write_reg(registers[i][0],registers[i][1])!=ESP_OK) return ESP_FAIL;
    if(write_b(0x2a,0x80)!=ESP_OK || write_b(0x2a,0)!=ESP_OK || write_b(0x05,0x40)!=ESP_OK) return ESP_FAIL;
    bool oscillator=false;
    for(int i=0;i<25;i++) {
        uint8_t aux;
        if(read_bytes(0x31,&aux,1)!=ESP_OK) return ESP_FAIL;
        if(aux&0x10) { oscillator=true; break; }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if(!oscillator || command(0xd6)!=ESP_OK) return ESP_FAIL;
    vTaskDelay(pdMS_TO_TICKS(5));
    static const uint8_t nfca[][2]={{0x03,1},{0x04,0},{0x05,1},{0x0a,0x80},
        {0x0b,8},{0x0c,0x2d},{0x0d,0xd8},{0x0e,0x22},{0x12,0},
        {0x10,0x08},{0x11,0x47}};
    for(unsigned i=0;i<sizeof(nfca)/sizeof(nfca[0]);i++)
        if(write_reg(nfca[i][0],nfca[i][1])!=ESP_OK) return ESP_FAIL;
    static const uint8_t space_b[][2]={{0x30,0x40},{0x31,3},{0x32,0x40},{0x33,3},{0x0c,0x47},{0x0d,0}};
    for(unsigned i=0;i<sizeof(space_b)/sizeof(space_b[0]);i++)
        if(write_b(space_b[i][0],space_b[i][1])!=ESP_OK) return ESP_FAIL;
    return command(0xd5);
}

static esp_err_t detect(bool *present)
{
    *present=false;
    // Reset the RF field each sample so a held card remains detectable without
    // select/anticollision, UID access, or tag writes. Other board rails stay on.
    if(command(0xc2)!=ESP_OK || modify(0x02,0x48,0)!=ESP_OK) return ESP_FAIL;
    vTaskDelay(pdMS_TO_TICKS(5));
    if(command(0xc8)!=ESP_OK) return ESP_FAIL;
    vTaskDelay(pdMS_TO_TICKS(5));
    if(modify(0x02,0,0x48)!=ESP_OK) return ESP_FAIL;
    uint8_t interrupts[4];
    if(read_bytes(0x1a,interrupts,4)!=ESP_OK || command(0xdb)!=ESP_OK || command(0xc7)!=ESP_OK) return ESP_FAIL;
    int64_t deadline=esp_timer_get_time()+25000;
    do {
        uint8_t irq;
        if(read_bytes(0x1a,&irq,1)!=ESP_OK) return ESP_FAIL;
        if(irq&0x10) {
            uint8_t fifo[2];
            if(read_bytes(0x1e,fifo,2)!=ESP_OK) return ESP_FAIL;
            unsigned count=fifo[0]|((fifo[1]&0xc0)<<2);
            if(count==2) {
                uint8_t read_fifo=0x9f,atqa[2];
                if(i2c_master_transmit_receive(s_nfc,&read_fifo,1,atqa,2,30)!=ESP_OK) return ESP_FAIL;
                *present=true;
            }
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    } while(esp_timer_get_time()<deadline);
    return ESP_OK; // No tag is an ordinary event-loop outcome, not a device error.
}

static void nfc_task(void *unused)
{
    if(initialize()!=ESP_OK) {
        ESP_LOGW(TAG,"NFC unavailable; touch, voice and companion cues continue");
        goto cleanup;
    }
    ESP_LOGI(TAG,"NFC READY: clear reader for two seconds, then tap an NFC-A tag; no UID or tag writes");
    atomic_store(&s_ready,true);
    desk_tag_gate_t gate={.held=true};
    unsigned failures=0;
    while(true) {
        bool present;
        if(detect(&present)!=ESP_OK) {
            if(++failures>=3) { ESP_LOGW(TAG,"NFC read failed repeatedly; reader stopped"); break; }
        } else {
            failures=0;
            if(desk_tag_gate_step(&gate,present)) {
                desk_companion_nfc(); ESP_LOGI(TAG,"NFC TAP: local companion event");
            }
        }
        modify(0x02,0x48,0); // Reader RF off between bounded presence samples.
        vTaskDelay(pdMS_TO_TICKS(500));
    }
cleanup:
    atomic_store(&s_ready,false);
    command(0xc2); modify(0x02,0x48,0);
    i2c_master_bus_rm_device(s_nfc); s_nfc=NULL;
    vTaskDelete(NULL);
}
#endif

esp_err_t desk_nfc_start(void)
{
#if CONFIG_DESK_COMPANION_NFC_ENABLE
    const i2c_device_config_t cfg={.dev_addr_length=I2C_ADDR_BIT_LEN_7,.device_address=0x50,.scl_speed_hz=100000};
    esp_err_t err=i2c_master_bus_add_device(desk_ui_i2c_bus(),&cfg,&s_nfc);
    if(err!=ESP_OK) return err;
    if(xTaskCreate(nfc_task,"companion_nfc",4096,NULL,2,NULL)!=pdPASS) {
        i2c_master_bus_rm_device(s_nfc); s_nfc=NULL; return ESP_ERR_NO_MEM;
    }
#endif
    return ESP_OK;
}
