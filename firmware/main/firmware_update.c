#include "firmware_update.h"
#include "radio.h"

#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define HEADER_SIZE (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t))

static SemaphoreHandle_t lock;
static bool boot_confirmed;
static const esp_partition_t *target;
static esp_ota_handle_t handle;
static firmware_transport_t owner;
static size_t expected, received;
static int64_t started_at, last_write, reboot_at;
static uint8_t header[HEADER_SIZE];

esp_err_t firmware_update_init(void)
{
    lock = xSemaphoreCreateMutex();
    return lock ? ESP_OK : ESP_ERR_NO_MEM;
}

const uint8_t *firmware_update_running_id(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool confirmed = boot_confirmed;
    xSemaphoreGive(lock);
    return confirmed ? esp_app_get_description()->app_elf_sha256 : NULL;
}

void *firmware_update_alloc_buffer(size_t bytes)
{
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const size_t reserve = 16 * 1024;
    size_t available = heap_caps_get_free_size(caps);
    // Leave headroom for the display, network stack and BLE. Total free space alone
    // cannot tell us whether a contiguous buffer is available.
    if (!bytes || available < reserve || bytes > available - reserve ||
        bytes > heap_caps_get_largest_free_block(caps)) return NULL;
    void *buffer = heap_caps_malloc(bytes, caps);
    if (buffer && heap_caps_get_free_size(caps) < reserve) {
        free(buffer);
        return NULL;
    }
    return buffer;
}

esp_err_t firmware_update_confirm_boot(void)
{
    esp_ota_img_states_t state;
    esp_err_t err = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state);
    if (err == ESP_ERR_NOT_FOUND || err == ESP_ERR_NOT_SUPPORTED) err = ESP_OK;
    else if (err == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        xSemaphoreTake(lock, portMAX_DELAY);
        boot_confirmed = true;
        xSemaphoreGive(lock);
    }
    return err;
}

static void abort_transfer(void)
{
    if (handle) esp_ota_abort(handle);
    handle = 0;
    owner = 0;
}

esp_err_t firmware_update_begin(firmware_transport_t transport, size_t length)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (boot_confirmed && !owner && !reboot_at) {
        target = esp_ota_get_next_update_partition(NULL);
        if (!target) err = ESP_ERR_NOT_FOUND;
        else if (esp_partition_check_identity(target, esp_ota_get_running_partition()))
            err = ESP_ERR_INVALID_STATE;
        else if (length < HEADER_SIZE || length > target->size) err = ESP_ERR_INVALID_SIZE;
        else {
            // Flash is touched only after the complete application descriptor is received.
            expected = length;
            received = 0;
            owner = transport;
            started_at = last_write = esp_timer_get_time();
            err = ESP_OK;
        }
    }
    xSemaphoreGive(lock);
    if (err == ESP_OK) {
        err = radio_prepare_update();
        if (err != ESP_OK) firmware_update_abort(transport);
    }
    return err;
}

static esp_err_t open_image(void)
{
    esp_image_header_t image;
    esp_app_desc_t app;
    memcpy(&image, header, sizeof image);
    memcpy(&app, header + HEADER_SIZE - sizeof app, sizeof app);
    if (image.magic != ESP_IMAGE_HEADER_MAGIC || image.chip_id != ESP_CHIP_ID_ESP32C3 ||
        !image.hash_appended || app.magic_word != ESP_APP_DESC_MAGIC_WORD ||
        strncmp(app.project_name, "folotoy_passport", sizeof app.project_name) ||
        strncmp(app.version, "ota1-", 5)) return ESP_ERR_INVALID_VERSION;
    // Wi-Fi can use Flash block erase for the known image length. BLE keeps short
    // erases between packets so that link events can run during the transfer.
    esp_err_t err = esp_ota_begin(target, owner == FIRMWARE_WIFI ? expected : OTA_WITH_SEQUENTIAL_WRITES, &handle);
    return err == ESP_OK ? esp_ota_write(handle, header, sizeof header) : err;
}

esp_err_t firmware_update_write(firmware_transport_t transport, const void *data, size_t length)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (owner != transport || reboot_at) goto done;
    if (!length || length > expected - received) {
        err = ESP_ERR_INVALID_SIZE;
    } else {
        err = ESP_OK;
        if (received < sizeof header) {
            size_t count = sizeof header - received;
            if (count > length) count = length;
            memcpy(header + received, data, count);
            received += count;
            data = (const uint8_t *)data + count;
            length -= count;
            if (received == sizeof header) err = open_image();
        }
        if (err == ESP_OK && length) {
            err = esp_ota_write(handle, data, length);
            received += length;
        }
        last_write = esp_timer_get_time();
    }
    if (err != ESP_OK) abort_transfer();
done:
    xSemaphoreGive(lock);
    return err;
}

bool firmware_update_payload_ready(firmware_transport_t transport)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ready = owner == transport && handle && received == expected && !reboot_at;
    xSemaphoreGive(lock);
    return ready;
}

esp_err_t firmware_update_finish(firmware_transport_t transport)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (owner != transport || reboot_at) goto done;
    if (received == expected && handle) {
        err = esp_ota_end(handle);
        handle = 0;
        if (err == ESP_OK) {
            esp_partition_pos_t partition = {.offset = target->address, .size = target->size};
            esp_image_metadata_t metadata;
            err = esp_image_get_metadata(&partition, &metadata);
            if (err == ESP_OK && metadata.image_len != received) err = ESP_ERR_INVALID_SIZE;
        }
        if (err == ESP_OK) err = esp_ota_set_boot_partition(target);
    }
    if (err == ESP_OK) reboot_at = esp_timer_get_time() + 2000000;
    else abort_transfer();
    ESP_LOGI("ota", "Finalize %u bytes via %u in %lld ms: %s", (unsigned)received, transport,
             (esp_timer_get_time() - started_at) / 1000, esp_err_to_name(err));
done:
    xSemaphoreGive(lock);
    return err;
}

void firmware_update_abort(firmware_transport_t transport)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (owner == transport && !reboot_at) abort_transfer();
    xSemaphoreGive(lock);
}

bool firmware_update_poll(void)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    const int64_t now = esp_timer_get_time();
    bool reboot = reboot_at && now >= reboot_at;
    if (owner && !reboot_at && now - last_write > 30000000) abort_transfer();
    bool busy = owner != 0;
    xSemaphoreGive(lock);
    if (reboot) esp_restart();
    return busy;
}
