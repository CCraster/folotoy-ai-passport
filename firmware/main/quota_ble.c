#include "passport.h"
#include "firmware_update.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_attr.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_l2cap.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"

void ble_store_config_init(void);

static const ble_uuid128_t service_id = BLE_UUID128_INIT(
    0x81,0xce,0x34,0x7a,0x31,0x5c,0xb9,0xa5,0xf7,0x49,0x45,0x4d,0x21,0x83,0x00,0x9b);
static const ble_uuid128_t data_id = BLE_UUID128_INIT(
    0x81,0xce,0x34,0x7a,0x31,0x5c,0xb9,0xa5,0xf7,0x49,0x45,0x4d,0x22,0x83,0x00,0x9b);
// "OTA\0" cannot be a valid Unix timestamp or the version of an existing sync packet.
static const uint8_t firmware_prefix[] = {'O', 'T', 'A', 0};

static uint8_t own_addr_type;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static bool connected;
static bool stopping;
static bool enabled = true;
static bool initialized;
static bool paired;
static SemaphoreHandle_t stop_done;
static esp_err_t stop_result;
static int passkey = -1;
static int64_t pairing_deadline;
static uint16_t connection_handle = BLE_HS_CONN_HANDLE_NONE;
static struct ble_npl_event pairing_changed;
static RTC_DATA_ATTR quota_snapshot_t snapshot;
static RTC_DATA_ATTR reset_snapshot_t resets;
static RTC_DATA_ATTR agy_quota_snapshot_t agy_snapshot;
static sync_status_t sync_status;
static agy_sync_status_t agy_sync_status;
static int64_t completion_until;
static uint8_t completion_source;

#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
enum { OTA_PSM = 0x81, OTA_MBUF_OVERHEAD = 64 };
static uint16_t ota_sdu_sizes[] = {1024, 2048, 4096};
static void *ota_mem;
static struct os_mempool ota_mempool;
static struct os_mbuf_pool ota_mbuf_pool;
static bool ota_stream_available, ota_large_stream_available;
static struct ble_l2cap_chan *ota_channel;
static struct ble_npl_event ota_release;

_Static_assert(CONFIG_BT_NIMBLE_L2CAP_COC_SDU_BUFF_COUNT == 1, "OTA reuses a single receive slot");

static void release_ota_buffer(struct ble_npl_event *event)
{
    if (ota_channel || !ota_mem || ota_mempool.mp_num_free != 1) return;
    os_mempool_unregister(&ota_mempool);
    free(ota_mem);
    ota_mem = NULL;
}

