#include "radio.h"
#include "radio_catalog.h"
#include "music.h"
#include "network.h"
#include "bsp_audio.h"
#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "decoder/esp_audio_dec_default.h"
#include "simple_dec/esp_audio_simple_dec.h"
#include "simple_dec/esp_audio_simple_dec_default.h"

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static radio_status_t state;
static nvs_handle_t settings;
// 音频任务负责分配和释放缓存；主任务仅在状态锁内复制选中台的元数据。
static radio_cached_station_t *stations;
static unsigned loaded_city = UINT_MAX;
static bool codecs_ready;
static bool (*stop_requested)(void);
static unsigned failed_station = UINT_MAX, failures;
static int64_t timer_deadline;
static bool remember_selection = true;
typedef struct { uint8_t city; char name[128]; } saved_station_t;
// 收藏播放只持有当前台和待切换台，不把十条完整链接常驻 RAM。
static radio_favorite_t *favorite_audio, *favorite_pending;
static uint8_t favorite_request = RADIO_FAVORITE_NONE, favorite_cached = RADIO_FAVORITE_NONE;
static bool favorite_detached;
static unsigned favorite_cursor;
static uint32_t selection_generation;

static esp_err_t current_favorite_record(radio_favorite_t **out, uint32_t *generation)
{
    radio_favorite_t *item = calloc(1, sizeof *item);
    if (!item) return ESP_ERR_NO_MEM;
    portENTER_CRITICAL(&lock);
    *generation = selection_generation;
    bool favorites = state.favorites_mode, copied = false;
    uint8_t requested = favorite_request;
    if (favorites) {
        const radio_favorite_t *source = favorite_pending ? favorite_pending : favorite_cached == requested ? favorite_audio : NULL;
        if (source) { *item = *source; copied = true; }
    } else if (stations && state.count && state.selected < state.count) {
        const radio_cached_station_t *source = &stations[state.selected];
        snprintf(item->station.name, sizeof item->station.name, "%s", source->name);
        snprintf(item->station.url, sizeof item->station.url, "%s", source->url);
        item->station.frequency = source->frequency; item->city = state.city;
        snprintf(item->location, sizeof item->location, "%s", state.location); copied = true;
    }
    portEXIT_CRITICAL(&lock);
    esp_err_t err = copied ? ESP_OK : favorites ? radio_favorites_get_slot(requested, item) : ESP_ERR_NOT_FOUND;
    if (err != ESP_OK) { free(item); return err; }
    *out = item; return ESP_OK;
}

static void refresh_favorite_status(void)
{
    unsigned count = radio_favorites_count();
    portENTER_CRITICAL(&lock);
    bool favorites = state.favorites_mode; uint8_t requested = favorite_request;
    uint32_t generation = selection_generation;
    portEXIT_CRITICAL(&lock);
    int row = favorites ? radio_favorites_index(requested) : -1;
    bool marked = row >= 0, available = favorites;
    if (!favorites) {
        radio_favorite_t *item = NULL; uint32_t captured;
        esp_err_t err = current_favorite_record(&item, &captured);
        if (err == ESP_OK) {
            uint8_t slot; available = true;
            marked = radio_favorites_find(item->station.url, &slot) == ESP_OK;
            free(item); generation = captured;
        }
    }
    portENTER_CRITICAL(&lock);
    state.favorite_count = count;
    if (generation == selection_generation && favorites == state.favorites_mode) {
        state.favorite = marked; state.can_favorite = available;
        if (favorites) {
            state.count = count;
            if (marked) { state.selected = row; favorite_detached = false; }
            else state.selected = count && favorite_cursor >= count ? count - 1 : favorite_cursor;
        }
        ++state.revision;
    }
    portEXIT_CRITICAL(&lock);
}

static esp_err_t play_favorite(unsigned index, bool remember, uint32_t generation, bool start)
{
    radio_favorite_t *item = malloc(sizeof *item);
    if (!item) return ESP_ERR_NO_MEM;
    esp_err_t err = radio_favorites_get(index, item);
    if (err == ESP_OK && remember) err = radio_favorites_remember(item->slot);
    if (err != ESP_OK) { free(item); return err; }
    unsigned count = radio_favorites_count();
    portENTER_CRITICAL(&lock);
    if (!remember && selection_generation != generation) { portEXIT_CRITICAL(&lock); free(item); return ESP_ERR_INVALID_STATE; }
    radio_favorite_t *previous = favorite_pending; favorite_pending = item;
    favorite_request = item->slot; favorite_detached = false; favorite_cursor = index;
    ++selection_generation;
    state.favorites_mode = state.favorite = state.can_favorite = true;
    state.favorite_count = state.count = count; state.selected = index;
    state.frequency = item->station.frequency;
    snprintf(state.name, sizeof state.name, "%s", item->station.name);
    snprintf(state.location, sizeof state.location, "%s", item->location);
    if (start) { state.wanted = true; state.phase = RADIO_BUFFERING; }
    ++state.revision;
    portEXIT_CRITICAL(&lock);
    free(previous); music_radio_refresh(); return ESP_OK;
}

