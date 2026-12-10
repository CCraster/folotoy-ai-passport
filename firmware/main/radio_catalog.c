#include "radio_catalog.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

bool radio_stream_url_valid(const char *url)
{
    if (!url) return false;
    size_t length = strlen(url);
    const char *host = !strncmp(url, "http://", 7) ? url + 7 :
                       !strncmp(url, "https://", 8) ? url + 8 : NULL;
    if (!host || !*host || *host == '/' || length >= sizeof(((radio_station_t *)0)->url)) return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
        if (*p <= 32 || *p == 127) return false;
    return !strchr(host, '@');
}

static const char *string(cJSON *object, const char *key)
{
    cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(value) && value->valuestring ? value->valuestring : "";
}

// 参考 leo-radio：蜻蜓直播同时提供 HTTP，避免 C3 为该公开音频流保留 TLS 缓冲。
static bool qingting_https(const char *url)
{
    if (strncmp(url, "https://", 8)) return false;
    const char *host = url + 8, *end = strchr(host, '/');
    if (!end) return false;
    static const char *const domains[] = {"qingting.fm", "qtfm.cn"};
    for (unsigned i = 0; i < sizeof domains / sizeof *domains; ++i) {
        size_t n = strlen(domains[i]), length = end - host;
        if (length >= n && !strncmp(end - n, domains[i], n) &&
            (length == n || end[-(int)n - 1] == '.')) return true;
    }
    return false;
}

