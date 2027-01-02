# WM / WinCE 通用工程方法论与借鉴落地指南

本文沉淀自同代复古 Windows Mobile / Windows CE 工程项目（以 `WMSSTV` 在 WM 5.0 Standard、WM 6.1/6.5 Professional 与纯 WinCE 5.0 多款真实 ARM 硬件上的实践为主线）的通用经验，面向 Positron 及其公共 DLL 的长期演进，区分为**战略级工程方法论**、**底层平台红线清单**与**按轻重缓急排序的分步落地计划**。

---

## 1. 战略级工程方法论（最高杠杆）

决定复古 WM/CE 项目迭代速度与长期稳定性的，首先不是单点底层技巧，而是以下六条工程方法论构成的**四层质量漏斗**：

### 1.1 同编译器双目标：VS2008 `Win32 (x86)` + `ARMV4I`
- **核心做法**：在同一个 VS2008 解决方案与 `.vcproj` 中同时维护 `Win32 (x86)` 与 `ARMV4I` 配置，使用**同一个 VC++ 9.0 编译器（`cl.exe 15.00`）**，绝不借现代 GCC/VS2022 替代兼容性验证。
- **杠杆价值**：
  - **秒级内循环**：宿主机 1 秒内跑完完整逻辑/协议/布局/脚本回归，消除每次改动都走交叉编译、RAPI 传包、慢速 ARM920T 执行、`\Temp` 空间与 `\Storage Card` `device=126` 摩擦的分钟级循环；
  - **解锁桌面调试与剖析**：直接使用 VS2008 断点、`_CrtSetDbgFlag` 堆泄漏/越界检测、GDI 句柄监控、PageHeap 与真采样 CPU Profiler 定位崩溃与性能热点；
  - **问题解耦**：90% 的引擎逻辑/内存/渲染问题在宿主机消灭，WM6 设备门专注验证 10% 的平台专属风险（Slot-0、ARM 对齐、64 KiB 栈、WinCE Shell/GDI/网络）；
  - **倒逼薄适配层**：强制把 WinCE 专属代码收口到极薄的 `#ifdef _WIN32_WCE` 边界，提升公共 DLL 可移植性。

### 1.2 构建期 PE 二进制与反汇编硬门禁（`dumpbin`）
- 每次 ARMV4I 构建结束自动调用 VS2008 `dumpbin /headers`、`dumpbin /imports`（对含手写汇编或硬件浮点插件额外查 `/disasm`），校验：
  - `Machine` 为 `Thumb / ARM (0x01C2)`，子系统版本符合目标下限；
  - 导入表严禁出现未授权系统/动态 CRT 依赖（如 `MSVCR90*.dll`、`MFC90U*.dll`，以及公共引擎 DLL 中不应出现的 `AYGSHELL.dll` / `IMAGING.dll`）；
  - 若引入硬件浮点或高阶 ISA 插件，反汇编核验未退化为软件浮点且不含 `d16–d31`。
- 将“模拟器能跑、真机拒载或隐蔽踩内存”的问题前置到构建后 0.5 秒拦截。

### 1.3 正式发行 EXE 自测与实窗像素门禁
- 除独立单元测试宿主外，让**正式应用 EXE 自身**提供轻量无头/自拍参数（如 `--smoke-*`、`--gui-capture`、`--force-ce5-shell`），在 Win32 与 WM6 上真实创建窗口渲染多分辨率视图（竖屏、横屏、降级壳），拉回 PNG 后自动校验分辨率、非全黑/非全白、色彩丰富度与干净退出。
- 通过运行时降级开关（如 `--force-ce5-shell`）在 WM6 设备上即可验证纯 WinCE 5.0 壳降级路径。

### 1.4 真实 `wceload.exe` 安装与覆盖升级保留门禁
- 在设备预埋已有用户配置与数据文件后，自动调用 `\Windows\wceload.exe /silent /noui` 安装 `.CAB`，验证：全部 EXE/DLL/资源落地、本地化及 Smartphone/Pocket PC 开始菜单快捷方式生成、**用户配置/数据库未被覆盖**，并直接从安装目录运行冒烟验证。

