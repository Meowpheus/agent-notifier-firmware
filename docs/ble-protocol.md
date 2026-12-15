# ESP32-S3 多智能体状态灯 — BLE 协议规范

> **本文件描述 3.1 的 8 灯环分支。** 当前 `feature/matrix-8x8-4slots`
> 分支是 8×8 矩阵、4 个 3×3 槽位、RGB 颜色顺序，差异见
> [matrix-ble-protocol.md](matrix-ble-protocol.md)。除槽位数、数组长度、
> `hello.pixels/board/layout/family/slots`、`frame.a`、`status.pat/pos` 和
> `pattern` 调试命令外，传输层与报文语义不变。

本文档描述 **PC（`notifierd` / 任意 BLE 客户端）** 与 **ESP32-S3 固件** 之间的蓝牙
低功耗协议，以固件实现为准（`firmware/main/main.c`、`firmware/main/ble_link.c`、
`firmware/main/status_line.c`）。

- 协议版本：`agent-notifier/3.1.0`（固件 `hello.fw` 字段）
- 无线层：BLE 4.2+（未用 2M PHY，也未用扩展广播），从设备角色
- 像素：最多 **8 颗 WS2812B**（`CONFIG_NOTIFIER_LED_COUNT`），一颗对应一个 Agent 槽位
- 适用范围：任何想直接驱动这块板子的程序，不限于本仓库的 `notifierd`

> 3.0 起，本仓库里唯一连接板子的进程是 `daemon/notifierd.py`；Agent 插件通过本地
> IPC 把状态交给它（`docs/ipc-protocol.md`）。
>
> 3.1 起 BLE 报文新增 `frame` / `agent` / `clear` 命令和 8 槽位状态；旧的
> `{"cmd":"state",...}` 仍然可用，但只作用于全部像素。**固件与守护进程需一起升级。**

> 2.0 换了传输层：1.x 走 USB 串口，2.x 走 BLE。串口仍保留为**只读日志口**
> （ESP-IDF 控制台，115200 8N1），上面不再有协议流量。

---

## 1. 角色与架构

```
   任意 Agent 插件 / 脚本
             │  本机 IPC（TCP/UDP/HTTP，见 ipc-protocol.md）
             ▼
        notifierd            ← 槽位分配、主题色、断线重连、心跳看门狗
             │  GATT：RX 写入 / TX 通知（Nordic UART Service）
             ▼
   ESP32-S3 固件          ← 8 槽位状态机、主题色、驱动 WS2812B 链
```

固件是**被动从设备**：自己不产生"业务事件"，只按收到的 `frame`/`agent`/`state`
命令渲染 8 颗像素，并周期上报 `heartbeat`、在每条命令后回 `ack`。它不联网、不落盘、
无时钟。

**一次只能连一个中心设备**（固件把 `CONFIG_BT_NIMBLE_MAX_CONNECTIONS` 设为 1）：
第二个客户端要等第一个断开后才能连上。

---

## 2. 无线层

### 2.1 广播

| 项 | 值 |
|---|---|
| 设备名 | `AgentNotifier`（`CONFIG_NOTIFIER_BLE_NAME`，可改） |
| 广播类型 | 可连接、可发现（`ADV_IND`） |
| 广播内容 | Flags + 完整设备名 |
| 扫描响应 | 128 位服务 UUID `6e400001-b5a3-f393-e0a9-e50e24dcca9e` |
| 广播间隔 | 约 30–60 ms |
| 配对 / 绑定 | **不需要**，也**不支持**（无加密、无 IO、无存储） |
| 地址 | 由芯片 MAC 派生的公共地址（同一块板固定） |
| 断开后 | 立即重新广播 |

因为服务 UUID 在**扫描响应**里，客户端应做**主动扫描**（Windows / macOS /
Linux 的默认扫描都是主动的），否则只能靠名字识别。

### 2.2 GATT 表

采用 **Nordic UART Service（NUS）**：这是事实上的"BLE 串口"标准，nRF Connect、
Bluefy 等通用工具都能直接收发。

| 属性 | UUID | 说明 |
|---|---|---|
| Service | `6e400001-b5a3-f393-e0a9-e50e24dcca9e` | 主服务 |
| RX | `6e400002-b5a3-f393-e0a9-e50e24dcca9e` | Write / Write Without Response：PC → 板 |
| TX | `6e400003-b5a3-f393-e0a9-e50e24dcca9e` | Notify：板 → PC |

- 需要对 TX 写 CCCD（`0x0001`）订阅通知；固件在你订阅之后才会开始发数据。
- RX 同时接受**有响应写**和**无响应写**。推荐有响应写：一条命令一份确认，
  而且天然有流控；`notifierd` 用的就是有响应写。
