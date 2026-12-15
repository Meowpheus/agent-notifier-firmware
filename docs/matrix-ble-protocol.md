# ESP32-S3-Matrix 分支 — BLE 协议

本文件只写 **4.0 Matrix 分支** 与 3.1 的差异。传输层、GATT 表、广播名、
分帧方式、`ack` / `ping` / `heartbeat` 语义都与
[ble-protocol.md](ble-protocol.md) 相同，不再重复。

- 固件版本：`agent-notifier/4.1.0`
- 报文本版本：`hello` 仍为 `1`
- 物理灯珠：64（8×8），`GPIO14`
- 槽位：**4**，每个槽位是一块 3×3（单槽 4×4）
- 颜色顺序：RGB（板载灯珠，不是常见 GRB）

## 1. hello

```json
{"hello":1,"fw":"agent-notifier/4.1.0","transport":"ble","name":"AgentNotifier",
 "board":"matrix8x8","family":"matrix","gpio":14,"pixels":64,"slots":4,"leds":4,
 "layout":"3x3+1x4x4/2","boot":123456,"max_brightness":40}
```

| 字段 | 说明 |
|---|---|
| `family` | `matrix`（新增，4.1）。8 灯环分支应为 `ring`，宿主据此区分硬件 |
| `slots` | **槽位数 = 4**（新增，4.1）。`frame`/`status` 数组长度按它 |
| `leds` | 与 `slots` 相同，**保留只为兼容**；3.x 里它是链上像素数，语义有歧义 |
| `pixels` | 物理灯珠数 = 64 |
| `board` | `matrix8x8` |
| `layout` | `3x3+1x4x4/2`：四块 3×3，单槽 4×4，缝隙 2 |
| `gpio` | 14 |
| `max_brightness` | 默认 40；64 颗灯不要按 8 颗灯的上限用 |

> `family` 或 `slots` 缺失（4.0 及更早固件）时，宿主应退回读 `leds`。

## 2. frame

守护进程照旧一次发全部槽位，但数组长度是 4，并新增有效槽位掩码 `a`：

```json
{"cmd":"frame","a":[1,1,0,0],"m":[2,5,0,0],"c":[48860,56440,0,0],
 "h":[0,0,0,0],"n":[0,1,0,0]}
```

| 字段 | 必填 | 说明 |
|---|---|---|
| `a` | ❌ | 4 个 0/1：该槽是否被占用。**布局按它算**；缺省时退化为 `m != 0` |
| `m` | ✅ | 4 个模式号，`0..6` |
| `c` | ❌ | 4 个主题色 `0xRRGGBB`（十进制） |
| `h` | ❌ | 4 个 `done`/`error` 保持毫秒 |
| `n` | ❌ | 4 个 count |

规则：

- `a[i] == 1` 但 `m[i] == 0` 表示「槽位保留、暂时黑」，不会让其他块重排；
  全局 `off` 就是这种状态（所有块变黑，但位置不变）。
- 只处理前 4 个元素，第 5 个及以后忽略。
- `a` 缺省时用 `m != 0` 推断，兼容 3.1 守护进程（但 3.1 会发 8 个元素，
  固件只取前 4 个，所以建议一起升级）。

## 3. status

```json
{"status":{"mode":2,"count":0,"hold_ms":0,"brightness":255,"gpio":14,
 "boot":123456,"uptime_ms":23456,"leds":4,"pixels":64,"slots":4,"family":"matrix",
 "pat":"none","a":[1,0,0,0],"pos":[[2,2],[-1,-1],[-1,-1],[-1,-1]],
 "m":[2,0,0,0],"c":[48860,56440,16747520,3963135],
 "h":[0,0,0,0],"n":[0,0,0,0]}}
```

新增字段：

| 字段 | 说明 |
|---|---|
| `pixels` | 64 |
| `slots` | 槽位数 = 4（4.1 新增，与 `hello` 一致；数组长度按它） |
| `family` | `matrix`（4.1 新增） |
| `pat` | 当前自检图案：`none/corners/blocks/scan/slots/red/green/blue/rgb/cyan/dot/dot2` |
| `a` | 每个槽位的占用掩码（矩阵 4，C3 单灯 1，SK6812 8） |
| `pos` | 4 个 `[x,y]`，是该槽 3×3（或 4×4）块的左上角；未占用为 `[-1,-1]` |

`m/c/h/n` 长度均为 4。

## 4. pattern（调试）

```json
{"cmd":"pattern","name":"corners"}
```

