#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RADIO_STATIONS_MAX 10
typedef struct { char name[128], url[384]; uint16_t frequency; } radio_station_t;

// 逐个解析目录对象，峰值仅保留一台的 JSON；避免完整目录与解码器占用叠加。
typedef struct {
    radio_station_t *stations;
    unsigned count, depth, used;
    bool started, finished, quoted, escaped, overflow, failed, expect_value, has_entries;
    char entry[4096];
} radio_catalog_parser_t;
void radio_catalog_feed(radio_catalog_parser_t *parser, const char *data, size_t length);
bool radio_catalog_complete(const radio_catalog_parser_t *parser);
uint16_t radio_frequency(const char *name);
bool radio_stream_url_valid(const char *url);
bool radio_text_valid(const char *text);

// 已校验目录的紧凑副本，数组与全部字符串由一次分配持有，调用方 free() 释放。
// count 来自解析器，范围为 1..RADIO_STATIONS_MAX。
typedef struct { const char *name, *url; uint16_t frequency; } radio_cached_station_t;
radio_cached_station_t *radio_catalog_pack(const radio_station_t *stations, unsigned count);
