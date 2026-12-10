/*
 * @Author: 'foxbrokenleaf' '2353919304@qq.com'
 * @Date: 2026-10-21 00:03:47
 * @LastEditors: 'foxbrokenleaf' '2353919304@qq.com'
 * @LastEditTime: 2026-11-26 22:30:00
 * @FilePath: \epd\main\http.c
 * @Description: 网页管理模块（关于设备 / 课表学期设置 / 清单 / 完整课程表）。
 *
 * 页面使用内嵌 HTML（不依赖文件系统），接口：
 *   GET  /api/about      设备硬件、固件、网络、运行时间等信息
 *   GET  /api/course     当前课表学期设置（学年/学期/当前周次）
 *   POST /api/course     更新学期设置 -> 写入 NVS -> 重绘墨水屏
 *   GET  /api/checklist  当前清单（待办事项）
 *   POST /api/checklist  更新清单 -> 写入 NVS -> 切到清单页重绘
 *   GET  /api/timetable  完整课程表（与导入格式一致）
 *   POST /api/timetable  导入/覆盖完整课程表 -> 校验 -> 写入 NVS
 *   DELETE /api/timetable 清空完整课程表 -> 写入 NVS
 *   GET  /api/debug      调试页状态（EPD / 字库 / 语音 / ESP32 / GPIO）
 *   POST /api/debug      执行一条调试命令（cmd 字段区分功能）
 */
#include "http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "Checklist.h"
#include "DataStruct.h"
#include "Timetable.h"
#include "GUI.h"
#include "EPD.h"
#include "GT30L32S4W.h"
#include "bsp_GT30L32S4W.h"
#include "WT588F.h"
#include "bsp_WT588F.h"
#include "gb2312_map.h"
#include "bsp_rtc.h"
#include "energy_pay.h"

#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "HTTP_WEB";

/* POST 请求体上限（课表 JSON 很短） */
#define WEB_COURSE_BODY_MAX         768
/* 清单 POST 请求体上限：8 项 x (40 字节文字 + JSON 包装) 留足余量 */
#define WEB_CHECKLIST_BODY_MAX      1536
/* 课程表 POST 请求体上限：16 门课 x 64 个时段（紧凑 JSON 约 34 KB），留足余量 */
#define WEB_TIMETABLE_BODY_MAX      49152
/* 调试命令请求体上限：字段很少，只用于参数与短文本 */
#define WEB_DEBUG_BODY_MAX          1024
/* 保存后重绘墨水屏的任务栈（与按键任务一致） */
#define WEB_GUI_TASK_STACK          4096

/* ========================= 内嵌网页 ========================= */
/*
 * 每行一个 C 字符串，发送时逐行拼接（额外补换行）。
 * 页面内部一律使用单引号，避免 C 字符串转义。
 */
