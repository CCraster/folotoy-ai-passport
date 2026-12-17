#include "passport.h"

#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "music.h"
#include "meow_view.h"
#include "network.h"
#include "power.h"
#include "pixel_city.h"
#include "photo_jpeg.h"
#include "firmware_update.h"
#include "radio.h"
#include "radio_view.h"
#include "bsp_battery.h"
#include "bsp_button.h"
#include "bsp_display.h"
#include "bsp_pins.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "passport_release.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "src/misc/lv_text_private.h"

LV_FONT_DECLARE(passport_font)
LV_FONT_DECLARE(passport_heading)
LV_FONT_DECLARE(passport_caption)
LV_FONT_DECLARE(passport_hardware)
LV_FONT_DECLARE(passport_quota)
LV_FONT_DECLARE(passport_numeric_40)
LV_FONT_DECLARE(passport_game)
LV_FONT_DECLARE(passport_radio)

static const uint8_t display_pages[] = {BADGE, PHOTO, QUOTA, CITY, GAME};
enum { WEB_SETUP, PAIR, BRIGHTNESS, VOLUME, BOOT_MUSIC, SLEEP, POWER_MODE, FORGET_MAC, RESET, WIFI_POWER, BLE_POWER, MUSIC_ENABLED_SETTING, MUSIC_SELECTION_SETTING, DEEP_SLEEP_SETTING, ABOUT, TASK_CHIME, TASK_CHIME_ENABLE, TASK_CHIME_VOLUME, LANGUAGE, RADIO_LEVEL };
enum { MUSIC_ENABLE, MUSIC_MELODY, MUSIC_PREVIEW, MUSIC_MENU_COUNT };
enum { CHIME_ENABLE, CHIME_FOLLOW, CHIME_LEVEL, CHIME_PREVIEW, CHIME_MENU_COUNT };
enum { SOUND_NONE, SOUND_BOOT, SOUND_CHIME };
static const uint16_t sleep_options[] = {30, 60, 180, 300, 0};
static const uint16_t deep_sleep_options[] = {300, 900, 1800};
static QueueHandle_t buttons;
static lv_obj_t *root, *header, *clock_label, *date_label, *weekday_label, *wifi_icon, *bluetooth_icon;
static lv_obj_t *battery_label, *battery_icon;
static lv_obj_t *body;
static pixel_city_t city;
static lv_obj_t *city_title;
static int64_t city_title_until;
static int64_t photo_counter_until;
static lv_obj_t *photo_counter, *completion_toast;
static uint8_t completion_toast_source;
static int64_t next_city_frame;
enum { CITY_FRAME_US = 40000 };
static struct {
    int64_t render_at;
    unsigned samples, total_us, peak_us;
    bool skip_first;
} city_render;
static lv_obj_t *image_view;
static lv_image_dsc_t image, identity_text;
static bool image_detached;
static uint8_t displayed_badge, displayed_photo;
// selection 只在可操作项之间循环；返回统一由长按确认键触发。
static uint8_t settings_group, selection;
static int settings_scroll_y;
static const uint8_t settings_items[][5] = {
    {WEB_SETUP, WIFI_POWER, PAIR},
    {SLEEP, BRIGHTNESS, VOLUME, BOOT_MUSIC, TASK_CHIME},
    {LANGUAGE, POWER_MODE, RESET},
};
enum { SETTINGS_HOME_COUNT = 5 };
static const uint8_t settings_counts[] = {3, 5, 3};
// 草稿只在确认保存时提交；进入或长按退出不会更改设备配置。
static int editing = -1, edit_draft, edit_saved;
static bool bluetooth_visible, power_visible, about_visible;
static uint8_t bluetooth_menu, power_menu;
static bool web_visible;
static bool web_join_qr;
static bool pairing_visible;
static uint8_t sound_panel;
static bool storage_visible;
static uint8_t music_menu;
static uint8_t maintenance_action;
static bool confirm_selected;
static passport_preferences_t preferences;
static portMUX_TYPE input_lock = portMUX_INITIALIZER_UNLOCKED;
static bool ignore_wake_key;
static int64_t ignore_keys_until;
static int64_t config_deadline;
static int64_t last_input;
static bool dark;
static int battery = -1;
static bool dirty;
enum { RADIO_COVER, RADIO_PLAYER, RADIO_MENU, RADIO_CITIES, RADIO_VOLUME, RADIO_SCREEN, RADIO_TIMER, RADIO_FAVORITES };
enum { RADIO_MENU_FAVORITES, RADIO_MENU_TOGGLE, RADIO_MENU_CITY, RADIO_MENU_VOLUME,
       RADIO_MENU_SCREEN, RADIO_MENU_TIMER, RADIO_MENU_EXIT, RADIO_MENU_COUNT };
enum { KEY_BACK = 3, KEY_RADIO_FAVORITE, KEY_RADIO_MENU, RADIO_FRAME_US = 40000 };
static const uint8_t radio_screen_options[] = {30, 60, 0};
static const uint8_t radio_timer_options[] = {0, 15, 30, 60, 90};
static uint8_t radio_screen, radio_menu, radio_city_draft, radio_favorite_row;
static radio_status_t radio_display;
static uint8_t radio_option_draft;
static lv_obj_t *radio_visual, *radio_countdown, *radio_hint, *radio_star;
static radio_view_t radio_paint;
static uint32_t radio_last_seconds;
static int64_t next_radio_frame, radio_notice_until;
static lv_obj_t *radio_place_label, *radio_count_label, *radio_frequency_label, *radio_units_label;
static lv_obj_t *radio_station_label, *radio_status_label, *radio_play_label, *radio_volume_label, *radio_action_label;
static uint32_t radio_text_revision;
static uint16_t radio_needle_from, radio_needle_target = UINT16_MAX;
static int64_t radio_needle_started;
static lv_obj_t *editor_value, *editor_progress, *editor_saved_label, *editor_icon, *editor_hint;
static bool edit_pending;
static int64_t edit_save_deadline;
static int radio_menu_scroll_y, radio_city_scroll_y, radio_option_scroll_y, radio_favorite_scroll_y, edit_scroll_y;
enum { GAME_COVER, GAME_PLAY, GAME_PAUSED, GAME_RESULT, GAME_MIC_ERROR };
enum { GAME_FRAME_US = 33333 };
// 沿用游戏页的存储页号作为「更多」入口，子页面状态只在本次开机内保留。
enum { MORE_COVER, MORE_LIST, MORE_GAME };
static uint8_t more_screen, more_selection;
static uint8_t game_screen;
static uint32_t game_best;
static meow_game_t game, game_paint;
static bool game_ready, game_voiced, game_tutorial_done;
static int64_t last_game_frame, fish_hint_until, delivery_hint_until;
static lv_obj_t *game_view, *game_hint, *game_score, *game_totals;
static const char *notice;

enum {
    BG = 0x0a0b0d, SURFACE = 0x191c21, SELECTED = 0x23382d,
    TEXT = 0xf5f9fe, MUTED = 0xa6aab5, INACTIVE = 0x666c77,
    ACCENT = 0x32f08c, TRACK = 0x353a43, LOW = 0xffb778,
    INK = 0x0a0b0d, DANGER = 0xff6b73,
};

static lv_color_t color(uint32_t hex) { return lv_color_hex(hex); }

static lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y,
                      const lv_font_t *font, uint32_t rgb)
{
    lv_obj_t *item = lv_label_create(parent);
    lv_obj_set_style_text_font(item, font, 0);
    lv_obj_set_style_text_color(item, color(rgb), 0);
    lv_obj_set_pos(item, x, y);
    lv_label_set_text(item, text);
    return item;
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t rgb)
{
    lv_obj_t *item = lv_obj_create(parent);
    lv_obj_remove_style_all(item);
    lv_obj_remove_flag(item, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(item, x, y);
    lv_obj_set_size(item, w, h);
    lv_obj_set_style_bg_color(item, color(rgb), 0);
    lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);
    return item;
}

static lv_obj_t *rounded_box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t rgb, int radius)
{
    lv_obj_t *item = box(parent, x, y, w, h, rgb);
    lv_obj_set_style_radius(item, radius, 0);
    return item;
}

static lv_obj_t *centered(lv_obj_t *parent, const char *text, int y, const lv_font_t *font, uint32_t rgb)
{
    lv_obj_t *item = label(parent, text, 0, y, font, rgb);
    lv_obj_set_width(item, WIDTH);
    lv_obj_set_style_text_align(item, LV_TEXT_ALIGN_CENTER, 0);
    return item;
}

static void toggle_control(lv_obj_t *parent, int x, int y, bool enabled)
{
    rounded_box(parent, x, y, 36, 20, enabled ? ACCENT : TRACK, 10);
    rounded_box(parent, x + (enabled ? 18 : 3), y + 3, 14, 14, enabled ? INK : TEXT, 7);
}

static lv_obj_t *focus_card(lv_obj_t *parent, int y, int height, bool selected)
{
    lv_obj_t *card = rounded_box(parent, 16, y, 208, height, selected ? SELECTED : SURFACE, 12);
    if (selected) {
        lv_obj_set_style_border_color(card, color(ACCENT), 0);
        lv_obj_set_style_border_width(card, 1, 0);
    }
    return card;
}

enum { SETTINGS_LIST_TOP = 41, SETTINGS_ROW_HEIGHT = 43, SETTINGS_ROW_STEP = 49,
       SETTINGS_LIST_HEIGHT = 4 * SETTINGS_ROW_STEP + SETTINGS_ROW_HEIGHT / 2 };

// 设置列表共用四行半视窗，项目增加时滚动，保持字号、行高与焦点样式。
static lv_obj_t *settings_list(unsigned count, unsigned selected, int *scroll_y)
{
    int content_height = (count - 1) * SETTINGS_ROW_STEP + SETTINGS_ROW_HEIGHT;
    int maximum = content_height > SETTINGS_LIST_HEIGHT ? content_height - SETTINGS_LIST_HEIGHT : 0;
    if (*scroll_y > maximum) *scroll_y = maximum;
    int focused = selected * SETTINGS_ROW_STEP;
    if (focused < *scroll_y) *scroll_y = focused;
    else if (focused + SETTINGS_ROW_HEIGHT > *scroll_y + SETTINGS_LIST_HEIGHT)
        *scroll_y = focused + SETTINGS_ROW_HEIGHT - SETTINGS_LIST_HEIGHT;
    lv_obj_t *list = box(body, 0, SETTINGS_LIST_TOP, 228, SETTINGS_LIST_HEIGHT, BG);
    if (maximum) {
        rounded_box(body, 230, SETTINGS_LIST_TOP, 2, SETTINGS_LIST_HEIGHT, TRACK, 1);
        rounded_box(body, 230, SETTINGS_LIST_TOP + SETTINGS_LIST_HEIGHT * *scroll_y / content_height,
            2, SETTINGS_LIST_HEIGHT * SETTINGS_LIST_HEIGHT / content_height, MUTED, 1);
    }
    return list;
}

static bool live_editor(int setting)
{
    return setting == BRIGHTNESS || setting == VOLUME || setting == RADIO_LEVEL || setting == TASK_CHIME_VOLUME;
}

static void draw_sun(lv_event_t *event)
{
    lv_obj_t *obj = lv_event_get_target_obj(event);
    lv_area_t area; lv_obj_get_coords(obj, &area);
    int size = lv_area_get_width(&area), half = (size - 1) / 2;
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_draw_arc_dsc_t arc; lv_draw_arc_dsc_init(&arc);
    arc.center = (lv_point_t){area.x1 + half, area.y1 + half};
    arc.radius = size * 3 / 14; arc.width = 2;
    arc.start_angle = 0; arc.end_angle = 360;
    arc.color = lv_obj_get_style_text_color(obj, 0);
    lv_draw_arc(layer, &arc);
    static const int8_t rays[8][4] = {{0,-5,0,-7},{4,-4,6,-6},{5,0,7,0},{4,4,6,6},
                                     {0,5,0,7},{-4,4,-6,6},{-5,0,-7,0},{-4,-4,-6,-6}};
    lv_draw_line_dsc_t line; lv_draw_line_dsc_init(&line);
    line.color = arc.color; line.width = arc.width; line.round_start = line.round_end = 1;
    for (size_t i = 0; i < 8; ++i) {
        line.p1 = (lv_point_precise_t){arc.center.x + rays[i][0] * half / 7, arc.center.y + rays[i][1] * half / 7};
        line.p2 = (lv_point_precise_t){arc.center.x + rays[i][2] * half / 7, arc.center.y + rays[i][3] * half / 7};
        lv_draw_line(layer, &line);
    }
}

static void sun_icon(lv_obj_t *parent, int x, int y, int size, uint32_t ink)
{
    lv_obj_t *icon = lv_obj_create(parent);
    lv_obj_remove_style_all(icon);
    lv_obj_remove_flag(icon, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(icon, x, y); lv_obj_set_size(icon, size, size);
    lv_obj_set_style_text_color(icon, color(ink), 0);
    lv_obj_add_event_cb(icon, draw_sun, LV_EVENT_DRAW_MAIN, NULL);
}

static void back_hint(void)
{
    lv_obj_t *hint = centered(body, editing >= 0 && notice ? notice : live_editor(editing) ? ui_text("自动保存 · 长按返回", "Auto-save · Hold to return") : editing >= 0 ? ui_text("确认保存 · 长按取消", "OK to save · Hold to cancel") : web_visible ? ui_text("上下切换 · 长按确认返回", "Up/Down · Hold OK to go back") : ui_text("长按确认返回", "Hold OK to go back"),
                             261, &passport_caption, editing >= 0 && notice ? LOW : MUTED);
    if (live_editor(editing)) editor_hint = hint;
}

static void set_label(lv_obj_t *item, const char *text)
{
    if (strcmp(lv_label_get_text(item), text)) lv_label_set_text(item, text);
}

static void poll_battery(int64_t now)
{
    static int64_t next_read;
    static bool reported;
    static esp_err_t previous_error;
    if (now < next_read) return;

    esp_err_t err = bsp_battery_wake();
    int mv = -1, soc = -1;
    if (err == ESP_OK) {
        mv = bsp_battery_mv();
        soc = bsp_battery_soc();
    }
    int reading = mv >= 2500 ? soc : -1;
    if (reading < 0 && (!reported || battery >= 0 || err != previous_error)) {
        ESP_LOGW("passport", "Battery reading not ready: wake=%s voltage=%d mV SOC=%d",
                 esp_err_to_name(err), mv, soc);
    } else if (reading >= 0 && battery < 0) {
        ESP_LOGI("passport", "Battery reading ready: voltage=%d mV SOC=%d%%", mv, soc);
    }
    reported = true;
    previous_error = err;
    battery = reading;
    next_read = now + (reading < 0 ? 3000000 : 15000000);
}

static const char *weekday_name(int day)
{
    static const char *const names[][7] = {
        {"周日", "周一", "周二", "周三", "周四", "周五", "周六"},
        {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"},
    };
    return names[passport_language()][day];
}

static void update_header(const web_status_t *web, time_t now)
{
    char time_text[16] = "--:--", date_text[8] = "--/--", power[12] = "--%";
    struct tm clock = local_clock(now);
    if (now >= 1700000000) {
        snprintf(time_text, sizeof time_text, "%02d:%02d", clock.tm_hour, clock.tm_min);
        strftime(date_text, sizeof date_text, "%m/%d", &clock);
    }
    if (battery >= 0) snprintf(power, sizeof power, "%d%%", battery);
    set_label(clock_label, time_text);
    set_label(date_label, date_text);
    set_label(weekday_label, now >= 1700000000 ? weekday_name(clock.tm_wday) : "--");
    static uint32_t wifi_color, bt_color;
    uint32_t network = web->hotspot ? 0xffd795 : web->wifi_connected ? ACCENT : INACTIVE;
    uint32_t bluetooth = quota_connected() ? ACCENT : INACTIVE;
    lv_opa_t bt_opacity = quota_ble_enabled() ? LV_OPA_COVER : LV_OPA_30;
    if (lv_obj_get_style_text_opa(bluetooth_icon, 0) != bt_opacity)
        lv_obj_set_style_text_opa(bluetooth_icon, bt_opacity, 0);
    if (network != wifi_color) {
        wifi_color = network;
        lv_obj_set_style_text_color(wifi_icon, color(network), 0);
    }
    if (bluetooth != bt_color) {
        bt_color = bluetooth;
        lv_obj_set_style_text_color(bluetooth_icon, color(bluetooth), 0);
    }
    if (strcmp(lv_label_get_text(battery_label), power)) {
        static const char *levels[] = {LV_SYMBOL_BATTERY_EMPTY, LV_SYMBOL_BATTERY_1, LV_SYMBOL_BATTERY_2,
                                      LV_SYMBOL_BATTERY_3, LV_SYMBOL_BATTERY_FULL};
        set_label(battery_label, power);
        // 电池图标固定，百分比和连接图标从右向左按文字宽度排列。
        lv_obj_update_layout(header);
        int battery_x = 212 - lv_obj_get_width(battery_label);
        int bluetooth_x = battery_x - lv_obj_get_width(bluetooth_icon) - 2;
        lv_obj_set_x(battery_label, battery_x);
        lv_obj_set_x(bluetooth_icon, bluetooth_x);
        lv_obj_set_x(wifi_icon, bluetooth_x - lv_obj_get_width(wifi_icon) - 2);
        set_label(battery_icon, levels[battery > 0 ? (battery * 4 + 99) / 100 : 0]);
        lv_obj_set_style_text_color(battery_icon, color(battery >= 0 && battery <= 15 ? LOW : TEXT), 0);
    }
}

static void render_image_data(const uint8_t *pixels, int width, int height, size_t size, lv_color_format_t format)
{
    lv_image_cache_drop(&image);
    image = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = format,
                   .w = width, .h = height, .stride = width * 2},
        .data_size = size, .data = pixels,
    };
    image_view = box(body, 0, 0, width, height, BG);
    lv_obj_t *bitmap = lv_image_create(image_view);
    lv_image_set_src(bitmap, &image);
}

// 已保存的身份页包含浏览器栅格化文字。按真实字形上缘截取右栏，
// 让旧数据也能顶对齐；直接引用原 RGB565 行，不缩放、不分配整帧缓冲。
static void align_identity_text(const uint8_t *pixels)
{
    const uint16_t background = ((BG >> 19) << 11) | (((BG >> 10) & 63) << 5) | ((BG >> 3) & 31);
    int top = 16;
    for (; top < 192; ++top) {
        bool ink = false;
        for (int x = 142; x < 224; ++x) {
            size_t offset = (top * WIDTH + x) * 2;
            if ((uint16_t)(pixels[offset] | pixels[offset + 1] << 8) != background) { ink = true; break; }
        }
        if (ink) break;
    }
    if (top == 16 || top == 192) return;
    box(image_view, 142, 16, 82, 176, BG);
    lv_image_cache_drop(&identity_text);
    int height = 192 - top;
    identity_text = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                   .w = 82, .h = height, .stride = WIDTH * 2},
        .data_size = height * WIDTH * 2,
        .data = pixels + (top * WIDTH + 142) * 2,
    };
    lv_obj_t *text = lv_image_create(image_view);
    lv_image_set_src(text, &identity_text);
    lv_obj_set_pos(text, 142, 16);
}

bool detach_display_asset(const uint8_t *pixels)
{
    if (!bsp_lvgl_lock(200)) return false;
    // Two uploads can arrive before the UI observes the first commit.
    if (image_view && image.data == pixels) {
        lv_obj_delete(image_view);
        lv_image_cache_drop(&image);
        lv_image_cache_drop(&identity_text);
        image_view = NULL;
        image_detached = true;
    }
    bsp_lvgl_unlock();
    return true;
}