- 标准 GAP（`0x1800`）和 GATT（`0x1801`）服务也在，不用管它们。

### 2.3 MTU 与分片

| 项 | 值 |
|---|---|
| 首选 ATT MTU | **247**（`CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU`） |
| 实际通知载荷 | `MTU - 3`，247 时是 244 字节 |
| 板 → PC | 一行超过载荷时**拆成多条通知**，客户端必须按 `\n` 重新拼 |
| PC → 板 | 单次 GATT 写最大 **512** 字节；命令行上限 **511** 字节 + `\n` |

Windows、macOS、Linux、Android 基本都会协商到 247 或更高，所以日常一行命令
（< 100 字节）就是一次写、一次通知。**不要假设"一次通知 = 一条消息"**。

### 2.4 串口（仅日志）

USB 串口（COM7，CH343）现在只是 ESP-IDF 控制台：开机信息、BLE 事件
（`advertising as "AgentNotifier"`、`connected`、`disconnected`）和调试日志。
它**不接收**协议命令，也不再输出 `hello` / `ack`。日志级别在
`firmware/sdkconfig.defaults` 里（默认 Info）。

---

## 3. 帧格式

一条消息 = **一行 UTF-8 文本 + 换行符**，正文是一个**扁平 JSON 对象**（`frame`
命令额外允许整数数组，见 §5.1）。

板 → PC 有 5 种对象，靠**顶层唯一键**区分：

| 顶层键 | 消息 | 触发时机 |
|---|---|---|
| `hello` | 上线宣告 | **每当中心设备订阅 TX 通知后**，一次 |
| `ack` | 命令回执 | 收到需要回执的命令后 |
| `pong` | ping 应答 | 收到 `ping` |
| `status` | 状态快照（含 8 槽位数组） | 收到 `status`，以及 `hello` 之后自动补一条 |
| `heartbeat` | 周期心跳 | 有订阅者时每 ~10 s |

PC → 板有 8 条命令，靠 `cmd` 字段区分：`frame`、`state`、`agent`、`clear`、
`brightness`、`color`、`ping`、`status`。

**BLE 上没有非 JSON 文本**：这条链路只跑本协议（串口日志是另一条链路）。
即便如此，客户端仍应忽略无法解析的行——对端可能是别的固件或半截数据。

---

## 4. 板 → PC 消息

### 4.1 `hello` — 上线宣告

固件在**中心设备订阅 TX 通知之后**立刻发送，随后再补一条 `status`。用它可以
区分"链接刚建立"和"板子中途重启过"（重启会重新订阅、重新收到 `hello`）。

```json
{"hello":1,"fw":"agent-notifier/3.1.0","transport":"ble","name":"AgentNotifier","gpio":48,"leds":8,"boot":2670235700,"max_brightness":96}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `hello` | int | 协议主版本，当前恒为 `1`（报文格式向后兼容，见 §11） |
| `fw` | string | 固件标识 `agent-notifier/<版本>`；3.x 表示多像素 BLE |
| `transport` | string | 恒为 `"ble"` |
| `name` | string | 广播名，等于 `CONFIG_NOTIFIER_BLE_NAME` |
| `gpio` | int | WS2812B 数据引脚（48 = DevKitC-1 v1.x，38 = 早期版本） |
| `leds` | int | 灯链像素数 `CONFIG_NOTIFIER_LED_COUNT`，默认 `8` |
| `boot` | uint32 | **板卡 ID**，由 MAC 后 4 字节拼成，不是启动序号（见 §9.5） |
| `max_brightness` | int | 编译期亮度上限 `CONFIG_NOTIFIER_MAX_BRIGHTNESS`，默认 `96` |

> 4.1 起固件还会报 `family`（`ring` / `matrix` / `single`）和 `slots`（槽位数），宿主应优先
> 用它们区分「8 槽环」「4 槽矩阵」和「1 槽单灯」；`leds` 在 3.x 是像素数、在 4.x 是槽位数，
> 只能当兼容回退。缺失这些字段的旧固件按 `leds` 处理即可。

> 连接建立后不会立刻收到 `hello`，**必须先订阅 TX**。`notifierd` 的做法就是
> connect → `start_notify(TX)` → 等 `hello`。

### 4.2 `ack` — 命令回执

`frame`、`state`、`agent`、`clear`、`brightness`、`color` 以及未知命令会回 `ack`。
**`ping` 和 `status` 不回 ack**（它们有自己的应答对象），所以 `ack.seq` 的递增只
覆盖产生 ack 的命令。

```json
{"ack":"frame","ok":true,"seq":0,"t":12345}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `ack` | string | 被回执的命令名；未知命令时回显客户端发来的 `cmd` 原文（最多 15 字符） |
| `ok` | bool | 命令是否被接受 |
| `seq` | uint32 | 本次上电内 ack 的序号，从 `0` 开始，每发一条 ack 加一（8 位回绕，见 §9.4） |
| `t` | uint32 | 板载毫秒计时（自复位起），约 49.7 天回绕 |
| `detail` | string | **可选**。`state`/`agent` 成功时为实际生效的模式名；失败时为错误原因 |

