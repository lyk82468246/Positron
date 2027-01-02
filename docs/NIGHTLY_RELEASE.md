# Positron nightly pre-release

这个 `nightly` 滚动预发布通道同时提供面向掌上设备与桌面 Windows 的便携 ZIP 包（store 模式，不压缩文件内容），只提取已经编译好的产物，不会触发编译。每个压缩包内的 `positron.exe`、`test_host.exe`、十一个公共 DLL、字体、fixtures 和 `test_host.ini` 均来自同一个平台与配置；脚本默认按平台自动选择 Debug / Release 中最近一次完整构建的一套，也可以用 `-Configuration Release` / `-Configuration Debug` 与 `-Platform All|Armv4i|Win32` 显式固定。

## 发行资产说明

| 资产文件名 | 目标平台 | 说明 |
|---|---|---|
| `positron-nightly-wm-ce5-armv4i.zip` | Windows Mobile 6（主线）、Windows Mobile 5.0（Pocket PC / Standard）、Windows CE 5.0（ARMV4I） | 单一 `/subsystem:windowsce,5.00` 二进制，动态加载 `aygshell.dll`/`wininet.dll`/`toolhelp.dll` 与高版本 `coredll` 序号；含 `positron.exe`、`test_host.exe`、全部 11 个公共 DLL、4 个可选多 ISA 加速插件（`positron_accel_{armv5te,armv6,armv6_vfp,armv7}.dll`）、`COPYING.LGPLv2.1`、回退字体与测试夹具 |
| `positron-nightly-win32-x86.zip` | 桌面 Windows x86 / x64（WOW64） | 静态链接 CRT（`/MT`，零 `MSVCR90.dll` 运行库依赖，PE subsystem `5.00`），解压即运行；含桌面版 `positron.exe`、`test_host.exe`、全部 11 个公共 DLL、`positron_accel_x86.dll`、回退字体与测试夹具 |
| `SHA256SUMS.txt` | 全部 ZIP | 顶层归档校验清单；每个 ZIP 内部另含条目级 `SHA256SUMS.txt` 与 `NIGHTLY-README.md` |

如需 Windows Mobile / WinCE 标准安装包（`.cab`，共 25 个载荷文件，含 `positron.exe`、全部 11 个公共 DLL（含按需懒加载的 `positron_media.dll`）、4 个可选 ARM 加速插件与 `COPYING.LGPLv2.1`，排除 `test_host.exe`），请使用独立的 `nightly-cab` 预发布通道（`positron-nightly-wm-ce5-armv4i.cab`）；官方纯资源 `.pxi` 示例包（`positron-chatbox.pxi`、`positron-2048.pxi`）通过独立的 `pxi` 预发布通道发布（`scripts\package_pxi_release.bat`）。

## 运行包

把对应平台的 ZIP 解压到同一目录并保持结构不变：

```text
positron_tls.dll
positron_json.dll
positron_archive.dll
positron_runtime.dll
positron_db.dll
positron_media.dll
positron_http.dll
positron_core.dll
positron_image.dll
positron_script.dll
positron_browser.dll
positron_accel_*.dll   # 可选多 ISA 加速插件（ARMV4I 包为 armv5te/armv6/armv6_vfp/armv7；Win32 包为 x86）
positron.exe
test_host.exe
test_host.ini
fonts\...
fixtures\...
```

