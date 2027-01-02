# Positron 浏览器应用

`positron_app` 是 Positron 的独立浏览器应用消费者，输出固定名称
`positron.exe`。主线目标为 Windows Mobile 6，同时单一 ARMV4I 二进制向下兼容
Windows Mobile 5.0（Pocket PC / Standard）与 Windows CE 5.0。它通过 `positron_core.dll`、`positron_browser.dll`、
`positron_http.dll` 的公开 import library 访问页面能力；设置服务适配器另消费公开 JSON API，
Debug 夹具消费公开 Script API，DB 候选在 worker 中动态加载匹配 DLL。窗口、地址栏、动态 `aygshell.dll` / CE5 CommandBar 命令栏、
菜单、输入优先级和页面导航策略属于应用。

## 应用范围

当前版本提供单窗口、最多四个标签的网络浏览、内部起始页和离线验收页：

- 在 WM5/WM6 上动态加载 `aygshell.dll` 创建标准两键 `SHCreateMenuBar`（纯 CE 5.0 或 `--force-ce5-shell` 回退为标准 `CommandBar`）；左 softkey 为 `Tabs` / `标签页`，
  右 softkey 打开固定原生菜单，包含主页、地址栏、方向键模式切换、历史记录、下载、设置、关于和退出；
- caption 下只有一行紧凑 native EDIT 地址栏（非编辑态右侧显示当前方向键模式徽章 `Focus`/`Scroll` 或 `焦点`/`滚动`，支持触控点按切换）；Enter 提交，Escape 或方向键下恢复最近一次已提交地址；
- 内部页面包含 `positron://newtab`、`about`、`history`、`downloads`、`settings`，
  英语/简体中文模板嵌入 EXE。无参数、空地址和主页菜单打开 newtab；
  `version`/`system` 规范化为 `positron://about#version`/`#system`。
  `positron://welcome`、`positron://controls` 与同名快捷输入保留，外部网页继续使用 HTTP(S)；
- Core 负责 HTML/CSS 解析、style、layout 和 GDI paint；页面支持垂直/水平滚动；
- Browser DLL 负责应用使用的有界 history handle；失败的导航不会替换当前页面；
- 地址栏和页面链接支持绝对 HTTP(S) URL。主文档请求在 worker 中通过
  `positron_http.dll` 执行，Browser candidate/resource transaction 负责 generation、取消、
  stale 和 required-document commit gate；网络页面只有在 Core 完成 parse/style/layout 后才替换
  当前页面；请求失败时保留旧页面；
- 页面空白点击不会关闭窗口；页面链接可用触摸或鼠标点击激活；非编辑文本时，硬件 Back 键（或 Escape）不执行历史后退，而是用于在**焦点模式**（Up/Down 切换控件与链接、Enter 激活）与**滚动模式**（Up/Down/Left/Right 四向滑动页面）之间切换；快速连按 3 次 Back 键退出程序。编辑文本时 Back/Backspace 保留给 native EDIT 删除文字。

左菜单依次提供后退、条件前进、标签列表、可选的新建标签、刷新和关闭标签，中间用原生分隔符分组；当前
标签打勾。尾部已是 newtab 时直接选择它，不重复增加新建项。每页独立保存文档、脚本、
history、滚动和 native 输入状态，切换不重新加载；尚未提交的地址输入/选区也按标签保存。
history 页面、后退/前进及刷新只操作当前标签。关闭最后一页会创建新 newtab，退出菜单
和获准的 quit 命令才关闭整个应用。

