/*
 * BLE peripheral transport: a Nordic-UART-style GATT service.
 *
 *   RX (write)  central -> board, one flat JSON command per line
 *   TX (notify) board -> central, same line protocol as the old serial link
 *
 * The service UUID is the Nordic UART Service, so any generic BLE tool
 * (nRF Connect, Bluefy, bleak) can drive the board without a custom client.
 *
 * The link is deliberately open: no pairing, no bonding, no encryption. It
 * carries a colour, and requiring a bond would break the "reconnect and it
 * just works" property the notifier depends on.
 */
#include "ble_link.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "ble_link";

/* Largest line we accept or emit. A frame for eight slots is ~150 bytes, but a
 * status snapshot with arrays is larger; 512 still fits one GATT write. */
#define LINE_BUF_MAX 512
#define LINE_QUEUE_DEPTH 6
/* Largest single GATT write we accept; the negotiated MTU caps it at 509. */
#define WRITE_MAX 512
#define TX_MAX (LINE_BUF_MAX + 1)

/* Nordic UART Service: 6E400001-B5A3-F393-E0A9-E50E24DCCA9E (little endian). */
static const ble_uuid128_t SVC_UUID =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                     0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);
static const ble_uuid128_t RX_UUID =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                     0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);
static const ble_uuid128_t TX_UUID =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
                     0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);

typedef struct {
    char text[LINE_BUF_MAX];
} line_msg_t;

static uint8_t s_own_addr_type;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_rx_handle;
static uint16_t s_tx_handle;
static volatile bool s_subscribed;
static bool s_started;
static SemaphoreHandle_t s_tx_lock;
static QueueHandle_t s_line_queue;
static ble_link_line_cb_t s_on_line;
static ble_link_ready_cb_t s_on_ready;

/* RX reassembly state; touched only from the NimBLE host task. */
static char s_partial[LINE_BUF_MAX];
static size_t s_partial_len;
static bool s_discard;

static void advertise(void);

static void feed(const uint8_t *data, uint16_t len)
{
    for (uint16_t i = 0; i < len; i++) {
        char c = (char)data[i];
        if (c == '\n' || c == '\r') {
            if (!s_discard && s_partial_len > 0) {
                line_msg_t msg;
                memcpy(msg.text, s_partial, s_partial_len);
                msg.text[s_partial_len] = '\0';
                if (xQueueSend(s_line_queue, &msg, 0) != pdTRUE) {
                    ESP_LOGW(TAG, "command queue full; dropping line");
                }
            }
            s_partial_len = 0;
            s_discard = false;
            continue;
        }
        if (s_discard) {
            continue;
        }
        if (s_partial_len < sizeof(s_partial) - 1) {
            s_partial[s_partial_len++] = c;
        } else {
            /* Oversize: drop the rest of this line instead of acting on half a
             * command (or mistaking its tail for a command of its own). */
            s_partial_len = 0;
            s_discard = true;
        }
    }
}

static int gatt_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    if (ble_uuid_cmp(ctxt->chr->uuid, &RX_UUID.u) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len > WRITE_MAX) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint8_t chunk[WRITE_MAX];
    if (ble_hs_mbuf_to_flat(ctxt->om, chunk, sizeof(chunk), &len) != 0) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    feed(chunk, len);
    return 0;
}

static const struct ble_gatt_svc_def GATT_SVCS[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &SVC_UUID.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                /* Host -> board. Write-without-response is accepted too: it is
                 * what a GATT tool does by default, and losing one line is
                 * recovered by the sender's next state update. */
                .uuid = &RX_UUID.u,
                .access_cb = gatt_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
                .val_handle = &s_rx_handle,
            },
            {
                .uuid = &TX_UUID.u,
                .access_cb = gatt_access,
                .flags = BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_tx_handle,
            },
            { 0 },
        },
    },
    { 0 },
};