esp_err_t radio_favorite_info(unsigned index, radio_favorite_t *out) { return radio_favorites_get(index, out); }
esp_err_t radio_play_favorite(unsigned index) { return play_favorite(index, true, 0, true); }

esp_err_t radio_toggle_favorite(void)
{
    radio_favorite_t *item = NULL; uint32_t generation;
    esp_err_t err = current_favorite_record(&item, &generation);
    if (err != ESP_OK) return err;
    uint8_t slot;
    err = radio_favorites_find(item->station.url, &slot);
    bool removing = err == ESP_OK;
    int previous_index = removing ? radio_favorites_index(slot) : -1;
    if (removing) err = radio_favorites_remove(slot);
    else if (err == ESP_ERR_NOT_FOUND) err = radio_favorites_add(item, &slot);
    if (err == ESP_OK) {
        int index = removing ? -1 : radio_favorites_index(slot);
        portENTER_CRITICAL(&lock);
        if (state.favorites_mode && generation == selection_generation) {
            if (removing) {
                favorite_detached = true; favorite_cursor = previous_index;
                // 未联网/尚未起播也保留所选台，取消收藏不会使其地址失效。
                if (!favorite_pending && !favorite_audio) { favorite_pending = item; item = NULL; }
            } else {
                favorite_request = slot; favorite_detached = false; favorite_cursor = index;
                if (favorite_pending) favorite_pending->slot = slot;
                else if (favorite_audio) favorite_cached = slot;
            }
        }
        portEXIT_CRITICAL(&lock);
        refresh_favorite_status();
    }
    free(item); return err;
}

void radio_snapshot(radio_status_t *status)
{
    portENTER_CRITICAL(&lock); *status = state; int64_t deadline = timer_deadline; portEXIT_CRITICAL(&lock);
    int64_t left = deadline - esp_timer_get_time();
    status->remaining_seconds = deadline && left > 0 ? (left + 999999) / 1000000 : 0;
}
static void phase(radio_phase_t value)
{
    portENTER_CRITICAL(&lock);
    if (state.phase != value) { state.phase = value; ++state.revision; }
    if (value != RADIO_PLAYING) memset(state.levels, 0, sizeof state.levels);
    portEXIT_CRITICAL(&lock);
}
bool radio_audio_wanted(void)
{
    portENTER_CRITICAL(&lock); bool result = state.enabled && state.wanted; portEXIT_CRITICAL(&lock);
    return result;
}
bool radio_audio_playing(void)
{
    portENTER_CRITICAL(&lock); bool playing = state.phase == RADIO_PLAYING; portEXIT_CRITICAL(&lock);
    return playing;
}
void radio_enable(bool enabled)
{
    portENTER_CRITICAL(&lock); state.enabled = enabled;
    if (!enabled) { state.wanted = false; timer_deadline = 0; state.timer_seconds = 0; }
    ++state.revision; portEXIT_CRITICAL(&lock);
    if (enabled) {
        unsigned count = radio_favorites_count();
        if (!count) {
            portENTER_CRITICAL(&lock);
            if (state.favorites_mode) { state.favorites_mode = false; state.count = 0; ++selection_generation; }
            portEXIT_CRITICAL(&lock);
        } else {
            portENTER_CRITICAL(&lock);
            bool detached = state.favorites_mode && favorite_detached; unsigned cursor = favorite_cursor;
            portEXIT_CRITICAL(&lock);
            // 离开页面会释放被取消收藏的播放地址，再进入时选一个仍在列表中的台。
            if (detached) {
                esp_err_t err = play_favorite(cursor % count, true, 0, false);
                if (err != ESP_OK) ESP_LOGW("radio", "Restore favorite source: %s", esp_err_to_name(err));
            }
        }
        refresh_favorite_status();
    }
    music_radio_refresh();
}
void radio_toggle(void)
{
    portENTER_CRITICAL(&lock); state.wanted = !state.wanted; ++state.revision; portEXIT_CRITICAL(&lock);
    music_radio_refresh();
}
void radio_select(int direction)
{
    portENTER_CRITICAL(&lock);
    if (state.favorites_mode) {
        bool detached = favorite_detached; unsigned cursor = detached ? favorite_cursor : state.selected;
        portEXIT_CRITICAL(&lock);
        unsigned count = radio_favorites_count();
        if (count) {
            unsigned next = (cursor + count + (direction < 0 ? -1 : detached ? 0 : 1)) % count;
            esp_err_t err = radio_play_favorite(next);
            if (err != ESP_OK) ESP_LOGW("radio", "Select favorite: %s", esp_err_to_name(err));
        }
        return;
    }
    if (state.count) {
        state.selected = (state.selected + state.count + direction) % state.count;
        state.frequency = stations[state.selected].frequency;
        snprintf(state.name, sizeof state.name, "%s", stations[state.selected].name);
        state.phase = RADIO_BUFFERING;
        memset(state.levels, 0, sizeof state.levels);
    }
    ++selection_generation;
    state.wanted = true; remember_selection = true; ++state.revision; portEXIT_CRITICAL(&lock);
    refresh_favorite_status();
    music_radio_refresh();
}
esp_err_t radio_choose_city(unsigned city)
{
    if (city >= RADIO_CITY_COUNT) return ESP_ERR_INVALID_ARG;
    esp_err_t err = nvs_set_u8(settings, "radio_city", city);
    if (err == ESP_OK) err = nvs_commit(settings);
    if (err != ESP_OK) return err;
    esp_err_t position_error = radio_favorites_remember(RADIO_FAVORITE_NONE);
    if (position_error != ESP_OK) ESP_LOGW("radio", "Remember city source: %s", esp_err_to_name(position_error));
    portENTER_CRITICAL(&lock);
    if (state.city != city || state.favorites_mode) {
        state.city = city; state.selected = state.count = 0;
        state.name[0] = state.location[0] = 0; state.frequency = 0;
    }
    state.favorites_mode = state.favorite = state.can_favorite = false;
    ++selection_generation;
    state.wanted = true; remember_selection = true;
    ++state.revision; portEXIT_CRITICAL(&lock);
    music_radio_refresh();
    return ESP_OK;
}
uint8_t radio_volume(void)
{
    portENTER_CRITICAL(&lock); uint8_t volume = state.volume; portEXIT_CRITICAL(&lock);
    return volume;
}

