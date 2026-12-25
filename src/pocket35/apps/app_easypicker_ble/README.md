# EasyPicker BLE（Pocket35 模拟器）

在 Pocket35 上模拟 EasyPicker 夹爪的 BLE 外设，用来和 EasyPicker Twin 上位机（macOS / Windows）联调。
协议实现依据 `EasyPicker/docs/gripper-protocol.md` 第 1–9 节。

## 用法

1. Pocket35 启动后在 Launcher 里打开 **EasyPicker** 应用，屏幕显示 BLE PIN `123456`、广播名和 MAC。
2. 上位机扫描并连接 `EasyPicker-XXXXXX`，在 PIN 输入框填 `123456` 解锁。
3. 解锁后可下发标定 `!CAL` → `!START` → `>50` / `#GRIP` / `#RELEASE`，或改参数 `#PARAM`、`#LED`、`#STREAM` 等。
4. 点屏幕底部 `EXIT` 退出应用，停止广播并断开连接。

## 行为要点

- 广播名 `EasyPicker-<蓝牙 MAC 后 3 字节>`，MAC 取自 ESP32 eFuse；单连接，断开后自动重新广播。
- 新连接默认锁定；PIN 固定为 `123456`（未做 NVS 持久化）。
- 首启未标定：`state=0 disabled`、`block=notCalibrated`、灯语 `setup`；`!CAL` 约 0.9 s 后异步回 `Homed ok 210.0 0.0 210.0`，仍需 `!START` 才使能。
- 夹爪运动为模拟：`>P` / `#GRIP` / `#RELEASE` 按速度参数计算时长，完成后异步回 `ok pos ...` / `ok contact ...`。
- 姿态帧来自板载 QMI8658（无 IMU 时输出缓慢摆动）；状态帧温度/母线为模拟值。
- LED 帧（77 B）仅在协商 MTU ≥ 80 时发送，包含 `idle/moving/holding/fault/setup/standby/blocked/manual` 灯语与 `led/ledma/ledoff/ledrev`。
- 桌面模拟器（`sim/`）构建下没有 BLE，应用可打开但显示 `BLE OFF`。

## 代码结构

- `easypicker_sim.*`：纯 C++ 协议状态机（指令解析、运动模拟、遥测/灯环帧），与硬件无关，可在主机上单测。
- `easypicker_ble.*`：NimBLE 外设封装（服务/4 个特征/广播/通知分段），非 ESP 平台为空实现。
- `app_easypicker_ble.*`：Mooncake 应用（屏幕 UI、触控、IMU 采样、遥测调度）。