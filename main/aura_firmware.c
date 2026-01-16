#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "freertos/timers.h" // Added for the 5s timer
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "esp_websocket_client.h"

// Hardware & Graphics
#include "bsp/esp-box-3.h"
#include "esp_codec_dev.h" 
#include "esp_codec_dev_defaults.h"
#include "lvgl.h" 

// ====================================================
//  USER CONFIGURATION
// ====================================================
/**
 * @brief WiFi SSID for network connection
 * @note  Fill with your hotspot or router SSID
 */
#define WIFI_SSID      "<ENTER_WIFI_SSID>"

/**
 * @brief WiFi Password for network connection
 * @note  Fill with your hotspot or router Password
 */
#define WIFI_PASS      "<ENTER_WIFI_PASSWORD>"

/**
 * @brief WebSocket Server URI for AURA Brain backend
 * @example ws://<SERVER-IP>:8000/ws/audio
 * @note   Must point to running server.py instance
 */
#define BRAIN_SERVER_URI "<ENTER_SERVER_URI>"

static const char *TAG = "AURA";

// Traffic Control Flag
static bool is_system_speaking = false; 

// ====================================================
//  UI / FACE SYSTEM 
// ====================================================
lv_obj_t * face_screen;
lv_obj_t * left_eye;
lv_obj_t * right_eye;
lv_obj_t * mouth;
lv_obj_t * left_ear;
lv_obj_t * right_ear;
lv_obj_t * spinner;
lv_timer_t * blink_timer;

// Sleep Timer Handle
TimerHandle_t sleep_timer_handle = NULL;
bool is_sleeping = true;

// Forward declarations
void aura_set_state_sleeping(void);
void aura_set_state_wake_listening(void); 
void aura_set_state_speaking(void);
void aura_update_mouth_amplitude(int amplitude);
void reset_sleep_timer(void);

// --- UI Helper Functions ---
static void blink_anim_cb(void * var, int32_t v) {
    lv_obj_set_height((lv_obj_t*)var, v);
}

static void trigger_blink(lv_timer_t * timer) {
    if (!is_sleeping && lv_obj_has_flag(spinner, LV_OBJ_FLAG_HIDDEN)) {
        lv_anim_t a; lv_anim_init(&a); lv_anim_set_var(&a, left_eye);
        lv_anim_set_values(&a, 80, 2); lv_anim_set_time(&a, 150);
        lv_anim_set_playback_time(&a, 150); lv_anim_set_repeat_count(&a, 1);
        lv_anim_set_exec_cb(&a, blink_anim_cb); lv_anim_start(&a);
        lv_anim_set_var(&a, right_eye); lv_anim_start(&a);
    }
}

static lv_obj_t* create_eye(lv_obj_t* parent, int x_offset) {
    lv_obj_t* eye = lv_obj_create(parent);
    lv_obj_set_size(eye, 50, 80); lv_obj_set_style_radius(eye, 40, 0);
    lv_obj_set_style_bg_color(eye, lv_color_hex(0x00D1FF), 0);
    lv_obj_set_style_border_width(eye, 0, 0);
    lv_obj_align(eye, LV_ALIGN_CENTER, x_offset, -20); return eye;
}

static lv_obj_t* create_ear(lv_obj_t* parent, int x_offset, bool is_left) {
    lv_obj_t* ear = lv_arc_create(parent); lv_obj_set_size(ear, 30, 60);
    lv_arc_set_bg_angles(ear, 0, 180);
    if(is_left) lv_arc_set_rotation(ear, 90); else lv_arc_set_rotation(ear, 270);
    lv_obj_set_style_arc_color(ear, lv_color_hex(0xFFAA00), LV_PART_MAIN);
    lv_obj_set_style_arc_width(ear, 5, LV_PART_MAIN);
    lv_obj_remove_style(ear, NULL, LV_PART_KNOB); lv_obj_remove_style(ear, NULL, LV_PART_INDICATOR);
    lv_obj_align(ear, LV_ALIGN_CENTER, x_offset, -20); return ear;
}