`detail` 取值：

| 场景 | `ok` | `detail` |
|---|---|---|
| `frame` 成功 | `true` | 无此字段 |
| `frame` 缺 `m` | `false` | `"missing modes"` |
| `state` 成功 | `true` | 实际模式名，如 `"auth"` |
| `state` 缺 `state` 字段 | `false` | `"missing state"` |
| `agent` 成功 | `true` | 实际模式名 |
| `agent` 的 `slot` 越界 | `false` | `"slot"` |
| `clear` 成功 | `true` | `"all"` 或 `"slot"` |
| `brightness` 超范围 | `false` | `"range"` |
| `brightness` / `color` 成功 | `true` | 无此字段 |
| 未知 `cmd` | `false` | `"unknown cmd"` |

> **重要**：`state` 的非法模式名**不会**报错。固件把不认识的名字静默降级为 `idle`，
> 仍然回 `ok:true`，只是 `detail` 里回显的是 `"idle"`。
> 客户端要发现拼写错误，就得比对 `detail` 与自己发的值。

### 4.3 `pong` — ping 应答

```json
{"pong":"hs12345","t":23456,"boot":2670235700}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `pong` | string | 原样回显请求里的 `id`（超过 23 字节会被截断） |
| `t` | uint32 | 板载毫秒计时，可用来算 RTT / 估计时钟偏差 |
| `boot` | uint32 | 板卡 ID |

`ping` 没有 `id` 时回 `{"pong":"","t":...}`。这是唯一的**轻量探活**手段。

### 4.4 `status` — 状态快照

应答 `status` 命令（以及 `hello` 之后自动补发一条），注意载荷**包在 `status`
子对象里**（协议中唯一有嵌套的消息，但只有一层）。

```json
{"status":{"mode":5,"count":1,"hold_ms":0,"brightness":255,"gpio":48,"boot":2670235700,"uptime_ms":23456,"leds":8,"m":[5,2,0,0,0,0,0,0],"c":[48860,16711850,16747520,3963135,16732320,14474240,51360,9881660],"h":[0,0,0,0,0,0,0,0],"n":[1,0,0,0,0,0,0,0]}}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `mode` | int | **汇总**模式编号（取最高优先级槽位，见 §6） |
| `count` | int | `auth`/`ask` 槽位的 count 之和 |
| `hold_ms` | int | 各 `done`/`error` 槽位剩余 hold 的最大值 |
| `brightness` | int | 主机**请求**的亮度（0–255），**不是**实际生效的亮度 |
| `gpio` | int | LED 数据引脚 |
| `boot` | uint32 | 板卡 ID |
| `uptime_ms` | uint32 | 自复位起毫秒数 |
| `leds` | int | 像素数（8） |
| `m` | int[8] | 每个槽位的模式编号，见 §6 |
| `c` | int[8] | 每个槽位的主题色（0xRRGGBB） |
| `h` | int[8] | 每个槽位 `done`/`error` 的剩余 hold（ms） |
| `n` | int[8] | 每个槽位最近一次的 count |

数组长度等于 `leds`。一行可能超过单次通知载荷，客户端要按换行重组。

### 4.5 `heartbeat` — 周期心跳

渲染任务每 25 ms 检查一次，距上次心跳超过 **10 000 ms**、**且有订阅者**时发一条。
没有订阅者时干脆不发（发了也没人收）。它是"固件还活着"的唯一持续证据。