void radio_apply_volume(uint8_t volume)
{
    assert(volume <= 100);
    portENTER_CRITICAL(&lock);
    if (state.volume != volume) { state.volume = volume; ++state.revision; }
    portEXIT_CRITICAL(&lock);
}

esp_err_t radio_set_volume(unsigned volume)
{
    if (volume > 100) return ESP_ERR_INVALID_ARG;
    esp_err_t err = nvs_set_u8(settings, "radio_volume", volume);
    if (err == ESP_OK) err = nvs_commit(settings);
    if (err == ESP_OK) {
        portENTER_CRITICAL(&lock); state.volume = volume; ++state.revision; portEXIT_CRITICAL(&lock);
    }
    return err;
}

esp_err_t radio_set_screen_timeout(unsigned seconds)
{
    if (seconds != 0 && seconds != 30 && seconds != 60) return ESP_ERR_INVALID_ARG;
    esp_err_t err = nvs_set_u8(settings, "radio_screen", seconds);
    if (err == ESP_OK) err = nvs_commit(settings);
    if (err == ESP_OK) {
        portENTER_CRITICAL(&lock); state.screen_seconds = seconds; ++state.revision; portEXIT_CRITICAL(&lock);
    }
    return err;
}

esp_err_t radio_set_timer(unsigned seconds)
{
    if (seconds > 90 * 60) return ESP_ERR_INVALID_ARG;
    int64_t deadline = seconds ? esp_timer_get_time() + seconds * 1000000LL : 0;
    portENTER_CRITICAL(&lock);
    timer_deadline = deadline; state.timer_seconds = seconds; ++state.revision;
    portEXIT_CRITICAL(&lock);
    return ESP_OK;
}

void radio_poll(void)
{
    int64_t now = esp_timer_get_time(); bool expired = false;
    portENTER_CRITICAL(&lock);
    if (timer_deadline && now >= timer_deadline) {
        timer_deadline = 0; state.timer_seconds = 0; state.wanted = false;
        ++state.revision; expired = true;
    }
    portEXIT_CRITICAL(&lock);
    if (expired) music_radio_refresh();
}