static void identity_icon(lv_obj_t *parent, int x, int y, uint32_t ink)
{
    lv_obj_t *frame = rounded_box(parent, x, y, 22, 18, BG, 3);
    lv_obj_set_style_bg_opa(frame, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(frame, 2, 0);
    lv_obj_set_style_border_color(frame, color(ink), 0);
    rounded_box(parent, x + 4, y + 4, 4, 4, ink, 2);
    rounded_box(parent, x + 3, y + 9, 7, 5, ink, 2);
    box(parent, x + 13, y + 5, 5, 2, ink);
    box(parent, x + 13, y + 10, 5, 2, ink);
}

static void person_placeholder(lv_obj_t *parent)
{
    lv_obj_t *head = rounded_box(parent, 55, 65, 34, 34, SURFACE, 17);
    lv_obj_set_style_border_width(head, 2, 0);
    lv_obj_set_style_border_color(head, color(ACCENT), 0);
    lv_obj_t *bust = box(parent, 43, 110, 58, 29, SURFACE);
    lv_obj_t *shoulders = rounded_box(bust, 0, 0, 58, 56, SURFACE, 20);
    lv_obj_set_style_border_width(shoulders, 2, 0);
    lv_obj_set_style_border_color(shoulders, color(ACCENT), 0);
    box(bust, 1, 27, 56, 2, ACCENT);
}

static void quota_icon(lv_obj_t *parent, int x, int y, uint32_t ink)
{
    lv_obj_t *arc = lv_arc_create(parent);
    lv_obj_remove_style_all(arc);
    lv_obj_set_pos(arc, x, y);
    lv_obj_set_size(arc, 22, 22);
    lv_arc_set_bg_angles(arc, 150, 390);
    lv_arc_set_angles(arc, 150, 150);
    lv_obj_set_style_arc_color(arc, color(ink), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(arc, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 2, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    static const lv_point_precise_t points[] = {{10, 11}, {15, 5}};
    lv_obj_t *needle = lv_line_create(parent);
    lv_line_set_points(needle, points, 2);
    lv_obj_set_pos(needle, x, y);
    lv_obj_set_style_line_color(needle, color(ink), 0);
    lv_obj_set_style_line_width(needle, 2, 0);
    lv_obj_set_style_line_rounded(needle, true, 0);
    rounded_box(parent, x + 8, y + 9, 5, 5, ink, 3);
}

static void animation_icon(lv_obj_t *parent, int x, int y, uint32_t ink)
{
    // 两栋沿街建筑、窗户和楼下经过的小车组成像素街角。
    const int buildings[][4] = {{1, 5, 10, 8}, {11, 1, 10, 12}};
    for (unsigned i = 0; i < sizeof buildings / sizeof *buildings; ++i) {
        const int *rect = buildings[i];
        lv_obj_t *facade = rounded_box(parent, x + rect[0], y + rect[1], rect[2], rect[3], BG, 1);
        lv_obj_set_style_bg_opa(facade, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(facade, 2, 0);
        lv_obj_set_style_border_color(facade, color(ink), 0);
    }
    box(parent, x, y + 5, 11, 1, ink);
    box(parent, x + 3, y + 8, 2, 2, ink);
    box(parent, x + 7, y + 8, 2, 5, ink);
    box(parent, x + 13, y + 3, 2, 2, ink);
    box(parent, x + 17, y + 3, 2, 2, ink);
    box(parent, x + 13, y + 7, 2, 2, ink);
    box(parent, x + 17, y + 7, 2, 2, ink);

    box(parent, x + 13, y + 14, 5, 1, ink);
    box(parent, x + 11, y + 15, 10, 2, ink);
    box(parent, x + 12, y + 17, 2, 1, ink);
    box(parent, x + 18, y + 17, 2, 1, ink);
    box(parent, x + 2, y + 16, 6, 1, ink);
}

static lv_obj_t *outline(lv_obj_t *parent, int x, int y, int width, int height, int radius, uint32_t ink)
{
    lv_obj_t *shape = rounded_box(parent, x, y, width, height, BG, radius);
    lv_obj_set_style_bg_opa(shape, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(shape, 2, 0);
    lv_obj_set_style_border_color(shape, color(ink), 0);
    return shape;
}

static void info_icon(lv_obj_t *parent, int x, int y, int size, uint32_t ink)
{
    outline(parent, x, y, size, size, size / 2, ink);
    rounded_box(parent, x + size / 2 - 1, y + size / 4, 3, 3, ink, 1);
    rounded_box(parent, x + size / 2 - 1, y + size / 2, 3, size / 3, ink, 1);
}

static void language_icon(lv_obj_t *parent, int x, int y, int size, uint32_t ink)
{
    outline(parent, x, y, size, size, size / 2, ink);
    outline(parent, x + size / 3, y, size / 3, size, size / 2, ink);
    box(parent, x + 1, y + size / 2 - 1, size - 2, 2, ink);
}

static void game_icon(lv_obj_t *parent, int x, int y, uint32_t ink, uint32_t face)
{
    rounded_box(parent, x, y, 22, 14, ink, 5);
    box(parent, x + 4, y + 6, 7, 2, face);
    box(parent, x + 6, y + 4, 2, 6, face);
    box(parent, x + 13, y + 7, 2, 2, face);
    box(parent, x + 16, y + 4, 2, 2, face);
}

static void page_icons(void)
{
    rounded_box(body, 16, 240, 208, 32, SURFACE, 12);
    for (unsigned i = 0; i < sizeof(display_pages) / sizeof(*display_pages); ++i) {
        int x = 20 + 32 * i;
        uint8_t page = display_pages[i];
        bool active = page == preferences.page || (page == GAME && preferences.page == RADIO);
        uint32_t ink = active ? INK : MUTED;
        if (active) rounded_box(body, x, 243, 26, 26, ACCENT, 8);
        if (page == BADGE) identity_icon(body, x + 2, 247, ink);
        else if (page == QUOTA) quota_icon(body, x + 2, 246, ink);
        else if (page == PHOTO) label(body, LV_SYMBOL_IMAGE, x + 3, 246, &lv_font_montserrat_20, ink);
        else if (page == CITY) animation_icon(body, x + 2, 247, ink);
        else if (page == RADIO) label(body, LV_SYMBOL_AUDIO, x + 4, 246, &lv_font_montserrat_20, ink);
        else for (unsigned tile = 0; tile < 4; ++tile)
            outline(body, x + 4 + (tile % 2) * 10, 248 + (tile / 2) * 10, 7, 7, 2, ink);
    }
    box(body, 185, 249, 1, 14, TRACK);
    label(body, LV_SYMBOL_SETTINGS, 194, 246, &lv_font_montserrat_20, MUTED);
}

static void empty_state(void)
{
    rounded_box(body, 16, 16, AVATAR_WIDTH, AVATAR_HEIGHT, SURFACE, 10);
    person_placeholder(body);
    lv_obj_t *heading = label(body, ui_text("身份卡", "ID Card"), 142, 16, &passport_heading, TEXT);
    lv_obj_set_width(heading, 82);
    lv_obj_t *hint = label(body, ui_text("添加资料", "Set up ID card"), 142, 54, &passport_caption, ACCENT);
    lv_obj_set_width(hint, 82);
}

// 距离最近到期时间：3 天外正常，1–3 天提醒，24 小时内（含已到期）警示。
static uint32_t expiry_color(uint32_t expires_at, time_t now)
{
    if (!expires_at) return MUTED;
    int64_t remaining = (int64_t)expires_at - now;
    return remaining <= 86400 ? DANGER : remaining <= 3 * 86400 ? LOW : TEXT;
}

static void format_quota_duration(lv_obj_t *duration, uint16_t minutes)
{
    if (minutes % 1440 == 0) lv_label_set_text_fmt(duration, ui_text("%u 天", "%u d"), minutes / 1440);
    else if (minutes % 60 == 0) lv_label_set_text_fmt(duration, ui_text("%u 小时", "%u hr"), minutes / 60);
    else lv_label_set_text_fmt(duration, ui_text("%u 分钟", "%u min"), minutes);
}

static bool quota_window_expired(uint32_t reset_at, time_t now)
{
    return now >= 1700000000 && reset_at && now >= reset_at;
}

static void format_quota_reset(lv_obj_t *text, uint32_t reset_at, time_t now)
{
    if (quota_window_expired(reset_at, now)) {
        lv_label_set_text(text, ui_text("等待刷新", "Awaiting refresh"));
        return;
    }
    struct tm reset = local_clock(reset_at);
    lv_label_set_text_fmt(text, ui_text("%02d/%02d(%s) %02d:%02d 重置", "Resets %02d/%02d(%s) %02d:%02d"), reset.tm_mon + 1,
                         reset.tm_mday, weekday_name(reset.tm_wday), reset.tm_hour, reset.tm_min);
}

static bool quota_fresh(uint32_t updated_at, time_t now, sync_status_t status)
{
    return quota_connected() && !status.quota_failed && updated_at &&
        now >= updated_at && now - updated_at < 180;
}

static bool agy_quota_fresh(const agy_quota_snapshot_t *agy, time_t now)
{
    return quota_connected() && !agy->quota_failed && agy->updated_at &&
        now >= agy->updated_at && now - agy->updated_at < 180;
}

static const char *quota_sync_hint(sync_status_t status)
{
    if (!quota_ble_enabled()) return ui_text("蓝牙已关闭", "Bluetooth off");
    if (!quota_connected()) return ui_text("未连接", "Disconnected");
    return status.quota_failed ? ui_text("同步失败", "Sync failed") : ui_text("等待同步", "Waiting for sync");
}

static const char *agy_sync_hint(const agy_quota_snapshot_t *agy)
{
    if (!quota_ble_enabled()) return ui_text("蓝牙已关闭", "Bluetooth off");
    if (!quota_connected()) return ui_text("未连接", "Disconnected");
    return agy->quota_failed ? ui_text("同步失败", "Sync failed") : ui_text("等待同步", "Waiting for sync");
}

static void render_quota_sync_line(uint32_t updated_at, time_t now, bool fresh, const char *hint)
{
    if (!updated_at) return;
    struct tm updated = local_clock(updated_at);
    label(body, fresh ? LV_SYMBOL_OK : LV_SYMBOL_LOOP, 18, 222, &lv_font_montserrat_14, fresh ? ACCENT : LOW);
    lv_obj_t *sync = label(body, "", 40, 220, &passport_caption, MUTED);
    lv_label_set_text_fmt(sync, "%s · %02d:%02d", fresh ? ui_text("更新于", "Updated") : hint,
                         updated.tm_hour, updated.tm_min);
}

static uint32_t quota_window_ink(quota_window_t window, bool fresh, time_t now)
{
    if (!fresh || quota_window_expired(window.reset_at, now)) return MUTED;
    if (window.remaining <= 10) return DANGER;
    return window.remaining <= 20 ? LOW : ACCENT;
}

static void format_compact_duration(char *buf, size_t size, uint16_t minutes)
{
    if (minutes % 1440 == 0) snprintf(buf, size, "%ud", (unsigned)(minutes / 1440));
    else if (minutes % 60 == 0) snprintf(buf, size, "%uh", (unsigned)(minutes / 60));
    else snprintf(buf, size, "%um", (unsigned)minutes);
}

static void format_compact_window(lv_obj_t *item, quota_window_t window, time_t now)
{
    char dur[12];
    format_compact_duration(dur, sizeof dur, window.minutes);
    if (!window.reset_at) {
        lv_label_set_text(item, dur);
        return;
    }
    if (quota_window_expired(window.reset_at, now)) {
        lv_label_set_text_fmt(item, "%s · %s", dur, ui_text("待刷新", "Refresh"));
        return;
    }
    struct tm reset = local_clock(window.reset_at);
    if (window.minutes >= 1440) {
        // 省略中间点符号，在 208 px 卡片宽度下同时容纳周期、月日、星期、时分与 100% 右侧余量。
        lv_label_set_text_fmt(item, "%s %02d/%02d(%s) %02d:%02d", dur, reset.tm_mon + 1,
                              reset.tm_mday, weekday_name(reset.tm_wday), reset.tm_hour, reset.tm_min);
    } else {
        lv_label_set_text_fmt(item, "%s · %02d:%02d", dur, reset.tm_hour, reset.tm_min);
    }
}

static void format_focus_compact_reset(lv_obj_t *item, quota_window_t window, bool single_window, time_t now)
{
    char dur[12];
    format_compact_duration(dur, sizeof dur, window.minutes);
    if (!window.reset_at) {
        lv_label_set_text(item, single_window ? ui_text("待同步", "Pending") : dur);
        return;
    }
    if (quota_window_expired(window.reset_at, now)) {
        lv_label_set_text_fmt(item, single_window ? "%s" : "%s · %s",
                              single_window ? ui_text("等待刷新", "Refresh") : dur,
                              ui_text("待刷新", "Refresh"));
        return;
    }
    struct tm reset = local_clock(window.reset_at);
    if (single_window && window.minutes >= 1440) {
        // 单窗口大卡上方已展示周期（如 7 天），底行直接显示含星期与具体时分的重置时间，留出右侧任务角标空间。
        lv_label_set_text_fmt(item, "%02d/%02d(%s) %02d:%02d", reset.tm_mon + 1,
                              reset.tm_mday, weekday_name(reset.tm_wday), reset.tm_hour, reset.tm_min);
    } else if (window.minutes >= 1440) {
        lv_label_set_text_fmt(item, "%s · %02d/%02d %02d:%02d", dur, reset.tm_mon + 1,
                              reset.tm_mday, reset.tm_hour, reset.tm_min);
    } else {
        lv_label_set_text_fmt(item, "%s · %02d:%02d", dur, reset.tm_hour, reset.tm_min);
    }
}

static void render_compact_window_row(lv_obj_t *card, int y, quota_window_t window, bool fresh, time_t now)
{
    const uint32_t ink = quota_window_ink(window, fresh, now);
    lv_obj_t *left = label(card, "", 12, y, &passport_caption, MUTED);
    format_compact_window(left, window, now);
    lv_obj_t *pct = label(card, "", 148, y, &passport_caption, ink);
    lv_label_set_text_fmt(pct, "%u%%", (unsigned)window.remaining);
    lv_obj_set_width(pct, 48);
    lv_obj_set_style_text_align(pct, LV_TEXT_ALIGN_RIGHT, 0);
    rounded_box(card, 12, y + 18, 184, 4, TRACK, 2);
    if (window.remaining)
        rounded_box(card, 12, y + 18, (window.remaining * 184 + 99) / 100, 4, ink, 2);
}

static void render_combined_card_body(lv_obj_t *card, const quota_window_t windows[2],
                                      bool fresh, const char *empty_hint, time_t now)
{
    size_t count = (windows[0].minutes > 0) + (windows[1].minutes > 0);
    if (!count) {
        lv_obj_t *hint = label(card, empty_hint, 12, 42, &passport_caption, MUTED);
        lv_obj_set_width(hint, 184);
        lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
        return;
    }
    if (count == 1) {
        quota_window_t w = windows[0].minutes ? windows[0] : windows[1];
        const uint32_t ink = quota_window_ink(w, fresh, now);
        lv_obj_t *dur = label(card, "", 12, 33, &passport_caption, MUTED);
        format_quota_duration(dur, w.minutes);
        lv_obj_t *pct = label(card, "", 116, 27, &lv_font_montserrat_20, ink);
        lv_label_set_text_fmt(pct, "%u%%", (unsigned)w.remaining);
        lv_obj_set_width(pct, 80);
        lv_obj_set_style_text_align(pct, LV_TEXT_ALIGN_RIGHT, 0);
        rounded_box(card, 12, 52, 184, 4, TRACK, 2);
        if (w.remaining)
            rounded_box(card, 12, 52, (w.remaining * 184 + 99) / 100, 4, ink, 2);
        lv_obj_t *reset = label(card, ui_text("重置时间待同步", "Reset time pending"), 12, 61, &passport_caption, MUTED);
        if (w.reset_at) format_quota_reset(reset, w.reset_at, now);
        return;
    }
    render_compact_window_row(card, 29, windows[0], fresh, now);
    render_compact_window_row(card, 56, windows[1], fresh, now);
}

static void render_focus_service_card(int y, const char *title, const quota_window_t windows[2],
                                      bool fresh, uint8_t active_tasks, const char *alert_text,
                                      uint32_t alert_color, const char *empty_hint, time_t now)
{
    lv_obj_t *card = rounded_box(body, 16, y, 208, 102, SURFACE, 12);
    label(card, title, 12, 9, &passport_font, TEXT);
    bool show_tasks = quota_connected() && active_tasks > 0;
    bool show_right = show_tasks || alert_text != NULL;
    if (show_right) {
        lv_obj_t *badge = label(card, "", 116, 76, &passport_caption, show_tasks ? ACCENT : alert_color);
        if (show_tasks) lv_label_set_text_fmt(badge, ui_text("进行中 %u", "Active %u"), (unsigned)active_tasks);
        else lv_label_set_text(badge, alert_text);
        lv_obj_set_width(badge, 80);
        lv_obj_set_style_text_align(badge, LV_TEXT_ALIGN_RIGHT, 0);
    }
    quota_window_t w0 = windows[0].minutes ? windows[0] : windows[1];
    quota_window_t w1 = (windows[0].minutes && windows[1].minutes) ? windows[1] : (quota_window_t){0};
    if (!w0.minutes) {
        lv_obj_t *dash = label(card, "--", 112, 14, &lv_font_montserrat_28, MUTED);
        lv_obj_set_width(dash, 84);
        lv_obj_set_style_text_align(dash, LV_TEXT_ALIGN_RIGHT, 0);
        rounded_box(card, 12, 61, 184, 5, TRACK, 2);
        lv_obj_t *hint = label(card, empty_hint, 12, 76, &passport_caption, MUTED);
        if (show_right) {
            lv_obj_set_width(hint, 104);
            lv_label_set_long_mode(hint, LV_LABEL_LONG_DOT);
        }
        return;
    }
    const uint32_t ink0 = quota_window_ink(w0, fresh, now);
    lv_obj_t *pct = label(card, "", 84, 8, &passport_numeric_40, ink0);
    lv_label_set_text_fmt(pct, "%u%%", (unsigned)w0.remaining);
    lv_obj_set_width(pct, 112);
    lv_obj_set_style_text_align(pct, LV_TEXT_ALIGN_RIGHT, 0);
    if (w1.minutes) {
        char dur1[12];
        format_compact_duration(dur1, sizeof dur1, w1.minutes);
        lv_obj_t *sub = label(card, "", 12, 35, &passport_caption, quota_window_ink(w1, fresh, now));
        lv_label_set_text_fmt(sub, "%s %u%%", dur1, (unsigned)w1.remaining);
    } else {
        lv_obj_t *dur0 = label(card, "", 12, 35, &passport_caption, MUTED);
        format_quota_duration(dur0, w0.minutes);
    }
    rounded_box(card, 12, 61, 184, 5, TRACK, 2);
    if (w0.remaining)
        rounded_box(card, 12, 61, (w0.remaining * 184 + 99) / 100, 5, ink0, 2);
    lv_obj_t *reset = label(card, "", 12, 76, &passport_caption, MUTED);
    if (show_right) {
        // 底行右侧展示绿色「进行中 N」或告警角标，左侧保留含具体时分的紧凑重置时间。
        format_focus_compact_reset(reset, w0, !w1.minutes, now);
    } else if (!w0.reset_at) {
        lv_label_set_text(reset, ui_text("重置时间待同步", "Reset time pending"));
    } else if (!w1.minutes) {
        format_quota_reset(reset, w0.reset_at, now);
    } else {
        char dur0[12];
        format_compact_duration(dur0, sizeof dur0, w0.minutes);
        if (quota_window_expired(w0.reset_at, now)) {
            lv_label_set_text_fmt(reset, "%s · %s", dur0, ui_text("等待刷新", "Awaiting refresh"));
        } else {
            struct tm rt = local_clock(w0.reset_at);
            lv_label_set_text_fmt(reset, "%s · %02d/%02d(%s) %02d:%02d", dur0, rt.tm_mon + 1,
                                  rt.tm_mday, weekday_name(rt.tm_wday), rt.tm_hour, rt.tm_min);
        }
    }
}

static void render_quota_combined(quota_snapshot_t value, const agy_quota_snapshot_t *agy,
                                  sync_status_t status, agy_sync_status_t agy_status, time_t now)
{
    bool codex_fresh = quota_fresh(value.updated_at, now, status);
    bool gemini_fresh = agy_quota_fresh(agy, now);
    uint32_t latest_update = value.updated_at >= agy->updated_at ? value.updated_at : agy->updated_at;
    bool all_ok = quota_connected() && (codex_fresh || gemini_fresh) && !status.quota_failed && !agy->quota_failed;
    const char *footer_hint = !quota_ble_enabled() ? ui_text("蓝牙已关闭", "Bluetooth off")
        : !quota_connected() ? ui_text("未连接", "Disconnected")
        : (status.quota_failed || agy->quota_failed) ? ui_text("同步失败", "Sync failed")
        : ui_text("等待同步", "Waiting for sync");

    if (preferences.quota_focus) {
        uint8_t codex_active = status.tasks_known ? status.active : 0;
        uint8_t gemini_active = agy_status.tasks_known ? agy_status.active : 0;
        reset_snapshot_t resets = quota_resets();
        bool urgent_reset = resets.known && resets.count > 0 && resets.expires_at > 0 &&
            (int64_t)resets.expires_at - now <= 86400;
        const char *codex_alert = NULL;
        uint32_t codex_alert_color = LOW;
        if (quota_connected() && status.quota_failed && (value.windows[0].minutes || value.windows[1].minutes)) {
            codex_alert = ui_text("同步失败", "Sync failed");
            codex_alert_color = LOW;
        } else if (urgent_reset) {
            codex_alert = ui_text("卡到期", "Card due");
            codex_alert_color = DANGER;
        }
        const char *agy_alert = (quota_connected() && agy->quota_failed &&
            (agy->windows[0].minutes || agy->windows[1].minutes)) ? ui_text("同步失败", "Sync failed") : NULL;
        render_focus_service_card(0, "Codex", value.windows, codex_fresh, codex_active,
                                  codex_alert, codex_alert_color, quota_sync_hint(status), now);
        render_focus_service_card(110, "Gemini", agy->windows, gemini_fresh, gemini_active,
                                  agy_alert, LOW, agy_sync_hint(agy), now);
        render_quota_sync_line(latest_update, now, all_ok, footer_hint);
        page_icons();
        return;
    }

    // 上方完整 Codex 卡片：双窗口 + 细分割线 + 单行紧凑重置卡（上下视觉留白与底部卡片对称）。
    lv_obj_t *codex_card = rounded_box(body, 16, 0, 208, 114, SURFACE, 12);
    label(codex_card, "Codex", 12, 7, &passport_font, TEXT);
    lv_obj_t *codex_badge = label(codex_card, "", 92, 9, &passport_caption, MUTED);
    lv_obj_set_width(codex_badge, 104);
    lv_obj_set_style_text_align(codex_badge, LV_TEXT_ALIGN_RIGHT, 0);
    if (quota_connected() && status.tasks_known && status.active) {
        lv_label_set_text_fmt(codex_badge, ui_text("进行中 %u", "Active %u"), (unsigned)status.active);
        lv_obj_set_style_text_color(codex_badge, color(ACCENT), 0);
    } else if (!codex_fresh && (value.updated_at || !quota_connected() || status.quota_failed)) {
        lv_label_set_text(codex_badge, quota_sync_hint(status));
        lv_obj_set_style_text_color(codex_badge, color(LOW), 0);
    }
    render_combined_card_body(codex_card, value.windows, codex_fresh, quota_sync_hint(status), now);
    box(codex_card, 12, 85, 184, 1, TRACK);
    reset_snapshot_t resets = quota_resets();
    bool reset_fresh = quota_connected() && resets.updated_at && now >= resets.updated_at && now - resets.updated_at < 180;
    lv_obj_t *reset_title = label(codex_card, "", 12, 91, &passport_caption,
                                  reset_fresh && resets.known && resets.count ? TEXT : MUTED);
    if (resets.known) lv_label_set_text_fmt(reset_title, ui_text("重置卡 %u", "Resets %u"), (unsigned)resets.count);
    else lv_label_set_text(reset_title, ui_text("重置卡 --", "Resets --"));
    lv_obj_t *expiry = label(codex_card, "", 76, 91, &passport_caption, expiry_color(resets.expires_at, now));
    lv_obj_set_width(expiry, 120);
    lv_obj_set_style_text_align(expiry, LV_TEXT_ALIGN_RIGHT, 0);
    if (!resets.known) lv_label_set_text(expiry, ui_text("待同步", "Pending"));
    else if (!resets.count) lv_label_set_text(expiry, ui_text("暂无可用", "None"));
    else if (!resets.expires_at) lv_label_set_text(expiry, ui_text("无有效期", "No expiry"));
    else if (now >= resets.expires_at) lv_label_set_text(expiry, ui_text("待刷新", "Refresh"));
    else {
        struct tm date = local_clock(resets.expires_at);
        lv_label_set_text_fmt(expiry, ui_text("%02d/%02d %02d:%02d到期", "%02d/%02d %02d:%02d"),
                              date.tm_mon + 1, date.tm_mday, date.tm_hour, date.tm_min);
    }

    // 下方完整 Gemini 卡片：双窗口 + AI 点数 / 进行中任务数。
    lv_obj_t *agy_card = rounded_box(body, 16, 122, 208, 90, SURFACE, 12);
    label(agy_card, "Gemini", 12, 7, &passport_font, TEXT);
    lv_obj_t *agy_badge = label(agy_card, "", 84, 9, &passport_caption, MUTED);
    lv_obj_set_width(agy_badge, 112);
    lv_obj_set_style_text_align(agy_badge, LV_TEXT_ALIGN_RIGHT, 0);
    if (quota_connected() && agy_status.tasks_known && agy_status.active) {
        lv_label_set_text_fmt(agy_badge, ui_text("进行中 %u", "Active %u"), (unsigned)agy_status.active);
        lv_obj_set_style_text_color(agy_badge, color(ACCENT), 0);
    } else if (agy->credits_known) {
        lv_label_set_text_fmt(agy_badge, ui_text("点数 %u", "Credits %u"), (unsigned)agy->credits);
        lv_obj_set_style_text_color(agy_badge, color(gemini_fresh && agy->credits ? ACCENT : MUTED), 0);
    } else if (!gemini_fresh && (!quota_connected() || agy->quota_failed)) {
        lv_label_set_text(agy_badge, agy_sync_hint(agy));
        lv_obj_set_style_text_color(agy_badge, color(LOW), 0);
    } else {
        lv_label_set_text(agy_badge, ui_text("点数 --", "Credits --"));
    }
    render_combined_card_body(agy_card, agy->windows, gemini_fresh, agy_sync_hint(agy), now);

    render_quota_sync_line(latest_update, now, all_ok, footer_hint);
    page_icons();
}

static void render_quota_amount(lv_obj_t *card, const char *amount, int top, uint32_t ink)
{
    lv_obj_t *digits = label(card, amount, 0, 0, &passport_quota, ink);
    lv_obj_t *sign = label(card, "%", 0, 0, &passport_numeric_40, ink);
    lv_obj_update_layout(card);
    int digits_width = lv_obj_get_width(digits);
    int x = (lv_obj_get_width(card) - digits_width - 5 - lv_obj_get_width(sign)) / 2;
    lv_obj_set_pos(digits, x, top);
    lv_obj_set_pos(sign, x + digits_width + 5, top + passport_quota.line_height - passport_quota.base_line
                   - (passport_numeric_40.line_height - passport_numeric_40.base_line));
}

static void render_quota_focus_windows(const quota_window_t windows[2], size_t count, bool fresh,
                                       const char *empty_hint, time_t now)
{
    if (!count) {
        lv_obj_t *card = rounded_box(body, 16, 47, 208, 167, SURFACE, 12);
        render_quota_amount(card, "--", 39, MUTED);
        centered(body, empty_hint, 170, &passport_caption, MUTED);
        return;
    }

    bool single = count == 1;
    int y = single ? 47 : 44;
    for (size_t i = 0; i < 2; ++i) {
        quota_window_t window = windows[i];
        if (!window.minutes) continue;
        lv_obj_t *card = rounded_box(body, 16, y, 208, single ? 167 : 83, SURFACE, 12);
        lv_obj_t *duration = label(card, "", single ? 0 : 14, single ? 17 : 23, &passport_caption, MUTED);
        format_quota_duration(duration, window.minutes);
        const uint32_t ink = quota_window_ink(window, fresh, now);
        if (single) {
            char digits[4];
            snprintf(digits, sizeof digits, "%u", (unsigned)window.remaining);
            render_quota_amount(card, digits, 39, ink);
        } else {
            lv_obj_t *remaining = label(card, "", 74, 4, &passport_numeric_40, ink);
            lv_label_set_text_fmt(remaining, "%u%%", window.remaining);
            lv_obj_set_width(remaining, 120);
            lv_obj_set_style_text_align(remaining, LV_TEXT_ALIGN_RIGHT, 0);
        }
        int bar_y = single ? 121 : 52;
        rounded_box(card, 14, bar_y, 180, 4, TRACK, 2);
        if (window.remaining)
            rounded_box(card, 14, bar_y, (window.remaining * 180 + 99) / 100, 4, ink, 2);
        lv_obj_t *reset = label(card, ui_text("重置时间待同步", "Reset time pending"), single ? 0 : 14, single ? 135 : 62, &passport_caption, MUTED);
        if (window.reset_at) format_quota_reset(reset, window.reset_at, now);
        if (single) {
            lv_obj_set_width(duration, 208);
            lv_obj_set_style_text_align(duration, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_width(reset, 208);
            lv_obj_set_style_text_align(reset, LV_TEXT_ALIGN_CENTER, 0);
        }
        y += 91;
    }
}

static void render_quota_single_windows(const quota_window_t windows[2], size_t count, bool fresh,
                                        uint32_t updated_at, const char *empty_hint, time_t now)
{
    int y = 44;
    for (size_t i = 0; i < 2; ++i) {
        quota_window_t window = windows[i];
        if (!window.minutes) continue;
        bool large = count == 1;
        uint32_t ink = quota_window_ink(window, fresh, now);
        int height = large ? 116 : 55;
        lv_obj_t *card = rounded_box(body, 16, y, 208, height, SURFACE, 12);
        lv_obj_t *duration = label(card, "", 14, large ? 14 : 7, &passport_caption, MUTED);
        format_quota_duration(duration, window.minutes);
        lv_obj_t *remaining = label(card, "", 94, large ? 18 : 0,
                                    large ? &passport_numeric_40 : &lv_font_montserrat_28, ink);
        lv_label_set_text_fmt(remaining, "%u%%", window.remaining);
        lv_obj_set_width(remaining, 100);
        lv_obj_set_style_text_align(remaining, LV_TEXT_ALIGN_RIGHT, 0);
        int bar_y = large ? 76 : 30;
        rounded_box(card, 14, bar_y, 180, 5, TRACK, 2);
        if (window.remaining)
            rounded_box(card, 14, bar_y, (window.remaining * 180 + 99) / 100, 5, ink, 2);
        if (window.reset_at) {
            lv_obj_t *reset_label = label(card, "", 14, large ? 91 : 38, &passport_caption, MUTED);
            format_quota_reset(reset_label, window.reset_at, now);
        }
        y += height + 8;
    }
    if (updated_at) {
        render_quota_sync_line(updated_at, now, fresh, empty_hint);
    } else {
        rounded_box(body, 16, 44, 208, 116, SURFACE, 12);
        centered(body, LV_SYMBOL_BLUETOOTH, 61, &lv_font_montserrat_28, ACCENT);
        centered(body, empty_hint, 104, &passport_font, TEXT);
        centered(body, quota_connected() ? ui_text("请打开 Passport Sync", "Open Passport Sync") :
                 quota_ble_enabled() ? ui_text("在设置中开始蓝牙配对", "Pair in Settings") : ui_text("设置中开启蓝牙", "Enable Bluetooth in Settings"), 134, &passport_caption, MUTED);
    }
}

static void render_quota_single_gemini(const agy_quota_snapshot_t *agy, agy_sync_status_t agy_status, time_t now)
{
    label(body, "Gemini", 16, 3, &lv_font_montserrat_28, TEXT);
    lv_obj_t *subtitle = label(body, ui_text("剩余额度", "Quota left"), 128, 12, &passport_caption, MUTED);
    lv_obj_set_width(subtitle, 96);
    lv_obj_set_style_text_align(subtitle, LV_TEXT_ALIGN_RIGHT, 0);
    if (quota_connected() && agy_status.tasks_known && agy_status.active) {
        lv_label_set_text_fmt(subtitle, ui_text("进行中 %u", "Active %u"), (unsigned)agy_status.active);
        lv_obj_set_style_text_color(subtitle, color(ACCENT), 0);
    }
    size_t count = (agy->windows[0].minutes > 0) + (agy->windows[1].minutes > 0);
    bool fresh = agy_quota_fresh(agy, now);
    const char *hint = agy_sync_hint(agy);
    if (preferences.quota_focus) {
        render_quota_focus_windows(agy->windows, count, fresh, hint, now);
        render_quota_sync_line(agy->updated_at, now, fresh, hint);
        page_icons();
        return;
    }
    render_quota_single_windows(agy->windows, count, fresh, agy->updated_at, hint, now);
    rounded_box(body, 16, 170, 208, 47, SURFACE, 12);
    label(body, ui_text("AI 点数", "AI Credits"), 28, 176, &passport_font, TEXT);
    lv_obj_t *credits = label(body, "", 132, 174, &lv_font_montserrat_20,
                              fresh && agy->credits_known && agy->credits ? ACCENT : MUTED);
    lv_obj_set_width(credits, 78);
    lv_obj_set_style_text_align(credits, LV_TEXT_ALIGN_RIGHT, 0);
    if (agy->credits_known) lv_label_set_text_fmt(credits, "%u", (unsigned)agy->credits);
    else lv_label_set_text(credits, "--");
    label(body, agy->credits_known ? ui_text("AI 点数余额", "Available credits") : ui_text("等待同步", "Waiting for sync"),
          28, 199, &passport_caption, MUTED);
    page_icons();
}

static void render_quota(quota_snapshot_t value, time_t now)
{
    sync_status_t status = quota_sync_status(NULL);
    agy_quota_snapshot_t agy = agy_quota_snapshot();
    agy_sync_status_t agy_status = agy_quota_sync_status();
    bool codex_on = !status.disabled;
    bool agy_on = agy.configured || agy.updated_at;
    if (codex_on && agy_on) {
        render_quota_combined(value, &agy, status, agy_status, now);
        return;
    }
    if (!codex_on && agy_on) {
        render_quota_single_gemini(&agy, agy_status, now);
        return;
    }
    label(body, "Codex", 16, 3, &lv_font_montserrat_28, TEXT);
    lv_obj_t *subtitle = label(body, ui_text("剩余额度", "Quota left"), 128, 12, &passport_caption, MUTED);
    lv_obj_set_width(subtitle, 96);
    lv_obj_set_style_text_align(subtitle, LV_TEXT_ALIGN_RIGHT, 0);
    if (quota_connected() && status.tasks_known && status.active) {
        lv_label_set_text_fmt(subtitle, ui_text("进行中 %u", "Active %u"), (unsigned)status.active);
        lv_obj_set_style_text_color(subtitle, color(ACCENT), 0);
    }
    size_t count = (value.windows[0].minutes > 0) + (value.windows[1].minutes > 0);
    bool fresh = quota_fresh(value.updated_at, now, status);
    const char *hint = quota_sync_hint(status);
    if (preferences.quota_focus) {
        render_quota_focus_windows(value.windows, count, fresh, hint, now);
        render_quota_sync_line(value.updated_at, now, fresh, hint);
        page_icons();
        return;
    }
    render_quota_single_windows(value.windows, count, fresh, value.updated_at, hint, now);
    reset_snapshot_t resets = quota_resets();
    bool reset_fresh = quota_connected() && resets.updated_at && now - resets.updated_at < 180;
    rounded_box(body, 16, 170, 208, 47, SURFACE, 12);
    label(body, ui_text("重置卡", "Reset cards"), 28, 176, &passport_font, TEXT);
    lv_obj_t *cards = label(body, "", 148, 174, &lv_font_montserrat_20, reset_fresh ? ACCENT : MUTED);
    lv_obj_set_width(cards, 62); lv_obj_set_style_text_align(cards, LV_TEXT_ALIGN_RIGHT, 0);
    if (resets.known) lv_label_set_text_fmt(cards, "%u", resets.count);
    else lv_label_set_text(cards, "--");
    lv_obj_t *expiry = label(body, "", 28, 199, &passport_caption, expiry_color(resets.expires_at, now));
    if (!resets.known) lv_label_set_text(expiry, ui_text("有效期待同步", "Expiry pending"));
    else if (!resets.count) lv_label_set_text(expiry, ui_text("暂无可用重置卡", "No reset cards"));
    else if (!resets.expires_at) lv_label_set_text(expiry, ui_text("有效期未提供", "Expiry unavailable"));
    else if (now >= resets.expires_at) lv_label_set_text(expiry, ui_text("到期信息待刷新", "Expiry needs refresh"));
    else {
        struct tm date = local_clock(resets.expires_at);
        lv_label_set_text_fmt(expiry, ui_text("%s %02d/%02d %02d:%02d 到期", "%s %02d/%02d %02d:%02d"), resets.complete ? ui_text("最近", "Next") : ui_text("最近已知", "Last known"),
                             date.tm_mon + 1, date.tm_mday, date.tm_hour, date.tm_min);
    }
    page_icons();
}

static void storage_capacity_label(lv_obj_t *item, uint32_t bytes)
{
    if (bytes % 1048576 == 0) lv_label_set_text_fmt(item, "%u MiB", (unsigned)(bytes / 1048576));
    else lv_label_set_text_fmt(item, "%u KiB", (unsigned)(bytes / 1024));
}

static void render_storage(void)
{
    label(body, ui_text("存储空间", "Storage"), 16, 3, &passport_heading, TEXT);
    storage_usage_t value;
    if (storage_usage(&value) != ESP_OK) { centered(body, ui_text("存储信息读取失败", "Unable to read storage"), 116, &passport_font, LOW); return; }
    lv_obj_t *total = label(body, "", 16, 42, &lv_font_montserrat_28, TEXT);
    lv_label_set_text_fmt(total, "%u MiB", (unsigned)(value.total / 1048576));
    label(body, ui_text("硬件闪存", "Flash memory"), 126, 56, &passport_caption, MUTED);
    uint32_t firmware = (uint64_t)value.firmware * 100 / 1048576;
    uint32_t capacity = (uint64_t)value.firmware_capacity * 100 / 1048576;
    lv_obj_t *app = label(body, "", 16, 88, &passport_caption, TEXT);
    lv_label_set_text_fmt(app, ui_text("固件 %u.%02u / %u.%02u MiB", "Firmware %u.%02u / %u.%02u MiB"),
                          (unsigned)(firmware / 100), (unsigned)(firmware % 100),
                          (unsigned)(capacity / 100), (unsigned)(capacity % 100));
    rounded_box(body, 16, 110, 208, 6, TRACK, 3);
    int app_width = (uint64_t)value.firmware * 208 / value.firmware_capacity;
    if (app_width) rounded_box(body, 16, 110, app_width, 6, ACCENT, 3);
    lv_obj_t *free = label(body, "", 16, 122, &passport_caption, MUTED);
    lv_label_set_text_fmt(free, ui_text("固件余量 %u KiB", "%u KiB free"),
                          (unsigned)((value.firmware_capacity - value.firmware) / 1024));

    uint32_t pictures_used = value.badge + value.photo;
    lv_obj_t *slots = label(body, "", 16, 159, &passport_caption, TEXT);
    lv_label_set_text_fmt(slots, ui_text("图片 %u / %u KiB", "Images %u / %u KiB"),
                          (unsigned)((pictures_used + 1023) / 1024), (unsigned)(value.assets_capacity / 1024));
    rounded_box(body, 16, 181, 208, 6, TRACK, 3);
    int image_width = (uint64_t)pictures_used * 208 / value.assets_capacity;
    if (image_width) rounded_box(body, 16, 181, image_width, 6, ACCENT, 3);
    lv_obj_t *pictures = label(body, "", 16, 199, &passport_caption, MUTED);
    lv_obj_t *count = label(body, "", 16, 224, &passport_caption, MUTED);
    lv_label_set_text_fmt(count, ui_text("最多 %u 张照片", "%u photo slots"), (unsigned)PHOTO_CAPACITY);
    lv_label_set_text_fmt(pictures, ui_text("身份卡 %uK · 照片 %uK", "ID %uK · Photos %uK"), (unsigned)((value.badge + 1023) / 1024), (unsigned)((value.photo + 1023) / 1024));
}

static const char *edit_title(int setting)
{
    switch (setting) {
    case WIFI_POWER: return ui_text("路由器 Wi-Fi", "Router Wi-Fi");
    case BLE_POWER: return ui_text("蓝牙", "Bluetooth");
    case BRIGHTNESS: return ui_text("屏幕亮度", "Brightness");
    case VOLUME: return ui_text("音量", "Volume");
    case RADIO_LEVEL: return ui_text("电台音量", "Radio volume");
    case TASK_CHIME_VOLUME: return ui_text("提示音量", "Alert volume");
    case SLEEP: return ui_text("息屏时间", "Screen timeout");
    case POWER_MODE: return ui_text("待机模式", "Standby mode");
    case LANGUAGE: return ui_text("语言", "Language");
    case DEEP_SLEEP_SETTING: return ui_text("自动深睡", "Auto deep sleep");
    case MUSIC_ENABLED_SETTING: return ui_text("开机播放", "Play on startup");
    case MUSIC_SELECTION_SETTING: return ui_text("旋律", "Melody");
    default: return ui_text("设置", "Settings");
    }
}

static int edit_count(int setting)
{
    if (setting == SLEEP) return sizeof sleep_options / sizeof sleep_options[0];
    if (setting == DEEP_SLEEP_SETTING) return sizeof deep_sleep_options / sizeof deep_sleep_options[0];
    if (setting == MUSIC_SELECTION_SETTING) return MUSIC_PRESET_COUNT + music_status().has_custom;
    return 2;
}

static const char *edit_option(int setting, int value)
{
    const char *sleep_names[] = {ui_text("30 秒", "30 seconds"), ui_text("1 分钟", "1 minute"), ui_text("3 分钟", "3 minutes"), ui_text("5 分钟", "5 minutes"), ui_text("不自动息屏", "Never")};
    if (setting == LANGUAGE) return value == PASSPORT_EN ? "English" : "中文";
    if (setting == SLEEP) return sleep_names[value];
    const char *deep_names[] = {ui_text("5 分钟", "5 minutes"), ui_text("15 分钟", "15 minutes"), ui_text("30 分钟", "30 minutes")};
    if (setting == DEEP_SLEEP_SETTING) return deep_names[value];
    if (setting == POWER_MODE) return value == POWER_DESKTOP ? ui_text("桌面常连", "Desk mode") : ui_text("随身省电", "Portable mode");
    if (setting == MUSIC_SELECTION_SETTING) return value == MUSIC_CUSTOM ? ui_text("自定义", "Custom") : music_preset_name(value);
    return value ? ui_text("开启", "On") : ui_text("关闭", "Off");
}

static void update_editor_view(void)
{
    if (!editor_value || !live_editor(editing)) return;
    char text[40]; snprintf(text, sizeof text, "%d%%", edit_draft); set_label(editor_value, text);
    unsigned width = edit_draft * 188 / 100;
    if (lv_obj_get_width(editor_progress) != (int)(width ? width : 1)) lv_obj_set_width(editor_progress, width ? width : 1);
    if (width) lv_obj_remove_flag(editor_progress, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(editor_progress, LV_OBJ_FLAG_HIDDEN);
    if (editor_icon) set_label(editor_icon, edit_draft ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_MUTE);
    if (editing == TASK_CHIME_VOLUME && edit_saved == MUSIC_VOLUME_FOLLOW)
        set_label(editor_saved_label, ui_text("已保存随系统", "Saved: system volume"));
    else {
        snprintf(text, sizeof text, ui_text("已保存 %d%%", "Saved %d%%"), edit_saved);
        set_label(editor_saved_label, text);
    }
    if (editor_hint) {
        set_label(editor_hint, notice ? notice : ui_text("自动保存 · 长按返回", "Auto-save · Hold to return"));
        lv_color_t ink = color(notice ? LOW : MUTED);
        if (!lv_color_eq(lv_obj_get_style_text_color(editor_hint, 0), ink))
            lv_obj_set_style_text_color(editor_hint, ink, 0);
    }
}

static void render_editor(void)
{
    label(body, edit_title(editing), 16, 3, &passport_heading, TEXT);
    bool numeric = live_editor(editing);
    if (numeric) {
        if (editing == BRIGHTNESS) sun_icon(body, 106, 51, 28, ACCENT);
        else editor_icon = centered(body, "", 51, &lv_font_montserrat_28, ACCENT);
        editor_value = centered(body, "", 98, &passport_numeric_40, TEXT);
        rounded_box(body, 26, 163, 188, 6, TRACK, 3);
        editor_progress = rounded_box(body, 26, 163, 1, 6, ACCENT, 3);
        label(body, LV_SYMBOL_DOWN, 26, 190, &lv_font_montserrat_14, MUTED);
        label(body, LV_SYMBOL_UP, 202, 190, &lv_font_montserrat_14, MUTED);
        editor_saved_label = centered(body, "", 190, &passport_caption, MUTED);
        update_editor_view();
    } else {
        int count = edit_count(editing);
        lv_obj_t *list = settings_list(count, edit_draft, &edit_scroll_y);
        for (int i = 0; i < count; ++i) {
            int y = i * SETTINGS_ROW_STEP - edit_scroll_y;
            if (y + SETTINGS_ROW_HEIGHT <= 0 || y >= SETTINGS_LIST_HEIGHT) continue;
            focus_card(list, y, SETTINGS_ROW_HEIGHT, edit_draft == i);
            lv_obj_t *option = label(list, edit_option(editing, i), 30, y + 12, &passport_font, TEXT);
            if (editing == LANGUAGE) lv_obj_add_flag(option, LV_OBJ_FLAG_USER_1); // 语言自称保留原文。
            if (i == edit_saved) label(list, LV_SYMBOL_OK, 196, y + 14, &lv_font_montserrat_14, ACCENT);
        }
        if (editing == POWER_MODE)
            centered(body, edit_draft == POWER_DESKTOP ? ui_text("息屏后继续同步", "Sync stays on with screen off") : ui_text("休眠后暂停同步", "Deep sleep pauses sync"), 195, &passport_caption, MUTED);
        if (editing == DEEP_SLEEP_SETTING) centered(body, ui_text("随身模式生效", "Applies in portable mode"), 211, &passport_caption, MUTED);
    }
}

static void render_settings(const web_status_t *web, int passkey)
{
    boot_music_status_t music = music_status();
    back_hint();
    if (editing >= 0) { render_editor(); return; }
    if (storage_visible) { render_storage(); return; }
    if (about_visible) {
        label(body, ui_text("关于本机", "About"), 20, 3, &passport_heading, TEXT);
        centered(body, "FoloToy AI Passport", 38, &lv_font_montserrat_20, TEXT);
        centered(body, "v" PASSPORT_RELEASE_VERSION, 66, &lv_font_montserrat_28, ACCENT);
        centered(body, ui_text("更新于 " PASSPORT_RELEASE_UPDATED_AT, "Updated " PASSPORT_RELEASE_UPDATED_AT), 105, &passport_caption, MUTED);
        centered(body, ui_text("ESP32-C3 · 硬件总容量", "ESP32-C3 · Total capacity"), 139, &passport_hardware, MUTED);
        box(body, 20, 161, 200, 1, TRACK);
        // AI Passport 硬件规格；400 KiB SRAM 包含 16 KiB 缓存，实际可用量随运行状态变化。
        static const struct { const char *zh, *en, *capacity; } memory[] = {
            {"Flash 闪存", "Flash", "8 MiB"},
            {"SRAM 运行内存", "SRAM", "400 KiB"},
            {"RTC 内存", "RTC RAM", "8 KiB"},
            {"ROM", "ROM", "384 KiB"},
        };
        for (unsigned i = 0; i < sizeof memory / sizeof *memory; ++i) {
            int y = 175 + (int)i * 20;
            label(body, ui_text(memory[i].zh, memory[i].en), 20, y, &passport_hardware, MUTED);
            lv_obj_t *value = label(body, memory[i].capacity, 144, y, &passport_hardware, TEXT);
            lv_obj_set_width(value, 76);
            lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
        }
        return;
    }
    if (maintenance_action) {
        bool reset = maintenance_action == MAINTENANCE_RESET;
        label(body, reset ? ui_text("清除资料和设置", "Erase Data & Settings") : ui_text("解除配对", "Unpair"), 16, 3, &passport_heading, TEXT);
        centered(body, LV_SYMBOL_WARNING, 49, &lv_font_montserrat_28, LOW);
        lv_obj_t *description = label(body, reset ? ui_text("清除个人内容、设置与配对。保留当前固件。", "Erase personal data, settings and pairing. Keep the firmware.") : ui_text("断开同步连接并清除配对记录。", "Disconnect sync and erase pairing."), 28, 99, &passport_font, TEXT);
        lv_obj_set_width(description, 184);
        lv_obj_set_style_text_align(description, LV_TEXT_ALIGN_CENTER, 0);
        rounded_box(body, 16, 180, 208, 36, confirm_selected ? SURFACE : ACCENT, 10);
        rounded_box(body, 16, 222, 208, 36, confirm_selected ? LOW : SURFACE, 10);
        centered(body, ui_text("取消", "Cancel"), 189, &passport_font, confirm_selected ? TEXT : INK);
        centered(body, reset ? ui_text("清除并重启", "Erase and restart") : ui_text("解除并重启", "Unpair and restart"), 231, &passport_font, confirm_selected ? INK : LOW);
        if (notice) centered(body, notice, 157, &passport_caption, LOW);
        return;
    }
    if (sound_panel) {
        bool chime = sound_panel == SOUND_CHIME;
        label(body, chime ? ui_text("任务完成提示音", "Task sound") : ui_text("开机音乐", "Startup music"), 16, 3, &passport_heading, TEXT);
        label(body, chime ? LV_SYMBOL_BELL : LV_SYMBOL_AUDIO, 203, 5, &lv_font_montserrat_20, MUTED);
        const char *boot_entries[] = {ui_text("开机播放", "Play on startup"), ui_text("旋律", "Melody"), ui_text("试听", "Preview")};
        const char *chime_entries[] = {ui_text("开启提示音", "Play alerts"), ui_text("随系统音量", "System volume"), ui_text("提示音量", "Alert volume"), ui_text("试听", "Preview")};
        const char *boot_icons[] = {LV_SYMBOL_POWER, LV_SYMBOL_AUDIO, LV_SYMBOL_PLAY};
        const char *chime_icons[] = {LV_SYMBOL_BELL, LV_SYMBOL_LOOP, LV_SYMBOL_VOLUME_MID, LV_SYMBOL_PLAY};
        uint8_t volume = chime ? music_completion_volume() : MUSIC_VOLUME_FOLLOW;
        int count = chime ? CHIME_MENU_COUNT : MUSIC_MENU_COUNT;
        for (int i = 0; i < count; ++i) {
            int y = 43 + (chime ? 49 : 58) * i;
            bool active = i == music_menu;
            int height = chime ? 43 : 50;
            int inset = (height - 43) / 2;
            focus_card(body, y, height, active);
            label(body, chime ? chime_icons[i] : boot_icons[i],
                  29, y + 14 + inset, &lv_font_montserrat_14, active ? ACCENT : MUTED);
            label(body, chime ? chime_entries[i] : boot_entries[i], 52, y + 12 + inset, &passport_font, TEXT);
            if (i == MUSIC_ENABLE) {
                toggle_control(body, 175, y + (height - 20) / 2, chime ? music_completion_enabled() : music.enabled);
            } else if (chime && i == CHIME_FOLLOW) {
                toggle_control(body, 175, y + (height - 20) / 2, volume == MUSIC_VOLUME_FOLLOW);
            } else if ((!chime && i == MUSIC_MELODY) || (chime && i == CHIME_LEVEL)) {
                lv_obj_t *value = label(body, "", 152, y + 14 + inset,
                                        chime ? &lv_font_montserrat_14 : &passport_caption, ACCENT);
                lv_obj_set_width(value, 61);
                lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
                if (chime) lv_label_set_text_fmt(value, "%u%%", (unsigned)(volume == MUSIC_VOLUME_FOLLOW ? music_volume() : volume));
                else lv_label_set_text(value, music.selection == MUSIC_CUSTOM ? ui_text("自定义", "Custom") : music_preset_name(music.selection));
            }
        }
        if (notice) centered(body, notice, chime ? 238 : 223, &passport_caption, LOW);
        return;
    }
    if (web_visible) {
        label(body, ui_text("设备配置", "Device Setup"), 16, 3, &passport_heading, TEXT);
        label(body, web->hotspot ? LV_SYMBOL_WIFI : LV_SYMBOL_HOME, 201, 7,
              &lv_font_montserrat_20, ACCENT);
        bool join = web->hotspot && web_join_qr;
        centered(body, join ? ui_text("1  扫码连接卡片热点", "1  Scan to join hotspot") : web->hotspot ? ui_text("2  扫码打开配置页", "2  Scan to open setup") : ui_text("手机扫码 · 电脑输入网址", "Scan or enter the URL"),
                 36, &passport_caption, MUTED);
        char payload[128];
        if (join) snprintf(payload, sizeof payload, "WIFI:T:WPA;S:%s;P:%s;;", web->ssid, web->password);
        else snprintf(payload, sizeof payload, "%s", web->url);
        if (payload[0]) {
            lv_obj_t *qr = lv_qrcode_create(body);
            lv_qrcode_set_size(qr, 116);
            lv_obj_set_style_border_width(qr, 6, 0);
            lv_obj_set_style_border_color(qr, lv_color_white(), 0);
            lv_obj_set_pos(qr, 56, 62);
            lv_result_t result = lv_qrcode_update(qr, payload, strlen(payload));
            if (result != LV_RESULT_OK) {
                ESP_LOGE("passport", "QR generation failed (kind=%s, bytes=%u)",
                         join ? "wifi" : "url", (unsigned)strlen(payload));
                lv_obj_delete(qr);
                centered(body, LV_SYMBOL_WARNING, 105, &lv_font_montserrat_28, LOW);
            }
        } else centered(body, ui_text("连接已断开", "Connection lost"), 112, &passport_font, LOW);
        if (join) {
            centered(body, web->ssid, 189, &lv_font_montserrat_14, TEXT);
            label(body, ui_text("密码", "Password"), 25, 212, &passport_caption, MUTED);
            label(body, web->password, 100, 208, &lv_font_montserrat_20, ACCENT);
            centered(body, web->short_url, 235, &lv_font_montserrat_14, TEXT);
        } else {
            centered(body, web->short_url, 198, &lv_font_montserrat_14, TEXT);
            if (!web->hotspot) {
                label(body, ui_text("访问码", "Access code"), 18, 229, &passport_caption, MUTED);
                label(body, web->code, 110, 221, &lv_font_montserrat_28, ACCENT);
            } else centered(body, ui_text("电脑浏览器也可输入网址", "Or enter the URL in a browser"), 228, &passport_caption, MUTED);
        }
        return;
    }
    if (pairing_visible) {
        label(body, ui_text("蓝牙配对", "Bluetooth Pairing"), 16, 5, &passport_heading, TEXT);
        bool connected = quota_connected();
        rounded_box(body, 16, 42, 208, 157, SURFACE, 12);
        rounded_box(body, 90, 58, 60, 60, ACCENT, 20);
        centered(body, connected ? LV_SYMBOL_OK : LV_SYMBOL_BLUETOOTH, 74, &lv_font_montserrat_28, INK);
        lv_obj_t *code = centered(body, "", 137, &lv_font_montserrat_28, TEXT);
        if (passkey >= 0) lv_label_set_text_fmt(code, "%03d %03d", passkey / 1000, passkey % 1000);
        else lv_label_set_text(code, connected ? LV_SYMBOL_OK : "--- ---");
        centered(body, connected ? ui_text("已连接", "Connected") : passkey >= 0 ? ui_text("在电脑上输入配对码", "Enter the code on your computer") : ui_text("打开 Passport Sync", "Open Passport Sync"),
                 212, &passport_caption, MUTED);
        if (!connected) centered(body, ui_text("同步应用目前支持 macOS", "Sync app available on macOS"), 237, &passport_caption, MUTED);
        return;
    }

    if (bluetooth_visible) {
        label(body, ui_text("蓝牙同步", "Bluetooth"), 16, 3, &passport_heading, TEXT);
        const char *state = !quota_ble_enabled() ? ui_text("关闭", "Off") : quota_connected() ? ui_text("已连接", "Connected") : quota_paired() ? ui_text("未连接", "Disconnected") : ui_text("未配对", "Not paired");
        lv_obj_t *status = label(body, state, 120, 9, &passport_caption, quota_connected() ? ACCENT : MUTED);
        lv_obj_set_width(status, 96); lv_obj_set_style_text_align(status, LV_TEXT_ALIGN_RIGHT, 0);
        const char *names[] = {ui_text("蓝牙开关", "Bluetooth"), ui_text("开始配对", "Start pairing"), ui_text("解除配对", "Unpair")};
        const char *icons[] = {LV_SYMBOL_POWER, LV_SYMBOL_BLUETOOTH, LV_SYMBOL_CLOSE};
        for (int i = 0; i < 3; ++i) {
            int y = 49 + i * 55;
            focus_card(body, y, 47, i == bluetooth_menu);
            label(body, icons[i], 29, y + 16, &lv_font_montserrat_14, i == bluetooth_menu ? ACCENT : MUTED);
            label(body, names[i], 54, y + 13, &passport_font, i == 2 ? LOW : TEXT);
            if (!i) toggle_control(body, 175, y + 14, quota_ble_enabled());
            else label(body, LV_SYMBOL_RIGHT, 202, y + 16, &lv_font_montserrat_14, MUTED);
        }
        if (notice) centered(body, notice, 230, &passport_caption, LOW);
        return;
    }
    if (power_visible) {
        label(body, ui_text("待机与省电", "Power & Sleep"), 16, 3, &passport_heading, TEXT);
        const char *names[] = {ui_text("待机模式", "Standby mode"), ui_text("自动深睡", "Auto deep sleep")};
        for (int i = 0; i < 2; ++i) {
            int y = 50 + i * 73;
            focus_card(body, y, 62, i == power_menu);
            label(body, names[i], 30, y + 9, &passport_font, TEXT);
            lv_obj_t *value = label(body, "", 30, y + 34, &passport_caption, MUTED);
            if (!i) lv_label_set_text(value, preferences.power_mode == POWER_DESKTOP ? ui_text("桌面常连", "Desk mode") : ui_text("随身省电", "Portable mode"));
            else lv_label_set_text_fmt(value, ui_text("%u 分钟 · 随身模式", "%u min · Portable mode"), preferences.deep_sleep_seconds / 60);
            label(body, i ? LV_SYMBOL_RIGHT : LV_SYMBOL_REFRESH, 202, y + 23, &lv_font_montserrat_14, MUTED);
        }
        centered(body, preferences.power_mode == POWER_DESKTOP ? ui_text("息屏后继续同步", "Sync stays on with screen off") : ui_text("休眠后暂停无线同步", "Deep sleep pauses wireless sync"), 213, &passport_caption, MUTED);
        if (notice) centered(body, notice, 235, &passport_caption, LOW);
        return;
    }

    const char *settings_titles[] = {ui_text("连接", "Connections"), ui_text("显示与声音", "Display & Sound"), ui_text("通用", "General")};
    label(body, settings_group ? settings_titles[settings_group - 1] : ui_text("设置", "Settings"), 16, 3, &passport_heading, TEXT);
    if (!settings_group) {
        lv_obj_t *list = settings_list(SETTINGS_HOME_COUNT, selection, &settings_scroll_y);
        const char *const titles[] = {ui_text("存储", "Storage"), settings_titles[0], settings_titles[1],
                                     settings_titles[2], ui_text("关于本机", "About")};
        const char *const summaries[] = {"", ui_text("配置 · Wi-Fi · 蓝牙", "Setup · Wi-Fi · BT"), "",
            ui_text("语言 · 省电 · 重置", "Language · Power · Reset"), "v" PASSPORT_RELEASE_VERSION};
        for (unsigned i = 0; i < SETTINGS_HOME_COUNT; ++i) {
            int y = i * SETTINGS_ROW_STEP - settings_scroll_y;
            if (y + SETTINGS_ROW_HEIGHT <= 0 || y >= SETTINGS_LIST_HEIGHT) continue;
            bool active = selection == i;
            uint32_t ink = active ? ACCENT : MUTED;
            focus_card(list, y, SETTINGS_ROW_HEIGHT, active);
            if (i == 2) sun_icon(list, 30, y + 11, 20, ink);
            else if (i == 4) info_icon(list, 29, y + 12, 20, ink);
            else label(list, i == 0 ? LV_SYMBOL_SD_CARD : i == 1 ? LV_SYMBOL_WIFI : LV_SYMBOL_SETTINGS,
                       30, y + 12, &lv_font_montserrat_20, ink);
            label(list, titles[i], 64, y + 3, &passport_font, TEXT);
            if (i == 0) {
                storage_usage_t usage;
                lv_obj_t *amount = label(list, "--", 142, y + 7, &lv_font_montserrat_14, MUTED);
                lv_obj_set_width(amount, 56); lv_obj_set_style_text_align(amount, LV_TEXT_ALIGN_RIGHT, 0);
                if (storage_usage(&usage) == ESP_OK) {
                    storage_capacity_label(amount, usage.total);
                    lv_obj_t *assets = label(list, "", 64, y + 24, &passport_caption, MUTED);
                    lv_label_set_text_fmt(assets, ui_text("图片 %uK / %u MiB", "Images %uK / %u MiB"),
                        (unsigned)((usage.badge + usage.photo + 1023) / 1024), (unsigned)(usage.assets_capacity / 1048576));
                }
            } else if (i == 2) {
                sun_icon(list, 64, y + 24, 15, MUTED);
                lv_obj_t *brightness = label(list, "", 85, y + 24, &lv_font_montserrat_14, MUTED);
                lv_label_set_text_fmt(brightness, "%u%%", preferences.brightness);
                label(list, preferences.volume ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_MUTE, 137, y + 24, &lv_font_montserrat_14, MUTED);
                lv_obj_t *volume = label(list, "", 157, y + 24, &lv_font_montserrat_14, MUTED);
                lv_label_set_text_fmt(volume, "%u%%", preferences.volume);
            } else label(list, summaries[i], 64, y + 24, &passport_caption, MUTED);
            label(list, LV_SYMBOL_RIGHT, 202, y + 16, &lv_font_montserrat_14, active ? ACCENT : INACTIVE);
        }
        return;
    }

    const char *entries[] = {ui_text("设备配置", "Device Setup"), ui_text("蓝牙同步", "Bluetooth Sync"), ui_text("屏幕亮度", "Brightness"), ui_text("音量", "Volume"), ui_text("开机音乐", "Boot music"), ui_text("息屏时间", "Screen timeout"), ui_text("待机与省电", "Power & Sleep"), ui_text("解除配对", "Unpair"), ui_text("清除资料和设置", "Erase Data & Settings"), ui_text("路由器 Wi-Fi", "Router Wi-Fi"), ui_text("蓝牙", "Bluetooth"), "", "", "", ui_text("关于本机", "About"), ui_text("任务完成提示音", "Task sound"), "", "", ui_text("语言", "Language")};
    const char *icons[] = {LV_SYMBOL_WIFI, LV_SYMBOL_BLUETOOTH,
                          LV_SYMBOL_EYE_OPEN, LV_SYMBOL_VOLUME_MID, LV_SYMBOL_AUDIO, LV_SYMBOL_POWER,
                          LV_SYMBOL_CHARGE, LV_SYMBOL_CLOSE, LV_SYMBOL_REFRESH, LV_SYMBOL_WIFI, LV_SYMBOL_BLUETOOTH, "", "", "", LV_SYMBOL_LIST, LV_SYMBOL_BELL, "", "", LV_SYMBOL_LIST};
    int count = settings_counts[settings_group - 1];
    bool scrolls = (count - 1) * SETTINGS_ROW_STEP + SETTINGS_ROW_HEIGHT > SETTINGS_LIST_HEIGHT;
    lv_obj_t *list = settings_list(count, selection, &settings_scroll_y);
    for (int row = 0; row < count; ++row) {
        int i = settings_items[settings_group - 1][row];
        int y = SETTINGS_ROW_STEP * row - settings_scroll_y;
        if (y + SETTINGS_ROW_HEIGHT <= 0 || y >= SETTINGS_LIST_HEIGHT) continue;
        bool active = row == selection;
        uint32_t ink = i == RESET ? LOW : TEXT;
        focus_card(list, y, SETTINGS_ROW_HEIGHT, active);
        if (i == BRIGHTNESS) sun_icon(list, 29, y + 13, 17, active ? ACCENT : MUTED);
        else if (i == LANGUAGE) language_icon(list, 28, y + 12, 18, active ? ACCENT : MUTED);
        else label(list, i == VOLUME && !preferences.volume ? LV_SYMBOL_MUTE : icons[i],
                   29, y + 14, &lv_font_montserrat_14, active ? ACCENT : MUTED);
        // 16 px 中文和 14 px 小字/图标的基线统一在本行第 27 px。
        // 用户确认长名称使用小一档字保留单行，右侧状态独立对齐。
        label(list, entries[i], 52, y + (i == TASK_CHIME ? 14 : 12),
              i == TASK_CHIME ? &passport_caption : &passport_font, ink);
        lv_obj_t *value = label(list, "", 152, y + 14, &lv_font_montserrat_14, active ? ACCENT : MUTED);
        lv_obj_set_width(value, 61);
        lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
        if (i == WIFI_POWER || i == BLE_POWER) {
            toggle_control(list, 175, y + 12, i == WIFI_POWER ? network_enabled() : quota_ble_enabled());
        } else if (i == TASK_CHIME) {
            uint8_t volume = music_completion_volume();
            bool enabled = music_completion_enabled();
            if (!enabled || volume == MUSIC_VOLUME_FOLLOW) {
                lv_obj_set_style_text_font(value, &passport_caption, 0);
                lv_label_set_text(value, enabled ? ui_text("随系统", "System") : ui_text("关闭", "Off"));
            } else lv_label_set_text_fmt(value, "%u%%", (unsigned)volume);
        } else if (i == BRIGHTNESS) lv_label_set_text_fmt(value, "%u%%", preferences.brightness);
        else if (i == VOLUME) lv_label_set_text_fmt(value, "%u%%", preferences.volume);
        else if (i == BOOT_MUSIC) {
            lv_obj_set_style_text_font(value, &passport_caption, 0);
            lv_label_set_text(value, music.enabled ?
                              (music.selection == MUSIC_CUSTOM ? ui_text("自定义", "Custom") : music_preset_name(music.selection)) : ui_text("关闭", "Off"));
        } else if (i == POWER_MODE) {
            lv_obj_set_style_text_font(value, &passport_caption, 0);
            lv_label_set_text(value, preferences.power_mode == POWER_DESKTOP ? ui_text("桌面", "Desk") : ui_text("随身", "Portable"));
        } else if (i == LANGUAGE) {
            lv_obj_set_style_text_font(value, &passport_caption, 0);
            lv_label_set_text(value, passport_language() == PASSPORT_EN ? "English" : "中文");
        } else if (i == SLEEP) {
            if (preferences.sleep_seconds) lv_label_set_text_fmt(value, "%us", preferences.sleep_seconds);
            else {
                lv_obj_set_style_text_font(value, &passport_caption, 0);
                lv_obj_set_width(value, 75);
                lv_obj_set_x(value, 138);
                lv_label_set_text(value, ui_text("不自动息屏", "Never"));
            }
        } else if (i != RESET) lv_label_set_text(value, LV_SYMBOL_RIGHT);
    }

    if (notice) {
        if (scrolls) lv_obj_align(label(body, notice, 0, 0, &passport_caption, LOW),
                                  LV_ALIGN_TOP_RIGHT, -16, 8);
        else centered(body, notice, 234, &passport_caption, LOW);
    }
}

static void expire_city_title(int64_t now)
{
    if (city_title && now >= city_title_until) {
        lv_obj_delete(city_title);
        city_title = NULL;
    }
}

static void city_render_event(lv_event_t *event)
{
    if (!city_render.samples) return;
    if (lv_event_get_code(event) == LV_EVENT_RENDER_START) {
        city_render.render_at = esp_timer_get_time();
        return;
    }
    if (city_render.skip_first) {
        city_render.skip_first = false;
        return;
    }
    unsigned elapsed = esp_timer_get_time() - city_render.render_at;
    city_render.total_us += elapsed;
    if (elapsed > city_render.peak_us) city_render.peak_us = elapsed;
    if (--city_render.samples == 0) {
        ESP_LOGI("passport", "Scene %d: partial redraw mean=%u us, peak=%u us, frame interval=%u us",
                 city.scene, city_render.total_us / 50, city_render.peak_us, CITY_FRAME_US);
    }
}

static void update_city_frame(time_t wall, int64_t now)
{
    if (now < next_city_frame) return;
    // 保持固定的更新节奏，错过的帧直接跳过，避免连续补绘。
    next_city_frame = now + CITY_FRAME_US - (now - next_city_frame) % CITY_FRAME_US;
    expire_city_title(now);
    pixel_city_update(&city, wall >= 1700000000 ? local_clock(wall).tm_hour : -1, now / 1000);
}

static int64_t photo_render_started;
static size_t photo_render_bytes;

static void photo_render_ready(lv_event_t *event)
{
    (void)event;
    photo_jpeg_finish_frame();
    if (!photo_render_started) return;
    unsigned elapsed = esp_timer_get_time() - photo_render_started;
    ESP_LOGI("passport", "Photo frame submitted: %u bytes, %u ms", (unsigned)photo_render_bytes,
             (elapsed + 500) / 1000);
    photo_render_started = 0;
}

static uint8_t selected_photo(void)
{
    photo_album_t album = photo_album_snapshot();
    return album.slots[album.selected];
}

static void render_photo_counter(void)
{
    if (esp_timer_get_time() >= photo_counter_until) return;
    const photo_album_t album = photo_album_snapshot();
    unsigned visible = 0, position = 0;
    for (unsigned i = 0; i < PHOTO_CAPACITY; ++i) {
        if (album.slots[i]) ++visible;
        if (i == album.selected) position = visible;
    }
    if (visible < 2 || !position) return;
    photo_counter = rounded_box(body, WIDTH - 72, HEIGHT - 44, 56, 28, BG, 10);
    lv_obj_set_style_bg_opa(photo_counter, LV_OPA_80, 0);
    lv_obj_t *counter = label(photo_counter, "", 0, 0, &lv_font_montserrat_14, TEXT);
    lv_label_set_text_fmt(counter, "%u / %u", position, visible);
    lv_obj_center(counter);
}

static void update_completion_toast(int64_t now, int64_t until)
{
    bool visible = quota_connected() && now < until && preferences.page != SETTINGS &&
        (preferences.page != GAME || game_screen == GAME_COVER);
    uint8_t source = quota_completion_source();
    if (visible && completion_toast && completion_toast_source != source) {
        lv_obj_delete(completion_toast);
        completion_toast = NULL;
    }
    if (visible && !completion_toast) {
        bool input = source == COMPLETION_CODEX_INPUT || source == COMPLETION_GEMINI_INPUT;
        bool gemini = source == COMPLETION_GEMINI || source == COMPLETION_GEMINI_INPUT;
        completion_toast = rounded_box(root, 28, 253, 184, 26, SURFACE, 10);
        label(completion_toast, input ? LV_SYMBOL_BELL : LV_SYMBOL_OK, 12, 5,
              &lv_font_montserrat_14, input ? LOW : ACCENT);
        const char *text = gemini
            ? (input ? ui_text("Gemini 等待确认", "Gemini needs input") : ui_text("Gemini 任务完成", "Gemini task done"))
            : (input ? ui_text("Codex 等待确认", "Codex needs input") : ui_text("Codex 任务完成", "Codex task done"));
        label(completion_toast, text, 32, 4, &passport_caption, TEXT);
        completion_toast_source = source;
    } else if (!visible && completion_toast) {
        lv_obj_delete(completion_toast);
        completion_toast = NULL;
        completion_toast_source = COMPLETION_NONE;
    }
}

static void start_game(bool retry, int64_t now)
{
    if (retry) meow_game_reset(&game, (uint32_t)now, !game_tutorial_done);
    fish_hint_until = delivery_hint_until = 0;
    // 暂停切断一次发声；恢复后须重新发声，旧喵不能触发空中变招。
    game.seen_onset = game.jump_voice = 0;
    game_ready = game_voiced = false;
    last_game_frame = now;
    game_screen = music_game_capture(true) == ESP_OK ? GAME_PLAY : GAME_MIC_ERROR;
    dirty = true;
}

static void stop_game(uint8_t screen)
{
    music_game_capture(false);
    game_screen = screen;
    dirty = true;
}

static void save_game_record(void)
{
    uint32_t score = meow_distance(&game);
    if (score <= game_best) return;
    esp_err_t err = save_meow_best(score);
    if (err == ESP_OK) game_best = score;
    else {
        ESP_LOGE("passport", "Save game distance: %s", esp_err_to_name(err));
        notice = ui_text("保存失败", "Save failed");
    }
}

static bool tick_game(int64_t now)
{
    if (game_screen != GAME_PLAY || now - last_game_frame < GAME_FRAME_US) return false;
    unsigned elapsed = (now - last_game_frame) / 1000;
    last_game_frame += elapsed * 1000;
    meow_voice_t voice = music_game_voice();
    if (voice.failed) {
        stop_game(GAME_MIC_ERROR);
        return false;
    }
    if (!voice.ready) return false;
    game_voiced = voice.voiced;
    if (voice.onset != game.seen_onset) last_input = now;
    // 麦克风启动时角色停在原地，长时间丢帧后也不跳过大量路线。
    uint32_t fish = game.fish, deliveries = game.deliveries;
    bool was_teaching = game.teaching_left != 0;
    meow_game_step(&game, game_ready ? (elapsed > 100 ? 100 : elapsed) : 0, voice);
    game_ready = true;
    if (was_teaching && game.teaching_left == 0) {
        game_tutorial_done = true;
        esp_err_t err = save_meow_tutorial();
        if (err != ESP_OK) ESP_LOGE("passport", "Save game tutorial: %s", esp_err_to_name(err));
    }
    if (game.fish != fish) fish_hint_until = now + 750000;
    if (game.deliveries != deliveries) delivery_hint_until = now + 1000000;
    if (game.motion == MEOW_DONE) {
        stop_game(GAME_RESULT);
        save_game_record();
    }
    return true;
}

static void update_game_stats(void)
{
    char text[48];
    snprintf(text, sizeof text, "%u m", (unsigned)meow_distance(&game));
    set_label(game_score, text);
    snprintf(text, sizeof text, ui_text("鱼干 %u    送达 %u", "Fish %u    Deliveries %u"), (unsigned)game.fish, (unsigned)game.deliveries);
    set_label(game_totals, text);
}

static void update_game_view(void)
{
    game_paint = game;
    const meow_obstacle_t *next = &game.track[MEOW_CURRENT];
    const char *hint = game.rescue_used ? ui_text("救援已用", "Rescue used") : "";
    if (game.teaching_left) hint = ui_text("短声跳　拖长伸爪", "Short jump · Long stretch");
    char delivered[32];
    if (!game_ready) hint = ui_text("麦克风准备中", "Mic warming up");
    else if (game.motion == MEOW_FALL) hint = game.retry_fall ? ui_text("抓住屋檐！", "Hold on!") : ui_text("掉下去啦", "You fell!");
    else if (last_game_frame < delivery_hint_until) {
        snprintf(delivered, sizeof delivered, ui_text("已送达 × %u", "Delivered x %u"), (unsigned)game.deliveries);
        hint = delivered;
    } else if (game.motion == MEOW_REACH || game.motion == MEOW_PULL) hint = ui_text("伸爪！", "Stretch!");
    else if (last_game_frame < fish_hint_until) hint = ui_text("鱼干到手！", "Fish collected!");
    else if (next->start - game.x / MEOW_UNIT < 112) {
        switch (next->kind) {
        case MEOW_BOX: hint = game.teaching_left ? ui_text("矮箱 · 短声", "Box · Short sound") : ui_text("矮箱", "Box"); break;
        case MEOW_GAP: hint = game.teaching_left ? ui_text("宽缝 · 拖长", "Gap · Hold sound") : ui_text("宽缝", "Gap"); break;
        case MEOW_AWNING: hint = ui_text("雨棚 · 短声捡鱼", "Awning · Jump for fish"); break;
        case MEOW_CART: hint = ui_text("推车 · 看准再跳", "Cart · Time your jump"); break;
        default: break;
        }
    }
    set_label(game_hint, hint);
    lv_color_t ink = color(game_voiced ? 0xffc078 : 0xffe3ad);
    if (lv_color_to_int(lv_obj_get_style_text_color(game_hint, 0)) != lv_color_to_int(ink))
        lv_obj_set_style_text_color(game_hint, ink, 0);
    update_game_stats();
    lv_obj_invalidate(game_view);
}

static void render_game(void)
{
    if (game_screen == GAME_COVER) {
        meow_game_reset(&game_paint, 0, true);
        game_paint.x = 182 * MEOW_UNIT;
        meow_view_bind(box(body, 16, 8, 208, 130, BG), &game_paint);
        centered(body, ui_text("喵喵快递", "Meow Express"), 144, &passport_game, 0xffe3ad);
        lv_obj_t *record = centered(body, "", 170, &passport_game, MUTED);
        if (notice) lv_label_set_text(record, notice);
        else lv_label_set_text_fmt(record, ui_text("最远纪录 %u m", "Best %u m"), (unsigned)game_best);
        lv_obj_t *start = rounded_box(body, 59, 200, 122, 29, 0xffb362, 8);
        lv_obj_center(label(start, ui_text("开始", "Start"), 0, 0, &passport_game, INK));
        centered(body, ui_text("长按确认返回", "Hold OK to go back"), 246, &passport_caption, MUTED);
        return;
    }

    lv_obj_set_style_bg_color(body, color(0x211b39), 0);
    label(body, ui_text("喵喵快递", "Meow Express"), 14, 14, &passport_game, 0xffe3ad);
    game_score = label(body, "", 100, 14, &passport_game, 0xffe3ad);
    lv_obj_set_width(game_score, 124);
    lv_obj_set_style_text_align(game_score, LV_TEXT_ALIGN_RIGHT, 0);
    game_view = box(body, 0, 40, WIDTH, 212, BG);
    game_paint = game;
    meow_view_bind(game_view, &game_paint);
    game_hint = label(body, "", 16, 258, &passport_game, 0xffe3ad);
    game_totals = label(body, "", 16, 281, &passport_game, 0xe8abc2);
    lv_obj_set_width(game_totals, 208);
    lv_label_set_long_mode(game_totals, LV_LABEL_LONG_DOT);
    centered(body, ui_text("长按确认返回", "Hold OK to go back"), 303, &passport_caption, 0xc9adc9);
    if (game_screen == GAME_PLAY) {
        update_game_view();
        return;
    }

    update_game_stats();
    if (game_screen == GAME_RESULT) {
        rounded_box(body, 20, 81, 200, 139, 0x302244, 10);
        centered(body, ui_text("配送结束", "Run complete"), 92, &passport_game, 0xffe3ad);
        lv_obj_t *distance = centered(body, "", 115, &passport_game, TEXT);
        lv_label_set_text_fmt(distance, ui_text("跑了 %u m", "Distance %u m"), (unsigned)meow_distance(&game));
        lv_obj_t *totals = centered(body, "", 138, &passport_game, TEXT);
        lv_label_set_text_fmt(totals, ui_text("鱼干 %u    送达 %u", "Fish %u    Deliveries %u"), (unsigned)game.fish, (unsigned)game.deliveries);
        lv_obj_t *record = centered(body, notice ? notice : "", 161, &passport_game, 0xe8abc2);
        if (!notice) lv_label_set_text_fmt(record, ui_text("最远纪录 %u m", "Best %u m"), (unsigned)game_best);
        centered(body, ui_text("确认重试", "OK to retry"), 188, &passport_game, 0xffb362);
    } else {
        bool paused = game_screen == GAME_PAUSED;
        rounded_box(body, 25, 108, 190, 73, 0x302244, 10);
        centered(body, paused ? ui_text("已暂停", "Paused") : ui_text("麦克风不可用", "Microphone unavailable"), 119, &passport_game, 0xffe3ad);
        centered(body, paused ? ui_text("确认继续", "OK to resume") : ui_text("确认重试", "OK to retry"), 148, &passport_game, 0xffb362);
    }
}

static void render_more(void)
{
    label(body, ui_text("更多", "More"), 16, 3, &passport_heading, TEXT);
    const char *const names[] = {ui_text("喵喵快递", "Meow Express"), ui_text("城市电台", "City Radio")};
    const char *const descriptions[] = {ui_text("声音跳跃，收集小鱼", "Jump and collect fish"),
                                      ui_text("按城市收听网络直播", "Listen to city stations")};
    for (unsigned i = 0; i < 2; ++i) {
        int y = 52 + 73 * i;
        focus_card(body, y, 62, more_screen == MORE_LIST && more_selection == i);
        if (i == 0) game_icon(body, 29, y + 22, ACCENT, SURFACE);
        else label(body, LV_SYMBOL_AUDIO, 30, y + 17, &lv_font_montserrat_20, ACCENT);
        label(body, names[i], 66, y + 11, &passport_radio, TEXT);
        label(body, descriptions[i], 66, y + 35, &passport_radio, MUTED);
    }
    centered(body, more_screen == MORE_LIST ? ui_text("上下选择，确认进入", "UP/DOWN select, OK open") :
             ui_text("确认打开功能列表", "OK to browse features"), 205, &passport_radio, TEXT);
    if (more_screen == MORE_LIST)
        centered(body, ui_text("长按确认返回", "Hold OK to go back"), 225, &passport_radio, MUTED);
    page_icons();
}

// 外部电台名按实际字库验证；罕见字或非法编码使用明确的频道编号。
static bool radio_name_supported(const char *text)
{
    for (uint32_t offset = 0; text[offset];) {
        uint32_t before = offset, cp = lv_text_encoded_next(text, &offset);
        lv_font_glyph_dsc_t glyph;
        if (offset <= before || cp < 32 || !lv_font_get_glyph_dsc(&passport_radio, &glyph, cp, 0) || glyph.is_placeholder)
            return false;
    }
    return true;
}

// 收藏星标直接绘制，轮廓与实心共用像素坐标，不依赖新增图标字库。
static void draw_favorite(lv_event_t *event)
{
    lv_obj_t *obj = lv_event_get_target_obj(event);
    lv_area_t area; lv_obj_get_coords(obj, &area);
    bool marked = (uintptr_t)lv_obj_get_user_data(lv_event_get_target_obj(event)) != 0;
    static const int8_t points[10][2] = {{8,0},{10,5},{16,6},{12,10},{13,16},{8,13},{3,16},{4,10},{0,6},{6,5}};
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_draw_line_dsc_t line; lv_draw_line_dsc_init(&line);
    line.color = color(marked ? 0xffcf66 : MUTED); line.width = 2;
    line.round_start = line.round_end = true;
    for (unsigned i = 0; i < 10; ++i) {
        unsigned next = (i + 1) % 10;
        line.p1 = (lv_point_precise_t){area.x1 + points[i][0], area.y1 + points[i][1]};
        line.p2 = (lv_point_precise_t){area.x1 + points[next][0], area.y1 + points[next][1]};
        if (marked) {
            lv_draw_triangle_dsc_t triangle; lv_draw_triangle_dsc_init(&triangle);
            triangle.color = line.color;
            triangle.p[0] = (lv_point_precise_t){area.x1 + 8, area.y1 + 8};
            triangle.p[1] = line.p1; triangle.p[2] = line.p2;
            lv_draw_triangle(layer, &triangle);
        }
        lv_draw_line(layer, &line);
    }
}

static lv_obj_t *favorite_icon(lv_obj_t *parent, int x, int y, bool marked)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj); lv_obj_set_pos(obj, x, y); lv_obj_set_size(obj, 18, 18);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_user_data(obj, (void *)(uintptr_t)marked);
    lv_obj_add_event_cb(obj, draw_favorite, LV_EVENT_DRAW_MAIN, NULL);
    return obj;
}

static const char *radio_player_hint(void)
{
    return notice && radio_notice_until ? notice : ui_text("长按上键收藏 · 下键菜单", "Hold UP save / DOWN menu");
}

static void render_radio_favorites(void)
{
    unsigned count = radio_display.favorite_count;
    if (!count) {
        favorite_icon(body, 111, 86, false);
        centered(body, ui_text("暂无收藏", "No favorites yet"), 126, &passport_radio, TEXT);
        centered(body, ui_text("播放时长按上键收藏", "Hold UP while listening to save"), 157, &passport_radio, MUTED);
    } else {
        if (radio_favorite_row >= count) radio_favorite_row = count - 1;
        lv_obj_t *list = settings_list(count, radio_favorite_row, &radio_favorite_scroll_y);
        // 列表复用一条临时记录，完整链接只供播放与存储使用。
        radio_favorite_t *item = malloc(sizeof *item);
        for (unsigned i = 0; i < count; ++i) {
            int y = i * SETTINGS_ROW_STEP - radio_favorite_scroll_y;
            if (y + SETTINGS_ROW_HEIGHT <= 0 || y >= SETTINGS_LIST_HEIGHT) continue;
            focus_card(list, y, SETTINGS_ROW_HEIGHT, i == radio_favorite_row);
            esp_err_t err = item ? radio_favorite_info(i, item) : ESP_ERR_NO_MEM;
            lv_obj_t *title = label(list, "", 30, y + 2, &passport_font, TEXT);
            if (err == ESP_OK && item->station.frequency)
                lv_label_set_text_fmt(title, "FM %u.%u", item->station.frequency / 10, item->station.frequency % 10);
            else lv_label_set_text_fmt(title, ui_text("收藏 %02u", "Favorite %02u"), i + 1);
            const char *name = err == ESP_OK && radio_name_supported(item->station.name) ? item->station.name :
                err == ESP_OK ? ui_text("网络电台", "Online radio") : ui_text("频道读取失败", "Couldn't load station");
            lv_obj_t *subtitle = label(list, name, 30, y + 24, &passport_radio, err == ESP_OK ? MUTED : LOW);
            lv_obj_set_width(subtitle, 164); lv_label_set_long_mode(subtitle, LV_LABEL_LONG_DOT);
            if (err == ESP_OK && name == item->station.name) lv_obj_add_flag(subtitle, LV_OBJ_FLAG_USER_1);
            if (radio_display.favorites_mode && radio_display.favorite && radio_display.selected == i)
                label(list, LV_SYMBOL_OK, 201, y + 14, &lv_font_montserrat_14, ACCENT);
        }
        free(item);
    }
    centered(body, ui_text("确认播放 · 长按确认返回", "OK plays / hold OK to go back"), 261, &passport_radio, MUTED);
}

static unsigned radio_target(void)
{
    if (radio_display.frequency) {
        int position = ((int)radio_display.frequency - 880) * 5;
        return position < 0 ? 0 : position > 1000 ? 1000 : position;
    }
    return radio_display.count > 1 ? radio_display.selected * 1000 / (radio_display.count - 1) : 500;
}

static void align_radio_star(void)
{
    lv_obj_update_layout(radio_station_label);
    const lv_font_t *font = lv_obj_get_style_text_font(radio_station_label, 0);
    const char *text = lv_label_get_text(radio_station_label);
    int top = INT_MAX, bottom = INT_MIN;
    // 按第一行实际字形的可见区域对齐，兼容中英文、字库回退与两行台名。
    // 星形绘制坐标为 0..16，可见中心为 8；18 px 控件盒并非文字的可见高度。
    for (uint32_t offset = 0, letter = 0; text[offset]; ++letter) {
        uint32_t cp = lv_text_encoded_next(text, &offset);
        lv_point_t position; lv_label_get_letter_pos(radio_station_label, letter, &position);
        if (position.y || cp == '\n') break;
        lv_font_glyph_dsc_t glyph;
        if (!lv_font_get_glyph_dsc(font, &glyph, cp, 0) || !glyph.box_h) continue;
        int baseline = font->line_height - font->base_line;
        int y = baseline - glyph.box_h - glyph.ofs_y;
        if (y < top) top = y;
        if (y + glyph.box_h - 1 > bottom) bottom = y + glyph.box_h - 1;
    }
    if (top <= bottom) lv_obj_set_y(radio_star, lv_obj_get_y(radio_station_label) + (top + bottom) / 2 - 8);
}

static void update_radio_text(void)
{
    if (radio_text_revision == radio_display.revision) return;
    radio_text_revision = radio_display.revision;
    bool english = passport_language() == PASSPORT_EN;
    char text[64];
    const char *place = radio_location_name(radio_display.location, english);
    const char *location = radio_display.favorites_mode ? ui_text("我的收藏", "My favorites") :
        *place && radio_name_supported(place) ? place : radio_city_name(radio_display.city, english);
    set_label(radio_place_label, location);
    if (!radio_display.favorites_mode && location == radio_display.location) lv_obj_add_flag(radio_place_label, LV_OBJ_FLAG_USER_1);
    else lv_obj_remove_flag(radio_place_label, LV_OBJ_FLAG_USER_1);
    if (radio_display.favorites_mode && !radio_display.favorite) snprintf(text, sizeof text, "-- / %02u", radio_display.count);
    else snprintf(text, sizeof text, "%02u / %02u", radio_display.count ? radio_display.selected + 1 : 0, radio_display.count);
    set_label(radio_count_label, text);
    if ((bool)(uintptr_t)lv_obj_get_user_data(radio_star) != radio_display.favorite) {
        lv_obj_set_user_data(radio_star, (void *)(uintptr_t)radio_display.favorite); lv_obj_invalidate(radio_star);
    }
    const lv_font_t *frequency_font = radio_display.frequency ? &lv_font_montserrat_28 : &passport_radio;
    if (lv_obj_get_style_text_font(radio_frequency_label, 0) != frequency_font)
        lv_obj_set_style_text_font(radio_frequency_label, frequency_font, 0);
    lv_obj_set_y(radio_frequency_label, radio_display.frequency ? 0 : 10);
    if (radio_display.frequency) {
        snprintf(text, sizeof text, "%u.%u", radio_display.frequency / 10, radio_display.frequency % 10);
        set_label(radio_frequency_label, text); lv_obj_remove_flag(radio_units_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        set_label(radio_frequency_label, ui_text("网络直播", "Online radio"));
        lv_obj_add_flag(radio_units_label, LV_OBJ_FLAG_HIDDEN);
    }
    bool original = radio_display.name[0] && radio_name_supported(radio_display.name);
    snprintf(text, sizeof text, ui_text("电台 %u", "Station %u"), radio_display.selected + 1);
    const char *station = original ? radio_display.name : text;
    if (strcmp(lv_label_get_text(radio_station_label), station)) {
        set_label(radio_station_label, station);
        align_radio_star();
    }
    if (original) lv_obj_add_flag(radio_station_label, LV_OBJ_FLAG_USER_1);
    else lv_obj_remove_flag(radio_station_label, LV_OBJ_FLAG_USER_1);
    static const char *const messages[][2] = {
        {"已暂停", "Paused"}, {"请连接 Wi-Fi", "Connect Wi-Fi"}, {"正在查找", "Finding stations"},
        {"正在缓冲", "Buffering"}, {"正在播放", "Playing"}, {"重新连接", "Reconnecting"}, {"连接失败", "Retrying"},
    };
    set_label(radio_play_label, radio_display.phase == RADIO_PLAYING ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    set_label(radio_status_label, messages[radio_display.phase][english]);
    snprintf(text, sizeof text, ui_text("音量 %u%%", "Vol %u%%"), radio_display.volume); set_label(radio_volume_label, text);
    set_label(radio_action_label, radio_display.wanted ? ui_text("上下换台 · 确认暂停", "UP/DOWN tune · OK pause") :
                                                     ui_text("上下换台 · 确认播放", "UP/DOWN tune · OK play"));
}

static void update_radio_view(int64_t now)
{
    if (radio_hint && radio_notice_until && now >= radio_notice_until) {
        radio_notice_until = 0;
        lv_label_set_text(radio_hint, radio_player_hint());
        lv_obj_set_style_text_color(radio_hint, color(MUTED), 0);
    }
    if (radio_hint) {
        set_label(radio_hint, radio_player_hint());
        lv_color_t ink = color(notice && radio_notice_until ? LOW : MUTED);
        if (!lv_color_eq(lv_obj_get_style_text_color(radio_hint, 0), ink))
            lv_obj_set_style_text_color(radio_hint, ink, 0);
    }
    if (!radio_visual || now < next_radio_frame) return;
    next_radio_frame = now + RADIO_FRAME_US;
    update_radio_text();
    radio_view_t previous = radio_paint;
    unsigned target = radio_target();
    if (target != radio_needle_target) {
        radio_needle_from = radio_paint.position; radio_needle_target = target; radio_needle_started = now;
    }
    // 以经过的时间完成 240 ms 平滑移动，单帧延迟不会拖长整段动画。
    int64_t elapsed = now - radio_needle_started;
    unsigned progress = elapsed >= 240000 ? 1000 : elapsed * 1000 / 240000;
    unsigned eased = 1000 - (1000 - progress) * (1000 - progress) / 1000;
    radio_paint.position = radio_needle_from + ((int)target - radio_needle_from) * (int)eased / 1000;
    radio_paint.playing = radio_display.phase == RADIO_PLAYING;
    for (unsigned i = 0; i < sizeof radio_paint.levels; ++i) {
        unsigned level = radio_display.levels[i];
        if (!radio_paint.playing) level = 0;
        else if (level < radio_paint.levels[i]) {
            unsigned decayed = radio_paint.levels[i] > 5 ? radio_paint.levels[i] - 5 : 0;
            if (level < decayed) level = decayed;
        }
        radio_paint.levels[i] = level;
    }
    radio_view_invalidate(radio_visual, &previous, &radio_paint);
    unsigned remaining = radio_display.timer_seconds ? radio_display.remaining_seconds : 0;
    if (radio_countdown && radio_last_seconds != remaining) {
        radio_last_seconds = remaining;
        if (radio_last_seconds) lv_label_set_text_fmt(radio_countdown, LV_SYMBOL_BELL " %02u:%02u",
            (unsigned)(radio_last_seconds / 60), (unsigned)(radio_last_seconds % 60));
        else lv_label_set_text(radio_countdown, "");
        if (radio_last_seconds) lv_obj_remove_flag(radio_countdown, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(radio_countdown, LV_OBJ_FLAG_HIDDEN);
    }
}

static void render_radio(void)
{
    radio_snapshot(&radio_display);
    if (radio_screen == RADIO_VOLUME) { render_editor(); back_hint(); return; }
    const char *title = radio_screen == RADIO_MENU ? ui_text("电台设置", "Radio settings") :
        radio_screen == RADIO_CITIES ? ui_text("选择城市", "Choose city") :
        radio_screen == RADIO_SCREEN ? ui_text("息屏设置", "Screen timeout") :
        radio_screen == RADIO_FAVORITES ? ui_text("我的收藏", "My favorites") :
        radio_screen == RADIO_TIMER ? ui_text("定时停止", "Sleep timer") : ui_text("城市电台", "City Radio");
    label(body, title, 16, 3, &passport_heading, TEXT);
    if (notice && radio_screen != RADIO_PLAYER)
        lv_obj_align(label(body, notice, 0, 0, &passport_radio, LOW), LV_ALIGN_TOP_RIGHT, -16, 8);
    if (radio_screen == RADIO_FAVORITES) { render_radio_favorites(); return; }
    if (radio_screen == RADIO_COVER) {
        centered(body, LV_SYMBOL_AUDIO, 68, &lv_font_montserrat_28, ACCENT);
        centered(body, ui_text("城市电台", "City Radio"), 111, &passport_radio, TEXT);
        centered(body, radio_city_name(radio_display.city, passport_language() == PASSPORT_EN), 141, &passport_radio, MUTED);
        lv_obj_t *start = rounded_box(body, 54, 185, 132, 34, ACCENT, 9);
        lv_obj_center(label(start, ui_text("确认进入", "OK to listen"), 0, 0, &passport_radio, INK));
        page_icons(); return;
    }
    if (radio_screen == RADIO_MENU) {
        const char *items[] = {ui_text("我的收藏", "My favorites"),
            radio_display.favorite ? ui_text("取消收藏", "Remove favorite") : ui_text("收藏当前台", "Save station"),
            ui_text("选择城市", "Choose city"), ui_text("电台音量", "Radio volume"),
            ui_text("息屏设置", "Screen timeout"), ui_text("定时停止", "Sleep timer"), ui_text("退出电台", "Exit radio")};
        const char *icons[] = {LV_SYMBOL_LIST, NULL, LV_SYMBOL_HOME, LV_SYMBOL_VOLUME_MID, LV_SYMBOL_EYE_OPEN, LV_SYMBOL_BELL, LV_SYMBOL_CLOSE};
        lv_obj_t *list = settings_list(RADIO_MENU_COUNT, radio_menu, &radio_menu_scroll_y);
        for (unsigned i = 0; i < RADIO_MENU_COUNT; ++i) {
            int y = i * SETTINGS_ROW_STEP - radio_menu_scroll_y;
            if (y + SETTINGS_ROW_HEIGHT <= 0 || y >= SETTINGS_LIST_HEIGHT) continue;
            bool active = radio_menu == i;
            focus_card(list, y, SETTINGS_ROW_HEIGHT, active);
            if (icons[i]) label(list, icons[i], 29, y + 14, &lv_font_montserrat_14, active ? ACCENT : MUTED);
            else favorite_icon(list, 27, y + 12, radio_display.favorite);
            label(list, items[i], 52, y + 12, &passport_font,
                i == RADIO_MENU_TOGGLE && !radio_display.can_favorite ? INACTIVE : TEXT);
            label(list, LV_SYMBOL_RIGHT, 202, y + 14, &lv_font_montserrat_14, active ? ACCENT : INACTIVE);
        }
        centered(body, ui_text("长按确认返回播放", "Hold OK to return"), 261, &passport_caption, MUTED); return;
    }
    if (radio_screen == RADIO_CITIES) {
        lv_obj_t *list = settings_list(RADIO_CITY_COUNT, radio_city_draft, &radio_city_scroll_y);
        for (unsigned city = 0; city < RADIO_CITY_COUNT; ++city) {
            int y = city * SETTINGS_ROW_STEP - radio_city_scroll_y;
            if (y + SETTINGS_ROW_HEIGHT <= 0 || y >= SETTINGS_LIST_HEIGHT) continue;
            focus_card(list, y, SETTINGS_ROW_HEIGHT, city == radio_city_draft);
            label(list, radio_city_name(city, passport_language() == PASSPORT_EN), 30, y + 12, &passport_font, TEXT);
            if (city == radio_display.city) label(list, LV_SYMBOL_OK, 196, y + 14, &lv_font_montserrat_14, ACCENT);
        }
        centered(body, ui_text("确认保存，长按取消", "OK saves, hold cancels"), 261, &passport_caption, MUTED); return;
    }
    if (radio_screen == RADIO_SCREEN || radio_screen == RADIO_TIMER) {
        bool screen = radio_screen == RADIO_SCREEN;
        const uint8_t *options = screen ? radio_screen_options : radio_timer_options;
        unsigned count = screen ? sizeof radio_screen_options : sizeof radio_timer_options;
        unsigned current = screen ? radio_display.screen_seconds : radio_display.timer_seconds / 60;
        lv_obj_t *list = settings_list(count, radio_option_draft, &radio_option_scroll_y);
        for (unsigned i = 0; i < count; ++i) {
            int y = i * SETTINGS_ROW_STEP - radio_option_scroll_y;
            if (y + SETTINGS_ROW_HEIGHT <= 0 || y >= SETTINGS_LIST_HEIGHT) continue;
            focus_card(list, y, SETTINGS_ROW_HEIGHT, radio_option_draft == i);
            lv_obj_t *option = label(list, "", 30, y + 12, &passport_font, TEXT);
            if (screen) lv_label_set_text(option, i == 0 ? ui_text("30 秒", "30 seconds") :
                i == 1 ? ui_text("1 分钟", "1 minute") : ui_text("跟随系统", "Follow system"));
            else if (!options[i]) lv_label_set_text(option, ui_text("关闭定时", "Off"));
            else lv_label_set_text_fmt(option, ui_text("%u 分钟", "%u minutes"), (unsigned)options[i]);
            if (options[i] == current) label(list, LV_SYMBOL_OK, 196, y + 14, &lv_font_montserrat_14, ACCENT);
        }
        centered(body, ui_text("确认保存，长按取消", "OK saves, hold cancels"), 261, &passport_caption, MUTED); return;
    }
    radio_place_label = label(body, "", 16, 36, &passport_radio, MUTED);
    lv_obj_set_width(radio_place_label, 140); lv_label_set_long_mode(radio_place_label, LV_LABEL_LONG_DOT);
    radio_count_label = label(body, "", 167, 36, &lv_font_montserrat_14, MUTED);
    radio_countdown = label(body, "", 168, 12, &lv_font_montserrat_14, ACCENT);
    radio_last_seconds = UINT32_MAX; radio_text_revision = UINT32_MAX;
    radio_visual = rounded_box(body, 16, 62, 208, 96, SURFACE, 12);
    radio_view_bind(radio_visual, &radio_paint);
    radio_frequency_label = label(radio_visual, "", 13, 0, &lv_font_montserrat_28, TEXT);
    radio_units_label = label(radio_visual, "FM / MHz", 112, 14, &lv_font_montserrat_14, MUTED);
    radio_star = favorite_icon(body, 16, 168, radio_display.favorite);
    radio_station_label = label(body, "", 40, 167, &passport_radio, TEXT);
    lv_obj_set_width(radio_station_label, 184); lv_obj_set_height(radio_station_label, 36);
    lv_label_set_long_mode(radio_station_label, LV_LABEL_LONG_DOT);
    // 图标和中英文状态共享基线。
    enum { STATUS_BASELINE = 222 };
    radio_play_label = label(body, "", 16, STATUS_BASELINE - (lv_font_montserrat_14.line_height - lv_font_montserrat_14.base_line), &lv_font_montserrat_14, ACCENT);
    int status_y = STATUS_BASELINE - (passport_radio.line_height - passport_radio.base_line);
    radio_status_label = label(body, "", 37, status_y, &passport_radio, ACCENT);
    lv_obj_set_width(radio_status_label, 108); lv_label_set_long_mode(radio_status_label, LV_LABEL_LONG_DOT);
    radio_volume_label = label(body, "", 151, status_y, &passport_radio, MUTED);
    radio_action_label = centered(body, "", 237, &passport_radio, TEXT);
    radio_hint = centered(body, radio_player_hint(), 258, &passport_radio, radio_notice_until ? LOW : MUTED);
    next_radio_frame = 0; update_radio_view(esp_timer_get_time());
}

static void rebuild(const web_status_t *web, passport_profile_t content, quota_snapshot_t quota, time_t now, int passkey)
{
    lv_obj_clean(body);
    radio_visual = radio_countdown = radio_hint = radio_star = NULL;
    editor_value = editor_progress = editor_saved_label = editor_icon = editor_hint = NULL;
    city_title = NULL;
    photo_counter = NULL;
    city_render.samples = 0;
    photo_render_started = 0;
    image_view = NULL;
    image_detached = false;
    bool photo = preferences.page == PHOTO;
    bool city_page = preferences.page == CITY;
    bool playing = preferences.page == GAME && game_screen != GAME_COVER;
    // 关于本机使用完整屏幕，为版本、发布时间和硬件规格留出段落间距。
    bool full = photo || city_page || playing;
    lv_obj_set_style_bg_color(body, color(BG), 0);
    if (photo || playing) lv_obj_add_flag(header, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(header, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(body, full ? 0 : HEADER_HEIGHT);
    lv_obj_set_height(body, full ? HEIGHT : HEIGHT - HEADER_HEIGHT);
    lv_obj_set_style_bg_opa(header, city_page ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(weekday_label, color(city_page ? TEXT : MUTED), 0);
    const uint8_t *pixels;
    switch (preferences.page) {
    case BADGE:
        displayed_badge = content.badge;
        pixels = asset_data(false, content.badge);
        if (pixels) {
            render_image_data(pixels, WIDTH, HEIGHT - HEADER_HEIGHT, BADGE_PIXELS, LV_COLOR_FORMAT_RGB565);
            // 112×176 版拥有固定右栏；更早的方形头像版保留原始整页布局。
            if (content.portrait) align_identity_text(pixels);
        }
        else {
            empty_state();
        }
        page_icons();
        break;
    case PHOTO: {
        uint8_t slot = selected_photo();
        displayed_photo = slot;
        pixels = asset_data(true, slot);
        size_t size = photo_asset_size(slot);
        if (pixels && size) {
            photo_render_bytes = size;
            photo_render_started = esp_timer_get_time();
            render_image_data(pixels, WIDTH, HEIGHT, size,
                              size == PHOTO_BYTES ? LV_COLOR_FORMAT_RGB565 : LV_COLOR_FORMAT_RAW);
            render_photo_counter();
        }
        else {
            rounded_box(body, 88, 108, 64, 64, SURFACE, 20);
            centered(body, LV_SYMBOL_IMAGE, 126, &lv_font_montserrat_28, ACCENT);
            centered(body, ui_text("添加照片", "Add photos"), 194, &passport_heading, TEXT);
            centered(body, ui_text("长按确认进入设置", "Hold OK for Settings"), 226, &passport_caption, MUTED);
        }
        break;
    }
    case QUOTA: render_quota(quota, now); break;
    case CITY: {
        const char *const names[PIXEL_SCENE_COUNT] = {
            [PIXEL_STREET] = ui_text("像\n素\n街\n角", "Pixel\nStreet"),
            [PIXEL_PARK] = ui_text("林\n间\n公\n园", "Forest\nPark"),
            [PIXEL_HARBOR] = ui_text("灯\n塔\n海\n湾", "Lighthouse\nBay"),
        };
        int64_t frame_at = esp_timer_get_time();
        pixel_city_init(&city, body, preferences.scene);
        lv_obj_move_foreground(header);
        if (frame_at < city_title_until) {
            bool english = passport_language() == PASSPORT_EN;
            int width = english ? 96 : 27;
            city_title = rounded_box(body, WIDTH - width - 16, HEADER_HEIGHT + 9, width, english ? 44 : 80, BG, 10);
            lv_obj_set_style_bg_opa(city_title, LV_OPA_90, 0);
            lv_obj_center(label(city_title, names[preferences.scene], 0, 0, &passport_caption, TEXT));
        }
        city_render.samples = 50;
        city_render.total_us = city_render.peak_us = 0;
        city_render.skip_first = true;
        next_city_frame = frame_at;
        update_city_frame(now, frame_at);
        break;
    }
    case GAME: if (more_screen == MORE_GAME) render_game(); else render_more(); break;
    case RADIO: render_radio(); break;
    case SETTINGS: render_settings(web, passkey); break;
    }
}

static void init_screen(void)
{
    root = lv_screen_active();
    // 页面使用显式样式，避免新控件先应用默认主题，再被覆盖或清除。
    lv_display_set_theme(lv_obj_get_display(root), NULL);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(root, color(BG), 0);
    header = box(root, 0, 0, WIDTH, HEADER_HEIGHT, BG);
    // 保持字号和基线，固定列宽容纳最宽的时间及英文星期；收紧间距腾出月日。
    clock_label = label(header, "", 8, 0, &lv_font_montserrat_20, TEXT);
    date_label = label(header, "", 70, 0, &passport_caption, MUTED);
    weekday_label = label(header, "", 111, 0, &passport_caption, MUTED);
    wifi_icon = label(header, LV_SYMBOL_WIFI, 143, 0, &lv_font_montserrat_14, INACTIVE);
    bluetooth_icon = label(header, LV_SYMBOL_BLUETOOTH, 163, 0, &lv_font_montserrat_14, INACTIVE);
    battery_label = label(header, "", 177, 0, &lv_font_montserrat_14, TEXT);
    battery_icon = label(header, LV_SYMBOL_BATTERY_EMPTY, 214, 0, &lv_font_montserrat_14, TEXT);
    lv_obj_t *items[] = {clock_label, date_label, weekday_label, wifi_icon, bluetooth_icon, battery_label, battery_icon};
    for (size_t i = 0; i < sizeof items / sizeof items[0]; ++i) {
        const lv_font_t *font = lv_obj_get_style_text_font(items[i], 0);
        // 数字、汉字和图标按字体基线对齐，避免不同字框高度造成上下漂移。
        lv_obj_set_y(items[i], 26 - (font->line_height - font->base_line));
    }
    body = box(root, 0, HEADER_HEIGHT, WIDTH, HEIGHT - HEADER_HEIGHT, BG);
}

static esp_err_t persist(unsigned mask)
{
    esp_err_t err = update_preferences(mask, &preferences);
    preferences = preferences_snapshot();
    if (err != ESP_OK) {
        ESP_LOGE("passport", "Settings save: %s", esp_err_to_name(err));
        notice = ui_text("保存失败", "Save failed");
    }
    if (err == ESP_OK && (mask & PREF_BRIGHTNESS) && !dark) bsp_display_backlight(preferences.brightness);
    if (err == ESP_OK && (mask & PREF_VOLUME)) music_set_volume(preferences.volume);
    return err;
}

static void open_editor(int setting)
{
    notice = NULL;
    editing = setting;
    edit_pending = false; edit_save_deadline = 0;
    switch (setting) {
    case LANGUAGE: edit_draft = passport_language(); break;
    case WIFI_POWER: edit_draft = network_enabled(); break;
    case BLE_POWER: edit_draft = quota_ble_enabled(); break;
    case TASK_CHIME_ENABLE: edit_draft = music_completion_enabled(); break;
    case TASK_CHIME_VOLUME:
        edit_saved = music_completion_volume();
        edit_draft = edit_saved == MUSIC_VOLUME_FOLLOW ? music_volume() : edit_saved;
        return;
    case BRIGHTNESS: edit_draft = preferences.brightness; break;
    case VOLUME: edit_draft = preferences.volume; break;
    case RADIO_LEVEL: edit_draft = radio_volume(); break;
    case POWER_MODE: edit_draft = preferences.power_mode; break;
    case DEEP_SLEEP_SETTING:
        for (size_t i = 0; i < sizeof deep_sleep_options / sizeof deep_sleep_options[0]; ++i)
            if (deep_sleep_options[i] == preferences.deep_sleep_seconds) edit_draft = i;
        break;
    case MUSIC_ENABLED_SETTING: edit_draft = music_status().enabled; break;
    case MUSIC_SELECTION_SETTING: edit_draft = music_status().selection; break;
    case SLEEP:
        for (size_t i = 0; i < sizeof sleep_options / sizeof sleep_options[0]; ++i)
            if (sleep_options[i] == preferences.sleep_seconds) edit_draft = i;
        break;
    }
    edit_saved = edit_draft;
}

static esp_err_t save_editor(void)
{
    if (edit_draft == edit_saved) return ESP_OK;
    switch (editing) {
    case LANGUAGE: return save_language(edit_draft);
    case WIFI_POWER: return network_set_enabled(edit_draft);
    case BLE_POWER: return quota_ble_set_enabled(edit_draft);
    case TASK_CHIME_ENABLE: return music_set_completion_enabled(edit_draft);
    case TASK_CHIME_VOLUME: return music_set_completion_volume(edit_draft);
    case BRIGHTNESS:
        preferences.brightness = edit_draft;
        return persist(PREF_BRIGHTNESS);
    case VOLUME: {
        preferences.volume = edit_draft;
        return persist(PREF_VOLUME);
    }
    case RADIO_LEVEL: return radio_set_volume(edit_draft);
    case SLEEP:
        preferences.sleep_seconds = sleep_options[edit_draft];
        return persist(PREF_SLEEP);
    case DEEP_SLEEP_SETTING:
        preferences.deep_sleep_seconds = deep_sleep_options[edit_draft];
        return persist(PREF_DEEP_SLEEP);
    case POWER_MODE:
        preferences.power_mode = edit_draft;
        return persist(PREF_POWER);
    case MUSIC_ENABLED_SETTING: return music_toggle();
    case MUSIC_SELECTION_SETTING: return music_select(edit_draft);
    default: return ESP_ERR_INVALID_ARG;
    }
}

static void adjust_live_editor(uint8_t key)
{
    int previous = edit_draft, low = editing == BRIGHTNESS ? 10 : 0;
    edit_draft += key == BSP_BTN_UP ? 10 : -10;
    if (edit_draft < low) edit_draft = low;
    if (edit_draft > 100) edit_draft = 100;
    if (edit_draft == previous) return;
    notice = NULL;
    switch (editing) {
    case BRIGHTNESS: if (!dark) bsp_display_backlight(edit_draft); break;
    case VOLUME: music_set_volume(edit_draft); music_volume_sample(); break;
    case RADIO_LEVEL: radio_apply_volume(edit_draft); break;
    case TASK_CHIME_VOLUME:
        music_apply_completion_volume(edit_draft);
        if (!edit_draft) music_stop();
        else {
            esp_err_t err = music_preview_completion();
            if (err != ESP_OK) ESP_LOGW("passport", "Preview alert volume: %s", esp_err_to_name(err));
        }
        break;
    }
    edit_pending = edit_draft != edit_saved;
    edit_save_deadline = edit_pending ? esp_timer_get_time() + 600000 : 0;
}

static esp_err_t flush_live_editor(void)
{
    if (!live_editor(editing) || !edit_pending) return ESP_OK;
    esp_err_t err = save_editor();
    if (err == ESP_OK) {
        edit_saved = edit_draft; edit_pending = false; edit_save_deadline = 0; notice = NULL;
    } else {
        ESP_LOGE("passport", "Save live setting %d: %s", editing, esp_err_to_name(err));
        notice = ui_text("保存失败", "Save failed");
        edit_save_deadline = esp_timer_get_time() + 1000000;
    }
    return err;
}

static void poll_live_editor(int64_t now)
{
    if (live_editor(editing) && edit_pending && edit_save_deadline && now >= edit_save_deadline)
        (void)flush_live_editor();
}

static void preview_selected_melody(void)
{
    // 试听由上下键切换触发，和保存、页面重绘分开。
    esp_err_t err = music_preview_selection(edit_draft);
    if (err == ESP_ERR_NOT_ALLOWED) notice = ui_text("当前已静音", "Sound is muted");
    else if (err != ESP_OK) {
        ESP_LOGE("passport", "Preview melody %d: %s", edit_draft, esp_err_to_name(err));
        notice = ui_text("音乐设置失败", "Music setup failed");
    }
}

static void activate_setting(int setting)
{
    open_editor(setting);
    // 二选一直接切换；数值进入实时调整页，多档选项确认后应用。
    if (live_editor(setting) || edit_count(setting) != 2) return;
    edit_draft = !edit_saved;
    esp_err_t err = save_editor();
    editing = -1;
    if (err != ESP_OK) {
        ESP_LOGE("passport", "Toggle setting %d: %s", setting, esp_err_to_name(err));
        notice = ui_text("保存失败", "Save failed");
    }
}

static void close_detail(void)
{
    if (web_visible) web_close();
    if (pairing_visible) quota_end_pairing();
    music_stop();
    web_visible = pairing_visible = storage_visible = false;
    sound_panel = SOUND_NONE;
    bluetooth_visible = power_visible = about_visible = false;
    maintenance_action = 0;
    editing = -1;
    config_deadline = 0;
}

static void handle_sound_panel(uint8_t key)
{
    bool chime = sound_panel == SOUND_CHIME;
    int count = chime ? CHIME_MENU_COUNT : MUSIC_MENU_COUNT;
    if (key != BSP_BTN_OK) {
        music_menu = (music_menu + (key == BSP_BTN_UP ? count - 1 : 1)) % count;
        return;
    }

    esp_err_t err = ESP_OK;
    if (chime) {
        switch (music_menu) {
        case CHIME_ENABLE: activate_setting(TASK_CHIME_ENABLE); break;
        case CHIME_FOLLOW:
            err = music_set_completion_volume(music_completion_volume() == MUSIC_VOLUME_FOLLOW ?
                                              music_volume() : MUSIC_VOLUME_FOLLOW);
            break;
        case CHIME_LEVEL: open_editor(TASK_CHIME_VOLUME); break;
        case CHIME_PREVIEW: err = music_preview_completion(); break;
        }
    } else {
        if (music_menu == MUSIC_ENABLE) activate_setting(MUSIC_ENABLED_SETTING);
        else if (music_menu == MUSIC_MELODY) activate_setting(MUSIC_SELECTION_SETTING);
        else if (music_menu == MUSIC_PREVIEW) err = music_preview_current();
    }
    if (err != ESP_OK) notice = err == ESP_ERR_NOT_ALLOWED ? ui_text("当前已静音", "Sound is muted") : ui_text("音乐设置失败", "Music setup failed");
}

static void return_to_more(void)
{
    if (preferences.page == RADIO) radio_enable(false);
    preferences.page = GAME;
    more_screen = MORE_LIST;
    game_screen = GAME_COVER;
    dirty = true;
    persist(PREF_PAGE);
}

static bool handle_more(uint8_t key)
{
    if (more_screen == MORE_GAME) {
        if (game_screen == GAME_COVER && key != BSP_BTN_OK) { return_to_more(); return true; }
        return false;
    }
    if (key == 3) {
        if (more_screen == MORE_COVER) return false;
        more_screen = MORE_COVER;
    } else if (key == BSP_BTN_OK) {
        if (more_screen == MORE_COVER) more_screen = MORE_LIST;
        else if (more_selection == 0) { more_screen = MORE_GAME; game_screen = GAME_COVER; }
        else {
            preferences.page = RADIO; radio_screen = RADIO_PLAYER;
            radio_enable(true); radio_toggle(); persist(PREF_PAGE);
        }
    } else if (more_screen == MORE_LIST) more_selection = (more_selection + 1) % 2;
    else return false;
    dirty = true;
    return true;
}

static void toggle_radio_favorite(void)
{
    radio_snapshot(&radio_display);
    bool removing = radio_display.favorite;
    esp_err_t err = radio_toggle_favorite();
    if (err == ESP_OK) notice = removing ? ui_text("已取消收藏", "Favorite removed") : ui_text("已收藏", "Station saved");
    else if (err == RADIO_FAVORITES_FULL) notice = ui_text("收藏已满（10 个）", "Favorites full (10)");
    else if (err == ESP_ERR_NOT_FOUND) notice = ui_text("请先选择频道", "Choose a station first");
    else { ESP_LOGE("radio", "Toggle favorite: %s", esp_err_to_name(err)); notice = ui_text("收藏保存失败", "Couldn't save favorite"); }
    radio_notice_until = esp_timer_get_time() + 1600000;
    radio_screen = RADIO_PLAYER;
}

static bool handle_radio(uint8_t key)
{
    uint8_t previous_screen = radio_screen;
    if (radio_screen == RADIO_COVER) {
        if (key != BSP_BTN_OK) { return_to_more(); return true; }
        radio_screen = RADIO_PLAYER; radio_enable(true); radio_toggle();
    } else if (radio_screen == RADIO_PLAYER) {
        if (key == KEY_BACK) { radio_screen = RADIO_COVER; return_to_more(); }
        else if (key == KEY_RADIO_FAVORITE) toggle_radio_favorite();
        else if (key == KEY_RADIO_MENU) { radio_screen = RADIO_MENU; radio_menu = RADIO_MENU_FAVORITES; }
        else if (key == BSP_BTN_OK) radio_toggle();
        else radio_select(key == BSP_BTN_UP ? -1 : 1);
    } else if (radio_screen == RADIO_MENU) {
        if (key == 3) radio_screen = RADIO_PLAYER;
        else if (key != BSP_BTN_OK) radio_menu = (radio_menu + (key == BSP_BTN_UP ? RADIO_MENU_COUNT - 1 : 1)) % RADIO_MENU_COUNT;
        else if (radio_menu == RADIO_MENU_FAVORITES) {
            radio_snapshot(&radio_display);
            radio_favorite_row = radio_display.favorites_mode ? radio_display.selected : 0;
            radio_screen = RADIO_FAVORITES;
        }
        else if (radio_menu == RADIO_MENU_TOGGLE) toggle_radio_favorite();
        else if (radio_menu == RADIO_MENU_CITY) { radio_snapshot(&radio_display); radio_city_draft = radio_display.city; radio_screen = RADIO_CITIES; }
        else if (radio_menu == RADIO_MENU_VOLUME) { open_editor(RADIO_LEVEL); radio_screen = RADIO_VOLUME; }
        else if (radio_menu == RADIO_MENU_SCREEN) {
            radio_snapshot(&radio_display); radio_option_draft = radio_display.screen_seconds == 30 ? 0 : radio_display.screen_seconds == 60 ? 1 : 2;
            radio_screen = RADIO_SCREEN;
        } else if (radio_menu == RADIO_MENU_TIMER) {
            radio_snapshot(&radio_display); radio_option_draft = 0;
            for (unsigned i = 0; i < sizeof radio_timer_options; ++i)
                if (radio_timer_options[i] == radio_display.timer_seconds / 60) radio_option_draft = i;
            radio_screen = RADIO_TIMER;
        } else { radio_screen = RADIO_COVER; return_to_more(); }
    } else if (radio_screen == RADIO_FAVORITES) {
        if (key == KEY_BACK) radio_screen = RADIO_MENU;
        else {
            radio_snapshot(&radio_display);
            unsigned count = radio_display.favorite_count;
            if (count && key == BSP_BTN_OK) {
                esp_err_t err = radio_play_favorite(radio_favorite_row);
                if (err == ESP_OK) radio_screen = RADIO_PLAYER;
                else { ESP_LOGE("radio", "Play favorite: %s", esp_err_to_name(err)); notice = ui_text("读取失败", "Load failed"); }
            } else if (count) radio_favorite_row = (radio_favorite_row + count + (key == BSP_BTN_UP ? -1 : 1)) % count;
        }
    } else if (radio_screen == RADIO_CITIES) {
        if (key == 3) radio_screen = RADIO_MENU;
        else if (key != BSP_BTN_OK) radio_city_draft = (radio_city_draft + (key == BSP_BTN_UP ? RADIO_CITY_COUNT - 1 : 1)) % RADIO_CITY_COUNT;
        else {
            esp_err_t error = radio_choose_city(radio_city_draft);
            if (error == ESP_OK) radio_screen = RADIO_PLAYER;
            else { ESP_LOGE("radio", "Save city: %s", esp_err_to_name(error)); notice = ui_text("保存失败", "Save failed"); }
        }
    } else if (radio_screen == RADIO_SCREEN || radio_screen == RADIO_TIMER) {
        bool screen = radio_screen == RADIO_SCREEN;
        unsigned count = screen ? sizeof radio_screen_options : sizeof radio_timer_options;
        if (key == 3) radio_screen = RADIO_MENU;
        else if (key != BSP_BTN_OK) radio_option_draft = (radio_option_draft + (key == BSP_BTN_UP ? count - 1 : 1)) % count;
        else {
            esp_err_t error = screen ? radio_set_screen_timeout(radio_screen_options[radio_option_draft]) : radio_set_timer(radio_timer_options[radio_option_draft] * 60);
            if (error == ESP_OK) radio_screen = RADIO_MENU;
            else { ESP_LOGE("radio", "Save playback option: %s", esp_err_to_name(error)); notice = ui_text("保存失败", "Save failed"); }
        }
    } else {
        if (key == 3 || key == BSP_BTN_OK) {
            esp_err_t error = flush_live_editor();
            if (error == ESP_OK) { editing = -1; radio_screen = RADIO_MENU; }
            else { ESP_LOGE("radio", "Save volume: %s", esp_err_to_name(error)); notice = ui_text("保存失败", "Save failed"); }
        } else adjust_live_editor(key);
    }
    if (previous_screen != radio_screen || (radio_screen != RADIO_PLAYER && radio_screen != RADIO_VOLUME)) dirty = true;
    return true;
}

// 电台覆盖值仅参与当前页面的空闲决策，系统偏好保持独立。
static passport_preferences_t idle_preferences(void)
{
    passport_preferences_t value = preferences;
    if (value.page == RADIO && radio_display.screen_seconds) value.sleep_seconds = radio_display.screen_seconds;
    return value;
}

static void handle_button(uint8_t key, int64_t now)
{
    last_input = now;
    if (preferences.page != PHOTO || key != BSP_BTN_OK) photo_counter_until = 0;
    if (dark) {
        dark = power_display(true, preferences.brightness) != ESP_OK;
        return;
    }
    // 上下键的长按只属于电台播放页，其他页面不把它误判为短按换项。
    if ((key == KEY_RADIO_FAVORITE || key == KEY_RADIO_MENU) &&
        (preferences.page != RADIO || radio_screen != RADIO_PLAYER)) return;
    notice = NULL;
    radio_notice_until = 0;
    if (preferences.page == RADIO && handle_radio(key)) return;
    if (preferences.page == GAME && handle_more(key)) return;
    if (preferences.page == GAME) {
        if (game_screen != GAME_COVER) {
            if (key == 3) {
                stop_game(GAME_COVER);
                save_game_record();
            } else if (key == BSP_BTN_OK) {
                if (game_screen == GAME_PLAY) stop_game(GAME_PAUSED);
                else start_game(game_screen == GAME_RESULT, now);
            }
            return;
        }
        if (key == BSP_BTN_OK) {
            start_game(true, now);
            return;
        }
    }
    if (key == 3) {
        dirty = true;
        // 长按统一进入设置，或从设置逐级返回。
        if (preferences.page == SETTINGS) {
            if (editing >= 0) {
                if (live_editor(editing) && flush_live_editor() != ESP_OK) return;
                if (editing == MUSIC_SELECTION_SETTING) music_stop();
                editing = -1;
                return;
            }
            if (bluetooth_visible && maintenance_action) { maintenance_action = 0; return; }
            if (bluetooth_visible && pairing_visible) { quota_end_pairing(); pairing_visible = false; config_deadline = 0; return; }
            if (web_visible || pairing_visible || sound_panel || storage_visible || maintenance_action || bluetooth_visible || power_visible || about_visible) {
                close_detail();
                return;
            }
            if (settings_group) {
                selection = settings_group;
                settings_group = 0;
                return;
            }
            preferences.page = preferences.return_page;
        } else {
            music_stop();
            city_title_until = 0;
            preferences.return_page = preferences.page;
            preferences.page = SETTINGS;
        }
        persist(PREF_PAGE);
        return;
    }
    if (preferences.page != SETTINGS) {
        if (key == BSP_BTN_OK && preferences.page == CITY) {
            dirty = true;
            preferences.scene = (preferences.scene + 1) % PIXEL_SCENE_COUNT;
            city_title_until = persist(PREF_SCENE) == ESP_OK ? now + 2000000 : 0;
        } else if (key == BSP_BTN_OK && preferences.page == QUOTA) {
            dirty = true;
            preferences.quota_focus = !preferences.quota_focus;
            persist(PREF_QUOTA_VIEW);
        } else if (key == BSP_BTN_OK && preferences.page == PHOTO) {
            esp_err_t err = select_next_photo();
            if (err == ESP_OK) photo_counter_until = now + 1800000;
            else if (err != ESP_ERR_NOT_FOUND) ESP_LOGE("passport", "Save photo selection: %s", esp_err_to_name(err));
        } else if (key < BSP_BTN_OK) {
            dirty = true;
            music_stop();
            city_title_until = 0;
            const unsigned count = sizeof(display_pages) / sizeof(*display_pages);
            unsigned index = 0;
            while (index + 1 < count && display_pages[index] != preferences.page) ++index;
            more_screen = MORE_COVER;
            preferences.page = display_pages[(index + (key == BSP_BTN_UP ? count - 1 : 1)) % count];
            persist(PREF_PAGE);
        }
        return;
    }
    if (editing >= 0) {
        if (key == BSP_BTN_OK) {
            esp_err_t err = live_editor(editing) ? flush_live_editor() : save_editor();
            if (err == ESP_OK) {
                if (editing == MUSIC_SELECTION_SETTING) music_stop();
                editing = -1; notice = ui_text("已保存", "Saved");
            }
            else { ESP_LOGE("passport", "Apply setting %d: %s", editing, esp_err_to_name(err)); notice = ui_text("保存失败", "Save failed"); }
            dirty = true;
        } else if (live_editor(editing)) {
            adjust_live_editor(key);
        } else {
            dirty = true;
            int count = edit_count(editing);
            edit_draft = (edit_draft + (key == BSP_BTN_UP ? count - 1 : 1)) % count;
            if (editing == MUSIC_SELECTION_SETTING) preview_selected_melody();
        }
        return;
    }
    dirty = true;
    if (maintenance_action) {
        if (key != BSP_BTN_OK) confirm_selected = !confirm_selected;
        else if (!confirm_selected) { if (bluetooth_visible) maintenance_action = 0; else close_detail(); }
        else {
            uint8_t action = maintenance_action;
            esp_err_t err = schedule_maintenance(action);
            if (err == ESP_OK) { close_detail(); esp_restart(); }
            ESP_LOGE("passport", "Schedule maintenance: %s", esp_err_to_name(err));
            notice = ui_text("操作失败，请重试", "Try again");
        }
        return;
    }
    if (sound_panel) {
        handle_sound_panel(key);
        return;
    }
    if (web_visible) {
        if (key == BSP_BTN_OK) return;
        if (network_hotspot_active()) web_join_qr = !web_join_qr;
        else {
            esp_err_t err = web_open(true);
            web_join_qr = true;
            if (err != ESP_OK) { close_detail(); notice = ui_text("热点启动失败", "Hotspot failed to start"); }
        }
        return;
    }
    if (pairing_visible || storage_visible || about_visible) {
        return;
    }
    if (bluetooth_visible) {
        if (key != BSP_BTN_OK) bluetooth_menu = (bluetooth_menu + (key == BSP_BTN_UP ? 2 : 1)) % 3;
        else if (bluetooth_menu == 0) activate_setting(BLE_POWER);
        else if (bluetooth_menu == 1) {
            if (!quota_ble_enabled()) notice = ui_text("请先开启蓝牙", "Turn on Bluetooth first");
            else { quota_pair(); pairing_visible = true; config_deadline = now + 120000000; }
        } else { maintenance_action = MAINTENANCE_FORGET_MAC; confirm_selected = false; }
        return;
    }
    if (power_visible) {
        if (key != BSP_BTN_OK) power_menu = !power_menu;
        else activate_setting(power_menu ? DEEP_SLEEP_SETTING : POWER_MODE);
        return;
    }
    if (key != BSP_BTN_OK) {
        int count = settings_group ? settings_counts[settings_group - 1] : SETTINGS_HOME_COUNT;
        selection = (selection + (key == BSP_BTN_UP ? count - 1 : 1)) % count;
        return;
    }

    if (!settings_group) {
        if (selection == 0) { storage_visible = true; return; }
        if (selection == SETTINGS_HOME_COUNT - 1) { about_visible = true; return; }
        settings_group = selection;
        selection = 0;
        settings_scroll_y = 0;
        return;
    }
    uint8_t menu = settings_items[settings_group - 1][selection];

    switch (menu) {
    case LANGUAGE:
        open_editor(menu);
        break;
    case WIFI_POWER:
    case BLE_POWER:
    case BRIGHTNESS:
    case VOLUME:
    case SLEEP:
        activate_setting(menu);
        break;
    case WEB_SETUP:
        if (web_open(false) == ESP_OK) {
            web_visible = true;
            web_join_qr = network_hotspot_active();
        } else notice = ui_text("设备配置启动失败", "Couldn't open setup");
        break;
    case PAIR:
        bluetooth_visible = true;
        bluetooth_menu = 0;
        break;
    case POWER_MODE:
        power_visible = true;
        power_menu = 0;
        break;
    case ABOUT:
        about_visible = true;
        break;
    case BOOT_MUSIC:
    case TASK_CHIME:
        sound_panel = menu == BOOT_MUSIC ? SOUND_BOOT : SOUND_CHIME;
        music_menu = MUSIC_ENABLE;
        break;
    case FORGET_MAC:
    case RESET:
        maintenance_action = menu == RESET ? MAINTENANCE_RESET : MAINTENANCE_FORGET_MAC;
        confirm_selected = false;
        break;
    }
}

static void button_event(bsp_btn_t button, bsp_btn_ev_t event, void *arg)
{
    // BSP callbacks are serialized by the button timer. React to a debounced
    // release immediately since the UI has no double-click actions.
    static bool held_long[BSP_BTN_COUNT];
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&input_lock);
    bool ignored = ignore_wake_key || now < ignore_keys_until;
    if (ignore_wake_key && event == BSP_BTN_RELEASE) {
        ignore_wake_key = false;
        ignore_keys_until = now + 300000;
    }
    portEXIT_CRITICAL(&input_lock);
    if (event == BSP_BTN_PRESS) {
        held_long[button] = false;
    } else if (event == BSP_BTN_LONG) {
        if (held_long[button]) return;
        held_long[button] = true;
        if (!ignored) {
            uint8_t key = button == BSP_BTN_OK ? KEY_BACK : button == BSP_BTN_UP ? KEY_RADIO_FAVORITE : KEY_RADIO_MENU;
            xQueueSend(buttons, &key, 0);
        }
    } else if (event == BSP_BTN_RELEASE && !ignored && !held_long[button]) {
        uint8_t key = button;
        xQueueSend(buttons, &key, 0);
    }
}

static void display_log(lv_log_level_t level, const char *message)
{
    // LVGL 默认未接日志输出；保留解码/绘制失败，便于定位偶发二维码白块。
    if (level == LV_LOG_LEVEL_WARN || level == LV_LOG_LEVEL_ERROR) ESP_LOGW("lvgl", "%s", message);
}

static void log_runtime_budget(bool input)
{
    static unsigned lowest = UINT_MAX;
    if (!input && lowest != UINT_MAX) return;
    // ESP-IDF 的高水位单位为字节；仅在新的最低值出现时输出，保留真实设备证据。
    unsigned remaining = uxTaskGetStackHighWaterMark(NULL);
    if (remaining < lowest) {
        lowest = remaining;
        ESP_LOGI("passport", "Main stack minimum=%u bytes, heap=%u largest=%u", remaining,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
}




void app_main(void)
{
    ESP_ERROR_CHECK(storage_init());
    ESP_ERROR_CHECK(firmware_update_init());
    passport_language_t displayed_language = passport_language();
    preferences = preferences_snapshot();
    game_best = load_meow_best();
    // 首个无尽版在 35 米左右过完教学；旧纪录达到 36 米就已通过。
    game_tutorial_done = load_meow_tutorial() || game_best >= 36;
    power_init();
    ESP_ERROR_CHECK(bsp_display_init());
    lv_display_t *display = bsp_lvgl_init();
    assert(display);
    lv_log_register_print_cb(display_log);
    ESP_ERROR_CHECK(music_init(preferences.volume));
    esp_err_t radio_error = radio_init();
    if (radio_error != ESP_OK) ESP_LOGE("radio", "Radio settings: %s", esp_err_to_name(radio_error));
    buttons = xQueueCreate(8, sizeof(uint8_t));
    assert(buttons);
    ignore_wake_key = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO;
    ESP_ERROR_CHECK(bsp_button_init(button_event, NULL));
    if (ignore_wake_key && bsp_button_read_mv() >= BSP_BTN_MV_RELEASED_MIN) {
        portENTER_CRITICAL(&input_lock);
        ignore_wake_key = false;
        ignore_keys_until = esp_timer_get_time() + 300000;
        portEXIT_CRITICAL(&input_lock);
    }
    web_init();
    quota_ble_init();
    assert(bsp_lvgl_lock(0));
    ESP_ERROR_CHECK(pixel_city_install_decoder() ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(photo_jpeg_install_decoder() ? ESP_OK : ESP_ERR_NOT_FOUND);
    init_screen();
    lv_display_add_event_cb(display, photo_render_ready, LV_EVENT_REFR_READY, NULL);
    lv_display_add_event_cb(display, city_render_event, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(display, city_render_event, LV_EVENT_RENDER_READY, NULL);
    web_status_t initial_web = web_status();
    update_header(&initial_web, time(NULL));
    rebuild(&initial_web, profile_snapshot(), quota_snapshot(), time(NULL), quota_passkey());
    // 默认白色 LVGL 屏幕及初始化过程始终灭背光，首帧传完后一次点亮。
    lv_refr_now(display);
    ESP_ERROR_CHECK(bsp_display_present(preferences.brightness));
    bsp_lvgl_unlock();
    ESP_ERROR_CHECK(firmware_update_confirm_boot());
    last_input = esp_timer_get_time();
    time_t last_minute = -1;
    uint32_t last_quota = 0;
    int last_passkey = -2;
    bool last_connected = false, last_web_client = false, last_paired = false;
    boot_music_status_t last_music = music_status();
    bool boot_music_pending = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_UNDEFINED;
    int64_t last_chime = 0;
    char last_url[sizeof ((web_status_t *)0)->url] = {0};
    for (;;) {
        uint8_t key;
        unsigned wait_ms = 200;
        if (preferences.page == CITY && !dark) {
            const int64_t remaining = next_city_frame - esp_timer_get_time();
            wait_ms = remaining > 0 ? (remaining + 999) / 1000 : 0;
        }
        if (preferences.page == GAME && game_screen == GAME_PLAY && !dark) {
            int64_t remaining = last_game_frame + GAME_FRAME_US - esp_timer_get_time();
            wait_ms = remaining > 0 ? (remaining + 999) / 1000 : 0;
        }
        if (preferences.page == RADIO && radio_screen == RADIO_PLAYER && !dark && radio_visual &&
            (radio_display.phase == RADIO_PLAYING || radio_paint.position != radio_target())) {
            int64_t remaining = next_radio_frame - esp_timer_get_time();
            wait_ms = remaining > 0 ? (remaining + 999) / 1000 : 0;
        }
        bool pressed = xQueueReceive(buttons, &key, pdMS_TO_TICKS(wait_ms));
        int64_t now = esp_timer_get_time();
        passport_preferences_t updated = preferences_snapshot();
        bool brightness_changed = updated.brightness != preferences.brightness;
        bool volume_changed = updated.volume != preferences.volume;
        if (brightness_changed || volume_changed ||
            updated.sleep_seconds != preferences.sleep_seconds || updated.power_mode != preferences.power_mode ||
            updated.deep_sleep_seconds != preferences.deep_sleep_seconds) {
            if (brightness_changed && !dark) bsp_display_backlight(updated.brightness);
            if (volume_changed) music_set_volume(updated.volume);
            if (preferences.page == SETTINGS) dirty = true;
            last_input = now;
        }
        preferences = updated;
        passport_language_t current_language = passport_language();
        if (displayed_language != current_language) {
            displayed_language = current_language;
            notice = NULL;
            dirty = true;
        }
        bool updating = firmware_update_poll();
        if (pressed && !updating) handle_button(key, now);
        if (updating) last_input = now;
        poll_live_editor(now);
        radio_poll(); radio_snapshot(&radio_display);
        static uint32_t last_radio_revision;
        if (preferences.page == RADIO && radio_display.revision != last_radio_revision &&
            radio_screen != RADIO_PLAYER && radio_screen != RADIO_VOLUME) dirty = true;
        last_radio_revision = radio_display.revision;
        bool game_frame = preferences.page == GAME && !dark && tick_game(now);
        web_poll();
        log_runtime_budget(pressed);
        if (web_visible && !updating && web_expired()) { close_detail(); dirty = true; }
        if (config_deadline && now >= config_deadline) {
            quota_end_pairing(); pairing_visible = false; config_deadline = 0; dirty = true;
        }
        passport_preferences_t idle_config = idle_preferences();
        idle_action_t idle = power_idle_action(&idle_config, (now - last_input) / 1000000,
                                                dark, web_visible || pairing_visible || updating);
        // 收听期间可以息屏，保持网络与音频；暂停后继续按原随身计时进入深睡。
        if (idle == IDLE_DEEP_SLEEP && radio_audio_wanted())
            idle = dark ? IDLE_KEEP_RUNNING : IDLE_SCREEN_OFF;
        if (idle != IDLE_KEEP_RUNNING) {
            if (game_screen == GAME_PLAY) stop_game(GAME_PAUSED);
            if (!radio_audio_wanted()) music_stop();
            esp_err_t err;
            if (idle == IDLE_DEEP_SLEEP) err = power_deep_sleep();
            else { err = power_display(false, preferences.brightness); dark = err == ESP_OK; }
            if (err != ESP_OK) {
                ESP_LOGW("passport", "Idle power transition: %s", esp_err_to_name(err));
                last_input = now;
            }
        }
        poll_battery(now);
        int64_t completion_until;
        sync_status_t status = quota_sync_status(&completion_until);
        // 息屏时蓝牙还能接收完成/等待确认事件。以到期时间去重，重绘页面不会重播。
        if (!boot_music_pending && now < completion_until && completion_until != last_chime) {
            last_chime = completion_until;
            uint8_t source = quota_completion_source();
            if (game_screen != GAME_PLAY) {
                if (source == COMPLETION_CODEX_INPUT || source == COMPLETION_GEMINI_INPUT)
                    music_attention_chime();
                else
                    music_completion_chime();
            }
        }
        if (dark) continue;
        web_status_t web = web_status();
        if (web_visible && web.hotspot && web.client != last_web_client) {
            web_join_qr = !web.client;
            dirty = true;
        }
        last_web_client = web.client;
        quota_snapshot_t quota = quota_snapshot();
        agy_quota_snapshot_t agy_quota = agy_quota_snapshot();
        agy_sync_status_t agy_status = agy_quota_sync_status();
        static uint32_t last_resets, last_agy_quota, last_agy_credits;
        reset_snapshot_t reset_state = quota_resets();
        if (last_resets != reset_state.updated_at || last_agy_quota != agy_quota.updated_at ||
            last_agy_credits != agy_quota.credits) {
            // 后台额度更新只重绘额度页，避免传图时反复销毁并分配二维码。
            if (preferences.page == QUOTA) dirty = true;
            last_resets = reset_state.updated_at;
            last_agy_quota = agy_quota.updated_at;
            last_agy_credits = agy_quota.credits;
        }
        time_t wall = time(NULL);
        unsigned signal = (unsigned)status.active | ((unsigned)agy_status.active << 8) |
            (status.quota_failed ? (1u << 16) : 0) | (agy_quota.configured ? (1u << 17) : 0) |
            (agy_quota.quota_failed ? (1u << 18) : 0) | (agy_quota.credits_known ? (1u << 19) : 0) |
            (status.disabled ? (1u << 27) : 0);
        if (preferences.page == QUOTA) {
            if (quota_fresh(quota.updated_at, wall, status)) signal |= 1u << 20;
            if (quota_window_expired(quota.windows[0].reset_at, wall)) signal |= 1u << 21;
            if (quota_window_expired(quota.windows[1].reset_at, wall)) signal |= 1u << 22;
            if (agy_quota_fresh(&agy_quota, wall)) signal |= 1u << 23;
            if (quota_window_expired(agy_quota.windows[0].reset_at, wall)) signal |= 1u << 24;
            if (quota_window_expired(agy_quota.windows[1].reset_at, wall)) signal |= 1u << 25;
            if (reset_state.known && reset_state.count > 0 && reset_state.expires_at > 0 &&
                (int64_t)reset_state.expires_at - wall <= 86400) signal |= 1u << 26;
        }
        static unsigned last_signal;
        if (preferences.page == QUOTA && signal != last_signal) dirty = true;
        last_signal = signal;
        int passkey = quota_passkey();
        bool connected = quota_connected();
        boot_music_status_t music = music_status();
        if (preferences.page == SETTINGS && (last_music.enabled != music.enabled || last_music.selection != music.selection)) dirty = true;
        last_music = music;
        // 先等音频任务释放解码内存，再为相册等下一页面分配绘制缓存。
        if (preferences.page != RADIO && radio_display.busy) continue;
        if (!bsp_lvgl_lock(100)) continue;
        passport_profile_t content = profile_snapshot();
        if (preferences.page != PHOTO) update_header(&web, wall);
        if (dirty || image_detached ||
            (preferences.page == BADGE && displayed_badge != content.badge) ||
            (preferences.page == PHOTO && displayed_photo != selected_photo()) ||
            (preferences.page == QUOTA && (last_quota != quota.updated_at ||
             last_minute != wall / 60 || last_connected != connected)) ||
            (web_visible && strcmp(last_url, web.url)) ||
            (bluetooth_visible && (last_connected != connected || last_paired != quota_paired())) ||
            (pairing_visible && (last_passkey != passkey || last_connected != connected))) {
            rebuild(&web, content, quota, wall, passkey);
            dirty = false;
        } else if (editor_value && live_editor(editing)) {
            update_editor_view();
        } else if (preferences.page == RADIO && radio_screen == RADIO_PLAYER) {
            update_radio_view(now);
        } else if (game_frame && game_screen == GAME_PLAY) {
            update_game_view();
        } else if (preferences.page == CITY) {
            update_city_frame(wall, esp_timer_get_time());
        }
        if (photo_counter && now >= photo_counter_until) {
            lv_obj_delete(photo_counter);
            photo_counter = NULL;
        }
        update_completion_toast(now, completion_until);
        bsp_lvgl_unlock();
        if (boot_music_pending) {
            boot_music_pending = false;
            if (game_screen != GAME_PLAY) music_boot();
        }
        last_quota = quota.updated_at;
        last_minute = wall / 60;
        last_passkey = passkey;
        last_connected = connected;
        last_paired = quota_paired();
        strcpy(last_url, web.url);
    }
}