### 1.5 严格无 UI 依赖分层与异步 `PostMessage` 并发纪律
- 核心引擎层严禁依赖 GDI/USER32，仅通过可空回调或通知接口与 UI 通信，使同一引擎可无缝链接至 Win32 控制台压测宿主、ARM 设备靶机与正式 GUI EXE。
- 工作线程向 UI 线程通信一律“短临界区写入共享状态 + 异步 `PostMessage`”，**严禁 `SendMessage`**，彻底避免退出阶段 `WaitForSingleObject(worker)` 与 UI 线程互锁死锁。

### 1.6 零外部硬依赖基线、可降级优先与工具链自举
- 核心交付物追求静态 `/MT`、自包含资源、纯软件基线与便携存储，将硬件加速插件、`aygshell.dll`、`commdlg.dll`、电源管理 API 均视为可运行时探测与优雅回退的增强层。
- 宿主机 RAPI 脚本入口自动检测 64 位进程并自举切换至 `SysWOW64` 32 位 PowerShell，消除人为或自动化环境误用。

---

## 2. WinCE 5.x / WM 5–6 通用实战规范与避坑红线

### 2.1 内存、栈与实时并发
1. **突破 32 MB Slot-0 虚拟地址墙**：WinCE 5.x 单进程 Slot-0 仅 32 MB；当匿名 `VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS)` 申请 **`>= 2 MiB`** 时，内核自动将其映射到 **`0x42000000+` 共享大内存区**（零占用 Slot-0）。配合按需 4 KiB / 64 KiB `MEM_COMMIT` / `MEM_DECOMMIT` 与失败回退 CRT，可安全承载缓存、JS 堆与大图缓冲（Positron 已落地 HTTP / Script / Image 三大池）。
2. **64 KiB ARMV4I 线程栈硬纪律**：单函数局部变量严禁 `>= 4 KiB`，防止 `/O2`/`/Ot` 内联组合栈帧直接跨过单页 guard page 造成无声崩溃；大状态机、缓冲与像素行一律堆分配。
3. **无 `<atomic>` 的 ARM 弱内存序无锁 SPSC**：在 VC++ 9.0 / C89 下用 `InterlockedCompareExchange(p, 0, 0)` 做 acquire load、`InterlockedExchange(p, val)` 做 release store，并在 `head`/`tail` 间留足 64 B cache-line padding。
4. **实时音频、WinCE `wavedev2` DMA 环与严格半双工**：音频 I/O 弃用 `CALLBACK_WINDOW`（易被 UI/GDI/闪存阻塞丢帧），改用 `CALLBACK_EVENT` + 高优先级独立线程（零堆分配/零 GDI）；真实 WM6 `wavedev2` 驱动会先将前 1–2 块 `waveOutWrite` 缓冲直接吞入 DMA FIFO 而不占满 `WHDR_DONE` 槽位，因此背压自检需要足够长的测试音频（如 `>= 2.0 s`）才能稳定打满 4 槽 `WAVEHDR` 队列；WM 声卡驱动普遍不支持稳定全双工，RX/TX 切换必须完整 `Reset → UnprepareHeader → Close`；设备休眠唤醒后需主动重建静默失效的音频句柄。
5. **`WM_HIBERNATE` 与防休眠电源锁**：后台低内存通知 `WM_HIBERNATE` 主动释放可重建缓存并触发 GC；下载或长媒体播放期间周期性调用 `SystemIdleTimerReset()`，并动态 `GetProcAddress(coredll, L"SetPowerRequirement")` 申请 `L"BKL1:"` `D0`（缺失则跳过，任务结束/退出必释放）。
6. **FFmpeg 3.4 自定义非 seekable 流式 AVIO 边界**：上游 `mp3dec.c` 会把负的 `avio_size()`（`AVERROR(ENOSYS)`）强转成 `uint64_t` 下溢，误判 concatenated 文件并清空 `mp3->frames` 破坏 LAME `end_pad` 无缝裁尾；自定义流式 AVIO 必须始终挂接 `seek` 回调并在未知长度的 `AVSEEK_SIZE` 返回 `0`（同时保持 `pb->seekable = 0`），并在部分 `avio_read` 遇 `WOULD_BLOCK` 而后续 `av_read_frame() >= 0` 时主动清除粘滞 `eof_reached`/`error`。