static int ota_stream_event(struct ble_l2cap_event *event, void *arg)
{
    uint16_t sdu_size = *(const uint16_t *)arg;
    switch (event->type) {
    case BLE_L2CAP_EVENT_COC_ACCEPT: {
        struct ble_gap_conn_desc peer;
        if (ota_channel || ble_gap_conn_find(event->accept.conn_handle, &peer) ||
            !peer.sec_state.bonded || !peer.sec_state.encrypted || !peer.sec_state.authenticated)
            return BLE_HS_EAUTHEN;
        release_ota_buffer(NULL);
        if (ota_mem) return BLE_HS_ENOMEM;
        size_t block_size = sdu_size + OTA_MBUF_OVERHEAD;
        ota_mem = firmware_update_alloc_buffer(OS_MEMPOOL_SIZE(1, block_size) * sizeof(os_membuf_t));
        if (!ota_mem) return BLE_HS_ENOMEM;
        int rc = os_mempool_init(&ota_mempool, 1, block_size, ota_mem, "ota_rx");
        if (rc) {
            free(ota_mem);
            ota_mem = NULL;
            return BLE_HS_ENOMEM;
        }
        rc = os_mbuf_pool_init(&ota_mbuf_pool, &ota_mempool, block_size, 1);
        struct os_mbuf *packet = rc == 0 ? os_mbuf_get_pkthdr(&ota_mbuf_pool, 0) : NULL;
        if (!packet) {
            release_ota_buffer(NULL);
            return BLE_HS_ENOMEM;
        }
        // With one receive slot, NimBLE takes ownership on recv_ready even if
        // the channel lookup fails. Its channel cleanup returns the mbuf.
        rc = ble_l2cap_recv_ready(event->accept.chan, packet);
        if (!rc) ota_channel = event->accept.chan;
        else ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &ota_release);
        return rc;
    }
    case BLE_L2CAP_EVENT_COC_CONNECTED:
        if (!event->connect.status) {
            const struct ble_gap_upd_params params = {
                .itvl_min = 12, .itvl_max = 24, .latency = 0, .supervision_timeout = 400,
            };
            // Ask for a 15–30 ms interval during bulk transfer; the Mac may keep its current interval.
            ble_gap_update_params(event->connect.conn_handle, &params);
            int rc = ble_gap_set_prefered_le_phy(event->connect.conn_handle, BLE_GAP_LE_PHY_2M_MASK,
                                                BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_CODED_ANY);
            ESP_LOGI("quota", "Encrypted OTA stream: %u-byte SDU, 2M PHY request=%d", sdu_size, rc);
        }
        break;
    case BLE_L2CAP_EVENT_COC_DATA_RECEIVED: {
        struct os_mbuf *packet = event->receive.sdu_rx;
        struct ble_l2cap_chan *channel = event->receive.chan;
        esp_err_t err = ESP_ERR_INVALID_SIZE;
        if (channel == ota_channel && packet && packet->om_len <= sdu_size &&
            OS_MBUF_PKTLEN(packet) == packet->om_len)
            err = firmware_update_write(FIRMWARE_BLE, packet->om_data, packet->om_len);
        int next = 0;
        if (err == ESP_OK) {
            // IDF 5.5.3 keeps the completed mbuf in the slot until rearmed or
            // disconnected. Reuse it so error cleanup can release it exactly once.
            packet->om_len = 0;
            OS_MBUF_PKTLEN(packet) = 0;
            next = ble_l2cap_recv_ready(channel, packet);
        }
        if (err != ESP_OK || next) {
            ESP_LOGW("quota", "OTA stream stopped: %s, next buffer=%d", esp_err_to_name(err), next);
            firmware_update_abort(FIRMWARE_BLE);
            ble_l2cap_disconnect(channel);
        }
        break;
    }
    case BLE_L2CAP_EVENT_COC_DISCONNECTED:
        if (ota_channel == event->disconnect.chan) {
            ota_channel = NULL;
            firmware_update_abort(FIRMWARE_BLE);
            // NimBLE releases its receive slot after the disconnect callback.
            ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &ota_release);
        }
        break;
    default:
        break;
    }
    return 0;
}
#endif

static uint32_t get_le(const uint8_t *bytes, size_t length)
{
    uint32_t result = 0;
    for (size_t i = 0; i < length; ++i) result |= (uint32_t)bytes[i] << (8 * i);
    return result;
}