static const char *const INDEX_HTML[] = {
"<!DOCTYPE html>",
"<html lang='zh-CN'>",
"<head>",
"<meta charset='utf-8'>",
"<meta name='viewport' content='width=device-width, initial-scale=1'>",
"<title>墨水屏课表 · 设备管理</title>",
"<style>",
":root { color-scheme: dark; }",
"* { box-sizing: border-box; }",
"body {",
"  margin: 0;",
"  min-height: 100vh;",
"  font-family: 'Segoe UI', 'Microsoft YaHei', sans-serif;",
"  background: radial-gradient(circle at top, #2a3040 0%, #1a1b1e 55%);",
"  color: #e6e6e6;",
"}",
"header {",
"  padding: 22px 20px 10px;",
"  max-width: 760px;",
"  margin: 0 auto;",
"}",
"header h1 { margin: 0; font-size: 1.45rem; letter-spacing: 0.5px; }",
"header p { margin: 6px 0 0; color: #9aa4b2; font-size: 0.86rem; }",
"nav {",
"  display: flex;",
"  flex-wrap: wrap;",
"  gap: 10px;",
"  max-width: 760px;",
"  margin: 8px auto 0;",
"  padding: 0 20px;",
"}",
".tab {",
"  flex: 1;",
"  padding: 11px 16px;",
"  border-radius: 12px;",
"  border: 1px solid #3e4147;",
"  background: #2b2d31;",
"  color: #b0b8c4;",
"  font-size: 0.95rem;",
"  cursor: pointer;",
"  transition: all 0.15s;",
"}",
".tab.active {",
"  background: #5b8cff;",
"  border-color: #5b8cff;",
"  color: #fff;",
"  box-shadow: 0 8px 18px rgba(91, 140, 255, 0.25);",
"}",
"main { max-width: 760px; margin: 0 auto; padding: 16px 20px 40px; }",
".card {",
"  background: #24262a;",
"  border: 1px solid #3e4147;",
"  border-radius: 16px;",
"  padding: 18px 20px;",
"  margin-bottom: 14px;",
"}",
".card h2 {",
"  margin: 0 0 12px;",
"  font-size: 1rem;",
"  letter-spacing: 0.3px;",
"  display: flex;",
"  align-items: center;",
"  gap: 8px;",
"}",
".card h2::before {",
"  content: '';",
"  width: 4px;",
"  height: 16px;",
"  border-radius: 2px;",
"  background: #5b8cff;",
"}",
".row {",
"  display: flex;",
"  justify-content: space-between;",
"  gap: 14px;",
"  padding: 8px 0;",
"  border-bottom: 1px dashed #3a3d42;",
"  font-size: 0.9rem;",
"}",
".row:last-child { border-bottom: none; padding-bottom: 0; }",
".row .k { color: #9aa4b2; flex: none; }",
".row .v { text-align: right; word-break: break-all; }",
".field { display: flex; flex-direction: column; gap: 6px; margin-bottom: 14px; }",
".field label { font-size: 0.82rem; color: #9aa4b2; letter-spacing: 0.4px; }",
".field input, .field select {",
"  width: 100%;",
"  padding: 11px 13px;",
"  background: #1d1f22;",
"  border: 1px solid #3e4147;",
"  border-radius: 11px;",
"  color: #e6e6e6;",
"  font-size: 0.95rem;",
"  outline: none;",
"}",
".field input:focus, .field select:focus { border-color: #5b8cff; }",
".field textarea {",
"  width: 100%;",
"  min-height: 240px;",
"  padding: 11px 13px;",
"  background: #1d1f22;",
"  border: 1px solid #3e4147;",
"  border-radius: 11px;",
"  color: #e6e6e6;",
"  font-family: Consolas, 'Courier New', monospace;",
"  font-size: 0.82rem;",
"  line-height: 1.5;",
"  resize: vertical;",
"  outline: none;",
"}",
".field textarea:focus { border-color: #5b8cff; }",
".field input[type=file] { padding: 9px 12px; font-size: 0.82rem; }",
".time-range { display: flex; align-items: center; gap: 10px; }",
".time-range span { color: #9aa4b2; font-size: 0.85rem; }",
".hint { color: #8a93a0; font-size: 0.78rem; margin: 0; }",
".list-row { display: flex; align-items: center; gap: 10px; margin-bottom: 8px; }",
".list-row .no { width: 20px; flex: none; text-align: right; color: #8a93a0; font-size: 0.82rem; }",
".list-row input[type=checkbox] {",
"  width: 20px;",
"  height: 20px;",
"  flex: none;",
"  accent-color: #5b8cff;",
"  cursor: pointer;",
"}",
".list-row input[type=text] {",
"  flex: 1;",
"  min-width: 0;",
"  padding: 10px 12px;",
"  background: #1d1f22;",
"  border: 1px solid #3e4147;",
"  border-radius: 10px;",
"  color: #e6e6e6;",
"  font-size: 0.92rem;",
"  outline: none;",
"}",
".list-row input[type=text]:focus { border-color: #5b8cff; }",
".list-row input.done { color: #7d8590; text-decoration: line-through; }",
"#listRows { margin: 10px 0; }",
".actions { display: flex; gap: 10px; justify-content: flex-end; margin-top: 6px; }",
".grid2 { display: grid; grid-template-columns: 1fr 1fr; gap: 12px; }",
".course-list { display: flex; flex-direction: column; gap: 8px; margin: 10px 0; }",
".course-item {",
"  display: flex;",
"  align-items: flex-start;",
"  gap: 10px;",
"  padding: 10px 12px;",
"  border-radius: 11px;",
"  background: #1d1f22;",
"  border: 1px solid #3e4147;",
"}",
".course-item .info { flex: 1; min-width: 0; }",
".course-item .name { font-size: 0.94rem; font-weight: 600; color: #e6e6e6; }",
".course-item .meta { margin-top: 4px; font-size: 0.78rem; color: #8a93a0; line-height: 1.45; }",
".course-item .code {",
"  flex: none;",
"  padding: 3px 8px;",
"  border-radius: 20px;",
"  background: #2d3748;",
"  color: #9db7ff;",
"  font-size: 0.72rem;",
"  font-weight: 600;",
"}",
".btn-small { padding: 7px 14px; font-size: 0.8rem; }",
".btn-danger { background: #a94b4b; color: #fff; }",
".btn-danger:hover { background: #bf5a5a; }",
".btn {",
"  padding: 11px 22px;",
"  border: none;",
"  border-radius: 30px;",
"  font-size: 0.92rem;",
"  font-weight: 600;",
"  cursor: pointer;",
"  transition: background 0.15s, transform 0.1s;",
"}",
".btn:active { transform: scale(0.97); }",
".btn-primary { background: #5b8cff; color: #fff; }",
".btn-primary:hover { background: #6f9cff; }",
".btn-ghost { background: #34373c; color: #c9d1dc; }",
".btn-ghost:hover { background: #3f4349; }",
".grid3 { display: grid; grid-template-columns: repeat(3, 1fr); gap: 12px; }",
".debug-log {",
"  min-height: 110px;",
"  max-height: 240px;",
"  overflow: auto;",
"  padding: 12px 14px;",
"  border-radius: 12px;",
"  border-left: 4px solid #5b8cff;",
"  background: #141517;",
"  color: #b0e0a0;",
"  font-family: Consolas, 'Courier New', monospace;",
"  font-size: 0.8rem;",
"  line-height: 1.5;",
"  white-space: pre-wrap;",
"  word-break: break-all;",
"}",
".pin-note { color: #d6a85a; }",
"#toast {",
"  position: fixed;",
"  left: 50%;",
"  bottom: 28px;",
"  transform: translateX(-50%) translateY(20px);",
"  padding: 11px 22px;",
"  border-radius: 40px;",
"  background: #2b2d31;",
"  border: 1px solid #4a4e54;",
"  color: #e6e6e6;",
"  font-size: 0.88rem;",
"  opacity: 0;",
"  pointer-events: none;",
"  transition: all 0.2s;",
"  max-width: 90vw;",
"  text-align: center;",
"}",
"#toast.show { opacity: 1; transform: translateX(-50%) translateY(0); }",
"#toast.ok { border-color: #3f9c5c; }",
"#toast.err { border-color: #d05a5a; }",
"@media (max-width: 480px) {",
"  .grid2 { grid-template-columns: 1fr; }",
"  .grid3 { grid-template-columns: 1fr 1fr; }",
"  .actions { flex-direction: column-reverse; }",
"  .btn { width: 100%; }",
"}",
"</style>",
"</head>",
"<body>",
"<header>",
"  <h1>墨水屏课表 · 设备管理</h1>",
"  <p id='hostLine'>正在读取设备信息…</p>",
"</header>",
"<nav>",
"  <button class='tab active' id='tabAbout' type='button'>关于设备</button>",
"  <button class='tab' id='tabTimetable' type='button'>课程表</button>",
"  <button class='tab' id='tabChecklist' type='button'>清单</button>",
"  <button class='tab' id='tabEnergy' type='button'>电费</button>",
"  <button class='tab' id='tabDebug' type='button'>调试</button>",
"</nav>",
"<main>",
"  <section id='pageAbout'>",
"    <div class='card'>",
"      <h2>设备信息</h2>",
"      <div id='deviceList'></div>",
"    </div>",
"    <div class='card'>",
"      <h2>运行状态</h2>",
"      <div id='runtimeList'></div>",
"    </div>",
"    <div class='card'>",
"      <h2>当前课表</h2>",
"      <div id='courseSummary'></div>",
"    </div>",
"  </section>",
"  <section id='pageChecklist' hidden>",
"    <div class='card'>",
"      <h2>今日清单</h2>",
"      <p class='hint' id='listStat'>正在读取…</p>",
"      <div id='listRows'></div>",
"      <p class='hint'>最多 8 项；文字留空保存后即删除该项；每项最多 40 字节（约 13 个汉字），只支持 GB2312 汉字、英文和数字。</p>",
"      <div class='actions'>",
"        <button class='btn btn-ghost' id='listReloadBtn' type='button'>读取当前值</button>",
"        <button class='btn btn-ghost' id='listClearBtn' type='button'>清空填写</button>",
"        <button class='btn btn-primary' id='listSaveBtn' type='button'>保存并刷新屏幕</button>",
"      </div>",
"    </div>",
"  </section>",
"  <section id='pageEnergy' hidden>",
"    <div class='card'>",
"      <h2>表内剩余</h2>",
"      <div id='energySummary'><p class='hint'>正在读取…</p></div>",
"      <div class='field'>",
"        <label for='energyRoom'>房间号（Room_ID）</label>",
"        <input id='energyRoom' type='text' maxlength='15' placeholder='00013178' autocomplete='off'>",
"      </div>",
"      <p class='hint'>设备每 15 分钟自动查询一次并写入 NVS；改房间号会清空旧曲线。保存房间号后会立刻查一次，墨水屏会切到「电费」页。</p>",
"      <div class='actions'>",
"        <button class='btn btn-ghost' id='energyReloadBtn' type='button'>读取当前值</button>",
"        <button class='btn btn-primary' id='energyRefreshBtn' type='button'>立即查询</button>",
"        <button class='btn btn-ghost' id='energyRoomBtn' type='button'>保存房间号</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>余额曲线（最近 24 小时）</h2>",
"      <canvas id='energyChart' width='720' height='240' style='width:100%;height:auto;background:#1d1f22;border-radius:12px'></canvas>",
"      <p class='hint' id='energyChartHint'>每 15 分钟一个采样点，最多保留 96 个点。</p>",
"    </div>",
"  </section>",
"  <section id='pageTimetable' hidden>",
"    <div class='card'>",
"      <h2>学期设置</h2>",
"      <div class='grid2'>",
"        <div class='field'>",
"          <label for='academicYear'>学年</label>",
"          <input id='academicYear' type='text' maxlength='9' placeholder='2025-2026' autocomplete='off'>",
"        </div>",
"        <div class='field'>",
"          <label for='semester'>学期</label>",
"          <select id='semester'>",
"            <option value='0'>未设置</option>",
"            <option value='1'>第一学期</option>",
"            <option value='2'>第二学期</option>",
"          </select>",
"        </div>",
"      </div>",
"      <div class='field'>",
"        <label for='displayWeek'>学期周次（墨水屏当前显示）</label>",
"        <input id='displayWeek' type='number' min='1' max='53' value='12'>",
"      </div>",
"      <p class='hint'>课程页按这里的周次和当前时间显示正在上 / 今天下一节课程；学年 / 学期也会一并保存到 NVS。</p>",
"      <div class='actions'>",
"        <button class='btn btn-ghost' id='settingsReloadBtn' type='button'>读取当前值</button>",
"        <button class='btn btn-primary' id='settingsSaveBtn' type='button'>保存学期设置</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>手动添加课程</h2>",
"      <div class='field'>",
"        <label for='courseName'>课程名称</label>",
"        <input id='courseName' type='text' maxlength='40' placeholder='如 高等数学' autocomplete='off'>",
"      </div>",
"      <div class='field'>",
"        <label for='courseClassroom'>上课地点</label>",
"        <input id='courseClassroom' type='text' maxlength='24' placeholder='如 A102' autocomplete='off'>",
"      </div>",
"      <div class='field'>",
"        <label for='courseTeacher'>上课老师</label>",
"        <input id='courseTeacher' type='text' maxlength='24' placeholder='如 张老师' autocomplete='off'>",
"      </div>",
"      <div class='field'>",
"        <label for='courseDay'>上课星期</label>",
"        <select id='courseDay'>",
"          <option value='1'>周一</option>",
"          <option value='2'>周二</option>",
"          <option value='3'>周三</option>",
"          <option value='4'>周四</option>",
"          <option value='5'>周五</option>",
"          <option value='6'>周六</option>",
"          <option value='7'>周日</option>",
"        </select>",
"      </div>",
"      <div class='field'>",
"        <label>第 x-y 节</label>",
"        <div class='time-range'>",
"          <input id='periodStart' type='number' min='1' max='99' value='1'>",
"          <span>至</span>",
"          <input id='periodEnd' type='number' min='1' max='99' value='2'>",
"        </div>",
"      </div>",
"      <div class='field'>",
"        <label>上下课时间</label>",
"        <div class='time-range'>",
"          <input id='courseStartTime' type='time' value='08:00'>",
"          <span>至</span>",
"          <input id='courseEndTime' type='time' value='09:40'>",
"        </div>",
"      </div>",
"      <div class='field'>",
"        <label for='courseWeeks'>学期周次（如 1-16 或 1,3,5-8）</label>",
"        <input id='courseWeeks' type='text' maxlength='120' value='1-16' autocomplete='off'>",
"      </div>",
"      <p class='hint'>每门课只对应一个星期，同一课程多天上课请添加多次；添加后立即写入 NVS 并刷新墨水屏。课程名 ≤40 字节，教室 / 老师 ≤24 字节，且只支持 GB2312 字符。</p>",
"      <div class='actions'>",
"        <button class='btn btn-primary' id='manualAddBtn' type='button'>添加到课程表</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>课程列表</h2>",
"      <p class='hint' id='timetableStat'>正在读取…</p>",
"      <div id='courseList' class='course-list'></div>",
"      <div class='actions'>",
"        <button class='btn btn-danger' id='clearTimetableBtn' type='button'>清空课程表</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>JSON 导入 / 导出</h2>",
"      <p class='hint'>导入会覆盖当前全部课程。根对象键为 4 位数字课程编号；每门课必须包含 CourseName、CourseDuration、CourseSessions、Classroom、Teacher，可选 Day（1=周一…7=周日）、StartTime / EndTime（HH:MM）。</p>",
"      <div class='field'>",
"        <label for='timetableFile'>选择 JSON 文件</label>",
"        <input id='timetableFile' type='file' accept='.json,application/json'>",
"      </div>",
"      <div class='field'>",
"        <label for='timetableJson'>课程表 JSON</label>",
"        <textarea id='timetableJson' spellcheck='false' placeholder='在此粘贴课程表 JSON'></textarea>",
"      </div>",
"      <p class='hint'>至少 1 门、最多 16 门课程；每门最多 8 个 CourseDuration、64 个 CourseSessions；节次 1~99，周次 1~53，星期 1~7。</p>",
"      <div class='actions'>",
"        <button class='btn btn-ghost' id='timetableTemplateBtn' type='button'>填入模板</button>",
"        <button class='btn btn-ghost' id='timetableReloadBtn' type='button'>读取当前</button>",
"        <button class='btn btn-ghost' id='timetableDownloadBtn' type='button'>导出 JSON</button>",
"        <button class='btn btn-primary' id='timetableSaveBtn' type='button'>导入并保存</button>",
"      </div>",
"    </div>",
"  </section>",
"  <section id='pageDebug' hidden>",
"    <div class='card'>",
"      <h2>调试状态</h2>",
"      <p class='hint'>以下操作会直接作用于硬件。墨水屏全刷约 3~6 秒，刷新期间请等待状态中的“屏幕忙”变为否。</p>",
"      <div id='debugStatus'></div>",
"      <div class='actions'>",
"        <button class='btn btn-ghost' id='debugRefreshBtn' type='button'>刷新状态</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>EPD 墨水屏</h2>",
"      <div class='grid3'>",
"        <div class='field'>",
"          <label for='epdPage'>显示页面</label>",
"          <select id='epdPage'>",
"            <option value='0'>0 课程</option>",
"            <option value='1' selected>1 时钟</option>",
"            <option value='2'>2 日历</option>",
"            <option value='3'>3 清单</option>",
"          </select>",
"        </div>",
"      </div>",
"      <div class='actions'>",
"        <button class='btn btn-ghost' id='epdClearBtn' type='button'>清屏</button>",
"        <button class='btn btn-ghost' id='epdTestBtn' type='button'>测试图</button>",
"        <button class='btn btn-ghost' id='epdReverseBtn' type='button'>反色刷新</button>",
"        <button class='btn btn-ghost' id='epdUpdateBtn' type='button'>仅刷新</button>",
"        <button class='btn btn-primary' id='epdPageBtn' type='button'>显示页面</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>EPD 绘图测试</h2>",
"      <div class='grid3'>",
"        <div class='field'><label for='epdX'>x</label><input id='epdX' type='number' value='20'></div>",
"        <div class='field'><label for='epdY'>y</label><input id='epdY' type='number' value='30'></div>",
"        <div class='field'><label for='epdX2'>x2</label><input id='epdX2' type='number' value='260'></div>",
"        <div class='field'><label for='epdY2'>y2</label><input id='epdY2' type='number' value='120'></div>",
"        <div class='field'><label for='epdW'>宽</label><input id='epdW' type='number' value='120'></div>",
"        <div class='field'><label for='epdH'>高</label><input id='epdH' type='number' value='60'></div>",
"        <div class='field'><label for='epdRadius'>半径</label><input id='epdRadius' type='number' value='30'></div>",
"        <div class='field'>",
"          <label for='epdSize'>文本字号</label>",
"          <select id='epdSize'><option value='8'>8x16</option><option value='64'>32x64</option></select>",
"        </div>",
"        <div class='field'>",
"          <label for='epdFilled'>填充</label>",
"          <select id='epdFilled'><option value='0'>否</option><option value='1'>是</option></select>",
"        </div>",
"        <div class='field'>",
"          <label for='epdLevel'>点电平</label>",
"          <select id='epdLevel'><option value='1'>黑点</option><option value='0'>白点</option></select>",
"        </div>",
"        <div class='field'>",
"          <label for='epdInverted'>反白</label>",
"          <select id='epdInverted'><option value='0'>否</option><option value='1'>是</option></select>",
"        </div>",
"      </div>",
"      <div class='field'>",
"        <label for='epdText'>文本（UTF-8，自动转 GB2312）</label>",
"        <input id='epdText' type='text' maxlength='32' value='ESP32 TEST'>",
"      </div>",
"      <div class='actions'>",
"        <button class='btn btn-primary' id='epdTextBtn' type='button'>显示文本</button>",
"        <button class='btn btn-ghost' id='epdPointBtn' type='button'>画点</button>",
"        <button class='btn btn-ghost' id='epdLineBtn' type='button'>画线</button>",
"        <button class='btn btn-ghost' id='epdRectBtn' type='button'>矩形</button>",
"        <button class='btn btn-ghost' id='epdCircleBtn' type='button'>圆形</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>GT30L32S4W 字库</h2>",
"      <div class='grid3'>",
"        <div class='field'>",
"          <label for='fontSelect'>字库</label>",
"          <select id='fontSelect'>",
"            <option value='0'>ASCII 5x7</option>",
"            <option value='3' selected>ASCII 8x16</option>",
"            <option value='4'>ASCII 12x24</option>",
"            <option value='5'>ASCII 16x32</option>",
"            <option value='6'>Arial 12</option>",
"            <option value='8'>Arial 16</option>",
"            <option value='10'>Arial 24</option>",
"            <option value='12'>Arial 32</option>",
"            <option value='14'>汉字 12x12</option>",
"            <option value='15'>汉字 16x16</option>",
"            <option value='16'>汉字 24x24</option>",
"            <option value='17'>汉字 32x32</option>",
"            <option value='18'>特殊 8x16</option>",
"          </select>",
"        </div>",
"        <div class='field'><label for='fontChar'>ASCII 字符</label><input id='fontChar' type='text' maxlength='1' value='A'></div>",
"        <div class='field'><label for='fontGb'>GB2312 编码</label><input id='fontGb' type='text' maxlength='4' value='B0A1' placeholder='B0A1'></div>",
"      </div>",
"      <div class='grid3'>",
"        <div class='field'><label for='fontAddr'>原始地址（HEX）</label><input id='fontAddr' type='text' value='0x02C9D0'></div>",
"        <div class='field'><label for='fontLen'>原始长度</label><input id='fontLen' type='number' min='1' max='128' value='16'></div>",
"        <div class='field'><label for='fontToggleMs'>翻转时长 ms</label><input id='fontToggleMs' type='number' min='100' max='10000' value='1000'></div>",
"      </div>",
"      <div class='actions'>",
"        <button class='btn btn-primary' id='fontReadAsciiBtn' type='button'>读 ASCII</button>",
"        <button class='btn btn-primary' id='fontReadGbBtn' type='button'>读汉字</button>",
"        <button class='btn btn-ghost' id='fontSelftestBtn' type='button'>字库自检</button>",
"        <button class='btn btn-ghost' id='fontProbeBtn' type='button'>总线探测</button>",
"        <button class='btn btn-ghost' id='fontToggleBtn' type='button'>引脚翻转</button>",
"        <button class='btn btn-ghost' id='fontRawBtn' type='button'>读原始数据</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>ESP32 / GPIO</h2>",
"      <div class='grid3'>",
"        <div class='field'><label for='espPin'>GPIO 编号</label><input id='espPin' type='number' min='0' max='39' value='2'></div>",
"        <div class='field'>",
"          <label for='espLevel'>输出电平</label>",
"          <select id='espLevel'><option value='1'>1 高</option><option value='0'>0 低</option></select>",
"        </div>",
"        <div class='field'>",
"          <label for='espPull'>输入上下拉</label>",
"          <select id='espPull'><option value='none'>无</option><option value='up'>上拉</option><option value='down'>下拉</option></select>",
"        </div>",
"      </div>",
"      <p class='hint pin-note'>GPIO 6~11 接 Flash，已禁止操作；34~39 只能输入。GPIO 12/13/14/21/23/25/26/27/32/33/35 已接外设，改动会直接影响 EPD / 字库 / 语音 / 按键。</p>",
"      <div class='actions'>",
"        <button class='btn btn-primary' id='espReadBtn' type='button'>读取电平</button>",
"        <button class='btn btn-ghost' id='espOutBtn' type='button'>设为输出</button>",
"        <button class='btn btn-ghost' id='espInBtn' type='button'>设为输入</button>",
"        <button class='btn btn-danger' id='espRestartBtn' type='button'>重启 ESP32</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>WT588F 语音</h2>",
"      <div class='grid3'>",
"        <div class='field'><label for='voiceAddr'>语音地址</label><input id='voiceAddr' type='number' min='0' max='999' value='1'></div>",
"        <div class='field'><label for='voiceVolume'>音量 0~15</label><input id='voiceVolume' type='number' min='0' max='15' value='12'></div>",
"        <div class='field'><label for='voiceTimeout'>等待超时 ms</label><input id='voiceTimeout' type='number' min='0' max='10000' value='3000'></div>",
"        <div class='field'><label for='voiceBusMs'>总线测试 ms</label><input id='voiceBusMs' type='number' min='100' max='5000' value='1000'></div>",
"        <div class='field'>",
"          <label for='voiceWire'>通信方式</label>",
"          <select id='voiceWire'><option value='one'>一线</option><option value='two' selected>两线</option></select>",
"        </div>",
"        <div class='field'>",
"          <label for='voiceAddrMode'>地址模式</label>",
"          <select id='voiceAddrMode'><option value='single' selected>单字节</option><option value='double'>双字节</option></select>",
"        </div>",
"      </div>",
"      <div class='field'><label for='voiceRaw'>原始指令（HEX）</label><input id='voiceRaw' type='text' value='0xFFF2'></div>",
"      <div class='actions'>",
"        <button class='btn btn-primary' id='voicePlayBtn' type='button'>播放</button>",
"        <button class='btn btn-ghost' id='voiceStopBtn' type='button'>停止</button>",
"        <button class='btn btn-ghost' id='voiceLoopBtn' type='button'>循环</button>",
"        <button class='btn btn-ghost' id='voiceLoopStopBtn' type='button'>停止循环</button>",
"        <button class='btn btn-ghost' id='voiceVolumeBtn' type='button'>设置音量</button>",
"        <button class='btn btn-ghost' id='voiceInfoBtn' type='button'>回读信息</button>",
"        <button class='btn btn-ghost' id='voiceWaitBtn' type='button'>等待播完</button>",
"        <button class='btn btn-ghost' id='voiceModeBtn' type='button'>应用模式</button>",
"        <button class='btn btn-ghost' id='voiceRawBtn' type='button'>发送原始指令</button>",
"        <button class='btn btn-ghost' id='voiceBusTestBtn' type='button'>总线波形</button>",
"      </div>",
"    </div>",
"    <div class='card'>",
"      <h2>调试输出</h2>",
"      <div class='debug-log' id='debugLog'>等待操作...</div>",
"      <div class='actions'>",
"        <button class='btn btn-ghost' id='debugClearLogBtn' type='button'>清空输出</button>",
"      </div>",
"    </div>",
"  </section>",
"</main>",
"<div id='toast'></div>",
"<script>",
"const SEMESTER_TEXT = ['未设置', '第一学期', '第二学期'];",
"const DAY_TEXT = ['周一', '周二', '周三', '周四', '周五', '周六', '周日'];",
"const TIMETABLE_TEMPLATE = {",
"  '0001': {",
"    CourseName: '高等数学',",
"    Day: 1,",
"    CourseDuration: [{ Start: 1, End: 2 }],",
"    CourseSessions: [",
"      { Week: 1, Start: 1, End: 2 },",
"      { Week: 2, Start: 1, End: 2 }",
"    ],",
"    Classroom: 'A102',",
"    Teacher: '张老师',",
"    StartTime: '08:00',",
"    EndTime: '09:40'",
"  }",
"};",
"function el(id) { return document.getElementById(id); }",
"function esc(value) {",
"  return String(value === null || value === undefined ? '' : value)",
"    .replace(/[&<>]/g, function (c) { return { '&': '&amp;', '<': '&lt;', '>': '&gt;' }[c]; });",
"}",
"function rows(target, pairs) {",
"  el(target).innerHTML = pairs.map(function (p) {",
"    return `<div class='row'><span class='k'>${esc(p[0])}</span><span class='v'>${esc(p[1])}</span></div>`;",
"  }).join('');",
"}",
"let toastTimer = null;",
"function toast(message, ok) {",
"  const box = el('toast');",
"  box.textContent = message;",
"  box.className = 'show ' + (ok ? 'ok' : 'err');",
"  clearTimeout(toastTimer);",
"  toastTimer = setTimeout(function () { box.className = ''; }, 3200);",
"}",
"function showTab(name) {",
"  const names = ['about', 'timetable', 'checklist', 'energy', 'debug'];",
"  names.forEach(function (n) {",
"    const key = n.charAt(0).toUpperCase() + n.slice(1);",
"    el('tab' + key).classList.toggle('active', n === name);",
"    el('page' + key).hidden = (n !== name);",
"  });",
"  stopDebugPolling();",
"  if (name === 'about') { loadAbout(); }",
"  else if (name === 'timetable') { loadSettings(); loadTimetable(); }",
"  else if (name === 'energy') { loadEnergy(); }",
"  else if (name === 'debug') { loadDebugStatus(); startDebugPolling(); }",
"  else { loadChecklist(); }",
"}",
"async function loadAbout() {",
"  try {",
"    const data = await Promise.all([",
"      fetch('/api/about').then(function (r) { return r.json(); }),",
"      fetch('/api/course').then(function (r) { return r.json(); }),",
"      fetch('/api/timetable').then(function (r) { return r.json(); })",
"    ]);",
"    const about = data[0];",
"    const course = data[1];",
"    const timetable = data[2] || {};",
"    const keys = Object.keys(timetable);",
"    let sessions = 0;",
"    keys.forEach(function (key) {",
"      sessions += ((timetable[key] || {}).CourseSessions || []).length;",
"    });",
"    el('hostLine').textContent = about.ip + ' · ' + about.chip_model + ' · 固件 ' + about.firmware;",
"    rows('deviceList', [",
"      ['芯片型号', about.chip_model],",
"      ['核心数', about.chip_cores + ' 核'],",
"      ['芯片版本', 'v' + about.chip_revision],",
"      ['MAC 地址', about.mac],",
"      ['Flash 容量', about.flash_size],",
"      ['固件版本', about.firmware],",
"      ['IDF 版本', about.idf_version],",
"      ['编译时间', about.build_time]",
"    ]);",
"    rows('runtimeList', [",
"      ['运行时间', about.uptime],",
"      ['复位原因', about.reset_reason],",
"      ['空闲堆', about.heap_free],",
"      ['最小空闲堆', about.heap_min],",
"      ['Wi-Fi', about.ssid + '（' + about.rssi + ' dBm）'],",
"      ['IP 地址', about.ip],",
"      ['设备时间', about.time]",
"    ]);",
"    rows('courseSummary', [",
"      ['学年', course.AcademicYear || '未设置'],",
"      ['学期', SEMESTER_TEXT[course.Semester] || '未设置'],",
"      ['当前显示周次', '第 ' + course.Semester_Week_Now + ' 周'],",
"      ['课程门数', keys.length + ' 门'],",
"      ['上课时段', sessions + ' 个']",
"    ]);",
"  } catch (e) {",
"    toast('设备信息读取失败', false);",
"  }",
"}",
"function fillSettings(course) {",
"  el('academicYear').value = course.AcademicYear || '';",
"  el('semester').value = String(course.Semester || 0);",
"  el('displayWeek').value = course.Semester_Week_Now || 1;",
"}",
"async function loadSettings() {",
"  try {",
"    const course = await fetch('/api/course').then(function (r) { return r.json(); });",
"    fillSettings(course);",
"  } catch (e) {",
"    toast('学期设置读取失败', false);",
"  }",
"}",
"async function saveSettings() {",
"  const year = (el('academicYear').value || '').trim();",
"  if (year && !/^\\d{4}-\\d{4}$/.test(year)) {",
"    toast('学年格式应为 YYYY-YYYY，如 2025-2026', false);",
"    return;",
"  }",
"  const week = Number(el('displayWeek').value);",
"  if (!Number.isInteger(week) || week < 1 || week > 53) {",
"    toast('学期周次应为 1~53 的整数', false);",
"    return;",
"  }",
"  const body = {",
"    AcademicYear: year,",
"    Semester: Number(el('semester').value),",
"    Semester_Week_Now: week",
"  };",
"  el('settingsSaveBtn').disabled = true;",
"  try {",
"    const res = await fetch('/api/course', {",
"      method: 'POST',",
"      headers: { 'Content-Type': 'application/json' },",
"      body: JSON.stringify(body)",
"    });",
"    const data = await res.json();",
"    toast(data.message || (res.ok ? '学期设置已保存' : '保存失败'), res.ok);",
"    if (res.ok) { await loadSettings(); }",
"  } catch (e) {",
"    toast('保存请求失败', false);",
"  } finally {",
"    el('settingsSaveBtn').disabled = false;",
"  }",
"}",
"const LIST_MAX = 8;",
"const LIST_TEXT_MAX = 40;",
"function byteLength(text) {",
"  return new TextEncoder().encode(text).length;",
"}",
"function buildListRows() {",
"  let html = '';",
"  for (let i = 0; i < LIST_MAX; i++) {",
"    html += `<div class='list-row'>` +",
"      `<span class='no'>${i + 1}</span>` +",
"      `<input id='listDone${i}' type='checkbox' title='标记完成'>` +",
"      `<input id='listText${i}' type='text' maxlength='40' autocomplete='off' placeholder='第 ${i + 1} 项'>` +",
"      `</div>`;",
"  }",
"  el('listRows').innerHTML = html;",
"  for (let i = 0; i < LIST_MAX; i++) {",
"    el('listDone' + i).addEventListener('change', function () { syncDoneStyle(i); });",
"  }",
"}",
"function syncDoneStyle(i) {",
"  el('listText' + i).classList.toggle('done', el('listDone' + i).checked);",
"}",
"function fillList(data) {",
"  const items = data.items || [];",
"  for (let i = 0; i < LIST_MAX; i++) {",
"    const item = items[i] || { text: '', done: false };",
"    el('listText' + i).value = item.text || '';",
"    el('listDone' + i).checked = !!item.done;",
"    syncDoneStyle(i);",
"  }",
"  el('listStat').textContent = '已完成 ' + (data.done || 0) + ' / ' + (data.total || 0) + ' 项';",
"}",
"async function loadChecklist() {",
"  try {",
"    const data = await fetch('/api/checklist').then(function (r) { return r.json(); });",
"    fillList(data);",
"  } catch (e) {",
"    toast('清单读取失败', false);",
"  }",
"}",
"function clearList() {",
"  for (let i = 0; i < LIST_MAX; i++) {",
"    el('listText' + i).value = '';",
"    el('listDone' + i).checked = false;",
"    syncDoneStyle(i);",
"  }",
"  el('listStat').textContent = '填写已清空，保存后生效';",
"}",
"async function saveChecklist() {",
"  const items = [];",
"  for (let i = 0; i < LIST_MAX; i++) {",
"    const text = (el('listText' + i).value || '').trim();",
"    if (byteLength(text) > LIST_TEXT_MAX) {",
"      toast('第 ' + (i + 1) + ' 项太长：最多 ' + LIST_TEXT_MAX + ' 字节（约 13 个汉字）', false);",
"      return;",
"    }",
"    items.push({ text: text, done: el('listDone' + i).checked });",
"  }",
"  el('listSaveBtn').disabled = true;",
"  try {",
"    const res = await fetch('/api/checklist', {",
"      method: 'POST',",
"      headers: { 'Content-Type': 'application/json' },",
"      body: JSON.stringify({ items: items })",
"    });",
"    const data = await res.json();",
"    toast(data.message || (res.ok ? '保存成功' : '保存失败'), res.ok);",
"    if (res.ok) { await loadChecklist(); }",
"  } catch (e) {",
"    toast('保存请求失败', false);",
"  } finally {",
"    el('listSaveBtn').disabled = false;",
"  }",
"}",
"function formatWeeks(weeks) {",
"  const sorted = Array.from(new Set(weeks)).filter(function (w) {",
"    return Number.isInteger(w) && w >= 1 && w <= 53;",
"  }).sort(function (a, b) { return a - b; });",
"  if (!sorted.length) { return '未设置'; }",
"  const parts = [];",
"  let start = sorted[0];",
"  let prev = sorted[0];",
"  for (let i = 1; i < sorted.length; i++) {",
"    if (sorted[i] === prev + 1) { prev = sorted[i]; continue; }",
"    parts.push(start === prev ? String(start) : start + '-' + prev);",
"    start = prev = sorted[i];",
"  }",
"  parts.push(start === prev ? String(start) : start + '-' + prev);",
"  return parts.join(',');",
"}",
"function parseWeeks(text) {",
"  const raw = String(text || '').trim();",
"  if (!raw) { return null; }",
"  const result = [];",
"  let invalid = false;",
"  raw.split(/[,，\\s]+/).forEach(function (part) {",
"    if (!part) { return; }",
"    const match = part.match(/^(\\d{1,2})(?:-(\\d{1,2}))?$/);",
"    if (!match) { invalid = true; return; }",
"    const first = Number(match[1]);",
"    const last = match[2] ? Number(match[2]) : first;",
"    if (first < 1 || last > 53 || first > last) { invalid = true; return; }",
"    for (let w = first; w <= last; w++) {",
"      if (result.indexOf(w) < 0) { result.push(w); }",
"    }",
"  });",
"  if (invalid || !result.length) { return null; }",
"  return result.sort(function (a, b) { return a - b; });",
"}",
"function nextCourseCode(data) {",
"  for (let i = 1; i <= 9999; i++) {",
"    const code = String(i).padStart(4, '0');",
"    if (!data[code]) { return code; }",
"  }",
"  return null;",
"}",
"function renderCourseList(data) {",
"  const keys = Object.keys(data || {});",
"  if (!keys.length) {",
"    el('courseList').innerHTML = `<p class='hint'>当前没有课程，请手动添加或导入 JSON。</p>`;",
"    return;",
"  }",
"  el('courseList').innerHTML = keys.map(function (key) {",
"    const course = data[key] || {};",
"    const dayText = DAY_TEXT[Number(course.Day) - 1] || '星期未设置';",
"    const duration = (course.CourseDuration || []).map(function (item) {",
"      return item && item.Start ? ('第 ' + item.Start + '-' + item.End + ' 节') : '';",
"    }).filter(Boolean).join(' / ');",
"    const periodText = duration || '节次未设置';",
"    const timeText = (course.StartTime && course.EndTime)",
"      ? (course.StartTime + '-' + course.EndTime) : '时间未设置';",
"    const weeks = (course.CourseSessions || []).map(function (s) { return Number(s.Week); });",
"    const weekText = formatWeeks(weeks);",
"    return `<div class='course-item'>` +",
"      `<span class='code'>${esc(key)}</span>` +",
"      `<div class='info'>` +",
"        `<div class='name'>${esc(course.CourseName || '未命名课程')}</div>` +",
"        `<div class='meta'>${esc(dayText)} · ${esc(periodText)} · ${esc(timeText)} · ${esc(course.Classroom || '地点未设置')} · ${esc(course.Teacher || '老师未设置')}</div>` +",
"        `<div class='meta'>周次：${esc(weekText)} · 共 ${weeks.length} 个时段</div>` +",
"      `</div>` +",
"      `<button class='btn btn-ghost btn-small' data-code='${esc(key)}' type='button'>删除</button>` +",
"    `</div>`;",
"  }).join('');",
"  el('courseList').querySelectorAll('button[data-code]').forEach(function (button) {",
"    button.addEventListener('click', function () { deleteTimetableCourse(button.getAttribute('data-code')); });",
"  });",
"}",
"async function loadTimetable() {",
"  try {",
"    const data = await fetch('/api/timetable').then(function (r) { return r.json(); });",
"    const keys = Object.keys(data || {});",
"    let sessions = 0;",
"    keys.forEach(function (key) {",
"      sessions += (((data[key] || {}).CourseSessions) || []).length;",
"    });",
"    el('timetableJson').value = JSON.stringify(data, null, 2);",
"    renderCourseList(data || {});",
"    el('timetableStat').textContent = keys.length",
"      ? ('已保存 ' + keys.length + ' 门课程，共 ' + sessions + ' 个上课时段')",
"      : '当前没有保存课程表，可手动添加或导入 JSON';",
"  } catch (e) {",
"    toast('课程表读取失败', false);",
"  }",
"}",
"async function submitTimetable(data) {",
"  const keys = Object.keys(data || {});",
"  const options = keys.length",
"    ? { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(data) }",
"    : { method: 'DELETE' };",
"  try {",
"    const res = await fetch('/api/timetable', options);",
"    const result = await res.json();",
"    toast(result.message || (res.ok ? '保存成功' : '保存失败'), res.ok);",
"    if (res.ok) { await loadTimetable(); }",
"    return res.ok;",
"  } catch (e) {",
"    toast('保存请求失败', false);",
"    return false;",
"  }",
"}",
"async function deleteTimetableCourse(code) {",
"  if (!confirm('确定删除课程 ' + code + '？')) { return; }",
"  try {",
"    const data = await fetch('/api/timetable').then(function (r) { return r.json(); });",
"    delete data[code];",
"    await submitTimetable(data);",
"  } catch (e) {",
"    toast('删除失败', false);",
"  }",
"}",
"async function clearTimetable() {",
"  if (!confirm('确定清空全部课程？此操作会写入 NVS。')) { return; }",
"  el('clearTimetableBtn').disabled = true;",
"  try {",
"    await submitTimetable({});",
"  } finally {",
"    el('clearTimetableBtn').disabled = false;",
"  }",
"}",
"async function addManualCourse() {",
"  const name = (el('courseName').value || '').trim();",
"  const classroom = (el('courseClassroom').value || '').trim();",
"  const teacher = (el('courseTeacher').value || '').trim();",
"  if (!name) { toast('请填写课程名称', false); return; }",
"  if (byteLength(name) > 40) { toast('课程名称最多 40 字节（约 13 个汉字）', false); return; }",
"  if (byteLength(classroom) > 24) { toast('上课地点最多 24 字节（约 8 个汉字）', false); return; }",
"  if (byteLength(teacher) > 24) { toast('上课老师最多 24 字节（约 8 个汉字）', false); return; }",
"  const day = Number(el('courseDay').value);",
"  if (!Number.isInteger(day) || day < 1 || day > 7) { toast('请选择上课星期', false); return; }",
"  const start = Number(el('periodStart').value);",
"  const end = Number(el('periodEnd').value);",
"  if (!Number.isInteger(start) || !Number.isInteger(end) ||",
"      start < 1 || start > 99 || end < 1 || end > 99 || start > end) {",
"    toast('节次应为 1~99 的整数，且开始节次不能大于结束节次', false);",
"    return;",
"  }",
"  const startTime = el('courseStartTime').value;",
"  const endTime = el('courseEndTime').value;",
"  if (!startTime || !endTime || startTime >= endTime) {",
"    toast('结束时间必须晚于开始时间', false);",
"    return;",
"  }",
"  const weeks = parseWeeks(el('courseWeeks').value);",
"  if (!weeks) { toast('周次格式错误，请填写如 1-16 或 1,3,5-8（1~53）', false); return; }",
"  if (weeks.length > 64) { toast('单门课程最多 64 个上课时段', false); return; }",
"  el('manualAddBtn').disabled = true;",
"  try {",
"    const data = await fetch('/api/timetable').then(function (r) { return r.json(); });",
"    if (Object.keys(data || {}).length >= 16) {",
"      toast('最多保存 16 门课程，请先删除部分课程', false);",
"      return;",
"    }",
"    const code = nextCourseCode(data || {});",
"    if (!code) { toast('没有可用的 4 位课程编号', false); return; }",
"    data[code] = {",
"      CourseName: name,",
"      Day: day,",
"      CourseDuration: [{ Start: start, End: end }],",
"      CourseSessions: weeks.map(function (week) { return { Week: week, Start: start, End: end }; }),",
"      Classroom: classroom,",
"      Teacher: teacher,",
"      StartTime: startTime,",
"      EndTime: endTime",
"    };",
"    const ok = await submitTimetable(data);",
"    if (ok) {",
"      el('courseName').value = '';",
"      el('courseClassroom').value = '';",
"      el('courseTeacher').value = '';",
"    }",
"  } catch (e) {",
"    toast('添加课程失败', false);",
"  } finally {",
"    el('manualAddBtn').disabled = false;",
"  }",
"}",
"function fillTemplate() {",
"  el('timetableJson').value = JSON.stringify(TIMETABLE_TEMPLATE, null, 2);",
"  el('timetableStat').textContent = '已填入模板，点击“导入并保存”后覆盖当前课程表';",
"}",
"function readTimetableFile() {",
"  const input = el('timetableFile');",
"  const file = input.files && input.files[0];",
"  if (!file) { return; }",
"  const reader = new FileReader();",
"  reader.onload = function () {",
"    el('timetableJson').value = String(reader.result || '');",
"    el('timetableStat').textContent = '已读取 ' + file.name + '，点击“导入并保存”生效';",
"  };",
"  reader.onerror = function () { toast('文件读取失败', false); };",
"  reader.readAsText(file, 'utf-8');",
"}",
"function downloadTimetable() {",
"  const text = (el('timetableJson').value || '').trim();",
"  if (!text) { toast('没有可导出的课程表', false); return; }",
"  const blob = new Blob([text], { type: 'application/json;charset=utf-8' });",
"  const url = URL.createObjectURL(blob);",
"  const link = document.createElement('a');",
"  link.href = url;",
"  link.download = 'timetable.json';",
"  document.body.appendChild(link);",
"  link.click();",
"  document.body.removeChild(link);",
"  setTimeout(function () { URL.revokeObjectURL(url); }, 1000);",
"  toast('课程表 JSON 已导出', true);",
"}",
"async function saveTimetable() {",
"  const text = (el('timetableJson').value || '').trim();",
"  if (!text) { toast('请先粘贴或选择课程表 JSON', false); return; }",
"  let data;",
"  try { data = JSON.parse(text); } catch (e) { toast('JSON 格式错误：' + e.message, false); return; }",
"  if (data === null || typeof data !== 'object' || Array.isArray(data)) {",
"    toast('根节点必须是对象（4 位数字编号 -> 课程）', false);",
"    return;",
"  }",
"  const keys = Object.keys(data);",
"  if (!keys.length) { toast('课程表不能为空，至少要有 1 门课程', false); return; }",
"  if (keys.length > 16) { toast('最多保存 16 门课程', false); return; }",
"  for (let i = 0; i < keys.length; i++) {",
"    const course = data[keys[i]];",
"    if (!/^[0-9]{4}$/.test(keys[i])) { toast('课程编号 “' + keys[i] + '” 必须是 4 位数字', false); return; }",
"    if (course === null || typeof course !== 'object' || Array.isArray(course)) {",
"      toast('课程 ' + keys[i] + ' 的内容必须是对象', false);",
"      return;",
"    }",
"  }",
"  const body = JSON.stringify(data);",
"  if (byteLength(body) > 49152) { toast('课程表 JSON 太大（最多 48 KB）', false); return; }",
"  el('timetableSaveBtn').disabled = true;",
"  try {",
"    const res = await fetch('/api/timetable', {",
"      method: 'POST',",
"      headers: { 'Content-Type': 'application/json' },",
"      body: body",
"    });",
"    const result = await res.json();",
"    toast(result.message || (res.ok ? '导入成功' : '导入失败'), res.ok);",
"    if (res.ok) { await loadTimetable(); }",
"  } catch (e) {",
"    toast('导入请求失败', false);",
"  } finally {",
"    el('timetableSaveBtn').disabled = false;",
"  }",
"}",
"let debugTimer = null;",
"function dbgLog(text) {",
"  const box = el('debugLog');",
"  if (!box) { return; }",
"  const old = box.textContent;",
"  box.textContent = (old && old !== '等待操作...' ? old + '\\n' : '') + text;",
"  box.scrollTop = box.scrollHeight;",
"}",
"function debugNum(id) { const n = Number(el(id).value); return isNaN(n) ? 0 : n; }",
"function debugDetail(data) {",
"  let detail = '';",
"  if (data.hex) { detail += '\\nHEX(' + data.len + '): ' + data.hex; }",
"  if (data.advance !== undefined) { detail += '\\n步进: ' + data.advance + ' px'; }",
"  if (data.main !== undefined) { detail += '\\n主控程序: ' + data.main; }",
"  if (data.project !== undefined) { detail += '\\n工程编号: ' + data.project; }",
"  if (data.version !== undefined) { detail += '\\n版本号: ' + data.version; }",
"  if (data.pin !== undefined) { detail += '\\nGPIO' + data.pin + ' = ' + data.level; }",
"  return detail;",
"}",
"async function debugRun(body, label) {",
"  const stamp = new Date().toLocaleTimeString('zh-CN', { hour12: false });",
"  dbgLog('[' + stamp + '] ' + label + ' ...');",
"  try {",
"    const res = await fetch('/api/debug', {",
"      method: 'POST',",
"      headers: { 'Content-Type': 'application/json' },",
"      body: JSON.stringify(body)",
"    });",
"    const data = await res.json();",
"    const msg = data.message || (res.ok ? '成功' : '失败');",
"    dbgLog('[' + stamp + '] ' + msg + debugDetail(data));",
"    toast(msg, res.ok);",
"    if (res.ok) { loadDebugStatus(); }",
"  } catch (e) {",
"    dbgLog('[' + stamp + '] 请求失败: ' + e.message);",
"    toast('调试请求失败', false);",
"  }",
"}",
"function renderDebugStatus(data) {",
"  const epd = data.epd || {};",
"  const font = data.font || {};",
"  const voice = data.voice || {};",
"  const esp = data.esp || {};",
"  const gpio = (esp.gpio || []).map(function (g) { return 'GPIO' + g.pin + '=' + g.level; }).join('  ');",
"  const fontState = font.selftest === 1 ? '通过' : (font.selftest === 0 ? '失败' : '未执行');",
"  rows('debugStatus', [",
"    ['EPD', (epd.width || 0) + 'x' + (epd.height || 0) + ' · 当前页 ' + (epd.layout || 0) + ' · 屏幕忙 ' + (epd.busy ? '是' : '否')],",
"    ['字库', (font.ready ? '在线' : '离线') + ' · ' + (Math.round((font.clock_hz || 0) / 1000)) + ' kHz · 自检 ' + fontState],",
"    ['WT588F', (voice.ready ? '在线' : '离线') + ' · ' + (voice.busy ? '播放中' : '空闲') + ' · 音量 ' + voice.volume + ' · ' + voice.wire + '/' + voice.addr_mode],",
"    ['ESP32', (esp.chip || '--') + ' · ' + (esp.cores || 0) + ' 核 rev' + (esp.revision || 0) + ' · 堆 ' + esp.heap_free + ' / ' + esp.heap_min],",
"    ['运行', (esp.uptime || '--') + ' · ' + (esp.reset_reason || '--')],",
"    ['GPIO', gpio || '--']",
"  ]);",
"}",
"function energyMoney(centi) {",
"  return (centi / 100).toFixed(2);",
"}",
"function drawEnergyChart(points) {",
"  const canvas = el('energyChart');",
"  if (!canvas) { return; }",
"  const ctx = canvas.getContext('2d');",
"  const w = canvas.width, h = canvas.height;",
"  ctx.clearRect(0, 0, w, h);",
"  ctx.font = '15px sans-serif';",
"  if (!points || points.length === 0) {",
"    ctx.fillStyle = '#8a93a0';",
"    ctx.fillText('暂无数据', 20, h / 2);",
"    el('energyChartHint').textContent = '还没有采样点，点「立即查询」试一次。';",
"    return;",
"  }",
"  const left = 78, right = w - 16, top = 20, bottom = h - 34;",
"  let min = points[0].centi, max = points[0].centi;",
"  points.forEach(function (p) { min = Math.min(min, p.centi); max = Math.max(max, p.centi); });",
"  if (max - min < 100) { const mid = (max + min) / 2; min = mid - 50; max = mid + 50; }",
"  const pad = (max - min) * 0.1;",
"  min -= pad; max += pad;",
"  ctx.strokeStyle = '#3e4147';",
"  ctx.fillStyle = '#8a93a0';",
"  ctx.lineWidth = 1;",
"  for (let i = 0; i <= 4; i++) {",
"    const y = top + (bottom - top) * i / 4;",
"    ctx.beginPath(); ctx.moveTo(left, y); ctx.lineTo(right, y); ctx.stroke();",
"    ctx.fillText(energyMoney(max - (max - min) * i / 4), 8, y + 5);",
"  }",
"  const n = points.length;",
"  const t0 = points[0].ts || 0, t1 = points[n - 1].ts || 0;",
"  const useTime = t0 > 0 && t1 > t0;",
"  ctx.strokeStyle = '#5b8cff';",
"  ctx.lineWidth = 3;",
"  ctx.beginPath();",
"  points.forEach(function (p, i) {",
"    const x = n === 1 ? (left + right) / 2 : (useTime ? left + (right - left) * (p.ts - t0) / (t1 - t0) : left + (right - left) * i / (n - 1));",
"    const y = bottom - (bottom - top) * (p.centi - min) / (max - min);",
"    if (i === 0) { ctx.moveTo(x, y); } else { ctx.lineTo(x, y); }",
"  });",
"  ctx.stroke();",
"  const last = points[n - 1];",
"  const lx = n === 1 ? (left + right) / 2 : right;",
"  const ly = bottom - (bottom - top) * (last.centi - min) / (max - min);",
"  ctx.fillStyle = '#5b8cff';",
"  ctx.beginPath(); ctx.arc(lx, ly, 5, 0, Math.PI * 2); ctx.fill();",
"  const hint = '最新 ' + energyMoney(last.centi) + ' 元 · ' + n + ' 个采样点';",
"  el('energyChartHint').textContent = useTime ? (hint + ' · 从 ' + new Date(points[0].ts * 1000).toLocaleString() + ' 开始') : hint;",
"}",
"async function loadEnergy() {",
"  try {",
"    const d = await fetch('/api/energy').then(function (r) { return r.json(); });",
"    el('energyRoom').value = d.room_id || '';",
"    const hist = d.history || [];",
"    rows('energySummary', [",
"      ['房间', (d.room_name || '--') + '（' + (d.room_id || '--') + '）'],",
"      ['表内剩余', d.valid ? (d.remain + ' ' + (d.unit || '元')) : '--'],",
"      ['表具', (d.state || '--') + ' / ' + (d.valve || '--')],",
"      ['抄表时间', d.read_time || '--'],",
"      ['最近更新', d.refreshing ? '查询中…' : (d.error ? ('失败：' + (d.error_msg || '未知原因')) : (d.fetch_time ? new Date(d.fetch_time * 1000).toLocaleString() : '--'))],",
"      ['采样点', hist.length + ' / ' + (d.history_max || 0) + '（每 ' + Math.round((d.interval_sec || 0) / 60) + ' 分钟）']",
"    ]);",
"    drawEnergyChart(hist);",
"  } catch (e) {",
"    toast('电费读取失败', false);",
"  }",
"}",
"async function energyPost(body, okText) {",
"  try {",
"    const res = await fetch('/api/energy', {",
"      method: 'POST',",
"      headers: { 'Content-Type': 'application/json' },",
"      body: JSON.stringify(body)",
"    });",
"    const data = await res.json();",
"    toast(data.message || (res.ok ? okText : '操作失败'), res.ok);",
"    if (res.ok) { setTimeout(loadEnergy, 1200); }",
"  } catch (e) {",
"    toast('操作失败', false);",
"  }",
"}",
"function saveEnergyRoom() {",
"  const room = (el('energyRoom').value || '').trim();",
"  if (!/^[0-9]{1,15}$/.test(room)) {",
"    toast('房间号应为 1~15 位数字', false);",
"    return;",
"  }",
"  energyPost({ room: room }, '房间号已保存');",
"}",
"async function loadDebugStatus() {",
"  try {",
"    const data = await fetch('/api/debug').then(function (r) { return r.json(); });",
"    renderDebugStatus(data);",
"  } catch (e) {}",
"}",
"function startDebugPolling() { stopDebugPolling(); debugTimer = setInterval(loadDebugStatus, 2500); }",
"function stopDebugPolling() { if (debugTimer) { clearInterval(debugTimer); debugTimer = null; } }",
"function epdSend(cmd, extra) { debugRun(Object.assign({ cmd: cmd }, extra || {}), 'EPD ' + cmd); }",
"el('tabAbout').addEventListener('click', function () { showTab('about'); });",
"el('tabChecklist').addEventListener('click', function () { showTab('checklist'); });",
"el('tabTimetable').addEventListener('click', function () { showTab('timetable'); });",
"el('tabDebug').addEventListener('click', function () { showTab('debug'); });",
"el('debugRefreshBtn').addEventListener('click', loadDebugStatus);",
"el('debugClearLogBtn').addEventListener('click', function () { el('debugLog').textContent = '等待操作...'; });",
"el('epdClearBtn').addEventListener('click', function () { epdSend('epd_clear'); });",
"el('epdTestBtn').addEventListener('click', function () { epdSend('epd_test'); });",
"el('epdReverseBtn').addEventListener('click', function () { epdSend('epd_reverse'); });",
"el('epdUpdateBtn').addEventListener('click', function () { epdSend('epd_update'); });",
"el('epdPageBtn').addEventListener('click', function () { epdSend('epd_page', { page: debugNum('epdPage') }); });",
"el('epdTextBtn').addEventListener('click', function () {",
"  epdSend('epd_text', { x: debugNum('epdX'), y: debugNum('epdY'), text: el('epdText').value, size: debugNum('epdSize'), inverted: debugNum('epdInverted') });",
"});",
"el('epdPointBtn').addEventListener('click', function () {",
"  epdSend('epd_point', { x: debugNum('epdX'), y: debugNum('epdY'), level: debugNum('epdLevel') });",
"});",
"el('epdLineBtn').addEventListener('click', function () {",
"  epdSend('epd_line', { x: debugNum('epdX'), y: debugNum('epdY'), x2: debugNum('epdX2'), y2: debugNum('epdY2') });",
"});",
"el('epdRectBtn').addEventListener('click', function () {",
"  epdSend('epd_rect', { x: debugNum('epdX'), y: debugNum('epdY'), w: debugNum('epdW'), h: debugNum('epdH'), filled: debugNum('epdFilled') });",
"});",
"el('epdCircleBtn').addEventListener('click', function () {",
"  epdSend('epd_circle', { x: debugNum('epdX'), y: debugNum('epdY'), r: debugNum('epdRadius'), filled: debugNum('epdFilled') });",
"});",
"el('fontReadAsciiBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'font_read', font: debugNum('fontSelect'), char: el('fontChar').value }, '字库 ASCII');",
"});",
"el('fontReadGbBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'font_read', font: debugNum('fontSelect'), gb: el('fontGb').value }, '字库汉字');",
"});",
"el('fontSelftestBtn').addEventListener('click', function () { debugRun({ cmd: 'font_selftest' }, '字库自检'); });",
"el('fontProbeBtn').addEventListener('click', function () { debugRun({ cmd: 'font_probe' }, '字库总线探测'); });",
"el('fontToggleBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'font_toggle', ms: debugNum('fontToggleMs') }, '字库引脚翻转');",
"});",
"el('fontRawBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'font_raw', addr: el('fontAddr').value, len: debugNum('fontLen') }, '字库原始读取');",
"});",
"el('espReadBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'gpio_get', pin: debugNum('espPin') }, 'GPIO 读取');",
"});",
"el('espOutBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'gpio_output', pin: debugNum('espPin'), level: debugNum('espLevel') }, 'GPIO 输出');",
"});",
"el('espInBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'gpio_input', pin: debugNum('espPin'), pull: el('espPull').value }, 'GPIO 输入');",
"});",
"el('espRestartBtn').addEventListener('click', function () {",
"  if (confirm('确定重启 ESP32？调试输出会断开。')) { debugRun({ cmd: 'esp_restart' }, 'ESP32 重启'); }",
"});",
"el('voicePlayBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'voice_play', addr: debugNum('voiceAddr') }, '语音播放');",
"});",
"el('voiceStopBtn').addEventListener('click', function () { debugRun({ cmd: 'voice_stop' }, '语音停止'); });",
"el('voiceLoopBtn').addEventListener('click', function () { debugRun({ cmd: 'voice_loop' }, '语音循环'); });",
"el('voiceLoopStopBtn').addEventListener('click', function () { debugRun({ cmd: 'voice_loop_stop' }, '语音停止循环'); });",
"el('voiceVolumeBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'voice_volume', volume: debugNum('voiceVolume') }, '语音音量');",
"});",
"el('voiceInfoBtn').addEventListener('click', function () { debugRun({ cmd: 'voice_info' }, '语音信息回读'); });",
"el('voiceWaitBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'voice_wait', timeout: debugNum('voiceTimeout') }, '语音等待播完');",
"});",
"el('voiceModeBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'voice_mode', wire: el('voiceWire').value, addr_mode: el('voiceAddrMode').value }, '语音模式');",
"});",
"el('voiceRawBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'voice_raw', code: el('voiceRaw').value }, '语音原始指令');",
"});",
"el('voiceBusTestBtn').addEventListener('click', function () {",
"  debugRun({ cmd: 'voice_bus_test', ms: debugNum('voiceBusMs') }, '语音总线波形');",
"});",
"el('settingsReloadBtn').addEventListener('click', loadSettings);",
"el('settingsSaveBtn').addEventListener('click', saveSettings);",
"el('manualAddBtn').addEventListener('click', addManualCourse);",
"el('clearTimetableBtn').addEventListener('click', clearTimetable);",
"el('listReloadBtn').addEventListener('click', loadChecklist);",
"el('listClearBtn').addEventListener('click', clearList);",
"el('listSaveBtn').addEventListener('click', saveChecklist);",
"el('energyReloadBtn').addEventListener('click', loadEnergy);",
"el('energyRefreshBtn').addEventListener('click', function () { energyPost({ action: 'refresh' }, '已请求查询'); });",
"el('energyRoomBtn').addEventListener('click', saveEnergyRoom);",
"el('timetableTemplateBtn').addEventListener('click', fillTemplate);",
"el('timetableReloadBtn').addEventListener('click', loadTimetable);",
"el('timetableDownloadBtn').addEventListener('click', downloadTimetable);",
"el('timetableFile').addEventListener('change', readTimetableFile);",
"el('timetableSaveBtn').addEventListener('click', saveTimetable);",
"buildListRows();",
"showTab('about');",
"</script>",
"</body>",
"</html>",
};

