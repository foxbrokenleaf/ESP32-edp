/*
 * @FilePath: \epd\main\energy_pay.c
 * @Description: 「能源易支付」电费查询实现。
 *
 * 协议要点（详见 README / fetch_remain.py）：
 *   1. 每个请求必须带 X-AuthToken / X-Timestamp / X-Signature 三个头，否则 403；
 *   2. token 是 SM2({"um":"phAPI","pw":"phAPI","tm":ts})，服务端把房间上下文
 *      绑在 token 上，所以「查房间 -> 查表具」必须复用同一个 token；
 *   3. 服务端返回的是 UTF-8 XML，这里按 <tag>value</tag> 直接取值，
 *      不做完整 XML 解析（字段名固定，够用且省 flash）。
 *
 * 后台任务每 15 分钟查一次，成功后把余额点追加到历史并写 NVS，
 * 当前停在「电费」页时顺手重绘屏幕。
 */
#include "energy_pay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "nvs.h"

#include "GUI.h"
#include "energy_parse.h"
#include "sm2.h"
#include "sm3.h"

static const char *TAG = "ENERGY";

/* 服务端地址（与 fetch_remain.py 完全一致）：
 * 这里直接用 lwIP socket 发 HTTP/1.1，不引 esp_http_client
 * （main 组件一旦写 REQUIRES 就不再自动依赖全部组件，而且能省一片 flash） */
#define EP_HOST         "dfjf.wdu.edu.cn"
#define EP_PORT         "80"
static const char *EP_BASE =
    "/WuHanDongHuUniversity/PurchaseWebService.asmx/";
static const char *EP_APP =
    "http://dfjf.wdu.edu.cn/WuHanDongHuUniversity_MobileWebPayStandard_Vue1/";
static const char *EP_PUBKEY_HEX =
    "044c964312722be15cdfb97434ca17b5e4bd99df4fca4c2187fcac69377fc2e63a6"
    "1d80fd565f4caf7cf628143da4f3afb7316648a70f829c5750e22cfcf929518";
static const char *EP_SECRET =
    "Y4Pj05ynAZdYzp0wiXrTzMiANF9xfsP6Fc2Ax3hD5tc1XwyaNXjwTbAaJESD6Jap";

/* 没校时的时候用固定时间戳兜底：服务端不校验时间新鲜度 */
#define EP_FALLBACK_TS      1765000000L
/** 失败后隔多久重试（秒） */
#define EP_RETRY_SEC        30
#define EP_TASK_STACK       12288
#define EP_TASK_PRIO        4
#define EP_HTTP_TIMEOUT_MS  12000
#define EP_RESP_MAX         2048

#define EP_HIST_MAGIC       0x45504831U     /* "EPH1" */

/* ========================= 模块状态 ========================= */

typedef struct {
    uint32_t  magic;
    uint16_t  count;
    uint16_t  reserved;
    ep_point_t points[EP_HISTORY_MAX];
} ep_hist_blob_t;

static SemaphoreHandle_t s_lock;            /* 保护 s_status / s_hist */
static SemaphoreHandle_t s_wake;            /* 请求立刻查询 */
static ep_status_t       s_status;
static ep_point_t        s_hist[EP_HISTORY_MAX];
static uint16_t          s_hist_count;
static char              s_room_id[EP_ROOM_ID_LEN] = EP_DEFAULT_ROOM_ID;

/* ========================= 小工具 ========================= */

