#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

enum { FIRMWARE_ID_BYTES = 32, FIRMWARE_CHUNK_BYTES = 1024 };

typedef enum { FIRMWARE_BLE = 1, FIRMWARE_WIFI } firmware_transport_t;

esp_err_t firmware_update_init(void);
esp_err_t firmware_update_confirm_boot(void);
const uint8_t *firmware_update_running_id(void);
// Optional transfer workspace. Callers fall back to a smaller buffer when unavailable.
void *firmware_update_alloc_buffer(size_t bytes);
esp_err_t firmware_update_begin(firmware_transport_t transport, size_t length);
esp_err_t firmware_update_write(firmware_transport_t transport, const void *data, size_t length);
bool firmware_update_payload_ready(firmware_transport_t transport);
esp_err_t firmware_update_finish(firmware_transport_t transport);
void firmware_update_abort(firmware_transport_t transport);
// Returns true while a transfer or the delayed reboot owns the device.
bool firmware_update_poll(void);
