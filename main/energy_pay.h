/*
 * @FilePath: \epd\main\energy_pay.h
 * @Description: 「能源易支付」电费查询：移植 fetch_remain.py 的取数逻辑，
 *               后台定时查询表内剩余，记录历史余额供墨水屏画曲线。
 *
 * 接口流程（token 必须整轮复用，换房间要重新建 token）：
 *   SM2+SM3 生成三个签名头
 *     -> getRoomMeterInfo?Room_ID=<房间号>   拿到房间信息 + 第一块表 meterId
 *     -> getReserveHKAM?AmMeter_ID=<meterId> 拿到表内剩余 / 状态 / 抄表时间
 *
 * 后台任务每 EP_FETCH_INTERVAL_SEC 秒查一次，成功结果写入 NVS
 * （命名空间 "energy"：room=房间号，hist=余额历史），掉电不丢。
 */
#ifndef __ENERGY_PAY_H__
#define __ENERGY_PAY_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 默认房间号（武汉校区 4 号楼 624） */
#define EP_DEFAULT_ROOM_ID      "00013178"
#define EP_ROOM_ID_LEN          16
/* 余额历史点数：15 分钟一个点 -> 24 小时 */
#define EP_HISTORY_MAX          96
#define EP_FETCH_INTERVAL_SEC   900

/* 错误码：GUI 按这个显示中文，避免字符串搬来搬去 */
typedef enum {
    EP_ERR_NONE = 0,
    EP_ERR_NET,         /* 没网 / 连不上服务器 */
    EP_ERR_HTTP,        /* HTTP 状态码不是 200 */
    EP_ERR_API,         /* result != 1（房间号错误、表具编号错误等） */
    EP_ERR_PARSE,       /* 返回的 XML 里没有需要的字段 */
    EP_ERR_NVS,         /* 保存历史失败 */
    EP_ERR_BUSY         /* 正在查询 */
} ep_err_t;

/* 一次查询的结果快照（字符串都是 UTF-8，绘制前要转 GB2312） */
typedef struct {
    bool     valid;                         /* 是否成功取到过数据 */
    bool     refreshing;                    /* 后台正在查询 */
    char     room_id[EP_ROOM_ID_LEN];       /* 当前房间号 */
    char     room_name[48];                 /* 房间名，如 "624" */
    char     room_addr[96];                 /* 房间地址 */
    char     meter_id[32];                  /* 表具编号 */
    char     meter_addr[24];                /* 表号 */
    char     remain[16];                    /* 表内剩余，如 "99.31" */
    char     unit[8];                       /* "元" */
    char     state[40];                     /* 表具状态，如 "电表--在线" */
    char     valve[16];                     /* 阀门状态，如 "分闸" */
    char     read_time[24];                 /* 抄表时间 "2026-12-10 10:22:33" */
    int32_t  remain_centi;                  /* 余额，单位 0.01 元 */
    uint32_t fetch_time;                    /* 最近一次成功查询的 unix 时间（0=未校时） */
    ep_err_t error;                         /* 最近一次失败原因（成功后清 0） */
    char     error_msg[64];                 /* 失败细节（服务端 msg / 简短说明，UTF-8） */
} ep_status_t;

/* 历史余额点：ts 为 unix 时间（0=当时还没校时），centi 单位 0.01 元 */
typedef struct {
    uint32_t ts;
    int32_t  centi;
} ep_point_t;

/*
 * 初始化：从 NVS 读房间号和历史，注入 esp_random，创建后台查询任务。
 * 必须在 WiFi 初始化之后调用。
 */
esp_err_t Energy_Init(void);

/* 请求后台立刻查一次（网页“刷新”按钮 / 按键用），不阻塞 */
void Energy_RequestRefresh(void);

/* 设置房间号（8 位数字，允许 1~15 位），保存到 NVS，并触发一次查询 */
esp_err_t Energy_SetRoom(const char *room_id);

/* 取状态快照（内部加锁，GUI / 网页可并发调用） */
void Energy_CopyStatus(ep_status_t *out);

/* 取历史余额（按时间从旧到新，返回实际点数） */
uint16_t Energy_CopyHistory(ep_point_t *out, uint16_t max);

/* 序列化状态 + 历史为 JSON（cJSON_PrintUnformatted，调用方 cJSON_free） */
char *Energy_ToJson(void);

/* 处理网页提交的 JSON：{"room":"00013178"} / {"action":"refresh"} */
esp_err_t Energy_ApplyJson(const char *json, char *err, size_t err_size);

#ifdef __cplusplus
}
#endif

#endif /* __ENERGY_PAY_H__ */
