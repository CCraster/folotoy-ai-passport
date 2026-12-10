#include "music.h"
#include "passport.h"
#include "radio.h"

#include <math.h>
#include <assert.h>
#include <string.h>
#include "bsp_audio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

const music_preset_t music_presets[MUSIC_PRESET_COUNT] = {
    {"清晨", "Morning:d=8,o=5,b=140:c,e,g,4c6", "Morning"},
    {"星光", "Starlight:d=16,o=6,b=160:e,g,8c7", "Starlight"},
    {"跃动", "Bounce:d=16,o=5,b=156:a6,e6,8p,c6,a,8p,8e,8a", "Bounce"},
};

const char *music_preset_name(unsigned selection)
{
    return ui_text(music_presets[selection].name, music_presets[selection].english_name);
}

static boot_music_config_t current = {.enabled = 1};
static bool completion_enabled = true;
static uint8_t completion_volume = MUSIC_VOLUME_FOLLOW;
static uint8_t stored_completion_volume = MUSIC_VOLUME_FOLLOW;
// 独立音量随播放命令传递，避免覆盖开机音乐与系统音量。
typedef struct {
    music_score_t score;
    uint8_t volume;
    uint32_t capture_session;
    bool radio_overlay;
    bool bell_decay;
} audio_command_t;
static nvs_handle_t store;
static SemaphoreHandle_t config_lock;
static QueueHandle_t playback;
static SemaphoreHandle_t audio_stopped;
static esp_err_t shutdown_result;
#define AUDIO_SHUTDOWN UINT16_MAX
static portMUX_TYPE capture_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t capture_session;
static meow_voice_t capture_voice;
static portMUX_TYPE volume_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t output_volume;
static int16_t sine_table[256];
static const char *TAG = "music";
static audio_command_t interrupted_command;
static bool has_interrupted_command;
static struct {
    music_note_t notes[3];
    unsigned count, note, sample;
    uint32_t phase;
    uint32_t step;
    uint8_t volume;
    bool bell_decay;
    float decay, decay_mul, decay2, decay2_mul;
} overlay;

uint8_t music_volume(void)
{
    portENTER_CRITICAL(&volume_lock);
    uint8_t result = output_volume;
    portEXIT_CRITICAL(&volume_lock);
    return result;
}

void music_set_volume(uint8_t volume)
{
    portENTER_CRITICAL(&volume_lock);
    output_volume = volume;
    portEXIT_CRITICAL(&volume_lock);
}

bool music_validate(const boot_music_config_t *config, music_score_t *score)
{
    if (config->enabled > 1 || config->selection > MUSIC_CUSTOM) return false;
    size_t length = strnlen(config->custom, sizeof config->custom);
    if (length == sizeof config->custom) return false;
    if (length && !rtttl_parse(config->custom, length, score)) return false;
    if (config->selection == MUSIC_CUSTOM) return length != 0;
    const char *text = music_presets[config->selection].rtttl;
    return rtttl_parse(text, strlen(text), score);
}

boot_music_config_t music_config(void)
{
    xSemaphoreTake(config_lock, portMAX_DELAY);
    boot_music_config_t result = current;
    xSemaphoreGive(config_lock);
    return result;
}

boot_music_status_t music_status(void)
{
    xSemaphoreTake(config_lock, portMAX_DELAY);
    boot_music_status_t result = {current.enabled, current.selection, current.custom[0] != 0};
    xSemaphoreGive(config_lock);
    return result;
}

void music_stop(void)
{
    if (playback) {
        audio_command_t stop = {0};
        xQueueOverwrite(playback, &stop);
    }
}

void music_radio_refresh(void) { music_stop(); }
static bool audio_interrupted(void) { return uxQueueMessagesWaiting(playback) != 0; }

esp_err_t music_prepare_deep_sleep(void)
{
    if (!playback) return bsp_audio_prepare_deep_sleep();
    audio_command_t command = {.score.count = AUDIO_SHUTDOWN};
    xQueueOverwrite(playback, &command);
    if (xSemaphoreTake(audio_stopped, pdMS_TO_TICKS(3000)) != pdTRUE) return ESP_ERR_TIMEOUT;
    return shutdown_result;
}