static int receive_quota(uint16_t connection, uint16_t handle,
                         struct ble_gatt_access_ctxt *context, void *arg)
{
    uint8_t packet[20];
    uint16_t length;
    if (OS_MBUF_PKTLEN(context->om) != sizeof packet ||
        ble_hs_mbuf_to_flat(context->om, packet, sizeof packet, &length) != 0) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    quota_snapshot_t next = {.updated_at = get_le(packet, 4)};
    int16_t offset = (int16_t)get_le(packet + 4, 2);
    if (next.updated_at < 1700000000 || next.updated_at > 4102444800UL ||
        offset < -720 || offset > 840) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    for (size_t i = 0; i < 2; ++i) {
        const uint8_t *window = packet + 6 + 7 * i;
        next.windows[i] = (quota_window_t){
            .minutes = get_le(window, 2),
            .remaining = window[2],
            .reset_at = get_le(window + 3, 4),
        };
        if (next.windows[i].remaining > 100) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    set_clock(next.updated_at, offset);
    portENTER_CRITICAL(&lock);
    // A clock-only packet calibrates time while leaving the last quota visible.
    if (next.windows[0].minutes || next.windows[1].minutes) {
        snapshot = next;
        sync_status.quota_failed = false;
    }
    portEXIT_CRITICAL(&lock);
    if (next.windows[0].minutes || next.windows[1].minutes)
        ESP_LOGI("quota", "Codex quota received: %u window(s)",
                 (unsigned)((next.windows[0].minutes != 0) + (next.windows[1].minutes != 0)));
    return 0;
}

static int receive_resets(uint16_t connection, uint16_t handle,
                          struct ble_gatt_access_ctxt *context, void *arg)
{
    uint8_t packet[12];
    uint16_t length;
    reset_snapshot_t next;
    if (OS_MBUF_PKTLEN(context->om) != sizeof packet ||
        ble_hs_mbuf_to_flat(context->om, packet, sizeof packet, &length) != 0)
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (!decode_reset_packet(packet, length, &next)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    portENTER_CRITICAL(&lock);
    resets = next;
    portEXIT_CRITICAL(&lock);
    ESP_LOGI("quota", "Reset-card summary received (known=%d)", next.known);
    return 0;
}

static int receive_status(struct ble_gatt_access_ctxt *context)
{
    uint8_t packet[SYNC_STATUS_BYTES];
    uint16_t length;
    sync_status_t next;
    if (ble_hs_mbuf_to_flat(context->om, packet, sizeof packet, &length) != 0 ||
        !decode_sync_status(packet, length, &next)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    int64_t until = next.completed ? esp_timer_get_time() + 3000000 : 0;
    portENTER_CRITICAL(&lock);
    sync_status = next;
    if (next.disabled) {
        snapshot = (quota_snapshot_t){0};
        resets = (reset_snapshot_t){0};
    }
    if (until) {
        completion_until = until;
        completion_source = next.needs_input ? COMPLETION_CODEX_INPUT : COMPLETION_CODEX;
    }
    portEXIT_CRITICAL(&lock);
    ESP_LOGI("quota", "Mac status: tasks=%u known=%d completed=%d input=%d disabled=%d quota_failed=%d",
             (unsigned)next.active, next.tasks_known, next.completed, next.needs_input, next.disabled, next.quota_failed);
    return 0;
}

static int receive_agy_quota(struct ble_gatt_access_ctxt *context)
{
    uint8_t packet[AGY_QUOTA_BYTES];
    uint16_t length;
    agy_quota_snapshot_t next;
    if (ble_hs_mbuf_to_flat(context->om, packet, sizeof packet, &length) != 0 ||
        !decode_agy_quota_packet(packet, length, &next)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    portENTER_CRITICAL(&lock);
    if (!next.configured) {
        agy_snapshot = next;
    } else if (!next.windows[0].minutes && !next.windows[1].minutes && agy_snapshot.configured &&
               (agy_snapshot.windows[0].minutes || agy_snapshot.windows[1].minutes)) {
        // 读取失败或暂缺窗口时保留上次有效额度，仅更新失败标志与最新积分状态。
        agy_snapshot.quota_failed = next.quota_failed;
        if (next.credits_known) {
            agy_snapshot.credits_known = true;
            agy_snapshot.credits = next.credits;
        }
    } else {
        agy_snapshot = next;
    }
    portEXIT_CRITICAL(&lock);
    ESP_LOGI("quota", "Gemini quota received (configured=%d, failed=%d, credits_known=%d)",
             next.configured, next.quota_failed, next.credits_known);
    return 0;
}

static int receive_agy_status(struct ble_gatt_access_ctxt *context)
{
    uint8_t packet[AGY_STATUS_BYTES];
    uint16_t length;
    agy_sync_status_t next;
    if (ble_hs_mbuf_to_flat(context->om, packet, sizeof packet, &length) != 0 ||
        !decode_agy_status(packet, length, &next)) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    int64_t until = next.completed ? esp_timer_get_time() + 3000000 : 0;
    portENTER_CRITICAL(&lock);
    agy_sync_status = next;
    if (until) {
        completion_until = until;
        completion_source = next.needs_input ? COMPLETION_GEMINI_INPUT : COMPLETION_GEMINI;
    }
    portEXIT_CRITICAL(&lock);
    ESP_LOGI("quota", "Gemini status: tasks=%u known=%d completed=%d input=%d configured=%d",
             (unsigned)next.active, next.tasks_known, next.completed, next.needs_input, next.configured);
    return 0;
}

static int receive_firmware(struct os_mbuf *packet)
{
    uint8_t command[244 - sizeof firmware_prefix];
    uint16_t length = OS_MBUF_PKTLEN(packet) - sizeof firmware_prefix;
    if (length > sizeof command || os_mbuf_copydata(packet, sizeof firmware_prefix, length, command))
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    esp_err_t err;
    switch (command[0]) {
    case 0: {
        if (length != 1 + FIRMWARE_ID_BYTES) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        const uint8_t *id = firmware_update_running_id();
        if (!id) return BLE_ATT_ERR_UNLIKELY;
        return memcmp(id, command + 1, FIRMWARE_ID_BYTES) ? BLE_ATT_ERR_ATTR_NOT_FOUND : 0;
    }
    case 1:
        if (length != 5) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        err = firmware_update_begin(FIRMWARE_BLE, get_le(command + 1, 4));
        break;
    case 2:
        if (length < 2) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        err = firmware_update_write(FIRMWARE_BLE, command + 1, length - 1);
        break;
    case 3:
        if (length != 1) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        err = firmware_update_finish(FIRMWARE_BLE);
        break;
    case 4:
        if (length != 1) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
        if (ota_stream_available) return 0;
#endif
        return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
    case 5:
        if (length != 1) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        return firmware_update_payload_ready(FIRMWARE_BLE) ? 0 : BLE_ATT_ERR_ATTR_NOT_FOUND;
    case 6:
        if (length != 1) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
        if (ota_large_stream_available) return 0;
#endif
        return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
    default:
        return BLE_ATT_ERR_REQ_NOT_SUPPORTED;
    }
    if (err != ESP_OK) ESP_LOGW("quota", "BLE firmware command %u: %s", command[0], esp_err_to_name(err));
    return err == ESP_OK ? 0 : BLE_ATT_ERR_UNLIKELY;
}

// 复用已配对的特征，避免 macOS 的 GATT 缓存隐藏升级后新增的特征。
static int receive_message(uint16_t connection, uint16_t handle,
                           struct ble_gatt_access_ctxt *context, void *arg)
{
    struct os_mbuf *packet = context->om;
    uint16_t length = OS_MBUF_PKTLEN(packet);
    uint8_t prefix[sizeof firmware_prefix];
    if (length > sizeof prefix && !os_mbuf_copydata(packet, 0, sizeof prefix, prefix) &&
        !memcmp(prefix, firmware_prefix, sizeof prefix)) return receive_firmware(packet);
    if (length == SYNC_STATUS_BYTES) return receive_status(context);
    if (length == AGY_STATUS_BYTES) return receive_agy_status(context);
    if (length == 12) return receive_resets(connection, handle, context, arg);
    if (length == AGY_QUOTA_BYTES) return receive_agy_quota(context);
    return receive_quota(connection, handle, context, arg);
}

static const struct ble_gatt_chr_def characteristics[] = {
    {.uuid = &data_id.u, .access_cb = receive_message,
     .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN},
    {0},
};
static const struct ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service_id.u, .characteristics = characteristics},
    {0},
};

static int gap_event(struct ble_gap_event *event, void *arg);

static void advertise(void)
{
    portENTER_CRITICAL(&lock);
    bool stopped = stopping;
    bool pairing = pairing_deadline > esp_timer_get_time();
    portEXIT_CRITICAL(&lock);
    if (stopped) return;

    // 首次连接由机身配对页开启，避免 Mac 在屏幕尚未显示验证码时弹出密码框。
    // 本函数只在 NimBLE host 任务中执行，配对存储与连接事件保持串行。
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int peer_count = 0;
    int stored = ble_store_util_bonded_peers(peers, &peer_count, CONFIG_BT_NIMBLE_MAX_BONDS);
    if (stored != 0) {
        ESP_LOGE("quota", "Read paired peers: %d", stored);
        return;
    }
    portENTER_CRITICAL(&lock);
    paired = peer_count > 0;
    portEXIT_CRITICAL(&lock);
    if (!pairing && !peer_count) {
        if (ble_gap_adv_active()) ble_gap_adv_stop();
        if (connection_handle != BLE_HS_CONN_HANDLE_NONE)
            ble_gap_terminate(connection_handle, BLE_ERR_REM_USER_CONN_TERM);
        ESP_LOGI("quota", "Waiting for on-device pairing window");
        return;
    }
    if (connection_handle != BLE_HS_CONN_HANDLE_NONE || ble_gap_adv_active()) return;
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = (ble_uuid128_t *)&service_id,
        .num_uuids128 = 1,
        .uuids128_is_complete = 1,
    };
    struct ble_gap_adv_params parameters = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };
    int result = ble_gap_adv_set_fields(&fields);
    if (result == 0) result = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &parameters, gap_event, NULL);
    if (result) ESP_LOGW("quota", "BLE advertising: %d", result);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status) advertise();
        else connection_handle = event->connect.conn_handle;
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        firmware_update_abort(FIRMWARE_BLE);
        connection_handle = BLE_HS_CONN_HANDLE_NONE;
        portENTER_CRITICAL(&lock);
        connected = false;
        sync_status = (sync_status_t){0};
        agy_sync_status = (agy_sync_status_t){0};
        completion_until = 0;
        completion_source = COMPLETION_NONE;
        passkey = -1;
        portEXIT_CRITICAL(&lock);
        advertise();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        portENTER_CRITICAL(&lock);
        connected = event->enc_change.status == 0;
        if (connected) paired = true;
        passkey = -1;
        if (connected) pairing_deadline = 0;
        portEXIT_CRITICAL(&lock);
        ESP_LOGI("quota", "BLE encryption status: %d", event->enc_change.status);
        break;
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
    case BLE_GAP_EVENT_PHY_UPDATE_COMPLETE:
        if (ota_channel && event->phy_updated.status == 0)
            ESP_LOGI("quota", "OTA PHY: TX=%u, RX=%u", event->phy_updated.tx_phy, event->phy_updated.rx_phy);
        break;