esp_err_t radio_init(void)
{
    state.volume = music_volume();
    esp_err_t err = nvs_open("passport_v1", NVS_READWRITE, &settings);
    if (err != ESP_OK) return err;
    uint8_t value = 0;
    err = nvs_get_u8(settings, "radio_city", &value);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return err;
    if (value >= RADIO_CITY_COUNT) return ESP_ERR_INVALID_ARG;
    state.city = value;
    err = nvs_get_u8(settings, "radio_volume", &value);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // 首次继承原音量并保存，以后与系统音量各自独立。
        err = radio_set_volume(state.volume);
    } else if (err == ESP_OK) {
        if (value > 100) return ESP_ERR_INVALID_ARG;
        state.volume = value;
    }
    if (err != ESP_OK) return err;
    value = 0; err = nvs_get_u8(settings, "radio_screen", &value);
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err != ESP_OK) return err;
    if (value != 0 && value != 30 && value != 60) return ESP_ERR_INVALID_ARG;
    state.screen_seconds = value;
    err = radio_favorites_init();
    if (err != ESP_OK) { ESP_LOGW("radio", "Favorites unavailable: %s", esp_err_to_name(err)); return ESP_OK; }
    state.favorite_count = radio_favorites_count();
    uint8_t last = radio_favorites_last();
    if (last != RADIO_FAVORITE_NONE) {
        radio_favorite_t *item = malloc(sizeof *item);
        if (!item) return ESP_OK;
        err = radio_favorites_get_slot(last, item);
        if (err == ESP_OK) {
            favorite_request = last;
            state.favorites_mode = state.favorite = state.can_favorite = true;
            state.count = state.favorite_count; state.selected = radio_favorites_index(last);
            state.frequency = item->station.frequency;
            snprintf(state.name, sizeof state.name, "%s", item->station.name);
            snprintf(state.location, sizeof state.location, "%s", item->location);
        } else ESP_LOGW("radio", "Load last favorite: %s", esp_err_to_name(err));
        free(item);
    }
    return ESP_OK;
}

static bool interrupted(void)
{
    radio_poll();
    return !radio_audio_wanted() || stop_requested();
}

