#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "radio_meter.h"
#include "radio_favorites.h"

typedef enum { RADIO_PAUSED, RADIO_WAIT_WIFI, RADIO_SEARCHING, RADIO_BUFFERING, RADIO_PLAYING, RADIO_RETRY, RADIO_ERROR } radio_phase_t;
typedef struct {
    uint32_t revision;
    radio_phase_t phase;
    uint8_t city, selected, count, volume, screen_seconds;
    uint16_t frequency; // 0 表示目录名称没有提供可信的 FM 频率，单位 0.1 MHz。
    uint32_t timer_seconds, remaining_seconds;
    uint8_t levels[RADIO_LEVEL_BANDS];
    bool enabled, wanted, busy;
    // favorites_mode 下 selected/count 属于收藏列表；city 继续保留城市目录选择。
    // 取消当前收藏仍保留音频，favorite=false 时 selected 仅作为下一次换台的位置。
    bool favorites_mode, favorite, can_favorite;
    uint8_t favorite_count;
    char location[48], name[128];
} radio_status_t;

#define RADIO_CITY_COUNT 8
const char *radio_city_name(unsigned city, bool english);
const char *radio_location_name(const char *name, bool english);
esp_err_t radio_init(void);
uint8_t radio_volume(void);
esp_err_t radio_set_volume(unsigned volume);
// 机身连续调节先改变运行音量，持久化由界面在操作间隙或离页时合并提交。
void radio_apply_volume(uint8_t volume);
esp_err_t radio_set_screen_timeout(unsigned seconds);
// 0 取消；最长 90 分钟，界面提供 15/30/60/90 分钟。
esp_err_t radio_set_timer(unsigned seconds);
void radio_poll(void);
void radio_snapshot(radio_status_t *status);
void radio_enable(bool enabled);
void radio_toggle(void);
void radio_select(int direction);
esp_err_t radio_choose_city(unsigned city);
esp_err_t radio_toggle_favorite(void);
esp_err_t radio_play_favorite(unsigned index);
esp_err_t radio_favorite_info(unsigned index, radio_favorite_t *out);
// 音频总线继续只由 music 工作任务操作；网络/目录缓存随离开电台释放。
bool radio_audio_wanted(void);
bool radio_audio_playing(void);
void radio_audio_run(bool (*interrupted)(void));
void radio_audio_idle(void);
// OTA 开始前释放流与解码器，给接收缓冲留出空间。
esp_err_t radio_prepare_update(void);
