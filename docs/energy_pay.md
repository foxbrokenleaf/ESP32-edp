# 电费页（表内剩余 + 余额曲线）

把 [`fetch_remain.py`](../../fetch_remain.py) 的取数逻辑搬进本墨水屏工程：
**纯 C 实现 SM3 + SM2**，用 lwIP socket 直接发 HTTP/1.1，后台每 15 分钟查一次
「表内剩余」，并新增第 5 个界面显示余额和最近 24 小时的余额曲线。

![电费页版面预览](energy_page_preview.png)

> 上图是 `tools/preview_energy_page.py` 生成的近似预览（用 Windows 字体按字库
> 字格宽度摆放），实际显示用的是 GT30L32S4W 字库芯片的点阵。

---

## 1. 用起来是什么样

- 按键 **SW1 / SW3** 翻页，第 5 页是「电费」：
  - 左侧：`表内剩余 99.31 元`（16x32 数字）
  - 右侧：表具状态、阀门状态、抄表时间、最近更新时刻
  - 下方：最近 24 小时余额折线（y 轴自动缩放，x 轴按真实时间），最新点画实心圆
  - 底部：今日已用电量 / 采样点数；查询失败时显示失败原因
- 后台任务每 **15 分钟** 查询一次，历史点写入 NVS，掉电不丢；
  如果当前正停在电费页，查完会自动重绘。
- 网页（`http://<设备IP>/`）新增 **电费** 标签页：看状态、看曲线、改房间号、立即查询。

## 2. 协议（与 Python 版完全一致）

```
token = SM2({"um":"phAPI","pw":"phAPI","tm":ts})         # C1C3C2，C1 不带 04
X-Signature = SM3(token + ts + secret)

GET .../getRoomMeterInfo?Room_ID=00013178                 # 拿房间信息 + meterId
GET .../getReserveHKAM?AmMeter_ID=1001.012269.1           # 拿表内剩余（同一个 token！）
```

三个必须知道的坑（本实现都已处理）：

1. KDF 对 `x2||y2` 的**原始字节**做 SM3，不是十六进制字符串；
2. 公钥喂给底层前要去掉 `04` 前缀；
3. 一个 token 只能在一个「房间上下文」里用完一轮，`getRoomMeterInfo` 必须先调。

另外：服务端不校验时间新鲜度，ESP32 没同步到时间时用固定时间戳兜底
（`time(NULL) < 1.6e9`）；但历史曲线的 x 轴需要真实时间，所以**建议保持 SNTP 可用**。

## 3. 新增 / 修改的文件

| 文件 | 说明 |
| --- | --- |
| `main/sm3.h` `main/sm3.c` | SM3 杂凑（GB/T 32905），约 200 行 |
| `main/sm2.h` `main/sm2.c` | SM2 公钥加密（GB/T 32918.4），Montgomery 域 + Jacobian 点乘 |
| `main/energy_parse.h` `main/energy_parse.c` | XML 标签取值、金额字符串 ⇄ 0.01 元（纯 C，可在 PC 上单测） |
| `main/energy_pay.h` `main/energy_pay.c` | 签名头、lwIP socket HTTP、XML 取值、历史环形缓冲 + NVS、后台任务、JSON 接口 |
| `main/GUI.c` `main/GUI.h` | 新增 `GUI_LAYOUT_ENERGY`（第 5 页）和 `EnergyGUI()`；`Gui_Init()` 互斥锁 |
| `main/main.c` | 启动时 `Gui_Init()` + `Energy_Init()` |
| `main/http.c` `main/http.h` | 网页新增「电费」页；`GET/POST /api/energy` |
| `main/CMakeLists.txt` | 加入新源文件；SM2/SM3/energy_parse/energy_pay 用 `-Os` 编译省 flash |
| `sdkconfig` / `sdkconfig.defaults` | app 分区改为 **1500K**（`singleapp_large`） |
| `tools/sm_crypto_test.c` | PC 端 SM3/SM2 自测程序（gcc） |
| `tools/test_energy_parse.c` | XML / 金额解析的 PC 端单测（gcc） |
| `tools/verify_energy_crypto.py` | 用 gmssl 交叉验证 SM3/SM2，并可实测学校接口 |
| `tools/preview_energy_page.py` | 生成上面的版面预览图 |

## 4. 编译 & 烧写

> ⚠️ **必须整片烧写**：分区表从 1MB 改成了 1500K（`partitions_singleapp_large.csv`），
> 只烧 app 会因为镜像超过旧分区而启动失败。`idf.py flash` 会自动写
> bootloader + 分区表 + app；NVS 偏移没变（nvs 仍在 0x9000），课程表/清单/电费历史都不会丢。

