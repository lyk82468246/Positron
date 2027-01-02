# Nightly CAB 发布

这条发布通道生成主线面向 Windows Mobile 6、同时兼容 WM5 / CE 5.0（ARMV4I）的标准 Smart Device CAB。它与现有的 nightly ZIP 独立：使用滚动 `nightly-cab` tag/release，不修改 `nightly`，也不上传 ZIP。

产品 CAB 包含全部十一个公共 DLL（含 DB、Archive、Runtime 与按需懒加载、常态零 Slot-0 占用的 `positron_media.dll`）、原生 CE Setup DLL（`positron_setup.dll`）以及四个可选 ARM 多 ISA 加速插件（`positron_accel_{armv5te,armv6,armv6_vfp,armv7}.dll`，安装于应用目录，按 CPU SEH 实测自动启用、ARMv4I 零泄漏回退），并附带 `COPYING.LGPLv2.1` 等许可证。完整 stage 与 nightly ZIP 同样包含十一个公共 DLL 与四个加速插件。

## 构建入口

项目入口是 `positron_cab\positron_cab.vddproj`，已经加入 `Positron.sln`。CAB 项目只消费 Release 产物，项目配置为：

- `ProductName = Positron`；`Manufacturer = Positron`；
- `OSVersionMin = 5.00`，`OSVersionMax = 6.99`；允许在 CE 5.0 / WM5 / WM6 上安装，VS2008 不接受空的上限值，`6.99` 是合法有效上界；
- `Compress = true`，允许卸载；
- 启用原生 ARMV4I `CESetupDLL`（`positron_setup\positron_setup.dll`，仅导入 `COREDLL.dll`、零 CE 5.0 缺失序数、无产品 DLL 依赖），负责安装/升级/卸载前优雅关闭运行中的 Positron 浏览器/独立应用/播放器实例、安装前预检 `\Windows` 与目标卷可用空间、安装后立即注册回退 TTF 字体免重启（卸载前先注销防锁死）、释放失败自动回滚（`codeINSTALL_EXIT_UNINSTALL`），以及仅在手动交互式卸载时可选清理用户数据与归属 PXI 快捷方式（默认保留，覆盖升级时静默跳过）；不使用自注册、COM 注册或数字签名；
- Debug 配置不参与发布，发布只使用 `Release|Windows Mobile 6 Professional SDK (ARMV4I)`。

解决方案的 Release 配置包含 CAB 的 `Build.0`，Debug 不生成 CAB。项目依赖按实际链接输入维护，基础静态库先于公共 DLL，公共 DLL 先于应用/测试宿主，应用/测试宿主完成后才构建 CAB；因此普通 `scripts\build.bat Release build` 会包含 CAB，且不会在输入 DLL/EXE 完成前抢跑。现有 nightly ZIP 脚本不调用该 Release CAB 构建，ZIP 行为保持不变。

使用脚本时，默认模式先运行 `scripts\build_accel_cegcc.bat Release` 构建 ARMv6/ARMv6+VFP11/ARMv7 加速插件，临时注入版本和日期，然后调用 VS2008 的 `devenv.com /Build ...` 做包含 `positron_cab`（及 `positron_accel_armv5te`）的 Release 全解决方案增量构建；源码构建失败时只重试普通 `Release build`，不会执行 `rebuild`。若使用 `-SkipSourceBuild`，脚本才调用 `devenv.com /Build ... /Project positron_cab\positron_cab.vddproj` 单独构建 CAB。VS2008 负责生成 INF 和 CAB，脚本不直接调用底层 `cabwiz.exe`。也可以在 VS2008 中打开解决方案，选择 `Release|Windows Mobile 6 Professional SDK (ARMV4I)` 执行 Build Solution。

`.vddproj` 是 VS2008 的旧式部署项目，必须保持 ASCII + CRLF；脚本和项目文件已经按此格式维护。命令行构建如果长时间没有退出，应先检查 `vs2008-build.log` 和 VS 进程状态，不要把一个卡住的 `devenv.com` 当作已完成的 Release 构建。

## 后处理与发布

从仓库根目录运行本地校验：

```bat
scripts\package_nightly_cab.bat -SkipSourceBuild -SkipUpload
```

脚本会：

