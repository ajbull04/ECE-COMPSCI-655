#include "desk_audio.h"
#include "audio_limits.h"

#include <inttypes.h>
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "desk_ui.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "audio_transport.h"
#include "alarm_link.h"
#include "desk_companion.h"

#define SAMPLE_RATE DESK_RECORD_RATE
#define RECORD_SAMPLES DESK_RECORD_SAMPLES
#define CHUNK_FRAMES 256

typedef enum { AUDIO_STARTING, AUDIO_IDLE, AUDIO_RECORDING, AUDIO_PLAYING, AUDIO_ALARM, AUDIO_INITIATIVE } audio_state_t;
static const char *TAG = "desk_audio";
static atomic_bool s_pressed;
static atomic_int s_state = AUDIO_STARTING;
static TaskHandle_t s_task;
static i2s_chan_handle_t s_tx, s_rx;
static esp_codec_dev_handle_t s_speaker, s_mic;
static int16_t *s_recording;
#if CONFIG_DESK_COMPANION_ENABLE
static int16_t *s_comment_pcm;
static size_t s_comment_samples;
#endif
static atomic_bool s_cancel_comment;
static bool s_focus_alarm;

bool desk_audio_comment_active(void) { return atomic_load(&s_state)==AUDIO_INITIATIVE; }
void desk_audio_cancel_comment(void) { atomic_store(&s_cancel_comment,true); }

bool desk_audio_request_comment(int16_t *pcm,size_t samples,unsigned generation)
{
#if CONFIG_DESK_COMPANION_ENABLE
    if(!pcm||!samples||samples>24000*8||!s_task||atomic_load(&s_pressed)||
        desk_companion_generation()!=generation) return false;
    atomic_store(&s_cancel_comment,false);
    int expected=AUDIO_IDLE;
    if(!atomic_compare_exchange_strong(&s_state,&expected,AUDIO_INITIATIVE)) return false;
    s_comment_pcm=pcm; s_comment_samples=samples;
    if(desk_companion_generation()!=generation) atomic_store(&s_cancel_comment,true);
    xTaskNotifyGive(s_task);
    return true;
#else
    return false;
#endif
}

