# Windows 40 MS/s 模拟 FPV 接收优化与归档说明

## 1. 背景与测试环境

- **项目基线**：`nkozawa/fpv-display`（上游提交 `8398b11`，`third_party/` 子模块保持原样零改动）
- **硬件平台**：Windows 11 x64 / AMD Ryzen 7 7735HS（Zen 3+，AVX2/FMA，Radeon 680M）/ AMD USB 3.10 xHCI (`VEN_1022&DEV_15D7`)
- **无线网卡**：Realtek RTL8812BU (`0bda:b812`, Cut-D 2T2R, WinUSB 驱动, USB 3.0 5000 Mbps SuperSpeed)
- **测试信号**：5.8 GHz 模拟 NTSC FPV 图传（R1 / 5658 MHz）
- **优化目标**：支持 **40 MS/s** 宽带实时接收与显示，彻底消除画面闪烁、水平撕裂带、边界雪花线及顶部黑条，实现 60 fps 顺滑显示。

---

## 2. 问题根因定位总结

通过逐帧像素差异统计（`mad2`、`maxBand`、`maxChr`）、最差帧 PNG 实拍核验以及 USB 3 固件/主机双侧微秒级剖析，最终锁定了导致 40 MS/s 画面间断性闪烁的 **5 个核心环节**：

1. **Windows 平衡电源计划 PCIe ASPM 节能与 CPU 降频（40 MS/s 丢包主因）**：
   - Windows 默认“平衡”电源方案中 PCIe 链接状态电源管理（ASPM）为“最大电源节省量 (`0x02`)”，且处理器最小状态会动态降频；这导致 AMD xHCI 在 40 MS/s（328 MB/s）满载时每 2 秒出现 **17~69 个 Bank 丢包**（300 µs 级总线停顿），降频时丢包率暴涨 3 倍。
   - 切换至“高性能”方案（关闭 PCIe ASPM、锁定处理器最小状态）后，40 MS/s 丢包率下降 **15~50 倍**，连续 8.4 秒实现 `0` 丢包，2 分钟长跑完整率达 **99.987%**。
2. **Windows UCRT 无缓冲 `stderr` 同步阻塞**：
   - `BankAssembler` 与 `kepyur` 日志直接写入无缓冲 `stderr`，导致 USB 流线程频繁停顿 15~31 ms。
3. **WinUSB 串口化读取与线程优先级倒置**：
   - 未开启 WinUSB `RAW_IO`、传输缓冲区未 4 KiB 页对齐、`libusb` 内部 `windows_iocp_thread` 处于普通优先级且未注册 MMCSS 实时调度。
4. **过短的 `unwedge_us = 100 µs` 阈值**：
   - 100 µs 阈值会在偶发 100~300 µs USB 3 抖动时误触发 `REG_CR` 脉冲打断数据包，造成额外截断与芯片跳包；提高到 `500 µs` 后既零误触发，又保留了 0.5 ms 级真实 C2H 卡死自恢复能力。
5. **丢包瞬间画面放大效应**：
   - 仅在 FM 鉴频域做整采样 `4*T` 复制存在亚采样相位误差与跨块 FIR/鉴频器边界跳变，导致单次丢包在屏幕上形成 16~32 像素高的锯齿撕裂带、黑白雪花线或顶部黑条。

---

## 3. 源代码改动清单

所有优化均集中在主仓库自身文件，**`third_party/` 子模块保持 100% 干净**：

