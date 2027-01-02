# Runtime 的 WM 平台与目录应用宿主

本文说明EXE私有平台、Runtime owner、安装调度与主库登记适配器的接线；应用身份、manifest、
资源引用、迁移、SQL 和页面服务合同由公共
[Runtime](../positron_runtime/README.md)拥有。目录应用的整体设计见
[运行时计划](../docs/RUNTIME_PLAN.md)，实际进度和设备证据见
[HANDOFF](../.agents/HANDOFF.md)，不能用本文的调用说明代替设备验收。

## 目录应用入口

```text
positron.exe --app-dir "\Storage Card\Apps\Example"
```

目录必须独立放置根 `manifest.json` 及资源；路径支持引号和 Unicode，不使用工作目录。
该入口与位置 URL、`--url`、`--eval`、`--click` 互斥。原有无参数/URL 启动不变。
`permissions:[]` 只运行资源页；声明 `storage.sql` 时，确认框另外说明独立 SQL 库及迁移。
用户拒绝不打开存储或执行迁移，不忽略所需能力后继续执行作者代码。

UI 调用私有 `AppRuntimeApp_Start` 创建独立 owner worker；它打开目录实例，从根引用
`/manifest.json` 复制已准入字节。UI 用这份字节创建自己的不可变 metadata resolver，
不接收 live 目录 handle。UI 显示名称、规范 ID、版本、未验证发布者及启用 JavaScript 的
确认，默认选择否；用户同意后才在原窗口首标签加载入口。缺失/非法/所需能力未接通时不
运行作者代码、不执行迁移、不删除文件；取消后仍可普通浏览。打开期间 UI 正常处理消息，
不在 DLL/callback 内泵消息；用户已导航或换标签则不迟到覆盖该操作。

确认只绑定该原始标签和存活实例，不按 URL 授权新标签或普通网页。目录页面的资源引用
统一走 Runtime 的同 ID 解析；HTTP(S) 仍走原网络路径，应用远端资源不转交 HTTP。
用户在原标签显式切换 HTTP(S)/内部页可以普通浏览，外部网页脚本或链接不能反向进入应用；
其他标签和未显式启动的进程不能仅凭 `app://` 获得实例。跨 ID、逃逸和不支持引用拒绝。
无 SQL grant 的页面不安装原生服务或 SDK；有 grant 的页面只安装 `storage.sql`，仍不是安全沙箱。

页面继续使用原 Browser candidate/resource transaction、Core stylesheet/import/image cache、
ScriptSession、history 和控件。目录应用 JS 在可信确认后显式启用，不改变网页 JS 偏好，
也不扩大 heap/source/执行预算。必需 CSS 失败保留旧页；可选脚本/图片失败沿既有 fallback。
query/fragment 只保留为 URL，不拼入物理文件名；嵌套 entry 不改变根 manifest 位置。
目录资源使用 Browser `SetDataEx`，READY/0 按状态而非正长度处理。Core fetch 取得至少一字节
存储空间但正文长度仍为零；CSS/import 缓存和 ScriptResourcesEx2 接受空内容，脚本按明确长度
零执行为 no-op，不补空格/NUL。空图片终态 fallback，空 HTML 主文档仍不接入；原 HTTP 正长度
策略不变。合同背景见[空资源请求](RUNTIME_EMPTY_RESOURCE_REQUEST.md)。不新增跨文档初始片段定位或百分号解码。

导航 worker 向 owner 发送单项有界复制读取请求，串行等待结果；只有 owner 调用目录 API，
UI fetch callback 只读取资源事务已完成的字节。style/layout/paint 与脚本保持 UI owner，
resize 重用已缓存资源及 UI 的纯 metadata resolver，不做文件 I/O。原标签关闭后撤销实例
入口，导航/退休 worker 收敛后关闭目录 owner，UI 非阻塞确认退出再释放状态；不强杀线程。
原窗口、地址栏、软键、native 控件与滚动条不因目录页面换成第二套 UI。

