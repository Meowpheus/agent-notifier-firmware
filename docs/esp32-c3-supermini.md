# ESP32-C3 SuperMini 单灯版 — GPIO8 板载 WS2812

同一份固件源码和 `notifierd` 现在也能驱动 **ESP32-C3 SuperMini 板载的一颗
WS2812B**：1 颗物理灯、1 个槽位、数据脚 **GPIO8**。MCU 变体由 ESP-IDF 的
构建目标自动选择，宿主从 `hello.slots=1` 自动识别，不需要额外的守护进程参数。

硬件依据（用户提供的原理图）：
[原理图_WS2812未标注_连接在GPIO8.png](esp32-c3_supermini_2812_on_board/原理图_WS2812未标注_连接在GPIO8.png)。

> 原理图在 GPIO8 网络旁标的是 `GPIO8/PWM`、`LED B 0603` 和 5.1K 电阻，没有
> 单独画出 WS2812 的器件符号；这份版本按“板上实际焊接的 WS2812B，DIN 接
> GPIO8”来驱动，输出的是 800 kHz 单线时序，不是普通 LED 的高低电平/PWM。
> 如果你的实物 GPIO8 只是普通单色 LED，请勿烧录这份 WS2812 固件。

## 1. 与 ESP32-S3-Matrix 的差异

| 项 | ESP32-S3-Matrix | ESP32-C3 SuperMini |
|---|---|---|
| 构建目标 | `esp32s3` | `esp32c3` |
| 灯珠 | 64 × WS2812B，8×8 矩阵 | **1 × 板载 WS2812B** |
| 数据脚 | GPIO14 | **GPIO8** |
| 默认字节序 | RGB（微雪矩阵） | **GRB**（标准 WS2812B） |
| 槽位 / 画布 | 4 槽 / 8×8 | **1 槽 / 1×1** |
| 默认最大亮度 | 40/255 | 40/255 |
| Flash | 4 MB | 4 MB（芯片内置） |
| 控制台 / 烧录 | UART0 / COM 口 | **USB Serial/JTAG**（GPIO18/19，COM10） |
| 广播名 / NUS UUID | `AgentNotifier` / 同左 | 同左 |
| 固件版本 | `agent-notifier/4.1.0` | `agent-notifier/4.2.0-c3` |
| `hello.family` / `hello.board` | `matrix` / `matrix8x8` | `single` / `esp32c3-supermini` |
| `hello.layout` | `3x3+1x4x4/2` | `1x1` |

灯效状态机、25 ms 渲染、BLE 协议、`frame`/`status`/`pattern` 命令都与矩阵版
共用；区别只有几何尺寸、GPIO 默认值和字节序默认值。

## 2. 单灯如何显示多个 Agent

一颗灯同一时刻只能呈现一个状态。守护进程仍维护全部来源，但把唯一槽位当作
**汇总灯**：

1. **没有固定槽位时**，`auth > ask > busy > error > done > idle`，优先级最高的
   活跃来源占用槽 0 并贡献自己的主题色；
2. 同优先级按到达顺序，先来的留在灯上；状态变化（例如从 `busy` 变 `idle`）
   立即重新选择；
3. `done` / `error` 的保持期结束后按 `idle` 参与比较；
4. 用 `--slot-map` / `slots.json` / GUI 的 **SLOT MAP** 把某个 Agent 固定到槽 0
   时，只要该来源还在，它就一直占用这颗灯（固定优先于自动优先级；多个来源都
   固定到 0 时先到的占用，其余在 `slot_conflicts` 里显示冲突）；
5. 没有占用的来源仍在 `status.sources` 中，`slot` 为 `null`，等轮到自己或
   被固定时再显示；`--leds 1` 可显式钉住单槽。

因此不需要为 C3 单独配置“只显示哪个 Agent”：默认就会在最需要关注的状态
（等待授权的 `auth`、等待回答的 `ask` 等）出现时把灯切过去。

## 3. 构建与烧录

需要本机已装好的 ESP-IDF 5.4.1（脚本默认使用本仓库原有的安装路径）。

```powershell
# ESP32-C3 SuperMini：生成到 firmware\build-c3\agent_notifier.bin
.\tools\build_firmware.ps1 -Board c3

# C3 使用芯片自带 USB Serial/JTAG；本机枚举为 COM10
.\tools\flash_firmware.ps1 -Board c3 -Port COM10 -Monitor 10
```

C3 构建使用独立的 `firmware/build-c3/`、`firmware/sdkconfig.c3` 和
`firmware/sdkconfig.defaults.c3`，不会覆盖 S3 的 `build/` 与 `sdkconfig`。
`-Board matrix`（缺省）仍按原方式构建 S3 矩阵。

关键默认配置（`firmware/sdkconfig.defaults.c3`）：

```ini
CONFIG_IDF_TARGET="esp32c3"
CONFIG_NOTIFIER_RGB_GPIO=8
CONFIG_NOTIFIER_SLOT_COUNT=1
CONFIG_NOTIFIER_COLOR_ORDER_GRB=y
CONFIG_NOTIFIER_MAX_BRIGHTNESS=40
CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y
```

改引脚/字节序/亮度可改上述 `CONFIG_NOTIFIER_*` 后重新构建；改过
`sdkconfig.c3` 后想回到默认值，可删掉它再跑构建，或加 `-Clean`。

启动日志应为：

```text
I (...) ws2812: WS2812 ready on GPIO8 (1 pixel(s))
I (...) led: canvas 1x1, 1 pixels, column_major=0 serpentine=0 flip_x=0 flip_y=0
I (...) notifier: ready (1 slot(s), 1 pixels on GPIO8)
```

## 4. 协议

`hello`（订阅 TX 后立即发送）：

