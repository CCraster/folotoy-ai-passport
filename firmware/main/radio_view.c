#include "radio_view.h"
#include <string.h>

static void rect(lv_layer_t *layer, const lv_area_t *origin, int x, int y, int width, int height, uint32_t rgb)
{
    lv_area_t area = {origin->x1 + x, origin->y1 + y, origin->x1 + x + width - 1, origin->y1 + y + height - 1};
    lv_draw_fill_dsc_t fill;
    lv_draw_fill_dsc_init(&fill); fill.color = lv_color_hex(rgb);
    lv_draw_fill(layer, &fill, &area);
}

static void draw(lv_event_t *event)
{
    const radio_view_t *state = lv_event_get_user_data(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area; lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    const lv_area_t *clip = &layer->_clip_area;
    if (clip->y2 >= area.y1 + 34 && clip->y1 <= area.y1 + 70) {
        // 刻度与指针参考 leo-radio，采用本项目配色；刻度不表示设备在接收 FM 射频。
        static const char *const marks[] = {"88", "92", "96", "100", "104", "108"};
        for (unsigned i = 0; i <= 20; ++i) {
            int x = 12 + i * 184 / 20, height = i % 4 == 0 ? 10 : i % 2 == 0 ? 6 : 3;
            rect(layer, &area, x, 39, 1, height, i % 4 == 0 ? 0xa6aab5 : 0x666c77);
            if (i % 4 == 0) {
                lv_draw_label_dsc_t text; lv_draw_label_dsc_init(&text);
                text.font = &lv_font_montserrat_14; text.color = lv_color_hex(0xa6aab5);
                text.text = marks[i / 4]; text.align = LV_TEXT_ALIGN_CENTER;
                lv_area_t box = {area.x1 + x - 14, area.y1 + 52, area.x1 + x + 14, area.y1 + 69};
                lv_draw_label(layer, &text, &box);
            }
        }
        int needle = 12 + state->position * 184 / 1000;
        rect(layer, &area, needle - 1, 34, 3, 37, 0x32f08c);
    }
    if (clip->y2 < area.y1 + 72 || clip->y1 > area.y1 + 91) return;
    for (unsigned i = 0; i < sizeof state->levels; ++i) {
        unsigned height = state->playing ? 2 + state->levels[i] * 18 / 100 : 2;
        if (!state->playing) rect(layer, &area, 15 + i * 10, 90, 7, 2, 0x353a43);
        else {
            unsigned low = height < 8 ? height : 8;
            rect(layer, &area, 15 + i * 10, 92 - low, 7, low, 0x32f08c);
            if (height > 8) {
                unsigned middle = height - 8 < 6 ? height - 8 : 6;
                rect(layer, &area, 15 + i * 10, 84 - middle, 7, middle, 0xf4cf65);
            }
            if (height > 14) rect(layer, &area, 15 + i * 10, 92 - height, 7, height - 14, 0xff8973);
        }
    }
}

void radio_view_bind(lv_obj_t *viewport, const radio_view_t *snapshot)
{
    lv_obj_add_event_cb(viewport, draw, LV_EVENT_DRAW_MAIN, (void *)snapshot);
}

void radio_view_invalidate(lv_obj_t *viewport, const radio_view_t *before, const radio_view_t *after)
{
    lv_area_t origin; lv_obj_get_coords(viewport, &origin);
    if (before->position != after->position) {
        int old_x = origin.x1 + 12 + before->position * 184 / 1000;
        int new_x = origin.x1 + 12 + after->position * 184 / 1000;
        lv_area_t needle = {LV_MIN(old_x, new_x) - 1, origin.y1 + 34,
                            LV_MAX(old_x, new_x) + 1, origin.y1 + 70};
        lv_obj_invalidate_area(viewport, &needle);
    }
    if (before->playing != after->playing || memcmp(before->levels, after->levels, sizeof before->levels)) {
        lv_area_t bars = {origin.x1 + 15, origin.y1 + 72, origin.x1 + 192, origin.y1 + 91};
        lv_obj_invalidate_area(viewport, &bars);
    }
}