static void link_connected(uint16_t conn_handle)
{
    if (s_conn == conn_handle) {
        return;
    }
    s_conn = conn_handle;
    s_subscribed = false;
    s_partial_len = 0;
    s_discard = false;
    ESP_LOGI(TAG, "connected: conn=%u", (unsigned)conn_handle);
}

static void link_reset(void)
{
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_subscribed = false;
    s_partial_len = 0;
    s_discard = false;
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            link_connected(event->connect.conn_handle);
        } else {
            advertise();
        }
        return 0;

    case BLE_GAP_EVENT_LINK_ESTAB:
        if (event->link_estab.status == 0) {
            link_connected(event->link_estab.conn_handle);
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected: reason=0x%02x", event->disconnect.reason);
        link_reset();
        advertise();
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_tx_handle) {
            s_subscribed = event->subscribe.cur_notify;
            ESP_LOGI(TAG, "notifications %s", s_subscribed ? "on" : "off");
            if (s_subscribed && s_on_ready != NULL) {
                s_on_ready();
            }
        }
        return 0;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "mtu=%u", (unsigned)event->mtu.value);
        return 0;

    default:
        return 0;
    }
}

static void advertise(void)
{
    struct ble_hs_adv_fields fields;
    int rc;

    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    const char *name = ble_svc_gap_device_name();
    fields.name = (const uint8_t *)name;
    fields.name_len = (uint8_t)strlen(name);
    fields.name_is_complete = 1;
    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv fields: rc=%d", rc);
        return;
    }

    /* The 128-bit service UUID goes in the scan response: it does not fit next
     * to the name, and active scanners (every host stack) merge the two. */
    struct ble_hs_adv_fields rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.uuids128 = (ble_uuid128_t[]){ SVC_UUID };
    rsp.num_uuids128 = 1;
    rsp.uuids128_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGE(TAG, "scan response fields: rc=%d", rc);
        return;
    }

    struct ble_gap_adv_params params;
    memset(&params, 0, sizeof(params));
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = BLE_GAP_ADV_FAST_INTERVAL1_MIN;
    params.itvl_max = BLE_GAP_ADV_FAST_INTERVAL1_MAX;
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params,
                           gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv start: rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "advertising started");
    }
}

static void on_sync(void)
{
    uint8_t addr[6] = { 0 };
    int copied = ble_hs_id_copy_addr(s_own_addr_type, addr, NULL);
    ESP_LOGI(TAG, "host synced (own_addr_type=%u mac=%02x:%02x:%02x:%02x:%02x:%02x rc=%d)",
             s_own_addr_type, addr[5], addr[4], addr[3], addr[2], addr[1], addr[0], copied);
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "no usable address: rc=%d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "address type: rc=%d", rc);
        return;
    }
    advertise();
}

static void on_reset(int reason)
{
    ESP_LOGE(TAG, "host reset: reason=%d", reason);
}

/** Log what the host actually registered; silent unless INFO logging is on. */
static void on_gatt_register(struct ble_gatt_register_ctxt *ctxt, void *arg)
{
    (void)arg;
    char buf[BLE_UUID_STR_LEN];
    switch (ctxt->op) {
    case BLE_GATT_REGISTER_OP_SVC:
        ESP_LOGI(TAG, "service %s handle=%u",
                 ble_uuid_to_str(ctxt->svc.svc_def->uuid, buf), (unsigned)ctxt->svc.handle);
        break;
    case BLE_GATT_REGISTER_OP_CHR:
        ESP_LOGI(TAG, "characteristic %s def=%u val=%u",
                 ble_uuid_to_str(ctxt->chr.chr_def->uuid, buf),
                 (unsigned)ctxt->chr.def_handle, (unsigned)ctxt->chr.val_handle);
        break;
    default:
        break;
    }
}

static void host_task(void *param)
{
    (void)param;
    ESP_LOGI(TAG, "host task started");
    nimble_port_run();
    ESP_LOGW(TAG, "host task stopped");
    nimble_port_freertos_deinit();
}

