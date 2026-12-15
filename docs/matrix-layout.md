# ESP32-S3-Matrix 布局与硬件校准

这个分支把 Notifier 从「8 颗灯 = 8 个 Agent」改成「8×8 矩阵 = 4 个 Agent」。
每槽占一块 **3×3** 点阵，块与块之间留 **2 像素** 黑缝，即
`3 + 2 + 3 = 8`；只有 1 个有效槽时改用 **4×4**，才能在 8×8 里严格居中。

## 1. 硬件

| 项 | 值 |
|---|---|
| 板卡 | Waveshare ESP32-S3-Matrix |
| 灯珠 | 64 × WS2812B，8×8 |
| 数据脚 | **GPIO14**（`CONFIG_NOTIFIER_RGB_GPIO`） |
| 颜色顺序 | **R,G,B**（官方 demo 用 `Adafruit_NeoPixel(..., NEO_RGB + NEO_KHZ800)`） |
| 链序 | **行优先、无蛇形**：`row * 8 + col` |
| 显示方向 | 逻辑 (0,0) 在左上；实际链首在 USB 朝下时的右下，所以默认 `FLIP_X + FLIP_Y` 旋转 180° |
| Flash | 4 MB |
| 亮度 | 默认上限 40/255；官方明确警告高亮度会快速升温 |

最终映射（逻辑坐标 → 链序号，USB 朝下、正面观看）：

```
idx(x, y) = (7 - y) * 8 + (7 - x)
```

四个 Kconfig 开关可用于重新校准：`COLUMN_MAJOR`、`SERPENTINE`、
`FLIP_X`、`FLIP_Y`；颜色顺序是四选一：`GRB`、`GBR`、`BRG`、`RGB`（默认 RGB）。

## 2. 布局

有效槽位按 slot 索引升序排序，第 k 个有效槽位放到第 k 个规范位置。

| 有效槽数 | 第 1 | 第 2 | 第 3 | 第 4 |
|---|---|---|---|---|
| 1 | (2,2) 4×4 | | | |
| 2 | (0,0) | (5,5) | | |
| 3 | (2,0) | (0,5) | (5,5) | |
| 4 | (0,0) | (5,0) | (0,5) | (5,5) |

1 槽（4×4 居中）：

```
........
........
..AAAA..
..AAAA..
..AAAA..
..AAAA..
........
........
```

2 槽（对角）：

```
AAA.....
AAA.....
AAA.....
........
........
.....BBB
.....BBB
.....BBB
```

3 槽（上 1 下 2）：

```
..AAA...
..AAA...
..AAA...
........
........
BBB..CCC
BBB..CCC
BBB..CCC
```

4 槽（2×2）：

```
AAA..BBB
AAA..BBB
AAA..BBB
........
........
CCC..DDD
CCC..DDD
CCC..DDD
```

槽位变化时，旧块的像素会按现有逐像素 `lerp` 淡出、新块淡入，约 2 帧；
没有额外的位移动画。

## 3. 固件自检命令

调试用 BLE 命令，任何状态命令都不会打断它；30 分钟后自动清除。
`pattern off` 立即回到正常槽位显示。

```json
{"cmd":"pattern","name":"corners"}   // 四角 2x2：左上红、右上绿、左下蓝、右下白
{"cmd":"pattern","name":"blocks"}    // 四个 3x3 槽块：红/绿/蓝/琥珀
{"cmd":"pattern","name":"slots"}     // 每 2.5 s 切换 1→2→3→4 槽布局
{"cmd":"pattern","name":"scan"}      // 按链序逐颗点亮，串口打印逻辑坐标
{"cmd":"pattern","name":"red"}       // 整屏纯红（验颜色顺序）
{"cmd":"pattern","name":"green"}
{"cmd":"pattern","name":"blue"}
{"cmd":"pattern","name":"cyan"}
{"cmd":"pattern","name":"rgb"}       // 上红/中绿/下蓝三条横带
{"cmd":"pattern","name":"dot"}       // 只亮逻辑 (0,0)，验原点/镜像
{"cmd":"pattern","name":"dot2"}      // 只亮逻辑 (7,7)
{"cmd":"pattern","name":"idle"}      // 单独演示 idle 呼吸，调渐变用
{"cmd":"pattern","name":"off"}
```

`status.pat` 会回读当前自检图案名，`status.pos` 回读每个槽位的左上角坐标。

## 4. 校准流程（换板/换批次时）

1. 烧录固件，上电会先闪绿、白，再显示四角 2×2。
2. 发 `pattern corners`，确认四角颜色：左上红、右上绿、左下蓝、右下白。
   - 颜色不对 → 改 `CONFIG_NOTIFIER_COLOR_ORDER_*`。
   - 四角整体旋转/镜像 → 改 `FLIP_X` / `FLIP_Y`。
   - 图形被拉成条/散乱 → 改 `COLUMN_MAJOR` / `SERPENTINE`。
3. 发 `pattern dot`，确认逻辑 (0,0) 在左上；`dot2` 确认 (7,7) 在右下。
4. 发 `pattern slots`，确认 1/2/3/4 槽四种布局。
5. 发 `pattern off`，回到守护进程的正常显示。

## 5. 已验证

- 2026-12-10，实板（COM9）：
  - `pattern corners`：左上红、右上绿、左下蓝、右下白；
  - `pattern slots`：1 槽中心 4×4 → 2 槽对角 → 3 槽上 1 下 2 → 4 槽 2×2；
  - 守护进程 4 个 Agent 同时 busy：左上青、右上薄荷绿、左下橙、右下蓝，
    每块 3×3、缝隙 2 像素；
  - `status.pos` 分别为 `[2,2]`、`[0,0]/[5,5]`、`[2,0]/[0,5]/[5,5]`、
    `[0,0]/[5,0]/[0,5]/[5,5]`；
  - 默认亮度 40 下连续运行约 1 小时正常；未测灯板温度，长期运行请自行观察。

> 仍未验证：长时间（数天）运行；换不同批次的灯珠可能需要重做第 4 节校准。