```json
{"heartbeat":34567,"mode":2,"boot":2670235700}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `heartbeat` | uint32 | 板载毫秒计时（= `t`/`uptime_ms` 同一时钟） |
| `mode` | int | **汇总**模式编号（最高优先级槽位），见 §6 |
| `boot` | uint32 | 板卡 ID |

推荐宿主判定：**25 s 内没有任何一行**（心跳、ack、pong、hello 都算）→ 认为链路
失联，主动断开重连。`notifierd` 用 `--link-timeout 25`。

> 注意 BLE 与串口的一个区别：中心设备若**掉电或被杀进程**而没有发断开，
> 链路要等**监督超时**（通常 20–30 s）后控制器才认为断开。在这段时间里板子仍
> 以为自己在连接状态、**不会广播**，别的客户端扫不到它。这是 BLE 的正常行为，
> 不是固件卡死。

---

## 5. PC → 板 命令

所有命令都是扁平 JSON 一行，**尾部必须有 `\n`**（否则不会被处理；BLE 的写入
不是天然分帧的，是靠换行分帧的）。

### 5.1 `frame` — 一次设置全部槽位（主命令）

守护进程每次都发这一条；它把 8 个像素的模式、主题色、hold、count 一起交给固件。

```json
{"cmd":"frame","m":[2,5,6,0,0,0,0,0],"c":[48860,16711850,16747520,3963135,16732320,14474240,51360,9881660],"h":[0,0,0,0,0,0,0,0],"n":[0,2,0,0,0,0,0,0]}
```

| 字段 | 必填 | 类型 | 说明 |
|---|---|---|---|
| `cmd` | ✅ | string | `"frame"` |
| `m` | ✅ | int[] | 每个槽位的模式编号 `0..6`，见 §6；长度 ≤ `leds` |
| `c` | ❌ | int[] | 每个槽位的主题色，十进制 `0xRRGGBB`；缺省保持原色 |
| `h` | ❌ | int[] | 每个槽位的 `done`/`error` 保持毫秒；缺省用 `15000` |
| `n` | ❌ | int[] | 每个槽位的 count；缺省 0 |

规则：

- 数组长度以 `m` 为准（最多 8）；`c`/`h`/`n` 比 `m` 短时，后面的槽位沿用原值/默认。
- **只有模式变化才重置动画计时**；同一模式下更新颜色/hold/count 不会让动画跳帧。
- 固件回复 `{"ack":"frame","ok":true,...}`；`m` 缺失或为空 →
  `ok:false, detail:"missing modes"`。
- 一条命令控制整条链，没有逐像素写入的开销。

### 5.2 `state` — 旧式全局灯态（作用于全部像素）

```json
{"cmd":"state","state":"auth","count":1,"hold_ms":0}
```

| 字段 | 必填 | 类型 | 说明 |
|---|---|---|---|
| `cmd` | ✅ | string | `"state"` |
| `state` | ✅ | string | `idle` `busy` `done` `ask` `auth` `error` `off`，见 §6 |
| `count` | ❌ | int | 待处理事项数，纯回显；负数按 0 |
| `hold_ms` | ❌ | int | `done`/`error` 保持多久（毫秒）；缺省 15000 |

把它发给 8 像素链时，**每个槽位都进入该模式，但保留各自的主题色**；不改变槽位
与 Agent 的对应关系。`color` 值字段（`"color":0xFF0000`）仍是死代码，见 §9.3。

### 5.3 `agent` — 单独设置一个槽位

用于手工调试或只关心一个 Agent 的简单客户端。

```json
{"cmd":"agent","slot":0,"state":"busy","color":48860,"hold_ms":0,"count":0}
```

| 字段 | 必填 | 类型 | 说明 |
|---|---|---|---|
| `cmd` | ✅ | string | `"agent"` |
| `slot` | ✅ | int | `0..leds-1`，越界回 `ok:false, detail:"slot"` |
| `state` | ✅ | string | 同 `state` 命令；缺省回 `ok:false, detail:"missing state"` |
| `color` | ❌ | int | 主题色 `0xRRGGBB`（十进制）；缺省保持原色 |
| `hold_ms` | ❌ | int | 同 `state` |
| `count` | ❌ | int | 同 `state` |

### 5.4 `clear` — 重置槽位

```json
{"cmd":"clear"}
{"cmd":"clear","slot":3}
```

无 `slot`（或 `slot<0`）时把所有槽位置为 `off` 并恢复默认主题色；带 `slot` 时只
重置该槽位。用于守护进程退出或手动清场。

### 5.5 `brightness` — 设置亮度

```json
{"cmd":"brightness","level":64}
```

| 字段 | 必填 | 类型 | 说明 |
|---|---|---|---|
| `level` | ✅ | int | `0..255`，越界回 `{"ack":"brightness","ok":false,"detail":"range"}` |

写入的值与编译期 `max_brightness`（默认 96）**取小**后才作用于灯效，
即默认情况下 `level:255` 与 `level:96` 视觉相同。**该设置不持久化**，
断电复位后回到 255（实际仍是 96 封顶）。

请求值通过 `status.brightness` 回读。

### 5.6 `color` — 直接点灯（整条链）

```json
{"cmd":"color","r":255,"g":0,"b":0}
```

| 字段 | 必填 | 类型 | 说明 |
|---|---|---|---|
| `r` `g` `b` | ❌ | int | 各分量 `0..255`，缺省 0，越界自动 clamp |

用于验证"灯和接线是否正常"。⚠️ **实际只会亮约 25 ms**，随后被渲染任务
按 `off` 模式覆盖并淡出（见 §9.1）。不要拿它做常亮测试或状态展示。
该命令会把当前模式置为 `off`，所以之后必须再发一条 `state` 才能恢复灯效。

与灯效不同，`color` **不套用 `max_brightness` 上限**，只按当前 `level` 缩放。

### 5.7 `ping` — 探活

```json
{"cmd":"ping","id":"hs12345"}
```

| 字段 | 必填 | 类型 | 说明 |
|---|---|---|---|
| `id` | ❌ | string | 任意标识（≤ 23 字节），会原样回显在 `pong` 里 |

### 5.8 `status` — 查询快照

```json
{"cmd":"status"}
```

回 §4.4 的 `status` 对象。

### 5.9 不会被处理的输入

以下情况固件**完全不响应**（既无 ack 也无 pong），客户端不要指望有回执：

- 写入的内容没有以 `\n`（或 `\r`）结尾
- 行内没有 `"cmd":` 键，或 `cmd` 不是字符串
- `cmd` 与冒号之间有空格（`"cmd" : "state"`）——见 §8.1
- 单行超过 **511 字节**：整行丢弃（连同它的尾巴），直到下一个换行
- `frame` 的数组不是合法的 `[int,int,...]`（整条命令按缺失字段处理）
- 空行、纯空白行
- 非 JSON 文本

---

## 6. 模式、灯效与主题色

`mode` 编号用于 `frame` 的 `m` 数组、`status`/`heartbeat`；字符串用于
`state`/`agent`。**像素颜色由槽位主题色决定，动画由模式决定**；只有 `error`
强制红色（忽略主题色）。

| 编号 | 模式 | 灯效（主题色 = 该槽位颜色） | 语义 |
|---|---|---|---|
| 0 | `off` | 熄灭 | 槽位空闲 / 手动关灯 |
| 1 | `idle` | 主题色暗呼吸，约 4.8 s 一个周期，亮度 6%–44% | Agent 连着但空闲 |
| 2 | `busy` | 主题色脉冲，约 1.5 s 一个周期，最暗也有 45% 不熄 | 有回合在跑 |
| 3 | `done` | 主题色在 1.6 s 内渐强再渐弱，然后常驻约 30%，`hold_ms` 后回 `idle` | 回合正常结束 |
| 4 | `ask` | 主题色双闪（1.44 s 周期） | Agent 在等你回答问题 |
| 5 | `auth` | 主题色急闪三下 + 停顿（1.4 s 周期） | 有工具在等你点"允许" |
| 6 | `error` | **红色**双闪（1.2 s 周期），其余时间全黑 | 回合失败 |

补充说明：

- `error` 的红色是固件内置常量 `C_ERROR`，与 `c` 数组里的主题色无关；这是唯一
  不使用 Agent 主题色的模式。
- 颜色在**亮度封顶前**先过一次 `gamma8` 曲线，低亮度更柔和。
- 渲染帧率约 40 fps（25 ms/帧），帧间做 50% 插值，所以切换灯态有约 20–40 ms 的
  柔和过渡，不是硬跳变。
- `count` 不影响任何灯效，仅回传。
- 固件对每个槽位独立计时：`done`/`error` 且 `hold_ms > 0` 且超时 → 该槽位回到
  `idle`，`count` 清零，**不发通知**。宿主（守护进程）也会到点下发 `frame`，两者
  结果一致。
- `status.mode` / `heartbeat.mode` 是**汇总值**，按
  `auth > ask > busy > error > done > idle` 取最高优先级槽位；逐像素显示不使用
  这个优先级。
- 未设置主题色时，槽位使用固件内置的 8 个默认色（与 `notifierd` 的
  `DEFAULT_THEMES` 一致）：

| 槽位 | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|---|
| 颜色 | `#00BEDC` | `#00DC78` | `#FF8C00` | `#3C78FF` | `#FF50A0` | `#DCDC00` | `#00C8A0` | `#96C83C` |
| 名称 | 青 | 薄荷 | 橙 | 蓝 | 粉 | 黄 | 蓝绿 | 黄绿 |

