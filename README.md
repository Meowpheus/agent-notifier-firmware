# Agent Notifier 固件

Agent Notifier 状态灯的设备端固件（ESP-IDF）。宿主机 `notifierd` 通过 BLE 发来
`frame` 命令，固件按槽位状态机渲染灯效，并用 `hello` / `status` 把板型能力上报给宿主。

同一份源码支持两个构建目标：

| 构建参数 | 硬件 | 默认配置 | `hello` 能力 |
|---|---|---|---|
| `-Board matrix`（默认） | Waveshare ESP32-S3-Matrix，8×8 WS2812B（GPIO14） | RGB 顺序，4 槽，亮度上限 40/255 | `family=matrix`、`slots=4`、`pixels=64` |
| `-Board c3` | ESP32-C3 SuperMini 板载单颗 WS2812B（GPIO8） | GRB 顺序，1 槽，亮度上限 40/255 | `family=single`、`slots=1`、`pixels=1` |

固件不联网、不用 WiFi，只作为 BLE 从设备（NimBLE，广播名默认 `AgentNotifier`）。
宿主根据 `hello.slots` / `hello.pixels` / `family` 自动选择槽位布局，不需要在守护进程里
指定板型。

## 灯效与槽位

| 状态 | 灯效 | 含义 |
|---|---|---|
| `auth` | 急闪三下、停一拍 | 有工具在等你点“允许” |
| `ask` | 双闪 | Agent 在等你回答 |
| `busy` | 脉冲流动 | 有回合在跑 |
| `done` | 绿色渐强渐弱后暗色保持，15 s | 回合正常结束 |
| `error` | 红色双闪 | 回合失败 |
| `idle` | 暗呼吸 | Agent 连着但空闲 |
| `off` | 熄灭（保留位置） | 槽位保留但暂时黑 |

`done` 固定绿色、`error` 固定红色，其余状态使用该槽位收到的主题色。

- **matrix（4 槽）**：每槽 3×3，块间距 2 像素；只有一个有效槽位时居中显示 4×4。
  有效槽位 2 / 3 / 4 的布局见 [docs/matrix-layout.md](docs/matrix-layout.md)。
- **c3（单槽）**：只有一颗灯，由宿主把多个 Agent 折叠成优先级最高的一个状态。

## 目录

```
firmware/
  CMakeLists.txt           ESP-IDF 工程
  main/
    main.c                 槽位状态机、灯效、pattern、hello/status
    ble_link.c             BLE 广播、GATT 服务与协议解析
    matrix.c / matrix.h    8×8 画布与链序映射
    slot_layout.c / .h     1/2/3/4 槽矩形表
    ws2812.c / ws2812.h    RMT 输出（矩阵 64 px / C3 1 px 共用）
    notifier_config.h      板型身份与几何常量
    status_line.c / .h     状态汇总行
    Kconfig.projbuild      引脚、槽位数、颜色顺序、亮度等配置
  sdkconfig.defaults       ESP32-S3 矩阵默认配置
  sdkconfig.defaults.c3    ESP32-C3 SuperMini 默认配置
docs/
  ble-protocol.md          BLE 协议基线
  matrix-ble-protocol.md   4.x Matrix BLE 差异（hello/frame/status/pattern）
  matrix-layout.md         布局、映射、校准
  esp32-c3-supermini.md    ESP32-C3 单灯版：硬件、构建、协议、验证记录
  esp32-c3_supermini_2812_on_board/  C3 开发板资料与 Arduino BLE 示例
tools/
  build_firmware.ps1       ESP-IDF 编译脚本（matrix / c3）
  flash_firmware.ps1       esptool 烧录 + 可选串口监视
  matrix_probe.py          直连 BLE 的状态/pattern 自检工具
tests/
  test_c3_firmware.py      C3 构建默认值与工具参数的静态检查
```

## 构建

需要 ESP-IDF 5.4.1（S3 与 C3 均用同一套 IDF）、Windows PowerShell 和对应目标的
ESP-IDF Python 环境。脚本会调用 `activate.py` 生成激活脚本，不会修改用户 shell 配置。

```powershell
# ESP32-S3 矩阵（默认）
.\tools\build_firmware.ps1

# ESP32-C3 SuperMini 单灯
.\tools\build_firmware.ps1 -Board c3

# 其它选项：清理后重编 / 打开 menuconfig
.\tools\build_firmware.ps1 -Board c3 -Clean
.\tools\build_firmware.ps1 -Board c3 -Menuconfig
```

ESP-IDF 路径优先读环境变量 `IDF_PATH`、`IDF_PYTHON_ENV_PATH`，否则回退到
`%USERPROFILE%\esp\v5.4.1\esp-idf` 与
`%USERPROFILE%\.espressif\python_env\idf5.4_py3.11_env`。也可以用参数显式指定：

```powershell
.\tools\build_firmware.ps1 -IdfPath D:\esp\esp-idf -PythonEnv D:\esp\python_env\
```

产物在 `firmware/build/`（matrix）或 `firmware/build-c3/`（c3，独立配置
`sdkconfig.c3`，不会覆盖 S3 构建）。`sdkconfig` / `sdkconfig.c3` 与构建目录都是
本机生成物，已在 `.gitignore` 中忽略。

## 烧录

```powershell
# ESP32-S3 矩阵（默认 COM7，按实际串口改）
.\tools\flash_firmware.ps1 -Port COM9 -Monitor 8

# ESP32-C3 SuperMini（默认 COM10，芯片自带 USB Serial/JTAG）
.\tools\flash_firmware.ps1 -Board c3 -Port COM10 -Monitor 10

# 整片擦除后烧录
.\tools\flash_firmware.ps1 -Board c3 -Port COM10 -Erase
```

烧录脚本使用 ESP-IDF Python 环境里的 `esptool`，可用 `-PythonEnv` 指定该环境。
先停掉占用串口的监视器；守护进程使用 BLE 不占串口。烧完后板子会重启，守护进程
会自动重连并重发当前画面。

## 自检

先停掉占用 BLE 的 `notifierd`（或让它通过 IPC 转发），再直接驱动板子：

```powershell
python daemon\notifierd.py stop
python tools\matrix_probe.py status
python tools\matrix_probe.py "pattern corners"
python tools\matrix_probe.py "pattern slots"
python tools\matrix_probe.py "pattern red"
```

`pattern` 覆盖层 30 分钟后自动清除；`corners` 正常应为左上红、右上绿、左下蓝、
右下白。校准与 pattern 列表见 [docs/matrix-layout.md](docs/matrix-layout.md)。

静态测试：

```powershell
python -m unittest discover -s tests -p "test_*.py" -v
```

## 协议与硬件文档

- [BLE 协议基线](docs/ble-protocol.md)
- [Matrix 4.x BLE 协议差异](docs/matrix-ble-protocol.md)
- [矩阵布局与校准](docs/matrix-layout.md)
- [ESP32-C3 SuperMini 单灯版](docs/esp32-c3-supermini.md)

改引脚、槽位上限、颜色顺序、亮度：编辑
[firmware/main/Kconfig.projbuild](firmware/main/Kconfig.projbuild) 并重新构建；
板型身份与版本字符串在 [firmware/main/notifier_config.h](firmware/main/notifier_config.h)。
`firmware/sdkconfig` 是生成文件，不要手改；改默认值请改 `sdkconfig.defaults*`。

## 相关仓库

- 守护进程（IPC / BLE 客户端、主题、CLI、GUI）：<https://github.com/Meowpheus/agent-notifier-daemon>
- DeepSeek Harness 插件：<https://github.com/Meowpheus/agent-notifier-dsh>
