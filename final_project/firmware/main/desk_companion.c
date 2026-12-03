// Local event/cue scheduler. No cloud calls, no microphone ownership here.
#include "desk_companion.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "desk_audio.h"
#include "desk_ui.h"
#include "desk_nfc.h"
#include "companion_policy.h"
#include "head_motion.h"
#include "desk_tls.h"
#include "network.h"
#include "driver/i2c_master.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static void request_cue(const char *expression,bool wide);

#if CONFIG_DESK_COMPANION_ENABLE
static const char *TAG = "desk_companion";
typedef enum { CUE_NONE, CUE_CURIOUS, CUE_FOCUSED, CUE_CONFUSED, CUE_DELIGHTED, CUE_PLAYFUL } cue_t;
static const char *CUES[] = {"none", "curious", "focused", "confused", "delighted", "playful"};
typedef struct { uint32_t seq; int64_t at; const char *name; } event_t;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static event_t s_events[8];
static unsigned s_count;
static uint32_t s_seq, s_boot;
static cue_t s_requested;
static unsigned s_cue_generation;
static atomic_uint s_interrupt;
static atomic_bool s_ready;
static bool s_focus, s_quiet = true, s_idle_gestures, s_movement, s_leds, s_speech_allowed;
static bool s_wide_looks, s_requested_wide, s_attention_busy;
static int s_look_angle=45;
static int s_playfulness = 50;
static unsigned s_activity_level;
static int64_t s_context_at, s_interaction_at, s_delighted_at;
static bool s_fetching;
static i2c_master_dev_handle_t s_body;
static atomic_bool s_lights_available;
static QueueHandle_t s_head_jobs, s_comments;
typedef struct { int yaw, pitch; bool wide; unsigned interrupt, generation; } head_job_t;
typedef struct { char id[37]; unsigned interrupt; int64_t expires; } comment_job_t;

static cue_t parse_cue(const char *name)
{
    if (name) for (int i = 1; i <= CUE_PLAYFUL; i++) if (!strcmp(name, CUES[i])) return i;
    return CUE_NONE;
}

static esp_err_t body_update(uint8_t reg, uint8_t clear, uint8_t set)
{
    uint8_t value=0;
    esp_err_t err = i2c_master_transmit_receive(s_body, &reg, 1, &value, 1, 50);
    uint8_t data[] = {reg, (value & ~clear) | set};
    return err == ESP_OK ? i2c_master_transmit(s_body, data, 2, 50) : err;
}

static esp_err_t lights(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_body) return ESP_ERR_INVALID_STATE;
    uint16_t rgb = ((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3);
    uint8_t packet[25] = {0x30};
    for (int i = 0; i < 12; i++) { packet[1+i*2] = rgb; packet[2+i*2] = rgb >> 8; }
    esp_err_t err = i2c_master_transmit(s_body, packet, sizeof(packet), 50);
    if (err == ESP_OK) err = body_update(0x24, 0x3f, 12 | 0x40);
    return err;
}

#if CONFIG_DESK_COMPANION_GESTURES_ENABLE
static void head_task(void *unused)
{
    head_job_t job;
    while (true) {
        if (xQueueReceive(s_head_jobs, &job, portMAX_DELAY) != pdTRUE) continue;
        if (atomic_load(&s_interrupt) != job.interrupt || desk_head_busy() || !desk_audio_idle() || strcmp(desk_ui_activity(),"idle")) continue;
        // Head driver serializes with requested camera moves and checks cancellation.
        if(job.wide) desk_head_look(job.yaw,job.generation);
        else desk_head_gesture(job.yaw, job.pitch, job.generation);
    }
}
#endif