/* ========================= 通用响应 ========================= */

static esp_err_t web_send_json(httpd_req_t *req, cJSON *root)
{
    char *out;
    esp_err_t ret;

    if (root == NULL) {
        return httpd_resp_send_500(req);
    }

    out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (out == NULL) {
        return httpd_resp_send_500(req);
    }

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    ret = httpd_resp_send(req, out, HTTPD_RESP_USE_STRLEN);
    cJSON_free(out);

    return ret;
}

static esp_err_t web_send_result(httpd_req_t *req, bool ok, const char *message, const char *status)
{
    cJSON *root = cJSON_CreateObject();

    if (root == NULL) {
        return httpd_resp_send_500(req);
    }

    cJSON_AddBoolToObject(root, "ok", ok);
    cJSON_AddStringToObject(root, "message", (message != NULL) ? message : "");
    httpd_resp_set_status(req, status);

    return web_send_json(req, root);
}

/* ========================= 格式化小工具 ========================= */

static void web_format_bytes(char *buf, size_t len, uint32_t bytes)
{
    if (bytes >= (1024U * 1024U)) {
        snprintf(buf, len, "%u.%u MB", (unsigned)(bytes / (1024U * 1024U)),
                 (unsigned)((bytes % (1024U * 1024U)) * 10U / (1024U * 1024U)));
    } else if (bytes >= 1024U) {
        snprintf(buf, len, "%u.%u KB", (unsigned)(bytes / 1024U),
                 (unsigned)((bytes % 1024U) * 10U / 1024U));
    } else {
        snprintf(buf, len, "%u B", (unsigned)bytes);
    }
}