---

## 7. 典型交互时序

**建立连接**

```
PC → 板   （GATT 连接）
PC → 板   start_notify(6e400003…)
板 → PC   {"hello":1,"fw":"agent-notifier/3.1.0","transport":"ble","leds":8,...}
板 → PC   {"status":{"mode":1,...,"m":[0,0,0,0,0,0,0,0],...}}
PC → 板   {"cmd":"frame","m":[2,0,0,0,0,0,0,0],"c":[48860,...],"h":[0,...],"n":[0,...]}
板 → PC   {"ack":"frame","ok":true,"seq":0,"t":10100}
```

**两个槽位同时活动**

```
PC → 板   {"cmd":"frame","m":[2,5,0,0,0,0,0,0],
           "c":[48860,16711850,16747520,3963135,16732320,14474240,51360,9881660],
           "h":[0,0,0,0,0,0,0,0],"n":[0,1,0,0,0,0,0,0]}
板 → PC   {"ack":"frame","ok":true,"seq":1,"t":20200}
```

**运行中（每 10 s）**

```
板 → PC   {"heartbeat":20105,"mode":5,...}
```

**回合结束**

```
PC → 板   {"cmd":"frame","m":[3,5,0,0,0,0,0,0],"h":[15000,0,0,...],...}
板 → PC   {"ack":"frame","ok":true,"seq":2,"t":30500}
... 15 s 后该槽位自行回 idle，无提示 ...
```

