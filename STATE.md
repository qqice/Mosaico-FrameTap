# Mosaico-FrameTap · Orca 状态卡

## 1. 项目目标与技术栈
- 将 ESP-Mosaico V1.0 做成 DJI Osmo Pocket 3 的独立触摸遥控器；BLE 建立会话，随后加入相机 2.4 GHz SoftAP，经 UDP 控制。
- `esp32s31` + ESP-IDF `release/v6.2`（`v6.2-dev-4256-g528030656a8`）/ FreeRTOS / LVGL；C/C++ 固件，OpenH264 软件解码。不依赖 ROCK 4D/Linux。

## 2. 核心模块地图
- `firmware/esp_mosaico/main/`：启动、板级驱动、BLE/STA、单 UDP writer、触摸/IMU、LVGL 和预览任务。
- `firmware/esp_mosaico/components/oft_protocol/`：DUML/CRC/重组、UDP 帧、Pocket 3 类型化命令、输入安全与状态逻辑。
- `firmware/esp_mosaico/components/oft_protocol/test/`：由应用链接并在 MCU 上执行的 Unity 用例与脱敏夹具。
- `firmware/esp_mosaico/components/oft_openh264/`：固定版本解码器子模块及 ESP 适配。
- `firmware/esp_mosaico/components/oft_sensors/`：BMM150 传感器依赖；BMI270 从组件注册表解析。
- `firmware/esp_mosaico/{dependencies.lock,sdkconfig.defaults,partitions.csv}`：组件锁、可再生的构建默认值和目标分区布局。
- `scripts/mosaico.sh` / `scripts/mosaico.ps1`：受限构建；Windows 的烧录入口仅写 factory 应用。串口诊断与安全边界见 `docs/`。

## 3. 当前已完成进度
- 已完成 P0/P1 全部清理及 IDF 6.2 迁移（`00925d6..ef8a89c`）：`e8414a5` 隔离开机 Unity 与 USB CDC 背压，`f3166c9` 开启 `CONFIG_SPIRAM_XIP_FROM_PSRAM=y` 规避原厂 6.1.0 bootloader `PMA7` 回归，`ef8a89c` 将 LVGL 条带改为 480×32（30,720 B < 32 KiB SPI2 SCT 阈值）。
- `9e94b8b` 将 `oft_udp`、`oft_motion`、`oft_touch`、`taskLVGL` 任务栈锁定至 HP SRAM（规避 IDF 6.2 默认栈回落 LP RAM 降速），并切换 `CONFIG_TINYUSB_MODE_SLAVE=y` 规避 DWC2 DMA 模式 EP0 风险。
- `97a7057`（预览独立提交）将 `oft_video.cpp` 中 `oft_decode`（24 KiB）与 `oft_assemble`（12 KiB）任务栈锁定 HP SRAM，不改核绑定、优先级或 FRESH 策略。
- 保留 FRESH 预览策略、类型化控制、250 ms 输入 watchdog、释放/取消停止、有界队列与单 writer；无线断开不能保证停止包送达。

## 4. 本轮板端验收（据验收记录）
- `ESP32-S31 rev v0.0`，MAC `30:ed:a0:f4:0b:f8`；仅向 factory 应用区 `0x20000` 烧录 `97a7057`（2,063,456 B），未动原厂 bootloader、分区表、NVS 或 NAND。
- 启动 `loop_ready=4146 ms`，LVGL `render_last_us=9.58 ms`；开机 Unity `78/0/0`，实时 `--selftest` 返回 `pass`（退出码 0）；`OFT_MEMORY` 实测 `main/lvgl/touch/motion/udp` 栈基址均在 `0x2f...` HP SRAM，`hp_dma_free=77,319 B`、`hp_dma_largest=69,632 B`。
- IMU、双磁力计（已实测左右与空载三态真值）、电量计和 BLE 正常；先前已目视确认屏幕丝滑点亮与触摸正常，本轮 `97a7057` 未重复连接 Pocket 3 实机推流或控机联调（历史相机验收见 `docs/development.md`）。

## 5. 最小验证命令
- macmini 使用 EIM 环境 `release-v6.2`；复现时固定 SDK 提交 `528030656a8b10decb096b811a1bdd5ddc1eb4dd`。
- 全新 worktree 先运行 `git submodule update --init --recursive`，激活匹配的 EIM 环境。
- macOS 仓库根目录依次运行（Windows 对应使用 `mosaico.ps1`；外层 Ninja 2 作业、内层 bootloader 1 作业）：

  ```sh
  ./scripts/mosaico.sh configure
  ./scripts/mosaico.sh build
  ```

- 构建输出为 `artifacts/mosaico/build/mosaico_frametap.bin`；配置要求分区表 0x9000、factory 0x20000、TCP/IP 与 UDP 邮箱 64/64、Octal PSRAM 200 MHz、应用 rollback 关闭。
- P0/P1 与 CDC 阶段的离线验证见 `ef8a89c:STATE.md`；不将主机测试计入 MCU 或相机验收。

## 6. 已知限制与维护边界
- `.worktreeinclude` 留空：不复制生成的 `sdkconfig`、`managed_components/` 或 `artifacts/`；每台执行主机自行激活对应 SDK。见 `docs/build.md`。
- 代码保留 3 s CDC 枚举窗口；`board_ready` / `ui_ready` 是板级调用返回的记录，不替代实屏观察。
- 预览和 UI/控制分开维护。初次配对、全格式实际成片及电量计全放电精度仍未完整覆盖。
- 板端验证须由当前板主授权并核验 USB/芯片/分区；不得做全量擦写，电量 RAM 校正只针对已确认的 65 mAh 电池。
