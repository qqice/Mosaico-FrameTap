# Mosaico-FrameTap · Orca 状态卡

## 1. 项目目标与技术栈
- 将 ESP-Mosaico V1.0 做成 DJI Osmo Pocket 3 的独立触摸遥控器；BLE 建立会话，随后加入相机 2.4 GHz SoftAP，经 UDP 控制。
- `esp32s31` + ESP-IDF `release/v6.2` / FreeRTOS / LVGL；C/C++ 固件，OpenH264 软件解码。不依赖 ROCK 4D/Linux。

## 2. 核心模块地图
- `firmware/esp_mosaico/main/`：启动、板级驱动、BLE/STA、单 UDP writer、触摸/IMU、LVGL 和预览任务。
- `firmware/esp_mosaico/components/oft_protocol/`：DUML/CRC/重组、UDP 帧、Pocket 3 类型化命令、输入安全与状态逻辑。
- `firmware/esp_mosaico/components/oft_protocol/test/`：由应用链接并在 MCU 上执行的 Unity 用例与脱敏夹具。
- `firmware/esp_mosaico/components/oft_openh264/`：固定版本解码器子模块及 ESP 适配。
- `firmware/esp_mosaico/components/oft_sensors/`：BMM150 传感器依赖；BMI270 从组件注册表解析。
- `firmware/esp_mosaico/{dependencies.lock,sdkconfig.defaults,partitions.csv}`：组件锁、可再生的构建默认值和目标分区布局。
- `scripts/mosaico.sh` / `scripts/mosaico.ps1`：受限构建；Windows 的烧录入口仅写 factory 应用。串口诊断与安全边界见 `docs/`。

## 3. 当前已完成进度
- macmini 本地 `main` 已从 P1-A `536a23a` 快进到 P1-B `7840ebe`，工作树干净，未推送。
- P1-A（#07/#08/#09/#10/#19、`main.c` 的 #12）：Unity 测试源与显式调用共用清单，保留无线启动门控；CDC 每行精确匹配有界命令表。
- `--selftest` 只接受本次请求标记，失败、忽略、拒绝或超时均非零；旧 `OFT_PROTOCOL` 周期字段不变。指导模式以枚举派生的 `OFT_UDP_STATUS state=fault` 判错。
- `--enter-download` 仅请求恢复，断连或未验证 ROM 都非零，仍须重新核验芯片与端口。预览 BMP 和样本 H.264 共用限时、限长、去重、SHA-256 与独占写盘接收器。
- P1-B（#11–#15/#17–#18）：移除 UDP MOCK/probe 发送路径，CDC probe 恒拒绝，旧诊断输出字段兼容；真实 priming/ACK、手势、软限位及 stop 保留。
- UDP 单次校验报头与会话；直解 DUML、媒体、trailer 各自分流。profile/settings/registration 共用发送骨架，保留 typed policy、ACK 关联与写前状态复核。
- 电量计首次 backup 只派生一次目标，配置前拒绝不抹掉已验证状态；journal、备份、读回、回滚、65 mAh 与静充恢复规则不变。触摸 shadow 到期只走一次结束采样，连接提示每次刷新只写一次。
- OpenH264 保持 gitlink `652bdb7`、许可证、上游 picture reserve、PSRAM 分配适配；默认无阶段探针及布局日志，`OFT_H264_BENCH=1` 显式启用探针与可选 CABAC/IRAM 变体。
- P1-C（#16），基于 `7840ebe` 的独立提交 `Remove unreachable preview branches (#16)`（`qqice/p1c-preview-cleanup`）：仅删恒真 `sparse` 的死路径与同一 UDP 快照的重复故障分支。FRESH、补帧退避、双 128 项队列、核 1 解码/组装优先级和任务结构不变。
- 源码已有设备选择/重连、摇杆、相对头追、回中/翻转、实体拍摄键、规格/变焦、状态与 HEAD 模式低帧率预览。
- 250 ms 输入 watchdog、释放/取消停止、有界队列与单 writer 已有实现；无线断开不能保证停止包送达。
- 78 项 MCU 通过及实机动作来自历史验收（见 `docs/development.md`），不是本轮复测。