static void command_task(void *arg)
{
    (void)arg;
    line_msg_t msg;
    while (true) {
        if (xQueueReceive(s_line_queue, &msg, portMAX_DELAY) == pdTRUE) {
            if (s_on_line != NULL) {
                s_on_line(msg.text);
            }
        }
    }
}

esp_err_t ble_link_start(ble_link_line_cb_t on_line, ble_link_ready_cb_t on_ready)
{
    if (s_started) {
        return ESP_OK;
    }
    s_on_line = on_line;
    s_on_ready = on_ready;

    s_line_queue = xQueueCreate(LINE_QUEUE_DEPTH, sizeof(line_msg_t));
    s_tx_lock = xSemaphoreCreateMutex();
    if (s_line_queue == NULL || s_tx_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /* The controller keeps its PHY calibration in NVS. */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs: %s", esp_err_to_name(err));
        return err;
    }

    err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble init: %s", esp_err_to_name(err));
        return err;
    }

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.gatts_register_cb = on_gatt_register;

    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(GATT_SVCS);
    if (rc != 0) {
        ESP_LOGE(TAG, "gatt count: rc=%d", rc);
        return ESP_FAIL;
    }
    rc = ble_gatts_add_svcs(GATT_SVCS);
    if (rc != 0) {
        ESP_LOGE(TAG, "gatt add: rc=%d", rc);
        return ESP_FAIL;
    }
    rc = ble_svc_gap_device_name_set(CONFIG_NOTIFIER_BLE_NAME);
    if (rc != 0) {
        ESP_LOGE(TAG, "device name: rc=%d", rc);
        return ESP_FAIL;
    }

    if (xTaskCreate(command_task, "ble_cmd", 4096, NULL, 6, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    s_started = true;
    nimble_port_freertos_init(host_task);
    ESP_LOGI(TAG, "advertising as \"%s\"", CONFIG_NOTIFIER_BLE_NAME);
    return ESP_OK;
}

bool ble_link_ready(void)
{
    return s_conn != BLE_HS_CONN_HANDLE_NONE && s_subscribed;
}

bool ble_link_send_line(const char *line)
{
    if (line == NULL) {
        return false;
    }
    uint16_t conn = s_conn;
    if (conn == BLE_HS_CONN_HANDLE_NONE || !s_subscribed) {
        return false;
    }

    size_t len = strlen(line);
    if (len > LINE_BUF_MAX) {
        len = LINE_BUF_MAX;
    }
    const size_t total = len + 1;

    /* Built on the heap: send_line() is called from the NimBLE host task
     * (announce/acks) and from the command task (status), and a 513-byte stack
     * buffer on top of the JSON serialiser overflowed the 4 KB host task. */
    char *buf = malloc(total);
    if (buf == NULL) {
        return false;
    }
    memcpy(buf, line, len);
    buf[len] = '\n';

    /* Notifications cannot exceed the negotiated ATT payload, so a long line
     * becomes several notifications. The peer reassembles on newlines. */
    uint16_t mtu = ble_att_mtu(conn);
    size_t chunk = (mtu > 23 ? (size_t)mtu : 23u) - 3u;
    if (chunk > WRITE_MAX) {
        chunk = WRITE_MAX;
    }

    if (xSemaphoreTake(s_tx_lock, pdMS_TO_TICKS(200)) != pdTRUE) {
        free(buf);
        return false;
    }
    bool sent = true;
    for (size_t off = 0; off < total && sent; off += chunk) {
        size_t n = total - off < chunk ? total - off : chunk;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(buf + off, (uint16_t)n);
        if (om == NULL) {
            sent = false;
            break;
        }
        /* Consumes the mbuf whether or not it succeeds. */
        int rc = ble_gatts_notify_custom(conn, s_tx_handle, om);
        if (rc != 0) {
            ESP_LOGW(TAG, "notify: rc=%d", rc);
            sent = false;
        }
    }
    xSemaphoreGive(s_tx_lock);
    free(buf);
    return sent;
}
