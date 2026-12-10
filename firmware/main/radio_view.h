#pragma once
#include "lvgl.h"
#include "radio_meter.h"

typedef struct {
    uint16_t position; // 88–108 MHz 刻度归一化为 0–1000；无频率时按频道位置显示。
    uint8_t levels[RADIO_LEVEL_BANDS];
    bool playing;
} radio_view_t;

// 快照由调用方持有，在 LVGL 锁内更新；只创建一个绘制对象，避免每根动态条占用控件。
void radio_view_bind(lv_obj_t *viewport, const radio_view_t *snapshot);
// 仅刷新变动的针位和音量条，避免每帧重画静态频率与刻度。
void radio_view_invalidate(lv_obj_t *viewport, const radio_view_t *before, const radio_view_t *after);