static void download_task(void *unused)
{
    comment_job_t job;
    while (true) {
        if (xQueueReceive(s_comments, &job, portMAX_DELAY) != pdTRUE) continue;
        int16_t *pcm = NULL;
        esp_http_client_handle_t client = NULL;
        bool accepted = false;
        if (atomic_load(&s_interrupt) != job.interrupt || desk_head_busy() || !desk_audio_idle() ||
            !desk_network_connected() || !desk_tls_clock_ready()) goto cleanup;
        char url[256], authorization[160];
        int n = snprintf(url, sizeof(url), "%s/comments/%s", CONFIG_DESK_PI_COMPANION_URL, job.id);
        if (n <= 0 || n >= sizeof(url) || strncmp(url, "https://", 8)) goto cleanup;
        const esp_http_client_config_t cfg = {.url = url, .cert_pem = desk_tls_certificate(),
            .timeout_ms = 1000, .disable_auto_redirect = true, .buffer_size = 1024};
        client = esp_http_client_init(&cfg);
        if (!client) goto cleanup;
        snprintf(authorization, sizeof(authorization), "Bearer %s", CONFIG_DESK_DEVICE_TOKEN);
        if (esp_http_client_set_header(client, "Authorization", authorization) != ESP_OK ||
            esp_http_client_open(client, 0) != ESP_OK || esp_http_client_fetch_headers(client) < 0 ||
            esp_http_client_get_status_code(client) != 200) goto cleanup;
        int64_t length = esp_http_client_get_content_length(client);
        if (length <= 0 || length % 2 || length > 24000 * 2 * 8) goto cleanup;
        pcm = heap_caps_malloc(length, MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
        if(!pcm && heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT) > length + 65536)
            pcm = heap_caps_malloc(length, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!pcm) goto cleanup;
        size_t received = 0;
        while (received < length) {
            if (atomic_load(&s_interrupt) != job.interrupt || esp_timer_get_time()/1000 > job.expires) goto cleanup;
            int got = esp_http_client_read(client, (char *)pcm + received, length - received);
            if (got <= 0) goto cleanup;
            received += got;
        }
        if (atomic_load(&s_interrupt) == job.interrupt && esp_timer_get_time()/1000 <= job.expires &&
            esp_http_client_is_complete_data_received(client)) {
            accepted = desk_audio_request_comment(pcm, length / 2, job.interrupt);
            if (accepted) pcm = NULL; // Audio worker owns and frees it.
        }
cleanup:
        if (client) { esp_http_client_close(client); esp_http_client_cleanup(client); }
        if (pcm) { memset(pcm, 0, heap_caps_get_allocated_size(pcm)); free(pcm); }
        portENTER_CRITICAL(&s_lock);
        if(atomic_load(&s_interrupt)==job.interrupt) s_fetching = false;
        portEXIT_CRITICAL(&s_lock);
        if (!accepted) desk_companion_event("speech_dropped");
    }
}