static void web_format_uptime(char *buf, size_t len)
{
    uint64_t total = (uint64_t)(esp_timer_get_time() / 1000000LL);
    uint64_t days = total / 86400ULL;
    uint64_t hour = (total % 86400ULL) / 3600ULL;
    uint64_t min = (total % 3600ULL) / 60ULL;
    uint64_t sec = total % 60ULL;

    snprintf(buf, len, "%llu 天 %02llu:%02llu:%02llu",
             (unsigned long long)days, (unsigned long long)hour,
             (unsigned long long)min, (unsigned long long)sec);
}

static const char *web_reset_reason_text(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:   return "上电复位";
    case ESP_RST_EXT:       return "外部复位";
    case ESP_RST_SW:        return "软件复位";
    case ESP_RST_PANIC:     return "异常复位";
    case ESP_RST_INT_WDT:   return "中断看门狗";
    case ESP_RST_TASK_WDT:  return "任务看门狗";
    case ESP_RST_WDT:       return "看门狗";
    case ESP_RST_DEEPSLEEP: return "深睡眠唤醒";
    case ESP_RST_BROWNOUT:  return "电压跌落";
    case ESP_RST_SDIO:      return "SDIO 复位";
    default:                return "未知";
    }
}

/* ========================= 保存后重绘墨水屏 ========================= */

