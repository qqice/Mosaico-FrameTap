# Mosaico-FrameTap · Orca 状态卡

## 1. 项目目标与技术栈
- 将 ESP-Mosaico V1.0 做成 DJI Osmo Pocket 3 的独立触摸遥控器；BLE 建立会话，随后加入相机 2.4 GHz SoftAP，经 UDP 控制。
- ESP32-S31 + 固定 ESP-IDF 6.1 preview / FreeRTOS / LVGL；C/C++ 固件，OpenH264 软件解码。不依赖 ROCK 4D/Linux。

## 2. 核心模块地图
- `firmware/esp_mosaico/main/`：启动、板级驱动、BLE/STA、单 UDP writer、触摸/IMU、LVGL 和预览任务。
- `firmware/esp_mosaico/components/oft_protocol/`：DUML/CRC/重组、UDP 帧、Pocket 3 类型化命令、输入安全与状态逻辑。
- `firmware/esp_mosaico/components/oft_protocol/test/`：由应用链接并在 MCU 上执行的 Unity 用例与脱敏夹具。
- `firmware/esp_mosaico/components/oft_openh264/`：固定版本解码器子模块及 ESP 适配。
- `firmware/esp_mosaico/components/oft_sensors/`：BMM150 传感器依赖；BMI270 从组件注册表解析。
- `firmware/esp_mosaico/{dependencies.lock,sdkconfig.defaults,partitions.csv}`：组件锁、可再生的构建默认值和目标分区布局。
- `scripts/mosaico.ps1` / `scripts/mosaico-serial.py`：受限构建、应用分区烧录入口与串口诊断；安全边界见 `docs/`。

## 3. 当前已完成进度
- 迁移前 `git log -10` 只有 `4ffa04e`：从原 OpenFrameTap 抽取独立固件，保留依赖锁、许可证和脱敏测试。
- 源码已有设备选择/重连、摇杆、相对头追、回中/翻转、实体拍摄键、规格/变焦、状态与 HEAD 模式低帧率预览。
- 250 ms 输入 watchdog、释放/取消停止、有界队列与单 writer 已有实现；无线断开不能保证停止包送达。
- 78 项 MCU 通过及实机动作来自历史验收（见 `docs/development.md`），不是本轮复测。

## 4. 最小验证命令
- 全新 Worktree 先运行 `git submodule update --init --recursive`；本轮现有 checkout 已检出锁定 OpenH264 子模块。
- 仓库根目录 PowerShell 依次执行（前一步成功才继续，包装器把编译并行限制为 2）：

  ```powershell
  ./scripts/mosaico.ps1 configure
  ./scripts/mosaico.ps1 build
  ```

- 改名前基线（2026-12-04）实跑：`configure` 和 `build` 均退出 0，生成 2,327,248 字节的应用镜像；编译有警告，无失败。改名后的镜像名为 `mosaico_frametap.bin`，本轮未重建。
- 证据：`artifacts/mosaico/logs/` 下的 `20261204-230652-configure.txt`、`20261204-230812-build.txt`（本地忽略，不随 Worktree 复制）。
- 本轮未连接/操作相机、未烧录、未运行 MCU Unity；编译检查不等于板端或实机验收。

## 5. 已知坑点与当前阻塞项
- Orca 新 Worktree 从包含本状态卡提交的本地 `main` 起步；远端引用未同步时不包含本次交接。
- `.worktreeinclude` 留空：常规构建不读 `.env` 或本地私有配置；不复制生成的 `sdkconfig`、`managed_components/` 或 `artifacts/`。
- 每台执行主机自行准备匹配的 ESP-IDF 6.1 preview/EIM、Python 和工具链；默认路径见 `docs/build.md`。首次需可取得子模块及锁定的 Espressif 组件。不启用实验 `OFT_*` 参数。
- FRESH 预览策略冻结，预览和 UI/控制分开维护。初次配对、全格式实际成片及电量计全放电精度仍未完整覆盖。
- 板端验证须由当前板主授权并核验 USB/芯片/分区；不得做全量擦写，电量 RAM 校正只针对已确认的 65 mAh 电池。