```bat
idf.bat build                  :: 或者用 ESP-IDF 的 export.bat + idf.py build
idf.bat -p COM3 flash monitor
```

串口正常时的关键日志：

```
I (xxxx) ENERGY: init ok: room=00013178 history=0
I (xxxx) ENERGY: 房间 624 表内剩余 99.31元 状态 电表--在线 分闸 抄表 2026-12-10 10:22:33
```

首次上电 WiFi 还没拿到 IP 时会先打 `WiFi 未连接`，30 秒后自动重试。

## 5. 房间号 / 网页接口

默认房间号 `00013178`（武汉校区 4 号楼 624），保存在 NVS 命名空间 `energy` 的
`room` 键里；网页保存后会立刻查一次并清空旧曲线（曲线属于房间）。

```bash
# 查看状态 + 历史
curl http://<设备IP>/api/energy

# 立刻查询一次
curl -X POST http://<设备IP>/api/energy -H 'Content-Type: application/json' \
     -d '{"action":"refresh"}'

# 改房间号（1~15 位数字）
curl -X POST http://<设备IP>/api/energy -H 'Content-Type: application/json' \
     -d '{"room":"00013178"}'
```

`GET /api/energy` 返回示例（节选）：

```json
{
  "room_id": "00013178", "room_name": "624",
  "remain": "99.31", "unit": "元",
  "state": "电表--在线", "valve": "分闸",
  "read_time": "2026-12-10 10:22:33",
  "remain_centi": 9931, "valid": true, "error": 0,
  "interval_sec": 900, "history_max": 96,
  "history": [{ "ts": 1765336800, "centi": 9931 }]
}
```

## 6. NVS 占用

| 命名空间 | 键 | 内容 |
| --- | --- | --- |
| `energy` | `room` | 房间号字符串 |
| `energy` | `hist` | 头 `EPH1` + 点数 + `{ts, centi}` 数组，最多 96 点（约 780 字节） |

每 15 分钟写一次 780 字节，nvs 分区（24KB）的磨损完全可以接受。

## 7. 怎么验证（不用开发板）

```powershell
# 1) SM3 向量 + XML/金额解析单测 + SM3/SM2 与 gmssl 对拍 + SM2 加解密
python tools\verify_energy_crypto.py

# 2) 再实测学校接口：用 C 生成的签名头直接请求，确认服务端返回 99.31
python tools\verify_energy_crypto.py --live
```

实测结果（2026-12-10）：`RESULT PASS`，`getReserveHKAM` 返回 `result=1`，
`remainPower=99.31`，即 C 版的 SM2/SM3、KDF、签名头与 Python 版完全等价。

## 8. 排错

| 现象 | 原因 / 处理 |
| --- | --- |
| 串口 `HTTP 状态异常: HTTP/1.1 403` | 签名头没过：检查 SM2 公钥/密钥是否被前端更新（改 `energy_pay.c` 顶部两个常量） |
| `更新失败 该房间表具编号错误` | token 被复用到了别的房间：确认一次查询里两个请求用同一个 token（代码已保证） |
| `WiFi 未连接` 反复出现 | WiFi 没连上，或 `wifi.c` 里的 SSID/密码不对 |
| 曲线只有一个点 | 正常：刚烧写还没有历史，等几次查询或点网页「立即查询」 |
| 时间显示 `更新 --` | 系统时间未同步（SNTP），历史点 ts=0 时曲线改按序号等距绘制 |

## 9. 限制

- 只用 HTTP（服务端本来也只有 `http://`），没有做 HTTPS。
- 一个房间只取第一块表（与 Python 版一致）。
- XML 用 `<tag>value</tag>` 直接取值，没有引入完整 XML 解析器。
- 历史最多 96 点（15 分钟 × 24 小时），要更长历史可以改 `EP_HISTORY_MAX`。
- 依赖服务端前端公钥/密钥不变；若学校更新了 `app.js`，改 `energy_pay.c` 顶部两个常量即可。

## 10. 源码编码约定

- `main/` 里**原有**文件（`GUI.c`、`main.c`、`EPD.c` 等）是 **GBK**，汉字直接写进字符串给字库芯片用；
- 新增的 `sm3.c`、`sm2.c`、`energy_parse.c`、`energy_pay.c` 是 **UTF-8**，只做计算和网络，不直接画屏
  （要显示的服务端文本在 `GUI.c` 里用 `Checklist_Utf8ToGb2312()` 转成 GB2312）；
- 改 `GUI.c` / `GUI.h` / `main.c` 时建议用 `tools/gbk_tools.ps1` 先转 UTF-8 再转回 GBK，
  否则编辑器可能把汉字写成 UTF-8，墨水屏上会花屏。