### 2.2 单二进制跨版本兼容（CE 5.0 / WM 5.0 / WM 6.x）与形态适配
1. **子系统版本 `/SUBSYSTEM:WINDOWSCE,5.00`**：WM6 SDK 默认 `5.02` 会导致 WM5 (`5.01`) 与 CE 5.0 (`5.00`) 直接拒载；强制 `5.00` 可单包向下通吃。
2. **动态 `aygshell.dll`（带序数回退）与无 `commdlg.dll` / `imaging.lib`**：纯 CE5 常缺 `aygshell.dll`，部分 OEM ROM 会剥离导出名，动态加载需“按名查找失败再按已知 ABI 序数回退”，失败降级 `commctrl.dll` `CommandBar`。WM5 Standard 及精简 CE5 常缺 `\Windows\commdlg.dll`，需检测并提供 `FindFirstFileW` 内置回退；图像编解码优先自包含库而非系统 COM `imaging.lib`。
3. **WinCE 系统 API 与路径差异**：
   - 无当前工作目录（CWD），所有配套路径由 `GetModuleFileNameW(NULL, ...)` 派生；
   - 无 `ModifyMenuW`，改用 `SetMenuItemInfoW` + `TB_SETBUTTONINFO`；
   - 精简 CE5 可能缺少 `CP_UTF8` 码表，关键路径优先纯 C UTF-8↔UTF-16 编解码；字体设 `lfCharSet = DEFAULT_CHARSET` 以触发 GDI FontLink CJK 回退；
   - 资源脚本必含 `HI_RES_AWARE CEUX { 1 }`；WM Standard QVGA (240×320) 逻辑 DPI 为 **`131 DPI`** 而非 96 DPI，窄屏控件布局须按客户区像素宽度自适应；
   - CAB 快捷方式需兼容 Pocket PC（`CSIDL_PROGRAMS`）、Smartphone（无 `\Programs`，落 `CSIDL_STARTMENU`）及非英文本地化路径；
   - 断电安全落盘（无 `MoveFileEx`）：写 `.tmp` → `FlushFileBuffers` → 旧文件 `MoveFileW` 为 `.bak` → `.tmp` `MoveFileW` 为正式文件 → 删 `.bak`；写大文件前用 `GetDiskFreeSpaceExW` 预检剩余空间；
   - VS2008 增量编译常忽略 `.rc` 内 `RCDATA` 外部文件时间戳，构建脚本应在依赖变更时失效过期 `.res`。