#endif
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        portENTER_CRITICAL(&lock);
        bool allowed = pairing_deadline > esp_timer_get_time();
        portEXIT_CRITICAL(&lock);
        if (!allowed || event->passkey.params.action != BLE_SM_IOACT_DISP) {
            ble_gap_terminate(event->passkey.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        struct ble_sm_io io = {.action = BLE_SM_IOACT_DISP, .passkey = esp_random() % 1000000};
        portENTER_CRITICAL(&lock);
        passkey = io.passkey;
        portEXIT_CRITICAL(&lock);
        if (ble_sm_inject_io(event->passkey.conn_handle, &io))
            ble_gap_terminate(event->passkey.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        break;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        portENTER_CRITICAL(&lock);
        bool allowed = pairing_deadline > esp_timer_get_time();
        portEXIT_CRITICAL(&lock);
        if (!allowed) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        struct ble_gap_conn_desc peer;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &peer)) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        ble_store_util_delete_peer(&peer.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    default:
        break;
    }
    return 0;
}

static void sync_ble(void)
{
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
    for (size_t i = 0; i < sizeof ota_sdu_sizes / sizeof ota_sdu_sizes[0]; ++i) {
        int rc = ble_l2cap_create_server(OTA_PSM + i, ota_sdu_sizes[i], ota_stream_event, &ota_sdu_sizes[i]);
        if (rc && rc != BLE_HS_EALREADY) ESP_LOGW("quota", "OTA stream %u unavailable: %d", ota_sdu_sizes[i], rc);
        else if (i == 0) ota_stream_available = true;
        else ota_large_stream_available = true;
    }
#endif
    if (ble_hs_id_infer_auto(0, &own_addr_type) == 0) advertise();
}

