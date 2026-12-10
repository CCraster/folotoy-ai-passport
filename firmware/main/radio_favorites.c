#include "radio_favorites.h"
#include "radio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

enum { HEADER = 12, MAX_RECORD = HEADER + 127 + 47 + 383 };
static nvs_handle_t store;
static SemaphoreHandle_t mutex;
static bool ready;
static uint16_t occupied;
static unsigned count;
static uint8_t order[RADIO_FAVORITES_MAX], last = RADIO_FAVORITE_NONE;
static struct { uint64_t hash; uint32_t sequence; } index_data[RADIO_FAVORITES_MAX];

static uint16_t read16(const uint8_t *p) { return p[0] | (uint16_t)p[1] << 8; }
static uint32_t read32(const uint8_t *p) { return read16(p) | (uint32_t)read16(p + 2) << 16; }
static void write16(uint8_t *p, uint16_t n) { p[0] = n; p[1] = n >> 8; }
static void write32(uint8_t *p, uint32_t n) { write16(p, n); write16(p + 2, n >> 16); }
static void key_for(uint8_t slot, char key[8]) { snprintf(key, 8, "rfav%u", slot); }
static uint64_t url_hash(const char *url)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p) hash = (hash ^ *p) * UINT64_C(1099511628211);
    return hash;
}
static bool valid(const radio_favorite_t *item)
{
    return memchr(item->station.name, 0, sizeof item->station.name) && item->station.name[0] &&
        memchr(item->station.url, 0, sizeof item->station.url) && memchr(item->location, 0, sizeof item->location) &&
        item->city < RADIO_CITY_COUNT && (!item->station.frequency || (item->station.frequency >= 870 && item->station.frequency <= 1080)) &&
        radio_text_valid(item->station.name) && radio_text_valid(item->location) && radio_stream_url_valid(item->station.url);
}