static volatile bool s_gui_refresh_busy = false;
/* 调试页的 EPD 操作与“保存后刷屏”共用屏幕，二者互斥 */
static volatile bool s_epd_debug_busy = false;

/*
 * 刷屏任务：arg 传入要显示的界面编号（GUI_LAYOUT_xxx），
 * 这样保存课表/清单后都能直接跳到对应页面，改动能立刻看到。
 */
static void web_gui_refresh_task(void *arg)
{
    uint8_t layout = (uint8_t)(uintptr_t)arg;

    /* 先让 HTTP 响应发回浏览器，再刷屏（刷一帧比较慢） */
    vTaskDelay(pdMS_TO_TICKS(300));
    ESP_LOGI(TAG, "按网页设置重绘墨水屏（第 %d 页）", (int)layout);

    if (layout < GUI_LAYOUT_COUNT) {
        layout_no = layout;
    }
    GuiUpdate();

    s_gui_refresh_busy = false;
    vTaskDelete(NULL);
}

static void web_request_gui_refresh(uint8_t layout)
{
    if (s_gui_refresh_busy || s_epd_debug_busy) {
        return;
    }
    s_gui_refresh_busy = true;

    if (xTaskCreate(web_gui_refresh_task, "web_gui", WEB_GUI_TASK_STACK,
                    (void *)(uintptr_t)layout, 3, NULL) != pdPASS) {
        s_gui_refresh_busy = false;
        ESP_LOGW(TAG, "创建刷屏任务失败");
    }
}

/* ========================= 关于设备 ========================= */

static esp_err_t web_about_get(httpd_req_t *req)
{
    cJSON *root;
    esp_chip_info_t chip;
    const esp_app_desc_t *app = esp_app_get_description();
    esp_netif_t *netif;
    esp_netif_ip_info_t ip_info;
    wifi_ap_record_t ap;
    struct tm tm_now;
    uint32_t flash_size = 0;
    uint8_t mac[6] = { 0 };
    char model[16] = CONFIG_IDF_TARGET;
    char mac_str[18] = "--";
    char flash_str[16] = "--";
    char ssid[33] = "--";
    char ip[16] = "--";
    char uptime[32] = "--";
    char heap_free[16] = "--";
    char heap_min[16] = "--";
    char time_str[32] = "--";
    char build_str[32] = "--";
    int rssi = 0;

    root = cJSON_CreateObject();
    if (root == NULL) {
        return httpd_resp_send_500(req);
    }

    esp_chip_info(&chip);

    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        snprintf(mac_str, sizeof(mac_str), MACSTR, MAC2STR(mac));
    }

    if (esp_flash_get_size(NULL, &flash_size) == ESP_OK) {
        web_format_bytes(flash_str, sizeof(flash_str), flash_size);
    }

    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        memcpy(ssid, ap.ssid, sizeof(ap.ssid));
        ssid[sizeof(ssid) - 1] = '\0';
        rssi = ap.rssi;
    }

    netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif != NULL && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK) {
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ip_info.ip));
    }

    web_format_uptime(uptime, sizeof(uptime));
    web_format_bytes(heap_free, sizeof(heap_free), (uint32_t)esp_get_free_heap_size());
    web_format_bytes(heap_min, sizeof(heap_min), (uint32_t)esp_get_minimum_free_heap_size());

    if (app != NULL) {
        snprintf(build_str, sizeof(build_str), "%s %s", app->date, app->time);
    }

    if (rtc_get_time(&tm_now) == ESP_OK) {
        strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", &tm_now);
    }

    cJSON_AddStringToObject(root, "chip_model", model);
    cJSON_AddNumberToObject(root, "chip_cores", chip.cores);
    cJSON_AddNumberToObject(root, "chip_revision", chip.revision);
    cJSON_AddStringToObject(root, "mac", mac_str);
    cJSON_AddStringToObject(root, "flash_size", flash_str);
    cJSON_AddStringToObject(root, "firmware", (app != NULL) ? app->version : "--");
    cJSON_AddStringToObject(root, "project", (app != NULL) ? app->project_name : "--");
    cJSON_AddStringToObject(root, "idf_version", (app != NULL) ? app->idf_ver : "--");
    cJSON_AddStringToObject(root, "build_time", build_str);
    cJSON_AddStringToObject(root, "uptime", uptime);
    cJSON_AddStringToObject(root, "reset_reason", web_reset_reason_text(esp_reset_reason()));
    cJSON_AddStringToObject(root, "heap_free", heap_free);
    cJSON_AddStringToObject(root, "heap_min", heap_min);
    cJSON_AddStringToObject(root, "ssid", ssid);
    cJSON_AddNumberToObject(root, "rssi", rssi);
    cJSON_AddStringToObject(root, "ip", ip);
    cJSON_AddStringToObject(root, "time", time_str);

    return web_send_json(req, root);
}

