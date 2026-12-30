# Positron 2048 PXI 示例

Runtime v3 独立模式（`launchMode: "standalone"`）纯资源 2048 小游戏，演示：

- **独立窗口、自定义图标与软键覆写**：通过 `icon.ico` 与 `ui.softkeys` 权限将左软键设为「撤回」（结束时切换为「新局」），右软键「菜单」提供「新局」「撤回」及默认关闭的「虚拟方向键」开关；顶栏 `2048` 与分数区之间另提供可折叠的汉堡卷帘菜单作为兜底入口。
- **页面级键盘与棋盘划屏覆写**：方向键 / `W/A/S/D` 移动、`Z` / `Backspace` 撤回、`R` 新局；棋盘区划屏移动（`pointerdown/up/cancel` + `preventDefault()`），右键棋盘撤回（`contextmenu`）。
- **无滚动条响应式布局**：默认隐藏虚拟方向键，适配 QVGA（240×320）、PA690（480×800 / 192 DPI）、320×320 方屏、320×240 横屏与桌面大屏。
- **隔离持久化**：通过 `storage.sql` 保存最高分、当前棋盘与上一步撤回状态。

## 打包与运行

```powershell
python scripts/package_app.py positron_app/examples/game2048 tmp/game2048.pxi
```

```text
positron.exe --install "<路径>\game2048.pxi"
positron.exe --app org.positron.game2048
```