static void run_ble(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void refresh_pairing(struct ble_npl_event *event)
{
    advertise();
}

static esp_err_t start_ble(void)
{
    if (initialized) return ESP_OK;
    if (!stop_done) stop_done = xSemaphoreCreateBinary();
    if (!stop_done) return ESP_ERR_NO_MEM;
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) return err;
    portENTER_CRITICAL(&lock);
    stopping = false;
    connected = false;
    sync_status = (sync_status_t){0};
    completion_until = 0;
    passkey = -1;
    pairing_deadline = 0;
    portEXIT_CRITICAL(&lock);
    connection_handle = BLE_HS_CONN_HANDLE_NONE;
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
    ota_channel = NULL;
    ota_stream_available = false;
    ota_large_stream_available = false;
    ble_npl_event_init(&ota_release, release_ota_buffer, NULL);
#endif
    // ESP-IDF 在 port 初始化时注册 NPL 函数表，事件必须在它之后创建。
    ble_npl_event_init(&pairing_changed, refresh_pairing, NULL);
    ble_svc_gap_init();
    ble_svc_gap_device_name_set("Passport");
    ble_hs_cfg.sync_cb = sync_ble;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    if (ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) return ESP_ERR_NO_MEM;
    nimble_port_freertos_init(run_ble);
    initialized = true;
    return ESP_OK;
}

void quota_ble_init(void)
{
    ESP_ERROR_CHECK(load_ble_enabled(&enabled));
    if (enabled) ESP_ERROR_CHECK(start_ble());
    else ESP_LOGI("quota", "Bluetooth disabled by saved preference");
}

static void stop_ble_task(void *arg)
{
    stop_result = nimble_port_stop();
    if (stop_result == ESP_OK) {
        // host 停止后、NPL 内存池释放前销毁应用事件，重新开启时分配新句柄。
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
        ble_npl_eventq_remove(nimble_port_get_dflt_eventq(), &ota_release);
        release_ota_buffer(NULL);
        ble_npl_event_deinit(&ota_release);
#endif
        ble_npl_event_deinit(&pairing_changed);
        stop_result = nimble_port_deinit();
    }
    xSemaphoreGive(stop_done);
    vTaskDelete(NULL);
}