```json
{"hello":1,"fw":"agent-notifier/4.2.0-c3","transport":"ble","name":"AgentNotifier",
 "board":"esp32c3-supermini","family":"single","gpio":8,"pixels":1,"slots":1,
 "leds":1,"layout":"1x1","boot":123456,"max_brightness":40}
```

`status` 的 `pixels=1`、`slots=1`、`family="single"`；所有槽位数组长度为 1，
`pos` 是 `[[0,0]]`：

```json
{"status":{"mode":2,"count":0,"hold_ms":0,"brightness":255,"gpio":8,"boot":123456,
 "uptime_ms":23456,"leds":1,"pixels":1,"slots":1,"family":"single","pat":"none",
 "a":[1],"pos":[[0,0]],"m":[2],"c":[48860],"h":[0],"n":[0]}}
```

守护进程照常发送单元素 `frame`，例如：

```json
{"cmd":"frame","a":[1],"m":[2],"c":[48860],"h":[0],"n":[0]}
```

固件只处理第一个槽位；第 2 个及之后的数组元素忽略。`hello.slots=1` 到达后，
守护进程会从启动时的默认 4 槽自动收窄到 1 槽（GUI 的槽位卡和 DEVICE REPORT
也会显示 1 个槽 / 1 px，设备预览按 1×1 像素绘制），无需重启。

## 5. 自检

停掉守护进程后，可以通过仓库自带的 BLE 探针（或任何 NUS 客户端）直连：

```powershell
python daemon\notifierd.py stop
python tools\matrix_probe.py status
python tools\matrix_probe.py "pattern red"
python tools\matrix_probe.py "pattern green"
python tools\matrix_probe.py "pattern blue"
python tools\matrix_probe.py "pattern idle"
python tools\matrix_probe.py "pattern off"
```

C3 单像素上有意义的 `pattern`：

| name | 单灯上的效果 |
|---|---|
| `red` / `green` / `blue` / `cyan` | 常亮对应颜色（验 DIN 与字节序） |
| `scan` / `dot` / `dot2` | 白色（单像素没有位置差异） |
| `idle` | 单独演示青色 `idle` 呼吸 |
| `off` | 结束覆盖层，回到槽位状态 |

`corners` / `blocks` / `slots` / `rgb` 名称仍可解析，但在 1×1 画布上只会落在
红色像素；单灯校准请用 `red` / `green` / `blue`。

- 发 `red` 却主要显示绿色：改 `CONFIG_NOTIFIER_COLOR_ORDER_*`（默认 GRB）。
- 完全不亮：先确认实物是 WS2812B、DIN 确实为 GPIO8、供电正常，并查看串口
  是否有 `WS2812 ready on GPIO8`。
- 亮度：`brightness` 仍受 `CONFIG_NOTIFIER_MAX_BRIGHTNESS`（默认 40）封顶。

## 6. 验证记录

- **已验证（2026-12-15，ESP-IDF 5.4.1）**
  - `.\tools\build_firmware.ps1 -Board c3` 编译成功：bootloader 20768 B、
    partition-table 3072 B、`agent_notifier.bin` 513392 B（app 分区余量 67%），
    App version 为 `c3-v4.2.0`。
  - 同一份源码执行默认 `.\tools\build_firmware.ps1`（S3 矩阵）回归编译成功：
    `agent_notifier.bin` 505648 B，`sdkconfig` 仍为 GPIO14 / 4 槽 / RGB /
    FLIP_X+FLIP_Y。
  - `.\tools\flash_firmware.ps1 -Board c3 -Port COM10` 烧录成功（COM10：
    ESP32-C3 QFN32 rev v0.4、4 MB Flash、MAC `80:53:e0:0e:0f:c8`），启动串口
    日志确认：
    `WS2812 ready on GPIO8 (1 pixel(s))`、
    `host synced (own_addr_type=0 mac=80:53:e0:0e:0f:ca rc=0)`、
    `advertising started`、`ready (1 slot(s), 1 pixels on GPIO8)`。
  - 宿主侧单槽逻辑：优先级切换、同级先到先得、保持期到期回退、固定槽优先、
    单元素 frame/主题色、C3 `hello` 身份识别，以及守护进程收到
    `hello.slots=1` 后从 4 槽自动收窄到 1 槽并发送单元素 `frame`；
    GUI 设备报告预览将 1 px 画成 1×1 像素并显示 `1 slots · 1 px`。
  - 完整 Python 测试套件：155 项通过。
- **未验证 / 受限项**
  - 首次验证时本机 Windows 扫描不到该板的广播；2026-12-15 13:17 复扫**已发现**
    `AgentNotifier`（`80:53:E0:0E:0F:CA`，RSSI -77 dBm），说明广播现在可见。
    但连接在链路建立阶段超时：`notifierd` 日志反复出现 `connecting ...` 后约
    20 s 的 `connect failed:`，直接使用 Bleak 也超时，尚未进入 GATT 服务发现
    （此前一次尝试报 `Could not get GATT services: Unreachable`）。
  - 对照实验：同一块 C3、同一台 Windows 电脑，烧官方 NimBLE `bleprph`
    （`nimble-bleprph`）和官方 Bluedroid `gatt_server`（`ESP_GATTS_DEMO`）
    示例后，两者都能被扫描到，但连接同样超时。因此问题不在 `notifierd` 或本
    项目固件的 BLE 协议实现；尚未区分是 Windows 蓝牙适配器/驱动还是这块 C3
    的射频、晶振/板级硬件。
  - `hello`/`frame`/`status` 的空中回环仍待复测；单灯实际发光颜色也尚未目视确认。
  - 单灯亮度/颜色外观、长期运行、实际板载 WS2812 与原理图标注的差异
    （见文首提示）需实物确认。
