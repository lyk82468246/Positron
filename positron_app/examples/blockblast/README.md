# Positron Block Blast PXI 示例

Runtime v3 独立模式（`launchMode: "standalone"`）纯资源 8×8 方块自由放置消除游戏（Block Blast! / 1010! 风格），演示：

- **拖拽落块与预消除高光**：在底部三槽按下并拖向棋盘（`pointerdown/pointermove/pointerup/pointercancel` + `preventDefault()`），实时预览落点与即将消除的整行/整列高光；触屏拖拽自动上抬落点避免手指遮挡，同时支持「点选槽位 → 点击棋盘」与磁吸容错；右键棋盘（`contextmenu`）撤回上一步。
- **全键盘 / 虚拟方向键闭环**：方向键 / `W/A/S/D` 移动落点光标、`1/2/3/Tab/Q/E` 切换候选方块、`Enter/Space` 放置、`Z/Backspace` 撤回、`R` 新局；默认隐藏可切换的虚拟方向键面板提供 `换块`、`方向键` 与 `放置`。
- **独立窗口、自定义图标与双入口菜单**：提供 32×32 + 16×16 彩色积木 `icon.ico`、原生左右软键「撤回/菜单」（结束时左软键切为「新局」），并在顶栏标题与分数之间放置可折叠汉堡卷帘菜单作为兜底入口。
- **公平发牌、连击与隔离持久化**：27 种经典多联骨牌、优先保证 3 块有解顺序的发牌策略、行/列十字多消、连击（Combo）与全清奖励，通过 `storage.sql` 持久保存最高分、残局、三槽候选项与撤回快照。
- **零溢出响应式布局**：适配 PA690（480×800 / 192 DPI）、QVGA（240×320）、320×320 方屏、320×240 横屏与桌面大屏。

## 打包与运行

```powershell
python scripts/package_app.py positron_app/examples/blockblast tmp/blockblast.pxi
```

```text
positron.exe --install "<路径>\blockblast.pxi"
positron.exe --app org.positron.blockblast
```