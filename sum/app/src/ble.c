/* 블루투스: 서비스 1개 · 특성 3개 (sum/core/sumproto.h). 범위 요청은 따로 도는 스레드가 묶음을 연달아 알림 */
#include <errno.h>
#include <stdio.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "sum_app.h"

LOG_MODULE_REGISTER(sum_ble, LOG_LEVEL_INF);

/* 웹 페이지(sum/tools/sumcodec.js)와 같은 UUID */
#define SUM_UUID(n) BT_UUID_128_ENCODE(0x5a6d0000u + (n), 0x8f3c, 0x4b8e, 0x9a51, 0x53554d000000ull)
static const struct bt_uuid_128 svc_uuid = BT_UUID_INIT_128(SUM_UUID(1));
static const struct bt_uuid_128 status_uuid = BT_UUID_INIT_128(SUM_UUID(2));
static const struct bt_uuid_128 cmd_uuid = BT_UUID_INIT_128(SUM_UUID(3));
static const struct bt_uuid_128 data_uuid = BT_UUID_INIT_128(SUM_UUID(4));

static struct bt_conn *cur_conn;
static bool notify_on;
static K_SEM_DEFINE(send_sem, 0, 1);
static volatile bool stop_req;
static uint32_t req_first, req_count;
static volatile bool sending;

static ssize_t read_status(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len, uint16_t offset)
{
    sumstatus_t s;
    uint8_t out[SUMPROTO_STATUS_LEN];
    sum_fill_status(&s);
    s.sending = sending;
    sumproto_status(&s, out);
    return bt_gatt_attr_read(conn, attr, buf, len, offset, out, sizeof(out));
}

static ssize_t write_cmd(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf, uint16_t len,
                         uint16_t offset, uint8_t flags)
{
    ARG_UNUSED(conn);
    ARG_UNUSED(attr);
    ARG_UNUSED(flags);
    sumcmd_t c;
    if (offset != 0u || !sumproto_parse(buf, len, &c)) {
        return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
    }
    switch (c.op) {
    case SUMCMD_SET_TIME:
        sum_set_time(c.a);
        break;
    case SUMCMD_RANGE:
        if (sending) {
            return BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS);
        }
        req_first = c.a;
        req_count = c.b;
        stop_req = false;
        k_sem_give(&send_sem);
        break;
    case SUMCMD_ACK:
        k_mutex_lock(&sum_lock, K_FOREVER);
        const int e = sumlog_set_ack(&sum_log, c.a);
        k_mutex_unlock(&sum_lock);
        if (e != SUMLOG_OK) {
            return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
        }
        break;
    case SUMCMD_BEEP:
        sum_beep(c.a);
        break;
    case SUMCMD_STOP:
        stop_req = true;
        break;
    }
    return len;
}

static void ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    ARG_UNUSED(attr);
    notify_on = value == BT_GATT_CCC_NOTIFY;
}