void ui_init_aura(void) {
    bsp_display_lock(0);
    face_screen = lv_obj_create(NULL); lv_obj_set_style_bg_color(face_screen, lv_color_black(), 0); lv_scr_load(face_screen);
    left_eye = create_eye(face_screen, -60); right_eye = create_eye(face_screen, 60);
    mouth = lv_obj_create(face_screen); lv_obj_set_size(mouth, 40, 5);
    lv_obj_set_style_radius(mouth, 5, 0); lv_obj_set_style_bg_color(mouth, lv_color_white(), 0);
    lv_obj_set_style_border_width(mouth, 0, 0); lv_obj_align(mouth, LV_ALIGN_CENTER, 0, 60);
    left_ear = create_ear(face_screen, -110, true); right_ear = create_ear(face_screen, 110, false);
    spinner = lv_spinner_create(face_screen); lv_spinner_set_anim_params(spinner, 1000, 60);
    lv_obj_set_size(spinner, 100, 100); lv_obj_align(spinner, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(spinner, LV_OBJ_FLAG_HIDDEN);
    bsp_display_unlock(); aura_set_state_sleeping(); 
}

// --- STATE FUNCTIONS ---
void aura_set_state_sleeping(void) {
    bsp_display_lock(0); is_sleeping = true;
    lv_obj_add_flag(spinner, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(left_ear, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(right_ear, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(mouth, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(left_eye, 50, 5); lv_obj_set_size(right_eye, 50, 5);
    lv_obj_set_style_bg_color(left_eye, lv_color_hex(0x555555), 0);
    lv_obj_set_style_bg_color(right_eye, lv_color_hex(0x555555), 0);
    if(blink_timer == NULL) blink_timer = lv_timer_create(trigger_blink, 3000, NULL);
    bsp_display_unlock(); ESP_LOGI(TAG, "State: SLEEPING");
}

void aura_set_state_wake_listening(void) {
    bsp_display_lock(0); is_sleeping = false;
    lv_obj_clear_flag(left_ear, LV_OBJ_FLAG_HIDDEN); lv_obj_clear_flag(right_ear, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(mouth, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(spinner, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_size(left_eye, 50, 80); lv_obj_set_size(right_eye, 50, 80);
    lv_obj_set_style_bg_color(left_eye, lv_color_hex(0x00D1FF), 0);
    lv_obj_set_style_bg_color(right_eye, lv_color_hex(0x00D1FF), 0);
    lv_obj_set_size(mouth, 40, 5); bsp_display_unlock(); reset_sleep_timer();
    ESP_LOGI(TAG, "State: WAKE / LISTENING");
}

void aura_set_state_speaking(void) {
    bsp_display_lock(0); is_sleeping = false;
    lv_obj_set_style_bg_color(left_eye, lv_color_hex(0x00FF00), 0);
    lv_obj_set_style_bg_color(right_eye, lv_color_hex(0x00FF00), 0);
    lv_obj_clear_flag(mouth, LV_OBJ_FLAG_HIDDEN); bsp_display_unlock();
    if(sleep_timer_handle) xTimerStop(sleep_timer_handle, 0); 
    ESP_LOGI(TAG, "State: SPEAKING");
}

// 🔴 FIX: Proper Indentation for Compiler
void aura_update_mouth_amplitude(int amplitude) {
    if(is_sleeping) {
        return;
    }
    
    bsp_display_lock(0);
    int height = 5 + (amplitude / 2); 
    if (height > 60) height = 60;
    
    int width = 40 + (amplitude / 4); 
    lv_obj_set_size(mouth, width, height); 
    bsp_display_unlock();
}

void sleep_timer_callback(TimerHandle_t xTimer) { aura_set_state_sleeping(); }
void reset_sleep_timer(void) {
    if (sleep_timer_handle) { xTimerChangePeriod(sleep_timer_handle, pdMS_TO_TICKS(15000), 0); xTimerStart(sleep_timer_handle, 0); }
}

// ====================================================
//  NETWORK & LOGIC
// ====================================================
static esp_websocket_client_handle_t ws_client = NULL;
static bool is_connected = false;
static esp_codec_dev_handle_t mic_handle = NULL;
static esp_codec_dev_handle_t spk_handle = NULL;
static StreamBufferHandle_t audio_stream_buffer = NULL;

static void websocket_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;
    if (event_id == WEBSOCKET_EVENT_CONNECTED) {
        is_connected = true; aura_set_state_wake_listening(); is_system_speaking = false;
    } 
    else if (event_id == WEBSOCKET_EVENT_DISCONNECTED) {
        is_connected = false; aura_set_state_sleeping();
    } 
    else if (event_id == WEBSOCKET_EVENT_DATA) {
        if (data->op_code == 0x01 && data->data_len > 0) { 
            if (strncmp((char*)data->data_ptr, "listening", data->data_len) == 0) {
                aura_set_state_wake_listening(); is_system_speaking = false;
            }
            else if (strncmp((char*)data->data_ptr, "speaking", data->data_len) == 0) {
                aura_set_state_speaking(); is_system_speaking = true;
            }
            else if (strncmp((char*)data->data_ptr, "thinking", data->data_len) == 0) {
                is_system_speaking = true;
            }
        }
        else if (data->op_code == 0x02 && data->data_len > 0) {
            xStreamBufferSend(audio_stream_buffer, (void *)data->data_ptr, data->data_len, 0);
        }
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) esp_wifi_connect();
    else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) { esp_wifi_connect(); is_connected = false; }
    else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) esp_websocket_client_start(ws_client);
}

void play_task(void *arg)
{
    size_t bytes_read;
    uint8_t *play_buff = heap_caps_malloc(1024, MALLOC_CAP_SPIRAM);
    bool was_speaking = false;
    while (1) {
        bytes_read = xStreamBufferReceive(audio_stream_buffer, (void *)play_buff, 1024, pdMS_TO_TICKS(100));
        if (bytes_read > 0) {
            if (!was_speaking) { if(sleep_timer_handle) xTimerStop(sleep_timer_handle, 0); was_speaking = true; }
            esp_codec_dev_write(spk_handle, play_buff, bytes_read);
            int volume = play_buff[0] % 100; aura_update_mouth_amplitude(volume);
        } else {
             if (was_speaking) { was_speaking = false; }
             aura_update_mouth_amplitude(0);
        }
    }
    free(play_buff); vTaskDelete(NULL);
}

// 🔴 UPDATED FEED TASK (WITH DELAY & TRAFFIC CONTROL)
void feed_task(void *arg)
{
    int audio_chunksize = 1024 * sizeof(int16_t);
    int16_t *buff = heap_caps_malloc(audio_chunksize, MALLOC_CAP_SPIRAM);
    int watchdog_counter = 0;

    // 🔴 STARTUP DELAY TO PREVENT CRASH
    vTaskDelay(pdMS_TO_TICKS(2000));

    while (1) {
        if (is_connected && !is_system_speaking) {
            esp_err_t ret = esp_codec_dev_read(mic_handle, buff, audio_chunksize);
            if (ret == ESP_OK) esp_websocket_client_send_bin(ws_client, (char *)buff, audio_chunksize, portMAX_DELAY);
            watchdog_counter = 0;
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
            if(is_system_speaking) {
                watchdog_counter++;
                if(watchdog_counter > 100) { is_system_speaking = false; aura_set_state_wake_listening(); }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    free(buff); vTaskDelete(NULL);
}

void setup_network()
{
    nvs_flash_init(); esp_netif_init(); esp_event_loop_create_default(); esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT(); esp_wifi_init(&cfg);
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL);
    wifi_config_t wifi_config = { .sta = { .ssid = WIFI_SSID, .password = WIFI_PASS, .threshold.authmode = WIFI_AUTH_WPA2_PSK } };
    esp_wifi_set_mode(WIFI_MODE_STA); esp_wifi_set_config(WIFI_IF_STA, &wifi_config); esp_wifi_start(); esp_wifi_set_ps(WIFI_PS_NONE); 
    esp_websocket_client_config_t ws_cfg = {
        .uri = BRAIN_SERVER_URI, .network_timeout_ms = 30000, .buffer_size = 4096,
        .disable_auto_reconnect = false, .reconnect_timeout_ms = 1000, .keep_alive_enable = true,
        .ping_interval_sec = 10, .pingpong_timeout_sec = 10,
    };
    ws_client = esp_websocket_client_init(&ws_cfg);
    esp_websocket_register_events(ws_client, WEBSOCKET_EVENT_ANY, websocket_event_handler, (void *)ws_client);
}

void app_main(void)
{
    bsp_i2c_init(); bsp_display_start(); bsp_display_backlight_on();
    sleep_timer_handle = xTimerCreate("SleepTimer", pdMS_TO_TICKS(15000), pdFALSE, (void*)0, sleep_timer_callback);
    ui_init_aura(); 

    // 🔴 32KB BUFFER (Safe limit)
    audio_stream_buffer = xStreamBufferCreate(32 * 1024, 1);
    
    mic_handle = bsp_audio_codec_microphone_init(); 
    esp_codec_dev_sample_info_t fs = { .bits_per_sample = 16, .channel = 2, .sample_rate = 16000 };
    esp_codec_dev_close(mic_handle); esp_codec_dev_open(mic_handle, &fs);
    esp_codec_dev_set_in_gain(mic_handle, 40.0);

    spk_handle = bsp_audio_codec_speaker_init();
    
    // 🔴 16000Hz Output
    esp_codec_dev_sample_info_t spk_fs = { 
        .bits_per_sample = 16, 
        .channel = 1, 
        .sample_rate = 16000 
    };
    
    esp_codec_dev_close(spk_handle); esp_codec_dev_open(spk_handle, &spk_fs);
    esp_codec_dev_set_out_vol(spk_handle, 70.0);

    setup_network();
    xTaskCreatePinnedToCore(feed_task, "feed_task", 4 * 1024, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(play_task, "play_task", 6 * 1024, NULL, 5, NULL, 1);
}