static void companion_task(void *unused)
{
    unsigned generation = 0;
    cue_t cue = CUE_NONE;
    int phase = -2, last_led = -1;
    int64_t began = 0, next_opportunity = esp_timer_get_time()/1000 + 90000 + esp_random()%150000;
    unsigned previous_level=99;
    int64_t last_gesture = 0;
    int64_t last_cue_at=0;
    cue_t last_cue=CUE_NONE;
    bool head_sent = false, previous_focus = false, wide_cue=false;
    while (true) {
        if(!s_ready) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        int64_t now = esp_timer_get_time()/1000;
        portENTER_CRITICAL(&s_lock);
        unsigned requested_generation = s_cue_generation;
        cue_t requested = s_requested;
        bool requested_wide=s_requested_wide, wide_looks=s_wide_looks;
#if CONFIG_DESK_COMPANION_GESTURES_ENABLE
        int look_angle=s_look_angle;
#endif
        bool focus = s_focus, quiet = s_quiet, idle_gestures = s_idle_gestures, attention_busy=s_attention_busy;
        bool leds = s_leds;
#if CONFIG_DESK_COMPANION_GESTURES_ENABLE
        bool movement = s_movement;
#endif
        bool fresh = s_context_at && now - s_context_at < 30000;
        int playfulness = s_playfulness;
        unsigned level=s_activity_level;
        int64_t interaction = s_interaction_at;
        portEXIT_CRITICAL(&s_lock);
        desk_cadence_t cadence=desk_companion_cadence(level);
        if(level!=previous_level) {
            previous_level=level;
            next_opportunity=now+cadence.minimum_ms+esp_random()%(cadence.maximum_ms-cadence.minimum_ms);
            ESP_LOGI(TAG,"ACTIVITY PROFILE: %s; opportunities %lu..%lu seconds",
                level==2?"demo":level==1?"lively":"normal",
                (unsigned long)cadence.minimum_ms/1000,(unsigned long)cadence.maximum_ms/1000);
        }
        if (focus != previous_focus) { desk_ui_set_focusing(focus); previous_focus = focus; }
        if (requested_generation != generation) {
            generation = requested_generation; cue = requested; began = now; wide_cue=requested_wide;
            phase = -2; head_sent = false;
            if(cue!=CUE_NONE) { last_cue=cue; last_cue_at=now; }
            if (cue == CUE_DELIGHTED) {
                portENTER_CRITICAL(&s_lock); s_delighted_at = now; portEXIT_CRITICAL(&s_lock);
            }
            ESP_LOGI(TAG, "CUE: %s (activity preserved)", CUES[cue]);
        }
        const char *activity = desk_ui_activity();
        bool idle = !attention_busy && !desk_head_busy() && desk_audio_idle() && (!strcmp(activity, "idle") || !strcmp(activity, "focusing") || !strcmp(activity, "sleeping"));
        // Eye overlays preserve the actual activity. Head work is eligible only
        // at its scheduled beat while idle; skipped work is never deferred.
        if (!strcmp(activity,"alarm") || now - began > (wide_cue?11000:2400)) {
            if(cue!=CUE_NONE) desk_head_cancel_gesture();
            cue = CUE_NONE;
        }
        int next_phase = cue == CUE_NONE ? -1 : (now - began < 180 ? 0 : now - began < 300 ? 1 : 2);
        if (next_phase != phase) {
            phase = next_phase;
            desk_ui_expression(CUES[cue], next_phase < 0 ? 0 : next_phase);
        }
        if (cue != CUE_NONE && cue != CUE_FOCUSED && !head_sent && now - began >= 320) {
            head_sent = true;
#if CONFIG_DESK_COMPANION_GESTURES_ENABLE
            if (movement && fresh && idle && !strcmp(activity,"idle") && !focus && desk_head_enabled()) {
                head_job_t job = {.yaw = cue == CUE_PLAYFUL ? 5 : cue == CUE_CONFUSED ? 2 : 0,
                    .pitch = cue == CUE_DELIGHTED ? 3 : 2, .interrupt = atomic_load(&s_interrupt),
                    .generation = desk_head_gesture_generation(), .wide=wide_cue};
                if(playfulness>=70 && !wide_cue) {
                    job.yaw=cue==CUE_PLAYFUL?10:cue==CUE_CONFUSED?5:cue==CUE_CURIOUS?4:0;
                    if(esp_random()&1) job.yaw=-job.yaw;
                    job.pitch=cue==CUE_DELIGHTED?5:3;
                }
                if(wide_cue) { job.yaw=(esp_random()&1)?look_angle:-look_angle; job.pitch=0; }
                xQueueOverwrite(s_head_jobs, &job);
            }
#endif
        }
        int led = !leds ? 0 : !strcmp(activity, "alarm") ? 6 : quiet || !fresh ? 0 :
            !strcmp(activity, "listening") ? 1 : !strcmp(activity, "speaking") ? 2 :
            focus ? 3 : cue == CUE_DELIGHTED ? 2 : cue == CUE_CONFUSED ? 4 :
            cue == CUE_PLAYFUL ? 5 : cue == CUE_CURIOUS ? 1 : 7;
        if (led != last_led && s_body) {
            static const uint8_t colors[][3] = {{0,0,0},{0,12,24},{0,24,8},{16,12,0},
                {16,0,20},{16,4,16},{28,8,0},{8,8,4}};
            if (lights(colors[led][0], colors[led][1], colors[led][2]) != ESP_OK) {
                ESP_LOGW(TAG, "Body LEDs unavailable; visual cues continue on display");
                i2c_master_bus_rm_device(s_body); s_body = NULL;
                atomic_store(&s_lights_available,false);
            }
            last_led = led;
        }
        if (now >= next_opportunity) {
            next_opportunity = now + cadence.minimum_ms+esp_random()%(cadence.maximum_ms-cadence.minimum_ms); // No catch-up queue.
            if (fresh && idle && !strcmp(activity,"idle") && !focus && !quiet && interaction && now - interaction >= cadence.engagement_age_ms && now - interaction < 900000) {
                desk_companion_event("idle_opportunity");
                cue_t ambient=level>0&&playfulness>=50&&last_cue==CUE_CURIOUS?CUE_PLAYFUL:CUE_CURIOUS;
                if (idle_gestures && cue == CUE_NONE && now - last_gesture >= cadence.gesture_gap_ms &&
                    !(last_cue==ambient&&now-last_cue_at<cadence.repeat_guard_ms) &&
                    esp_random()%100 < (unsigned)playfulness*cadence.chance_percent/100) {
                    request_cue(CUES[ambient],wide_looks); last_gesture = now;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}
#endif

unsigned desk_companion_generation(void)
{
#if CONFIG_DESK_COMPANION_ENABLE
    return atomic_load(&s_interrupt);
#else
    return 0;
#endif
}

void desk_companion_event(const char *name)
{
#if CONFIG_DESK_COMPANION_ENABLE
    if (!s_ready || !name) return;
    static const char *allowed[] = {"tap","talk","nfc","arrival","idle_opportunity","dismiss","play","speech_played","speech_dropped"};
    const char *canonical = NULL;
    for (int i = 0; i < sizeof(allowed)/sizeof(allowed[0]); i++) if (!strcmp(name, allowed[i])) canonical = allowed[i];
    if (!canonical) return;
    int64_t now = esp_timer_get_time()/1000;
    portENTER_CRITICAL(&s_lock);
    if (s_count == 8) { memmove(s_events, s_events+1, 7*sizeof(event_t)); s_count--; }
    if (++s_seq > 2147483647) { s_seq = 1; s_boot++; s_count = 0; }
    s_events[s_count++] = (event_t){.seq = s_seq, .at = now, .name = canonical};
    if (!strcmp(canonical,"tap") || !strcmp(canonical,"talk") || !strcmp(canonical,"nfc") || !strcmp(canonical,"play")) s_interaction_at = now;
    portEXIT_CRITICAL(&s_lock);
#endif
}

void desk_companion_cue(const char *expression) { request_cue(expression,false); }

static void request_cue(const char *expression,bool wide)
{
#if CONFIG_DESK_COMPANION_ENABLE
    cue_t cue = parse_cue(expression);
    if (!s_ready || cue == CUE_NONE) return;
    desk_head_cancel_gesture();
    portENTER_CRITICAL(&s_lock);
    s_requested = cue; s_requested_wide=wide; s_cue_generation++;
    portEXIT_CRITICAL(&s_lock);
#endif
}

void desk_companion_interrupt(void)
{
#if CONFIG_DESK_COMPANION_ENABLE
    atomic_fetch_add(&s_interrupt, 1);
    desk_head_interrupt();
    desk_audio_cancel_comment();
    portENTER_CRITICAL(&s_lock); s_requested = CUE_NONE; s_cue_generation++; s_fetching=false; portEXIT_CRITICAL(&s_lock);
    if (s_head_jobs) xQueueReset(s_head_jobs);
    if (s_comments) xQueueReset(s_comments);
#endif
}

void desk_companion_touch(bool pressed)
{
#if CONFIG_DESK_COMPANION_ENABLE
    if (!pressed) return;
    bool speaking = desk_audio_comment_active();
    portENTER_CRITICAL(&s_lock); bool fetching = s_fetching; portEXIT_CRITICAL(&s_lock);
    desk_companion_event("tap");
    desk_companion_interrupt();
    desk_ui_note_interaction();
    if (speaking || fetching) desk_companion_event("dismiss");
    desk_companion_cue("curious");
#endif
}

void desk_companion_tap(void)
{
#if CONFIG_DESK_COMPANION_ENABLE
    int64_t now = esp_timer_get_time()/1000;
    portENTER_CRITICAL(&s_lock); bool celebrate = s_delighted_at && now-s_delighted_at < 15000; portEXIT_CRITICAL(&s_lock);
    if (celebrate) { desk_companion_event("play"); desk_companion_cue("playful"); }
#endif
}

void desk_companion_nfc(void)
{
    desk_companion_interrupt(); desk_ui_note_interaction(); desk_companion_event("nfc"); desk_companion_cue("curious");
}

int desk_companion_payload(char *buffer, size_t capacity, uint32_t *last_event)
{
    *last_event = 0;
#if CONFIG_DESK_COMPANION_ENABLE
    if (!s_ready) return snprintf(buffer, capacity, "null");
    event_t events[8]; unsigned count; uint32_t boot;
    portENTER_CRITICAL(&s_lock); count = s_count; boot = s_boot; memcpy(events,s_events,count*sizeof(event_t)); portEXIT_CRITICAL(&s_lock);
    cJSON *root = cJSON_CreateObject(), *array = cJSON_CreateArray();
    if (!root || !array) { cJSON_Delete(root); cJSON_Delete(array); return -1; }
    char boot_id[9]; snprintf(boot_id,sizeof(boot_id),"%08lx",(unsigned long)boot);
    cJSON_AddStringToObject(root,"boot_id",boot_id);
    cJSON_AddStringToObject(root,"activity",desk_ui_activity());
    cJSON_AddBoolToObject(root,"leds_available",atomic_load(&s_lights_available));
    cJSON_AddBoolToObject(root,"nfc_available",desk_nfc_ready());
#if CONFIG_DESK_COMPANION_GESTURES_ENABLE
    cJSON_AddBoolToObject(root,"gestures_available",desk_head_enabled());
#else
    cJSON_AddBoolToObject(root,"gestures_available",false);
#endif
    cJSON_AddItemToObject(root,"events",array);
    int64_t now = esp_timer_get_time()/1000;
    for (unsigned i=0;i<count;i++) {
        *last_event = events[i].seq;
        int64_t age = now-events[i].at;
        int64_t limit=!strcmp(events[i].name,"speech_played")||!strcmp(events[i].name,"speech_dropped")?30000:5000;
        if (age > limit) continue;
        cJSON *event = cJSON_CreateObject();
        if (!event) { cJSON_Delete(root); return -1; }
        cJSON_AddNumberToObject(event,"seq",events[i].seq);
        cJSON_AddStringToObject(event,"name",events[i].name);
        cJSON_AddNumberToObject(event,"age_ms",age);
        cJSON_AddItemToArray(array,event);
    }
    bool ok = cJSON_PrintPreallocated(root,buffer,capacity,false);
    cJSON_Delete(root);
    return ok ? strlen(buffer) : -1;
#else
    return snprintf(buffer,capacity,"null");
#endif
}

void desk_companion_ack_events(uint32_t last_event)
{
#if CONFIG_DESK_COMPANION_ENABLE
    portENTER_CRITICAL(&s_lock);
    unsigned keep=0;
    for (unsigned i=0;i<s_count;i++) if(s_events[i].seq>last_event) s_events[keep++]=s_events[i];
    s_count=keep;
    portEXIT_CRITICAL(&s_lock);
#endif
}

void desk_companion_context(const cJSON *context, int64_t request_ms)
{
#if CONFIG_DESK_COMPANION_ENABLE
    if (!s_ready || !cJSON_IsObject(context)) return;
    const cJSON *focus=cJSON_GetObjectItemCaseSensitive(context,"focusing"), *quiet=cJSON_GetObjectItemCaseSensitive(context,"quiet");
    const cJSON *movement=cJSON_GetObjectItemCaseSensitive(context,"movement"), *leds=cJSON_GetObjectItemCaseSensitive(context,"leds");
    const cJSON *idle=cJSON_GetObjectItemCaseSensitive(context,"idle_gestures"), *play=cJSON_GetObjectItemCaseSensitive(context,"playfulness");
    const cJSON *speech=cJSON_GetObjectItemCaseSensitive(context,"unsolicited_speech");
    const cJSON *attention=cJSON_GetObjectItemCaseSensitive(context,"attention_busy");
    if(attention && !cJSON_IsBool(attention)) return;
    const cJSON *wide=cJSON_GetObjectItemCaseSensitive(context,"wide_looks");
    const cJSON *angle=cJSON_GetObjectItemCaseSensitive(context,"look_angle");
    if(wide && !cJSON_IsBool(wide)) return;
    if(angle && (!cJSON_IsNumber(angle)||angle->valuedouble!=angle->valueint||angle->valueint<10||angle->valueint>75)) return;
    const cJSON *activity_level=cJSON_GetObjectItemCaseSensitive(context,"activity_level");
    unsigned level=0;
    if(cJSON_IsString(activity_level)) {
        if(!strcmp(activity_level->valuestring,"lively")) level=1;
        else if(!strcmp(activity_level->valuestring,"demo")) level=2;
        else if(strcmp(activity_level->valuestring,"normal")) return;
    }
    if (!cJSON_IsBool(focus)||!cJSON_IsBool(quiet)||!cJSON_IsBool(movement)||!cJSON_IsBool(leds)||!cJSON_IsBool(idle)||!cJSON_IsBool(speech)||
        !cJSON_IsNumber(play)||play->valuedouble!=play->valueint||play->valueint<0||play->valueint>100) return;
    portENTER_CRITICAL(&s_lock);
    bool cancel = (cJSON_IsTrue(focus)&&!s_focus)||(cJSON_IsTrue(quiet)&&!s_quiet)||(!cJSON_IsTrue(movement)&&s_movement)||
        (!cJSON_IsTrue(speech)&&s_speech_allowed) || (!cJSON_IsTrue(wide)&&s_wide_looks) || (cJSON_IsTrue(attention)&&!s_attention_busy);
    s_focus=cJSON_IsTrue(focus); s_quiet=cJSON_IsTrue(quiet); s_movement=cJSON_IsTrue(movement);
    s_leds=cJSON_IsTrue(leds); s_idle_gestures=cJSON_IsTrue(idle); s_playfulness=play->valueint;
    s_speech_allowed=cJSON_IsTrue(speech);
    s_attention_busy=cJSON_IsTrue(attention);
    s_wide_looks=cJSON_IsTrue(wide); s_look_angle=angle?angle->valueint:45;
    s_activity_level=level;
    s_context_at=esp_timer_get_time()/1000;
    const cJSON *recent=cJSON_GetObjectItemCaseSensitive(context,"recent_interaction_seconds");
    if(cJSON_IsNumber(recent)&&recent->valuedouble>=0&&recent->valuedouble<=900) {
        int64_t at=s_context_at-(int64_t)(recent->valuedouble*1000);
        if(at>s_interaction_at) s_interaction_at=at;
    }
    portEXIT_CRITICAL(&s_lock);
    if (cancel) desk_companion_interrupt();
    const cJSON *cue=cJSON_GetObjectItemCaseSensitive(context,"cue");
    const cJSON *expression=cJSON_GetObjectItemCaseSensitive(cue,"expression");
    const cJSON *ttl=cJSON_GetObjectItemCaseSensitive(cue,"ttl_ms");
    if(cJSON_IsString(expression)&&cJSON_IsNumber(ttl)&&ttl->valuedouble>request_ms&&ttl->valuedouble<=5000) {
        desk_ui_note_interaction(); desk_companion_cue(expression->valuestring);
    }
    const cJSON *comment=cJSON_GetObjectItemCaseSensitive(context,"comment_id");
    const cJSON *comment_ttl=cJSON_GetObjectItemCaseSensitive(context,"comment_ttl_ms");
    if (cJSON_IsString(comment)&&strlen(comment->valuestring)==36&&cJSON_IsNumber(comment_ttl)&&
        comment_ttl->valuedouble>request_ms&&cJSON_IsTrue(speech)&&desk_audio_idle()) {
        int64_t remaining=(int64_t)comment_ttl->valuedouble-request_ms;
        if(remaining>4000) remaining=4000;
        comment_job_t job={.interrupt=atomic_load(&s_interrupt),.expires=esp_timer_get_time()/1000+remaining};
        bool valid=true;
        for (int i=0;i<36;i++) if(!strchr("0123456789abcdef-",comment->valuestring[i])) valid=false;
        if(valid) {
            memcpy(job.id,comment->valuestring,37);
            portENTER_CRITICAL(&s_lock); s_fetching=true; portEXIT_CRITICAL(&s_lock);
            xQueueOverwrite(s_comments,&job);
        }
    }
#endif
}

esp_err_t desk_companion_start(void)
{
#if CONFIG_DESK_COMPANION_ENABLE
    s_boot=esp_random();
    s_comments=xQueueCreate(1,sizeof(comment_job_t));
    if(!s_comments) return ESP_ERR_NO_MEM;
#if CONFIG_DESK_COMPANION_GESTURES_ENABLE
    s_head_jobs=xQueueCreate(1,sizeof(head_job_t));
    if(!s_head_jobs) return ESP_ERR_NO_MEM;
#endif
    const i2c_device_config_t cfg={.dev_addr_length=I2C_ADDR_BIT_LEN_7,.device_address=0x6f,.scl_speed_hz=100000};
    if (i2c_master_bus_add_device(desk_ui_i2c_bus(),&cfg,&s_body)==ESP_OK) {
        // Official StackChan-BSP: PY32 GPIO13 drives twelve RGB LEDs.
        if (body_update(0x04,0,0x20)!=ESP_OK || body_update(0x0a,0,0x20)!=ESP_OK ||
            body_update(0x14,0x20,0)!=ESP_OK || lights(0,0,0)!=ESP_OK) {
            i2c_master_bus_rm_device(s_body); s_body=NULL;
        }
        atomic_store(&s_lights_available,s_body!=NULL);
    }
    s_ready=true;
    BaseType_t started=xTaskCreate(companion_task,"companion",6144,NULL,3,NULL);
#if CONFIG_DESK_COMPANION_GESTURES_ENABLE
    if(started==pdPASS) started=xTaskCreate(head_task,"cue_head",4096,NULL,3,NULL);
#endif
    if(started==pdPASS) started=xTaskCreate(download_task,"cue_audio_net",8192,NULL,3,NULL);
    if(started!=pdPASS) { s_ready=false; return ESP_ERR_NO_MEM; }
    ESP_LOGI(TAG,"COMPANION READY: interruptible cues, local opportunities; gesture motion=%s",
#if CONFIG_DESK_COMPANION_GESTURES_ENABLE
        "permitted only when Pi setting also enables it"
#else
        "disabled until configured and physically tested"
#endif
    );
#endif
    return ESP_OK;
}