/* ========================= 课表学期设置 ========================= */

/*
 * 读取 POST 的 JSON 请求体（自动处理分包与超时）。
 * 成功时 *body 指向 malloc 出来的、以 '\0' 结尾的缓冲区，调用者负责 free()；
 * 失败时 *status 返回建议的 HTTP 状态码，err 返回中文说明。
 */
static esp_err_t web_read_json_body(httpd_req_t *req, size_t max_len, char **body,
                                    const char **status, char *err, size_t err_size)
{
    size_t received = 0;
    int retry = 0;
    char *buf;

    *body = NULL;
    *status = "400 Bad Request";

    if (req->content_len == 0 || req->content_len >= max_len) {
        snprintf(err, err_size, "请求内容长度非法");
        return ESP_ERR_INVALID_SIZE;
    }

    buf = malloc(req->content_len + 1);
    if (buf == NULL) {
        *status = "500 Internal Server Error";
        snprintf(err, err_size, "内存不足");
        return ESP_ERR_NO_MEM;
    }

    while (received < req->content_len) {
        int got = httpd_req_recv(req, buf + received, req->content_len - received);

        if (got == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++retry > 3) {
                free(buf);
                *status = "408 Request Timeout";
                snprintf(err, err_size, "读取请求内容超时");
                return ESP_ERR_TIMEOUT;
            }
            continue;
        }
        if (got <= 0) {
            free(buf);
            snprintf(err, err_size, "读取请求内容失败");
            return ESP_ERR_INVALID_RESPONSE;
        }
        received += (size_t)got;
        retry = 0;
    }

    buf[received] = '\0';
    *body = buf;
    return ESP_OK;
}

/* ========================= 调试页 API ========================= */

/* 最近一次字库自检结果：-1 未执行，0 失败，1 通过 */
static int s_font_selftest = -1;

static int web_debug_get_int(cJSON *root, const char *key, int fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);

    return (cJSON_IsNumber(item)) ? item->valueint : fallback;
}

static const char *web_debug_get_str(cJSON *root, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);

    return (cJSON_IsString(item) && item->valuestring != NULL) ? item->valuestring : "";
}

static esp_err_t web_debug_reply(httpd_req_t *req, cJSON *root, bool ok,
                                 const char *message, const char *status)
{
    cJSON_Delete(root);
    return web_send_result(req, ok, message, status);
}

/* EPD / 字库 / WT588F 共用 GPIO25/26 总线，屏幕刷新期间不允许并发访问 */
static bool web_debug_bus_busy(void)
{
    return s_epd_debug_busy || s_gui_refresh_busy;
}

static bool web_debug_shared_pin(int pin)
{
    switch (pin) {
    case 13:    /* EPD RST */
    case 14:    /* EPD DC */
    case 21:    /* WT588F CS */
    case 23:    /* 字库 CS */
    case 25:    /* EPD SDA / 字库 SI / WT588F DATA2 */
    case 26:    /* EPD SCL / 字库 SCLK / WT588F CLK */
    case 27:    /* EPD CS */
    case 32:    /* WT588F BUSY */
    case 33:    /* EPD BUSY */
    case 34:    /* 按键 */
    case 35:    /* 字库 SO */
    case 36:    /* 按键 */
    case 39:    /* 按键 */
        return true;
    default:
        return false;
    }
}

static void web_debug_bytes_to_hex(const uint8_t *buf, size_t len, char *out, size_t out_size)
{
    size_t i;
    size_t pos = 0;

    if (out_size == 0) {
        return;
    }

    for (i = 0; i < len && (pos + 3) <= out_size; i++) {
        int written = snprintf(out + pos, out_size - pos, "%02X", (unsigned)buf[i]);

        if (written <= 0) {
            break;
        }
        pos += (size_t)written;
    }
    out[pos] = '\0';
}

static bool web_debug_parse_hex(const char *text, unsigned long *value)
{
    char *end = NULL;
    unsigned long parsed;

    if (text == NULL || text[0] == '\0') {
        return false;
    }

    parsed = strtoul(text, &end, 16);
    if (end == text || *end != '\0') {
        return false;
    }

    *value = parsed;
    return true;
}

/* GET /api/debug：页面顶部状态栏 */
static esp_err_t web_debug_status_get(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *epd;
    cJSON *font;
    cJSON *voice;
    cJSON *esp;
    cJSON *gpio;
    esp_chip_info_t chip;
    char uptime[32];
    char heap_free[16];
    char heap_min[16];
    static const int pins[] = { 12, 13, 14, 21, 23, 25, 26, 27, 32, 33, 34, 36, 39 };
    size_t i;

    if (root == NULL) {
        return httpd_resp_send_500(req);
    }

    esp_chip_info(&chip);
    web_format_uptime(uptime, sizeof(uptime));
    web_format_bytes(heap_free, sizeof(heap_free), (uint32_t)esp_get_free_heap_size());
    web_format_bytes(heap_min, sizeof(heap_min), (uint32_t)esp_get_minimum_free_heap_size());

    cJSON_AddBoolToObject(root, "ok", true);

    epd = cJSON_AddObjectToObject(root, "epd");
    if (epd != NULL) {
        cJSON_AddNumberToObject(epd, "width", EPD_WIDTH);
        cJSON_AddNumberToObject(epd, "height", EPD_HEIGHT);
        cJSON_AddNumberToObject(epd, "layout", layout_no);
        cJSON_AddBoolToObject(epd, "busy", web_debug_bus_busy());
        cJSON_AddNumberToObject(epd, "panel_busy", gpio_get_level(33));
    }

    font = cJSON_AddObjectToObject(root, "font");
    if (font != NULL) {
        cJSON_AddBoolToObject(font, "ready", bsp_gt30l32s4w_is_ready());
        cJSON_AddNumberToObject(font, "clock_hz", bsp_gt30l32s4w_get_clock_hz());
        cJSON_AddNumberToObject(font, "selftest", s_font_selftest);
    }

    voice = cJSON_AddObjectToObject(root, "voice");
    if (voice != NULL) {
        cJSON_AddBoolToObject(voice, "ready", WT588F_IsReady());
        cJSON_AddBoolToObject(voice, "busy", WT588F_IsBusy());
        cJSON_AddNumberToObject(voice, "volume", WT588F_GetVolume());
        cJSON_AddStringToObject(voice, "wire",
                                (bsp_wt588f_get_wire_mode() == BSP_WT588F_WIRE_ONE) ? "一线" : "两线");
        cJSON_AddStringToObject(voice, "addr_mode",
                                (WT588F_GetAddressMode() == WT588F_ADDR_SINGLE_BYTE) ? "单字节" : "双字节");
    }

    esp = cJSON_AddObjectToObject(root, "esp");
    if (esp != NULL) {
        cJSON_AddStringToObject(esp, "chip", CONFIG_IDF_TARGET);
        cJSON_AddNumberToObject(esp, "cores", chip.cores);
        cJSON_AddNumberToObject(esp, "revision", chip.revision);
        cJSON_AddStringToObject(esp, "heap_free", heap_free);
        cJSON_AddStringToObject(esp, "heap_min", heap_min);
        cJSON_AddStringToObject(esp, "uptime", uptime);
        cJSON_AddStringToObject(esp, "reset_reason", web_reset_reason_text(esp_reset_reason()));

        gpio = cJSON_AddArrayToObject(esp, "gpio");
        if (gpio != NULL) {
            for (i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
                cJSON *item = cJSON_CreateObject();

                if (item == NULL) {
                    break;
                }
                cJSON_AddNumberToObject(item, "pin", pins[i]);
                cJSON_AddNumberToObject(item, "level", gpio_get_level(pins[i]));
                cJSON_AddItemToArray(gpio, item);
            }
        }
    }

    return web_send_json(req, root);
}

/* ---------- EPD 调试任务：重刷新放到独立任务，避免卡住 HTTP 服务 ---------- */

enum {
    WEB_EPD_CLEAR = 0,
    WEB_EPD_UPDATE,
    WEB_EPD_TEST,
    WEB_EPD_REVERSE,
    WEB_EPD_PAGE,
    WEB_EPD_TEXT,
    WEB_EPD_POINT,
    WEB_EPD_LINE,
    WEB_EPD_RECT,
    WEB_EPD_CIRCLE,
};

typedef struct {
    uint8_t op;
    int16_t x;
    int16_t y;
    int16_t x2;
    int16_t y2;
    int16_t w;
    int16_t h;
    int16_t r;
    uint8_t size;
    uint8_t inverted;
    uint8_t filled;
    uint8_t level;
    char text[64];
} web_epd_debug_t;

static void web_epd_debug_task(void *arg)
{
    web_epd_debug_t *cmd = (web_epd_debug_t *)arg;

    /* 先把 HTTP 响应发回去，再操作屏幕 */
    vTaskDelay(pdMS_TO_TICKS(200));

    /* 与按键 / 电费后台 / 网页刷新共用同一块显存，必须串行 */
    Gui_Lock();

    switch (cmd->op) {
    case WEB_EPD_CLEAR:
        EPD_Clear();
        EPD_Update();
        break;
    case WEB_EPD_UPDATE:
        EPD_Update();
        break;
    case WEB_EPD_TEST:
        EPD_TestPattern();
        break;
    case WEB_EPD_REVERSE:
        EPD_Reverse();
        EPD_Update();
        break;
    case WEB_EPD_PAGE:
        layout_no = (uint8_t)((cmd->x >= 0 && cmd->x < GUI_LAYOUT_COUNT) ? cmd->x : 0);
        GuiUpdate();
        break;
    case WEB_EPD_TEXT:
    {
        gt30l32s4w_font_t ascii_font = (cmd->size == EPD_32X64) ?
                                       GT30L32S4W_FONT_ASCII_16X32 : GT30L32S4W_FONT_ASCII_8X16;
        gt30l32s4w_font_t gb_font = (cmd->size == EPD_32X64) ?
                                    GT30L32S4W_FONT_GB2312_32X32 : GT30L32S4W_FONT_GB2312_16X16;
        esp_err_t err = GT30L32S4W_ShowString(cmd->x, cmd->y, cmd->text,
                                              ascii_font, gb_font, cmd->inverted);
        bool ascii_only = true;
        const char *p;

        for (p = cmd->text; *p != '\0'; p++) {
            if ((uint8_t)*p < 0x20 || (uint8_t)*p > 0x7E) {
                ascii_only = false;
                break;
            }
        }

        /* 字库离线时退回内置 8x16 ASCII，至少能确认 EPD 本身正常 */
        if (err != ESP_OK && ascii_only) {
            EPD_ShowString(cmd->x, cmd->y, cmd->text, EPD_8X16, cmd->inverted);
        }
        EPD_Update();
        break;
    }
    case WEB_EPD_POINT:
        if (cmd->level) {
            EPD_DrawPoint(cmd->x, cmd->y);
        } else {
            EPD_ClearPoint(cmd->x, cmd->y);
        }
        EPD_Update();
        break;
    case WEB_EPD_LINE:
        EPD_DrawLine(cmd->x, cmd->y, cmd->x2, cmd->y2);
        EPD_Update();
        break;
    case WEB_EPD_RECT:
        EPD_DrawRectangle(cmd->x, cmd->y, (uint16_t)cmd->w, (uint16_t)cmd->h, cmd->filled);
        EPD_Update();
        break;
    case WEB_EPD_CIRCLE:
        EPD_DrawCircle(cmd->x, cmd->y, (uint16_t)cmd->r, cmd->filled);
        EPD_Update();
        break;
    default:
        break;
    }

    Gui_Unlock();

    ESP_LOGI(TAG, "调试 EPD 操作完成：op=%d", (int)cmd->op);
    s_epd_debug_busy = false;
    free(cmd);
    vTaskDelete(NULL);
}

static web_epd_debug_t *web_debug_epd_alloc(cJSON *root, uint8_t op)
{
    web_epd_debug_t *cmd = calloc(1, sizeof(*cmd));

    if (cmd == NULL) {
        return NULL;
    }

    cmd->op = op;
    cmd->x = (int16_t)web_debug_get_int(root, "x", 0);
    cmd->y = (int16_t)web_debug_get_int(root, "y", 0);
    cmd->x2 = (int16_t)web_debug_get_int(root, "x2", 0);
    cmd->y2 = (int16_t)web_debug_get_int(root, "y2", 0);
    cmd->w = (int16_t)web_debug_get_int(root, "w", 0);
    cmd->h = (int16_t)web_debug_get_int(root, "h", 0);
    cmd->r = (int16_t)web_debug_get_int(root, "r", 0);
    cmd->size = (uint8_t)web_debug_get_int(root, "size", EPD_8X16);
    cmd->inverted = (uint8_t)web_debug_get_int(root, "inverted", 0);
    cmd->filled = (uint8_t)web_debug_get_int(root, "filled", 0);
    cmd->level = (uint8_t)web_debug_get_int(root, "level", 1);

    if (op == WEB_EPD_PAGE) {
        cmd->x = (int16_t)web_debug_get_int(root, "page", 0);
    }
    if (cmd->size != EPD_8X16 && cmd->size != EPD_32X64) {
        cmd->size = EPD_8X16;
    }
    /* 限制坐标和尺寸，避免负数转成 uint16_t 后产生超大循环 */
    if (cmd->x < 0) {
        cmd->x = 0;
    } else if (cmd->x >= EPD_WIDTH) {
        cmd->x = EPD_WIDTH - 1;
    }
    if (cmd->y < 0) {
        cmd->y = 0;
    } else if (cmd->y >= EPD_HEIGHT) {
        cmd->y = EPD_HEIGHT - 1;
    }
    if (cmd->x2 < 0) {
        cmd->x2 = 0;
    } else if (cmd->x2 >= EPD_WIDTH) {
        cmd->x2 = EPD_WIDTH - 1;
    }
    if (cmd->y2 < 0) {
        cmd->y2 = 0;
    } else if (cmd->y2 >= EPD_HEIGHT) {
        cmd->y2 = EPD_HEIGHT - 1;
    }
    if (cmd->w < 0) {
        cmd->w = 0;
    } else if (cmd->w > EPD_WIDTH) {
        cmd->w = EPD_WIDTH;
    }
    if (cmd->h < 0) {
        cmd->h = 0;
    } else if (cmd->h > EPD_HEIGHT) {
        cmd->h = EPD_HEIGHT;
    }
    if (cmd->r < 0) {
        cmd->r = 0;
    } else if (cmd->r > EPD_HEIGHT) {
        cmd->r = EPD_HEIGHT;
    }
    if (op == WEB_EPD_TEXT) {
        const char *text = web_debug_get_str(root, "text");

        if (text[0] == '\0') {
            text = "EPD TEST";
        }
        Gb2312_FromUtf8(text, cmd->text, sizeof(cmd->text));
    }

    return cmd;
}