**需要授权**

```
PC → 板   {"cmd":"frame","m":[5,2,0,0,0,0,0,0],"n":[1,0,0,...],...}
板 → PC   {"ack":"frame","ok":true,"seq":3,"t":41000}
```

**重连 / 探活**

```
PC → 板   {"cmd":"ping","id":"hs12345"}
板 → PC   {"pong":"hs12345","t":52000,"boot":2670235700}
PC → 板   {"cmd":"frame",...}     ← 重连后必须重发当前 8 槽位
```

---

## 8. 解析器行为与边界

固件刻意**不引入 JSON 库**：`find_value()` 用 `strstr` 找 `"key":`，然后直接
从冒号后解一个标量。因此行为比标准 JSON 宽松/严格的地方如下，写客户端时务必注意。

### 8.1 键名匹配

- 要求**精确**的 `"key":`（`key` 两端带引号，紧跟冒号）。
- 冒号**后**可以有空格/制表符；冒号**前**不行：
  `{"cmd":  "state"}` ✅，`{"cmd" : "state"}` ❌（整行忽略，无任何响应）。
- 用 `strstr` 全行搜索，**第一次出现**的值生效。同名键重复时取第一个。
- 搜索是纯文本匹配，不识别嵌套层级——把 `"cmd"` 放进子对象也能被找到。

### 8.2 字符串值

- 读到下一个 `"` 为止，**不支持转义**（`\"` 会被当成结束符）。
- 所以字符串里不要放引号；`detail` 之类的自由文本在固件侧也不会被解析。

### 8.3 整数值

- 用 `strtol`（十进制）解析：`"level": 64` ✅、`"level": "64"` ❌（引号导致解析失败，
  视作缺失）、`"level": 0x40` → 解析出 `0`、`"level": 1.9` → 解析出 `1`。
- 缺失字段按下表取默认值：

| 字段 | 缺失 / 解析失败时的值 | 后果 |
|---|---|---|
| `count` | `0` | 回显为 0 |
| `hold_ms` | `-1` → 默认 15000 | — |
| `color` | `-1` | `agent` 命令保持原主题色 |
| `slot` | `-1` | `agent` 回 `ok:false, detail:"slot"` |
| `level` | `-1` | 回 `ok:false, detail:"range"` |
| `r` `g` `b` | `0` | 该分量为 0 |
| `state` | 空串 | 回 `ok:false, detail:"missing state"` |
| `id` | 空串 | `pong` 为空串 |
| `m` | 空数组 | `frame` 回 `ok:false, detail:"missing modes"` |
| `c` `h` `n` | 未提供 | 沿用原主题色 / 默认 hold / 0 count |

`frame` 的整数数组用逗号分隔、`strtol` 十进制解析；`0xRRGGBB` 形式的主题色要写成
十进制（守护进程就是这么发的）。

### 8.4 长度上限

| 位置 | 上限 | 超限行为 |
|---|---|---|
| 单行输入 | 511 字节 + `\n` | 整行丢弃，无响应 |
| 单次 GATT 写 | 512 字节 | ATT 返回 `Invalid Attribute Value Length` |
| `frame` 数组 | 8 个整数 | 多余的忽略 |
| `cmd` | 15 字符 | 截断 |
| `state` | 15 字符 | 截断 |
| `id` | 23 字符 | 截断，`pong` 回显截断后的值 |
| 板 → PC 的 `ack` 行 | 191 字节 | `detail` 被截断 |
| 板 → PC 的 `status` 行 | 约 300 字节 | 超过单次通知时按 `\n` 分片，客户端重组 |

