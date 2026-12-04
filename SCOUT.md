firmware/esp_mosaico/components/oft_protocol/test/CMakeLists.txt:1 | 测试入口易漂移 | 这个组件测试清单只注册 `test_duml.c`，而常规固件在 `main/CMakeLists.txt` 另列八个测试源文件并由 `test_duml.c` 手工汇总用例。
firmware/esp_mosaico/main/main.c:125 | 重复分发逻辑 | 串口命令逐条重复检查 `discard_command` 和命令字符串，新增诊断时还需手动对齐主机脚本的选项映射。
scripts/mosaico-serial.py:70 | 验证退出码不反映结果 | `--selftest` 只发送请求并采集日志，未把固件拒绝、Unity 失败或没有结果转换为非零退出。
scripts/mosaico-preview-dump.py:23 | 重复实现 | 与 `mosaico-sample-dump.py` 各自实现同样的分块接收、限长、去重和哈希校验，修改串口传输规则时要同步两份。
scripts/mosaico.ps1:73 | 分区布局假设过时 | `partition-info` 的硬编码读址与当前 `sdkconfig.defaults` 中的分区表偏移不一致，使用旧入口会读到错误位置。