static esp_err_t codec_result(int result, const char *operation)
{
    if (result != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "%s failed: codec error %d", operation, result);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_codec_dev_sample_info_t sample_format(void)
{
    // Physical I2S uses stereo; recordings and network audio are mono.
    return (esp_codec_dev_sample_info_t) {
        .sample_rate = SAMPLE_RATE, .channel = 2, .bits_per_sample = 16,
        .mclk_multiple = 256,
    };
}

static esp_err_t speaker_open(int rate)
{
    esp_codec_dev_sample_info_t format = sample_format();
    format.sample_rate = rate;
    ESP_RETURN_ON_ERROR(codec_result(esp_codec_dev_open(s_speaker, &format), "Open speaker"),
                        TAG, "Speaker open failed");
    return codec_result(esp_codec_dev_set_out_vol(s_speaker, CONFIG_DESK_AUDIO_VOLUME), "Set speaker volume");
}

static esp_err_t write_stereo(const int16_t *samples, size_t frames)
{
    const uint8_t *bytes = (const uint8_t *)samples;
    size_t remaining = frames * 2 * sizeof(int16_t);
    while (remaining) {
        size_t written = 0;
        esp_err_t err = i2s_channel_write(s_tx, bytes, remaining, &written, 500);
        if (err != ESP_OK || written == 0) {
            return err == ESP_OK ? ESP_FAIL : err;
        }
        bytes += written;
        remaining -= written;
    }
    return ESP_OK;
}

static esp_err_t play_tone(void)
{
    ESP_RETURN_ON_ERROR(speaker_open(SAMPLE_RATE), TAG, "Tone setup failed");
    int16_t samples[CHUNK_FRAMES * 2];
    esp_err_t err = ESP_OK;
    const int total = SAMPLE_RATE;
    // Feed silence first so the first short sound isn't lost during amplifier startup.
    memset(samples, 0, sizeof(samples));
    for (int i = 0; i < 13 && err == ESP_OK; i++) err = write_stereo(samples, CHUNK_FRAMES);
    for (int offset = 0; offset < total && err == ESP_OK; offset += CHUNK_FRAMES) {
        int frames = total - offset;
        if (frames > CHUNK_FRAMES) frames = CHUNK_FRAMES;
        for (int i = 0; i < frames; i++) {
            float envelope = fminf(1.0f, fminf((offset + i) / 160.0f, (total - offset - i) / 160.0f));
            int16_t value = (int16_t)(3000.0f * envelope * sinf(6.2831853f * 880 * (offset + i) / SAMPLE_RATE));
            samples[i * 2] = samples[i * 2 + 1] = value;
        }
        err = write_stereo(samples, frames);
    }
    vTaskDelay(pdMS_TO_TICKS(100)); // let the final DMA block play
    codec_result(esp_codec_dev_close(s_speaker), "Close speaker");
    return err;
}

#if CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
static esp_err_t play_alarm(void)
{
    ESP_RETURN_ON_ERROR(speaker_open(SAMPLE_RATE), TAG, "Alarm speaker setup failed");
    int16_t stereo[CHUNK_FRAMES * 2] = {0};
    esp_err_t err = ESP_OK;
    // Warm up the amplifier, then sound three bounded pulses with short gaps.
    for (int i = 0; i < 16 && err == ESP_OK; i++) err = write_stereo(stereo, CHUNK_FRAMES);
    for (int pulse = 0; pulse < 3 && err == ESP_OK; pulse++) {
        const int total = SAMPLE_RATE * 2 / 5;
        for (int offset = 0; offset < total && err == ESP_OK; offset += CHUNK_FRAMES) {
            int frames = total - offset;
            if (frames > CHUNK_FRAMES) frames = CHUNK_FRAMES;
            for (int i = 0; i < frames; i++) {
                float envelope = fminf(1.0f, fminf((offset + i) / 160.0f, (total - offset - i) / 160.0f));
                int hz = pulse % 2 ? 1320 : 880;
                int16_t value = (int16_t)(9000.0f * envelope * sinf(6.2831853f * hz * (offset + i) / SAMPLE_RATE));
                stereo[i * 2] = stereo[i * 2 + 1] = value;
            }
            err = write_stereo(stereo, frames);
        }
        memset(stereo, 0, sizeof(stereo));
        for (int i = 0; i < 10 && err == ESP_OK; i++) err = write_stereo(stereo, CHUNK_FRAMES);
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_err_t close = codec_result(esp_codec_dev_close(s_speaker), "Close alarm speaker");
    return err == ESP_OK ? close : err;
}
#endif

static esp_err_t record_voice(size_t *count)
{
    *count = 0;
    esp_codec_dev_sample_info_t format = sample_format();
    ESP_RETURN_ON_ERROR(codec_result(esp_codec_dev_open(s_mic, &format), "Open microphone"),
                        TAG, "Microphone open failed");
    esp_err_t err = codec_result(esp_codec_dev_set_in_gain(s_mic, 27.0f), "Set microphone gain");
    int16_t samples[CHUNK_FRAMES * 2];
    uint32_t peak[2] = {0};
    uint64_t energy[2] = {0};
    size_t frames_seen = 0;
    TickType_t started = xTaskGetTickCount();
    unsigned timeouts = 0;
    while (err == ESP_OK && atomic_load(&s_pressed) && *count < RECORD_SAMPLES) {
        size_t bytes = 0;
        err = i2s_channel_read(s_rx, samples, sizeof(samples), &bytes, 100);
        if (err == ESP_ERR_TIMEOUT) {
            if (++timeouts < 10) err = ESP_OK;
            else ESP_LOGE(TAG, "Microphone read timed out repeatedly");
        } else if (err != ESP_OK) {
            break;
        } else {
            timeouts = 0;
        }
        // Process any complete frames returned, including a partial timeout read.
        size_t frames = bytes / (2 * sizeof(int16_t));
        for (size_t i = 0; i < frames && *count < RECORD_SAMPLES; i++) {
            for (int channel = 0; channel < 2; channel++) {
                int32_t value = samples[i * 2 + channel];
                uint32_t magnitude = value < 0 ? -value : value;
                if (magnitude > peak[channel]) peak[channel] = magnitude;
                energy[channel] += (int64_t)value * value;
            }
            s_recording[(*count)++] = samples[i * 2 + CONFIG_DESK_AUDIO_MIC_CHANNEL];
            frames_seen++;
        }
        // Bound wall-clock time even if the I2S input clock or stream is wrong.
        if (xTaskGetTickCount() - started > pdMS_TO_TICKS((DESK_RECORD_SECONDS+1)*1000)) {
            ESP_LOGW(TAG, "Recording stopped at wall-clock limit");
            break;
        }
    }
    codec_result(esp_codec_dev_close(s_mic), "Close microphone");
    ESP_LOGI(TAG, "LOCAL RECORDING: %u samples, %u ms, selected channel %d",
             (unsigned)*count, (unsigned)(*count * 1000 / SAMPLE_RATE), CONFIG_DESK_AUDIO_MIC_CHANNEL);
    if (frames_seen) {
        ESP_LOGI(TAG, "MIC LEVELS: left peak=%" PRIu32 " rms=%.1f; right peak=%" PRIu32 " rms=%.1f",
                 peak[0], sqrt((double)energy[0] / frames_seen),
                 peak[1], sqrt((double)energy[1] / frames_seen));
    }
    return err;
}

#if !CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
static esp_err_t play_recording(size_t count)
{
    ESP_RETURN_ON_ERROR(speaker_open(SAMPLE_RATE), TAG, "Playback setup failed");
    int16_t stereo[CHUNK_FRAMES * 2];
    esp_err_t err = ESP_OK;
    for (size_t offset = 0; offset < count && err == ESP_OK; offset += CHUNK_FRAMES) {
        size_t frames = count - offset;
        if (frames > CHUNK_FRAMES) frames = CHUNK_FRAMES;
        for (size_t i = 0; i < frames; i++) {
            stereo[i * 2] = stereo[i * 2 + 1] = s_recording[offset + i];
        }
        err = write_stereo(stereo, frames);
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    codec_result(esp_codec_dev_close(s_speaker), "Close speaker");
    return err;
}

#endif

#if CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
static bool s_reply_speaker_open;

static esp_err_t reply_begin(void)
{
    ESP_RETURN_ON_ERROR(speaker_open(24000), TAG, "AI speaker setup failed");
    s_reply_speaker_open = true;
    atomic_store(&s_state, AUDIO_PLAYING);
    desk_ui_set_face("speaking");
    return ESP_OK;
}

static esp_err_t reply_write(const int16_t *pcm, size_t count)
{
    if (count > CHUNK_FRAMES) return ESP_ERR_INVALID_SIZE;
    int16_t stereo[CHUNK_FRAMES * 2];
    for (size_t i = 0; i < count; i++) stereo[i * 2] = stereo[i * 2 + 1] = pcm[i];
    return write_stereo(stereo, count);
}
#endif

static void audio_task(void *unused)
{
    ESP_LOGI(TAG, "SPEAKER TEST: playing one-second startup tone after silent warm-up");
    if (play_tone() != ESP_OK) {
        ESP_LOGE(TAG, "Speaker test failed; reboot after checking logs");
        desk_ui_set_face("error");
        vTaskDelete(NULL);
        return;
    }
    atomic_store(&s_state, AUDIO_IDLE);
#if CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
    ESP_LOGI(TAG, "AUDIO MODE: OpenAI via Pi; MCP timer tools and local alarm playback");
#elif CONFIG_DESK_AUDIO_ECHO_ENABLE
    ESP_LOGI(TAG, "AUDIO MODE: Pi HTTPS echo; recordings are sent only after release");
#endif
    ESP_LOGI(TAG, "LOCAL AUDIO READY: hold screen and speak; release for playback (max %d seconds)",DESK_RECORD_SECONDS);
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
#if CONFIG_DESK_COMPANION_ENABLE
        if(atomic_load(&s_state)==AUDIO_INITIATIVE) {
            esp_err_t err=atomic_load(&s_cancel_comment)?ESP_FAIL:speaker_open(24000);
            bool opened=err==ESP_OK;
            if(opened) desk_ui_set_face("speaking");
            int16_t stereo[CHUNK_FRAMES*2];
            for(size_t offset=0;offset<s_comment_samples&&err==ESP_OK;offset+=CHUNK_FRAMES) {
                if(atomic_load(&s_cancel_comment)) { err=ESP_FAIL; break; }
                size_t frames=s_comment_samples-offset;
                if(frames>CHUNK_FRAMES) frames=CHUNK_FRAMES;
                for(size_t i=0;i<frames;i++) stereo[i*2]=stereo[i*2+1]=s_comment_pcm[offset+i];
                err=write_stereo(stereo,frames);
            }
            if(opened) codec_result(esp_codec_dev_close(s_speaker),"Close companion speaker");
            memset(s_comment_pcm,0,s_comment_samples*sizeof(int16_t));
            free(s_comment_pcm); s_comment_pcm=NULL; s_comment_samples=0;
            desk_companion_event(err==ESP_OK?"speech_played":"speech_dropped");
            desk_ui_set_face("idle");
            atomic_store(&s_state,AUDIO_IDLE);
            if(atomic_load(&s_pressed)) {
                atomic_store(&s_state,AUDIO_RECORDING);
                xTaskNotifyGive(s_task);
            }
            continue;
        }
#endif
#if CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
        if (atomic_load(&s_state) == AUDIO_ALARM) {
            ESP_LOGI(TAG, "ALARM PLAYBACK STARTED");
            desk_ui_set_face("alarm");
            esp_err_t alarm_error = play_alarm();
            desk_ui_set_face(alarm_error == ESP_OK ? "idle" : "error");
            ESP_LOGI(TAG, "ALARM PLAYBACK %s", alarm_error == ESP_OK ? "COMPLETE" : "FAILED");
            desk_alarm_complete(alarm_error == ESP_OK);
            atomic_store(&s_state, AUDIO_IDLE);
            if(alarm_error==ESP_OK && s_focus_alarm) desk_companion_cue("delighted");
            continue;
        }
#endif
        if (!atomic_load(&s_pressed)) {
            atomic_store(&s_state, AUDIO_IDLE);
            continue;
        }
        desk_ui_set_face("listening");
        ESP_LOGI(TAG, "LOCAL RECORDING STARTED");
        size_t count = 0;
        esp_err_t err = record_voice(&count);
        if (atomic_load(&s_pressed)) {
            ESP_LOGW(TAG, "RECORDING LIMIT REACHED: max %d seconds; release and shorten the request if needed",DESK_RECORD_SECONDS);
            while (atomic_load(&s_pressed)) vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (err == ESP_OK && count > 0) {
#if CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
            desk_ui_set_face("thinking");
            err = desk_audio_assistant(s_recording, count, reply_begin, reply_write);
            if (s_reply_speaker_open) {
                vTaskDelay(pdMS_TO_TICKS(100));
                codec_result(esp_codec_dev_close(s_speaker), "Close AI speaker");
                s_reply_speaker_open = false;
            }
#elif CONFIG_DESK_AUDIO_ECHO_ENABLE
            desk_ui_set_face("thinking");
            err = desk_audio_echo(s_recording, count);
#endif
        }
#if !CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
        if (err == ESP_OK && count > 0) {
            atomic_store(&s_state, AUDIO_PLAYING);
            desk_ui_set_face("speaking");
            ESP_LOGI(TAG, "LOCAL PLAYBACK STARTED");
            err = play_recording(count);
        }
#endif
        // Clear retained voice data before accepting another recording.
        memset(s_recording, 0, RECORD_SAMPLES * sizeof(int16_t));
        desk_ui_set_face(err == ESP_OK ? "idle" : "error");
        ESP_LOGI(TAG, "LOCAL AUDIO CYCLE %s", err == ESP_OK ? "COMPLETE" : "FAILED");
        atomic_store(&s_state, AUDIO_IDLE);
#if CONFIG_DESK_COMPANION_ENABLE
        if(err!=ESP_OK) desk_companion_cue("confused");
#endif
    }
}

esp_err_t desk_audio_start(void)
{
    ESP_RETURN_ON_ERROR(desk_ui_prepare_audio(), TAG, "Audio power/reset setup failed");
    i2s_chan_config_t channels = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channels.auto_clear = true;
    channels.dma_desc_num = 4;
    channels.dma_frame_num = 128;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channels, &s_tx, &s_rx), TAG, "I2S channel allocation failed");
    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = GPIO_NUM_0, .bclk = GPIO_NUM_34, .ws = GPIO_NUM_33,
            .dout = GPIO_NUM_13, .din = GPIO_NUM_14,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx, &config), TAG, "I2S TX setup failed");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_rx, &config), TAG, "I2S RX setup failed");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "I2S TX start failed");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_rx), TAG, "I2S RX start failed");
    audio_codec_i2s_cfg_t data_config = {.port = I2S_NUM_0, .tx_handle = s_tx, .rx_handle = s_rx};
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&data_config);
    audio_codec_i2c_cfg_t speaker_control = {
        .port = I2C_NUM_0, .addr = AW88298_CODEC_DEFAULT_ADDR, .bus_handle = desk_ui_i2c_bus(),
    };
    audio_codec_i2c_cfg_t mic_control = speaker_control;
    mic_control.addr = ES7210_CODEC_DEFAULT_ADDR;
    const audio_codec_ctrl_if_t *speaker_i2c = audio_codec_new_i2c_ctrl(&speaker_control);
    const audio_codec_ctrl_if_t *mic_i2c = audio_codec_new_i2c_ctrl(&mic_control);
    ESP_RETURN_ON_FALSE(data && speaker_i2c && mic_i2c, ESP_ERR_NO_MEM, TAG, "Codec interfaces failed");
    aw88298_codec_cfg_t speaker_config = {
        .ctrl_if = speaker_i2c, .reset_pin = -1, .hw_gain.pa_gain = 15,
    };
    es7210_codec_cfg_t mic_config = {
        .ctrl_if = mic_i2c, .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2,
    };
    const audio_codec_if_t *speaker_codec = aw88298_codec_new(&speaker_config);
    const audio_codec_if_t *mic_codec = es7210_codec_new(&mic_config);
    ESP_RETURN_ON_FALSE(speaker_codec && mic_codec, ESP_FAIL, TAG, "Audio codec initialization failed");
    esp_codec_dev_cfg_t speaker = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = speaker_codec, .data_if = data};
    esp_codec_dev_cfg_t microphone = {.dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = mic_codec, .data_if = data};
    s_speaker = esp_codec_dev_new(&speaker);
    s_mic = esp_codec_dev_new(&microphone);