正常使用远低于上限；注意别把调试信息塞进 `detail`。

### 8.5 无校验和、无序号确认

协议没有 CRC。可靠性靠 `ack` + GATT 的有响应写：

1. 用**有响应写**发 `state` → ATT 层已确认板子收到。
2. 再等 `ack`（`ack` 字段等于命令名）；超时（参考 1.5 s）→ 认为这次没生效。
3. 期间收到的 `heartbeat` / 其它 `ack` 只是"链路活着"的证据，不改变结论。

`ack.seq` 是板侧 ack 计数器，**不是**请求序号——它不能用来把 ack 对到某条请求上。
要精确配对，只能靠命令语义或改用 `ping` 的 `id` 回显。

---

## 9. 已知差异与勘误

以下是**代码实际行为与 README 文字不一致**之处。用本协议写客户端时以本节为准。

### 9.1 `color` 命令基本不可用

`handle_line()` 里 `color` 直接调 `led_ring_show()` 点灯，同时把所有槽位置为
`MODE_OFF`；但 `render_task` 每 25 ms 重画一次，`MODE_OFF` 渲染为全黑。
所以肉眼只能看到 **≤ 25 ms 的一次闪**（随后从上一帧淡出到黑）。
若要做接线测试，建议改用 `{"cmd":"frame","m":[6,0,0,0,0,0,0,0]}`（持续红闪）之类。

### 9.2 `hold_ms` 对每个槽位的 `done`/`error` 都生效

3.1 的固件在 `render_task` 里逐槽位检查：`mode` 为 `done` 或 `error`、`hold_ms > 0`
且已超时，就把该槽位改回 `idle`（不发通知）。`notifierd` 也会同时计时并下发
`frame`，两边结果一致。

### 9.3 `color` 字段只在 `agent` 命令里有意义

`notifier_line_t.color`（MSB-first 0xRRGGBB）由 `agent` 命令用于设置槽位主题色；
给 `state` 附带 `"color":0xFF0000` **不会改变任何像素**（`state` 只改模式，保留
原主题色）。`frame` 用 `c` 数组设置主题色。

### 9.4 `ack.seq` 只有 8 位

`s_seq_ack` 声明为 `uint8_t`，但用 `%u` 打印，所以取值 `0..255` 后回绕，
不是 32 位序号（`ack.t` 才是 32 位）。

### 9.5 `boot` 不是启动序号

固件用 MAC 的 2–5 字节拼出 32 位值，**同一块板每次启动都一样**。
它是"板卡指纹"（换板能看出来），**不能**用来判断是否发生过复位。
判断复位只能看是否收到 `hello`。

### 9.6 `detail` 不上行到固件

`notifierd` 的 `frame` 命令不带 `detail`；IPC 层的 `detail` 只用于守护进程日志和
`/status`。固件根本不解析这个键。别指望在 `ack` 里看到它。

### 9.7 `done` 是单次渐强渐弱而非"两下"

`elapsed < 1600` 期间是一个三角形波（`tri8(elapsed / 7)`，约 1785 ms 一个完整
周期），实际是**一次渐强再渐弱**，之后转为常驻约 30% 的主题色。以代码和肉眼实测
为准。

---

## 10. 最小客户端实现

### 10.1 Python（bleak）

```python
import asyncio, json
from bleak import BleakClient, BleakScanner

RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"


async def main():
    devices = await BleakScanner.discover(timeout=6, return_adv=True)
    board = next(d for d, a in devices.values()
                 if "AgentNotifier" in {d.name, a.local_name})

    async with BleakClient(board) as client:
        lines, buf = [], bytearray()

        def on_notify(_char, data):
            buf.extend(data)
            while b"\n" in buf:
                line, _, rest = bytes(buf).partition(b"\n")
                buf[:] = rest
                if line.strip():
                    lines.append(json.loads(line))

        await client.start_notify(TX, on_notify)      # 订阅后才会收到 hello
        await asyncio.sleep(1.0)

        payload = {
            "cmd": "frame",
            "m": [5, 0, 0, 0, 0, 0, 0, 0],          # slot 0 auth, rest off
            "c": [0xFF00AA, 0x00DC78, 0, 0, 0, 0, 0, 0],
            "h": [0, 0, 0, 0, 0, 0, 0, 0],
            "n": [1, 0, 0, 0, 0, 0, 0, 0],
        }
        await client.write_gatt_char(RX, (json.dumps(payload) + "\n").encode(),
                                     response=True)    # 有响应写：ATT 级确认
        await asyncio.sleep(0.5)

        for event in lines:
            if event.get("ack") == "frame":
                print("accepted:", event["ok"])
        print([e for e in lines if "hello" in e])


asyncio.run(main())
```