static esp_err_t web_debug_epd_schedule(httpd_req_t *req, cJSON *root, web_epd_debug_t *cmd)
{
    if (cmd == NULL) {
        return web_debug_reply(req, root, false, "内存不足", "500 Internal Server Error");
    }
    if (web_debug_bus_busy()) {
        free(cmd);
        return web_debug_reply(req, root, false, "墨水屏正在刷新，请稍后再试", "409 Conflict");
    }

    s_epd_debug_busy = true;
    if (xTaskCreate(web_epd_debug_task, "web_epd", WEB_GUI_TASK_STACK, cmd, 3, NULL) != pdPASS) {
        s_epd_debug_busy = false;
        free(cmd);
        return web_debug_reply(req, root, false, "创建刷屏任务失败", "500 Internal Server Error");
    }

    return web_debug_reply(req, root, true, "已开始操作墨水屏，请等待刷新完成", "200 OK");
}

/* ---------- 字库调试 ---------- */

static esp_err_t web_debug_font_cmd(httpd_req_t *req, cJSON *root, const char *cmd)
{
    esp_err_t err;

    if (web_debug_bus_busy()) {
        return web_debug_reply(req, root, false, "墨水屏正在刷新，字库总线忙", "409 Conflict");
    }

    if (strcmp(cmd, "font_selftest") == 0) {
        err = GT30L32S4W_SelfTest();
        s_font_selftest = (err == ESP_OK) ? 1 : 0;
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "500 Internal Server Error");
        }
        return web_debug_reply(req, root, true, "字库自检通过", "200 OK");
    }

    if (strcmp(cmd, "font_probe") == 0) {
        err = bsp_gt30l32s4w_bus_probe();
        if (err == ESP_OK) {
            return web_debug_reply(req, root, true, "总线探测命中，详见串口 PROBE HIT", "200 OK");
        }
        return web_debug_reply(req, root, false, esp_err_to_name(err), "500 Internal Server Error");
    }

    if (strcmp(cmd, "font_toggle") == 0) {
        int ms = web_debug_get_int(root, "ms", 1000);

        if (ms < 100) {
            ms = 100;
        } else if (ms > 10000) {
            ms = 10000;
        }
        err = bsp_gt30l32s4w_pin_toggle_test((uint32_t)ms);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "500 Internal Server Error");
        }
        return web_debug_reply(req, root, true, "引脚翻转完成", "200 OK");
    }

    if (strcmp(cmd, "font_raw") == 0) {
        unsigned long addr = 0;
        unsigned long req_len = 0;
        uint8_t buf[128];
        char hex[sizeof(buf) * 2 + 1];
        int len = web_debug_get_int(root, "len", 16);

        if (!web_debug_parse_hex(web_debug_get_str(root, "addr"), &addr) || addr > 0xFFFFFFUL) {
            return web_debug_reply(req, root, false, "地址应为 24 位 HEX", "400 Bad Request");
        }
        if (len < 1) {
            len = 1;
        } else if (len > (int)sizeof(buf)) {
            len = (int)sizeof(buf);
        }
        req_len = (unsigned long)len;

        err = GT30L32S4W_ReadRaw((uint32_t)addr, buf, (size_t)req_len);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "500 Internal Server Error");
        }

        web_debug_bytes_to_hex(buf, (size_t)req_len, hex, sizeof(hex));
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "message", "原始数据读取成功");
        cJSON_AddNumberToObject(root, "len", (double)req_len);
        cJSON_AddStringToObject(root, "hex", hex);
        return web_send_json(req, root);
    }

    if (strcmp(cmd, "font_read") == 0) {
        uint8_t buf[GT30L32S4W_GLYPH_MAX_BYTES];
        char hex[sizeof(buf) * 2 + 1];
        gt30l32s4w_font_info_t info;
        int font = web_debug_get_int(root, "font", GT30L32S4W_FONT_GB2312_16X16);
        const char *gb_text = web_debug_get_str(root, "gb");
        size_t len;
        uint16_t advance = 0;

        if (font < 0 || font >= GT30L32S4W_FONT_MAX) {
            return web_debug_reply(req, root, false, "字库编号超出范围", "400 Bad Request");
        }

        /* 选错类别时自动换到同类默认字库，避免必须来回切换下拉框 */
        if (gb_text[0] != '\0' && font < GT30L32S4W_FONT_GB2312_12X12) {
            font = GT30L32S4W_FONT_GB2312_16X16;
        } else if (gb_text[0] == '\0' && font > GT30L32S4W_FONT_ASCII_32_TIMES) {
            font = GT30L32S4W_FONT_ASCII_8X16;
        }

        err = GT30L32S4W_GetFontInfo((gt30l32s4w_font_t)font, &info);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
        }

        if (gb_text[0] != '\0') {
            unsigned long gb_code = 0;

            if (!web_debug_parse_hex(gb_text, &gb_code) || gb_code > 0xFFFFUL) {
                return web_debug_reply(req, root, false, "GB2312 编码应为 4 位 HEX", "400 Bad Request");
            }
            if (font < GT30L32S4W_FONT_GB2312_12X12) {
                return web_debug_reply(req, root, false, "当前字库不是汉字字库", "400 Bad Request");
            }
            err = GT30L32S4W_ReadGb2312((gt30l32s4w_font_t)font, (uint16_t)gb_code,
                                        buf, sizeof(buf));
            if (err != ESP_OK) {
                return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
            }
        } else {
            const char *text = web_debug_get_str(root, "char");
            char ch = (text[0] != '\0') ? text[0] : 'A';

            if (font > GT30L32S4W_FONT_ASCII_32_TIMES) {
                return web_debug_reply(req, root, false, "当前字库不是 ASCII 字库", "400 Bad Request");
            }
            err = GT30L32S4W_ReadAscii((gt30l32s4w_font_t)font, ch, buf, sizeof(buf), &advance);
            if (err != ESP_OK) {
                return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
            }
        }

        len = info.record_size;
        if (len > sizeof(buf)) {
            len = sizeof(buf);
        }
        web_debug_bytes_to_hex(buf, len, hex, sizeof(hex));
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "message", "字模读取成功");
        cJSON_AddNumberToObject(root, "len", (double)len);
        cJSON_AddStringToObject(root, "hex", hex);
        if (gb_text[0] == '\0') {
            cJSON_AddNumberToObject(root, "advance", advance);
        }
        return web_send_json(req, root);
    }

    return web_debug_reply(req, root, false, "未知字库命令", "400 Bad Request");
}

/* ---------- ESP32 / GPIO 调试 ---------- */

static bool web_debug_pin_input_ok(int pin)
{
    return (pin >= 0 && pin < GPIO_PIN_COUNT) && GPIO_IS_VALID_GPIO(pin) &&
           !(pin >= 6 && pin <= 11);
}

static bool web_debug_pin_output_ok(int pin)
{
    return (pin >= 0 && pin < GPIO_PIN_COUNT) && GPIO_IS_VALID_OUTPUT_GPIO(pin) &&
           !(pin >= 6 && pin <= 11);
}

static void web_debug_restart_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

static esp_err_t web_debug_gpio_cmd(httpd_req_t *req, cJSON *root, const char *cmd)
{
    int pin;
    int level;
    esp_err_t err;

    if (strcmp(cmd, "esp_restart") == 0) {
        if (xTaskCreate(web_debug_restart_task, "web_rst", 2048, NULL, 5, NULL) != pdPASS) {
            return web_debug_reply(req, root, false, "创建重启任务失败", "500 Internal Server Error");
        }
        return web_debug_reply(req, root, true, "设备将在 1 秒后重启", "200 OK");
    }

    pin = web_debug_get_int(root, "pin", -1);

    if (strcmp(cmd, "gpio_get") == 0) {
        if (!web_debug_pin_input_ok(pin)) {
            return web_debug_reply(req, root, false, "GPIO 编号非法（6~11 为 Flash）", "400 Bad Request");
        }
        level = gpio_get_level(pin);
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "message", "GPIO 读取成功");
        cJSON_AddNumberToObject(root, "pin", pin);
        cJSON_AddNumberToObject(root, "level", level);
        return web_send_json(req, root);
    }

    if (strcmp(cmd, "gpio_output") == 0) {
        gpio_config_t io = { 0 };

        if (!web_debug_pin_output_ok(pin)) {
            return web_debug_reply(req, root, false, "GPIO 不能作为输出（34~39 仅输入）",
                                   "400 Bad Request");
        }
        if (web_debug_bus_busy() && web_debug_shared_pin(pin)) {
            return web_debug_reply(req, root, false, "屏幕刷新期间不能改共用总线 GPIO", "409 Conflict");
        }

        level = web_debug_get_int(root, "level", 0) ? 1 : 0;
        io.pin_bit_mask = (1ULL << pin);
        io.mode = GPIO_MODE_OUTPUT;
        io.pull_up_en = GPIO_PULLUP_DISABLE;
        io.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io.intr_type = GPIO_INTR_DISABLE;
        err = gpio_config(&io);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "500 Internal Server Error");
        }
        gpio_set_level(pin, level);

        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "message", "GPIO 已设为输出");
        cJSON_AddNumberToObject(root, "pin", pin);
        cJSON_AddNumberToObject(root, "level", level);
        return web_send_json(req, root);
    }

    if (strcmp(cmd, "gpio_input") == 0) {
        gpio_config_t io = { 0 };
        const char *pull = web_debug_get_str(root, "pull");

        if (!web_debug_pin_input_ok(pin)) {
            return web_debug_reply(req, root, false, "GPIO 编号非法（6~11 为 Flash）", "400 Bad Request");
        }
        if (web_debug_bus_busy() && web_debug_shared_pin(pin)) {
            return web_debug_reply(req, root, false, "屏幕刷新期间不能改共用总线 GPIO", "409 Conflict");
        }

        io.pin_bit_mask = (1ULL << pin);
        io.mode = GPIO_MODE_INPUT;
        io.pull_up_en = (strcmp(pull, "up") == 0) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
        io.pull_down_en = (strcmp(pull, "down") == 0) ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE;
        io.intr_type = GPIO_INTR_DISABLE;
        err = gpio_config(&io);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "500 Internal Server Error");
        }
        level = gpio_get_level(pin);

        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "message", "GPIO 已设为输入");
        cJSON_AddNumberToObject(root, "pin", pin);
        cJSON_AddNumberToObject(root, "level", level);
        return web_send_json(req, root);
    }

    return web_debug_reply(req, root, false, "未知 GPIO 命令", "400 Bad Request");
}

/* ---------- WT588F 语音调试 ---------- */

static esp_err_t web_debug_voice_cmd(httpd_req_t *req, cJSON *root, const char *cmd)
{
    esp_err_t err;
    int value;

    if (web_debug_bus_busy()) {
        return web_debug_reply(req, root, false, "墨水屏正在刷新，语音总线忙", "409 Conflict");
    }

    if (strcmp(cmd, "voice_play") == 0) {
        value = web_debug_get_int(root, "addr", 1);
        if (value < 0 || value > WT588F_ADDR_MAX_DOUBLE_BYTE) {
            return web_debug_reply(req, root, false, "语音地址应为 0~999", "400 Bad Request");
        }
        err = WT588F_Play((uint16_t)value);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
        }
        return web_debug_reply(req, root, true, "语音播放指令已发送", "200 OK");
    }

    if (strcmp(cmd, "voice_stop") == 0) {
        err = WT588F_Stop();
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
        }
        return web_debug_reply(req, root, true, "已发送停止指令", "200 OK");
    }

    if (strcmp(cmd, "voice_loop") == 0) {
        err = WT588F_Loop();
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
        }
        return web_debug_reply(req, root, true, "已发送循环播放指令", "200 OK");
    }

    if (strcmp(cmd, "voice_loop_stop") == 0) {
        err = WT588F_StopChainLoop();
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
        }
        return web_debug_reply(req, root, true, "已取消连码循环", "200 OK");
    }

    if (strcmp(cmd, "voice_volume") == 0) {
        value = web_debug_get_int(root, "volume", 12);
        if (value < 0 || value > WT588F_VOLUME_MAX) {
            return web_debug_reply(req, root, false, "音量应为 0~15", "400 Bad Request");
        }
        err = WT588F_SetVolume((uint8_t)value);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
        }
        return web_debug_reply(req, root, true, "音量设置指令已发送", "200 OK");
    }

    if (strcmp(cmd, "voice_wait") == 0) {
        value = web_debug_get_int(root, "timeout", 3000);
        if (value < 0) {
            value = 0;
        } else if (value > 10000) {
            value = 10000;
        }
        err = WT588F_WaitIdle((uint32_t)value);
        if (err == ESP_OK) {
            return web_debug_reply(req, root, true, "语音已播放完毕", "200 OK");
        }
        return web_debug_reply(req, root, false, esp_err_to_name(err), "408 Request Timeout");
    }

    return web_debug_reply(req, root, false, "未知语音播放命令", "400 Bad Request");
}

/* ---------- WT588F 语音信息 / 模式 / 原始指令 ---------- */