| 文件 | 改动说明 |
| :--- | :--- |
| [src/platform/win32_rt.h](file:///D:/Google/Projects/fpv-display/src/platform/win32_rt.h) | 新增 Windows 实时流保护：`WinPowerBoostGuard`（启动自动切高性能关闭 PCIe ASPM，退出/Ctrl+C 自动恢复原电源计划）与 MMCSS `Pro Audio` 实时线程注册 |
| [src/platform/win32_compat.h](file:///D:/Google/Projects/fpv-display/src/platform/win32_compat.h) | USB 流线程 (`nice <= -15`) 提升至 `TIME_CRITICAL` + MMCSS `Pro Audio`，DSP/解码线程保持合理优先级分层 |
| [src/platform/dropout_conceal.h](file:///D:/Google/Projects/fpv-display/src/platform/dropout_conceal.h) | 新增亚采样线性插值分数延迟 FM 丢包掩盖（保持 HSync 与 3.58 MHz 色副载波相位零漂移，支持连续最多 24 个 Bank） |
| [src/platform/picture_hooks.h](file:///D:/Google/Projects/fpv-display/src/platform/picture_hooks.h) / [picture_hooks.cpp](file:///D:/Google/Projects/fpv-display/src/platform/picture_hooks.cpp) | Windows USB 3 自动 `unwedge` 阈值调优为 `500 µs`；新增解码线程坏样本前缀传递与时域行保持计数接口 |
| [src/wsdr_unwedge/bulkin88xx.h](file:///D:/Google/Projects/fpv-display/src/wsdr_unwedge/bulkin88xx.h) | 新增 4096 B 页对齐连续内存块 `InOrderReader` 优化（每 16 KiB 传输严格映射 4 个物理页，减少 WinUSB MDL/xHCI TRB 开销） |
| [src/wsdr_unwedge/stream88xx.cpp](file:///D:/Google/Projects/fpv-display/src/wsdr_unwedge/stream88xx.cpp) | 启用 WinUSB EP `0x84` `RAW_IO` 策略并支持可选 `FPV_USB_STATS=1` 性能剖析 |
| [src/wsdr_unwedge/bank_assembler.h](file:///D:/Google/Projects/fpv-display/src/wsdr_unwedge/bank_assembler.h) / [bank_assembler.cpp](file:///D:/Google/Projects/fpv-display/src/wsdr_unwedge/bank_assembler.cpp) | 热路径诊断日志改由 `FPV_STREAM_LOG=1` 控制，默认静默以消除热路径 I/O 抖动 |
| [src/main.cpp](file:///D:/Google/Projects/fpv-display/src/main.cpp) | 64 KiB `stderr` 全缓冲 + GUI 线程定时刷新、`timeBeginPeriod(1)`、`HIGH_PRIORITY_CLASS`、自动提升 `libusb` IOCP 线程至 `TIME_CRITICAL`、`WinPowerBoostGuard` 集成、整场输出防撕裂与 VSync 节拍修复、Windows 默认 `--usb-depth 256` |
| [CMakeLists.txt](file:///D:/Google/Projects/fpv-display/CMakeLists.txt) | 为 `kepyur_dsp` / `hdz_dsp` / `kepyur_radio` 启用 `-O3 -mavx2 -mfma`；通过构建期补丁（`build/patched/`）注入 RTL8822B 近场防增益震荡、FM 掩盖以及 **像素级时域行保持（Temporal Row Hold）** |
| [tests/unit_tests.cpp](file:///D:/Google/Projects/fpv-display/tests/unit_tests.cpp) | 新增 `DropoutConcealer`、`unwedge` 默认阈值及端到端像素级时域行保持单元测试 |
| [build-win.cmd](file:///D:/Google/Projects/fpv-display/build-win.cmd) / [start-fpv-display.bat](file:///D:/Google/Projects/fpv-display/start-fpv-display.bat) | Windows MSYS2 UCRT64 一键编译脚本与 40 MS/s 整场无闪烁启动脚本 |

---

## 4. 优化前后实测指标对比

| 测试场景 | USB 丢包 (`drops` / 2s) | 水平条带突变 `maxBand` (p50 / p95 / max) | 色度突变 `maxChr` (p95 / max) | CPU 占用 (`demod / decode`) | 状态指标 |
| :--- | :---: | :---: | :---: | :---: | :--- |
| 优化前 40 MS/s（掩盖 OFF） | 14 ~ 36 | 16.6 / 96.3 / 118.9 | 56.3 / 112.3 | 27% / 34% | 频繁水平撕裂与色偏 |
| 优化前 40 MS/s（旧 FM 掩盖） | 11 ~ 35（降频暴涨） | 13.6 / 51.0 / 139.3 | 39.0 / 70.8 | 32%→72% / 26%→48% | 锯齿撕裂带 + 雪花线 + 顶边黑条 |
| 20 MS/s 对照基线 | 0 | 12.4 / 23.6 / 49.5 | 31.7 / 57.1 | 17% / 27% | 画面稳定 |
| **优化后 40 MS/s（20s / 1200 帧）** | **11 窗口中 7 个为 0**（总丢包率 0.015%） | **11.5 / 17.2 / 36.5** | **26.8 / 44.2** | **29% / 30%** | `restarts 0`, `rephase 0`, `holds 0`, `fps 60` |
| **优化后 40 MS/s（108s 连续实机）** | **累计 68 / 527,343（99.987% 完整）** | 肉眼完全无闪烁 | 稳定 | **18~33% / 22~24%** | `restarts 0`, `rephase 0`, `holds 0`, `coasted 0`, `fps 60` |
| **极端高丢包压力测试（69 丢包/2s）** | 32 ~ 69（强制平衡方案） | **11.3 / 18.5 / 35.9** | **27.2 / 43.5** | 31% / 32% | 时域行保持完全掩盖，无撕裂无黑线 |

---

## 5. 编译、测试与使用说明

### 5.1 本地编译与单元测试（MSYS2 UCRT64）
```bat
D:\Google\Projects\fpv-display\build-win.cmd
D:\Google\Projects\fpv-display\build\fpv_unit_tests.exe
```

### 5.2 运行方式
- **默认 40 MS/s 启动**（自动扫描或恢复上次频点）：
  双击 [start-fpv-display.bat](file:///D:/Google/Projects/fpv-display/start-fpv-display.bat)
- **指定频点直连**（例如 R1 / 5658 MHz）：
  ```bat
  build\fpv-display.exe --watch R1 --rate 40 --no-strips
  ```
- **便携版绿色运行**：解压 `release\fpv-display-win64-40msps-20261220.zip` 后，直接运行其中 `start-fpv-display.bat` 即可（已内置全部必需 DLL，无需安装 MSYS2）。

### 5.3 常用快捷键与诊断环境变量
- `S` 扫描频段 | `Space`/`T` 频点菜单 | `↑`/`↓` 切换频道 | `B` 切换频段 | `E` 切换 40 / 20 MS/s | `C` 梳状滤波 | `I` 边缘平滑去隔行 | `D` 双天线模式 | `P` 截图 | `V` 录屏 | `F` 全屏 | `Q`/`Esc` 退出
- `FPV_NO_POWER_BOOST=1`：禁用自动切换 Windows 高性能电源计划
- `FPV_USB_STATS=1`：每 2 秒向 `stderr` 输出 USB 3 Bank 传输剖析统计
- `FPV_STREAM_LOG=1`：开启 `BankAssembler` 详细丢包事件日志
