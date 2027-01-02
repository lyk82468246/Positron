# Notes 目录应用

将整个目录复制到设备，使用 `positron.exe --app-dir "<目录>"` 显式启动并确认 SQL 权限。
这是纯 HTML/JS/CSS/manifest/迁移示例，不含可执行程序或第三方二进制。需已接通 SQL SDK 的
匹配 Positron 完整包；源码示例不代表当前设备版本已验收，状态见[交接](../../../.agents/HANDOFF.md)。

应用提供新增、编辑、两次点击确认删除、标题/正文 LIKE 搜索及每页八条的绑定游标分页。
标题最多 40 个、正文最多 512 个 JavaScript UTF-16 code units；中文可直接保存。
搜索使用 SQLite LIKE，`%`/`_` 保持通配含义，不提供 Unicode 大小写折叠或全文索引。
SQL 错误、结果超限或队列拒绝显示失败，不自动重放写入；编辑字段和已有列表保留。

宿主在确认后先运行 `schema/1.sql`，再为有效页面安装 SDK。作者只调用
`Positron.db.query/execute(sql, typedParams, callback)` 或 `transaction(statements, callback)`；
callback 为 `(ok, result)`，不是 Promise。参数及结果使用 Runtime 的 `type`/`value` 标签；
int64 必须是十进制字符串，不转为 Number。完整结果与预算见[Runtime](../../../positron_runtime/README.md)。

数据由 Runtime 绑定开发目录的真实身份，存放在 EXE 旁的 `data` 下，不在作者资源目录；
复制到不同路径会形成独立数据，不自动迁移旧数据。正常退出重启后保留，不宣称断电恢复。
应用不能指定数据库路径，也不能获得浏览器 `positron.db`；开发目录是可信代码模式，
没有已验证发布者或现代浏览器安全沙箱保证。修改资源前须正常退出。

## 首次安装模式

用`positron.exe --install-dir "<已冻结Notes目录>"`显式确认首次安装，再通过
`positron.exe --app org.positron.notes`普通重开；成功核验有效登记后不重复显示风险框。
安装数据身份与上面的开发目录数据分离，不自动迁移已有笔记。目录内容改变会拒绝普通installed启动，
不能用同ID跳过核验。资源制成PXI后也可使用`--install "<包.pxi>"`，完整输出验证后进入同一安装确认；
完整流程见[Runtime宿主](../../RUNTIME_HOST.md#首次安装与普通installed启动)；产品 CAB 已将 `.pxi` 关联到 `positron.exe --install`。
原生安装确认、拒绝与重开需分别人工验收，不以Debug自动批准代替。

## 在电脑上生成 PXI

在仓库根目录运行：

```powershell
python scripts/package_app.py positron_app/examples/notes tmp/notes.pxi
```

输出目录须已存在，输出必须放在资源目录外；已有文件不会覆盖。工具使用Python标准库生成
固定顺序/时间戳的ZIP，包含目录中的全部普通文件，包括未引用文件和空文件，拒绝链接/reparse项。
请使用静止的作者目录；本工具不是面对并发恶意写入的快照服务。最多128文件/4MiB资源，
归档最多16MiB；设备实际路径及单资源预算可能更严。它不验证manifest语义或授予权限，
最终准入由设备Archive/Runtime负责。安装命令仍为`positron.exe --install "<包.pxi>"`。

## 集中人工验收

自动准备流程见[宿主自动门](../../RUNTIME_HOST.md#目录页面自动门)。验收包使用独立目录，
不替换已有 Notes 快捷方式或数据。自动流程结束后恢复本示例原始 HTML，撤下夹具入口；
每个测试目录保留 26 条记录，包含 25 条带编号、中文、引号和 HTML 特殊字符的笔记，
以及一条保存后修改的笔记。`one`、`two` 数据互相独立，首屏只显示八条。

人工按下列顺序逐项观察，不以脚本触发按钮代替真实触摸或键盘验收：

1. 在正常权限确认框选择“是”，应进入 Notes，状态为 `Showing 8 notes.`；
   点 Next 可依次看到八条、八条、两条，Previous 能回到前一页，文字和按钮无裁剪或残影。
2. 用 SIP 输入中文标题和带换行正文，点 Save；按标题搜索并点 Edit，修改后保存。
   正常退出，再从同一目录启动，应能搜索到修改后的内容。
3. 编辑一条临时笔记，第一次点 Delete selected 只提示确认，第二次才删除；
   旋转屏幕及隐藏/显示 SIP 后，输入值、焦点、列表和滚动位置应符合原浏览器行为。
4. 正常退出后重新启动并在权限框选“否”；不得运行作者脚本或打开 SQL 服务，
   再次同意启动后原数据仍在。此项与自动门跳过确认的结果分别记录。

自动门的 Debug 断言、真实 UI 人工观察及 Release 普通启动分别验收；
旧设备的间歇存储故障和物理断电恢复不由上述正常操作关闭。