## 首次安装与普通installed启动

```text
positron.exe --install-dir "\Temp\FrozenExample"
positron.exe --app org.example.app
```

两入口与开发目录/URL/脚本启动互斥，ID由公共Runtime规范化。`--install-dir`仅消费已经准备好的
本地资源目录，不解压PXI、不复制到apps目录、不接系统关联或更新；调用者须保持目录稳定。
owner通过PrepareRevision核验完整资源，UI显示双语名称、ID、版本、代码执行与未验证发布者风险，
仅声明SQL时附加独立数据库风险，默认拒绝。确认后worker顺序调用InstallIntent、可选InstallData、
InstallCommit；只有已核对READY才关闭commit→data→intent→prepare，然后单独OpenInstalled，
再次核验真实目录，SQL应用使用InstalledStorageOpen，不执行CREATE、首次绑定或迁移。
作者代码和Browser队列只在这一独立启动成功后获得显式授权。

主库的结构化登记、单worker持久CAS与关闭顺序见[应用数据设计](APPLICATION_DATA_PLAN.md#安装登记与持久授权)。
原生provider先取得逻辑ID、再取得安装ID的独占named mutex；资源root和存储location另保留租约。
随机安装身份由CryptoAPI生成，不来自作者ID或URL。Runtime负责所有转换、精确读回与提交分类，
宿主不把合法字段、数据准备完成或CAS返回成功单独当作执行权。

普通`--app`只从主库查已提交登记。READY重新核验成功后免风险提示，开发目录仍每次确认。
PREPARING/FAILED转入显式恢复确认，由Runtime核对同一资源/批准并只执行尚未提交的迁移后缀；
取消/撤销、资源改变、库缺失/身份错误和不可读登记拒绝启动，不转换成开发身份或创建空替代库。
提交结果不明由InstallCommit做精确读回；仍不可读则保留恢复状态、显示失败并停止，不能自动重放。
退出取消与READY竞争的判定仍归Runtime。普通启动用 OpenInstalledEx 核验已提交 revision 和 generation。

安装资源provider在发布token前将全部普通文件复制为可信原生不可变视图，包括未引用文件、空文件、
根manifest和迁移。捕获期间保留源文件无写/删除分享句柄，前后核对身份/大小/时间，并再次完整枚举；
观察到变化就整次失败。发布后enumerate/read_at只访问固定目录与复制字节，未知key拒绝，
不补扫磁盘或回退可变文件。每次OpenInstalled重新捕获实际目录，新增/替换会使摘要不匹配。
这是协调原生流程下的可信快照，不是针对任意恶意写入的原子磁盘冻结或代码沙箱。
EXE上限128文件/16层/4MiB，原生快照内存另计，不包含在Runtime自身工作集上限内；
单资源仍服从Core/Browser更严预算。SHA-256使用系统CSP，算法不可用就拒绝，不降级摘要。

## PXI 输出与首次安装接线

```text
positron.exe --install "\Storage Card\Example.pxi" [--approve-pxi]
```

该入口与开发目录、冻结目录、installed及URL/脚本参数互斥，不把地址栏或网页链接当成原生安装入口。
`--approve-pxi` 仅接受一次且必须与 `--install` 同用。它明确批准这一次 PXI 操作，仍执行完整包校验、
登记核验及 Runtime 准入。文件管理器关联仍只传 `--install`，会显示确认框。
EXE私有AppPxi在同一Runtime owner上消费公开Archive reader；ZIP格式、危险路径/冲突、解压和CRC
由Archive拥有，不复制解析器。源归档保留无写/删除分享的只读句柄，读取前后核对实际身份/大小/时间。
CAB 安装将 `.pxi` 关联到 `--install`。文件管理器传入带引号的完整包路径，复用现有确认。系统移除 CAB 时撤销关联。

输出位于实际EXE旁`apps\pxi-<随机名>`，新目录不覆盖已有目标，不用manifest ID拼物理路径。
目录逐级走原生规范化/真实条目核对，文件使用CREATE_NEW；已存在或不能验证身份的对象拒绝。
按最多16KiB的块写入，每项必须读到DONE、长度精确、Flush/关闭并保留只读pin。
所有条目（包括未引用/空文件）完成后才调用既有PrepareRevision，先完整核验再显示原生风险确认。
安装登记仍是主库的唯一活动指针，不因文件已经解出而执行作者代码。

首个宿主消费者限制为输入16MiB、128个ZIP条目（目录也计数）、单项/总输出4MiB，最多256个
创建的文件系统对象（含隐含父目录及根），另受16层及MAX_PATH约束。它比Runtime/Archive未来上限更严。
原生输出记录和块缓冲固定在heap，不使用整个归档/正文buffer；资源快照内存仍另计。
取消只在原生块/条目边界协作处理，不在DLL调用栈泵消息或跨线程释放reader。

进入可能写入安装意图的Runtime调用前，EXE先标记资源需保留；包括结果未知或安装失败，不能按宿主
猜测删掉可能被PREPARING/FAILED/READY引用的目录。确认前关闭/拒绝或解包失败，逆序清理仅本次创建且
身份仍匹配的对象；不递归扫删，不清用户库。未知文件、替换、无法证明身份或清理失败保留现场并写Debug诊断。
退出后普通installed启动只读登记指向的资源，不需要原始PXI继续存在。孤立 `apps\pxi-*` 目录通过独立回收入口在独占租约与主库引用核验下按 `.ownership` 逆序逐项清理，并保留 `.reclaim` 供中断后核验续删；无清单旧目录与私有数据保留。

### 已安装应用

从新标签页进入 `positron://apps`。现有主库 worker 读取 READY 登记，按应用 ID 排序，最多显示 16 个 ID 与版本。点开列表中的应用后，Runtime 重新核验提交登记、资源和所需数据库，再在当前标签启动。同一窗口一次运行一个资源应用，关闭其标签后可打开另一个。

列表的「卸载」会显示原生确认。确认后，Runtime 在安装租约内撤销启动授权，应用刷新列表并保留私有数据库与资源。关闭应用标签或完成待恢复更新后才可卸载。提交回复不明时只读观察。见[卸载设备门](../docs/history/APP_PXI_REVOCATION_ACCEPTANCE.md)。页面另提供「清理未使用的应用资源」入口，在后台 worker 持有全局回收锁与单根资源租约、核对主库全部活动及待恢复引用后，仅按 `.ownership` 清单逆序逐项删除无引用 `apps\pxi-*`，不接触私有数据库。

### PXI 资源更新

同一已安装 ID 的同版本或较新 PXI 走资源更新确认（降级仍拒绝），显示已安装版本、新版本、未验证发布者和已声明能力的风险。
卸载后重新提交原包时，恢复确认会说明代码将重新获得原数据的访问权限。Runtime 核对撤销登记、
完整内容摘要和原私有数据库身份。恢复沿用安装身份和 revision，重新核验成功后启动。
先退出旧实例，避免租约冲突。确认后 owner 同时保有候选快照、核验后的已安装快照和现有 SQL 存储，
由 Runtime 资格与发布 API 判断是否可以切换。资源更新要求能力、schema 和迁移历史一致。
提交后释放旧句柄与候选句柄，按新登记重新核验资源和原数据库，再启动页面并授权服务。

中断后重新提交同一个 PXI。EXE 将包内容摘要与 PREPARING 记录比对，重新打开记录中的候选目录，
并交给 Runtime 核验和恢复同一尝试。最终响应丢失由 Runtime 读回，普通 `--app` 从已提交登记
重新核验。已被 current 或 pending 引用的目录保留供启动或恢复。

隔离 Debug 包用 [更新设备门](../scripts/app_pxi_update_gate.ps1)验证真实 Notes 资源与既有数据库。
两个冷进程覆盖 PREPARING 写入后读回不可用、同一尝试恢复、最终提交响应丢失和重开后读取原笔记。
原生确认界面的触摸和视觉验收独立于该门。

`scripts/app_pxi_gate.ps1 -RunRoot <正式app-pxi目录> -Python <解释器>`用于独立内置Temp完整包，
要求包哈希12/12、空间预检、原生phase10、两个真实installed页面进程、相邻设置存储及退出/crash门。
Debug专用原生夹具覆盖CRC/穿越/冲突、取消、只清自己文件、精确/超限、无效manifest、确认前清理、
成功保留、包删除后重开、未知提交结果和失败数据准备；Release排除夹具及注入。
闭库资源由`verify_app_pxi_output.py`与Python zipfile逐字节比较，独立核对主库内容摘要及终态。
这些门的实际完成状态以HANDOFF为准；未运行的设备门或原生确认不因源码/构建通过而视为验收。

## SQL 授权、页面队列与 SDK

确认 SQL 后，UI 只发出 grant 并处理正常窗口消息；owner worker 通过
`PRuntime_DevelopmentStorageOpen` 打开 EXE 旁隔离存储并运行声明迁移。失败不启动作者代码、
不删库、不切换目录、不重放 SQL。live storage/DB 不离开 worker，取消回调只读取原子关闭状态。

每个候选有独立 tab/generation 绑定；worker 创建 Runtime 队列，UI 在 bootstrap COMPLETE
之后、作者脚本之前仅注册 `storage.sql`，再执行 EXE 内嵌的 `positron-sdk-v1.js`。
队列准备期间返回消息循环，不在 submit callback 等 DB。SQL 必需能力初始化失败保留旧页，
不会降级成无服务页面；普通 HTTP(S)/内部页/新标签不因 URL 获权。

SDK v1（`positron-sdk-v1.js`）提供 `Positron.apiVersion === 1`，以及：

```javascript
Positron.db.query('SELECT body FROM notes WHERE id=?',
    [{type: 'int64', value: '9007199254740993'}], function (ok, result) {
        // result 使用 Runtime typed rows 或 sanitized error，不转 int64 为 Number。
    });
Positron.db.execute(sql, typedParams, callback);
Positron.db.transaction([{kind: 'execute', sql: sql, params: typedParams}], callback);
```

`runtimeApiVersion: 2`、`3` 或 `4` 的应用经同一显式原生确认后，宿主注册 Browser v2 服务桥
（`PBrowser_ScriptSessionRegisterServicesEx`）并按所授权限开放 `storage.sql`（64 KiB JSON 封装）、
`network.http`（独立 4 槽并发流式 HTTP/SSE worker，支持跨块 UTF-8 与 Duktape CESU-8 代理对转义、24 事件背压与协作取消）、
`clipboard.write`（原生 `CF_UNICODETEXT` 剪贴板写入）及 v4 新增的 `media.playback`（最多 2 路并发音频槽，按需懒加载 `positron_media.dll` 并仅接受同 ID 包资源或经 `network.http` 许可的远端流）；对应分别执行内嵌 `positron-sdk-v2.js`、`positron-sdk-v3.js`、`positron-sdk-v4.js`。

`runtimeApiVersion: 3` 支持两种启动模式：
- **`browser`（默认，亦兼容 v1/v2）**：在普通浏览器单实例中以标签页运行，受 4 标签页上限约束；主浏览器运行时再次启动 `--app <id>` 通过 `WM_COPYDATA` 转发至主浏览器新标签页打开，不可使用 `ui.softkeys`。
- **`standalone`（独立窗口应用）**：绕过浏览器单实例锁，在独立进程与独立 per-app 单实例锁中运行（重复启动激活已有窗口；在 `positron://apps` 点击亦拉起独立进程），共享读取 `positron.db` 而不长期持有浏览器恢复租约；隐藏浏览器地址栏，将 `document.title`（无标题回退 `manifest.name`）直接同步至原生系统标题栏（`SetWindowTextW`），窗口默认使用乘号扩展图标（`IDI_PXI_ICON=102`）而非浏览器主图标（`101`）；支持包内纯资源 `.ico`/`.png`/`.bmp` 自定义窗口与任务管理器图标（WinCE 上转屏幕兼容 DDB + 1bpp AND 掩码后 `CreateIconIndirect`，并同步 `WM_SETICON`/`WM_GETICON` 及动态 `SetClassLongW`/`SetClassLong`）。在 WM/CE 上安装或恢复时，宿主保持 `.pxi` 包纯资源并在已校验 `apps\pxi-*` 之外的 `<exe_dir>\icons\<id>.dll` 生成 33,280 字节无代码纯资源 PE32 图标 DLL（`RT_GROUP_ICON` `101`，含 16/32/48/64px 未压缩 32bpp DIB），写入本地化开始菜单 `.lnk` 并附 `?<exe_dir>\icons\<id>.dll,-101`（无自定义图标或生成失败时回退 `?<positron.exe>,-102`）；普通 `--app` 启动时自动升级既有 Positron 归属快捷方式并补建缺失图标 DLL，卸载时同步移除归属快捷方式与图标 DLL。获授 `ui.softkeys` 后通过 `Positron.ui.setSoftkeys` / `Positron.ui.onCommand` 声明式覆写左/右软键菜单（三壳统一映射：WM6 `SHCreateMenuBar`、CE5 `CommandBar`、Win32 `HMENU`），宿主在右软键底部强制保留方向键模式切换与退出项。

callback 为 `(ok, result)`，不要求 Promise；同步参数/容量/队列拒绝抛错，不自动重试。
SDK 只映射固定方法，不解析 SQL、不选择数据库或身份。Runtime/DB 拥有 JSON、authorizer、
事务、预算及结果；v1 请求/结果 4096 字节、v2–v4 扩展至 64 KiB，八个未完成请求、每请求百万 VM 指令等限制不扩大。

owner 使用 event 唤醒，每轮处理各队列一项；有进展再自唤醒，空闲不轮询。
UI 的原脚本 timer 每次取一份结果，核对 tab/generation/token 后 Complete/Pump，才执行 callback；
每个 context 固定一份约 4 KiB 复制缓冲，不在空闲 tick 分配。最多四份 Runtime 页面队列，
约 70 KiB/份，旧页保持到实际替换。候选启动本身不撤销旧页；离页/失败销毁/关闭先撤销
Browser 桥和 Runtime 队列，停止 UI 访问后由 worker 关闭队列，再关闭 storage/directory。
取消与 COMMIT 竞争可能丢弃已提交结果，不能通过重放 SQL 恢复；普通页面失败不撤销已提交 SQL。

[Notes 示例](examples/notes/README.md)（v1 标签模式）、[ChatBox 示例](examples/chatbox/README.md)（v3 独立窗口模式，含自定义图标与原生软键菜单的多供应商流式 AI 对话）与[Positron 2048 示例](examples/game2048/README.md)（v3 独立窗口模式，含页面级键盘/棋盘划屏覆写与 SQLite 存档）均只包含作者资源，复用普通页面与 native 控件。
SDK 是内嵌资源，不需要额外 staging 语言或 JS 文件；示例须单独复制，不自动安装或扫描磁盘。

ScriptSession 使用公开 DOM write Ex13 表：innerHTML、outerHTML、insertAdjacentHTML、前置 Text/CharacterData 写入及 `document.title` 写入均薄接对应 Core 原语，成功后请求既有延迟重排或实时刷新浏览器顶部地址/标题栏；Browser 负责 wrapper 失效与重建。
SQL callback 内生成列表也走同一路径，不在 EXE 解析 HTML 或替作者维护 DOM。
服务结果/回调失败的原生阶段、返回码和 Browser 错误只写 Debug 日志，Release 不包含诊断。

## 目录页面自动门

用正式 `device_gate.ps1` 的 `app-runtime-page` Debug 完整包运行
`scripts/app_runtime_page_gate.ps1 -RunRoot <本轮正式目录>`（32 位 PowerShell）。
显式 Debug `--selftest-runtime-app` 只接受该专用部署中的 `fixture` 根，跳过确认仅供隔离
自检；Release 没有此入口。夹具不进入普通 staging 或 CAB。

测试通过生产参数解析器验证八项 Unicode/引号/重复/互斥参数；真实页面验证嵌套 entry、
inline/external 顺序、相对 CSS/import、SVG cache、可选失败、必需失败保留旧页、query/fragment、
新标签拒绝、取消/退休迟到隔离和 owner 关闭。EXE 和十一个 DLL 的哈希、正常退出零引用及 crash 检查
仍必需；另外验证三个真实零字节资源 READY/0，以及空外部脚本确为 available/no-op。
它不代替原生确认的人工 Yes/No、中英文、实际触摸、旋转或 DPI，也不证明 SQL SDK。

SQL 另用正式 `app-runtime-sql` Debug 完整包与 `scripts/app_runtime_sql_gate.ps1`：
原生 `--selftest-runtime-sql` 只接受其精确 `fixture-one/two` 根，Release 排除诊断。
两根同 ID 目录各两个独立进程，每根 32 条记录，验证重开/数据隔离、typed int64/中文/引号、
16 行分页、事务回滚、超限/DDL 拒绝、八项队列、旧页失败后服务仍有效、离页撤销/返回新队列、
有请求时关闭 owner 和正常退出零引用；真实 SQL callback 还生成带按钮和转义文本的 HTML 列表。
默认两根四进程不变；显式 `-Roots one` 或 `two` 可单独取证，结果标注所选根、两进程及
`same_id_roots=NOT_RUN`，不能替代失败的双目录隔离门。每次使用新 EvidenceName，保留旧失败。
该门不修改用户库，也不代替 Notes 真正触摸/编辑验收。

真实 Notes 另用同类正式 Debug 完整包与 `scripts/app_runtime_notes_gate.ps1 -RunRoot <正式目录>`。
`--selftest-runtime-notes` 仅接受该包中精确的 `notes-one/two` 根，Release 排除入口和断言。
脚本要求全新根，将原 Notes 资源复制到独立目录，仅为测试 HTML 追加驱动脚本；
不修改示例源码或已有用户数据。夹具通过原按钮事件驱动增删改查、标题/正文搜索、
四页及 Previous，种入 25 条并保留 26 条记录；两根同 ID 按 one/two/one/two 正常退出重开，
同时核对各自内容和另一根数据不可见，配合 11/11 哈希、双空间、零引用和 crash 门。
这是一组新的 Notes 集成证据，不追认旧 SQL 启动失败已修复。
结束后恢复原始示例 HTML，测试脚本不再被引用；`-OpenManual` 普通启动第一根供
[集中人工验收](examples/notes/README.md#集中人工验收)，仍需用户确认权限。脚本触发事件
不证明真实触摸、SIP、旋转或 Release 普通启动已通过。
该自检另写一份不足 448 字节的原生终态文件 `\Temp\positron-notes-result.log`，
脚本清除已保留的旧文件并严格匹配新 PID，正常退出后再收取原 Debug 日志。
通用日志仍保持 128 KiB 上限，不以大量控件事件挤掉终态或扩大日志预算；
所有进程退出后等待系统 dump writer，再核对 crash 清单。

## 调用与所有权

在拥有目录实例和存储的 worker 上调用 `AppRuntimePlatform_Init`，再通过
`AppRuntimePlatform_DirectoryProvider`、`AppRuntimePlatform_StorageProvider` 取得公共
callback table。`AppRuntimePlatform` 必须活到全部回调结束；Runtime 负责按合同释放
借用字节、存储 location、目录 root 和独占 lease，EXE 不接管 Runtime handle 的语义。
先关闭页面队列和存储，再关闭目录实例；不能把这些 handle 交给 UI 或另一个 worker。

平台适配器不解析manifest、不拼SQL、不重新计算开发身份或storage key。独立安装store只持久化
Runtime给出的结构化登记，并不从ID命中推断批准；开发目录不写安装白名单。
不在普通启动时扫描磁盘、授予权限或运行测试；Release 不提供诊断命令。

## 目录与读取

- 只接受有界的本地绝对根路径；逐级枚举真实长文件名，拒绝相对路径、空/dot 段、尾部点或
  空格、通配符、原生 stream/device/UNC 形状、别名及可检测的 reparse/link。
- 准入时递归扫描，保留每个普通文件的只读句柄，不分享写入/删除；读取来自保留句柄，
  不按作者路径重新打开。读取前后核对原生文件身份、大小及修改时间，新增文件不进入本实例。
- 包内 key 已由 Runtime 解码并验证；平台只做宽字符路径转换和真实条目核对，不再次解码 URL。
  bytes 是明确长度的二进制数据，不追加 NUL；超限或 I/O 失败释放临时缓冲，不发布部分结果。
- 当前 EXE provider 最多保留 128 个文件，目录递归最多 16 层，原生路径受 `MAX_PATH` 约束；
  超限拒绝整个目录。该宿主上限小于未来 PXI 的 1024 文件设计上限，不代表安装预算已验收。
  单资源仍受 Runtime 和 Core/Browser 更严格预算约束。
- 独占锁使用 Runtime 给出的完整不透明名字创建原生 named mutex；已存在就返回 BUSY，
  不加 PID 后缀、不等待，也不因重复启动而绕过身份。

这些规则适用于明确确认的可信开发目录，不是恶意代码沙箱，也不证明所有 ROM、映射卷或
不可检测的文件系统别名都具有相同保证。原生能力不足或身份无法验证时拒绝，不退回词法前缀检查。

## 存储 location

从实际 EXE 路径取得同目录 `data` 根，逐层创建和核对 Runtime 提供的相对 storage key。
`ERROR_ALREADY_EXISTS` 不能单独证明目录存在；不得重试失败 mkdir、切换卷、删除数据库或重放 SQL。
保留根 anchor 的只读句柄至 location 关闭；不预先打开或创建 `app.db`，DB 的完整身份核对和
创建/迁移仍由 Runtime/DB 完成。已存在叶必须是实际包含的普通文件；父目录验证后，只在精确
枚举明确报告未找到时允许创建。CE 的无效属性值加错误码 0 不足以分类为文件不存在。

原生路径和诊断只写入 Debug 日志，不交给作者 JS；浏览器的 `positron.db` 不参与此映射。
正常重开不证明文件 FULL、I/O 故障、真实断电恢复或旧 ROM 的间歇存储故障已经解决。

Debug owner worker 为 `PRuntime_DevelopmentStorageOpen` 初始化完整 v1 错误快照，
`result=-32767` 表示尚未被 API 写入；记录 open-begin，返回后立即记录实际 rc、Runtime/DB
分类、SQLite 主/扩展码、失败迁移版本、cleanup 结果及最多 255 字节 message，再发布原状态。
不能由清理后的 GetLastError 猜测 DB 错误，也不能把未写快照的零字段当作成功。
Release 不含这些诊断。仅显式 Debug SQL/Notes 自检在存储启动失败时记录 FAIL 并走正常 WM_CLOSE，
普通启动仍显示原本地化错误框；两者都不启动作者代码或自动重试存储。

[app_runtime_storage_probe.ps1](../scripts/app_runtime_storage_probe.ps1) 用 32 位 PowerShell 接受原正式 SQL `-RunRoot`、
正式 Debug `-DiagnosticStage` 和新的 `-EvidenceName runtime-storage-...`，只复测原 `fixture-two`。
工具先检查双空间/零引用、原 EXE 与十一个 DLL 哈希及夹具，再冷备份 data 树（深度 5、总条目 256）。
诊断 EXE 另名放在原父目录，保留原镜像与存储位置；结束后正常退出审计、冷备份与 crash 检查。
结果区分 PAGE_PASS 和 CAPTURED_FAILURE，二者均不代表跨目录隔离通过；原失败证据不覆盖，
不删除/替换数据库、不改身份或卷、不强制结束用户应用。

## 首次安装自动门

以正式`device_gate.ps1 -Candidate app-runtime-install -Configuration Debug -ModuleAuditOnly
-PreserveDeployment -RemoteBase '\Temp\Positron-device-gate'`创建匹配包，再用32位PowerShell运行
`scripts/app_runtime_install_gate.ps1 -RunRoot <正式目录>`。每次使用新包，失败证据不覆盖。
固定Debug原生入口仅接受该内部Temp测试根，Release排除入口、注入、断言及诊断。

门使用真实主库worker、Runtime和私有应用库，覆盖无SQL/schema0、首次安装/正常重开、丢失提交响应、
不可读读回、预算失败后缀恢复、取消、完整字段CAS拒绝、重复租约、缺库不CREATE、错误身份不改文件、
已发布视图拒绝新key、重开内容不符、捕获变化与128文件/4MiB边界。随后两个独立进程启动真实
installed页面，验证SDK typed rows、队列、事务回滚、失败旧页、离页撤销和关闭owner。
闭库复制主库后，`scripts/test_app_install_registry_evidence.py --run-root <正式目录>`独立核对
八条结构化记录、恢复generation及全部初始资源SHA-256；不用Runtime自己的成功日志作唯一依据。
包哈希12/12、零holder、双空间和新增dump检查仍必需。该门不代替原生确认/取消、双语、触摸、
SIP、旋转、Release普通启动或PXI验收，也不证明FULL/断电或外置卷故障已解决。

## 显式 Debug 平台门

通过正式 `scripts/device_gate.ps1 -Candidate app-runtime-platform -Configuration Debug
-ModuleAuditOnly -PreserveDeployment` 建立全新完整包后，用 32 位 Windows PowerShell 运行：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/app_runtime_platform_gate.ps1 -RunRoot <本轮正式目录>
```

脚本调用 EXE 的 `--selftest-runtime-platform "<目录>"`，在独立 worker 消费公共 Runtime API；
两份中文目录各运行两个独立进程，每进程关闭重开两次，覆盖中文资源、重复实例 BUSY、文件写入
拒绝、路径逃逸失败不改输出、无授权拒绝、显式 SQL grant、受限 SQL 和正常恢复。该重复实例检查
发生在同进程，不冒充两个同时运行进程的 lease 验收；原生 mutex 的跨进程场景仍需专门组合门。

包内 EXE/十一个 DLL 必须回读哈希一致。终态后只允许精确测试 PID 在 30 秒内正常卸载，其他
holder、不可用快照和超时均失败，最终要求零引用且无新 dump。测试证据不可覆盖；可用
`-EvidenceName app-runtime-platform-<标识>` 保留新的尝试，已存在夹具只读核验，不覆盖旧数据。
脚本只改变隔离部署目录与专用 Debug 日志，不强杀、不操作 WMDC、不改用户库；失败日志保留。
`scripts/test_app_runtime_platform_gate.ps1` 离线覆盖等待退出的成功、拒绝和超时路径，不访问设备。

这不是作者页面、Core 资源事务、跨页面队列、真实输入或 SDK 的端到端门；它们必须在目录
应用接线后独立验收，不能用此平台门代替。