BT_GATT_SERVICE_DEFINE(sum_svc,
    BT_GATT_PRIMARY_SERVICE(&svc_uuid),
    BT_GATT_CHARACTERISTIC(&status_uuid.uuid, BT_GATT_CHRC_READ, BT_GATT_PERM_READ, read_status, NULL, NULL),
    BT_GATT_CHARACTERISTIC(&cmd_uuid.uuid, BT_GATT_CHRC_WRITE, BT_GATT_PERM_WRITE, NULL, write_cmd, NULL),
    BT_GATT_CHARACTERISTIC(&data_uuid.uuid, BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL, NULL, NULL),
    BT_GATT_CCC(ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);
#define DATA_ATTR (&sum_svc.attrs[6])

/* 범위 요청 보내기 */
static void sender(void *a, void *b, void *c)
{
    ARG_UNUSED(a);
    ARG_UNUSED(b);
    ARG_UNUSED(c);
    static uint8_t buf[SUMPROTO_CHUNK_HDR + 30u * SUMREC_SIZE];
    for (;;) {
        k_sem_take(&send_sem, K_FOREVER);
        struct bt_conn *conn = cur_conn ? bt_conn_ref(cur_conn) : NULL;
        if (conn == NULL) {
            continue;
        }
        uint32_t first = req_first, count = req_count;
        k_mutex_lock(&sum_lock, K_FOREVER);
        const bool any = sumproto_clip_range(sum_log.oldest_seq, sum_log.next_seq, &first, &count);
        k_mutex_unlock(&sum_lock);
        sending = any;
        uint32_t sent = 0;
        while (any && count > 0u && !stop_req && notify_on && cur_conn == conn) {
            uint32_t per = sumproto_recs_per_chunk(bt_gatt_get_mtu(conn));
            if (per > 30u) {
                per = 30u;
            }
            const uint32_t n = count < per ? count : per;
            sumproto_chunk_hdr(first, buf);
            k_mutex_lock(&sum_lock, K_FOREVER);
            sumlog_read(&sum_log, first, n, buf + SUMPROTO_CHUNK_HDR);
            k_mutex_unlock(&sum_lock);
            const int e = bt_gatt_notify(conn, DATA_ATTR, buf, (uint16_t)(SUMPROTO_CHUNK_HDR + n * SUMREC_SIZE));
            if (e == -ENOMEM || e == -EAGAIN) {
                k_msleep(5);   /* 보낼 버퍼가 빌 때까지 */
                continue;
            }
            if (e != 0) {
                LOG_WRN("알림 실패 %d", e);
                break;
            }
            first += n;
            count -= n;
            sent += n;
        }
        LOG_INF("범위 보냄 %u건%s", sent, stop_req ? " (멈춤)" : "");
        sending = false;
        bt_conn_unref(conn);
    }
}
K_THREAD_DEFINE(sum_sender, 2048, sender, NULL, NULL, NULL, 7, 0, 0);

static const struct bt_data ad[] = {
    BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
    BT_DATA_BYTES(BT_DATA_UUID128_ALL, SUM_UUID(1)),
};
static char name[16];
static struct bt_data sd[1];

static void adv_start(void)
{
    /* 광고 간격 = CONFIG_SUM_ADV_INTERVAL_MS (0.625 ms 단위로 바꿈). 길수록 전지는 오래가고 폰이 찾는 데 오래 걸림 */
    const uint32_t iv = (uint32_t)CONFIG_SUM_ADV_INTERVAL_MS * 8u / 5u;
    const struct bt_le_adv_param p = BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN, iv, iv + iv / 10u, NULL);
    const int e = bt_le_adv_start(&p, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
    if (e != 0 && e != -EALREADY) {
        LOG_ERR("광고 시작 실패 %d", e);
    }
}

static void connected(struct bt_conn *conn, uint8_t err)
{
    if (err != 0u) {
        return;
    }
    cur_conn = bt_conn_ref(conn);
    LOG_INF("연결됨");
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
    ARG_UNUSED(conn);
    LOG_INF("끊김 (%u)", reason);
    stop_req = true;
    notify_on = false;
    if (cur_conn != NULL) {
        bt_conn_unref(cur_conn);
        cur_conn = NULL;
    }
}

static void recycled(void) { adv_start(); }

BT_CONN_CB_DEFINE(conn_cb) = {
    .connected = connected,
    .disconnected = disconnected,
    .recycled = recycled,
};

int sum_ble_start(void)
{
    int e = bt_enable(NULL);
    if (e != 0) {
        return e;
    }
    /* 이름 = SUM- + 기기 번호 끝 4자리 (현장에서 여러 대를 구별) */
    uint8_t id[8] = {0};
    hwinfo_get_device_id(id, sizeof(id));
    snprintf(name, sizeof(name), "SUM-%02X%02X", id[6], id[7]);
    bt_set_name(name);
    sd[0].type = BT_DATA_NAME_COMPLETE;
    sd[0].data_len = (uint8_t)strlen(name);
    sd[0].data = (const uint8_t *)name;
    adv_start();
    LOG_INF("광고 시작: %s", name);
    return 0;
}