1. 核对版本库中的唯一命名许可证、字体和 Release 源码输出是否完整，防止把缺失输入交给部署项目后才得到模糊的 CabWiz 错误；
2. 临时把 `__POSITRON_CAB_VERSION__` 替换为 `YYYY.MM.DD.NN`（未显式传 `-BuildNumber` 时，脚本自动查询本地输出/`positron_cab\Release` 中的 INF 与远端 `nightly-cab` Release 正文，当天首次从 `01` 开始，之后每次自动 `+1`，最大 `99`），把 `__POSITRON_CAB_BUILD_DATE__` 替换为 `YYYY-MM-DD`，再通过 VS2008 `devenv.com` 增量构建全解决方案或单独的 `positron_cab` 项目；
3. 恢复未写入版本值的 `.vddproj`，读取 VS2008 生成的 INF/CAB，并核对 `VersionMin=5.00`、`CESetupDLL="positron_setup.dll"`、安装目录、11 个公共 DLL（含 `positron_media.dll`）、4 个 ARM 加速插件、3 个字体、`COPYING.LGPLv2.1` 等许可证、快捷方式、HKLM 注册表（含 `%InstallDir%`）和值类型；
4. 检查 CAB 的 `MSCF` 标识和禁止文件，解包读取 `_setup.xml`，核对 `SetupDLL=1`、`InstallDir=%InstallDir%`（`translation="install"`）、`.999` Setup DLL、26 个载荷文件及 EXE、Setup DLL、11 个公共 DLL、4 个 ARM 加速插件和 `COPYING.LGPLv2.1` 的目标目录与 Release 输出 SHA-256，再生成清单；解包证据保留在输出目录的唯一 payload 子目录。