// 保存成功后才替换运行态；网页和机身按键共享此配置入口。
static esp_err_t save_locked(const boot_music_config_t *config)
{
    esp_err_t err = nvs_set_blob(store, "boot_music", config, sizeof *config);
    if (err == ESP_OK) err = nvs_commit(store);
    if (err == ESP_OK) {
        current = *config;
        music_stop();
    } else ESP_LOGE(TAG, "Save boot music: %s", esp_err_to_name(err));
    return err;
}

esp_err_t music_save(const boot_music_config_t *config)
{
    music_score_t score;
    if (!music_validate(config, &score)) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(config_lock, portMAX_DELAY);
    esp_err_t err = save_locked(config);
    xSemaphoreGive(config_lock);
    return err;
}

esp_err_t music_toggle(void)
{
    xSemaphoreTake(config_lock, portMAX_DELAY);
    boot_music_config_t next = current;
    next.enabled = !next.enabled;
    esp_err_t err = save_locked(&next);
    xSemaphoreGive(config_lock);
    return err;
}

esp_err_t music_next(void)
{
    xSemaphoreTake(config_lock, portMAX_DELAY);
    boot_music_config_t next = current;
    next.selection = (next.selection + 1) % (next.custom[0] ? MUSIC_PRESET_COUNT + 1 : MUSIC_PRESET_COUNT);
    esp_err_t err = save_locked(&next);
    xSemaphoreGive(config_lock);
    return err;
}

esp_err_t music_preview(const boot_music_config_t *config)
{
    audio_command_t command = {.volume = MUSIC_VOLUME_FOLLOW};
    if (!music_validate(config, &command.score)) return ESP_ERR_INVALID_ARG;
    if (!playback) return ESP_ERR_INVALID_STATE;
    if (!music_volume()) return ESP_ERR_NOT_ALLOWED;
    xQueueOverwrite(playback, &command);
    return ESP_OK;
}

esp_err_t music_select(uint8_t selection)
{
    xSemaphoreTake(config_lock, portMAX_DELAY);
    boot_music_config_t next = current;
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (selection < MUSIC_PRESET_COUNT || (selection == MUSIC_CUSTOM && next.custom[0])) {
        next.selection = selection;
        err = save_locked(&next);
    }
    xSemaphoreGive(config_lock);
    return err;
}

esp_err_t music_preview_current(void)
{
    boot_music_config_t config = music_config();
    return music_preview(&config);
}

esp_err_t music_preview_selection(uint8_t selection)
{
    boot_music_config_t config = music_config();
    config.selection = selection;
    return music_preview(&config);
}

void music_boot(void)
{
    boot_music_config_t config = music_config();
    if (config.enabled && music_volume()) {
        esp_err_t err = music_preview(&config);
        if (err != ESP_OK) ESP_LOGW(TAG, "Boot music: %s", esp_err_to_name(err));
    }
}

bool music_completion_enabled(void)
{
    xSemaphoreTake(config_lock, portMAX_DELAY);
    bool result = completion_enabled;
    xSemaphoreGive(config_lock);
    return result;
}