bool radio_text_valid(const char *text)
{
    size_t length = strlen(text);
    for (size_t i = 0; i < length;) {
        unsigned char c = text[i++];
        if (c < 0x80) { if (c < 32 || c == 127) return false; continue; }
        unsigned remaining; uint32_t cp, minimum;
        if (c >= 0xc2 && c <= 0xdf) { remaining = 1; cp = c & 31; minimum = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { remaining = 2; cp = c & 15; minimum = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { remaining = 3; cp = c & 7; minimum = 0x10000; }
        else return false;
        if (i + remaining > length) return false;
        while (remaining--) {
            unsigned char next = text[i++];
            if ((next & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (next & 63);
        }
        if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
    }
    return true;
}

static void station(radio_catalog_parser_t *parser)
{
    if (parser->overflow || parser->count == RADIO_STATIONS_MAX) return;
    parser->entry[parser->used] = 0;
    cJSON *object = cJSON_ParseWithLengthOpts(parser->entry, parser->used + 1, NULL, true);
    if (!cJSON_IsObject(object)) { cJSON_Delete(object); parser->failed = true; return; }
    const char *name = string(object, "name"), *url = string(object, "url_resolved");
    if (!*url) url = string(object, "url");
    cJSON *hls = cJSON_GetObjectItemCaseSensitive(object, "hls");
    cJSON *valid = cJSON_GetObjectItemCaseSensitive(object, "lastcheckok");
    bool usable = !strcmp(string(object, "codec"), "MP3") && *name && radio_text_valid(name) &&
                  strlen(name) < sizeof parser->stations[0].name && radio_stream_url_valid(url) &&
                  (!hls || (cJSON_IsNumber(hls) && hls->valuedouble == 0)) &&
                  (!valid || (cJSON_IsNumber(valid) && valid->valuedouble == 1));
    if (usable) {
        radio_station_t *item = &parser->stations[parser->count];
        snprintf(item->name, sizeof item->name, "%s", name);
        if (qingting_https(url)) snprintf(item->url, sizeof item->url, "http%s", url + 5);
        else snprintf(item->url, sizeof item->url, "%s", url);
        for (unsigned i = 0; usable && i < parser->count; ++i)
            if (!strcmp(parser->stations[i].url, item->url)) usable = false;
        item->frequency = radio_frequency(name);
        if (usable) ++parser->count;
    }
    cJSON_Delete(object);
}

void radio_catalog_feed(radio_catalog_parser_t *parser, const char *data, size_t length)
{
    for (size_t i = 0; i < length && !parser->failed; ++i) {
        unsigned char c = data[i];
        if (!parser->depth) {
            if (isspace(c)) continue;
            if (!parser->started) {
                if (c != '[') { parser->failed = true; break; }
                parser->started = parser->expect_value = true;
            } else if (parser->finished) parser->failed = true;
            else if (c == ']' && (!parser->expect_value || !parser->has_entries)) parser->finished = true;
            else if (c == ',' && !parser->expect_value) parser->expect_value = true;
            else if (c == '{' && parser->expect_value) {
                parser->depth = 1; parser->used = 1; parser->entry[0] = '{';
                parser->has_entries = true;
                parser->quoted = parser->escaped = parser->overflow = false;
            } else parser->failed = true;
            continue;
        }
        if (parser->used + 1 < sizeof parser->entry) parser->entry[parser->used++] = c;
        else parser->overflow = true;
        if (parser->escaped) { parser->escaped = false; continue; }
        if (parser->quoted && c == '\\') { parser->escaped = true; continue; }
        if (c == '"') { parser->quoted = !parser->quoted; continue; }
        if (parser->quoted) continue;
        if ((c == '{' || c == '[') && ++parser->depth > 16) parser->failed = true;
        if ((c == '}' || c == ']') && --parser->depth == 0) {
            station(parser);
            parser->expect_value = false;
        }
    }
}

bool radio_catalog_complete(const radio_catalog_parser_t *parser)
{
    return parser->started && parser->finished && !parser->failed && !parser->depth;
}

// 参考 leo-radio 的解析顺序：FM 前缀、带小数点、连续数字品牌。只接受 87–108 MHz。
static unsigned frequency_number(const char *name, unsigned *used)
{
    unsigned digits = 0, value = 0;
    while (isdigit((unsigned char)name[digits])) {
        if (digits == 4) return 0;
        value = value * 10 + name[digits++] - '0';
    }
    if (digits < 2) return 0;
    if (name[digits] == '.' && isdigit((unsigned char)name[digits + 1])) {
        if (digits > 3 || isdigit((unsigned char)name[digits + 2])) return 0;
        *used = digits + 2; return value * 10 + name[digits + 1] - '0';
    }
    *used = digits;
    if (digits == 2) return value * 10;
    if (value >= 870 && value <= 1080) return value;
    return value * 10;
}
uint16_t radio_frequency(const char *name)
{
    for (unsigned pass = 0; pass < 3; ++pass) for (const char *p = name; *p; ++p) {
        const char *digits = p;
        if (pass == 0) {
            if (!((p[0] == 'F' || p[0] == 'f') && (p[1] == 'M' || p[1] == 'm'))) continue;
            digits += 2; while (*digits == ' ') ++digits;
        } else {
            if (!isdigit((unsigned char)*p) || (p != name && (isdigit((unsigned char)p[-1]) || p[-1] == '.'))) continue;
        }
        unsigned used = 0, frequency = frequency_number(digits, &used);
        if (!used || (pass == 1 && !memchr(digits, '.', used))) continue;
        if (frequency >= 870 && frequency <= 1080) return frequency;
    }
    return 0;
}

radio_cached_station_t *radio_catalog_pack(const radio_station_t *stations, unsigned count)
{
    size_t bytes = count * sizeof(radio_cached_station_t);
    for (unsigned i = 0; i < count; ++i) bytes += strlen(stations[i].name) + strlen(stations[i].url) + 2;
    radio_cached_station_t *packed = calloc(1, bytes);
    if (!packed) return NULL;
    char *at = (char *)(packed + count);
    for (unsigned i = 0; i < count; ++i) {
        size_t length = strlen(stations[i].name) + 1;
        memcpy(at, stations[i].name, length); packed[i].name = at; at += length;
        length = strlen(stations[i].url) + 1;
        memcpy(at, stations[i].url, length); packed[i].url = at; at += length;
        packed[i].frequency = stations[i].frequency;
    }
    return packed;
}