#if CONFIG_SPIRAM
    s_recording = heap_caps_calloc(RECORD_SAMPLES,sizeof(int16_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
    s_recording = heap_caps_calloc(RECORD_SAMPLES,sizeof(int16_t),MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
#endif
    ESP_RETURN_ON_FALSE(s_speaker && s_mic && s_recording, ESP_ERR_NO_MEM, TAG, "Audio object or recording buffer allocation failed");
    // Clocks were enabled for codec bring-up. Stop RX until a deliberate press
    // opens the microphone; don't accumulate microphone DMA data while idle.
    ESP_RETURN_ON_ERROR(i2s_channel_disable(s_rx), TAG, "Initial microphone stop failed");
    unsigned stack_size = 8192;
#if CONFIG_DESK_AUDIO_ECHO_ENABLE || CONFIG_DESK_AUDIO_ASSISTANT_ENABLE
    stack_size = 12288;
#endif
    return xTaskCreate(audio_task, "desk_audio", stack_size,
                       NULL, 5, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void desk_audio_touch(bool pressed)
{
    atomic_store(&s_pressed, pressed);
    int expected = AUDIO_IDLE;
    if (pressed && s_task && atomic_compare_exchange_strong(&s_state, &expected, AUDIO_RECORDING)) {
        xTaskNotifyGive(s_task);
    }
}

bool desk_audio_idle(void)
{
    return atomic_load(&s_state) == AUDIO_IDLE && !atomic_load(&s_pressed);
}

bool desk_audio_request_alarm(bool focus_complete)
{
    if(desk_audio_comment_active()) { desk_audio_cancel_comment(); return false; }
    int expected = AUDIO_IDLE;
    if (!s_task || atomic_load(&s_pressed) ||
        !atomic_compare_exchange_strong(&s_state, &expected, AUDIO_ALARM)) return false;
    s_focus_alarm=focus_complete;
    xTaskNotifyGive(s_task);
    return true;
}