esp_err_t quota_ble_stop(void)
{
    if (!initialized) return ESP_OK;
    portENTER_CRITICAL(&lock);
    stopping = true;
    pairing_deadline = 0;
    portEXIT_CRITICAL(&lock);
    // NimBLE 内部停机等待没有超时，隔离到终端任务，由调用方在超时后重启恢复。
    if (xTaskCreate(stop_ble_task, "quota_stop", 4096, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    if (xSemaphoreTake(stop_done, pdMS_TO_TICKS(3000)) != pdTRUE) return ESP_ERR_TIMEOUT;
    if (stop_result == ESP_OK) {
        initialized = false;
        portENTER_CRITICAL(&lock);
        connected = false;
        sync_status = (sync_status_t){0};
        agy_sync_status = (agy_sync_status_t){0};
        completion_until = 0;
        completion_source = COMPLETION_NONE;
        passkey = -1;
        portEXIT_CRITICAL(&lock);
    }
    return stop_result;
}

bool quota_ble_enabled(void)
{
    portENTER_CRITICAL(&lock);
    bool result = enabled;
    portEXIT_CRITICAL(&lock);
    return result;
}

bool quota_paired(void)
{
    portENTER_CRITICAL(&lock);
    bool result = paired;
    portEXIT_CRITICAL(&lock);
    return result;
}

esp_err_t quota_ble_set_enabled(bool value)
{
    bool previous = quota_ble_enabled();
    if (previous == value) return ESP_OK;
    // 持久化成功后才操作无线电；异常时恢复旧偏好并重启，避免停在半初始化状态。
    esp_err_t err = save_ble_enabled(value);
    if (err != ESP_OK) return err;
    err = value ? start_ble() : quota_ble_stop();
    if (err != ESP_OK) {
        esp_err_t restored = save_ble_enabled(previous);
        ESP_LOGE("quota", "Bluetooth transition: %s, restore preference: %s; restarting",
                 esp_err_to_name(err), esp_err_to_name(restored));
        esp_restart();
        return err;
    }
    portENTER_CRITICAL(&lock);
    enabled = value;
    portEXIT_CRITICAL(&lock);
    ESP_LOGI("quota", "Bluetooth %s", value ? "enabled" : "disabled");
    return ESP_OK;
}

void quota_pair(void)
{
    if (!quota_ble_enabled() || !initialized) return;
    portENTER_CRITICAL(&lock);
    pairing_deadline = esp_timer_get_time() + 120000000;
    portEXIT_CRITICAL(&lock);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &pairing_changed);
}

void quota_end_pairing(void)
{
    if (!initialized) return;
    portENTER_CRITICAL(&lock);
    pairing_deadline = 0;
    passkey = -1;
    portEXIT_CRITICAL(&lock);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &pairing_changed);
}

bool quota_connected(void)
{
    portENTER_CRITICAL(&lock);
    bool result = connected;
    portEXIT_CRITICAL(&lock);
    return result;
}

int quota_passkey(void)
{
    portENTER_CRITICAL(&lock);
    int result = pairing_deadline > esp_timer_get_time() ? passkey : -1;
    portEXIT_CRITICAL(&lock);
    return result;
}

quota_snapshot_t quota_snapshot(void)
{
    portENTER_CRITICAL(&lock);
    quota_snapshot_t result = snapshot;
    portEXIT_CRITICAL(&lock);
    return result;
}

reset_snapshot_t quota_resets(void)
{
    portENTER_CRITICAL(&lock);
    reset_snapshot_t result = resets;
    portEXIT_CRITICAL(&lock);
    return result;
}


sync_status_t quota_sync_status(int64_t *until)
{
    portENTER_CRITICAL(&lock);
    sync_status_t result = sync_status;
    if (until) *until = completion_until;
    portEXIT_CRITICAL(&lock);
    return result;
}

agy_quota_snapshot_t agy_quota_snapshot(void)
{
    portENTER_CRITICAL(&lock);
    agy_quota_snapshot_t result = agy_snapshot;
    portEXIT_CRITICAL(&lock);
    return result;
}

agy_sync_status_t agy_quota_sync_status(void)
{
    portENTER_CRITICAL(&lock);
    agy_sync_status_t result = agy_sync_status;
    portEXIT_CRITICAL(&lock);
    return result;
}

uint8_t quota_completion_source(void)
{
    portENTER_CRITICAL(&lock);
    uint8_t result = completion_source;
    portEXIT_CRITICAL(&lock);
    return result;
}