esp_err_t music_set_completion_enabled(bool enabled)
{
    xSemaphoreTake(config_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (completion_enabled != enabled) {
        err = nvs_set_u8(store, "task_sound", enabled);
        if (err == ESP_OK) err = nvs_commit(store);
        if (err == ESP_OK) completion_enabled = enabled;
    }
    xSemaphoreGive(config_lock);
    return err;
}

uint8_t music_completion_volume(void)
{
    xSemaphoreTake(config_lock, portMAX_DELAY);
    uint8_t result = completion_volume;
    xSemaphoreGive(config_lock);
    return result;
}

esp_err_t music_set_completion_volume(uint8_t volume)
{
    if (volume > 100 && volume != MUSIC_VOLUME_FOLLOW) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(config_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (stored_completion_volume != volume) {
        err = nvs_set_u8(store, "task_volume", volume);
        if (err == ESP_OK) err = nvs_commit(store);
        if (err == ESP_OK) stored_completion_volume = volume;
    }
    if (err == ESP_OK) completion_volume = volume;
    xSemaphoreGive(config_lock);
    return err;
}

void music_apply_completion_volume(uint8_t volume)
{
    assert(volume <= 100 || volume == MUSIC_VOLUME_FOLLOW);
    xSemaphoreTake(config_lock, portMAX_DELAY);
    completion_volume = volume;
    xSemaphoreGive(config_lock);
}

static uint8_t playback_volume(uint8_t volume)
{
    return volume == MUSIC_VOLUME_FOLLOW ? music_volume() : volume;
}

esp_err_t music_preview_completion(void)
{
    if (!playback) return ESP_ERR_INVALID_STATE;
    const audio_command_t command = {
        // D5、F♯5、G5，前两音短促，最后一音落在主音上。
        .score = {.count = 3, .notes = {{587, 80}, {740, 100}, {784, 250}}},
        .volume = music_completion_volume(),
        .radio_overlay = true,
    };
    if (!playback_volume(command.volume)) return ESP_ERR_NOT_ALLOWED;
    xQueueOverwrite(playback, &command);
    return ESP_OK;
}

static bool interrupt_radio(void)
{
    if (has_interrupted_command) return true;
    if (!audio_interrupted()) return false;
    if (!xQueueReceive(playback, &interrupted_command, 0)) return false;
    if (interrupted_command.radio_overlay && radio_audio_playing()) {
        assert(interrupted_command.score.count == sizeof overlay.notes / sizeof *overlay.notes);
        overlay.count = interrupted_command.score.count;
        memcpy(overlay.notes, interrupted_command.score.notes, sizeof overlay.notes);
        overlay.note = overlay.sample = overlay.phase = 0;
        overlay.volume = interrupted_command.volume;
        overlay.bell_decay = interrupted_command.bell_decay;
        ESP_LOGI(TAG, "Task chime mixed over radio");
        return false;
    }
    // 保存已出队的控制命令，回到外层任务后执行；后续到达的新命令仍优先。
    has_interrupted_command = true;
    return true;
}

static int32_t relative_volume_gain(uint8_t requested, uint8_t hardware)
{
    if (!requested) return 0;
    float db = ((int)requested - (int)hardware) * BSP_AUDIO_VOLUME_RANGE_DB / 100.0f;
    return lroundf(powf(10.0f, db / 20.0f) * 32768.0f);
}

uint8_t music_mix_radio(int16_t *pcm, size_t samples, uint32_t sample_rate)
{
    uint8_t radio = radio_volume();
    xSemaphoreTake(config_lock, portMAX_DELAY);
    bool alerts = completion_enabled; uint8_t configured = completion_volume;
    xSemaphoreGive(config_lock);
    uint8_t reserved = alerts ? playback_volume(configured) : 0;
    bool overlay_active = overlay.note < overlay.count;
    uint8_t chime = overlay_active ? playback_volume(overlay.volume) : reserved;
    uint8_t volume = radio > reserved ? radio : reserved;
    if (chime > volume) volume = chime;
    // 正常收听也预留提示音的硬件增益，避免提示开始时把 DMA 中排队的电台突然放大。
    if ((!radio && !overlay_active) || !volume) {
        memset(pcm, 0, samples * sizeof *pcm);
        if (!volume) overlay.note = overlay.count;
        return 0;
    }
    static uint8_t cached_radio = UINT8_MAX, cached_chime = UINT8_MAX, cached_output = UINT8_MAX;
    static int32_t radio_gain, chime_gain;
    if (radio != cached_radio || chime != cached_chime || volume != cached_output) {
        radio_gain = relative_volume_gain(radio, volume);
        chime_gain = relative_volume_gain(chime, volume);
        cached_radio = radio; cached_chime = chime; cached_output = volume;
    }
    for (size_t i = 0; i < samples; ++i) {
        bool active = overlay.note < overlay.count;
        int32_t mixed = (int32_t)pcm[i] * radio_gain / 32768;
        if (active) mixed = mixed * 35 / 100;
        if (active) {
            music_note_t note = overlay.notes[overlay.note];
            unsigned duration = note.duration_ms * sample_rate / 1000;
            if (!overlay.sample) {
                overlay.step = ((uint64_t)note.hz << 32) / sample_rate;
                if (overlay.bell_decay && duration) {
                    overlay.decay = overlay.decay2 = 1.0f;
                    overlay.decay_mul = expf(-4.2f / (float)duration);
                    overlay.decay2_mul = expf(-6.0f / (float)duration);
                }
            }
            if (overlay.bell_decay) {
                unsigned attack_len = sample_rate / 200;
                unsigned tail_len = sample_rate / 100;
                int envelope = overlay.sample < attack_len ? (int)(overlay.sample * 256 / (attack_len ? attack_len : 1)) : 256;
                if (duration - overlay.sample < tail_len) {
                    int tail = (int)((duration - overlay.sample) * 256 / (tail_len ? tail_len : 1));
                    if (tail < envelope) envelope = tail;
                }
                if (note.hz) {
                    float wave = (0.85f * (float)sine_table[overlay.phase >> 24] +
                                  0.15f * (float)sine_table[(overlay.phase << 1) >> 24] * overlay.decay2) *
                                 overlay.decay * 1.35f;
                    mixed += (int32_t)wave * envelope / 256 * chime_gain / 32768;
                }
                overlay.decay *= overlay.decay_mul;
                overlay.decay2 *= overlay.decay2_mul;
            } else {
                unsigned voiced = duration * 9 / 10;
                unsigned fade = sample_rate / 200;
                int envelope = overlay.sample < fade ? overlay.sample * 256 / fade : 256;
                if (overlay.sample < voiced && voiced - overlay.sample < fade)
                    envelope = (voiced - overlay.sample) * 256 / fade;
                if (note.hz && overlay.sample < voiced)
                    mixed += (int32_t)sine_table[overlay.phase >> 24] * envelope / 256 * chime_gain / 32768;
            }
            overlay.phase += overlay.step;
            if (++overlay.sample >= duration) { ++overlay.note; overlay.sample = overlay.phase = 0; }
        }
        pcm[i] = mixed > INT16_MAX ? INT16_MAX : mixed < INT16_MIN ? INT16_MIN : mixed;
    }
    return volume;
}

void music_completion_chime(void)
{
    if (music_completion_enabled() && music_preview_completion() == ESP_OK)
        ESP_LOGI(TAG, "Task completion chime queued");
}

void music_attention_chime(void)
{
    if (!playback || !music_completion_enabled()) return;
    // 方案 1：清脆铃声双敲（D6 220ms + 休止 80ms + D6 340ms，带自然余韵衰减与泛音），与任务完成三连音清晰区分。
    const audio_command_t command = {
        .score = {.count = 3, .notes = {{1175, 220}, {0, 80}, {1175, 340}}},
        .volume = music_completion_volume(),
        .radio_overlay = true,
        .bell_decay = true,
    };
    if (!playback_volume(command.volume)) return;
    xQueueOverwrite(playback, &command);
    ESP_LOGI(TAG, "Attention chime queued");
}

void music_volume_sample(void)
{
    if (!playback) return;
    static const audio_command_t command = {
        .score = {.count = 1, .notes = {{784, 80}}}, .volume = MUSIC_VOLUME_FOLLOW,
    };
    xQueueOverwrite(playback, &command);
}

static esp_err_t play_score(const audio_command_t *command)
{
    const music_score_t *score = &command->score;
    uint8_t volume = playback_volume(command->volume);
    if (!volume) return ESP_OK;
    esp_err_t err = bsp_audio_wake();
    if (err == ESP_OK) err = bsp_audio_set_format(16000, 16, 1);
    if (err != ESP_OK) return err;
    bsp_audio_set_volume(volume);
    int16_t pcm[512];
    for (size_t n = 0; n < score->count; ++n) {
        music_note_t note = score->notes[n];
        uint32_t samples = note.duration_ms * 16u;
        uint32_t voiced = samples * 9 / 10, phase = 0;
        uint32_t step = ((uint64_t)note.hz << 32) / 16000;
        float decay = 1.0f, decay2 = 1.0f;
        float decay_mul = command->bell_decay && samples ? expf(-4.2f / (float)samples) : 1.0f;
        float decay2_mul = command->bell_decay && samples ? expf(-6.0f / (float)samples) : 1.0f;
        for (uint32_t offset = 0; offset < samples;) {
            // 每 32 ms 检查新命令，换曲、停止和静音均可及时打断。
            if (uxQueueMessagesWaiting(playback)) return ESP_OK;
            uint8_t updated = playback_volume(command->volume);
            if (!updated) return ESP_OK;
            if (updated != volume) { volume = updated; bsp_audio_set_volume(volume); }
            size_t count = samples - offset < 512 ? samples - offset : 512;
            for (size_t i = 0; i < count; ++i) {
                uint32_t at = offset + i;
                if (command->bell_decay) {
                    int envelope = at < 80 ? (int)(at * 256 / 80) : 256;
                    if (samples - at < 160) {
                        int tail = (int)((samples - at) * 256 / 160);
                        if (tail < envelope) envelope = tail;
                    }
                    if (note.hz) {
                        float wave = (0.85f * (float)sine_table[phase >> 24] +
                                      0.15f * (float)sine_table[(phase << 1) >> 24] * decay2) *
                                     decay * 1.35f;
                        int32_t sample = (int32_t)wave * envelope / 256;
                        pcm[i] = (int16_t)(sample > INT16_MAX ? INT16_MAX : sample < INT16_MIN ? INT16_MIN : sample);
                    } else {
                        pcm[i] = 0;
                    }
                    decay *= decay_mul;
                    decay2 *= decay2_mul;
                } else {
                    int envelope = 256;
                    if (at < 80) envelope = at * 256 / 80;
                    if (at < voiced && voiced - at < 240 && (int)((voiced - at) * 256 / 240) < envelope)
                        envelope = (voiced - at) * 256 / 240;
                    pcm[i] = note.hz && at < voiced ? sine_table[phase >> 24] * envelope / 256 : 0;
                }
                phase += step;
            }
            err = bsp_audio_write(pcm, count * sizeof *pcm);
            if (err != ESP_OK) return err;
            offset += count;
        }
    }
    return ESP_OK;
}

esp_err_t music_game_capture(bool active)
{
    if (!playback) return ESP_ERR_INVALID_STATE;
    portENTER_CRITICAL(&capture_lock);
    uint32_t session = ++capture_session;
    if (!session) session = ++capture_session;
    capture_voice = (meow_voice_t){0};
    portEXIT_CRITICAL(&capture_lock);
    if (active) {
        const audio_command_t command = {.capture_session = session};
        xQueueOverwrite(playback, &command);
    }
    return ESP_OK;
}

meow_voice_t music_game_voice(void)
{
    portENTER_CRITICAL(&capture_lock);
    meow_voice_t voice = capture_voice;
    portEXIT_CRITICAL(&capture_lock);
    return voice;
}

static bool capture_publish(uint32_t session, meow_voice_t voice)
{
    portENTER_CRITICAL(&capture_lock);
    bool active = session == capture_session;
    if (active) capture_voice = voice;
    portEXIT_CRITICAL(&capture_lock);
    return active;
}

static esp_err_t capture_meow(uint32_t session)
{
    if (!capture_publish(session, (meow_voice_t){0})) return ESP_OK;
    bsp_audio_set_volume(0);
    esp_err_t err = bsp_audio_wake();
    if (err == ESP_OK) err = bsp_audio_set_format(16000, 16, 1);
    meow_detector_t detector = {0};
    int16_t pcm[MEOW_PCM_SAMPLES];
    unsigned warmup = 4; // 跳过 codec 启动后的前 40 ms。
    while (err == ESP_OK && !uxQueueMessagesWaiting(playback) && capture_publish(session, detector.voice)) {
        err = bsp_audio_read(pcm, sizeof pcm, 45);
        if (err == ESP_OK) {
            if (warmup) --warmup;
            else meow_detect(&detector, pcm);
        }
    }
    if (err != ESP_OK) capture_publish(session, (meow_voice_t){.failed = true});
    return err;
}

static void audio_worker(void *arg)
{
    audio_command_t command;
    for (;;) {
        esp_err_t err = bsp_audio_sleep();
        if (err != ESP_OK) ESP_LOGE(TAG, "Audio idle: %s", esp_err_to_name(err));
        if (!has_interrupted_command && !audio_interrupted() && radio_audio_wanted()) {
            radio_audio_run(interrupt_radio);
            continue;
        }
        radio_audio_idle();
        overlay.count = overlay.note = 0;
        if (has_interrupted_command && !audio_interrupted()) command = interrupted_command;
        else xQueueReceive(playback, &command, portMAX_DELAY);
        has_interrupted_command = false;
        if (command.score.count == AUDIO_SHUTDOWN) {
            // 所有 PCM 写入均已结束；由同一个任务完成音频总线的最后一次操作。
            shutdown_result = bsp_audio_prepare_deep_sleep();
            xSemaphoreGive(audio_stopped);
            for (;;) vTaskSuspend(NULL);
        }
        if (command.capture_session) {
            err = capture_meow(command.capture_session);
            if (err != ESP_OK) ESP_LOGE(TAG, "Game microphone: %s", esp_err_to_name(err));
            continue;
        }
        if (!command.score.count) continue;
        err = play_score(&command);
        if (err != ESP_OK) ESP_LOGE(TAG, "Music playback: %s", esp_err_to_name(err));
    }
}

esp_err_t music_init(uint8_t volume)
{
    config_lock = xSemaphoreCreateMutex();
    if (!config_lock) return ESP_ERR_NO_MEM;
    esp_err_t err = nvs_open("passport_v1", NVS_READWRITE, &store);
    if (err != ESP_OK) return err;
    boot_music_config_t saved = {0};
    size_t size = sizeof saved;
    err = nvs_get_blob(store, "boot_music", &saved, &size);
    music_score_t score;
    if (err == ESP_OK) {
        if (size != sizeof saved || !music_validate(&saved, &score)) return ESP_ERR_INVALID_ARG;
        current = saved;
    } else if (err != ESP_ERR_NVS_NOT_FOUND) return err;
    uint8_t task_sound = 1;
    err = nvs_get_u8(store, "task_sound", &task_sound);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return err;
    if (task_sound > 1) return ESP_ERR_INVALID_ARG;
    completion_enabled = task_sound != 0;
    uint8_t task_volume = MUSIC_VOLUME_FOLLOW;
    err = nvs_get_u8(store, "task_volume", &task_volume);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return err;
    if (task_volume > 100 && task_volume != MUSIC_VOLUME_FOLLOW) return ESP_ERR_INVALID_ARG;
    completion_volume = stored_completion_volume = task_volume;
    music_set_volume(volume);
    // 音频初始化失败只影响播放；配置入口仍可使用，设备其余功能继续运行。
    err = bsp_audio_init();
    if (err == ESP_OK) err = bsp_audio_set_format(16000, 16, 1);
    if (err != ESP_OK) { ESP_LOGE(TAG, "Audio init: %s", esp_err_to_name(err)); return ESP_OK; }
    for (size_t i = 0; i < 256; ++i) sine_table[i] = (int16_t)(sinf(i * 6.28318530718f / 256) * 6000);
    playback = xQueueCreate(1, sizeof(audio_command_t));
    if (!playback) return ESP_ERR_NO_MEM;
    audio_stopped = xSemaphoreCreateBinary();
    if (!audio_stopped) return ESP_ERR_NO_MEM;
    // C3 实测 MP3/混音调用峰值约 3.5 KiB，6 KiB 留出网络和错误路径余量。
    if (xTaskCreate(audio_worker, "passport_audio", 6144, NULL, 4, NULL) != pdPASS) {
        vQueueDelete(playback);
        playback = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
