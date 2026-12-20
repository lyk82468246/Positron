# 当前交接

本文件只保存当前事实、候选、风险和唯一下一步。稳定边界见 [架构](../docs/ARCHITECTURE.md)、[能力矩阵](../docs/CAPABILITIES.md) 和 [测试合同](../docs/TESTING.md)。

## 使命与当前目标

Positron 为 WM6 / CE 5.2 ARMV4I 提供十一个资源有界、稳定 C ABI 的公共 DLL 及独立消费者 positron.exe。Runtime 已具备元数据/app 引用、开发目录/只读资源及受限开发存储，JSON 提供严格解析/有界标量编码；产品语义属于 DLL，test_host 只拥有 fixture/接线/断言。旧ABI/消费者及应用v1–v4表保留，EXE 主库 v5 引入安装表，v6 引入更新登记，v7 引入 `app_preferences_ui`（SIP 自动升降与键盘避让独立开关）；EXE 目录空资源、SQL 页面队列与 SDK 已通过自动门，Notes Debug 交互人工基本通过。

Media 的 WAV PCM8/16 与 IMA、短小 H.264/AAC/MJPEG/MP3、TS/PS MPEG/MP2 与 AMR-NB/WB、MPEG-4 Part 2、AVI H.263、FLV H.264/AAC 和 H.264 Annex-B 解码/守卫合同已有双配置设备证据；单流时钟、固定 ADTS 变化拒绝与有界 MP4 混合源时钟保持，实际设备音频时钟同步仍未实现。Fragment CSS 坐标和 DB 契约验收继续有效。既有 EXE 人工门仍为 About 章节位置、Debug 构建时间和 Release CAB 安装版本，分别验收，不改变打包版本规则。

用户已确认 WinWorld 菜单展开/收起、SVG 与作者按钮外观正常；性能修正后的实际展开/收起不超过约 2 秒，期间地址栏与菜单可响应。不要恢复旧的“按钮无响应/图标仍损坏”假设；Release 点按耗时对照仍未完成，不把 Debug 体验扩大为全部设备的保证。

WinWorld operating-systems 图片尺寸修复已通过双配置自动门及用户实页视觉验收；本项关闭。脚本长调用、Debug 默认预算及失败策略仍待处理，不由媒体门替代。

## 当前代码与所有权

分支 main；Core 自然高度及应用输入框字体/内边距修正已获用户“基本正常”确认。
HTTP 预检/命名/匹配属于 HTTP DLL；下载任务、用户确认、文件策略与 v4 应用表属于 EXE。Media 独立验证见下方。

内部注册表区分 newtab/about/history/downloads/settings、version/system 别名、quit 命令及原 welcome/controls。内部页使用双语嵌入资源、Core 渲染、48 项有界焦点目录，不请求外部资源；只有可信 settings 创建最小服务 ScriptSession。启动/主页读取完整偏好，新标签仍为 newtab。history 展示持久 GET 访问记录与独立的 Browser 导航栈文本；动态 HTML 上限 128 KiB。quit 仅允许地址栏直接提交，沿既有 WM_CLOSE 关闭流程。设计与后端进入条件见 [接线计划](../positron_app/INTEGRATION_PLAN.md)。

## 候选与验证证据

### Archive ZIP 读写已验收

独立 `positron_archive.dll` 固定 miniz 3.1.2；[公共合同](../positron_archive/README.md)不依赖 Runtime/系统 ZIP。
正式双配置与 TEST1375/1376/999 各 3/3 PASS，Archive 路径、完整日志、空间/零 holder/crash 通过；
设备 ZIP 回拉后的 Python 解包与桌面 7-Zip 校验通过。证据分别见
[reader](../docs/history/ARCHIVE_READER_ACCEPTANCE.md)及[writer](../docs/history/ARCHIVE_WRITER_ACCEPTANCE.md)。
writer 同步添加条目、块间取消，Finish 后由宿主提交；PXI 消费 Archive，HTTP 已接 gzip。

### Runtime 当前验收与安装边界

Runtime 版本化读取、资格检查及资源发布与恢复均通过双配置设备门，证据见[资格验收](../docs/history/RUNTIME_RESOURCE_UPDATE_CLOSEOUT.md)与[发布验收](../docs/history/RUNTIME_RESOURCE_UPDATE_PUBLICATION_ACCEPTANCE.md)。EXE schema v6 事务登记、Notes 资源更新与同次恢复通过 Debug 两进程门，原笔记保留。双配置构建通过。证据见[更新验收](../docs/history/APP_PXI_UPDATE_ACCEPTANCE.md)。

CAB .pxi 关联已验收，静默 E_FAIL 仍待定位；证据见[PXI取证](../docs/history/APP_PXI_ACCEPTANCE.md)。


开发目录、资源/SQL队列与SDK合同见[Runtime README](../positron_runtime/README.md)，EXE平台与逐页授权见[Runtime宿主](../positron_app/RUNTIME_HOST.md)。实例按原标签绑定，不按URL授权；候选取消撤销其服务，旧页保留。空CSS/import/JS、回滚/隔离/关闭已有设备门，OS/DPI仅对原运行有效；旧空资源失败与修复见[取证](../docs/history/EMPTY_RESOURCE_REVIEW.md)。

Notes真实CRUD、搜索、四页、重开及双目录隔离已有四进程门；完整哈希、正常退出/crash及夹具边界见[页面验收](../docs/history/NOTES_UI_ACCEPTANCE.md)。Ex8 DOM write已补齐保存状态，原用户库/快捷方式未动。Positron Notes Check.lnk指向notes-one，首屏/分页/输入/保存/重开/删除/SIP/旋转/拒绝人工基本通过，双语和Release普通启动仍待验收。

旧two-1启动FAIL未关闭。新Debug双进程PAGE_PASS且Runtime/DB错误均0、哈希/冷备份/正常退出通过，但未复现旧因；不能追认旧失败。原EXE身份/存储位置、具体PID与数据变化见[启动取证](../docs/history/RUNTIME_STORAGE_STARTUP_REVIEW.md)。旧CE5.2.318的mkdir183/CANTOPEN仍未知，新设备公共合同通过不抵消旧失败；再次失败先取非零调用/VFS快照，不删库或重试SQL，不重开FULL/断电门。

