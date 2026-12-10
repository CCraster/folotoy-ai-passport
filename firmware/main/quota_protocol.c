#include "passport.h"

static uint32_t little32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool decode_reset_packet(const uint8_t *p, size_t length, reset_snapshot_t *out)
{
    if (length != 12 || p[0] != 1 || (p[1] & ~7)) return false;
    reset_snapshot_t value = {
        .known = (p[1] & 1) != 0, .complete = (p[1] & 4) != 0,
        .count = (uint16_t)p[2] | (uint16_t)p[3] << 8,
        .expires_at = little32(p + 4), .updated_at = little32(p + 8),
    };
    if (value.updated_at < 1700000000 || value.updated_at > 4102444800UL) return false;
    if (!value.known && (value.count || value.expires_at || value.complete)) return false;
    if ((bool)(p[1] & 2) != (value.expires_at != 0)) return false;
    if (value.expires_at && (!value.count || value.expires_at < 1700000000 || value.expires_at > 4102444800UL)) return false;
    *out = value;
    return true;
}


bool decode_sync_status(const uint8_t *p, size_t length, sync_status_t *out)
{
    if (length != SYNC_STATUS_BYTES || p[0] != 1 || (p[1] & ~31)) return false;
    sync_status_t value = {
        .active = p[2], .quota_failed = (p[1] & 1) != 0,
        .tasks_known = (p[1] & 2) != 0, .completed = (p[1] & 4) != 0,
        .needs_input = (p[1] & 8) != 0, .disabled = (p[1] & 16) != 0,
    };
    if (value.disabled && (value.quota_failed || value.tasks_known || value.active || value.completed || value.needs_input))
        return false;
    if (!value.tasks_known && (value.active || value.completed || value.needs_input)) return false;
    if (value.needs_input && !value.completed) return false;
    *out = value;
    return true;
}

static uint16_t little16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

static bool valid_epoch(uint32_t value)
{
    return value >= 1700000000UL && value <= 4102444800UL;
}

bool decode_agy_quota_packet(const uint8_t *p, size_t length, agy_quota_snapshot_t *out)
{
    if (length != AGY_QUOTA_BYTES || p[0] != 1 || (p[1] & ~7)) return false;
    agy_quota_snapshot_t value = {
        .updated_at = little32(p + 2),
        .credits = little32(p + 20),
        .quota_failed = (p[1] & 1) != 0,
        .credits_known = (p[1] & 2) != 0,
        .configured = (p[1] & 4) != 0,
    };
    if (!value.credits_known && value.credits) return false;
    if (value.updated_at && !valid_epoch(value.updated_at)) return false;
    for (size_t i = 0; i < 2; ++i) {
        const uint8_t *w = p + 6 + 7 * i;
        value.windows[i] = (quota_window_t){
            .minutes = little16(w),
            .remaining = w[2],
            .reset_at = little32(w + 3),
        };
        if (value.windows[i].remaining > 100) return false;
        if (!value.windows[i].minutes && (value.windows[i].remaining || value.windows[i].reset_at)) return false;
        if (value.windows[i].reset_at && !valid_epoch(value.windows[i].reset_at)) return false;
    }
    if (!value.configured && (value.updated_at || value.quota_failed || value.credits_known || value.credits ||
                              value.windows[0].minutes || value.windows[1].minutes)) return false;
    *out = value;
    return true;
}

bool decode_agy_status(const uint8_t *p, size_t length, agy_sync_status_t *out)
{
    if (length != AGY_STATUS_BYTES || p[0] != 1 || (p[1] & ~15) || p[3] != 0) return false;
    agy_sync_status_t value = {
        .active = p[2],
        .configured = (p[1] & 1) != 0,
        .tasks_known = (p[1] & 2) != 0,
        .completed = (p[1] & 4) != 0,
        .needs_input = (p[1] & 8) != 0,
    };
    if (!value.tasks_known && (value.active || value.completed || value.needs_input)) return false;
    if (!value.configured && (value.tasks_known || value.active || value.completed || value.needs_input)) return false;
    if (value.needs_input && !value.completed) return false;
    *out = value;
    return true;
}
