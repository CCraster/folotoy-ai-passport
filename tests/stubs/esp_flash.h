#pragma once
#include <stdint.h>
#include "esp_err.h"
esp_err_t esp_flash_read(void *chip, void *buffer, uint32_t address, uint32_t length);
