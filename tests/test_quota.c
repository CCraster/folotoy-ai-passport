#include "passport.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    uint8_t packet[] = {1,7,3,0,104,211,13,107,0,241,83,101};
    reset_snapshot_t value;
    assert(decode_reset_packet(packet, sizeof packet, &value));
    assert(value.count == 3 && value.known && value.complete && value.updated_at == 1700000000);
    assert(value.expires_at == 1796068200);
    assert(!decode_reset_packet(packet, 11, &value));
    packet[0] = 2; assert(!decode_reset_packet(packet, 12, &value)); packet[0] = 1;
    packet[1] = 8; assert(!decode_reset_packet(packet, 12, &value));
    packet[1] = 0; assert(!decode_reset_packet(packet, 12, &value));
    packet[2] = 0; for (int i=4;i<8;++i) packet[i] = 0;
    assert(decode_reset_packet(packet, 12, &value) && !value.known);
    packet[1] = 5; assert(decode_reset_packet(packet, 12, &value) && value.known && value.count == 0);
    packet[1] = 3; assert(!decode_reset_packet(packet, 12, &value));
    packet[1] = 1; packet[2] = 4;
    assert(decode_reset_packet(packet, 12, &value) && !value.complete && !value.expires_at);
    packet[8] = packet[9] = packet[10] = packet[11] = 0;
    assert(!decode_reset_packet(packet, 12, &value));
    uint8_t status_packet[] = {1,15,2};
    sync_status_t status;
    assert(decode_sync_status(status_packet, sizeof status_packet, &status));
    assert(status.active == 2 && status.tasks_known && status.completed && status.needs_input && status.quota_failed);
    status_packet[1] = 10; // needs_input without completed must be rejected
    assert(!decode_sync_status(status_packet, sizeof status_packet, &status));
    status_packet[1] = 1;
    assert(!decode_sync_status(status_packet, sizeof status_packet, &status));
    status_packet[2] = 0;
    assert(decode_sync_status(status_packet, sizeof status_packet, &status) && !status.tasks_known && !status.needs_input && !status.disabled);
    status_packet[1] = 16; // codex disabled packet
    assert(decode_sync_status(status_packet, sizeof status_packet, &status) && status.disabled && !status.tasks_known);
    status_packet[1] = 17; // disabled with quota_failed must be rejected
    assert(!decode_sync_status(status_packet, sizeof status_packet, &status));
    status_packet[1] = 1;
    assert(!decode_sync_status(status_packet, 2, &status));

    // Antigravity Gemini 24-byte quota + credits packet checks.
    uint8_t agy_packet[AGY_QUOTA_BYTES] = {
        1, 6, // version=1, configured | credits_known
        0, 241, 83, 101, // updated_at = 1700000000
        44, 1, 89, 1, 241, 83, 101, // 300 min (5h), 89%, reset_at=1700000001
        96, 39, 96, 104, 211, 13, 107, // 10080 min (7d), 96%, reset_at=1796068200
        250, 0, 0, 0, // credits = 250
    };
    agy_quota_snapshot_t agy;
    assert(decode_agy_quota_packet(agy_packet, sizeof agy_packet, &agy));
    assert(agy.configured && agy.credits_known && !agy.quota_failed && agy.credits == 250);
    assert(agy.updated_at == 1700000000 && agy.windows[0].minutes == 300 && agy.windows[0].remaining == 89);
    assert(agy.windows[1].minutes == 10080 && agy.windows[1].remaining == 96 && agy.windows[1].reset_at == 1796068200);
    assert(!decode_agy_quota_packet(agy_packet, AGY_QUOTA_BYTES - 1, &agy));
    agy_packet[0] = 2; assert(!decode_agy_quota_packet(agy_packet, sizeof agy_packet, &agy)); agy_packet[0] = 1;
    agy_packet[1] = 8; assert(!decode_agy_quota_packet(agy_packet, sizeof agy_packet, &agy));
    agy_packet[1] = 4; assert(!decode_agy_quota_packet(agy_packet, sizeof agy_packet, &agy)); // credits != 0 when !credits_known
    agy_packet[20] = 0; assert(decode_agy_quota_packet(agy_packet, sizeof agy_packet, &agy) && !agy.credits_known);
    agy_packet[8] = 101; assert(!decode_agy_quota_packet(agy_packet, sizeof agy_packet, &agy)); agy_packet[8] = 89;
    uint8_t agy_unconfigured[AGY_QUOTA_BYTES] = {1};
    assert(decode_agy_quota_packet(agy_unconfigured, sizeof agy_unconfigured, &agy) && !agy.configured);
    agy_unconfigured[20] = 1;
    assert(!decode_agy_quota_packet(agy_unconfigured, sizeof agy_unconfigured, &agy));

    // Antigravity 4-byte task status packet checks.
    uint8_t agy_status_pkt[AGY_STATUS_BYTES] = {1, 15, 2, 0};
    agy_sync_status_t agy_status;
    assert(decode_agy_status(agy_status_pkt, sizeof agy_status_pkt, &agy_status));
    assert(agy_status.configured && agy_status.tasks_known && agy_status.completed && agy_status.needs_input && agy_status.active == 2);
    agy_status_pkt[1] = 11; // needs_input without completed must be rejected
    assert(!decode_agy_status(agy_status_pkt, sizeof agy_status_pkt, &agy_status));
    agy_status_pkt[1] = 7;
    agy_status_pkt[3] = 1; assert(!decode_agy_status(agy_status_pkt, sizeof agy_status_pkt, &agy_status)); agy_status_pkt[3] = 0;
    agy_status_pkt[1] = 1; assert(!decode_agy_status(agy_status_pkt, sizeof agy_status_pkt, &agy_status));
    agy_status_pkt[2] = 0; assert(decode_agy_status(agy_status_pkt, sizeof agy_status_pkt, &agy_status) && !agy_status.tasks_known);
    agy_status_pkt[1] = 2; assert(!decode_agy_status(agy_status_pkt, sizeof agy_status_pkt, &agy_status));
    assert(!decode_agy_status(agy_status_pkt, 3, &agy_status));

    puts("Quota protocol tests passed: version, flags, size, unknown/zero, missing expiry, timestamps and Gemini packets.");
}
