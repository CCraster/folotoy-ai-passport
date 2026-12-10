#pragma once
#include "esp_err.h"
#include "radio_catalog.h"

#define RADIO_FAVORITES_MAX 10
#define RADIO_FAVORITE_NONE UINT8_MAX // 上次来源为城市目录。
#define RADIO_FAVORITES_FULL 0x7f01

typedef struct {
    radio_station_t station;
    char location[48];
    uint8_t city, slot;
} radio_favorite_t;

esp_err_t radio_favorites_init(void);
// 对外列表按收藏先后排列；slot 为稳定存储槽，删除其他条目后仍保持原值。
unsigned radio_favorites_count(void);
int radio_favorites_index(uint8_t slot);
uint8_t radio_favorites_last(void);
esp_err_t radio_favorites_remember(uint8_t slot);
esp_err_t radio_favorites_get(unsigned index, radio_favorite_t *out);
esp_err_t radio_favorites_get_slot(uint8_t slot, radio_favorite_t *out);
// 去重采用播放器已规范化的完整播放地址，而非不稳定的目录序号或台名。
esp_err_t radio_favorites_find(const char *url, uint8_t *slot);
esp_err_t radio_favorites_add(const radio_favorite_t *item, uint8_t *slot);
esp_err_t radio_favorites_remove(uint8_t slot);