static esp_err_t web_debug_voice_extra_cmd(httpd_req_t *req, cJSON *root, const char *cmd)
{
    esp_err_t err;
    int value;

    if (web_debug_bus_busy()) {
        return web_debug_reply(req, root, false, "墨水屏正在刷新，语音总线忙", "409 Conflict");
    }

    if (strcmp(cmd, "voice_info") == 0) {
        wt588f_selftest_t info;
        char main_text[WT588F_INFO_TEXT_MAX + 1];
        char project_text[WT588F_INFO_TEXT_MAX + 1];
        char version_text[WT588F_INFO_TEXT_MAX + 1];

        memset(&info, 0, sizeof(info));
        err = WT588F_SelfTest(&info);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "500 Internal Server Error");
        }
        WT588F_InfoToText(info.main_program, info.main_program_len, main_text, sizeof(main_text));
        WT588F_InfoToText(info.project_no, info.project_no_len, project_text, sizeof(project_text));
        WT588F_InfoToText(info.version_no, info.version_no_len, version_text, sizeof(version_text));

        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "message", "WT588F 信息回读成功");
        cJSON_AddStringToObject(root, "main", main_text);
        cJSON_AddStringToObject(root, "project", project_text);
        cJSON_AddStringToObject(root, "version", version_text);
        return web_send_json(req, root);
    }

    if (strcmp(cmd, "voice_mode") == 0) {
        const char *wire = web_debug_get_str(root, "wire");
        const char *addr_mode = web_debug_get_str(root, "addr_mode");
        bool changed = false;

        if (wire[0] != '\0') {
            if (strcmp(wire, "one") == 0) {
                err = WT588F_SetWireMode(WT588F_WIRE_ONE);
            } else if (strcmp(wire, "two") == 0) {
                err = WT588F_SetWireMode(WT588F_WIRE_TWO);
            } else {
                return web_debug_reply(req, root, false, "通信方式应为 one / two", "400 Bad Request");
            }
            if (err != ESP_OK) {
                return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
            }
            changed = true;
        }

        if (addr_mode[0] != '\0') {
            if (strcmp(addr_mode, "single") == 0) {
                err = WT588F_SetAddressMode(WT588F_ADDR_SINGLE_BYTE);
            } else if (strcmp(addr_mode, "double") == 0) {
                err = WT588F_SetAddressMode(WT588F_ADDR_DOUBLE_BYTE);
            } else {
                return web_debug_reply(req, root, false, "地址模式应为 single / double",
                                       "400 Bad Request");
            }
            if (err != ESP_OK) {
                return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
            }
            changed = true;
        }

        if (!changed) {
            return web_debug_reply(req, root, false, "没有提供要修改的模式", "400 Bad Request");
        }
        return web_debug_reply(req, root, true, "语音通信模式已应用", "200 OK");
    }

    if (strcmp(cmd, "voice_raw") == 0) {
        unsigned long code = 0;

        if (!web_debug_parse_hex(web_debug_get_str(root, "code"), &code) || code > 0xFFFFUL) {
            return web_debug_reply(req, root, false, "原始指令应为 16 位 HEX", "400 Bad Request");
        }
        err = WT588F_SendRaw((uint16_t)code);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "400 Bad Request");
        }
        return web_debug_reply(req, root, true, "原始指令已发送", "200 OK");
    }

    if (strcmp(cmd, "voice_bus_test") == 0) {
        value = web_debug_get_int(root, "ms", 1000);
        if (value < 100) {
            value = 100;
        } else if (value > 5000) {
            value = 5000;
        }
        err = bsp_wt588f_bus_test((uint32_t)value);
        if (err != ESP_OK) {
            return web_debug_reply(req, root, false, esp_err_to_name(err), "500 Internal Server Error");
        }
        return web_debug_reply(req, root, true, "语音门控波形测试完成", "200 OK");
    }

    return web_debug_reply(req, root, false, "未知语音命令", "400 Bad Request");
}

/* POST /api/debug：按 cmd 分发 */
static esp_err_t web_debug_post(httpd_req_t *req)
{
    char *body = NULL;
    char err_msg[96] = { 0 };
    const char *status = "400 Bad Request";
    cJSON *root;
    const char *cmd;
    esp_err_t ret;

    ret = web_read_json_body(req, WEB_DEBUG_BODY_MAX, &body, &status, err_msg, sizeof(err_msg));
    if (ret != ESP_OK) {
        return web_send_result(req, false, err_msg, status);
    }

    root = cJSON_Parse(body);
    free(body);
    if (root == NULL) {
        return web_send_result(req, false, "JSON 格式错误", "400 Bad Request");
    }

    cmd = web_debug_get_str(root, "cmd");
    if (cmd[0] == '\0') {
        return web_debug_reply(req, root, false, "缺少 cmd 字段", "400 Bad Request");
    }

    if (strcmp(cmd, "epd_clear") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_CLEAR));
    }
    if (strcmp(cmd, "epd_update") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_UPDATE));
    }
    if (strcmp(cmd, "epd_test") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_TEST));
    }
    if (strcmp(cmd, "epd_reverse") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_REVERSE));
    }
    if (strcmp(cmd, "epd_page") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_PAGE));
    }
    if (strcmp(cmd, "epd_text") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_TEXT));
    }
    if (strcmp(cmd, "epd_point") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_POINT));
    }
    if (strcmp(cmd, "epd_line") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_LINE));
    }
    if (strcmp(cmd, "epd_rect") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_RECT));
    }
    if (strcmp(cmd, "epd_circle") == 0) {
        return web_debug_epd_schedule(req, root, web_debug_epd_alloc(root, WEB_EPD_CIRCLE));
    }

    if (strncmp(cmd, "font_", 5) == 0) {
        return web_debug_font_cmd(req, root, cmd);
    }

    if (strcmp(cmd, "gpio_get") == 0 || strcmp(cmd, "gpio_output") == 0 ||
        strcmp(cmd, "gpio_input") == 0 || strcmp(cmd, "esp_restart") == 0) {
        return web_debug_gpio_cmd(req, root, cmd);
    }

    if (strcmp(cmd, "voice_play") == 0 || strcmp(cmd, "voice_stop") == 0 ||
        strcmp(cmd, "voice_loop") == 0 || strcmp(cmd, "voice_loop_stop") == 0 ||
        strcmp(cmd, "voice_volume") == 0 || strcmp(cmd, "voice_wait") == 0) {
        return web_debug_voice_cmd(req, root, cmd);
    }

    if (strcmp(cmd, "voice_info") == 0 || strcmp(cmd, "voice_mode") == 0 ||
        strcmp(cmd, "voice_raw") == 0 || strcmp(cmd, "voice_bus_test") == 0) {
        return web_debug_voice_extra_cmd(req, root, cmd);
    }

    return web_debug_reply(req, root, false, "未知调试命令", "400 Bad Request");
}

static esp_err_t web_course_get(httpd_req_t *req)
{
    esp_err_t load_ret = Course_Load();
    char *json;
    esp_err_t ret;

    if (load_ret != ESP_OK && load_ret != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "读取课表设置 NVS 失败：%s，使用内存中的数据", esp_err_to_name(load_ret));
    }

    json = Course_ToJson();
    if (json == NULL) {
        return httpd_resp_send_500(req);
    }

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    ret = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    cJSON_free(json);

    return ret;
}

static esp_err_t web_course_post(httpd_req_t *req)
{
    char *body = NULL;
    char err_msg[96] = { 0 };
    const char *status = "400 Bad Request";
    esp_err_t ret;

    ret = web_read_json_body(req, WEB_COURSE_BODY_MAX, &body, &status, err_msg, sizeof(err_msg));
    if (ret != ESP_OK) {
        return web_send_result(req, false, err_msg, status);
    }

    ret = Course_ApplyJson(body, err_msg, sizeof(err_msg));
    free(body);

    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "更新课表失败：%s（%s）", err_msg, esp_err_to_name(ret));
        return web_send_result(req, false, (err_msg[0] != '\0') ? err_msg : "保存失败",
                               "400 Bad Request");
    }

    ESP_LOGI(TAG, "网页已更新课表设置：%s", err_msg);
    web_request_gui_refresh(GUI_LAYOUT_TIMETABLE);

    return web_send_result(req, true, "学期设置已保存，墨水屏正在刷新", "200 OK");
}

/* ========================= 完整课程表导入 ========================= */

static esp_err_t web_timetable_get(httpd_req_t *req)
{
    esp_err_t load_ret = Timetable_Load();
    char *json;
    esp_err_t ret;

    if (load_ret != ESP_OK && load_ret != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "读取课程表 NVS 失败：%s，使用内存中的数据", esp_err_to_name(load_ret));
    }

    json = Timetable_ToJson();
    if (json == NULL) {
        return httpd_resp_send_500(req);
    }

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    ret = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    cJSON_free(json);

    return ret;
}

static esp_err_t web_timetable_post(httpd_req_t *req)
{
    char *body = NULL;
    char err_msg[160] = { 0 };
    const char *status = "400 Bad Request";
    esp_err_t ret;

    ret = web_read_json_body(req, WEB_TIMETABLE_BODY_MAX, &body, &status, err_msg, sizeof(err_msg));
    if (ret != ESP_OK) {
        return web_send_result(req, false, err_msg, status);
    }

    ret = Timetable_ApplyJson(body, err_msg, sizeof(err_msg));
    free(body);

    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "导入课程表失败：%s（%s）", err_msg, esp_err_to_name(ret));
        return web_send_result(req, false, (err_msg[0] != '\0') ? err_msg : "导入失败",
                               "400 Bad Request");
    }

    ESP_LOGI(TAG, "网页已导入课程表：%s", err_msg);
    web_request_gui_refresh(GUI_LAYOUT_TIMETABLE);
    return web_send_result(req, true, err_msg, "200 OK");
}

static esp_err_t web_timetable_delete(httpd_req_t *req)
{
    esp_err_t ret = Timetable_Clear();

    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "清空课程表失败：%s", esp_err_to_name(ret));
        return web_send_result(req, false, "清空课程表失败（写入 NVS 出错）",
                               "500 Internal Server Error");
    }

    ESP_LOGI(TAG, "网页已清空课程表");
    web_request_gui_refresh(GUI_LAYOUT_TIMETABLE);
    return web_send_result(req, true, "课程表已清空，墨水屏正在刷新", "200 OK");
}

/* ========================= 清单（待办事项） ========================= */

static esp_err_t web_checklist_get(httpd_req_t *req)
{
    char *json = Checklist_ToJson();
    esp_err_t ret;

    if (json == NULL) {
        return httpd_resp_send_500(req);
    }

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    ret = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    cJSON_free(json);

    return ret;
}

static esp_err_t web_checklist_post(httpd_req_t *req)
{
    char *body = NULL;
    char err_msg[96] = { 0 };
    const char *status = "400 Bad Request";
    esp_err_t ret;

    ret = web_read_json_body(req, WEB_CHECKLIST_BODY_MAX, &body, &status, err_msg, sizeof(err_msg));
    if (ret != ESP_OK) {
        return web_send_result(req, false, err_msg, status);
    }

    ret = Checklist_ApplyJson(body, err_msg, sizeof(err_msg));
    free(body);

    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "更新清单失败：%s（%s）", err_msg, esp_err_to_name(ret));
        return web_send_result(req, false, (err_msg[0] != '\0') ? err_msg : "保存失败",
                               "400 Bad Request");
    }

    ESP_LOGI(TAG, "网页已更新清单：%s", err_msg);
    web_request_gui_refresh(GUI_LAYOUT_CHECKLIST);

    return web_send_result(req, true, "清单已保存，墨水屏正在刷新", "200 OK");
}

/* ========================= 电费（能源易支付） ========================= */

static esp_err_t web_energy_get(httpd_req_t *req)
{
    char *json = Energy_ToJson();
    esp_err_t ret;

    if (json == NULL) {
        return httpd_resp_send_500(req);
    }

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    ret = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    cJSON_free(json);

    return ret;
}

/* POST /api/energy：{"action":"refresh"} 立刻查询，{"room":"00013178"} 改房间号 */
static esp_err_t web_energy_post(httpd_req_t *req)
{
    char *body = NULL;
    char err_msg[96] = { 0 };
    const char *status = "400 Bad Request";
    esp_err_t ret;

    ret = web_read_json_body(req, 512, &body, &status, err_msg, sizeof(err_msg));
    if (ret != ESP_OK) {
        return web_send_result(req, false, err_msg, status);
    }

    ret = Energy_ApplyJson(body, err_msg, sizeof(err_msg));
    free(body);

    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "更新电费设置失败：%s（%s）", err_msg, esp_err_to_name(ret));
        return web_send_result(req, false, (err_msg[0] != '\0') ? err_msg : "操作失败",
                               "400 Bad Request");
    }

    ESP_LOGI(TAG, "网页已触发/更新电费查询：%s", err_msg);
    web_request_gui_refresh(GUI_LAYOUT_ENERGY);
    return web_send_result(req, true, "已提交，墨水屏正在刷新电费页", "200 OK");
}

/* ========================= 页面与 favicon ========================= */

static esp_err_t web_index_get(httpd_req_t *req)
{
    const size_t count = sizeof(INDEX_HTML) / sizeof(INDEX_HTML[0]);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    for (size_t i = 0; i < count; i++) {
        esp_err_t ret = httpd_resp_sendstr_chunk(req, INDEX_HTML[i]);
        if (ret != ESP_OK) {
            return ret;
        }
        ret = httpd_resp_sendstr_chunk(req, "\n");
        if (ret != ESP_OK) {
            return ret;
        }
    }

    return httpd_resp_sendstr_chunk(req, NULL);
}

static esp_err_t web_favicon_get(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

/* ========================= 路由注册 ========================= */

esp_err_t http_web_register(httpd_handle_t server)
{
    static const httpd_uri_t routes[] = {
        { .uri = "/",              .method = HTTP_GET,  .handler = web_index_get,      .user_ctx = NULL },
        { .uri = "/api/about",     .method = HTTP_GET,  .handler = web_about_get,      .user_ctx = NULL },
        { .uri = "/api/course",    .method = HTTP_GET,  .handler = web_course_get,     .user_ctx = NULL },
        { .uri = "/api/course",    .method = HTTP_POST, .handler = web_course_post,    .user_ctx = NULL },
        { .uri = "/api/checklist", .method = HTTP_GET,  .handler = web_checklist_get,  .user_ctx = NULL },
        { .uri = "/api/checklist", .method = HTTP_POST, .handler = web_checklist_post, .user_ctx = NULL },
        { .uri = "/api/timetable", .method = HTTP_GET,  .handler = web_timetable_get,  .user_ctx = NULL },
        { .uri = "/api/timetable", .method = HTTP_POST, .handler = web_timetable_post, .user_ctx = NULL },
        { .uri = "/api/timetable", .method = HTTP_DELETE, .handler = web_timetable_delete, .user_ctx = NULL },
        { .uri = "/api/debug",     .method = HTTP_GET,  .handler = web_debug_status_get, .user_ctx = NULL },
        { .uri = "/api/debug",     .method = HTTP_POST, .handler = web_debug_post,     .user_ctx = NULL },
        { .uri = "/api/energy",    .method = HTTP_GET,  .handler = web_energy_get,     .user_ctx = NULL },
        { .uri = "/api/energy",    .method = HTTP_POST, .handler = web_energy_post,    .user_ctx = NULL },
        { .uri = "/favicon.ico",   .method = HTTP_GET,  .handler = web_favicon_get,    .user_ctx = NULL },
    };
    esp_err_t ret;

    if (server == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        ret = httpd_register_uri_handler(server, &routes[i]);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "注册 %s 失败：%s", routes[i].uri, esp_err_to_name(ret));
            return ret;
        }
    }

    ESP_LOGI(TAG, "网页路由注册完成：关于设备 / 课表学期设置 / 清单 / 完整课程表 / 电费 / 调试");
    return ESP_OK;
}