### 2.3 ARM 多 ISA 插件、编译器与真机微架构红线
1. **SEH 实测探针替代 `IsProcessorFeaturePresent()`**：OEM ROM 经常漏报/误报 VFP 或 ISA（如 S3C6410 WM6.1 漏报 VFP11），加载可选加速 DLL 后必须在 `__try / __except(EXCEPTION_ILLEGAL_INSTRUCTION)` 中实测执行并校验数值，失败立即 `FreeLibrary` 归还 Slot-0。
2. **微软 KB947894**：VS2008 `ARMV4I` 若未显式传 `/QRfpe-`，即使选了 VFP 架构仍会生成软浮点 `__adds`/`__muls`。
3. **WinCE 5.2 VFP `d0–d15` 上下文红线**：内核惰性 FPU 切换仅保证保存 `d0–d15`（`s0–s31`），ARMv7 编译严禁使用 `d16–d31`（锁 `-mfpu=vfpv3-d16 -mfloat-abi=softfp`）。
4. **Cortex-A8 VFP Lite 与 ARMv6 严格对齐**：Cortex-A8 标量 VFP Lite 非流水线，往往慢于纯整数 SIMD（`SMLAD` + 无分支 `CLZ`）；GCC `-march=armv6 -O3` 默认开启 `-munaligned-access`，在开启 `CP15 A=1` 的 WM6.1 ARMv6 真机上会触发 `EXCEPTION_DATATYPE_MISALIGNMENT`，必须强制 **`-mno-unaligned-access`**。
5. **CeGCC DLL 兼容 WM6.1/6.5 Slot-60/61 加载器（零 `LoadModuleLow` 魔改）**：跨编译器边界仅允许纯 C 整型与裸指针；CeGCC 编译须传 `-mword-relocations -fno-math-errno`，链接脚本合并 `.bss`→`.data` 并在 **`.rdata` 与 `.data` 头部各加 16 字节保护填充**（防止 GCC `-O3` 将数组循环强度折减为前自增 `[ptr, #4]!` 时生成 `&sym[-1]` 指向节前未映射空洞的 `HIGHLOW` 重定位——WinCE 5.2 惰性分页器 `RelocatePage` 会因目标 RVA 落空而直接抛出 `0xC0000005`），PE 后处理将 `Machine` 规范为 `0x01C2`、清零 `DataDirectory[12] (IAT)`、清除节特性 COFF 对齐位 `0x00F00000` 及 `.text` 可写位，并校验全部 `HIGHLOW` 重定位目标严格落在有效 PE 节内。
6. **ARM11 VFP11 RunFast 模式与 `NaN`/次正规数回弹红线（S3C6410 WM6.1 真机实证）**：ARM1176JZF-S VFP11 在默认非 RunFast 模式下遇到 `NaN` 或次正规数（subnormal）会向内核触发 VFP11 支持码回弹异常，而部分 WM6.1 OEM ROM（如漏报 `PF_ARM_VFP_*` 的 S3C6410 ROM）未挂载完整支持码处理，会导致进程直接终止；且 CeGCC DLL 无 `.pdata` 异常表，2 层以上深栈异常会绕过调用方 `__try / __except`。所有 VFP11 入口必须保存 `FPSCR`、开启 **RunFast（`DN=1, FZ=1 = 0x03000000`）** 并在返回前恢复；`float→int16` 路径先在整型寄存器预筛 `NaN`/`±Inf`/次正规数/`|x|>=1.0f`，`self_test()` 必须覆盖 `qNaN`、最小次正规数（`0x00000001`）以及 `addr % 8 == 0` / `addr % 8 == 4` 两种对齐。
7. **跨 DLL 复用常驻插件的引用计数钉住与双反汇编审计**：多枚产品 DLL 同进程内复用已加载的加速插件（`GetModuleHandleW`）时，必须再做一次 `LoadLibraryW` 钉住各自引用计数（零额外 Slot-0、零磁盘 I/O），否则另一模块 `SelectMode(NONE)` 触发 `FreeLibrary` 将卸载代码段，导致其他 DLL 缓存的 vtable/FFmpeg DSP 函数指针悬空崩溃（`0xC0000005`）；同时需经进程级事件同步禁用标志。此外 PE/COFF 缺少 ELF `$a`/`$d` 映射符号，ARMv6 下 GCC `-O3` 将 `static const` 常量拆入 `.text` 文字池（如 SHA-256 末尾字 `0xF20015AD` 恰好解码为 `vrshl.s8 d1, d29, d16`）会误触发 `objdump` 的 `d16–d31` 审计；自检常量数组应通过 `const volatile` 指针保留在 `.rdata`，并对未剥离 `.o`（CeGCC `objdump`）与成品 `.dll`（VS2008 `dumpbin`）做双重审计。

---

## 3. Positron 轻重缓急分步落地路线

结合 Positron 当前 11 个公共 DLL + `positron.exe` + `test_host.exe` 的实际现状，按**收益/风险比与工程依赖顺序**分五个优先级推进：