## 4. 最小验证命令
- macmini：EIM 0.23.0 安装名 `release-v6.2`；`IDF_PATH=/Users/qqice/.espressif/release-v6.2/esp-idf`，`idf.py --version` 为 `ESP-IDF v6.2-dev-4256-g528030656a8`。
- SDK 提交 `528030656a8b10decb096b811a1bdd5ddc1eb4dd`；Python 3.13.5：`/Users/qqice/.espressif/tools/python/release-v6.2/venv/bin/python`；`pip check` 无问题。
- 全新 worktree 先运行 `git submodule update --init --recursive`，激活匹配的 EIM 环境。
- macOS 仓库根目录依次运行（Windows 对应使用 `mosaico.ps1`；外层 Ninja 2 作业、内层 bootloader 1 作业）：

  ```sh
  ./scripts/mosaico.sh configure
  ./scripts/mosaico.sh build
  ```

- P1-A macmini：`configure` / `build` 均退出 0；`artifacts/mosaico/build/mosaico_frametap.bin` 为 2,062,512 字节（0x1f78b0）。
- P1-A `python3 -m py_compile` 通过；`python3 -m unittest discover -s scripts -v` 通过 13 项离线脚本测试。
- P1-B macmini：默认 `configure` / `build` 退出 0，`mosaico_frametap.bin` 为 2,059,392 字节（相对 P1-A −3,120）。
- 链接 map 对比 P1-A：全局静态 DIRAM −680 B，OpenH264 flash −518 B、静态 DIRAM 无变化；内部池保留 98,304 B，运行时堆/PSRAM 余量未实测。
- Bench 配置：无显式开关的 IRAM 变体按预期拒绝；独立 opt-in 的双 IRAM、CABAC32 compact 配置均成功生成预期编译图，未编译或上板运行这些变体。
- P1-B `python3 -m unittest discover -s scripts -p 'test_*.py'` 13/13；原 Wi-Fi/Profile Unity 夹具使用真实 codec 在主机 ASan/UBSan 下 12/12（非 MCU 执行）。
- P0 镜像 2,063,392 字节（0x1f7c20），当时离线 image-info 检查 ESP32-S31、校验和及镜像哈希有效。
- 生成配置：分区表 0x9000、factory 0x20000（应用参数唯一写入地址）、TCP/IP/UDP 邮箱 64/64、Octal PSRAM 200 MHz、rollback 关闭；单独配置将 UDP 邮箱改为 63 时按预期拒绝。
- 依赖管理器重解算：`dependencies.lock` 仅 IDF 6.1.0 → 6.2.0；组件版本和哈希不变。不需要 BMI270、OpenH264 或 lwIP 兼容补丁；未改 `oft_video.cpp` 或 SDK 源码。
- 6.2 将内部/DMA 池保留移到 `PRE_APP_MAIN` 优先级 110：在启动栈堆回收（100）后、任务 watchdog 初始化（120）前，保留 98304 字节；实际运行内存余量待板端验证。
- 6.2 的 `BOOTLOADER_APP_ROLLBACK` 默认开（旧 `…_ENABLE` 变为应用自行确认模式别名），本项目显式关闭；只有 factory 应用，保留原厂 bootloader/otadata，不写新 bootloader。
- 私有证据均在 `artifacts/mosaico/`：P1-A `p1a-{configure,build}.log`；P0 `eim-release-v6.2-{github,env}.log`、`idf62-{configure,build,guard-negative}.log`。
- P1-B 私有证据：`p1b-{configure,build,unittest,wifi-host,size-diff,size-archives,bench-*}.log`。
- P1-C macmini `release/v6.2`：`configure` / `build` 退出 0，脚本 unittest 13/13。镜像 `artifacts/mosaico/build/mosaico_frametap.bin` 为 2,059,040 字节，SHA-256 `941b459fc3882b2936502a90f20de7e82a35810d31c74fbc881b68003b785bdd`；证据 `artifacts/mosaico/logs/p1c-{configure,build,unittest}.log`。
- P1-C 尚待 macmini 本机应用分区烧录、板端 Unity 和相机实机验收；本轮未操作串口或硬件，未运行 Windows 包装器。

## 5. 已知坑点与当前阻塞项
- `.worktreeinclude` 留空：不复制生成的 `sdkconfig`、`managed_components/` 或 `artifacts/`；每台执行主机自行激活对应 SDK。见 `docs/build.md`。
- FRESH 预览策略冻结，预览和 UI/控制分开维护。初次配对、全格式实际成片及电量计全放电精度仍未完整覆盖。
- 板端验证须由当前板主授权并核验 USB/芯片/分区；不得做全量擦写，电量 RAM 校正只针对已确认的 65 mAh 电池。
