/*
 * @Author: 'foxbrokenleaf' '2353919304@qq.com'
 * @Date: 2026-10-21 00:03:47
 * @LastEditors: 'foxbrokenleaf' '2353919304@qq.com'
 * @LastEditTime: 2026-11-26 22:30:00
 * @FilePath: \epd\main\http.h
 * @Description: 网页管理模块接口：关于设备 / 课表学期设置 / 清单 / 完整课程表。
 *
 * 由 bsp_http.c 在 HTTP 服务启动后调用 http_web_register() 注册以下路由：
 *   GET  /                管理页面（关于设备 + 课程表 + 清单）
 *   GET  /api/about       设备信息 JSON
 *   GET  /api/course      当前课表学期设置 JSON（学年/学期/当前周次）
 *   POST /api/course      更新课表学期设置 JSON（保存 NVS 并重绘墨水屏）
 *   GET  /api/checklist   当前清单 JSON
 *   POST /api/checklist   更新清单 JSON（保存 NVS 并切到清单页重绘）
 *   GET  /api/timetable   完整课程表 JSON（与导入格式一致）
 *   POST /api/timetable   导入/覆盖完整课程表 JSON（校验后保存 NVS）
 *   DELETE /api/timetable 清空完整课程表（保存 NVS）
 *   GET  /api/debug       调试状态（EPD / 字库 / 语音 / ESP32 / GPIO）
 *   POST /api/debug       执行调试命令（JSON 里的 cmd 字段区分功能）
 *   GET  /api/energy      电费状态 + 余额历史（表内剩余 / 状态 / 采样点）
 *   POST /api/energy      电费操作：{"action":"refresh"} 立刻查询，
 *                         {"room":"00013178"} 改房间号（写 NVS 并清空旧曲线）
 *     EPD:  epd_clear / epd_update / epd_test / epd_reverse / epd_page /
 *           epd_text / epd_point / epd_line / epd_rect / epd_circle
 *     字库: font_selftest / font_probe / font_toggle / font_read / font_raw
 *     ESP:  gpio_get / gpio_output / gpio_input / esp_restart
 *     语音: voice_play / voice_stop / voice_loop / voice_loop_stop / voice_volume /
 *           voice_wait / voice_info / voice_mode / voice_raw / voice_bus_test
 *   GET  /favicon.ico     空响应，避免浏览器反复 404
 */
#ifndef __HTTP_H__
#define __HTTP_H__

#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 注册网页与 API 路由。
 * server：httpd_start() 返回的服务句柄。
 * 返回 ESP_OK 表示全部注册成功。
 */
esp_err_t http_web_register(httpd_handle_t server);

#ifdef __cplusplus
}
#endif

#endif /* __HTTP_H__ */