| name | 作用 |
|---|---|
| `corners` | 四角 2×2：左上红、右上绿、左下蓝、右下白 |
| `blocks` | 四个 3×3 槽块：红/绿/蓝/琥珀 |
| `slots` | 每 2.5 s 切换 1→4 槽布局 |
| `scan` | 按链序逐颗点亮，串口打印逻辑坐标 |
| `red` / `green` / `blue` / `cyan` | 整屏纯色，验颜色顺序 |
| `rgb` | 上 3 行红、中 3 行绿、下 2 行蓝 |
| `dot` / `dot2` | 只亮逻辑 (0,0) / (7,7)，验原点和镜像 |
| `idle` | 单独演示 idle 呼吸，调低亮度渐变用 |
| `off` | 取消自检，回到槽位显示 |

- 自检是**覆盖层**：`frame`/`state`/`agent` 不会打断它，只有 `pattern off`
  或 30 分钟超时会结束；结束后立即按当前槽位状态重画。
- `pattern` 会回 `ack`，`detail` 是图案名；非法名字回 `ok:false, detail:"name"`。
- 守护进程也提供了转发入口（仅调试用）：
  `{"op":"board","command":{"cmd":"pattern","name":"corners"}}`。

## 5. color / brightness / clear

- `color` 仍只会亮约 25 ms，随后被渲染覆盖；要做整屏测试请用
  `pattern red|green|blue|cyan`。
- `brightness` 的请求值仍可 0..255，但实际按编译期
  `CONFIG_NOTIFIER_MAX_BRIGHTNESS`（默认 40）封顶。
- `clear` 的 `slot` 范围是 `0..slots-1`（矩阵 4 / C3 单灯 1 / SK6812 8）；不带 `slot` 时清空
  全部槽位。

## 6. 兼容性

- 广播名、NUS UUID、MTU、`ack`/`pong`/`heartbeat` 不变。
- 3.1 守护进程仍能连上并驱动前 4 个槽位，但：
  - 它会发 8 元素数组，后 4 个被忽略；
  - 它不知道 `a`，固件按 `m != 0` 推断占用；
  - 它的状态页会显示 8 个槽，后 4 个永远没有像素。
- 4.1 固件在 `hello`/`status` 里显式报 `family` 和 `slots`，宿主不用再猜：
  4.1 守护进程把它们放进 `status.ble.family` / `slots` / `profile`
  （`matrix-4slot`），并在 hello 到达时**自动按 `hello.slots` 调整槽位数**
  （日志 `driving N`、`discovery.leds` 和 `status.leds` 一起更新）。
  `--leds N` 显式给值时钉住 N（日志 `keeping --leds N`）；板子槽位超过 8 个上限时
  打 `capped at 8`，`status.ble.slots_mismatch` 保持 `true`。
- 4.0 及更早固件没有 `family`/`slots`：守护进程退回 `hello.leds`，`profile` 为 `null`。
- 4.2 守护进程最多 8 槽，默认先按矩阵 4 槽启动；收到 `hello.slots=8` 后自动扩到
  8 槽，所以同一份宿主代码可以接 8×8 矩阵和 8 灯 SK6812 链。4.0 守护进程没有这个
  自动扩槽逻辑。

## 7. 同源的 ESP32-C3 单灯版

同一份固件源码用 `-Board c3` 构建 ESP32-C3 SuperMini 单灯版：1 颗板载
WS2812B、GPIO8、默认 GRB、`layout:"1x1"`。它仍用同一个 NUS 服务与相同的
`frame`/`status`/`pattern` 命令，但：

- `hello.fw` 为 `agent-notifier/4.2.0-c3`，`board:"esp32c3-supermini"`，
  `family:"single"`，`gpio:8`，`pixels:1`，`slots:1`，`leds:1`；
- `frame`/`status` 的槽位数组长度是 1，固件只处理第一个槽位；
- `status.pos` 为 `[[0,0]]`；单灯只有 `pos[0]` 有意义；
- `pattern red|green|blue|cyan|idle|off` 有用；`corners`/`blocks`/`slots`/`rgb`
  在 1×1 上只会呈现红色，`scan`/`dot`/`dot2` 呈现白色。

4.2 守护进程收到 `hello.slots=1` 后自动从默认 4 槽收窄到 1 槽，并把唯一槽位
当作汇总灯：未固定槽位时按 `auth > ask > busy > error > done > idle` 选择
活跃来源（同级先到先得），固定到槽 0 的来源优先。完整说明见
[esp32-c3-supermini.md](esp32-c3-supermini.md)。
