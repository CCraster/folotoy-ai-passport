#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "radio_catalog.h"
#include "radio_meter.h"

static unsigned parse(const char *json, bool valid)
{
    radio_station_t stations[RADIO_STATIONS_MAX] = {0};
    radio_catalog_parser_t parser = {.stations=stations};
    // 单字节分片覆盖转义字符串、中文 UTF-8、对象和 HTTP 分片边界。
    for (size_t i = 0; i < strlen(json); ++i) radio_catalog_feed(&parser, json+i, 1);
    assert(radio_catalog_complete(&parser) == valid);
    return parser.count;
}

int main(void)
{
    radio_meter_t meter={0};uint8_t levels[RADIO_LEVEL_BANDS];int16_t signal[18*32];
    memset(signal,0,sizeof signal);radio_meter_update(&meter,signal,18*32,levels);
    for(unsigned i=0;i<sizeof levels;++i)assert(levels[i]==0);
    for(unsigned i=0;i<18*32;++i)signal[i]=i%2?128:-128;
    radio_meter_update(&meter,signal,18*32,levels);
    for(unsigned i=0;i<sizeof levels;++i)assert(levels[i]==25); // 低电平真实信号可见，不填充随机动画。
    for(unsigned i=0;i<18*32;++i)signal[i]=INT16_MIN;
    radio_meter_update(&meter,signal,18*32,levels);
    for(unsigned i=0;i<sizeof levels;++i)assert(levels[i]==100);
    memset(signal,0,sizeof signal);radio_meter_update(&meter,signal,18*32,levels);
    for(unsigned i=0;i<sizeof levels;++i)assert(levels[i]==0);
    const char *good = "[{\"name\":\"上海音乐 } \\\"FM\",\"codec\":\"MP3\",\"url_resolved\":\"http://radio.example/live.mp3\",\"hls\":0,\"lastcheckok\":1}]";
    assert(parse(good, true) == 1);
    radio_station_t stations[RADIO_STATIONS_MAX] = {0};
    radio_catalog_parser_t parser = {.stations=stations};
    const char *normalized = "[{\"name\":\"one\",\"codec\":\"MP3\",\"url\":\"https://lhttp.qingting.fm/live/1.mp3\"},"
        "{\"name\":\"duplicate\",\"codec\":\"MP3\",\"url\":\"http://lhttp.qingting.fm/live/1.mp3\"},"
        "{\"name\":\"other\",\"codec\":\"MP3\",\"url\":\"https://otherqingting.fm/live.mp3\"}]";
    radio_catalog_feed(&parser, normalized, strlen(normalized));
    assert(radio_catalog_complete(&parser) && parser.count == 2);
    assert(!strcmp(stations[0].url, "http://lhttp.qingting.fm/live/1.mp3"));
    assert(!strcmp(stations[1].url, "https://otherqingting.fm/live.mp3"));
    assert(parse("[]", true) == 0);
    assert(parse("[{\"name\":\"AAC\",\"codec\":\"AAC\",\"url\":\"https://radio.example\"}]", true) == 0);
    assert(parse("[{\"name\":\"bad\",\"codec\":\"MP3\",\"url\":\"file:///etc/passwd\"}]", true) == 0);
    assert(parse("[{},]", false) == 0);
    assert(parse("[{]", false) == 0);
    assert(parse("[{\"name\":\"cut", false) == 0);
    assert(parse("[]garbage", false) == 0);
    assert(parse("[{\"nested\":[[[[[[[[[[[[[[[[[0]]]]]]]]]]]]]]]]]}]", false) == 0);
    assert(!radio_stream_url_valid("http:///missing-host"));
    assert(!radio_stream_url_valid("https://user:pass@radio.example/"));
    assert(!radio_stream_url_valid("http://radio.example/\r\nHeader: value"));
    assert(radio_stream_url_valid("https://radio.example/live.mp3?city=sh"));
    assert(radio_text_valid("城市电台 Shanghai"));
    assert(!radio_text_valid("\xc0\xaf"));
    assert(!radio_text_valid("\xed\xa0\x80"));
    assert(!radio_text_valid("\xf4\x90\x80\x80"));
    assert(!radio_text_valid("truncated\xe4\xb8"));
    assert(!radio_text_valid("line\nfeed"));
    // 过大的单台对象被跳过，下一台仍能解析，缓存大小保持固定。
    char *large = malloc(6000); assert(large);
    strcpy(large, "[{\"padding\":\""); memset(large+13, 'x', 5000);
    strcpy(large+5013, "\"},"); strcat(large, good+1);
    assert(parse(large, true) == 1); free(large);
    assert(radio_frequency("上海经典音乐广播 FM94.7") == 947);
    assert(radio_frequency("Shanghai FM 101") == 1010);
    assert(radio_frequency("音乐 103.5") == 1035);
    assert(radio_frequency("城市 971") == 971);
    assert(radio_frequency("广播 101") == 1010);
    assert(radio_frequency("中国之声") == 0);
    assert(radio_frequency("编号 12345678901234567890") == 0);
    assert(radio_frequency("Podcast 2026") == 0);
    radio_station_t *source = calloc(RADIO_STATIONS_MAX, sizeof *source); assert(source);
    for (unsigned i = 0; i < RADIO_STATIONS_MAX; ++i) {
        snprintf(source[i].name, sizeof source[i].name, "频道 %u", i);
        snprintf(source[i].url, sizeof source[i].url, "http://radio.example/%u.mp3", i);
        source[i].frequency = 900 + i;
    }
    radio_cached_station_t *packed = radio_catalog_pack(source, RADIO_STATIONS_MAX); assert(packed);
    free(source); // 缓存独立拥有字符串；原目录释放后仍可用，ASan 检查悬空引用。
    for (unsigned i = 0; i < RADIO_STATIONS_MAX; ++i) {
        char name[32], url[64]; snprintf(name, sizeof name, "频道 %u", i);
        snprintf(url, sizeof url, "http://radio.example/%u.mp3", i);
        assert(!strcmp(packed[i].name, name) && !strcmp(packed[i].url, url));
        assert(packed[i].frequency == 900 + i);
    }
    free(packed);
    puts("Radio catalog passed: chunking, UTF-8, URLs, malformed/truncated data and bounded entries.");
}