网络线程可在后台继续传输；隐藏标签的解析、脚本初始化/执行、任务 checkpoint 和提交暂停，
切回后恢复，不会覆盖当前页的地址或标题。首版不含多进程崩溃隔离、后台脚本保证、
`_blank`/window.open 新建标签或持久标签恢复。容量/内存不足保留已有页面；详见
[平台调度设计](INTEGRATION_PLAN.md#多标签与平台调度)。

网络页面的外部 CSS/`@import` 属于 required 资源，图片和 classic script 属于 optional
资源；它们都在同一个 Browser candidate/resource transaction 中发现、下载和释放。网络
候选现在会创建 EXE 私有 `AppScriptContext`，按 DOM 顺序执行有界的 inline 与已下载的
external classic script；脚本异常不回滚已解析页面，session/bridge 初始化失败则关闭该
候选的脚本能力而继续走页面提交。脚本可以使用当前已接入的 DOM 读写、属性、有限表单值、
事件监听/取消默认动作、history/fragment 导航、focus、visibility、resize、scroll、timer
和页面 teardown 生命周期桥。`text`、`password` 和 `textarea` 已由同一窗口体系下的
native `EDIT` 子控件承载；单选和多选 `SELECT` 分别使用原生 `COMBOBOX`/`LISTBOX`；
checkbox/radio 使用同一窗口体系下的 WM6 `BUTTON` 子控件。有界 DOM mutation 改变 option
集合/显示标签后，宿主在脚本 callback 返回后的 UI 消息中检测 fingerprint，延迟重建原生
SELECT，并保留正在编辑的 EDIT 与 SELECT 焦点。Core 仍拥有 value、选项状态、
checked/radio-group 状态和几何，Browser native-edit/native-select/native-toggle bridge
负责输入、选择、可信 click、input/change 和 focus 事务，宿主负责 WM6 消息、重排和销毁。
页面 anchor click 通过 Browser 的 trusted anchor adapter 传递 href、target、rel；details/summary
的 click/default toggle 也沿用同一 Browser/Core 路径。Core 的 label association（`for` 或包裹
控件）由宿主转发到现有 native button/toggle/focus/file-picker transaction，标签 click 被取消时
不会触发关联控件默认动作。

应用私有 `app_url_router` 只负责 scheme 分流：`positron://` 留在 EXE 的离线页面路由，
HTTP(S) reference 交给 `positron_http.dll`，其他显式 scheme fail closed。网络请求统一使用
URL-aware API；每个成功资源都会查询 `PHttp_ResponseGetFinalUrl()`，主文档用最终 URL 更新
地址/history，CSS、图片和 `@import` 以对应资源的最终 URL 解析相对引用。应用不再维护
host/path/port 的第二套 scheme 推断；旧 host/port HTTP 入口只由公共 ABI 回归测试保留。

Core 绘制的普通 `type=button` 也已接入：点按命中后（有 ScriptSession 时）经 Browser 派发
click，按下 Space/Enter 可激活当前按钮；不额外创建 WM6 子窗口。Native-button transaction 和
Core click callback 复用于 toggle 路径。Core 绘制的 `type=reset` 按钮也已接入：Browser
依次处理可取消的 click/reset 事务，获准后 Core 恢复表单初值，宿主重建 native 控件以同步
EDIT、SELECT 和 toggle；不增加 DLL ABI。`type=submit` 按钮现在也复用同一激活路径：Core
执行约束校验并生成成功控件数据，Browser 在有效时派发可取消的 submit，EXE 通过私有
`AppForms` 适配层接入 URL-encoded GET/POST、multipart POST 和 `method="dialog"`；Core
负责成功控件快照及 multipart wire encoding，EXE 只负责文件 I/O、HTTP 调度和 dialog close。
校验失败、事件取消、目标过长、资源失败或候选失败都不会替换旧页；非 GET 提交不会伪造可
重放的 Browser history entry。

网络 ScriptSession 还接入 `form.requestSubmit([submitter])`：Browser 保持 validation→可取消
submit→默认动作顺序，EXE 读取 Core 的成功控件快照并将相应 GET/POST/dialog 结果交给同一导航候选；
空 action 和相对 action 以当前文档 URL 为基准。脚本 `form.submit()` 也已通过 Browser direct-submit
callback 接到 Core 的 no-validation successful-control snapshot，并复用同一导航候选；它按合同
跳过校验、submit 事件和 submitter，并支持 GET/POST/multipart/dialog 默认动作。单行文本/密码
EDIT 的 Enter 也已接入 Core 隐式提交：Core 选择默认 submitter 并生成成功控件数据，EXE 派发
可取消 submit 后按表单 method/enctype 导航或关闭 dialog；required 校验失败时 EXE 经 Browser invalid callback 派发首个无效控件的非冒泡、
可取消 `invalid` 事件，未取消时滚动到并聚焦原生控件，取消时抑制宿主默认反馈；native submit
按钮复用该验证反馈。textarea Enter 仍是换行。

网络页面的 ScriptSession 另已接入带 id 表单的 `form.reset()`：Browser 按表单 id 派发可取消
reset 事件，获准后由 Core 恢复初值；活动页面随后重新 layout，并在 UI 消息中 reconcile
native 控件：SELECT/toggle 沿用现有 Core 同步，EDIT 值只在 reset 专用路径写回现有窗口；
表单结构未变时不因值同步而重建控件并保留焦点。若 reset 事件处理器改变结构，仍按通用
reconcile 规则处理。普通 DOM mutation 不会因此覆盖用户正在编辑的 EDIT。内置离线页不创建
ScriptSession，因此该脚本方法只能在启用脚本的网络页面上验收。

Native `input type=file` 通过 WM6 系统选择器接入 Browser 的 file-selection transaction；
选择成功后 Core 保存路径/文件名，multipart 编码通过同步 file read/free callback 读取文件，
取消、过时页面、权限或容量失败均不提交候选。脚本自行构造的 File/Blob 仍只保留 Browser
内存 metadata，不能绕过该公共边界生成上传 body。

内置 controls 页面有离线 GET 表单，提交成功会在地址栏显示编码后的查询并重新载入该页。

带 id 且已布局的 `contenteditable` editing host 现在也
投影为同一窗口体系下的原生多行 EDIT；Core 保存最多 8192 UTF-8 字节的纯文本，Browser 的
`beforeinput` 可取消输入，并按 DOM id 派发接受后的 `input`。离线 controls 页的
`plaintext-only` 示例展示控件外观；但内置离线页不创建 ScriptSession，因此 HTML inline script
不执行，脚本驱动的取消、状态文字和 selection 示例尚不能在离线页验收。网络页有 ScriptSession
时，原生 caret/selection 才通过现有
Browser callbacks 同步：仅当前已提交页面中已物化的带 id EDIT 提供 getter/setter，WM EDIT 的
CRLF 索引会换算为 Browser 使用的逻辑 LF/UTF-16 偏移；鼠标拖选、Shift+方向键、焦点/捕获结束
通知 Browser，并由 Browser 去重 `selectionchange`。脚本的 `selectionStart`/`selectionEnd`/
`selectionDirection` 与 `setSelectionRange()` 可同步到 native EDIT；候选页或失效 EDIT 不提供原生选区，
Browser 保留其有界脚本回退；本批没有新增 ABI。将普通 `contenteditable` 编辑提交到 Core 时仍会
以纯文本替换其子树，不支持富文本编辑；Range/Selection 对象不在本批范围，设备端 OEM 键盘、
触摸和视觉尚待验收。

脚本 `form.reset()` 的 native 控件同步、脚本 `requestSubmit()` 与 direct
`form.submit()`、单行 EDIT 隐式 Enter、POST/multipart/dialog 以及 native file picker 仍未设备验收；
脚本自行构造的 File/Blob→multipart 仍没有公共转换入口；在无 `commdlg.dll` 的 ROM 或 Smartphone 上
文件打开/保存会自动回退到内置模态文件选择器；SIP/IME、
书签和完整 ClipboardEvent/async clipboard 仍不在范围内。
持久偏好通过 settings 页面编辑，不要求手工配置文件。

## 内部地址

页面名大小写无关，允许一个末尾斜杠；未知内部地址恢复已提交地址并保留文档、标题。
history 分别展示持久 GET 访问记录与当前标签的 Browser 导航栈，后者不跨进程恢复；
访问记录最多 500 条、每页 16 条，页内提供重读、较早记录和确认清除。
settings 原子保存主页、语言、网页视口倍率、SIP 键盘、网页 JavaScript 与多实例策略（默认禁止多实例，再次启动会激活既有窗口并转发 `--url`，`--headless` 豁免；启用多实例会警告 `positron.db` 文件锁独占导致次实例无法读写设置、历史、下载与应用数据）。downloads 提供 HTTP(S) 链接预检、
名称编辑确认、原生保存确认、进度/取消和持久记录；详见下方应用数据合同。
about 查询 CE、目标架构、DPI、视口、内存与公开 DLL ABI 版本。应用版本在 Debug 中显示
构建主机本地时间 `yyyy-MM-dd HH:mm:ss`，由工程预构建步骤冻结进 EXE，重启不变；Release
直接读取 CAB 安装写入的 `HKLM\Software\Positron\Version`。这是安装版本，不推断独立复制
EXE 的版本；未安装 CAB、值缺失或格式异常时显示“未提供”。DLL ABI 独立显示，不使用 CAB
版本替代；其他系统信息查询失败显示“不可用”。不修改 CAB 的版本规则或 EXE 文件版本资源。

地址栏直接输入 `positron://quit` 会正常退出；网页链接、脚本、启动参数、重定向、表单和
历史重放不能执行该命令。它不创建页面或 history 项。restart/kill/hang 尚未实现。
存储与真实下载的后端进入条件见 [接线设计](INTEGRATION_PLAN.md#后端进入条件)。

## 界面语言

启动时从 WM6 的 UI 语言选择 EXE 私有资源：简体中文（中国大陆、新加坡）使用 `zh-CN`，
其他语言统一使用 `en-US`。菜单、softkey、状态栏标题、启动错误框及全部内部页面都随该选择切换；
资源直接嵌入 `positron.exe`，stage 目录不需要语言文件。
语言在进程启动时确定，设备语言改变后需要重启应用。Browser DLL 的
`navigator.language` 等语义不在本应用批次内修改。

## 构建与运行

从仓库根目录使用正式入口：

```bat
scripts\build.bat Debug rebuild
scripts\stage.bat Debug C:\WMShare\Positron-app
```

stage 目录中运行 `positron.exe`。同目录必须保留本次构建对应的十一个公共 DLL（含按需懒加载、常态零 Slot-0 占用的 `positron_media.dll`）、可选多 ISA 加速插件（ARMV4I 为 `positron_accel_{armv5te,armv6,armv6_vfp,armv7}.dll`）和 `fonts\`；不要把 `test_host.ini` 当作应用配置，也不要从不同 stage 目录混用 DLL。应用现已接入共享内存 HTTP Cookie jar、只读内置 Bootstrap 字节码缓存 `positron_bootstrap.pbc`、Runtime API v1–v4（含 `standalone` 独立窗口、`icon` 纯资源图标 DLL、声明式 `ui.softkeys`、`network.http`、`clipboard.write`、`media.playback`）、`--play <路径或URL>` 懒加载内置播放器以及 `--headless`/`--accel=`/`--force-ce5-shell` 等开关；详见 [Runtime 宿主](RUNTIME_HOST.md)。

### 启动参数与无人值守验收

应用可以从 WM6 快捷方式、`CeCreateProcess` 或设备门接收一次性启动参数：

```text
positron.exe https://example.com/
positron.exe --play "\Storage Card\video.mp4"
positron.exe --url https://example.com/ --click "#menu"
positron.exe --url https://example.com/ --eval "document.querySelector('#menu').click()"
```

不带参数读取已保存主页，默认或不可用时为 `positron://newtab`。URL 也可以写成 `-u` 或 `/url`；`--url=`、`-u=`
和 `/url=` 形式同样受支持。没有显式 scheme 的网络 reference 继续交给现有 HTTP resolver；
`positron://` 只允许应用自己的离线页面，其他 scheme 在启动时拒绝，不会静默降级或执行。

`--eval`/`-e`/`/eval` 只接受一个不超过 8 KiB 的 UTF-8 脚本，并且必须与网络 URL 一起使用。
`--click`/`-c`/`/click` 是同一能力的便捷写法：它接受一个不超过 512 字节的 CSS selector。
应用先对简单的 `button`/表单按钮 selector（标签、一个 `#id`、类名和有界属性条件）走与真实
点按相同的 native-button transaction；其他 selector 等价于在页面脚本中执行
`var e=document.querySelector('selector');if(!e){throw new Error(...);}e.click();`。
`--click` 与 `--eval` 不能同时出现；需要点击后再做其他动作时，使用一条有界的 `--eval`。

无论是 `--click` 生成的脚本还是 `--eval`，都在首个候选页面完成资源提交、布局和 `load`
生命周期后执行一次。若还要等页面自己的异步初始化，可以在 `--eval` 中显式使用有界
`setTimeout`，例如
`setTimeout(function(){var e=document.querySelector('#menu');if(e){e.click();}},1000)`。
脚本复用页面已有的 Browser ScriptSession、固定预算和 DOM/Event 合同；它不是通用站点
自动化层。native 快路径只覆盖已布局且可交互的表单按钮；复杂 selector、非表单节点仍受
现有有界 DOM bridge 限制，不能把失败当成成功。目标不存在、selector 非法、
点击桥拒绝或脚本超预算都会记录为启动自动化失败，不伪造页面成功。应用不会把命令行脚本
持久化到 history 或页面状态。命令行中的 URL/脚本应使用 WM6 shell 的双引号，内部双引号
写成反斜杠转义形式。

这组参数属于 EXE 私有自动化入口，不修改公共 DLL ABI，也不读取或修改 `test_host.ini`。设备门
调试脚本可用 `-AppArguments` 把同一字符串传给 `positron.exe`；普通用户启动不会自动执行
测试选择或 fixture。

## 阶段 A/B 验收

### 应用数据与下载

普通 Debug/Release 使用 EXE 同目录的 `positron.db`，设置、访问记录与下载记录共用一个
DB worker 和迁移序列，但各有类型明确的表。历史和下载复用 Core 记录列表组件，
不增加页面专属软键菜单。语言在重启后生效，JS 开关仅影响后续网页候选。

在 downloads 页输入显式 HTTP(S) 地址并点“下载”。后台检查成功后自动打开 WM6 保存框，
传入完整建议文件名，用户确认新路径；失败不弹框，只在页内提示。
保存框只列“所有文件”，应用没有默认扩展名或自动补全，也接受无扩展名。当前 ROM 的
系统 Name 控件仍会隐藏最后一段后缀；完整名显示/自由修改后缀尚未解决，替换保存框已按
用户决定暂缓，见 [限制](../.agents/KNOWN_LIMITATIONS.md#native-控件sip-与设备-ui)。
缺名须在页内补齐后再点下载，不猜 bin/index.html。修改 URL 后下次下载会重新检查，
取消或旧结果不能弹框；切换标签撤销自动弹框意图，返回后需再次点击。保存框取消不建任务。
进程最多一个预检（30 秒），不创建文件或记录；真正下载另发 GET，最终响应头与预检
不符时在正文写入前拒收并提示重新解析。匹配元数据不保证正文相同。
HTTP 404、远端变化与文件保存失败分别显示，不将错误页发布为成功文件。
最多两个任务、一个传输，按接受顺序排队；每次限 32 MiB/120 秒，使用公开流式 API，
HTTPS 保持链/hostname 校验。未知总量显示字节数而非虚构百分比。切页不取消任务，
退出协作取消并等待网络/文件线程与持久终态，再排空共享 DB。已有目标绝不覆盖，
不会自动执行下载文件；网页自动下载、Range/续传、压缩、Cookie/认证、POST 不在首版。

完整传输、Flush/关闭、COMMIT 发布中、同卷改名、COMMIT 完成依次执行；记录失败不报成功。
重启将未结束记录标为中断，显示文件是否可访问，不自动恢复或删除遗留文件。
记录最多保留 500 条结束任务、每页 16 条；确认清除只删除结束记录，保留所有文件、
设置与访问记录。文件系统和 DB 不是联合原子事务，真实断电/FULL/I/O 故障仍未验收。
已结束记录可“重新下载”或确认“删除记录”：前者重新检查原 URL、再次选择新保存路径，
不续传、不覆盖旧文件；后者仅删选中的记录，保留最终/临时文件。活动任务不提供这两个动作。
满页操作均支持键盘焦点，右软键菜单保持固定。
完整策略见 [应用数据设计](APPLICATION_DATA_PLAN.md)。

显式 Debug 参数 `--selftest-settings-storage` 单独验证私有 DB worker，不打开浏览器窗口；
必须使用匹配完整包，同目录保留对应 `positron_db.dll`。它只写入本次新建的
`\Temp\Positron-settings-<pid>-<tick>`，关闭后精确清理，不触碰用户设置。
日志为 `\Temp\positron-debug.log` 的 `settings-storage selftest OK/FAILED`，失败清理会保留目录。
运行前仍需协调设备门并确认其他 Positron 已正常退出，不能并行覆盖其诊断日志。
`--selftest-settings-services` 是另一独立 Debug 入口：使用内存数据库与独立 Browser session，
验证固定 read/write 方法、可信身份拒绝、八项容量、延迟交付、tab/generation 隔离、撤销后
写入排空和回调异常不重试。它不创建实际设置页，也不证明文件 FULL/I/O 故障恢复。

完整 Debug 包经正式 `device_gate.bat -ModuleAuditOnly -PreserveDeployment` 部署后，使用
32 位 Windows PowerShell 运行 `scripts/app_settings_gate.ps1 -RunRoot <绝对验收目录>
-ConfirmedExclusiveWindow`。目录须是本次 `tmp/device-runs/<时间>-app-settings-<名称>`；
脚本先核对当前 EXE 和十一个 DLL 与 stage、设备回读的 SHA256，串行启动两组夹具，验证精确 PID/
终态、关闭后的无 DLL 引用与无新增 crash，并保留包与证据。不构建、选择设备或强杀进程。
文件故障门按用户决定暂缓，不将正常重启或内存 fixture 当作断电恢复。
线程、预算和后续可信前端边界见 [后端设计](INTEGRATION_PLAN.md#后端进入条件)。

`scripts/app_downloads_gate.ps1` 使用新鲜 `app-downloads-*` 正式 Debug 部署，串行验证
2 MiB 流式内容、中文文件路径、排队/取消/non-2xx/不覆盖、v3 升级、重启中断/清除、
16/4 分页、共享偏好/历史保留、所有者拒绝、设置相邻门与真实页输入/路由。
同一门要求预检缺名/拒绝/取消/代际守卫、最终头变化零正文，以及真实 native 输入的
异步解析、名称校验和 URL 修改失效日志；另检查自动保存续接只触发一次、真实建议扩展名、
失败/过时无弹框和取消无任务。Debug 夹具替代 picker 并观测初始化值，不冒充真实 GUI 验收。
完整 PNG/ZIP 名称与无扩展名 README 均核对 NULL 默认后缀及所有文件筛选。
记录操作门另检查单条删除/活动与不存在ID守卫、保留真实下载文件、重新预检/取消不建任务，
以及16条记录共32个动作和14个页面链接的完整46项焦点；保存和确认框仅在显式Debug夹具中替代。
输入框采用继承字体、自然行高和容器宽度，
不固定像素高度或文字偏移；检查实际 EM_GETRECT 能容纳字体，不仅检查客户区。
记录字段另有 96/128/192 DPI、窄宽视口的顺序/不重叠/文字保留断言，历史和下载共享组件。
必须通过当前 PID 正常退出后的零引用、完整包 SHA256 与 crash 门；`-LeaveOpen` 才在末尾
普通启动 downloads 页供人工复核。原生保存对话框、触摸、SIP、旋转和真实 HTTPS 仍须人工。

### 页面与交互

Debug 诊断默认不记录每次 DOM getter，避免同步 I/O 淹没真实交互。需要详细 bridge 取证时
可显式编译 `APP_DEBUG_DOM_TRACE=1`；普通性能测量保持关闭。低频日志包含导航/脚本结果、
mutation、重排分段和控件同步/绘制耗时，设备文件仍限制为 128 KiB，并在应用退出时关闭。
`scripts/debug_capture.bat -ForceTerminatePositron` 会保存旧日志并等待精确清理 helper 的
成功摘要后再启动新包；共享冲突或摘要缺失不能当作新包已运行。

在 WM6 Professional 设备或模拟器上确认：

内部页面自动导航门复用新鲜 Debug 部署，不再构建或重复复制 DLL：

```bat
scripts\internal_pages_gate.bat -RemoteRoot "\Storage Card\Temp\Positron-device-gate\your-run" -LocalRunRoot tmp\device-runs\your-check -ForceTerminatePositron
```

该门会精确关闭 Positron 并逐页重启，验证实际提交、章节定位、无 ScriptSession 和崩溃记录，
最终保留 newtab。手工还须检查地址栏未知地址保留标题、菜单、history 点击/刷新/前进记录、
键盘焦点、中文显示、旋转/DPI，以及直接 quit 和加载中 quit 的正常退出。

多标签先在 controls 填写输入并滚动，再从左软键新建另一页，往返切换确认内容、位置和
地址栏未提交输入保留；分别在两页导航，确认各自后退/前进互不影响。加载时切走再返回，
确认后台完成不覆盖可见页，关闭加载页不影响其他标签；检查四页上限、关闭最后一页回到
newtab、多页加载中退出，以及旋转/SIP 后切回隐藏页的控件位置。真实触摸/输入不由 Debug
自动消息自检代替。

1. 在英语设备和简体中文设备上分别直接启动 `positron.exe`，不出现测试选择界面，确认起始页、
   地址栏、softkey、菜单和状态栏标题使用对应语言；在其他语言设备上确认回退英语；
2. 点按对应语言的键盘与焦点页面链接，再用 Back/Home/Menu 返回或退出；
3. 在页面区域点空白，窗口仍保持打开；拖动滚动条或使用方向键/PageUp/PageDown，页面
   位置随之改变；
4. 只用硬键盘/方向键时，用 Tab 经过 native 控件；页面获得焦点后用 Up/Down 选择链接、
   Enter 激活；
5. 地址栏中输入 `positron://controls` 或 `positron://welcome`，按 Enter 导航；确认 `controls`/`welcome`
   快捷输入仍可用；在 `controls` 页分别点击或用
   Tab 进入文本、密码和多行文本框，输入、退格、Delete 并离开焦点；先清空 required 字段按 Enter，
   确认 invalid 事件及默认滚动/聚焦反馈；在网络 ScriptSession 页面取消 invalid，确认宿主反馈被抑制。
   在单行 q 字段填入有效值按 Enter，确认与默认 submitter 的 GET 结果一致，在 textarea 按 Enter
   则只插入换行；确认页面值、
   光标焦点和滚动位置保持一致；再分别操作单选和多选 SELECT 以及 checkbox/radio，
   确认选择、checked 状态和 radio-group 规则回写页面，Space/Enter 不产生重复切换；点按普通
   按钮后再按 Space/Enter，确认不导航也不提交；在 URL-encoded GET 表单中先清空必填项并按 Enter，
   确认 invalid 默认反馈可取消、地址和页面不变；填入值后按 Enter，确认页面重新加载且地址栏包含 Core 编码的 `q`、`scope`
   和默认 submitter `mode` 参数。再修改 reset 示例的文本、SELECT 和 checkbox，激活重置按钮，
   确认初值恢复。内置离线页面不执行 inline script；`beforeinput`/可取消 submit、脚本选区和
   option mutation 应在启用 ScriptSession 的网络页面上另行验收。滚动、旋转和页面切换后没有残留
   native 控件；
6. 编辑地址栏时按 Backspace 删除，按 Escape 取消编辑并恢复已提交地址；
7. 菜单中的 `Exit`/`退出` 真正结束应用，重复启动/关闭不新增崩溃。
8. 在设备网络可用时输入绝对 `http://` 或 `https://` 地址；加载期间旧页面保持可见，
   成功后才替换页面。检查一个包含 inline/classic external script 的页面：脚本 DOM
   mutation、事件监听和 timer 在提交后生效，并让 click listener 更新页面确认按钮事件到达；
   对有效 native submit button 检查 click→validation→submit 顺序，并用 click/submit
   `preventDefault()` 确认取消后没有 GET 请求；对无效 native submit/Enter 确认 `invalid` 先于原生
   reveal/focus 反馈，`invalid.preventDefault()` 可抑制该反馈；对带 id 的脚本表单调用
    `requestSubmit()`，检查 required 校验、取消 submit 不发请求、显式 submitter 参数及相对 action
    生成的 URL-encoded GET/POST；调用直接 `form.submit()` 时确认它跳过 validation、submit 事件和 submitter，
    即使 required 字段无效也只把 Core 成功控件数据交给对应的 GET/POST/multipart/dialog 动作；候选失败仍保留旧页。
    验证 multipart 的 native file picker、取消/权限/超限失败，以及 `method="dialog"` 的 returnValue 和 close 事件。
    脚本错误、optional script/image 失败、
   取消或输入另一个地址时不显示半成品页面，旧页面仍可用。对带 id 的脚本表单调用
   `form.reset()`，分别验证 reset 事件以该表单为 target、`preventDefault()` 保留原值，以及
   允许默认动作后 Core 值和 native 控件恢复初值。

真实设备的触摸命中、SIP、旋转、DPI 和 OEM 键盘行为仍属于人工验收；本阶段不把桌面
构建或 synthetic 消息当作这些门的替代证据。