输出默认位于 `tmp\nightly-cab\`：

```text
positron-nightly-wm-ce5-armv4i.cab
SHA256SUMS.txt
positron-nightly-wm-ce5-armv4i.inf
```

如需包含 `test_host.exe` 与夹具的 ARMV4I 绿色包，或桌面 Windows 便携版（`positron-nightly-win32-x86.zip`），见 [Nightly 发布说明](NIGHTLY_RELEASE.md)。

发布时，构建信息、commit、版本、SHA-256、安装布局和验收提示直接写入 GitHub Release body；不再生成或上传独立的 `NIGHTLY-CAB-README.md` 资产。已有 `nightly-cab` release 会先删除再重新创建，因为仅编辑标题或正文不会刷新 GitHub 网页显示的发布时间。

确认设备验收通过后，去掉 `-SkipUpload` 更新滚动发布：

```bat
scripts\package_nightly_cab.bat
```

首次使用、指定仓库或需要覆盖自动递增序号时可以追加：

```bat
scripts\package_nightly_cab.bat -Repository owner/repo -BuildNumber 1
```

上传需要已登录的 GitHub CLI，以及允许更新 `nightly-cab` tag/release 的 Git 凭据。脚本只强制更新并重建 `nightly-cab`；不会移动或重建 `nightly`。

如果需要脚本先调用正式源码构建，使用默认模式：

```bat
scripts\package_nightly_cab.bat
```

如果源码已经由 VS2008 GUI 或 `scripts\build.bat Release build` 完成，可以使用 `-SkipSourceBuild` 跳过全解决方案构建，但仍由 VS2008 增量构建 CAB。若源码和 CAB 都已经由 VS2008 GUI 构建完成，可同时使用 `-SkipSourceBuild -SkipCabBuild` 只校验现有 VS 输出。两个开关都不会绕过 CAB 内容检查；它们只控制是否复用已有产物。

## CAB 设备布局

| 设备路径 | 内容 |
|---|---|
| `%InstallDir%`（默认 `\Program Files\Positron`） | `positron.exe`、`positron_setup.dll`、`positron_accel_armv5te.dll`、`positron_accel_armv6.dll`、`positron_accel_armv6_vfp.dll`、`positron_accel_armv7.dll` |
| `%InstallDir%\licenses` | `LICENSE`、`THIRD_PARTY.md`、`COPYING.LGPLv2.1`、三个 Noto 字体许可证 |
| `\Windows` | `positron_tls.dll`、`positron_json.dll`、`positron_db.dll`、`positron_archive.dll`、`positron_runtime.dll`、`positron_http.dll`、`positron_core.dll`、`positron_image.dll`、`positron_media.dll`、`positron_script.dll`、`positron_browser.dll` |
| `\Windows\fonts` | `PositronSymbolsBasic.ttf`、`PositronSymbols.ttf`、`PositronEmoji.ttf` |
| `\Windows\Start Menu\Programs` | `Positron.lnk`，目标为 `positron.exe` |

`test_host.exe`、`test_host.ini`、fixtures、PDB、LIB 和源码不进入产品 CAB。字体固定在 `\Windows\fonts`，因为当前 Core 会从 `positron_core.dll` 所在目录拼接 `fonts\` 加载它们。运行期安装带自定义图标的独立 PXI 应用时，宿主会在 `<exe_dir>\icons\<id>.dll` 生成无代码纯资源图标 DLL，并在本地化 `CSIDL_PROGRAMS` 维护带 `,-101`（缺省 `,-102`）图标后缀的快捷方式；卸载时同步清理归属快捷方式与图标 DLL。

DLL 放在 `\Windows` 是本方案的明确选择，但 Windows CE 可能对不同路径的同名 DLL 做全局复用。安装验收必须覆盖同名 DLL 冲突、覆盖顺序、卸载残留和升级过程；运行应用时不允许直接覆盖正在使用的 DLL。

## 注册表与快捷方式

CAB 在 `HKLM\Software\Positron` 写入以下 `REG_SZ` 元数据：

| 值名 | 内容 |
|---|---|
| `Version` | `YYYY.MM.DD.NN` |
| `BuildDate` | `YYYY-MM-DD` |
| `Channel` | `nightly-cab` |
| `InstallDir` | `%InstallDir%`（安装时由 `wceload` 展开为实际路径，并由 `positron_setup.dll` 在 `Install_Exit` 复核） |

`Version` 和 `BuildDate` 是 Positron 自定义元数据，不是 Windows CE 官方 OS 版本字段。快捷方式由 CAB 项目的 Programs Folder 生成，不手写 `.lnk` 文件内容；CAB 还将 `HKCR\.pxi` 关联到 `Positron.PXI`。打开命令将文件路径传给 `positron.exe --install`，进入安装或更新确认。CAB 不注册 `Run`、`Startup` 或服务。

## 设备验收

发布前至少在干净的 WM6 Professional ARMV4I 设备或等价模拟器上完成：

- 安装后确认目录、11 个 DLL（含 `positron_media.dll`）、4 个 ARM 加速插件、3 个字体、`COPYING.LGPLv2.1`、注册表值和 Programs 快捷方式；
- 从 Programs 菜单启动应用，确认字体加载和核心运行；
- 关闭应用后再次安装较新的 CAB，确认升级成功且没有旧 DLL/字体混用；
- 应用运行时尝试升级，`positron_setup.dll` 会优雅关闭运行中的 Positron 窗口后继续升级（交互模式超时无法关闭则提示重试/取消），不得产生半更新状态，且原有 `positron.db` 与已安装 PXI 应用保留；
- 卸载后确认 EXE、DLL、字体、快捷方式和 `HKLM\Software\Positron` 值都被移除；
- 解包或审查 CAB 清单，确认没有 `test_host`、fixtures、PDB、LIB 或源码。

设备通过前，`nightly-cab` 只应作为本地候选，不应被当作已验收产品发布。 自动启动Wceload或成功生成CAB均不证明安装完成；必须回读实际目标文件并核对版本/字节。无UI安装未产生目标文件时保留现场，不能推断为成功，也不能修改设备安全策略绕过拒绝。

## 参考

- [Smart Device Development（Visual Studio）](https://download.microsoft.com/download/1/6/d/16d24ada-5317-4de1-b2b2-890b51813d6e/VS2005_DeviceDev_en-us.pdf)
- [DefaultInstall](https://learn.microsoft.com/en-us/previous-versions/windows/embedded/ms906505%28v%3Dmsdn.10%29)
- [AddReg](https://learn.microsoft.com/en-us/previous-versions/windows/embedded/ms938375%28v%3Dmsdn.10%29)
- [CEShortcuts](https://learn.microsoft.com/en-us/previous-versions/windows/embedded/ms938387%28v%3Dmsdn.10%29)
- [CEStrings](https://learn.microsoft.com/en-us/previous-versions/windows/embedded/ms938390%28v%3Dmsdn.10%29)
- [CEDevice](https://learn.microsoft.com/en-us/previous-versions/windows/embedded/ms938382%28v%3Dmsdn.10%29)
- [LoadLibrary](https://learn.microsoft.com/en-us/previous-versions/ms911520%28v%3Dmsdn.10%29)