| 优先级 | 主题 | 目标与产出 | 收益 / 风险 |
| --- | --- | --- | --- |
| **P0（已落地）** | `0x42000000+` 大内存池与低内存回收 | HTTP / Script / Image 三大缓冲迁入大内存区、放宽 JS/SVG 预算、EXE 接入 `WM_HIBERNATE` 全量缓存回收与 GC | 已过 WM6 Release 自动门，直接解除 32 MB Slot-0 压迫 |
| **P1（已落地）** | 构建期 PE 合规门禁 + 32 位 RAPI 自举 | 新增 `scripts/verify_arm_binaries.ps1`（VS2008 `dumpbin /headers /imports` 校验全部 11 DLL + EXE 的 `Thumb/ARM` 架构、子系统、零 `MSVCR90*/MFC90U*`、公共 DLL 零 `AYGSHELL` 与清理工具零产品 DLL），已接入 `scripts/build.bat`；`scripts/device_gate.ps1` 已具备 64→32 位 SysWOW64 PowerShell 自动自举 | 已在 Debug/Release 全量 15 个 ARMV4I 产物上验证通过，形成构建期硬护栏 |
| **P2（已落地：Wave 2A + 2B 全线完成）** | VS2008 `Win32 (x86)` 宿主机双目标构建 | `compat_win32/` 转发头（含 `aygshell.h` 与 `positron_win32_proc.h`）、`scripts/build_win32.bat`（**21 工程**拓扑串行防死锁，含 `positron_accel_x86`）、`scripts/run_win32_tests.ps1` 与 `Positron.sln` `Debug\|Win32` / `Release\|Win32` 已完整覆盖 **21 个工程（全部 11 个公共 DLL + 7 静态库 + `positron_accel_x86` + `test_host.exe` + `positron.exe` 桌面壳，含 GDI+ 位图适配与原生 Win32 顶栏菜单）**：Debug/Release 全通，`test_host.exe` 宿主机默认跑 **62 项全栈回归**（含 `TEST 1397–1408`），`positron.exe --selftest-cookies` **1.8 秒跑通真实登录/跳转/登出闭环**，全面解锁桌面断点调试、CRT 堆泄漏检测与 CPU Profiler | 已全量通过 Win32 + ARMV4I 双端构建与 PE 合规门禁，彻底将日常研发迭代压缩至秒级 |
| **P3（3B `--headless` 与 3C 已落地；余 3A 与 CAB 门）** | 电源锁、空间预检、实窗自拍门禁、CAB 升级门与 CE5/WM5 兼容 | 3C 已落地：全部 16 工程 `/SUBSYSTEM:WINDOWSCE,5.00`、CAB `OSVersionMin=5.00`、动态 `aygshell.dll`（带序数回退 + 纯 CE5 顶部 `CommandBar` / `--force-ce5-shell`）、动态 `wininet.dll`/`toolhelp.dll`、消除 CE5 缺失 `COREDLL` 序数（`MulDiv`/`AlphaBlend`+软混合/`GetViewportOrgEx`/`GetWindowOrgEx`）、内置免 `commdlg.dll` 读写选择器、`HI_RES_AWARE` 及 PE 门禁硬锁（已在 WM 5.0 `WinCE 5.1.1700` 验证）；余 3A（下载/播放防休眠电源锁与写前空间预检）与 3B `wceload.exe` CAB 升级留存门 | 已打通 CE 5.0 / WM 5.0 / WM 6.x 单二进制向下兼容 |
| **P4（5 档架构与 4 枚 ARM 插件已落地，EC T820 已过双配置真机门）** | 多 ISA 可选加速插件（SEH 探针） | 已落地纯 C89 ABI v1 10 核 + `PositronAccelMediaDsp` FFmpeg 解码挂钩（`compat/positron_accel_abi.h`）与 5 档 SEH 加载器（`armv7 → armv6_vfp → armv6 → armv5te → built-in armv4i`，跨 DLL `LoadLibraryW` 引用计数钉住与进程级禁用事件，失败即 `FreeLibrary` 零 Slot-0 泄漏），交付 `positron_accel_armv5te.dll`、`positron_accel_armv6.dll`（CeGCC 严格对齐 `vfp=0` + FFmpeg ARMv6 整数汇编）、`positron_accel_armv6_vfp.dll`（ARMv6 SIMD + VFP11 RunFast `d0–d15` + FFmpeg `float_dsp_vfp.S`）、`positron_accel_armv7.dll`（CeGCC `RBIT` + 仅 `d0–d15/q0–q7` NEON）及 `positron_accel_x86.dll`；补齐 `--accel=` CLI、`positron://about#system`、`scripts/build_accel_cegcc.bat`、`objdump` + `dumpbin` 双反汇编硬门禁与 `TEST 1397`；已过 EC T820（S3C6410 ARMv6+VFP11）双配置真机门（AAC Float DSP `150→1 ms`）与 Win32 双配置 62/62，待 PA690 实测 ARMv7 NEON 与 H-21 复核无 VFP 拒收 `armv6_vfp` 回退 `armv6` | 主包维持 100% 纯 ARMV4I 零依赖回退，高阶 ARM 真机即插即加速 |

---

## 4. 关联文档

- 架构、公共 DLL 所有权与 ABI 边界：[ARCHITECTURE.md](ARCHITECTURE.md)
- 构建与打包流程：[BUILDING.md](BUILDING.md)
- 测试与设备门禁：[TESTING.md](TESTING.md)
- 性能优化总计划：[PERFORMANCE_PLAN.md](PERFORMANCE_PLAN.md)
- 当前动态交接与未来候选：[`.agents/HANDOFF.md`](../.agents/HANDOFF.md)、[`.agents/ROADMAP.md`](../.agents/ROADMAP.md)