冻结目录首次安装主库v5、精确CAS、原生确认/恢复及独立installed启动已接入，自动及Debug确认/拒绝/保存/免提示重开人工门通过；证据见[EXE安装验收](../docs/history/APP_RUNTIME_INSTALL_ACCEPTANCE.md)。恢复UI、双语/Release仍待人工。

PXI 已接 --install，Archive 完整 CRC 输出后复用首装链；128 条目/4MiB/256 对象，确认前仅清本次可验证对象，意图后保留引用资源。自动门、普通中文包确认/READY/独立启动、免提示重开和作者打包设备门已通过，保存/拒绝及 Release 人工边界见[PXI 取证](../docs/history/APP_PXI_ACCEPTANCE.md)。原设备 Notes 未迁入；当前设备原包已在本轮收尾恢复，不覆盖用户数据。

### Core 单行文本输入框自动高度已验收

旧 Core 空 input 在设备上为 140×0：text/password replaced gadget 没有文本子树，
auto height 未获自然高度。Core 的 inline-block/block 路径现使用 computed line-height，
保留作者 height/min/max、box-sizing 与零值；ABI/所有权不变，无 EXE 固定高度。
调用、TEST1346 与字体验收边界见
[Core README](../positron_core/README.md#单行文本控件尺寸)。

正式 Debug `tmp/device-runs/20261007-211227-core-height-debug-pass/` 与 Release
`tmp/device-runs/20261007-211519-core-height-release-accepted/` 各 23/23：
65–69、100–104、1056、1101、1105–1108、1172–1175、1330、1346、999。
唯一 PASS、零 ERROR/FAIL、Core 路径/完整日志/crash PASS，无 dump；320×320、128 DPI
DeviceEmulator。SD 匹配 stage、双空间及新 guest 零引用通过，回收后清理当前包，无强杀、
重连或删库。C89/审计与串行两配置 build 通过；App/Media 未提交代码未纳入提交。


### Core 选择性长文本断行的设备边界

合同见 [Core README](../positron_core/README.md#选择性长文本断行)。原 480×640、
192 DPI 双配置 11/11 证据保留于 7596ddf1 与本地日志，不扩大为全部 ROM/字体保证；
EXE 历史页人工结果见下方。

旧 128 DPI 仿真器 TEST1345 曾返零 fragment（见旧日志，不外推该 ROM）；当前 96 DPI 设备双配置 2/2 PASS（20261127-141353/142442）。

### EXE 访问历史与滚动像素修正通过

持久 GET 记录最多 500 条/每页 16 条，读取按 tab/请求/generation 隔离，确认清除全局失效
缓存。存储、真实导航与固定右菜单已获设备/用户验收；历史操作只在页内，不删用户文件。
稳定策略见 [应用数据设计](../positron_app/APPLICATION_DATA_PLAN.md)。
单删已人工通过；绑定ID/COMMIT后全标签失效保持，不影响导航栈。
历史搜索消费原DB接口，文字匹配/预算/分页/输入与应用查询分离合同见应用数据设计，不改schema。
`tmp/device-runs/20261021-195333-app-downloads-name-review/` 五进程PASS：中文/ASCII/字面SQL与通配符、
查询复制/过滤游标/超限及队列、原生回车/键盘链接/旧结果隔离/编辑选区保留/显示全部；旧单删与下载门保留。
双语44焦点/断行与字段门通过，固定48容量不变；Debug/Release/CAB、C89、离线17项与Release夹具排除通过。
最新用户闭库为 `tmp/device-runs/20261021-history-fixture-user-data/`，原远端用户库未修改，不得恢复旧库复活已删记录。
历史操作键盘来源仍限当前可信文档。
用户已确认隔离80条历史夹具测试通过并退出；范围/预期见[历史验收](../docs/APP_HISTORY_ACCEPTANCE.md)，
不外推全部SIP/旋转/OEM。闭库/零引用证据在 `tmp/device-runs/20261022-history-fixture-accepted/`；
库仍为80条。全局日志却来自旧settings包，不作为本次操作日志；原用户库/备份未覆盖。

旧完整UI的两次scroll-paint失败保留：window2/dpi96/move0/pixel0,0为2701493而非16777215。
当前未改产品的基线 `tmp/device-runs/20261022-143952-app-scroll-probe-baseline/` 已通过像素段，
但完整门超90秒，用户正常退出；不追认为全套PASS。旧普通启动误等newtab的脚本错误已修正。
诊断包 `tmp/device-runs/20261022-144342-app-scroll-scene/` 只改Debug夹具：失败在隐藏前记录
visible/foreground/命中/WM_PAINT次数/DC clip，独立 `--selftest-scroll-paint` 不联网、不读DB。
app-history-scroll-two/three均PASS：96/192 DPI、九组精确像素、10/10哈希、退出零引用、无新dump。
当前设备320×320/128 DPI；旧间歇像素失败未复现、根因未定，未改正式绘制或放宽断言。
首个定向门抢在清理前取快照而FAIL，现仍在原30秒内等待退出；旧失败不抹除。无应用留运行。
正式Debug/Release及C89通过，Release无新诊断；CAB首轮抢读失败的日志保留，正式重试通过。

Core选择性断行已落实[请求](../positron_app/CORE_TEXT_WRAP_REQUEST.md)，EXE不改写文字/隐藏横轴。
旧CE双轴ScrollWindowEx报ERROR，已改单轴顺序移动、失败全视口补绘，不增加layout；
无证据的位图原点假设已撤回，旧截图/失败细节见Git。

旧 `tmp/device-runs/20261006-235934-app-scroll-axis-final/` 像素/IANA历史/crash门及用户双轴/斜向
拖动无花屏通过，断行/固定菜单复测通过，不外推全部OEM。旧失败见Git。
500条裁剪仅离线SQL证据；FULL/I/O/断电暂缓不重开，新设备门重审引用。

### EXE 完整设置与启动策略

可信 settings 通过原生 EDIT/SELECT/toggle 原子保存 v3 完整偏好；
URL/语言/脚本策略、worker 与失败保留合同见应用数据设计及接线计划。
启动激活空窗体，异步读取至多两秒后确定语言与首页，显式 URL 优先，无默认页闪现；
不可用/超时关闭网页 JS，迟到结果只更新缓存。语言重启生效，JS 开关按候选固定，
不影响现存 session 或 CSS/图片，可信设置页仍可保存。EDIT 值/disabled 投影已补；
仅成功 value 写入同步原生内容，普通 mutation 保留输入/选区。

升级/恢复、URL 预算和 JS 策略已有独立门；语言用 selectedIndex 初始化，不改 DLL setter。
Core [输入框请求](../positron_app/CORE_TEXT_INPUT_HEIGHT_REQUEST.md) 已落实，EXE 继承字号、
`line-height:normal`/上下 2 CSS px 内边距（兼容 96 DPI 下 `EM_GETRECT` 完整容纳字体高度），不设固定高度或偏移。
v7 `app_preferences_ui` 为设置页增加 SIP 自动升降与输入避让独立开关（默认开、即时生效），同批补齐 P0 UI/UX（原生 `MessageBoxW`、停止加载、裸域名补全、DPI 滚动、`PCore_FocusTarget*Ex` 统一方向键聚焦）及系统主题配色/对比度/GDI 兜底回退（Core UA 按钮见 `d0e7ede3`，EXE 补齐地址栏与焦点框回退及 `WM_SYSCOLORCHANGE`）。自动门 `core-focus-p0`（6/6）、`app-settings-live-sip5`（4 进程）、`app-downloads-p0-ok`（5 进程 + 12 套件）全过；主题回退批双配置与 15/15 PE+CAB 通过、Core 9/9 及全部 EXE 自检 OK，但受模拟器 `vcefsd.dll` 外部转储干扰待零转储复验。真实 SIP/IME/旋转/弱网留人工复核。

### EXE 下载预检与共享记录通过自动门

消费 HTTP `9f282b56`；隐式Probe/一次UI保存续接保持。传入完整建议名，仅所有文件筛选、
NULL默认后缀，应用不限制/自动补全后缀，无bin猜测；系统Name实际隐藏后缀，修正暂缓。
其余代际、取消、失败、退出、额度/v4/journal/不覆盖合同见应用数据设计，不改DLL或存储。

已结束行新增重新下载/确认单条删除，稳定ID匹配当前快照；DB绑定ID并保护活动行，缺失ID幂等。
重下复用原URL但重新Probe/选新路径，旧记录/文件不变；COMMIT后全局失效缓存，不依赖发起页存活。
仅EXE/私有store接线，不改DLL/ABI/v4表；固定48焦点容纳16行32动作和14页面链接。

先行重下/单删五进程门及失败证据见Git；本轮相邻门保留新预检/取消无任务、活动/非法ID保护、
文件保留、46焦点和多DPI断言。Debug确认/保存替身不等于GUI；Toolhelp仍须完整零引用，容量/预算不变。

用户已验证单端点HTTPS图片保存。系统Name隐藏后缀证据在
`tmp/device-runs/20261013-140646-app-downloads-native-probe/native-picker/native.log`；
完整file.arbitrarysuffix显示file，所有文件/NULL filter均隐藏。OFN_PROPERTY探针整体FAIL。
用户暂缓替代，不恢复默认类型/自动补后缀/CE不支持hook，临时探针已撤回。
用户已确认删除与重新下载均通过，PID3603669138正常退出；不再作为未解阻塞。
手动重下日志已进入Probe，旧闭库路径见Git；Debug点按/分段日志保留，Release排除；用户专用探针已撤回。
离线设置/访问31项与4个源码反例过；旧输入/构建失败保留，触摸/SIP/旋转/故障门不变。

### EXE 多标签自动门通过，人工入口已更新

EXE 单窗口最多四个独立 AppTab，左软键 Tabs/标签页包含后退、条件前进、页面目录、条件
New tab、刷新和关闭；右菜单不重复后退/前进/刷新。前进只在当前页 Browser history 有目标
时显示，刷新紧邻关闭上方。每页独立 DOM/styles/session/history/native 控件、输入选区和滚动位置。后台仅继续
网络，隐藏页解析/脚本/提交待激活；共享窗口消息携带不复用 tab ID，候选 timer ID 进程唯一。
关闭先协作取消并等待 worker，slot 排空后释放；最后一页关闭先创建 newtab，应用退出关闭全部。
页面 teardown 先于 native/session 释放，关闭期间拒绝 queued timer。未改 DLL/ABI 或增加 IPC。

旧页EDIT透出源于全局context覆盖，现按父HWND找owner并保护初始化/销毁顺序；证据见Git。

先行多标签包 `tmp/device-runs/20261004-175348-app-tab-menu/` 的完整自检、哈希/引用/crash门通过，
旧PID已退出。覆盖菜单顺序/条件前进、跨标签状态、刷新/分支history、切回原生控件编辑及绘制、
容量/beforeunload/worker/timer/stale/失败/关闭；详见Git。真实菜单、网络、旋转/SIP、内存压力
及多页退出仍待人工；先行native-edit超时不追认通过。

相邻 Debug 门 `tmp/device-runs/20261004-093134-app-tabs-adjacent/` 为
`136,407,1080-1083,1134,1327,1336,1338,999` 的 11/11 PASS，完整日志、唯一 TESTBENCH PASS、
零 ERROR/FAIL、Core 路径及 crash_check PASS；回收后本轮远端目录已删除。
串行正式 Debug/Release build/CAB、C89、审计及 Release 诊断排除通过。VS2008 msenv.dll
自身崩溃的失败日志在 `tmp/app-tabs-build-failures/`，重试恢复，不计作 rebuild PASS；用户授权
后只终止已核对身份的崩溃 devenv PID30144，未终止其他构建或设备进程。
失败包保留，未扩大预算；并行 Media 文件不纳入本批提交。

### Core HTML 图片尺寸自动与实页视觉验收通过

Core 以有界 presentational hints 处理 img width/height，作者 CSS 仍可覆盖；修正直接 flex
图片丢失 replaced object、自然宽度覆盖声明尺寸、192 DPI auto 半尺寸，以及尺寸属性 mutation
后旧布局未失效。公共 ABI、EXE、Browser、Image/HTTP 接线不变，cache 自然尺寸不变。
稳定合同见 [Core README](../positron_core/README.md)，根因和夹具边界见
[尺寸取证](../docs/history/CORE_IMAGE_DIMENSION_REVIEW.md)。

Debug `tmp/device-runs/20261004-004226-core-image-dimensions-debug-final/` 为
`19,20,39,42,1313,1315-1319,1330,1340,999` 的 13/13 PASS；Release
`tmp/device-runs/20261004-004331-core-image-dimensions-release-final/` 加 TEST13 为 14/14 PASS。
唯一 TESTBENCH PASS、零 ERROR/FAIL、完整日志、Core 路径及 crash_check PASS；240×320、96 DPI
DeviceEmulator 上 TEST1340 独立覆盖 96/192 DPI。两个配置均在 SD 部署，双空间预检与
guest holders=0 unavailable=0 通过；Debug 本轮目录删除，Release 删除失败保留。
C89、审计和串行正式 Debug/Release build 通过，既有上游警告保留。

WinWorld 视觉证据在 `tmp/device-runs/20261004-004714-core-image-winworld-app-review/`：
完整 Debug 包、module audit、EXE/九 DLL SHA256 10/10、实际 operating-systems 提交、
image scan=7/7、resources=6/6/0/0 与 crash dumps=0。辅助 smoke 误匹配字段的超时经
只读复核修正，未重复启动。用户已明确确认四张 PNG 实页视觉通过，不由离线尺寸断言替代，
也不外推到所有页面/OEM/高 DPI；该应用已为标签开发正常退出，不再作为当前人工入口。

### EXE 地址栏复用与加载标题自动门通过

EXE 私有 AppAddressBar 在同一矩形交替显示 GDI 展示层和原生 EDIT；非编辑时加载显示网址与
循环填满/清空、结束显示标题，长标题按实际字体往返滚动，无标题回退网址。点按/Tab/菜单
切回 EDIT；原生 EDIT 始终存网址，提交仍走原地址路由。编辑期间后台提交不覆盖输入或选区，
Esc/失焦后显示最新有效地址。160 ms 系统 timer 只重画地址栏，填充周期为 4 秒，短标题和编辑状态停止；复用有界
双缓冲，不触发页面 layout/paint 或脚本 checkpoint。DLL、ABI 和导航资源语义未改。

EXE 私有 AppLoading 的原生标题现仅显示双语请求/
DNS/连接/TLS/发送/等待/响应头/正文/重定向，以及 HTML/脚本/样式/图片/排版/绘制阶段。
主文档 GET/POST 订阅公开 PHttp_*UrlEx2 observer；子资源保留宿主资源阶段，WinInet 合并
通知只显示通用请求文字。COMPLETE/FAILED 不冒充页面完成、不改变 Browser gate 或重试。
标题栏前缀动画已移除；worker 只写自身原子展示字段，250 ms UI timer 只显示当前 generation，
仅阶段文字变化时更新。成功首次绘制后显示本地化应用品牌 `Positron Browser` / `Positron 浏览器`，
文档标题仍显示于地址栏，失败沿原快照回滚。不触发 layout 或脚本 checkpoint。
Debug 自检覆盖 observer 映射/合并/终态与 size/version 拒绝、纯阶段文字和容量；独立候选夹具
验证正文进度、stale 隔离、标题更新不增加布局和成功标题恢复。诊断与夹具不编入 Release。

用户确认填充动画观感正常，但点按编辑会回到未刷新的旧页，并非仅动画暂停。EXE 消息分派
现将地址栏 EDIT/展示层和私有 worker 消息与 CommandBar/IsDialogMessage 过滤隔离，原生 EDIT
通知不作菜单命令。Debug 新增 focus-only 与 explicit-submit 诊断；候选夹具经生产消息分派验证
B 加载中点按编辑但不提交，generation/history/旧文档/session 保留，B 完成且输入和选区不变；
只有显式 Enter 提交 C 才替换 B。真实触摸回滚原因仍待新日志确认，不以自动消息证明已根治。

英文品牌已修正为单数 Browser，先行品牌包已由用户退出；构建失败日志保留在
`tmp/app-brand-build-failures/`。真实点按后 B 继续提交、中文 IME、动画开销和旋转仍待人工。
日志脚本误传 Action 曾重启旧包并删除日志，用户已退出；只读抓取必须用 PullOnly，
不从旧启动日志推断回滚。

HTTP/TLS `3,4,999` 的先行门证据为 `tmp/device-runs/20261003-102633-http-observer/`，
空间、引用审计、完整日志和 crash_check PASS，不代表 EXE 自检；其 CabWiz 失败已由正式
Release 重试恢复，失败记录不改写。并行 Media 改动不纳入应用提交，tmp 不入 Git。

### EXE 系统信息证据与暂缓边界

系统信息稳定查询/缺失规则见接线计划；不从 CE build、AKU、PocketPC 或组件产品名猜测
WM/WEH。证据 `tmp/device-runs/20261003-091819-app-system-registry-final/` 为完整 31 文件包、
双次 holders=0 unavailable=0、EXE/九 DLL SHA256 10/10、全部所需自检、about#system 单次
提交及 crash_check PASS。正式 Debug/Release/CAB、C89 与诊断排除通过；旧进程已正常退出。

320×320、128 DPI DeviceEmulator 实读 Windows CE 5.2.23090（platform ID=3）、PocketPC、
AKU `.5.3.0`；ProductName/OSVersion error=2，四个专用键也无营销版本。组件版本函数存在，
coredll/aygshell 在 size 阶段 error=1814，不是 API 缺失。注册表未写；SDK platform-version
SPI 只报告 CE 主/次，不用作发行版本。夹具保留双语/未知 ID、UTF-16、registry 类型/容量/
终止、版本切片与 HTML 转义守卫；误拒绝 OEM 实际 WM 名称的断言已删除，最终包重新验收。
系统章节视觉和中文设备仍待人工，不沿用旧路径/PID。

OS 产品名称、发行版本和 edition 的进一步动态识别已按用户决定暂时挂起；现有查询与缺失
状态保留，不撤回 AKU 或加入版本查找表。重新开启条件见 ROADMAP 的暂缓队列；本轮导航修正
不重新开启系统信息取证，以上细项仍来自对应系统信息包。

### EXE 页面内容拖动自动门通过

用户要求无需抓滚动条即可拖动页面。EXE 私有 AppInput 以 WM6 pointer/capture 和 DPI 阈值
分类 tap/pan；页面 click 延迟到未拖动的抬起，纯双轴拖动复用 retained pixels、native 重定位、
extent clamp 与 Browser scroll 通知。取消、capture 丢失、失焦、隐藏、resize、旧页 teardown
和关闭清除待定输入；Core 内部滚动条优先，native EDIT/SELECT/toggle 原消息路径保留。
不修改 DLL 或 ABI，不引入 WAG、惯性、回弹或 nested 内容区滚动链。

先行正式 Debug SD 门 `tmp/device-runs/20261003-041056-app-pan-adjacent/` 为
`42,1080,1109,1327,999` 的 5/5 PASS，完整日志和 crash_check PASS，已清理远端目录。
先行完整包 `tmp/device-runs/20261003-041442-app-pan-final/` 的 31 文件、模块审计、
EXE/九 DLL SHA256 10/10、pointer/history/internal-pages 与 crash_check 均通过；覆盖 tap
一次、双轴拖动不误点、capture/cancel/stale、clamp、Browser 同步和 layout 计数不变。
320×320、128 DPI 的旧进程已正常退出，不是当前人工入口。正式 Debug/Release/CAB、C89、
审计及 Release 夹具排除通过；失败 rebuild/主机异常保留在 `tmp/app-pan-build-failures/`。
静默门无设备证据；只读 WMDC 健康、changed=0，显式 PS32 原 gate 恢复，未改注册表。

早期 `20261003-041159-app-pan-delivery` 的 pointer phase=2 失败属于夹具误用旧 LinkAt
命中返回值（1，而 Ex 成功为 0）；按公开合同修正探针，原点击/拖动断言保留并加强 clamp。
失败包/日志保留，不转为通过。真实触笔/手指跟手性、从按钮开始拖动、EDIT 拖选、SELECT
popup、旋转/DPI 仍待人工门；本轮 ROADMAP 已复核并明确这些 backlog，Media/DB 状态不覆盖。

### EXE 同文档导航与滚动恢复自动门通过

EXE 已建立当前 GET 文档的 Browser identity 绑定，同文档 target 保留 DOM/session/
native 控件，调用 Browser traversal/hash 通知；pushState/离页提交前保存实际双轴位置，网络
history/刷新在 layout 后恢复并尊重 manual。刷新取得新 identity，POST 不绑定旧导航栈。
字面 UTF-8/空/缺失/legacy fragment 由 Core ByToken 提供 CSS 几何并只换算一次 DPI；百分号
编码片段和 HTTP 跨文档初始片段仍未接入，不能复制 URL 引擎来补齐。

用户复现 A 的片段跳转会打断正在加载的 B；原因是 EXE 同文档入口无条件取消当前候选。
现仅修正 EXE 调度/UI：fragment 不取消 B、不增加 generation，保留 A 的 DOM/session，
地址栏与加载标题继续表示 B；同步 B 的已提交地址快照，失败恢复 A 最新片段与原标题。
push/replaceState 也同步该快照；外链 C 仍取消/退休 B，B 迟到完成不覆盖 C；B 成功替换 A。
URL 同文档分类、history、资源终态和提交资格仍由原公共 DLL 提供，无 ABI 或 DLL 改动；
明确的 Back/Forward/go 取消策略未扩大修改。

Debug 独立启动夹具用 event 暂停真实 worker，不联网，随后通过 Browser resource 数据和原
parse/commit 路径控制交错。设备断言覆盖 fragment/full URL/repeated/missing、generation/
取消状态/旧页保留、replaceState 后回滚、C 替换及 stale B 的 UI 隔离、B 最终提交。
`fragment-pending selftest OK phase=4` 已纳入 app_history_gate 必需条件，不以夹具冒充真实
HTTP transport 或人工点击验收。最终 C89、审计、正式 Debug/Release build/CAB 通过，EXE
零错误/警告；Release ASCII/UTF-16 不含 fragment-pending/pending-b/replacement-c 夹具。
用户正常退出并暂停其他构建后串行执行；Debug 曾在 prebuild 提前退出，无编译错误线索，
日志留在 `tmp/app-fragment-pending-build-failures/debug-prebuild.log`，正式重试通过，失败不转为通过。

相邻 Debug 正式设备门 `tmp/device-runs/20261003-002348-app-history-adjacent/` 选择
`136,407,1080-1083,1134,1330,999`，selected/observed 9/9、唯一 TESTBENCH PASS、零 ERROR/FAIL、
Core 路径匹配、双空间预检和 crash_check=PASS，完整回收日志后清理目录；该门不代表本轮重跑。
此前完整 Debug 包 `tmp/device-runs/20261003-093754-app-fragment-pending/` 共 31 文件；正式
module-audit 与 EXE 门前复审均 holders=0 unavailable=0。`app-history/positron-debug.log`
记录 fragment-pending/history/pointer/system-info/internal-pages 自检 OK、newtab history=1；
EXE/九个 DLL SHA256 回读匹配 10/10、crash_check=PASS。设备为 320×320、128 DPI
Microsoft DeviceEmulator；该包原 PID 3190149122 已由用户正常退出，包保留在
`\Storage Card\Temp\Positron-device-gate\app-fragment-pending-20261003-093754\positron.exe`。
未强杀、重置、回退内置存储或修改 WMDC。真实 A/B 加载中片段点击、C 替换与网络失败回滚
仍待人工复核；新部署前重新检查 guest holder，不沿用先前运行状态。

早期 scroll/diagnostic 两包的 phase=7 legacy 锚点失败仍保留；夹具 inline anchor 没有可用
box，最终按 TEST1083 改为 block 并预查 geometry，原滚动断言、卸载不派发与刷新 identity
隔离断言全部通过。`tmp/device-runs/20261002-231242-app-history-final/` 的提前构建失败未部署，
不能追认为通过。本轮 ROADMAP 已移除完成的导航候选并保留 URL/人工边界；Media/DB 状态不覆盖。
真实地址栏 Enter、HTTP 跨页/刷新恢复、native 输入状态、焦点与旋转仍待人工复核。

Debug 增量时间头由 `build.bat` 调 `write_build_time.ps1 -IfDirty` 刷新（`.vcproj` 保 `-IfMissing`），连编同步重编 `app_version.obj`、空增量零重编、Release 排除；`app_internal_pages.c`/`app_settings_store_debug.c` 自检修复过 `app_settings_gate`（20261127-142519）与 `app_downloads_gate`（20261127-142914）。

### Media 视频参数恢复与 MP4 音视频截断/坏样本/PTS 边界已验收

ABI 1.3、上游/archive 与既有合同不变。调用与范围见 [Media README](../positron_media/README.md)、[能力矩阵](../docs/CAPABILITIES.md)；夹具来源见 [媒体夹具](../test_host/fixtures/media/README.md)。

MP4 H.264 与 AAC 现均启用 `AV_EF_BITSTREAM|AV_EF_BUFFER|AV_EF_EXPLODE`、损坏帧拒绝、`AV_PKT_FLAG_CORRUPT`/空包与越过 `input_bytes` 的未读 sample 核验（避免把截断误报为 EOF），H.264 另查 AVCC NAL 长度 framing，且 `PMEDIA_OPEN_SCHEDULE_AV` 双游标对各自未用流设 `AVDISCARD_ALL` 避免跨流提早触发尾部截断，默认/调度均锁存 `PMEDIA_ERROR_STATE`。TEST1362 保护九帧恢复；TEST1387 覆盖视频坏 NAL/截断/B 帧控制；TEST1389 覆盖音频零 CTTS 控制、6 组音频截断/损坏 AAC 帧与音频负/回退 PTS。

Debug `tmp/device-runs/20261127-203735-media-mp4-audio-debug/` 与 Release `tmp/device-runs/20261127-204434-media-mp4-audio-release/` 均为 25/25 PASS（1312,1331–1335,1337,1344,1347–1349,1352–1362,1387,1389,999）：唯一 PASS、零 ERROR/FAIL、完整日志/Core/crash PASS、holders=0 unavailable=0、0 新增 dump、回收后已删当前远端目录。首轮 `20261127-202109` 检出 `schedule_av` 未设 `AVDISCARD_ALL` 的跨流截断干扰，修复后双配置全过。C89/审计与串行 Debug/Release+CAB 0 错误通过；其他恢复/故障/峰值和 DirectShow 同步仍待门，tmp 不入 Git。

### Core Fragment DPI 已验收与应用人工门

消费者报告 About 版本/系统章节跳转过远，源码确认 `PCore_FragmentInfoById/ByToken` 直接返回设备布局坐标，与公开 CSS px 契约矛盾。修复复用文档自身的 layout DPI 转换 x/y/w/h，不改变 ABI、EXE 或其他几何 API。测试宿主对物理滚动、modal hit/paint 与 native geometry 探针显式转换；逻辑视口 fixture 明确使用 96 DPI。组件调用说明已同步。

正式 Release 门 `tmp/device-runs/20261002-102935-fragment-dpi-acceptance/` 选择 `13,1080-1083,1101,1105,1106,1108,1311,1330,999`，结果 PASS、selected/observed 12/12、唯一 TESTBENCH PASS、零 ERROR/FAIL、无新增 dump；设备为 480×640、192 DPI，空间与无 DLL holder 审计通过，日志完整回收。TEST13 三段真实导航均完成；TEST1311 保护文字裁剪。TEST1330 在同一设备分别布局 96/144/192 DPI，覆盖章节 CSS 坐标与实际滚动后顶部像素、负坐标、ID/name 优先、隐藏/缺失/未布局失败不改输出、文档 DPI 快照隔离、native 控件/链接物理命中与重复释放。C89、仓库审计、设备门配置单测和正式 Debug/Release build 均通过。当前验收目录清理部分失败，门记录 `preserved_cleanup_failed`；不把剩余文件写成已删除。

恢复设备门时另确认两个宿主前置问题：Release `/O2` 将 fixture 内联到 `run_configured_tests`，入口栈帧约 181 KiB，超过宿主 64 KiB；仅该控制分发器关闭优化后正式 Release 恢复执行，DLL 与 fixture 优化不变。TEST1106 的结果文字 mutation 会使 retained layout 失效，旧同步探针未处理已排队的 WM 重排就继续点击；探针现在在 JS 返回后有界处理该消息，再取几何，原 cancel/close 断言保持不变。此前失败日志仍在本地，不把它们转为通过。

本仿真器的外置目录可复制完整包，但 Release 启动仍返回 device=126，早期 Debug 零日志不能证明执行；本轮有效测试使用内置 Temp。大文件 16 KiB RAPI 写入遭遇 `0x80072746` 后，正式门重开当前会话并仅重试一次 1 KiB 写入，已成功完成多次部署。没有重置设备、杀 WMDC 或强杀应用。闲置 `internal-pages-1002` 的 25 个文件及稳定日志已完整存入 `tmp/device-runs/internal-pages-1002-archive-20261002-102443/`，再精确清理以恢复空间；无法删除的剩余文件保留，备份可恢复。排错规则见 [TROUBLESHOOTING](../docs/TROUBLESHOOTING.md)。

剩余门只是真实应用 About 章节视觉复核，不重新要求 TEST232/263。ROADMAP 已复核并移除完成的 Core 候选，把 About 位置确认保留为人工 backlog。应用代码未修改；部署时必须使用同一正式 stage 的 EXE/DLL，不能沿用仍返回设备坐标的旧 Core。

About 人工复核包的本地证据在 `tmp/device-runs/20261002-103209-fragment-about-review/`。
当时完整部署后的只读模块审计和 EXE/九个 DLL 回读 SHA256 均通过；应用启动请求返回 PID，
但随后的 Toolhelp 快照不可用，不能凭 PID 宣称界面可见。设备上的该旧包已按用户清空旧部署的
授权删除，仅余无法删除的传输临时文件；继续人工复核必须重新部署，不能沿用旧路径或 PID。
这不否定此前独立宿主的匹配路径和 12 项 PASS。

### 内部页面自动门

Debug 私有启动自检覆盖 quit 策略、别名单次提交、16 项/前进栈、转义、容量、Core 布局、history 23 焦点及 10 份双语 UTF-8 无 BOM RCDATA（全由 `_DEBUG` 隔离）。导航门 `tmp/device-runs/internal-pages-delivery/navigation/` 15/15 PASS（480x640/192 DPI，crash_check=PASS，23 文件回读匹配）；早期外置卡 `device=5` 与相邻 `test_host` 零字节日志失败保留于 Git，不转为通过。

### 构建与审计边界

正式 Debug/Release build 可用；清洁 rebuild 曾因依赖顺序 LNK1181 失败，补建恢复不追认
rebuild PASS。VS/msenv 异常日志保留，不使用 SafeMode 或绕过工程。Release 排除 EXE
自检；正式 stage/helper 与匹配完整包仍须逐轮核验，不启用默认强制清理或发布 nightly。

### 设备门 DLL 引用审计

设备门以无产品 DLL 依赖的 guest helper/Toolhelp 枚举十个 DLL，仅
`holders=0 unavailable=0` 允许继续；快照不可用仍 fail closed，空/部分日志有界等待。
`TH32CS_SNAPNOHEAPS` 避免枚举 heap；只读审计不强杀，正常退出后须重新获取快照。
本轮有效证据见上方 Core 双配置门，旧 device=126/零日志不能追认为测试通过。
稳定排障见 [TROUBLESHOOTING](../docs/TROUBLESHOOTING.md)，审计等待函数的七项合成回归
保留在 `scripts/test_device_gate_audit.ps1`。旧 PID、安装时间与失败实验只代表原包，详见 Git
上一版交接；CAB 安装版本仍为独立未决门。

### DB 受限请求与受限迁移前置合同

`PDb_ExecuteRestricted` 与新的 `PDb_GetMigrationVersion/ApplyMigrationRestricted` 是独立 DB
前置，调用/允许的 schema 子集、预算、借用、错误及回滚合同见
[DB README](../positron_db/README.md)。新迁移在 BEGIN IMMEDIATE 后比较严格版本，
SQL authorizer 保护私有表与连接策略；每文件的 DDL/DML/version 原子提交，失败不发布 report。
旧 local-full/sync/migration 不变。Runtime 已有上方开发存储与 SQL JSON，
原生异步撤销合同及 EXE 逐页授权接线见上方；不能把快照、新原语或旧完整 migration 当作网页 SQL 授权。

当前双配置复验见 Runtime 门，TEST1366 继续保护建表/索引/DML、私有对象/非支持 SQL 拒绝、
严格版本类型/长度/内容、DDL/DML/COMMIT 回滚、预算/取消/reentry 与输出不变性。
首次 DB 门及三次 devenv 访问冲突/正式恢复证据归 Git 和本地日志，不追认失败或改变工具链。

TEST1321 的 local/sync、sticky 错误/事务状态及内存 FULL 仍通过；不改变 no-WAL/no-mmap。`PDb_SyncApplyResponse` 现拒绝含嵌入 NUL 的同步响应，`positron_http` WinInet 路径现检查请求头编码/添加失败（不静默丢弃），均不改 ABI。TEST1391 在真实文件库与进程内 loopback HTTP/HTTPS REST fixture 上覆盖 Bearer、`PHttpObserver`、`op_id` 幂等、多页拉取、双冲突策略、墓碑/重开持久化、401/409/schema/500/400、截断/超长正文、嵌入 NUL/超长请求头与 `positron_tls` HTTPS 同步：Debug `tmp/device-runs/20261213-111648-next222/` 与 Release `tmp/device-runs/20261213-111756-next222/` 均 `1321,1342,1350,1366,1390,1391,999` 7/7 PASS，唯一 PASS、零 ERROR/FAIL、holders=0 unavailable=0、0 新增 dump，已删远端目录。文件冷重开、双存储跨进程锁、journal 恢复与 FULL/I/O 未验收边界见 [DB 文件验收清单](DB_FILE_ACCEPTANCE.md)；映射 SD 的 SQLITE_IOERR_TRUNCATE 仍使文件 FULL 挂起，`positron_app` DB 同步 worker 接线及真实断电/VFS 故障仍待专门门。

### HTTP 下载预检与旧流式合同已验收

独立 Probe 请求发送真实 GET，最终头完成后关闭，不等 GUI、不读完整正文、不调用 sink。
UTF-8 建议 basename、验证器快照及真实 GET 的 header matching 由 HTTP 拥有；旧 Stream
ABI/行为、完整正文 1 MiB 与 TLS 验证不变。合同、预算、示例及元数据匹配不等于字节身份的
边界见 [HTTP README](../positron_http/README.md#先预检响应再确认下载)。EXE 自动接线门见上方。

最终 Debug `tmp/device-runs/20261013-093436-http-probe-debug-accepted/`、Release
`tmp/device-runs/20261013-093737-http-probe-release-accepted/` 均为
`3,4,1342,1343,1350,1351,999` 的 7/7、唯一 PASS、零 ERROR/FAIL、完整日志与 Core 路径 PASS。
TEST1350 覆盖名称预算/错误不变性、最终重定向头、非 2xx、未知长度、大文件预检、取消/
超时、handle 族和重复关闭，以及两次 GET 的精确正文或变化前拒收；TEST1351 为真实
verified IANA HTTPS。TEST1342/1343 与 TEST3/4 保护旧流式/TLS 和 GET/POST observer。

正式串行 Debug/Release stage、C89/审计通过。SD 71 文件与部署/内部双空间、新 guest
holders=0 unavailable=0 均通过；crash PASS，无新增 dump（运行前已有两个）。完整回收后
清理本轮目录，无强杀/重连，旧日志不完整目录保留。OS resolver 饱和、真实低资源峰值、
GUI 命名/保存、权限/取消仍需应用人工门；旧流式失败对照保留于 Git/本地日志。

### Browser 受控异步应用服务合同

Browser 拥有默认关闭的受控服务桥接，Script 只提供 native JSON 结果容量 Ex 原语；
可信身份由宿主授权，不按 URL/scheme 推断。容量、owner-thread 交付和撤销合同见
[Browser README](../positron_browser/README.md#受控异步应用服务)，不表示 EXE 已接线。

本轮 TEST1341 双配置相邻门见上方 Runtime 证据。Release 较宽回归
`tmp/device-runs/20261004-222549-browser-services-final-release/` 为 10/10 PASS。
完整日志、唯一 PASS、零 ERROR/FAIL、Core/crash、SD 双空间/无 holder 均通过并清理本轮目录。
隔离、失败不变性、线程/撤销及 finalizer 守卫保留，不以服务桥接代替业务接线。

宽 Debug `tmp/device-runs/20261004-221323-browser-services-final-debug/` 的 TEST1338
profile2 jQuery 超时仍为 FAIL（4649 ms、rc=-4）；隔离
`tmp/device-runs/20261004-222826-browser-services-bootstrap-debug-isolated/` 虽为 2/2 PASS，
不覆盖该失败。未改预算；单次编译成本仍待处理。其他已定位 fixture/正式构建失败由 Git
保留；服务合同不承诺任意 UI 响应。

### 脚本同步阻塞、内部可信字节码缓存与保留的交互基线

有界初始化（Begin/Step/Cancel）与 EXE 16 ms 分批调度保持。`positron_script.dll` 进程内可信字节码缓存采用 ABI 版本 + 全源码 `memcmp` 精确匹配（48 项 / 384 KiB 单项 / 1536 KiB 合计，零新 ABI），含编译回退与状态恢复，见 [Script README](../positron_script/README.md#进程内可信字节码缓存)。

384 KiB 单脚本上限后的三项稳定性加固已落位：`positron_app`/`test_host` ARMV4I 栈预留 64→256 KiB 且 `duk_custom.h` 在 `_WIN32_WCE` 下收紧 Duktape 递归上限（消除 346 KiB `gtag/js` 栈溢出 `Ce121326-01.kdmp`）；`app_script.c` 单脚本错误隔离（仅 `FATAL` 终止，非致命失败即 GC 并续跑，成功过半堆亦 GC）；`duktape.c` `duk__load_func` 省去空 `_Varmap` 与内层模板无用 `.prototype`（热加载省 112 KiB、修 `TEST 1323` OOM），补齐 `positron_script.c` 8 字节 ARM 对齐与 Win32 设置库路径守卫。Win32 Debug/Release 均 37/37 PASS；WM6 Rel `20261213-231609-next222` 9/9 TESTBENCH PASS（15 dump 经核全为仿真器 SD 驱动 `filesys.exe`/`vcefsd.dll`，0 Positron 崩溃）；WM6 实页 `winworldpc.com/home --click "button.navbar-toggler"` 0 新增 dump，jQuery/Bootstrap 正常执行（堆 3.70/峰 4.44 MiB），菜单展开至 `collapse show`（`extent 228x1634→228x2038`）。

`TEST 1388` 双配置缓存证据（Rel `20261127-195540` 12/12、Dbg `20261127-200044` 10/10，bootstrap Rel 3034→528 ms、Dbg 9331→1326 ms）及 Debug 冷启动超时基线（`TEST 203`/profile2 jQuery）保留，详见 [脚本阻塞审查](../docs/history/SCRIPT_BLOCKING_REVIEW.md)。

## 有效边界与设备纪律

HTTP final URL、Core 资源终态和现有 SVG 能力继续有效；bootstrap-multiselect、module/Shadow DOM、横向滚动条暂缓、SIP/IME/OEM 等见 [限制](KNOWN_LIMITATIONS.md)。完整设置、持久 GET 访问记录与有界下载已接入，用户验证单端点 HTTPS 图片；新自动保存框、DB HTTPS worker 与真实断电恢复仍待门。

WMDC 连接由用户手动完成，只使用当前唯一目标；新部署不覆盖诊断包。精确清理必须取得 helper 成功摘要，不能杀 WMDC、VS GUI 或其他程序。外置卡失败时可检查空间后使用内置 Temp；日志回收前不删除目录。只在用户告知新截图时查询截图，不以旧截图推断新运行。

## 路线图复核与唯一下一步

路线图已复核（含 P0 UI/UX、v7 SIP、Core 统一聚焦、`TEST1391` DB 同步、EXE Cookie Jar、`TEST1392`–`1395` 大区与 CSS 缓存、JS 加固及本轮 Win32 实站渲染修复 `TEST1396`）。HTTP Cookie 见 [Cookie 验收](../docs/history/HTTP_COOKIE_ACCEPTANCE.md)；EXE 共享 jar Debug `114313` `PASS`。

UA 统一为 `Mozilla/5.0 (Windows CE; Mobile) AppleWebKit/537.36 (KHTML, like Gecko) Positron/0.2 Mobile Safari/537.36`；`positron.exe` 具 `--headless` 离屏截图/指标、HTTP(S) 样式表非致命降级（`app://` 保 `REQUIRED`）与单页可选脚本 2 MiB 封顶。现代预算与 WinCE `0x42000000+` Slot-0 卸载已落：HTTP 完整正文 4 MiB（≥64 KiB 走 12 MiB 大区池）；Browser/App URL 统一 2048 B、子资源 192 项/6 MiB（动态 URL + ≥32 KiB 走 8 MiB 大区池）；Core 2048 变量/256 KiB、内联 `<svg>` 64 KiB/512 节点、CSS 缓存 1 MiB/512 KiB/3 MiB、图解码即释 Slot-0 原始字节；另含表现属性/浮动/`<br>`/实体/`gdi_font_split()`/百分比高图、隐藏/`0x0` 控件与 `opacity:0`/离屏 `transform`/`clip-path`/大 `blur()` 抑制、`mask-image`、Color 4 `rgb/hsl`/`#rgba`/`#rrggbbaa`/`color-mix()`、`calc/min/max/clamp`/`light-dark`/`flow-root`/`-webkit-box`/`-webkit-line-clamp`、`@layer`/`@supports`/`@property`/`:is()/:where()`/LTR 逻辑属性/BOM、MQ4 小数与 `libcss` 逗号容错、Flex §4/§9.4/`gap`、`::before`/`::after`、经典脚本过滤。四配置全编 0 错（ARMV4I 15/15 PE + Release CAB），Win32 Debug/Release 均 24/24 PASS，无头 14 站 14/14 提交（`wiki_en` MAE `109.9→21.4`、`github_sqlite` 宽 `8051→497px`）。WM6 模拟器（240×320/96 DPI，`holders=0 unavailable=0`，0 新增 dump）：Release `20261220-185151-next222` 17/17 PASS（`39,1314-1319,1342,1350,1365,1388,1392-1396,999`，已删远端目录）；Debug 隔离 `20261220-185651-next222` 5/5 PASS（`1342,1365,1395,1396,999`），长串行 `20261220-185332-next222` 在 `1388` 字节码缓存后于 `1395` 1080×1000（8.64 MiB 双缓冲）撞 Debug 物理内存峰值失败，诚实保留。下一步：推进有限 CSS Grid 或进 P3。

全栈性能与 `0x42000000+` 大区（0 dump）：Core CSS 缓存 `TEST1393` 双配置 5/5；Script Arena `TEST1394` 双配置 PASS；JS 堆放宽至 6MiB/上限 8MiB、单脚本 384KiB、EXE 接 `WM_HIBERNATE`（`PHttp_TrimCaches`/`PCore_TrimCaches`/全标签 GC），Rel `\Temp` `153209` 10/10 PASS；Image 大区池（32KiB–8MiB 页池+2M px/2MiB SVG）Rel `\Temp` `20261213-153850` `1314-1319,1392-1395,999` 11/11 PASS（HTTP/Script/Image 三大区共存、已删目录）；JS 稳定性加固已过四配置全编（Win32/WM6 Debug+Release 0 错误）、Win32 37/37 与 WM6 Release 9/9 及 WinWorldPC 实页点按 0 新增 dump。