// 每台一条有版本的变长记录。读取边界检查全部长度和字符串，损坏收藏不会阻塞普通电台。
static esp_err_t load_slot(uint8_t slot, radio_favorite_t *out, uint32_t *sequence)
{
    char key[8]; key_for(slot, key); size_t size = 0;
    esp_err_t err = nvs_get_blob(store, key, NULL, &size);
    if (err != ESP_OK) return err;
    if (size < HEADER || size > MAX_RECORD) return ESP_ERR_INVALID_SIZE;
    uint8_t *data = malloc(size);
    if (!data) return ESP_ERR_NO_MEM;
    err = nvs_get_blob(store, key, data, &size);
    if (err == ESP_OK && size < HEADER) err = ESP_ERR_INVALID_SIZE;
    if (err == ESP_OK) {
        unsigned name = data[8], location = data[9], url = read16(data + 10);
        uint32_t serial = read32(data + 4);
        if (data[0] != 1 || !serial || name == 0 || name >= sizeof out->station.name ||
            location >= sizeof out->location || url == 0 || url >= sizeof out->station.url ||
            size != HEADER + name + location + url || memchr(data + HEADER, 0, size - HEADER)) err = ESP_ERR_INVALID_SIZE;
        else {
            *out = (radio_favorite_t){.city = data[1], .slot = slot};
            out->station.frequency = read16(data + 2);
            memcpy(out->station.name, data + HEADER, name);
            memcpy(out->location, data + HEADER + name, location);
            memcpy(out->station.url, data + HEADER + name + location, url);
            if (!valid(out)) err = ESP_ERR_INVALID_ARG;
            else if (sequence) *sequence = serial;
        }
    }
    free(data); return err;
}
static int index_of(uint8_t slot)
{
    for (unsigned i = 0; i < count; ++i) if (order[i] == slot) return i;
    return -1;
}
static esp_err_t find_url(const char *url, uint8_t *slot)
{
    uint64_t hash = url_hash(url);
    for (unsigned i = 0; i < count; ++i) if (index_data[order[i]].hash == hash) {
        radio_favorite_t *item = malloc(sizeof *item);
        if (!item) return ESP_ERR_NO_MEM;
        esp_err_t err = load_slot(order[i], item, NULL);
        bool same = err == ESP_OK && !strcmp(item->station.url, url);
        free(item);
        if (err != ESP_OK) return err;
        if (same) { *slot = order[i]; return ESP_OK; }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t radio_favorites_init(void)
{
    if (!mutex) mutex = xSemaphoreCreateMutex();
    if (!mutex) return ESP_ERR_NO_MEM;
    if (ready) nvs_close(store);
    ready = false; count = 0; occupied = 0; last = RADIO_FAVORITE_NONE;
    esp_err_t err = nvs_open("passport_v1", NVS_READWRITE, &store);
    if (err != ESP_OK) return err;
    radio_favorite_t *item = malloc(sizeof *item);
    if (!item) { nvs_close(store); return ESP_ERR_NO_MEM; }
    for (uint8_t slot = 0; slot < RADIO_FAVORITES_MAX; ++slot) {
        uint32_t serial;
        err = load_slot(slot, item, &serial);
        if (err == ESP_ERR_NVS_NOT_FOUND) continue;
        occupied |= 1u << slot;
        if (err != ESP_OK) {
            ESP_LOGW("radio", "Favorite slot %u unreadable: %s", slot, esp_err_to_name(err));
            continue; // 保留原始记录，其他有效收藏继续工作。
        }
        index_data[slot].hash = url_hash(item->station.url); index_data[slot].sequence = serial;
        unsigned at = count;
        while (at && index_data[order[at - 1]].sequence > serial) { order[at] = order[at - 1]; --at; }
        order[at] = slot; ++count;
    }
    free(item);
    err = nvs_get_u8(store, "rfav_last", &last);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) ESP_LOGW("radio", "Read favorite position: %s", esp_err_to_name(err));
    if (index_of(last) < 0) last = RADIO_FAVORITE_NONE;
    ready = true; return ESP_OK;
}
unsigned radio_favorites_count(void)
{
    if (!ready) return 0;
    xSemaphoreTake(mutex, portMAX_DELAY); unsigned value = count; xSemaphoreGive(mutex); return value;
}
int radio_favorites_index(uint8_t slot)
{
    if (!ready) return -1;
    xSemaphoreTake(mutex, portMAX_DELAY); int value = index_of(slot); xSemaphoreGive(mutex); return value;
}
uint8_t radio_favorites_last(void)
{
    if (!ready) return RADIO_FAVORITE_NONE;
    xSemaphoreTake(mutex, portMAX_DELAY); uint8_t value = last; xSemaphoreGive(mutex); return value;
}
esp_err_t radio_favorites_remember(uint8_t slot)
{
    if (!ready) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(mutex, portMAX_DELAY);
    esp_err_t err = slot != RADIO_FAVORITE_NONE && index_of(slot) < 0 ? ESP_ERR_NOT_FOUND : ESP_OK;
    if (err == ESP_OK && last != slot) {
        err = nvs_set_u8(store, "rfav_last", slot);
        if (err == ESP_OK) err = nvs_commit(store);
        if (err == ESP_OK) last = slot;
    }
    xSemaphoreGive(mutex); return err;
}
esp_err_t radio_favorites_get_slot(uint8_t slot, radio_favorite_t *out)
{
    if (!ready) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(mutex, portMAX_DELAY);
    esp_err_t err = index_of(slot) < 0 ? ESP_ERR_NOT_FOUND : load_slot(slot, out, NULL);
    xSemaphoreGive(mutex); return err;
}
esp_err_t radio_favorites_get(unsigned i, radio_favorite_t *out)
{
    if (!ready) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(mutex, portMAX_DELAY);
    esp_err_t err = i >= count ? ESP_ERR_NOT_FOUND : load_slot(order[i], out, NULL);
    xSemaphoreGive(mutex); return err;
}
esp_err_t radio_favorites_find(const char *url, uint8_t *slot)
{
    if (!ready) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(mutex, portMAX_DELAY); esp_err_t err = find_url(url, slot); xSemaphoreGive(mutex); return err;
}
esp_err_t radio_favorites_add(const radio_favorite_t *item, uint8_t *slot)
{
    if (!valid(item)) return ESP_ERR_INVALID_ARG;
    if (!ready) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(mutex, portMAX_DELAY);
    esp_err_t err = find_url(item->station.url, slot);
    if (err != ESP_ERR_NOT_FOUND) goto done;
    if (count == RADIO_FAVORITES_MAX) { err = RADIO_FAVORITES_FULL; goto done; }
    uint8_t next = 0;
    while (next < RADIO_FAVORITES_MAX && (occupied & (1u << next))) ++next;
    if (next == RADIO_FAVORITES_MAX) { err = ESP_ERR_INVALID_STATE; goto done; }
    uint32_t serial = count ? index_data[order[count - 1]].sequence + 1 : 1;
    if (!serial) { err = ESP_ERR_INVALID_STATE; goto done; }
    unsigned name = strlen(item->station.name), location = strlen(item->location), url = strlen(item->station.url);
    size_t size = HEADER + name + location + url;
    uint8_t *data = malloc(size);
    if (!data) { err = ESP_ERR_NO_MEM; goto done; }
    data[0] = 1; data[1] = item->city; write16(data + 2, item->station.frequency); write32(data + 4, serial);
    data[8] = name; data[9] = location; write16(data + 10, url);
    memcpy(data + HEADER, item->station.name, name);
    memcpy(data + HEADER + name, item->location, location);
    memcpy(data + HEADER + name + location, item->station.url, url);
    char key[8]; key_for(next, key); err = nvs_set_blob(store, key, data, size); free(data);
    if (err == ESP_OK) err = nvs_commit(store);
    if (err == ESP_OK) {
        occupied |= 1u << next; order[count++] = next;
        index_data[next].hash = url_hash(item->station.url); index_data[next].sequence = serial; *slot = next;
    }
done:
    xSemaphoreGive(mutex); return err;
}
esp_err_t radio_favorites_remove(uint8_t slot)
{
    if (!ready) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(mutex, portMAX_DELAY); int i = index_of(slot);
    esp_err_t err = i < 0 ? ESP_ERR_NOT_FOUND : ESP_OK;
    if (err == ESP_OK) {
        char key[8]; key_for(slot, key); err = nvs_erase_key(store, key);
        if (err == ESP_OK) err = nvs_commit(store);
        if (err == ESP_OK) {
            memmove(order + i, order + i + 1, count - i - 1); --count; occupied &= ~(1u << slot);
            if (last == slot) {
                last = count ? order[0] : RADIO_FAVORITE_NONE;
                esp_err_t save = nvs_set_u8(store, "rfav_last", last);
                if (save == ESP_OK) save = nvs_commit(store);
                if (save != ESP_OK) ESP_LOGW("radio", "Remember favorite after removal: %s", esp_err_to_name(save));
            }
        }
    }
    xSemaphoreGive(mutex); return err;
}