> 若客户端连接后**看不到** `6e400001…` 服务（Windows 上偶发：系统复用了旧的
> GATT 缓存），断开重连一次即可。`notifierd` 的做法是连接失败就退避重试。

### 10.2 通用 BLE 工具（nRF Connect 等）

1. 扫描，选 `AgentNotifier`，连接。
2. 展开 `6e400001…` 服务，对 `6e400003…` 点**订阅**（三条竖线图标）。
3. 对 `6e400002…` 选 *Write*（有响应）或 *Write without response*，发送
   `{"cmd":"frame","m":[2,0,0,0,0,0,0,0]}` 或旧式
   `{"cmd":"state","state":"auth"}`，**记得带换行**（nRF Connect 的文本框
   默认不自动加，可用 "Newline" 选项）。
4. 上方会陆续出现 `hello`、`ack`、`heartbeat`；`status` 里的 `m`/`c` 数组能看到
   8 个槽位的实际状态。

### 10.3 端到端参考

`daemon/notifier_ble.py` 是完整的参考客户端（扫描 → 连接 → 订阅 → 写入 → 重连）；
`python daemon\notifierd.py --simulate --dry-run` 可以只看状态机，去掉 `--dry-run`
就直接驱动板子跑一遍全部灯效。`tools/selftest.js` 则覆盖插件 → IPC → 守护进程
这条链路。

---

## 11. 兼容性与版本

- `hello.hello` 为协议**报文**主版本，当前 `1`：3.1 新增的 `frame`/`agent`/`clear`
  和数组字段都是增量扩展，旧命令仍然可用。
- 传输层标识看 `hello.transport`（`"ble"`）和 `hello.fw` 的次版本（`3.x`）。
- `hello.leds` 在 3.x 给出链上像素数；缺省（旧固件）按 `1` 处理。
- 4.1 起优先看 `hello.family` + `hello.slots`：`family` 区分硬件族（`ring` / `matrix` / `single`），
  `slots` 是 `frame`/`status` 数组长度。两者缺省时退回 `leds`。
- 客户端必须**忽略不认识的字段**（固件侧同样如此）。
- 客户端应检查 `hello.fw` 里 `agent-notifier/<x.y.z>` 的版本，以便在
  行为差异（如 §9）被修复后选择不同策略。
- 固件不保存任何配置：`brightness`、槽位状态、主题色都在复位后丢失（主题色由
  `notifierd` 的 `themes.json` 恢复）；也没有 BLE 绑定。

---

## 12. 变更记录

| 版本 | 日期 | 内容 |
|---|---|---|
| 1.0.0 | 2026-12-09 | 初版协议（USB 串口）：`hello` / `ack` / `pong` / `status` / `heartbeat`；命令 `state` / `brightness` / `color` / `ping` / `status`；7 种灯态 |
| 2.0.0 | 2026-12-09 | 传输层从 USB 串口改为 BLE（Nordic UART Service）；`hello` 改为订阅时发送并新增 `transport` / `name`；串口降级为只读日志口。报文格式与命令语义不变 |
| 3.0.0 | 2026-12-09 | BLE 所有权移入独立守护进程 `notifierd`，Agent 改用本地 IPC 上报；多来源聚合与 `error` 自动回落由守护进程负责 |
| 3.1.0 | 2026-12-09 | 支持最多 8 颗 WS2812（`CONFIG_NOTIFIER_LED_COUNT`，默认 8）；新增 `frame` / `agent` / `clear` 命令、8 槽位 `status` 数组、`hello.leds`；每个槽位有独立主题色和状态机，`error` 固定红色；`state` 保留为“全部像素”的旧式命令 |
| 4.0.0 | 2026-12-10 | 8×8 矩阵分支（`feature/matrix-8x8-4slots`）：64 像素、4 槽位、RGB 链序；`hello` 新增 `pixels`/`board`/`layout`，`frame` 新增占用掩码 `a`，`status` 新增 `pat`/`pos` |
| 4.1.0 | 2026-12-10 | `hello`/`status` 新增 `family`（`ring`/`matrix`）与 `slots`，宿主不必再从 `leds` 猜是 8 槽还是 4 槽；`leds` 保留为兼容别名 |
| 4.2.0-c3 | 2026-12-15 | 同一源码增加 ESP32-C3 SuperMini 单灯目标：`family:"single"`、`slots:1`、`pixels:1`、`gpio:8`、`layout:"1x1"`；BLE 传输与命令语义不变，数组长度为 1 |