static int hex_val(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_decode(const char *hex, uint8_t *out, size_t out_size)
{
    size_t len = strlen(hex);
    size_t i;

    if ((len & 1U) != 0U || len / 2 > out_size) {
        return -1;
    }
    for (i = 0; i < len / 2; i++) {
        int hi = hex_val(hex[2 * i]);
        int lo = hex_val(hex[2 * i + 1]);

        if (hi < 0 || lo < 0) {
            return -1;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return (int)(len / 2);
}

static void hex_encode(char *dst, const uint8_t *src, size_t len)
{
    static const char digits[] = "0123456789abcdef";
    size_t i;

    for (i = 0; i < len; i++) {
        dst[2 * i] = digits[src[i] >> 4];
        dst[2 * i + 1] = digits[src[i] & 0x0F];
    }
    dst[2 * len] = '\0';
}

/* 网络是否已经拿到 IP（WiFi 没连上就等待） */
static bool net_ready(void)
{
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip;

    if (netif == NULL) {
        return false;
    }
    if (esp_netif_get_ip_info(netif, &ip) != ESP_OK) {
        return false;
    }
    return ip.ip.addr != 0;
}

/* ========================= 签名头 ========================= */

/*
 * 生成一整轮请求共用的签名头：
 *   token = SM2({"um":"phAPI","pw":"phAPI","tm":ts})
 *   X-Signature = SM3(token + ts + secret)
 */
static esp_err_t build_auth(char *token, size_t token_size,
                            char *ts_str, size_t ts_size,
                            char *sig, size_t sig_size)
{
    uint8_t pub[SM2_PUBLIC_KEY_LEN];
    uint8_t digest[32];
    char payload[96];
    char sign_buf[512];
    time_t now = time(NULL);

    if (now < 1600000000) {
        now = (time_t)EP_FALLBACK_TS;
    }
    if (hex_decode(EP_PUBKEY_HEX + 2, pub, sizeof(pub)) != (int)sizeof(pub)) {
        return ESP_ERR_INVALID_ARG;
    }

    snprintf(payload, sizeof(payload),
             "{\"um\":\"phAPI\",\"pw\":\"phAPI\",\"tm\":%lld}", (long long)now);
    if (sm2_encrypt_hex(pub, (const uint8_t *)payload, strlen(payload),
                        token, token_size) != 0) {
        ESP_LOGE(TAG, "sm2 encrypt failed");
        return ESP_FAIL;
    }

    snprintf(ts_str, ts_size, "%lld", (long long)now);
    snprintf(sign_buf, sizeof(sign_buf), "%s%s%s", token, ts_str, EP_SECRET);
    sm3((const uint8_t *)sign_buf, strlen(sign_buf), digest);
    if (sig_size < sizeof(digest) * 2 + 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    hex_encode(sig, digest, sizeof(digest));
    return ESP_OK;
}

/* ========================= HTTP ========================= */

/*
 * 发一个 HTTP/1.1 GET（Connection: close），把响应体放到 resp。
 * 只用于本项目的固定服务端，所以没做 chunked 解码。
 */
static esp_err_t http_get(const char *path, const char *token,
                          const char *ts, const char *sig,
                          char *resp, size_t resp_size, int *resp_len)
{
    struct addrinfo hints;
    struct addrinfo *addr = NULL;
    struct timeval tv;
    /* token 278 + 签名 64 + 路径 ~160 + UA/Referer/其它头 ≈ 400，留足余量 */
    char req[1200];
    char *body;
    int sock = -1;
    int len;
    int sent;
    int total = 0;
    int n;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    if (getaddrinfo(EP_HOST, EP_PORT, &hints, &addr) != 0 || addr == NULL) {
        ESP_LOGW(TAG, "DNS 解析失败: %s", EP_HOST);
        return ESP_ERR_INVALID_STATE;
    }

    sock = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
    if (sock < 0) {
        freeaddrinfo(addr);
        return ESP_ERR_NO_MEM;
    }
    tv.tv_sec = EP_HTTP_TIMEOUT_MS / 1000;
    tv.tv_usec = 0;
    (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (connect(sock, addr->ai_addr, addr->ai_addrlen) != 0) {
        ESP_LOGW(TAG, "连接 %s 失败", EP_HOST);
        close(sock);
        freeaddrinfo(addr);
        return ESP_ERR_INVALID_STATE;
    }
    freeaddrinfo(addr);

    len = snprintf(req, sizeof(req),
                   "GET %s HTTP/1.1\r\n"
                   "Host: " EP_HOST "\r\n"
                   "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                   "AppleWebKit/537.36 (KHTML, like Gecko) "
                   "Chrome/158.0.0.0 Safari/537.36\r\n"
                   "Referer: %s\r\n"
                   "Accept: application/json, text/plain, */*\r\n"
                   "X-AuthToken: %s\r\n"
                   "X-Timestamp: %s\r\n"
                   "X-Signature: %s\r\n"
                   "Connection: close\r\n"
                   "\r\n",
                   path, EP_APP, token, ts, sig);
    if (len <= 0 || (size_t)len >= sizeof(req)) {
        close(sock);
        return ESP_ERR_INVALID_SIZE;
    }

    for (sent = 0; sent < len; ) {
        n = send(sock, req + sent, len - sent, 0);
        if (n <= 0) {
            close(sock);
            return ESP_ERR_INVALID_RESPONSE;
        }
        sent += n;
    }

    while (total < (int)resp_size - 1) {
        n = recv(sock, resp + total, resp_size - 1 - total, 0);
        if (n <= 0) {
            break;
        }
        total += n;
    }
    close(sock);
    resp[total] = '\0';

    if (total <= 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    /* 状态行必须是 200 */
    if (strncmp(resp, "HTTP/1.1 200", 12) != 0 &&
        strncmp(resp, "HTTP/1.0 200", 12) != 0) {
        ESP_LOGW(TAG, "HTTP 状态异常: %.16s", resp);
        if (resp_len != NULL) {
            *resp_len = total;
        }
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* 砍掉响应头，只留 XML 正文 */
    body = strstr(resp, "\r\n\r\n");
    if (body == NULL) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    body += 4;
    total = (int)strlen(body);
    memmove(resp, body, (size_t)total + 1);
    if (resp_len != NULL) {
        *resp_len = total;
    }
    return ESP_OK;
}

/* ========================= 取数 ========================= */

static void set_error(ep_status_t *st, ep_err_t code, const char *msg)
{
    st->error = code;
    if (msg != NULL) {
        strlcpy(st->error_msg, msg, sizeof(st->error_msg));
    } else {
        st->error_msg[0] = '\0';
    }
}

/* 查一次；成功返回 ESP_OK 并填满 st */
static esp_err_t fetch_once(ep_status_t *st)
{
    static char resp[EP_RESP_MAX];
    static char wallet_flag[8];
    static char wallet_value[24];
    char token[320];
    char ts[24];
    char sig[80];
    char path[192];
    char result[8];
    char msg[64];
    esp_err_t err;
    int32_t centi;

    if (!net_ready()) {
        set_error(st, EP_ERR_NET, "WiFi 未连接");
        return ESP_ERR_INVALID_STATE;
    }

    err = build_auth(token, sizeof(token), ts, sizeof(ts), sig, sizeof(sig));
    if (err != ESP_OK) {
        set_error(st, EP_ERR_NET, "签名头生成失败");
        return err;
    }

    /* ---------- 1) 房间信息：拿到房间名和第一块表 ---------- */
    snprintf(path, sizeof(path), "%sgetRoomMeterInfo?Room_ID=%s",
             EP_BASE, st->room_id);
    err = http_get(path, token, ts, sig, resp, sizeof(resp), NULL);
    if (err != ESP_OK) {
        set_error(st, (err == ESP_ERR_INVALID_RESPONSE) ? EP_ERR_HTTP : EP_ERR_NET,
                  (err == ESP_ERR_INVALID_RESPONSE) ? "HTTP 状态异常" : "连接服务器失败");
        return err;
    }
    if (ep_xml_get(resp, "result", result, sizeof(result)) != 0 ||
        strcmp(result, "1") != 0) {
        (void)ep_xml_get(resp, "msg", msg, sizeof(msg));
        set_error(st, EP_ERR_API, (msg[0] != '\0') ? msg : "房间号无效");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (ep_xml_get(resp, "RoomName", st->room_name, sizeof(st->room_name)) != 0) {
        st->room_name[0] = '\0';
    }
    if (ep_xml_get(resp, "RoomAddr", st->room_addr, sizeof(st->room_addr)) != 0) {
        st->room_addr[0] = '\0';
    }
    if (ep_xml_get(resp, "byUserWallet", wallet_flag, sizeof(wallet_flag)) != 0) {
        wallet_flag[0] = '\0';
    }
    if (ep_xml_get(resp, "meterId", st->meter_id, sizeof(st->meter_id)) != 0 ||
        st->meter_id[0] == '\0') {
        set_error(st, EP_ERR_PARSE, "该房间没有表具");
        return ESP_ERR_NOT_FOUND;
    }
    if (ep_xml_get(resp, "meter_address", st->meter_addr, sizeof(st->meter_addr)) != 0) {
        st->meter_addr[0] = '\0';
    }

    /* ---------- 2) 表内剩余（同一个 token！） ---------- */
    snprintf(path, sizeof(path), "%sgetReserveHKAM?AmMeter_ID=%s",
             EP_BASE, st->meter_id);
    err = http_get(path, token, ts, sig, resp, sizeof(resp), NULL);
    if (err != ESP_OK) {
        set_error(st, (err == ESP_ERR_INVALID_RESPONSE) ? EP_ERR_HTTP : EP_ERR_NET,
                  (err == ESP_ERR_INVALID_RESPONSE) ? "HTTP 状态异常" : "连接服务器失败");
        return err;
    }
    if (ep_xml_get(resp, "result", result, sizeof(result)) != 0 ||
        strcmp(result, "1") != 0) {
        (void)ep_xml_get(resp, "msg", msg, sizeof(msg));
        set_error(st, EP_ERR_API, (msg[0] != '\0') ? msg : "表具查询失败");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (ep_xml_get(resp, "remainPower", st->remain, sizeof(st->remain)) != 0) {
        set_error(st, EP_ERR_PARSE, "缺少 remainPower");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (ep_xml_get(resp, "remainName", st->unit, sizeof(st->unit)) != 0) {
        strlcpy(st->unit, "元", sizeof(st->unit));
    }
    if (ep_xml_get(resp, "state", st->state, sizeof(st->state)) != 0) {
        st->state[0] = '\0';
    }
    if (ep_xml_get(resp, "valve", st->valve, sizeof(st->valve)) != 0) {
        st->valve[0] = '\0';
    }
    if (ep_xml_get(resp, "readTime", st->read_time, sizeof(st->read_time)) != 0) {
        st->read_time[0] = '\0';
    }

    /* 账户余额优先：byUserWallet=1 时页面显示钱包余额 */
    if (strcmp(wallet_flag, "1") == 0 &&
        ep_xml_get(resp, "walletUsable", wallet_value, sizeof(wallet_value)) == 0) {
        strlcpy(st->remain, wallet_value, sizeof(st->remain));
    }

    centi = ep_money_to_centi(st->remain);
    if (centi == INT32_MIN) {
        set_error(st, EP_ERR_PARSE, "余额格式异常");
        return ESP_ERR_INVALID_RESPONSE;
    }
    st->remain_centi = centi;
    st->valid = true;
    st->error = EP_ERR_NONE;
    st->error_msg[0] = '\0';
    st->fetch_time = (uint32_t)time(NULL);
    if (st->fetch_time < 1600000000U) {
        st->fetch_time = 0;
    }
    return ESP_OK;
}

/* ========================= 历史 / NVS ========================= */

static void hist_save_locked(void)
{
    static ep_hist_blob_t blob;
    nvs_handle_t h;
    esp_err_t err;

    blob.magic = EP_HIST_MAGIC;
    blob.count = s_hist_count;
    blob.reserved = 0;
    memcpy(blob.points, s_hist, sizeof(ep_point_t) * s_hist_count);

    err = nvs_open("energy", NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs open: %s", esp_err_to_name(err));
        return;
    }
    err = nvs_set_blob(h, "hist", &blob,
                       sizeof(blob.magic) + sizeof(blob.count) +
                       sizeof(blob.reserved) + sizeof(ep_point_t) * s_hist_count);
    if (err == ESP_OK) {
        (void)nvs_commit(h);
    } else {
        ESP_LOGW(TAG, "nvs set hist: %s", esp_err_to_name(err));
    }
    nvs_close(h);
}

static void hist_append_locked(uint32_t ts, int32_t centi)
{
    if (s_hist_count >= EP_HISTORY_MAX) {
        memmove(&s_hist[0], &s_hist[1],
                sizeof(ep_point_t) * (EP_HISTORY_MAX - 1));
        s_hist_count = EP_HISTORY_MAX - 1;
    }
    s_hist[s_hist_count].ts = ts;
    s_hist[s_hist_count].centi = centi;
    s_hist_count++;
    hist_save_locked();
}

static void hist_load(void)
{
    static ep_hist_blob_t blob;
    nvs_handle_t h;
    size_t len = sizeof(blob);

    memset(&blob, 0, sizeof(blob));
    if (nvs_open("energy", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(h, "hist", &blob, &len) == ESP_OK &&
        blob.magic == EP_HIST_MAGIC && blob.count <= EP_HISTORY_MAX && len >= 8) {
        s_hist_count = blob.count;
        memcpy(s_hist, blob.points, sizeof(ep_point_t) * s_hist_count);
        ESP_LOGI(TAG, "history loaded: %u points", (unsigned)s_hist_count);
    }
    nvs_close(h);
}

static void room_load(void)
{
    nvs_handle_t h;
    char buf[EP_ROOM_ID_LEN];
    size_t len = sizeof(buf);

    if (nvs_open("energy", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    if (nvs_get_str(h, "room", buf, &len) == ESP_OK && buf[0] != '\0') {
        strlcpy(s_room_id, buf, sizeof(s_room_id));
    }
    nvs_close(h);
}

static esp_err_t room_save(const char *room)
{
    nvs_handle_t h;
    esp_err_t err;

    err = nvs_open("energy", NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, "room", room);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

/* ========================= 后台任务 ========================= */

static void energy_task(void *arg)
{
    (void)arg;

    for (;;) {
        ep_status_t st;
        esp_err_t err;
        int wait_sec;

        memset(&st, 0, sizeof(st));
        if (s_lock != NULL) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
        }
        st.refreshing = true;
        strlcpy(st.room_id, s_room_id, sizeof(st.room_id));
        s_status.refreshing = true;
        if (s_lock != NULL) {
            xSemaphoreGive(s_lock);
        }

        err = fetch_once(&st);

        if (s_lock != NULL) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
        }
        if (strcmp(st.room_id, s_room_id) != 0) {
            /* 查询过程中网页改了房间号：这次结果属于旧房间，丢弃，别污染新曲线 */
            ESP_LOGW(TAG, "房间已切到 %s，丢弃 %s 的查询结果",
                     s_room_id, st.room_id);
            s_status.refreshing = false;
        } else if (err == ESP_OK) {
            uint32_t ts = st.fetch_time;

            st.refreshing = false;
            s_status = st;
            hist_append_locked(ts, st.remain_centi);
            ESP_LOGI(TAG, "房间 %s 表内剩余 %s%s 状态 %s %s 抄表 %s",
                     s_status.room_name, s_status.remain, s_status.unit,
                     s_status.state, s_status.valve, s_status.read_time);
        } else {
            s_status.refreshing = false;
            s_status.error = st.error;
            strlcpy(s_status.error_msg, st.error_msg, sizeof(s_status.error_msg));
            ESP_LOGW(TAG, "查询失败: %s (%s)", st.error_msg,
                     esp_err_to_name(err));
        }
        if (s_lock != NULL) {
            xSemaphoreGive(s_lock);
        }

        /* 只在「电费」页时自动重绘，别打断用户正在看的页面 */
        if (err == ESP_OK && layout_no == GUI_LAYOUT_ENERGY) {
            GuiUpdate();
        }

        wait_sec = (err == ESP_OK) ? EP_FETCH_INTERVAL_SEC : EP_RETRY_SEC;
        (void)xSemaphoreTake(s_wake, pdMS_TO_TICKS(wait_sec * 1000));
    }
}

/* ========================= 对外接口 ========================= */

/* SM2 的随机标量走硬件 RNG，避免 rand() 的弱种子 */
static int energy_rng(uint8_t *buf, size_t len)
{
    esp_fill_random(buf, len);
    return 0;
}

esp_err_t Energy_Init(void)
{
    BaseType_t ret;

    s_lock = xSemaphoreCreateMutex();
    s_wake = xSemaphoreCreateBinary();
    if (s_lock == NULL || s_wake == NULL) {
        return ESP_ERR_NO_MEM;
    }

    room_load();
    hist_load();

    memset(&s_status, 0, sizeof(s_status));
    strlcpy(s_status.room_id, s_room_id, sizeof(s_status.room_id));
    s_status.error = EP_ERR_NONE;
    if (s_hist_count > 0) {
        /* 先用上次的历史值占位，避免上电后电费页一片空白 */
        const ep_point_t *last = &s_hist[s_hist_count - 1];

        s_status.valid = true;
        s_status.remain_centi = last->centi;
        s_status.fetch_time = last->ts;
        ep_format_centi(s_status.remain, sizeof(s_status.remain), last->centi);
        strlcpy(s_status.unit, "元", sizeof(s_status.unit));
    }

    sm2_set_random(energy_rng);

    ret = xTaskCreate(energy_task, "energy", EP_TASK_STACK, NULL,
                      EP_TASK_PRIO, NULL);
    if (ret != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "init ok: room=%s history=%u", s_room_id,
             (unsigned)s_hist_count);
    return ESP_OK;
}

void Energy_RequestRefresh(void)
{
    if (s_wake != NULL) {
        (void)xSemaphoreGive(s_wake);
    }
}

esp_err_t Energy_SetRoom(const char *room_id)
{
    size_t len;
    size_t i;

    if (room_id == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    len = strlen(room_id);
    if (len == 0 || len >= EP_ROOM_ID_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    for (i = 0; i < len; i++) {
        if (room_id[i] < '0' || room_id[i] > '9') {
            return ESP_ERR_INVALID_ARG;
        }
    }

    room_save(room_id);                 /* 先落盘，失败也继续用新房间查 */

    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    strlcpy(s_room_id, room_id, sizeof(s_room_id));

    /* 换房间后旧余额和曲线都不再属于这个房间，清掉 */
    s_hist_count = 0;
    memset(&s_status, 0, sizeof(s_status));
    strlcpy(s_status.room_id, s_room_id, sizeof(s_status.room_id));
    s_status.error = EP_ERR_NONE;
    hist_save_locked();
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }

    Energy_RequestRefresh();
    ESP_LOGI(TAG, "room changed to %s", room_id);
    return ESP_OK;
}

void Energy_CopyStatus(ep_status_t *out)
{
    if (out == NULL) {
        return;
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    *out = s_status;
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

uint16_t Energy_CopyHistory(ep_point_t *out, uint16_t max)
{
    uint16_t n;

    if (out == NULL || max == 0) {
        return 0;
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    n = (s_hist_count < max) ? s_hist_count : max;
    if (n > 0) {
        memcpy(out, &s_hist[s_hist_count - n], sizeof(ep_point_t) * n);
    }
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    return n;
}

char *Energy_ToJson(void)
{
    ep_status_t st;
    ep_point_t pts[EP_HISTORY_MAX];
    uint16_t n, i;
    cJSON *root;
    cJSON *arr;
    char *text;

    Energy_CopyStatus(&st);
    n = Energy_CopyHistory(pts, EP_HISTORY_MAX);

    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    cJSON_AddStringToObject(root, "room_id", st.room_id);
    cJSON_AddStringToObject(root, "room_name", st.room_name);
    cJSON_AddStringToObject(root, "room_addr", st.room_addr);
    cJSON_AddStringToObject(root, "meter_id", st.meter_id);
    cJSON_AddStringToObject(root, "meter_addr", st.meter_addr);
    cJSON_AddStringToObject(root, "remain", st.remain);
    cJSON_AddStringToObject(root, "unit", st.unit);
    cJSON_AddStringToObject(root, "state", st.state);
    cJSON_AddStringToObject(root, "valve", st.valve);
    cJSON_AddStringToObject(root, "read_time", st.read_time);
    cJSON_AddNumberToObject(root, "remain_centi", (double)st.remain_centi);
    cJSON_AddNumberToObject(root, "fetch_time", (double)st.fetch_time);
    cJSON_AddBoolToObject(root, "valid", st.valid ? 1 : 0);
    cJSON_AddBoolToObject(root, "refreshing", st.refreshing ? 1 : 0);
    cJSON_AddNumberToObject(root, "error", (double)st.error);
    cJSON_AddStringToObject(root, "error_msg", st.error_msg);
    cJSON_AddNumberToObject(root, "interval_sec", EP_FETCH_INTERVAL_SEC);
    cJSON_AddNumberToObject(root, "history_max", EP_HISTORY_MAX);

    arr = cJSON_AddArrayToObject(root, "history");
    for (i = 0; i < n; i++) {
        cJSON *item = cJSON_CreateObject();

        if (item == NULL) {
            break;
        }
        cJSON_AddNumberToObject(item, "ts", (double)pts[i].ts);
        cJSON_AddNumberToObject(item, "centi", (double)pts[i].centi);
        cJSON_AddItemToArray(arr, item);
    }

    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return text;
}

esp_err_t Energy_ApplyJson(const char *json, char *err, size_t err_size)
{
    cJSON *root;
    const cJSON *room;
    const cJSON *action;
    esp_err_t ret = ESP_OK;

    if (err != NULL && err_size > 0) {
        err[0] = '\0';
    }
    root = cJSON_Parse(json);
    if (root == NULL) {
        if (err != NULL && err_size > 0) {
            snprintf(err, err_size, "JSON 解析失败");
        }
        return ESP_ERR_INVALID_ARG;
    }

    room = cJSON_GetObjectItem(root, "room");
    action = cJSON_GetObjectItem(root, "action");

    if (cJSON_IsString(room) && room->valuestring != NULL) {
        ret = Energy_SetRoom(room->valuestring);
        if (ret != ESP_OK && err != NULL && err_size > 0) {
            snprintf(err, err_size, "房间号必须是 1~15 位数字");
        }
    } else if (cJSON_IsString(action) && action->valuestring != NULL &&
               strcmp(action->valuestring, "refresh") == 0) {
        Energy_RequestRefresh();
    } else {
        ret = ESP_ERR_INVALID_ARG;
        if (err != NULL && err_size > 0) {
            snprintf(err, err_size, "缺少 room 或 action=refresh");
        }
    }

    cJSON_Delete(root);
    return ret;
}