- **直接浏览网页、播放媒体或打开内部页**：直接运行 `positron.exe`（也支持 `--play <本地路径或URL>` 直达内置懒加载播放器）。在 WM/CE 上，非输入文字时按硬件 Back 键（桌面端可用 `Esc`）用于在方向键「焦点模式 / 四向滚动模式」之间切换，快速连按 3 次退出程序；纯 CE 5.0 自动回退标准顶部 `CommandBar`，无 `commdlg.dll` 的 ROM 或 Smartphone 自动使用内置文件选择器。启动时自动通过 Win32 SEH 探针选择当前 CPU 最高可用加速插件（ARMv7-A + NEON `d0–d15` / ARMv6 SIMD + VFP11 RunFast / ARMv6 严格对齐整数 SIMD / ARMv5TE；ARMv4I 零泄漏回退内置基线），支持 `--accel=<auto|none|armv7|armv6_vfp|armv6|armv5te|vfpv2|x86>` 覆盖，当前加速后端与指令集探测结果可在 `positron://about#system` 查看。
- **运行回归套件**：在同一目录运行 `test_host.exe`（`test_host.ini` 必须与 `test_host.exe` 同目录）。ARMV4I 设备的 WMDC/RAPI 连接、窗口和真实人工操作仍按项目的设备说明手动完成；此包不会自动连接设备。

## 四种测试方式

- **ARMV4I ZIP** 的 `test_host.ini` 默认由脚本从 `test_host/main.c` 的 `run_configured_tests` 动态生成全部可自动运行编号（`auto=1`、`javascript=0`，补上 `7b` 与 `999`），并自动排除明确标记为 `manual-only` 的编号（如 TEST232、TEST263、TEST1310）。
- **Win32 x86 ZIP** 的 `test_host.ini` 默认使用已验证的 30 项桌面宿主回归集合（`auto=1`、`javascript=1`，`tests=8,80-82,86,1314-1319,1325-1327,1336,1342,1350,1388,1390-1393,1396-1402,999`，含 `TEST 1397` 加速插件、`TEST 1398`–`1401` 流式/服务 v2/v3 双模式合同与 `TEST 1402` 页面级键盘/指针手势覆写合同），可直接双击或命令行运行 `test_host.exe` 完成宿主机自检。

自动模式不弹测试确认框，结果写入同目录的 `test_host.log`，失败会在日志中留下 `ERROR`/`FAIL`。可以直接编辑或移走 INI：

| 目标 | 操作 | 结果 |
|---|---|---|
| 默认自动回归 | 保留 `test_host.ini`，保持 `auto=1` 和原 `tests=` | 全量/桌面默认自动断言，写 `test_host.log`；manual-only 测试不在此模式运行 |
| 部分测试、自动模式 | 只修改 `tests=`，例如 `tests=64-67,1097,999`，保持 `auto=1` | 只跑指定编号，仍自动断言并写日志 |
| 所有测试、手动模式 | 在 `tests=` 后追加发布说明列出的 manual-only 编号，把 `auto=0`；需要时设 `javascript=1` | 运行自动清单加手动测试，显示确认/信息框，按提示人工观察页面和控件 |
| 部分测试、手动模式 | 修改 `tests=`（可包含 manual-only 编号）后把 `auto=0` | 只运行指定编号，并保留手动提示和人工验收流程 |
| 旧式手动分组模式 | 暂时移走或改名 `test_host.ini` | 进入宿主内置的分组选择流程；这不是全量保证，也不保证产生自动化日志 |

`javascript=1` 在 ARMV4I 包中仍是显式实验开关。TEST999 是退出前的一次系统提示音，不代替日志或其他测试断言。视觉、真实触摸、SIP/IME、旋转、文件选择器和失败网络仍需人工验收，自动模式不能把它们变成像素级保证。

## 发布方式

仓库使用固定的滚动 `nightly` pre-release tag，上传 `positron-nightly-wm-ce5-armv4i.zip`、`positron-nightly-win32-x86.zip` 与 `SHA256SUMS.txt`（也可通过 `-Platform Armv4i` 或 `-Platform Win32` 单独生成某平台包）。每次上传都会先把 `nightly` tag 对齐到当前源 commit，再重建同名 release 以刷新 GitHub 的发布日期，并用 `--clobber` 上传新资产。该流程只允许改变滚动的 `nightly` tag，不会移动版本化产品 tag，也不会影响 `nightly-cab`。若现有 release 已被 GitHub 标记为 immutable，脚本会在删除或移动前失败并保留原 release。上传依赖 GitHub CLI（`gh`）的独立登录状态。
