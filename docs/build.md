# 构建、烧录与恢复

## 环境

使用 ESP-IDF `release/v6.2`、目标 **esp32s31**、Git 和 CMake ≥ 3.22。
在 macOS / Windows 上先通过 EIM 安装 SDK 和对应工具，再激活这套环境。
若版本列表只有正式标签，可将分支的完整提交 ID 交给 EIM：

```sh
git ls-remote https://github.com/espressif/esp-idf.git refs/heads/release/v6.2
eim install -i "<40位提交ID>" --version-name release-v6.2 -t esp32s31
eim shell release-v6.2
```

复现已验收基线时使用 `STATE.md` 记录的 SDK 提交，而非每次追踪分支最新提交。
从仓库根目录执行：

```sh
git submodule update --init --recursive
./scripts/mosaico.sh configure
./scripts/mosaico.sh build
```

Windows / PowerShell（同样先初始化子模块）：

```powershell
./scripts/mosaico.ps1 configure
./scripts/mosaico.ps1 build
```

脚本使用当前激活的 `IDF_PATH` 和 SDK 对应的 Python 环境。
Windows 也可在已准备匹配工具链的 shell 中同时指定 `-IdfPath` 和
`-PythonPath`；与当前激活环境冲突时先换用干净 shell，而非混用 SDK 或 Python。
包装器仅在 SDK 将 esp32s31 列为 preview 时使用 `--preview`；6.2 不需要。
不要以 esp32s3 替代，也不要修改 SDK 源码。注意保留依赖锁、
`sdkconfig.defaults` 和子模块版本，不启用 `OFT_CABAC32` 等实验选项。

每个 worktree 独立使用 `artifacts/mosaico/build/`，生成的 sdkconfig 也在其中。
切换 SDK 后先运行 `configure`，它会清理并重新配置该构建目录。
包装器限制外层 Ninja 为 2 作业、内层 bootloader 为 1。CMake 在配置时检查实际
Kconfig 和分区表：表偏移 0x9000、factory 位于 0x20000、lwIP/UDP 邮箱 64/64、
Octal PSRAM 200 MHz（内部 RAM 保留 96 KiB），不启用 OTA app rollback。
`otadata` 仅保留原布局；没有 OTA 应用槽，随本构建生成的 bootloader 不用于刷机。

## 烧录边界：不是通用全量安装器

当前分区表来自实测 Mosaico V1.0，表位于 **0x9000**，
应用位于 **0x20000**，容量 **0x680000**。包装脚本只写应用：
保留 bootloader、分区表、NVS、PHY、其他 NOR 分区及 SPI NAND。

只在当前板主明确授权后操作硬件；新设备即使同名也必须先核对芯片、分区布局和安全配置。
不要直接运行默认 `idf.py flash`、全片擦除或 NVS / NAND 擦除。
没有兼容工厂布局时，应单独制定安装方案，而不是强写相同地址。

手动进入下载模式后，先运行：

```powershell
./scripts/mosaico.ps1 chip
./scripts/mosaico.ps1 partition-scan
```

`partition-info` 是 `partition-scan` 的兼容别名。后者只读取闪存前缀并保存在忽略的 artifacts 中；
已有同名证据时拒绝覆盖。检查输出与
`firmware/esp_mosaico/partitions.csv` 一致后，才执行：

```powershell
./scripts/mosaico.ps1 flash
```

每次重新枚举串口，不要把 COM11 / COM12 当成固定配置。
多个 Espressif 设备连接时必须明确指定 `-Port` 并核对实体设备。
esptool 的芯片核验、烧录摘要与哈希结果应保留。

## 日志与恢复

```powershell
& (Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe') scripts/mosaico-serial.py --seconds 30
```

普通无动作参数只记录日志；部分其他参数会启动相机控制、修改设置或电量计，
不是只读选项。不要将开发诊断参数当作初次启动流程。

已运行本固件时可显式请求 1200-baud USB CDC 下载恢复：

```powershell
& (Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts\python.exe') scripts/mosaico-serial.py --enter-download --seconds 15
```

该操作会中断应用。先停止相机控制并断开会话；若 USB 无响应，使用开发板
BOOT / 电源下载流程。重新核验芯片和端口后再刷写，不执行 eFuse、
加密或安全启动变更。

Mosaico-FrameTap 应用镜像名为 `mosaico_frametap.bin`。构建产物、ELF / BIN / map、串口日志与诊断数据位于 `artifacts/mosaico/`，
默认不提交。此仓库未附带可直接发布的固件二进制包。

本地仓库改名或移动后，旧 CMake 缓存仍引用原路径。下次构建前先将旧
`artifacts/mosaico/build/` 移到私有归档位置，再运行 `configure` 和 `build`；日志可以保留。