esp_err_t radio_prepare_update(void)
{
    radio_enable(false);
    int64_t deadline = esp_timer_get_time() + 4500000;
    for (;;) {
        portENTER_CRITICAL(&lock); bool busy = state.busy; portEXIT_CRITICAL(&lock);
        if (!busy) return ESP_OK;
        if (esp_timer_get_time() >= deadline) return ESP_ERR_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static esp_http_client_handle_t open_url(const char *url)
{
    esp_http_client_config_t config = {.url=url, .timeout_ms=3000, .buffer_size=1024,
        .buffer_size_tx=512, .user_agent="Passport-Radio/1", .crt_bundle_attach=esp_crt_bundle_attach};
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return NULL;
    esp_http_client_set_header(client, "Icy-MetaData", "0");
    for (unsigned redirects = 0; redirects <= 3 && !interrupted(); ++redirects) {
        esp_err_t error = esp_http_client_open(client, 0);
        if (error != ESP_OK) { ESP_LOGW("radio", "Stream/catalog connection: %s", esp_err_to_name(error)); break; }
        if (esp_http_client_fetch_headers(client) < 0) break;
        int status = esp_http_client_get_status_code(client);
        if (status >= 200 && status < 300) return client;
        if (status < 300 || status >= 400 || esp_http_client_set_redirection(client) != ESP_OK) {
            ESP_LOGW("radio", "Stream/catalog HTTP status=%d", status); break;
        }
        esp_http_client_close(client);
    }
    esp_http_client_close(client); esp_http_client_cleanup(client);
    return NULL;
}

static void locate(char city[48], char country[3])
{
    esp_http_client_handle_t client = open_url("http://ip-api.com/json/?fields=status,countryCode,city");
    if (!client) return;
    char *body = malloc(1024);
    unsigned used = 0;
    if (body) {
        while (used < 1023 && !interrupted()) {
            int n = esp_http_client_read(client, body + used, 1023 - used);
            if (n <= 0) break;
            used += n;
        }
        body[used] = 0;
        cJSON *object = cJSON_ParseWithLengthOpts(body, used + 1, NULL, true);
        cJSON *result = cJSON_GetObjectItemCaseSensitive(object, "status");
        cJSON *name = cJSON_GetObjectItemCaseSensitive(object, "city");
        cJSON *code = cJSON_GetObjectItemCaseSensitive(object, "countryCode");
        if (cJSON_IsString(result) && !strcmp(result->valuestring, "success") &&
            cJSON_IsString(name) && strlen(name->valuestring) < 48 && radio_text_valid(name->valuestring) &&
            cJSON_IsString(code) && strlen(code->valuestring) == 2 &&
            isupper((unsigned char)code->valuestring[0]) && isupper((unsigned char)code->valuestring[1])) {
            snprintf(city, 48, "%s", name->valuestring);
            snprintf(country, 3, "%s", code->valuestring);
        }
        cJSON_Delete(object); free(body);
    }
    esp_http_client_close(client); esp_http_client_cleanup(client);
}

static unsigned discover(unsigned city)
{
    radio_station_t *found = calloc(RADIO_STATIONS_MAX, sizeof *found);
    if (!found) { phase(RADIO_ERROR); return 0; }
    char place[48], country[3] = "CN", encoded[145], url[384];
    snprintf(place, sizeof place, "%s", city ? radio_city_name(city, false) : "");
    phase(RADIO_SEARCHING);
    if (!city) locate(place, country);
    if (!strcmp(country, "CN")) {
        const char *translated = radio_location_name(place, false);
        if (translated != place) snprintf(place, sizeof place, "%s", translated);
    }
    unsigned count = 0;
    if (*place && !interrupted()) {
        unsigned j = 0;
        for (const unsigned char *p = (unsigned char *)place; *p; ++p) {
            if (isalnum(*p)) encoded[j++] = *p;
            else { snprintf(encoded+j, sizeof encoded-j, "%%%02X", *p); j += 3; }
        }
        encoded[j] = 0;
        snprintf(url, sizeof url, "http://de1.api.radio-browser.info/json/stations/search?countrycode=%s&name=%s&codec=MP3&hidebroken=true&order=clickcount&reverse=true&limit=12", country, encoded);
        esp_http_client_handle_t client = open_url(url);
        radio_catalog_parser_t *parser = calloc(1, sizeof *parser);
        if (client && parser) {
            parser->stations = found;
            char block[512]; unsigned total = 0;
            int64_t deadline = esp_timer_get_time() + 10000000;
            while (!interrupted() && total < 65536 && esp_timer_get_time() < deadline) {
                int n = esp_http_client_read(client, block, sizeof block);
                if (n <= 0) break;
                radio_catalog_feed(parser, block, n); total += n;
                if (parser->failed || parser->finished) break;
            }
            if (radio_catalog_complete(parser)) count = parser->count;
        }
        free(parser);
        if (client) { esp_http_client_close(client); esp_http_client_cleanup(client); }
    }
    // 本地目录不可用时沿用参考固件的全国直播兜底，保持可见、可切换的台列表。
    if (!count && !interrupted()) {
        static const struct { const char *name, *id; } fallback[] = {
            {"中国之声","15318317"}, {"怀旧音乐","4804"}, {"清晨音乐","4915"},
            {"两广之声","20500149"}, {"羊城交通","1262"}, {"第一财经","276"},
        };
        for (unsigned i = 0; i < sizeof fallback / sizeof *fallback; ++i) {
            snprintf(found[i].name, sizeof found[i].name, "%s", fallback[i].name);
            snprintf(found[i].url, sizeof found[i].url, "http://lhttp.qingting.fm/live/%s/64k.mp3", fallback[i].id);
            ++count;
        }
        snprintf(place, sizeof place, "全国电台");
    }
    if (interrupted()) { free(found); return 0; }
    saved_station_t saved; size_t saved_size = sizeof saved; unsigned selected = 0;
    esp_err_t saved_error = nvs_get_blob(settings, "radio_station", &saved, &saved_size);
    if (saved_error == ESP_OK && saved_size == sizeof saved && saved.city == city &&
        memchr(saved.name, 0, sizeof saved.name) && radio_text_valid(saved.name))
        for (unsigned i = 0; i < count; ++i) if (!strcmp(saved.name, found[i].name)) { selected = i; break; }
    // 解析完成后按实际名称和链接长度存放，留出 MP3、动态界面与 BLE 的堆空间。
    radio_cached_station_t *packed = radio_catalog_pack(found, count); free(found);
    if (!packed) { phase(RADIO_ERROR); return 0; }
    portENTER_CRITICAL(&lock);
    if (state.city != city || state.favorites_mode) { portEXIT_CRITICAL(&lock); free(packed); return 0; }
    radio_cached_station_t *previous = stations; stations = packed;
    state.count = count; state.selected = selected;
    state.frequency = stations[selected].frequency;
    snprintf(state.name, sizeof state.name, "%s", stations[selected].name);
    snprintf(state.location, sizeof state.location, "%s", place);
    ++selection_generation;
    ++state.revision; portEXIT_CRITICAL(&lock);
    free(previous); refresh_favorite_status();
    ESP_LOGI("radio", "Catalog ready: city=%u stations=%u", city, count);
    return count;
}

static void audio_levels(radio_meter_t *meter, const int16_t *pcm, unsigned samples)
{
    uint8_t levels[RADIO_LEVEL_BANDS];
    radio_meter_update(meter, pcm, samples, levels);
    portENTER_CRITICAL(&lock); memcpy(state.levels, levels, sizeof levels); portEXIT_CRITICAL(&lock);
}

static bool stream(const radio_cached_station_t *station)
{
    phase(RADIO_BUFFERING);
    // 音频任务空闲时 codec 处于休眠；先唤醒，再按首帧采样率重配。
    if (bsp_audio_wake() != ESP_OK) return false;
    // 默认 modem sleep 会让直播数据成批到达，等待可超过 DMA 的约 30 ms 余量。
    wifi_ps_type_t previous_ps = WIFI_PS_NONE;
    bool restore_ps = esp_wifi_get_ps(&previous_ps) == ESP_OK && previous_ps != WIFI_PS_NONE &&
                      esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK;
    esp_http_client_handle_t client = open_url(station->url);
    esp_audio_simple_dec_handle_t decoder = NULL;
    esp_audio_simple_dec_cfg_t config = {.dec_type=ESP_AUDIO_SIMPLE_DEC_TYPE_MP3};
    // C3 的 RTC fast RAM 支持字节访问；PCM 由音频驱动复制到 DMA 缓冲。
    // 优先使用这块内存，保留连续内部堆给 MP3 与 BLE。
    enum { INPUT_BYTES = 2048, PREFILL_BYTES = 1536 };
    uint8_t *input = NULL, *output = NULL;
    bool played = false, format = false, primed = false, ended = false, needs_input = false;
    unsigned channels = 1, buffered = 0;
    uint8_t applied_volume = UINT8_MAX;
    uint32_t sample_rate = 16000;
    radio_meter_t meter = {0};
    int64_t last_data = esp_timer_get_time();
    if (!client) goto finished;
    input = heap_caps_malloc_prefer(INPUT_BYTES, 2, MALLOC_CAP_RTCRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    output = heap_caps_malloc_prefer(4608, 2, MALLOC_CAP_RTCRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    if (!input || !output || esp_audio_simple_dec_open(&config, &decoder) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE("radio", "Decoder/buffers unavailable: heap=%u largest=%u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        goto finished;
    }
    while (!interrupted()) {
        // 及时取走已到达的数据，保留压缩缓存供后续音频帧使用。
        if (!ended && (!primed || needs_input || buffered <= PREFILL_BYTES)) {
            // 有压缩数据时只取已经到达的字节，网络等待不能挤占下一帧的供音时间。
            // 仅首次起播允许等待；lwIP 在后台持续接收。
            esp_http_client_set_timeout_ms(client, primed ? 0 : 200);
            unsigned room = INPUT_BYTES - buffered;
            int n = esp_http_client_read(client, (char *)input + buffered, room);
            if (n == 0) ended = true;
            else if (n < 0 && n != -ESP_ERR_HTTP_EAGAIN) break;
            else if (n > 0) { buffered += n; last_data = esp_timer_get_time(); }
            if (!ended && esp_timer_get_time() - last_data > 3000000) break;
            if (n < 0 && needs_input) {
                phase(RADIO_BUFFERING); vTaskDelay(pdMS_TO_TICKS(1)); continue;
            }
        }
        if (!primed) {
            if (buffered < PREFILL_BYTES && !ended) { vTaskDelay(pdMS_TO_TICKS(1)); continue; }
            primed = true;
        }
        if (!buffered) {
            if (ended) break;
            // 起播后按到达的数据立即续播，反复等待整段预缓冲会人为插入长静音。
            phase(RADIO_BUFFERING); vTaskDelay(pdMS_TO_TICKS(1)); continue;
        }
        esp_audio_simple_dec_raw_t raw = {.buffer=input, .len=buffered};
        if (raw.len && !interrupted()) {
            raw.consumed = 0;
            esp_audio_simple_dec_out_t frame = {.buffer=output, .len=4608};
            esp_audio_err_t error = esp_audio_simple_dec_process(decoder, &raw, &frame);
            if (error != ESP_AUDIO_ERR_OK || raw.consumed > raw.len || frame.decoded_size > 4608) {
                ESP_LOGW("radio", "Decode failed: error=%d heap=%u largest=%u", error,
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
                goto finished;
            }
            if (frame.decoded_size) {
                if (!format) {
                    esp_audio_simple_dec_info_t info;
                    error = esp_audio_simple_dec_get_info(decoder, &info);
                    if (error != ESP_AUDIO_ERR_OK) {
                        ESP_LOGW("radio", "MP3 format unavailable: %d", error); goto finished;
                    }
                    ESP_LOGI("radio", "MP3 format: rate=%u bits=%u channels=%u", (unsigned)info.sample_rate,
                             info.bits_per_sample, info.channel);
                    if (info.bits_per_sample != 16 || info.channel < 1 || info.channel > 2 ||
                        info.sample_rate < 8000 || info.sample_rate > 48000) goto finished;
                    esp_err_t audio = bsp_audio_set_format(info.sample_rate, 16, 1);
                    if (audio != ESP_OK) {
                        ESP_LOGW("radio", "Audio format failed: %s", esp_err_to_name(audio)); goto finished;
                    }
                    channels = info.channel; sample_rate = info.sample_rate; format = true;

                }
                if (frame.decoded_size % (channels * 2)) goto finished;
                int16_t *pcm = (int16_t *)output;
                unsigned samples = frame.decoded_size / (channels * 2);
                if (channels == 2) for (unsigned i = 0; i < samples; ++i)
                    pcm[i] = ((int32_t)pcm[i*2] + pcm[i*2+1]) / 2;
                audio_levels(&meter, pcm, samples);
                uint8_t volume = music_mix_radio(pcm, samples, sample_rate);
                if (volume != applied_volume) { bsp_audio_set_volume(volume); applied_volume = volume; }
                esp_err_t audio = bsp_audio_write(pcm, samples * 2);
                if (audio != ESP_OK) {
                    ESP_LOGW("radio", "Audio output failed: %s", esp_err_to_name(audio)); goto finished;
                }
                if (interrupted()) goto finished;
                phase(RADIO_PLAYING);
                if (!played) {
                    played = true;
                    ESP_LOGI("radio", "Playing MP3 with BLE retained: heap=%u largest=%u audio_stack=%u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (unsigned)uxTaskGetStackHighWaterMark(NULL));
                }
            }
            needs_input = !raw.consumed && !frame.decoded_size;
            if (needs_input && (buffered == INPUT_BYTES || ended)) {
                ESP_LOGW("radio", "MP3 parser made no input progress"); break;
            }
            raw.buffer += raw.consumed; raw.len -= raw.consumed;
        }
        buffered = raw.len;
        if (buffered && raw.buffer != input) memmove(input, raw.buffer, buffered);
    }
finished:
    if (decoder) esp_audio_simple_dec_close(decoder);
    free(output); free(input);
    if (client) { esp_http_client_close(client); esp_http_client_cleanup(client); }
    if (restore_ps) {
        esp_err_t err = esp_wifi_set_ps(previous_ps);
        if (err != ESP_OK) ESP_LOGW("radio", "Restore Wi-Fi power saving: %s", esp_err_to_name(err));
    }
    return played;
}

static void release_favorite_audio(void)
{
    portENTER_CRITICAL(&lock);
    // 页面可能在音频任务交接期间重新进入；保留新来源刚发布的记录。
    if (state.enabled && state.favorites_mode) { portEXIT_CRITICAL(&lock); return; }
    radio_favorite_t *active = favorite_audio, *pending = favorite_pending;
    favorite_audio = favorite_pending = NULL; favorite_cached = RADIO_FAVORITE_NONE;
    portEXIT_CRITICAL(&lock); free(active); free(pending);
}

static radio_favorite_t *favorite_for_audio(void)
{
    portENTER_CRITICAL(&lock);
    radio_favorite_t *previous = NULL;
    if (favorite_pending) {
        previous = favorite_audio; favorite_audio = favorite_pending; favorite_pending = NULL;
        favorite_cached = favorite_audio->slot;
    }
    radio_favorite_t *current = favorite_audio;
    uint8_t requested = favorite_request; uint32_t generation = selection_generation;
    bool cached = current && favorite_cached == requested;
    portEXIT_CRITICAL(&lock); free(previous);
    if (cached) return current;
    radio_favorite_t *loaded = malloc(sizeof *loaded);
    if (!loaded) return NULL;
    esp_err_t err = radio_favorites_get_slot(requested, loaded);
    if (err != ESP_OK) { ESP_LOGW("radio", "Read favorite stream: %s", esp_err_to_name(err)); free(loaded); return NULL; }
    portENTER_CRITICAL(&lock);
    if (!state.favorites_mode || generation != selection_generation) { portEXIT_CRITICAL(&lock); free(loaded); return NULL; }
    previous = favorite_audio; favorite_audio = loaded; favorite_cached = requested;
    portEXIT_CRITICAL(&lock); free(previous); return loaded;
}

void radio_audio_idle(void)
{
    portENTER_CRITICAL(&lock); bool enabled = state.enabled, wanted = state.enabled && state.wanted;
    radio_cached_station_t *released = NULL;
    if (!enabled) {
        released = stations; stations = NULL; loaded_city = UINT_MAX;
        if (!state.favorites_mode) state.count = 0;
    }
    portEXIT_CRITICAL(&lock); free(released);
    if (!enabled) release_favorite_audio();
    phase(wanted ? RADIO_BUFFERING : RADIO_PAUSED);
    portENTER_CRITICAL(&lock); state.busy = false; portEXIT_CRITICAL(&lock);
}

void radio_audio_run(bool (*stop)(void))
{
    stop_requested = stop;
    portENTER_CRITICAL(&lock); state.busy = true;
    unsigned city = state.city; bool favorites = state.favorites_mode;
    portEXIT_CRITICAL(&lock);
    if (!radio_audio_wanted()) goto done;
    if (favorites) {
        portENTER_CRITICAL(&lock);
        radio_cached_station_t *released = NULL;
        if (state.favorites_mode) { released = stations; stations = NULL; loaded_city = UINT_MAX; }
        portEXIT_CRITICAL(&lock); free(released);
    } else release_favorite_audio();
    if (!codecs_ready) {
        if (esp_audio_dec_register_default() != ESP_AUDIO_ERR_OK ||
            esp_audio_simple_dec_register_default() != ESP_AUDIO_ERR_OK) { phase(RADIO_ERROR); goto done; }
        codecs_ready = true;
    }
    if (!network_connected()) {
        phase(RADIO_WAIT_WIFI);
        for (unsigned i = 0; i < 10 && !interrupted(); ++i) vTaskDelay(pdMS_TO_TICKS(25));
        goto done;
    }
    if (!favorites && loaded_city != city) {
        // 查询被换城打断后，旧城市缓存也已写入部分新数据，必须重新发现。
        loaded_city = UINT_MAX;
        if (!discover(city)) goto retry;
        if (interrupted()) goto done;
        loaded_city = city;
    }
    portENTER_CRITICAL(&lock);
    // 换来源/城市可能发生在网络等待期间；旧任务只消费自己持有的目录。
    if (state.favorites_mode != favorites || state.city != city ||
        (!favorites && (!stations || !state.count))) {
        portEXIT_CRITICAL(&lock); goto done;
    }
    unsigned selected = state.selected; bool remember = remember_selection; remember_selection = false;
    uint32_t generation = selection_generation;
    if (!favorites) {
        state.frequency = stations[selected].frequency;
        snprintf(state.name, sizeof state.name, "%s", stations[selected].name);
    }
    ++state.revision; portEXIT_CRITICAL(&lock);
    if (remember && !favorites) {
        saved_station_t saved = {.city = city};
        snprintf(saved.name, sizeof saved.name, "%s", stations[selected].name);
        esp_err_t error = nvs_set_blob(settings, "radio_station", &saved, sizeof saved);
        if (error == ESP_OK) error = nvs_commit(settings);
        if (error != ESP_OK) ESP_LOGW("radio", "Remember station: %s", esp_err_to_name(error));
    }
    static uint32_t failed_generation = UINT32_MAX;
    if (failed_station != selected || failed_generation != generation) { failed_station = selected; failures = 0; failed_generation = generation; }
    refresh_favorite_status();
    bool played;
    if (favorites) {
        radio_favorite_t *entry = favorite_for_audio();
        if (!entry) { if (!interrupted()) phase(RADIO_ERROR); goto retry; }
        radio_cached_station_t station = {.name = entry->station.name, .url = entry->station.url, .frequency = entry->station.frequency};
        played = stream(&station);
    } else played = stream(&stations[selected]);
    if (!interrupted()) {
        if (played) { failures = 0; phase(RADIO_RETRY); }
        else {
            phase(RADIO_ERROR);
            if (++failures >= 3) {
                if (favorites) {
                    unsigned count = radio_favorites_count();
                    if (count > 1) {
                        esp_err_t err = play_favorite((selected + 1) % count, false, generation, true);
                        if (err != ESP_OK) ESP_LOGW("radio", "Try next favorite: %s", esp_err_to_name(err));
                    }
                    failures = 0; goto retry;
                }
                portENTER_CRITICAL(&lock);
                if (state.city == city && state.count > 1 && state.selected == selected) {
                    state.selected = (selected + 1) % state.count; ++selection_generation; ++state.revision;
                }
                portEXIT_CRITICAL(&lock);
                failures = 0;
            }
        }
    }
retry:
    // 断网与坏流留出重试间隔；等待期间仍每 25 ms 响应停止或任务提示音。
    for (unsigned i = 0; i < 60 && !interrupted(); ++i) vTaskDelay(pdMS_TO_TICKS(25));
done:
    if (!radio_audio_wanted()) radio_audio_idle();
    portENTER_CRITICAL(&lock); state.busy = false; portEXIT_CRITICAL(&lock);
}
