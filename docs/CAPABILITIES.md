# 公共能力覆盖矩阵

本文件描述 Positron 十一个顶层公共 DLL 的主干能力、当前边界和进入实现的条件。它是面向
应用开发者和维护者的稳定说明，不记录 next 编号、提交时间、设备运行目录或逐测试流水。
精确函数签名、结构体大小和错误码仍以对应的公开头文件为准。

## 状态与使用规则

| 状态 | 含义 |
| --- | --- |
| 已实现 | 公共入口已经存在，行为、所有权和固定预算有离线合同；直接相关的设备回归也已取得，或属于无需设备的基础 DLL 合同。 |
| 有界待扩展 | 已有公共边界或相邻能力，但完整消费者流程仍缺少证据或实现；不能把未列出的行为当作隐式支持。 |
| 宿主职责 | 由应用宿主按平台和产品策略提供，不应复制进公共 DLL 或测试宿主的产品语义。 |
| 暂缓 | 需要完整现代浏览器、安全沙箱、无界资源或尚未有真实消费者证据；不作为当前 ABI 承诺。 |

“有界待扩展”不是“已经支持”。只有同时具备所有者、固定预算、失败回滚、离线 fixture
和相称的设备/人工门，能力才能从该状态提升为“已实现”。

## 公共接口共同规则

- 公共边界使用稳定 C ABI、UTF-8、opaque handle 和明确的创建/销毁所有权。
- 新能力优先追加 size/version 结构或 `Ex` 入口，不改变旧字段和旧入口含义。
- 所有字符串、数组、body、listener、资源、脚本对象和 DOM wrapper 都必须有固定上限；
  size-probe 或容量不足不得部分写出或部分 mutation。
- 参数错误、容量不足、stale handle、缺失 callback 和未支持输入必须在改变状态前失败。
- 以后若公开一个暂未实现的入口，必须返回该 DLL 定义的稳定 unsupported 类错误；不能返回
  假成功、创建伪 handle、调用宿主 callback 或留下半完成状态。
- `test_host.exe` 只提供 fixture、断言、窗口/线程/网络和平台 callback；它不拥有下表中的
  URL、资源、DOM、Event、表单、图像、脚本或生命周期语义。

## 独立应用消费者的宿主边界

EXE 私有内部地址注册表提供 newtab、about、settings、有界下载、持久 GET 访问记录
与独立 Browser 会话 history；version/system 规范化为 about 章节。模板双语内嵌，动态 HTML
上限 128 KiB，访问记录最多 500 条/每页 16 条，焦点最多 48 项。quit 只接受地址栏直接提交
并正常关闭，不改公共 DLL ABI。可信 settings 原子编辑 HTTP(S)/三个内部主页、语言、网页
JS 开关、SIP 开关（v7）、网页视口倍率（v8）与单/多实例策略（v9），使用 EXE 同目录 positron.db、公共 DB 与 Browser 受控异步服务；完整 URL 少于
2048 UTF-8 字节，仍服从公开 URL 解析器。首次导航前异步读取设置，语言重启应用，网页
候选接受时固定 JS 策略，已加载页面不变且可信设置代码独立获准。保存、新进程恢复及正常
退出排空已有应用设备门；故障注入与人工 UI 矩阵不因此算通过。边界见
[内部页面设计](../positron_app/INTEGRATION_PLAN.md#内部页面与命令地址)。

下载从可信 downloads 页输入 HTTP(S)，点击下载后隐式消费 Probe，成功才在 UI 消息中
打开预填名称/扩展名的原生保存框；失败不弹框。输入变更/取消/切换撤销意图，不猜 bin/index.html。
单活动预检/30 秒、最终 HTTP 200 策略；新 Stream GET 在正文前匹配最终头，变化/HTTP 拒绝
保留原错误，匹配元数据不保证正文身份。两任务/单传输、
32 MiB/120 秒，消费公开流式 GET/Cancel，支持取消和持久记录。不覆盖目标，不自动执行，
无网页自动下载或续传。访问/下载共用 Core 记录组件及 DB worker/迁移，但使用独立 typed 表；
queued→receiving→publishing→终态由持久 ACK 驱动，正常退出排空，重启只标中断。
升级/精确文件内容/取消/发布失败/恢复、预检代际/名称/零正文拒收和真实输入框已有应用自动门；原生 picker、真实网络、
触摸/SIP/旋转及文件故障仍待验收，见 [数据设计](../positron_app/APPLICATION_DATA_PLAN.md)。

应用把当前 GET 文档绑定到 Browser history 的公开 document identity；同文档
Back/Forward/go 保留 DOM、ScriptSession、native 控件与 retained layout，仅同步 URL、
traversal/hash 事件及 viewport，不重新请求网络或派发卸载。pushState 和离页提交前保存
page-level 双轴物理位置，网络 history/刷新在 layout 后按 extent clamp 并恢复；普通恢复
尊重 `scrollRestoration=manual`。刷新取得新 identity，未入栈的 POST 文档不借用旧栈。
字面 UTF-8、空片段与 legacy name 锚点通过 Core CSS fragment 几何换算一次 DPI；缺失目标
保持位置，百分号编码与跨文档 HTTP 初始片段仍待公共 URL 接口接入。Debug 私有 EXE
自检直接验证适配器的会话保留、事件、双轴与 identity 隔离，Release 不包含这些夹具；
真实网络 Back/Forward/刷新、native 焦点和旋转仍需人工验收。

`positron.exe` 的私有 `AppHostContext` 只收拢 WM6 窗口、页面句柄、导航候选、history、资源
和 DLL 初始化/清理的生命周期；Core/Browser/HTTP 仍拥有文档、URL、history、资源事务和
页面语义。阶段 0 保持离线页面、英语/简体中文 i18n 和主文档 HTTP(S) GET 不变；阶段 1
通过 EXE 私有适配层接入外部 CSS/`@import`、脚本发现和图片发现，沿用 Browser 的 required/
optional gate；阶段 2 再由 `app_script.c` 创建有界 ScriptSession，按 DOM 顺序执行网络
候选的 classic inline/external script，并把 DOM、事件、导航、滚动、焦点和生命周期回接到
当前窗口。脚本异常不回滚页面，bridge 初始化失败则 fail closed 为无脚本页面。
网络候选在完全配置新 session 后由候选 generation 的系统 timer 分步调用 Browser bootstrap，
初始化完成后每次调度最多执行一段完整作者脚本；显式 GC 仅在批次末独立调度一次。取消、
替换与关闭先停止调度，空闲销毁 session 后再释放 document；旧页保持到真正提交。
单个 Step、作者脚本与既有任务 checkpoint 仍同步，不承诺固定毫秒响应或 continuation；
Debug 计时与窗口调度夹具不编入 Release。阶段 3 的
第一条宿主纵切已由 EXE 私有 `app_controls.c/.h` 接入：`text`、`password` 和 `textarea`
映射为同一窗口体系下的 WM6 native `EDIT` 子控件；单选/多选 `SELECT` 映射为原生
`COMBOBOX`/`LISTBOX`；checkbox/radio 映射为同一窗口体系下的 WM6 native `BUTTON`。Core
负责控件 value、选项状态、checked/radio-group 状态与几何，Browser native-edit/native-select/
native-toggle bridge 负责输入、选择、trusted click、input/change、focus、单选下拉事务和重置；
EXE 另把 Core 绘制的普通 `type=button` 命中及 Space/Enter 激活接入 Browser 的 native-button
click transaction。Browser click callback 经 Core 按坐标派发；Core 绘制的按钮不额外创建 WM6
子窗口。`type=reset` 按钮也使用 Browser 可取消的 click/reset 事务，获准后调用 Core
`PCore_FormResetAt()`，再重建 native 控件以同步初值；该应用接线未新增 ABI。`type=submit`
按钮也已接入：Core 按坐标校验并生成成功控件数据，Browser 的 native-button transaction 在校验
通过后派发可取消 submit，EXE 私有 `AppForms` 适配层按 Core 返回的 method/enctype 组合
URL-encoded GET/POST、multipart POST 或 `method="dialog"` 默认动作并调用既有导航候选/关闭路径。
Core 负责 successful-control snapshot 与 multipart wire encoding；EXE 只提供同步文件 I/O、HTTP
body/Content-Type 调度和 dialog close。非法值、取消、容量错误或候选失败不会替换旧页，非 GET
提交不伪造可重放的 Browser history entry。内置 controls 页带 required
GET 表单；除可信 settings 的最小服务代码外，内置离线页面不创建 ScriptSession，其 inline script 不执行，因此脚本取消示例仍须在
网络 ScriptSession 页面验收。阶段 4 已由 EXE 接入脚本 `form.reset()`、native GET/POST submit、脚本
`requestSubmit()` 与 direct `form.submit()` 的 GET/POST/multipart/dialog 路径；direct 方法按
Core/Browser 合同跳过 validation、submit event 和 submitter。单行文本/密码 native EDIT 的 Enter
另调用 Core 隐式提交接口、派发可取消 submit，并按表单 method/enctype 进入相应默认动作；required 校验失败时 EXE 通过 Browser invalid callback 派发首个无效控件的
non-bubbling/cancelable `invalid` 事件，获准时按 Core 几何滚动并聚焦原生控件，取消时抑制默认反馈；
native submit 按钮复用该反馈。textarea Enter 保持换行。native `input type=file` 通过 WM6
系统选择器和 Browser file-selection transaction 接入 Core multipart 的同步 file read/free callback。
提交仍不新增 ABI；脚本自行构造的 Browser File/Blob pairs 没有转换为 Core-owned multipart snapshot
的公共入口。
有界 DOM mutation 返回 UI 消息泵后，宿主按 option 集合/标签
fingerprint 延迟重建 SELECT，同时保留 EDIT/SELECT 焦点。阶段 3 另接入带 id 且已布局的
`contenteditable` editing host：EXE 将其投影为同一窗口体系下的原生多行 EDIT，Core 保留有界
纯文本，Browser 处理 `beforeinput`/`input`；同一纵切还通过现有 Browser selection callbacks
在当前已提交且已物化的带 id EDIT 上同步 native range、selectionStart/End/Direction 与
`setSelectionRange()`，按逻辑 LF/UTF-16 偏移换算 WM EDIT 的 CRLF 索引，并把鼠标拖选、Shift+方向键
及焦点/捕获收尾通知为去重的 `selectionchange`。候选页、stale host 或未物化 surface 使用 Browser
有界脚本回退；该接线不新增 ABI，也不保留富文本子树或提供 Range/Selection 对象。宿主负责消息路由、
指针/按键接线、重排和 teardown。顶层物理页面滚动沿 `test_host` 的 retained-pixel 路径使用系统
滚动条和 `ScrollWindowEx`：纯滚动只移动已有像素、补绘暴露区域并重定位 native 子控件，不重复
执行 Core layout 或 SELECT/toggle 状态同步；WM_SIZE、Core/DOM mutation 和真实 viewport 变化仍
进入完整 layout。
页面内容可由 EXE 私有 `AppInput` 路由双轴跟手拖动：DPI 阈值区分 tap/pan，点击延迟至
未拖动的抬起，捕获丢失、取消、失焦、resize 与页面替换取消输入。Core 内部滚动条优先，
native EDIT/SELECT/toggle 不被页面捕获代理；纯拖动复用上述 retained-pixel 路径与 Browser
滚动通知，不增加公共 ABI。惯性、回弹与 nested 内容区滚动链未实现，真实触摸仍需人工门。
源码级 C89、Debug/Release 与仓库审计通过，但 WM6 仍须验收
native/script submit/reset、POST/multipart/dialog、file picker、网络导航/失败回滚及原生控件；
SIP/IME 不因该接线而宣称完成。地址栏 EDIT 也属于同一顶层窗口体系的子控件，外框按客户区
从 x=0 铺满宽度，高度经实际字体、客户区留白和边框换算并按 DPI 更新；EXE 不再额外加入 inset，
以免旋转或重绘后留下 stale 像素。地址栏外框和文字下行完整性已通过当前 WM6 设备人工验收；
旋转/DPI 的累计人工矩阵仍需继续覆盖。
后续
接线顺序与阶段门见
[`positron_app/INTEGRATION_PLAN.md`](../positron_app/INTEGRATION_PLAN.md)。

## TLS：`positron_tls.dll`

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| TLS 初始化、CA 和全局清理 | `PTls_Init`、`PTls_AddRootCA`、`PTls_Cleanup` | 已实现 | mbed TLS 配置固定；CA/初始化失败返回 false，不暴露内部对象 | TLS 组件 README、正式构建；新增证书策略须补离线证书 fixture |
| 客户端连接、读写、关闭 | `PTls_Connect`、`PTls_ConnectVerified`、`PTls_Read/Write/Close` | 已实现 | 连接由 opaque handle 管理；读写长度使用公开 `int`，错误经 `PTls_LastError`/copy 读取 | TLS 设备/集成门；真实端点只作集成哨兵，不能替代离线错误分类 |
| 客户端连接前阶段观察 | `PTls_ConnectEx`、`PTls_ConnectVerifiedEx` | 已实现但有界 | 仅同步报告真实的 DNS name、TCP connect、TLS handshake 开始阶段；IPv4 literal 不报告 DNS；不产生终态，不改变证书/hostname 校验；回调禁止重入/cleanup | 由 HTTP observer 转发并在 TEST3/4/999 Debug WM6 门验证；直接 TLS observer 仍只作为上层适配器接口 |
| 协议适配器可取消直连 transport | `PTls_TransportOpenEx/Read/Write/Close` | 已实现但有界 | 独立 handle 族；size/version、TCP/TLS、验证选项、1–120000 ms 整体期限及借用取消 event；owner worker 非阻塞 I/O，select 最多 50 ms 检查；DNS 最多 4 个独立引用/pin 的复制数据 job，取消不等 OS DNS，不抢占 crypto/callback | TEST1342 的取消/超时/DNS 生命周期与 TEST1343 真实 verified HTTPS，双配置 ARMV4I 门；无系统代理，旧 TLS 入口不变，OS resolver 饱和和真实低资源峰值另需门 |
| 对端身份和指纹 | `PTls_ConnectPeer`、`PTls_PeerFingerprint`、`PTls_IdentityFingerprint` | 已实现 | 指纹输出固定为 `PTLS_FINGERPRINT_HEX_CAPACITY`；缓冲不足不部分写出 | 证书/hostname/指纹合同；新增校验必须保持 fail-closed |
| 服务端 identity/listener/accept | `PTls_IdentityLoadOrCreate`、`PTls_ServerListen/Accept` | 已实现 | identity/listener 由创建者关闭；listener flags 和参数非法时拒绝 | listener 资源上限和错误分类已有组件合同；新增并发策略需独立证据 |
| DTLS、完整证书链策略和异步握手 | 当前没有稳定公共承诺 | 暂缓 | 不通过增加无界状态或绕过证书检查来“补齐” | 只有真实 WM6 消费者和可固定预算的协议合同出现后再立项 |

## JSON：`positron_json.dll`

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| 解析和释放 JSON 树 | `PJson_Parse`、`PJson_Free` | 已实现 | 非法/空输入返回空 handle；调用方必须释放成功树 | JSON 组件回归和正式构建；复杂输入仍受移植库资源约束 |
| 基础 object/array/string/int 读取 | `PJson_Get*` | 已实现 | 失效 handle、缺失键和越界索引按头文件约定返回安全值；不返回借用指针之外的所有权 | 现有 JSON 调用方和脚本桥；布尔/浮点/类型与 object 遍历保持 additive ABI |
| 有界序列化和字符串释放 | `PJson_Serialize`、`PJson_FreeString` | 已实现 | 分配失败返回空；字符串由 JSON DLL 分配并由对应入口释放 | 现有 JSON 合同；新增 size-probe 需保持旧序列化 ABI 不变 |
| 有界标量编码 | `PJson_EncodeScalar` | 已实现 | v1/null/bool/有限实数/显式 UTF-8 字符串，文本 ≤4096 bytes、无 NUL；size probe 不含 NUL，失败保留输出；cJSON 拥有转义/数字格式 | TEST1369 的标量/容量/精度与 Runtime 结果提交前编码双配置门；不是通用 schema/builder |
| schema、流式 parser、异步 DOM 映射 | 当前没有公共入口 | 暂缓 | 不引入无界 parser 状态或跨线程借用树 | 需要明确消费者、固定 token/深度预算和可回滚 fixture |

`PJson_ParseEx` 提供请求级 size/version 严格准入：显式 UTF-8 长度、最多 262144 bytes/
16 容器层/1024 词元（含键和容器），调用方可降低；拒绝尾随内容、重复键、NUL、非法 UTF-8
及非有限数字，失败不改输出。旧 Parse 不变；TEST1364 保护新旧路径，schema 仍由消费者拥有。

## Archive：`positron_archive.dll`

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| ZIP 准入、目录与分块读取 | `PArchive_Open/Count/Entry/Begin/Read/Abort/Close` | 已实现但有界 | 单卷 STORE/DEFLATE，32 MiB 输入、1024 项、单项 16 MiB/合计 64 MiB、240-byte UTF-8 路径/16 层、工作集 ≤1 MiB；CRC/长度完成前输出暂定，格式/预算/路径失败不发布 reader；不直接访问文件系统 | 离线公共 ABI fixture、正式双配置及定向设备门；精确调用和错误见 [Archive README](../positron_archive/README.md) |
| ZIP 创建/压缩 | `PArchive_WriterCreate/Add/Finish/GetInfo/Abort/Close` | 已实现但有界 | STORE/level-1 FAST（微小输入可 STORE），UTF-8/目录/空项、顺序 ≤16 KiB callback；32 MiB 输出、1024 项、单项 16 MiB/总输入 64 MiB、共享工作集 ≤1 MiB；错误/取消锁定终态，Finish 成功后宿主另行提交；同步条目无可恢复 yield | TEST1376 的 DLL roundtrip、源/短写/Finish 失败、取消/预算/重入及双配置设备门；设备生成 ZIP 回拉，由 Python zipfile 独立验证内容/CRC/方法/时间；不包含物理安装事务 |
| PXI 安装、物理目录与 HTTP 编码 | Runtime/宿主与 HTTP 各自所有 | 宿主/其他 DLL 职责 | CRC 不是签名；Archive 不授予权限或安装身份，不解码 HTTP Content-Encoding | PXI 临时输出/提交需独立合同；HTTP 完整正文已有 gzip，流式编码另需合同 |

## Runtime：`positron_runtime.dll`

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| manifest、规范 ID 与包内路径准入 | `PRuntime_ManifestCreate/GetInfo/GetMigration/Close`、`PRuntime_NormalizeId`、`PRuntime_ValidateResourcePath` | 已实现但仅元数据 | UTF-8 manifest 8192 bytes/8 层/256 词元，ID 63 ASCII bytes，name 127/path 255 bytes，16 个连续 migration；只复制声明，不创建身份/权限/文件，失败不改输出 | TEST1364 的合法/非法/容量、严格 JSON、版本/权限/迁移、快照与重复释放及双配置设备门；合同见 [Runtime README](../positron_runtime/README.md) |
| app 引用词法解析 | `PRuntime_ManifestResolveReference` | 已实现但不授予访问权 | 输入/输出 URL 各 1023 bytes，包内 key 255 bytes/16 段，query/fragment 各 255 escaped bytes；同 ID、单次解码、根内 dot 归一化，编码路径语法/跨 ID/控制字符拒绝，错误不改输出 | TEST1364 的相对资源、CSS base、后缀、UTF-8、编码逃逸/容量和重复调用及双配置设备门；不是物理目录绑定或资源 I/O |
| 开发目录实例、独占与只读资源 | `PRuntime_DevelopmentDirectoryOpen`、`PRuntime_DirectoryGetInfo/ResolveReference/ReadResource/Close` | 已实现但依赖可信平台 provider | 规范根 UTF-8 ≤1023 bytes，读取根 manifest 准入；按开发根/ID 取原生独占 lease，复制读取 ≤8 MiB/次，调用者可更小；owner-thread/重入守卫，错误不改输出且回收临时 bytes/lease/root；锁 bucket 不作为数据身份 | TEST1365 双配置门覆盖私有中文目录/文件、二进制/空文件、同 ID 根隔离、alias/真实子进程重复拒绝、失败展开及重复释放；通用 WM 规范化/包含性适配器仍由宿主实现，未开放 SQL 或安装身份 |
| manifest 迁移来源快照 | `PRuntime_DirectoryPrepareMigrations`、`PRuntime_MigrationPlanGetInfo/GetSource/Close` | 已实现但仅来源准入 | 声明与显式原生 SQL 决策同时存在；严格 DB 版本不超过 catalog；按顺序复制 pending 文件，每项 32 KiB、最多 16 项/512 KiB，UTF-8/BOM/NUL/控制字符准入；任何失败不发布半成品，owner-thread 释放 | TEST1367 双配置门保护来源/顺序、权限/未来版本、后续文件失败、容量、生命周期及公共 DB 组合；快照不是 DB 身份或执行授权，SQL 语法/authorizer 属于 DB |
| 开发存储、迁移执行与 typed SQL JSON | `PRuntime_DevelopmentStorageOpen`、`PRuntime_StorageGetInfo/GetError/ExecuteJson/Close` | 已实现但仅 owner worker 原语 | 显式 SQL 确认、原生 data 根；完整开发根/ID stamp 拒绝碰撞/错误库；所有来源准入后逐文件原子迁移；请求/结果 JSON 4096 bytes，DB 固定预算，编码超限提交前回滚、失败不改输出 | TEST1368/1369 双配置门覆盖双根隔离/重开、身份拒绝、迁移失败/恢复、typed 精度、批/预算/取消/编码回滚；普通网页/URL 无权限，EXE 页面授权仍须显式接线 |
| 有界页面 SQL 队列 | `PRuntime_ServiceQueueCreate/Submit/ProcessOne/TakeResult/Cancel/Revoke/GetInfo/Close` | 已实现但需 native 授权与宿主调度 | 每 storage 最多四队列，每页八槽、约 70 KiB；UI 复制、worker SQL、owner UI 交付；绑定 tab/generation/bridge 和单调请求号；撤销永久、关闭等待空闲；提交后迟到结果仅丢弃，绝不重跑 SQL | TEST1370 双配置门组合真实线程和 Browser 服务，覆盖容量、重复/replay、运行中取消回滚、提交后撤销及 teardown；不是跨线程使用 DOM/JS 或恶意代码沙箱 |
| app 页面资源组合 | Runtime resolver/read + Core base-aware CSS/script/image + Browser resource/history/session | 已实现但需宿主接线 | 同 ID/根内资源；读取和各资源遵守较严格预算，required CSS 失败阻止候选提交；URL 不授权服务 | TEST1371 双配置离线目录组合覆盖 CSS/@import、脚本 DOM mutation、SVG 像素/cache、history、app location 与无自动授权；EXE实际入口另有[宿主合同](../positron_app/RUNTIME_HOST.md)及应用验收，不把DLL夹具当应用验收 |
| 首次安装资源只读核验 | `PRuntime_PrepareRevision/OpenInstalled`、`RevisionStep/GetInfo/GetFile/BuildApproval/Cancel/Close`、`InstalledReadFile` | 已实现但需可信 native provider | revision 1；1024 文件、8 MiB/项、总 32 MiB、512 KiB DLL 工作集；Step ≤64 KiB 或16项；SHA-256 精确清单/显式批准/登记 generation 比较，未知算法拒绝，失败不写登记或授权 | TEST1377 的独立 hashlib 参考、设备原生 SHA-256、篡改/增删改名/撤销/租约/容量/取消/线程/释放及双配置设备门；[合同与调用](../positron_runtime/INSTALLED.md)，存储另经独立READY入口准入；EXE 首装和更新由独立宿主适配 |
| 登记转换与提交结果读回 | `PRuntime_RevisionReconcileRegistration` | 已实现但仅 native 观察 | COMPLETE prepare候选、精确v1转换/完整批准与资源/schema比较；一次租约/读回，无分配或写入；generation递增且不回绕；结果不明、缺失/不可读/冲突拒绝，失败输出不变，不授予启动权 | TEST1378覆盖响应丢失、旧/新记录、READY赢取消、重试确认、墓碑/容量/身份/版本、partial lease、重入与重复读回；[调用合同](../positron_runtime/INSTALLED.md)，本入口不写CAS；EXE持久登记另循[宿主合同](../positron_app/RUNTIME_HOST.md) |
| 不可启动安装意图协调 | `PRuntime_InstallIntentBegin/Step/GetInfo/Cancel/Close` | 已实现但需可信native登记provider | 单prepare子job≤8KiB；每Step≤1原生callback；NEW/RESUME/FAILED重试、精确CAS/读回及取消；父保有、未知结果UNRESOLVED不重放；只写PREPARING/CANCELLED，无READY/SQL/启动权 | TEST1379的提交响应丢失、明确失败/未知读回与关闭后恢复、部分租约、取消/重复子项/线程/重入及双配置设备门；EXE持久登记由宿主提供，数据准备使用独立子job |
| 安装数据准备与迁移后缀恢复 | `PRuntime_InstallDataBegin/Step/GetInfo/Cancel/Close` | 已实现但仅数据准备 | 活PREPARED意图/SQL批准、独立完整stamp/key；所有pending来源先准入，16×32KiB；逐文件受限迁移/严格版本；组合Runtime工作集≤1280KiB；错误不删除/重放前缀，原DB错误与FAILED/CANCELLED登记错误分离；不写READY | TEST1380真实PDb的零/双迁移、非幂等后缀、坏来源/错误身份/非空库/未来版本、原生位置/登记故障、取消/线程/保有与双配置门；READY消费另走InstalledStorageOpen；EXE首装按宿主合同组合 |
| READY原生安装存储 | `PRuntime_InstalledStorageOpen` +既有StorageExecuteJson/GetInfo/GetError/Close | 已实现但需原生授权与租约 | COMPLETE installed父项/SQL批准、require-existing位置provider；登记刷新、精确stamp/schema、不CREATE/认领/迁移；父/位置租约保持，撤销/取消退休且失败输出不变；1280KiB组合工作集与既有SQL/JSON预算，单owner；队列复用独立复制合同 | TEST1383真实PDb的schema0/1读写、缺库/错误身份/未来版本/只读/部分token/登记变化、取消/线程/重入/父保有与字节不变性；双配置门；最终提交使用独立InstallCommit，EXE入口另有平台/UI验收 |
| 安装页面SQL队列与Browser组合 | 既有ServiceQueue*和Browser受控服务桥 | 已实现但需显式宿主接线 | 创建/执行刷新READY，4队列×8槽/4096-byte复制；实例退休撤销全部队列/清除等待及结果，页面/请求取消不退休实例；UI观察revoked后撤销Browser，停止访问再由worker按队列→存储→revision关闭；旧ABI/预算不变，无瞬时外部撤销或跨库原子性承诺 | TEST1384真实worker/UI与Browser注册/Complete/Pump、局部取消后继续SQL、登记变化/实例取消的兄弟队列收敛、提交后丢弃不重放、回调/线程/容量/关闭及精确行数；EXE installed入口另有平台/UI验收 |
| 最终首次安装登记 | `PRuntime_InstallCommitBegin/Step/GetInfo/Cancel/Close` | 已实现但需可信native持久provider | 活PREPARED意图及相符数据，保有DB/位置/资源/协调租约；刷新完整PREPARING与精确schema，单次CAS后读回；UNKNOWN不重放，取消不能撤回READY；无作者SQL或服务grant，组合工作集≤1280KiB | TEST1385的无SQL/schema0/迁移、准备后schema变化、CAS竞争/丢响应/不可读、取消交错/父子保有/线程/重复关闭；EXE登记/PXI有独立宿主组合；更新不是本入口能力 |
| 显式revision安装读取 | `PRuntime_OpenInstalledEx`及共享Revision/InstalledStorageOpen/ServiceQueue链 | 已实现但仅核验 | 显式期望revision 1..2147483647与generation均精确匹配可信登记；旧OpenInstalled仍只接受1；不伪造旧记录、无发布写入，单revision原预算不变 | TEST1386覆盖rev2读取/存储/队列及旧入口拒绝；Debug/Release 定向门通过，更新发布另有前置 |
| 只读资源更新资格 | `PRuntime_ResourceUpdatePrepare/Step/GetInfo/Cancel/Close` | 已实现但仅核验 | 活installed/独立prepare候选、SQL需当前READY存储且无队列；相同权限/schema及迁移版本/路径/摘要，版本递增；保有两父项/既有租约/DB位置，阻止关闭/SQL/首装冲突；双revision+存储+job+128KiB reserve≤1280KiB，host快照另计；无CAS/服务grant | TEST1386覆盖准入、拒绝、取消/撤销、线程/重入、终态保有、DB字节不变性；父项退休不得报完成；发布另走活资格与登记provider，EXE不能用复制Info自行发布 |
| 同权限及schema的资源更新发布与恢复 | `PRuntime_UpdatePublishBegin/Step/GetInfo/Cancel/Close`、`PRuntime_UpdateObserve` | 已实现，需可信登记provider | 保有活资格与原租约，精确比较current和attempt两行并原子持久化；每次CAS读回，未知不自动重放；1280KiB组合Runtime预算 | TEST1386覆盖PREPARING读回失败、显式恢复、取消、切换响应丢失与新revision重开及原库查询；EXE 已接入持久事务登记与 PXI 更新入口 |
| PXI 安装与更新 | Archive/Runtime公共合同，由EXE接原生输出、首次安装、资源更新、卸载与资源回收 | 有界待扩展 | 不依赖WM6.5 ZIP；Archive CRC不等于物理包含性、批准或登记提交；EXE有更严格128条目/4MiB预算；允许同版本覆盖与升级，拒绝降级 | 首装组合及剩余人工边界见[宿主合同](../positron_app/RUNTIME_HOST.md)；资源更新与恢复、CAB `.pxi` 关联、`positron://apps` 卸载 UI 与 `.ownership` 安全回收均已落地，后续补真实人工矩阵 |
| Runtime API v4 媒体播放权限与服务 | `PRUNTIME_API_VERSION_4`、`PRUNTIME_PERMISSION_MEDIA`（`"media.playback"`）；EXE `app_runtime_media` + `positron-sdk-v4.js` | 有界待扩展 | 仅 `runtimeApiVersion: 4` 可声明 `media.playback`（v1–v3 与重复声明 fail closed）；支持 `browser`/`standalone` 双模式；EXE 每应用硬顶 2 路并发音频槽、按需懒加载 `positron_media.dll`、仅接受同 ID 包资源或经 `network.http` 许可的远端流、页面/应用退出同步停止并撤销全部音频线程 | TEST1408 覆盖 v4 manifest 准入、v1–v3/v5/重复/browser-softkeys 拒绝与 Browser `media.playback` 服务注册/事件/完成/撤销；Win32 62/62 与 EC T820（ARMv6 192 DPI）Debug/Release 双配置真机门通过（0 错 0 dump），实际 PXI v4 音频包人工验收待补 |

## DB：`positron_db.dll`

数据库 DLL 只拥有本地 SQLite、migration、事务、同步 shadow state、outbox 和 conflict
语义；宿主拥有 DB worker、HTTP 调度、Bearer Token、重试和 UI 消息。详细调用流程见
[`positron_db/README.md`](../positron_db/README.md) 与公开头文件。

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| 既有local库只读核验 | `PDb_VerifyExistingLocalUtf8` | 已实现但仅快照观察 | READONLY/no CREATE，无初始化/认领；v1精确身份/schema，路径≤1023/身份≤2048 UTF-8 bytes，逻辑页≤16MiB、固定VM预算；真实元数据表/类型检查，同一读事务后关闭，无句柄/运行权 | TEST1381的缺失/空/正常/只读库、BLOB/NUL/版本/模式/伪表/损坏文件、重复核验及字节/journal不变性；双配置门。可写句柄使用独立准入入口；READY消费另经Runtime独立入口 |
| 既有local库可写准入 | `PDb_OpenExistingLocalUtf8` | 已实现但须原生租约 | 保留只读快照，无CREATE的实际可写连接在BEGIN IMMEDIATE内复核身份/精确schema；拒绝只读fallback，不初始化/认领；至多两连接、各100000 VM预算、逻辑16MiB quota；返回空闲owner-worker句柄，原生包含性/防替换与独占协调贯穿寿命 | TEST1382复用坏库/字节不变性，验证竞争写锁BUSY、旧探针后身份变化拒绝、受限写入和冷重开精确读回；双配置设备门；Runtime READY组合由InstalledStorageOpen提供 |
| 持久本地身份精确绑定 | `PDb_BindLocalIdentity` | 已实现但需可信 native 调用 | local-full/空闲，身份 UTF-8 ≤2048 bytes；写锁内首次绑定仅限 pristine DB，已有 TEXT stamp 必须逐字节相等，错误库/损坏 stamp 拒绝，不删除/重新认领 | TEST1368 双配置门保护重复绑定、开发/安装 stamp 区别、非空未认领库与 BLOB 拒绝；物理 containment/发布者证明不是 DB 职责 |
| 本地 SQLite 打开、typed bind/column、事务、取消和错误 | `PDb_OpenUtf8`、`PDb_Prepare`、`PDb_Bind*`、`PDb_Column*`、`PDb_Begin/Commit/Rollback/Cancel` | 已实现但有界 | 固定 SQLite 3.53.4；VS2008/WM6 ARMV4I；SQL ≤32 KiB、body ≤1 MiB；DB/statement handle 不跨线程，DLL 不创建线程 | TEST1321 覆盖 UTF-8 文本、SQL/bind 超限、类型读取、事务/取消/错误；正式工程已接入；断电、真实设备文件锁和峰值内存仍需设备门 |
| 本地完整 SQL 与原子 migration | `PDb_Exec`、`PDb_ApplyMigration` | 已实现但有界 | 完整 SQL 模式允许 SQLite 本地语法；同步模式禁止直接 DDL、ATTACH/DETACH、PRAGMA、扩展和事务 SQL，schema 只能由 migration 原子推进版本 | TEST1321 覆盖本地/同步创建、版本/事务状态、失败回滚、模式隔离和同步限制；journal 恢复仍需设备 fixture |
| 显式受限迁移与严格 schema 版本 | `PDb_GetMigrationVersion`、`PDb_ApplyMigrationRestricted` | 已实现但仅 DB 原语 | 空闲 local-full；版本在 BEGIN IMMEDIATE 内比较，target=expected+1；UTF-8 SQL ≤32 KiB/64 条，共享工作预算/取消；v1 限 main 建表/索引与普通 DML，保护私有元数据；DDL/数据/version 一起 COMMIT，失败不发布 report | TEST1366 双配置门覆盖合法/非法 schema、类型/长值/NUL/版本拒绝、预算/执行中取消/重入、DDL/DML 与延迟约束 COMMIT 回滚；Runtime 仍须证明身份/权限、隔离映射和 manifest 文件来源，不开放旧完整 migration 或 JS DDL |
| 请求级受限 SQL、work budget 与取消 | `PDb_ExecuteRestricted` | 已实现但需显式调用 | v1 size/version；仅空闲 local-full connection；authorizer 限 main 查询/DML 和函数 allowlist，拒绝私有表/DDL/连接策略/事务控制；8 条×2048 SQL bytes、16 bind/column、16 总行、4096 总结果 text bytes；共享至多一百万 work units，非 VFS/墙钟抢占；typed 临时行只借至回调返回，失败不发布 report，COMMIT 成功后才交付 | TEST1363 的授权、容量、精度、预算/执行中取消、提交/批失败回滚及旧 TEST1321 双配置设备门；Runtime 仍须提供 manifest/实例隔离、迁移准入、4096-byte JSON、授权/生命周期，不是普通网页 SQL 或恶意代码沙箱 |
| 离线 outbox、游标、tombstone 与 typed row JSON | `PDb_SyncConfigure`、`PDb_SyncRegisterTable`、`PDb_SyncBuildRequest` | 已实现但有界 | 仅单列 INTEGER/TEXT 主键；NULL/整数/实数/文本/BLOB 显式标签；不发送 SQL；请求/响应 ≤1 MiB | TEST1321 覆盖主键约束、本地写入、事务合并、固定 request envelope/size-probe、整数边界、REAL/NULL/BLOB、文件重开和 tombstone 基准版本；复合主键/字段级 merge 不在 v1 |
| REST 响应原子应用与服务器权威冲突 | `PDb_SyncApplyResponse`、`PDb_SyncGetConflicts`、`PDb_SyncCopyConflict`、`PDb_SyncResolveConflict` | 已实现但有界 | 仅成功 2xx、schema hash/version 匹配且 JSON 完整时推进状态；op_id 幂等；冲突保存本地/服务器行并恢复服务器行 | TEST1321 覆盖 accepted、多页 pull、typed response、upsert/delete 冲突、冲突元数据不匹配拒绝、失败整批回滚、版本冲突、retry-local 和冲突列表；`scripts/db_sync_fixture.py` 提供独立 op_id/冲突/tombstone/分页/auth fixture；真实 HTTPS、宿主 worker、重启恢复和设备断电仍待集成门 |
| 加密数据库、WAL、远程 SQL、多主/复合主键和自动字段 merge | 当前没有公共承诺 | 暂缓 | 不通过 ODBC/远程数据库客户端或放宽 SQL 边界补齐 | 只有新的消费者、固定协议和可验证的 WM6 资源预算出现后再评估 |

## HTTP：`positron_http.dll`

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| reference 解析 | `PHttp_ResolveReference`、`PHttp_ResolveReferenceUrl` | 已实现 | host/port 入口保持兼容；URL 入口保留显式 scheme 和非标准端口，非法 scheme、端口、控制字符和截断安全失败 | TEST1064/1065/999 及 Core/应用 callback 复用证据 |
| HTTP/HTTPS GET/POST、进度、最终 URL 和 response 释放 | `PHttp_Get[Ex]`、`PHttp_GetUrl[Ex]`、`PHttp_Post[Ex]`、`PHttp_PostUrl[Ex]`、`PHttp_ResponseGetFinalUrl`、`PHttp_FreeResponse` | 已实现 | 完整 response body 上限 4 MiB（≥64 KiB 走 `0x42000000+` 大内存池）；完整正文 HTTPS 支持 6 槽 30s 同源 Keep-Alive 连接池与有界 RFC 1952 `gzip` 解压（miniz，4 MiB 上限）；Content-Length 截断、分块/读取/分配失败均丢弃 body 并返回 `status_code=0`；redirect 有界；URL 省略协议只默认 HTTPS，HTTPS→HTTP 降级被拒绝；旧 `PHttpResponse` 布局不变 | TEST3 的 final-URL 断言、TEST1064/1065/999、应用资源接线；继续用受控重定向和超限 fixture 检查一致错误 |
| Cookie 会话与脚本投影 | HTTP `PHttp_CookieJar*`、`PHttp_GetSessionUrl/PostSessionUrl`；Browser `RegisterCookieCallbacks` | 已实现但需宿主接线 | 64 项/256 KiB jar，4096-byte 单条/8191-byte 输出；属性、逐跳接收/选择、HttpOnly 与 SameSite 由 HTTP 拥有；Domain 需可信后缀回调，scheme+精确 host 判站；`positron.exe` 已接入进程内共享内存 jar（缺持久化与公共后缀快照） | TEST1390 的回环登录/303/退出、共享脚本 jar、配置隔离及相邻门；[完整合同](HTTP_COOKIES.md) |
| 请求网络阶段观察 | `PHttp_GetEx2`、`PHttp_GetUrlEx2`、`PHttp_PostEx2`、`PHttp_PostUrlEx2`；TLS 转发 `PTls_ConnectEx`/`PTls_ConnectVerifiedEx` | 已实现但有界 | request-scoped `size/version` observer；同步、固定 UTF-8 快照、一次终态；`received/total` 保持解码 body 语义，未知总量为 `-1`；WinInet DNS/代理/socket 不可分辨时以 `PHASE_MERGED` 报告，不伪造细分；回调禁止重入/cleanup，不暴露 header/body | TEST3/4/999 的 HTTPS GET/POST 阶段、非法 scheme fail-closed 与 WMDC Debug 设备门；重定向、受控 HTTP provider 失败和并发隔离继续按测试文档扩展 |
| 流式请求与跨线程取消（GET/通用六方法） | `PHttp_StreamCreateGet/CreateRequest/Get/Execute/Cancel/GetResult/GetHeader/Close` | 已实现但有界 | 4096-byte 借用块、64-bit transfer-decoded counts、显式 1 byte–1 GiB quota；通用请求支持六方法与 256 KiB 正文、最长 300 s 期限（`PTLS_TRANSPORT_VERSION_2`）；响应头/trailer 各 16 KiB/64 项、行 1023 bytes、最多 5 redirects；final URL/status/metadata/重复普通头；identity encoding，TE/CL 冲突与压缩拒绝；Cancel 唯一跨线程操作，终态锁线性化，join 后释放；直连 IPv4、HTTPS 固定验证且不降级 | TEST1342/1343、TEST1398（SSE/六方法/跨源敏感头拒收）双配置门。EXE 接线见消费者边界；代理与流式压缩另行取舍 |
| 有界字节 Range / `206 Partial Content` 流式读取 | `PHttp_StreamCreateRangeGet`、`PHttp_ParseRangeHeaders`、`PHttp_StreamGetRangeInfo` | 已实现但有界 | 单区间 `Range: bytes=start-end`（`end == -1` 开放区间）、拒绝重复 `Range` 头、沿用 300 s 期限与跨源敏感头拒收；`206` 在 `headers`/`sink` 前严格校验单 `Content-Range`、起点一致、终点不越界与 `Content-Length` 一致性，畸形/错位区间以 `PHTTP_STREAM_PROTOCOL` fail closed；支持 `200 OK` 忽略回退与 `416` `bytes */total` 解析 | TEST1406 覆盖纯头解析、15 组回环 206/302/307/416/200/对抗错位与跨线程取消，以及经 HTTP 206 分块直连 `positron_media` WAV 与 FFmpeg H.264/AAC MP4 流式解码与非零 seek；Win32 62/62 与 EC T820（ARMv6 192 DPI）Debug/Release 双配置真机门通过（0 错 0 dump） |
| 下载头预检、建议名与最终响应复核 | `PHttp_ProbeCreateGet/Get/Cancel/GetResult/Close`、`PHttp_SuggestDownloadName`、`PHttp_ProbeMatchFinalHeaders` | 已实现但有界 | size/version、真实 GET 最终头后关闭、零正文交付而非零 wire traffic；旧 StreamGet 不变；UTF-8 basename ≤255 bytes、Disposition ≤511 bytes/32 参数、UTF-8 filename* 优先；无命名参数才取最终 URL 段，缺失/非法/未支持/超限分别返回决策，失败不部分写出；非 2xx 独立 HTTP_STATUS，真实响应变化在 sink 前返回 CHANGED；Cancel/join 后关闭 owned slot，元数据匹配不证明正文身份 | TEST1350 离线 loopback 的名称/预算/重定向/未知长度/错误/取消/超时/生命周期及两次 GET 匹配或零正文拒收，TEST1351 verified HTTPS；双配置 ARMV4I 门。EXE 拥有 generation、用户确认、WM6 名称/路径/权限及保存，接线与人工门不由 DLL 测试代替 |
| TLS 初始化和安全开关 | `PHttp_Init/Cleanup`、`PHttp_SetInsecure` | 已实现但默认安全 | insecure 只可由应用显式打开；证书/hostname 风险不能由 HTTP 静默吞掉 | TLS/HTTP 组合门；发布前继续审查旧 mbed TLS 风险 |
| CORS、referrer、loading/fetch-priority、缓存策略 | 当前没有稳定公共策略入口 | 有界待扩展 | 必须先确定 Browser/HTTP/Core owner、请求代际、旧页保留和取消语义；不能只按标准名称添加字段 | 需要真实页面或消费者证明阻塞，并提供 loopback/offline fixture |
| HTTP/2、WebSocket、完整代理和无限缓存 | 当前没有公共承诺 | 暂缓 | 超出 WM6 资源和当前请求模型 | 只有新的明确产品范围才重新评估 |

## Image：`positron_image.dll`

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| bitmap 解码、像素创建、信息读取和 GDI 绘制 | `PImage_CreateBitmapFromMemory/FromPixels`、`PImage_BitmapGetInfo`、`PImage_DrawBitmap` | 已实现 | 覆盖 WM Imaging/GDI+（BMP/PNG/JPEG/GIF；WM6 >4× 下采样回退 1:1 解码与预乘均值下采样）、libjpeg-turbo 与 libwebp 1.4.0 纯 C 解码子集（VP8/VP8L/ALPH/VP8X/动图首帧 ANMF，无编码/AVIF/动图播放）；输入长度、像素尺寸和平台绘制失败返回 `PIMAGE_ERROR_*`；句柄由调用方释放 | Image 组件回归、Core paint 集成；native 像素观感仍需人工门 |
| SVG 解码、信息读取和绘制 | `PImage_CreateSvgFromMemory`、`PImage_SvgGetInfo/DrawSvg` | 已实现但有界 | libsvgtiny 错误映射到 `PIMAGE_ERROR_SVG_BASE`；解析前只把有界的简单 class 规则转换为行内 paint style；调用者没有提供 viewport 时，合法根 `viewBox` 的圆整宽高作为自然画布，只提供一边时按比例补齐；stroke 支持有界 `rgba()`/`stroke-opacity` 与 butt/round/square linecap，并在 GDI 前保持 alpha；复杂 CSS、超预算或不支持语法 fail closed | TEST1315 的真实 IANA class/gradient/viewBox/自然尺寸/重复绘制、TEST1316/1317 的 Core 背景回归、TEST1318 的 CSS data URI 链路和 TEST1319 的精确 rgba round-cap 像素回归均已通过；真实 `positron.exe` 页面视觉仍需应用门 |
| bitmap 编码 | `PImage_EncodeBitmap[Ex]` | 已实现但按格式裁剪 | 缺少 encoder 返回 `PIMAGE_ERROR_UNSUPPORTED`；输出 buffer 由对应 free 入口释放 | 格式能力以头文件和组件 README 为准，不扩大为无界格式集 |
| picture/source 选择、generation 和事件 | Core/Browser 公开 relation/notification 组合 | 有界待扩展 | Core 选择、Browser generation，宿主 I/O/decode；过时事件不得改变 current source | TEST1299/1300 已验证 generation/终态；完整 loading 仍需消费者证据 |
| 视频、canvas、动画图像和完整色彩管理 | 当前没有公共承诺 | 暂缓 | 需要额外线程、内存和绘制合同 | 不作为当前 WM6 主干目标 |

## Media：`positron_media.dll`

第三方应用的头文件、集成步骤、回调示例和状态合同见
[positron_media/README.md](../positron_media/README.md)；本节只保留能力矩阵和验收边界。

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| source callback、探测、opaque session 和 host-driven pump | `pm_probe`、`pm_open/close`、`pm_pump`、`pm_pause/resume/stop/seek` | 已实现但有界 | 输入一次性受 16 MiB 上限；无 seek 回调可顺序打开，提供但失败的 seek 拒绝；I/O/无进展错误不由 codec 尝试覆盖；probe 失败不改输出；回调 buffer 只在同步回调期间有效；无长期线程/网络 | TEST1312/1331–1335 的 Debug/Release 设备门覆盖 ABI、输入错误、恢复失败、WAV 与 H.264/AAC/MJPEG/MP3/TS/PS MPEG/AMR EOF/seek 重播、软解音视频回调暂停/恢复、回调错误、停止态守卫和独立 session 释放；输入容量、非零压缩 seek 及其他 codec 生命周期仍待门 |
| WAV PCM 与 IMA ADPCM 软件音频 | `pm_audio_block` S16LE callback | 已实现但有界 | PCM 8/16-bit、mono/stereo；IMA 只接受 4-bit、完整块、每声道四字节交错组，samples_per_block 与块长度相符且 ≤2048（最大合法值 2041）；有效 fact 裁尾，无 fact 保留 padding；错误 chunk/索引/保留字节/对齐拒绝，超容量返回 LIMIT，不回退绕过；`AUTO` 对 PCM 先尝试设备 WaveOut | TEST1312/1331/1337 的 Debug/Release 设备门验证 PCM8 mono/PCM16 stereo 与 8 kHz IMA mono/stereo 的实际样本、PTS/时长、块内/边界/EOF seek；IMA 逐字节参考比对、后置/缺失 fact、合法大块与超容量拒绝已覆盖；其他采样率、IMA 非 WAV 布局仍未验收，部分编码块明确不支持 |
| WM6 DirectShow/ACM/WaveOut 原生能力 | 内部 `CLSID_FilterGraphNoThread` 探测、PCM `WaveOut`；公共头不暴露 COM | 有界待扩展 | WaveOut 仅覆盖设备接受的 WAV PCM，8-bit 设备格式也统一发出 S16LE 借用回调；callback-backed DirectShow source filter、native 视频 renderer 和完整 ACM/filter 枚举尚未完成，不把 graph 存在误报为 codec 可用 | Debug/Release AUTO PCM8 已实际选择 NATIVE 并完成 WaveOut/PCM 回调断言；原生完整生命周期、underrun、其他设备格式与未来 source filter 需要独立门 |
| FFmpeg 软解 | 固定 `third_party/ffmpeg-3.4.14`、ARMV4I archive 和 `POSITRON_PORT.md` | H.264/AAC/MJPEG/MP3 与 TS/PS MPEG/MP2、AMR-NB/WB 短媒体解码合同已实现；其他格式有界待验证 | custom memory AVIO；编译集合为 AVI/MP4/MOV/MPEG-PS/MPEG-TS/FLV/WAV/选定裸流及 H.264、MPEG-4 Part 2、MPEG-1/2、MJPEG、H.263、AAC、MP2/MP3、AMR-NB/WB、PCM/IMA ADPCM；H.264 仅 Baseline（含 constrained）/Main、8-bit 渐进 I420，最多 640×480，即使 options 请求更大也不放开；全范围 I420 以现有 flags 的 FULL_RANGE 位标明，未公开完整色彩管理；源 PTS 不归零，缺失视频 PTS 可从已知前帧 PTS/时长有条件推导并以 PTS_INFERRED 标明，seek 清除推导状态；音频 AAC-LC/S16LE 最多双声道；SPS 与实际帧均有拒绝守卫 | TEST1332–1335 在 Debug/Release 设备上验证 MP4/AVCC H.264/AAC、VGA Main/B 帧、ADTS AAC mono、AVI/MJPEG+MP3 stereo、44.1 kHz mono MP3、TS/MPEG-2+MP2 和 PS/MPEG-1+MP2、单声道 AMR-NB 8 kHz/WB 16 kHz 的像素/范围、PCM/样本数、PTS/时长与尾帧推导标记、EOF/seek、回调暂停/恢复、profile/布局/隔行/尺寸拒绝、截断头及独立 session 关闭；AMR 每块 20 ms、PCM 幅度/过零与 seek 后重播校验值一致；AMR 其他码率/DTX/丢失帧/3GP、其他编译格式、截断 payload、帧率、underrun、峰值内存和真实设备仍需门；AVC 专利与 GPL 组合需发布前审查 |
| MPEG-4 Part 2 有界解码 | MP4 Simple/Advanced Simple、AVI Simple + MP3；`pm_probe/open/pump/seek` | 短媒体合同已验收 | extradata VOL 有界前缀检查矩形/4:2:0/渐进式及应用/VGA 上限；无 extradata 或码流内参数变化依赖实际帧守卫；不保证 Qpel/GMC 或全部 ASP 编码工具 | TEST1344 双配置 WM6 门覆盖实际 I420/flags、PCM、PTS/时长、三 session 各两次解码与 seek 零校验值一致、7-byte 短读、不可 seek AUTO、音视频 STOP/负 callback、EOF/停止态/关闭及隔行/超限/截断头拒绝；复杂工具、坏 VOL 分支和非零 seek 仍待门 |
| H.263 有界解码 | AVI H.263 CIF、H.263+ 自定义 VGA；`pm_probe/open/pump/seek` | 无音频短 AVI 合同已验收 | 8-bit 渐进有限范围 I420、最多 640×480；不代表裸流、3GP 或复杂编码工具已验收 | TEST1347 双配置 WM6 门覆盖三帧 I/P/P、plane/stride/像素取样/flags、PTS/时长、三 session 各两次解码与 seek 零校验值一致、短读/不可 seek AUTO/SOFT、暂停/视频 STOP/负 callback、EOF/停止态/关闭、704×576/应用尺寸/截断头拒绝；音视频组合及非零 seek 仍待门 |
| FLV 有界解码 | H.264 Baseline + AAC-LC stereo、Main VGA/B 帧无音频；`pm_probe/open/pump/seek` | 短媒体合同已验收 | 保留非零视频起点、毫秒量化音频 PTS 和 priming；FLV1/Sorenson H.263 明确不支持，容器支持不代表所有 codec 支持 | TEST1348 双配置 WM6 门覆盖有限范围 I420/flags/stride/像素取样、30×1024 stereo PCM、各三 session 三遍解码与 seek 零 PCM memcmp、短读/不可 seek AUTO/SOFT、暂停/音频或视频 STOP/负 callback、EOF/停止态/关闭、超 VGA/FLV1/截断头拒绝；FLV MP3、坏 tag/payload、非零 seek、实时同步仍待门 |
| H.264 Annex-B 有界解码 | Constrained Baseline 320×240、Main VGA/B 帧无音频；`pm_probe/open/pump/seek` | 短裸流合同已验收 | PTS=-1、不设 PTS_INFERRED；名义时长取不变 SPS 的两 tick 间隔，缺失 timing 为零；输出前扫描缓存，单 SPS/PPS NAL ≤4096 bytes，固定解析器检查有效位消费；仅接受一个不变 SPS/PPS 及相同重复，不同有效参数集返回 UNSUPPORTED；普通/IDR slice 预读最多 64-byte 前缀，必须引用已定义的同一 PPS，不硬编码 ID0；严格解码错误/损坏帧返回 FORMAT，不交付该帧/正常 EOF，后续 pump/pause/resume/seek 为 STATE，前面有效帧不撤回；缓存零点重建，正值 seek NOT_SEEKABLE 且不改状态 | TEST1349 双配置门覆盖像素/stride/KEY/未知 PTS/名义或零时长、SPS/PPS 重复、ID1、三 session 三遍重播及生命周期；profile/布局/尺寸/不同参数集/固定损坏/缺失引用/定义晚于引用均在打开前拒绝、probe 不变；有效前缀后 4096-byte 越界 ID 为 FORMAT，4097-byte 为 LIMIT（非合法最大参数承诺）；截断 slice 分别零/两帧后 FORMAT 与终态关闭，完整边界两帧正常 EOF/重播。VFR/SEI、其他 slice 工具/损坏模式、合法极限参数、重建故障与峰值内存仍待门 |
| 可选单视频 host-clock 调度 | ABI 1.1；`PMEDIA_OPEN_SCHEDULE_VIDEO` + 显式 SOFT + video callback；MP4/MOV、AVI、FLV 恰好一个视频 stream | 短视频到期回调及固定 FLV 时间戳守卫已验收 | 默认 flags=0 忽略 clock 并保留旧 demux 补时；调度在 demux 前 NOFILLIN，缓存重建保持；首帧非负 PTS 对齐交付时钟，一帧 pending/提前 WOULD_BLOCK，每 pump 最多一帧且不丢迟到帧；负/回退宿主 clock ARGUMENT 不推进，pause/STOP 后首个 resume pump 排除暂停间隔；仅缓存 seek 零，正值 NOT_SEEKABLE 不改状态；无非负帧 PTS/呈现回退 FORMAT，错误终态一次；已有起点后的输出层推导带 INFERRED，重复/向前间隔保留；AVC 可从 decoder SPS timing 取得名义时长，非 VFR/起点 | TEST1352 双配置门保护原 MP4/AVI/FLV 像素/源 PTS、deadline、暂停/重播/关闭、INT64_MAX 与非法输入；七条 Baseline FLV 控制各用可 seek/不可 seek 源及三个调度 session，默认控制三帧；未知/负起点零帧、回退保留一帧后具体时钟错误，推导标记、重复/间隔、EOF 与不重读 source 均验证。PTS-only 回退但 DTS 单调、其他容器、无 timing/未知时长/推导溢出、完整 VFR/SEI、总内存/重建故障仍待门；非音视频同步/实时证明 |
| 可选纯音频样本时钟调度 | ABI 1.2；`PMEDIA_OPEN_SCHEDULE_AUDIO` + 显式 SOFT + audio callback；与视频开关互斥，仅 WAV PCM、单音频 ADTS AAC-LC/MP3 | 已实现但有界 | 首块样本 PTS=0，之后按已消费样本总数换算，不恢复源 PTS/间隔；decoder 裁剪后计时，无裁剪信息不猜 padding；一块 pending，≤8192 samples/声道、32768 bytes，WAV ≤2048 samples/声道；每 pump 至多一次回调，提前或背压 WOULD_BLOCK 保留同块，STOP 消费后暂停；沿单调活动 clock/暂停规则，仅缓存 seek 零；负 callback/解码错误终态一次；不包含 WaveOut/设备播放时钟或音视频同步 | TEST1353 比较 WAV PCM8 mono/PCM16 stereo、ADTS mono 与 gapless MP3 的默认完整 PCM、可 seek/不可 seek 的到期/重播全部字节和样本时轴；截止前 1 µs、负/回退/极大 clock、暂停保留、背压重复、STOP、EOF/错误一次性、缓存及非法/不支持输入均有断言。TEST1354 验证固定 ADTS 48↔44.1 kHz/单↔双声道变化：完整首段 PCM 保真、变化块交付前 FORMAT、一次性失败终态，默认解码仍输出全部片段；MP3/其他采样配置变化、极限块、重建故障/峰值内存与实际音频队列仍待门 |
| 可选混合源时钟调度 | ABI 1.3；`PMEDIA_OPEN_SCHEDULE_AV` + SOFT + 两个 output callback；MP4/MOV 恰好 H.264/AAC-LC 两流 | 已实现但有界 | 共同首 PTS 对齐活动宿主 clock，源 PTS 不重写；两路各一个待输出槽，按 PTS 合并、同值音频优先，每 pump 至多一次 callback；任一路背压保留并阻止后续输出，STOP 消费后暂停；两个内存 demux 游标共享输入，无产品包队列；解复用后单包 >256 KiB LIMIT，并非 FFmpeg 分配前或总内存上限；缓存 seek 零重建，错误终态一次；源 PTS 为 decoder best-effort，不保证原包 PTS 保真或拒绝全部包时间轴异常；无设备播放时钟纠偏 | TEST1355–1357 的 WM6 门比较 Baseline 320×240/Main VGA B 帧 + AAC 全帧有效字节校验值/全部 PCM 字节、到期合并/背压/STOP、暂停/缓存/终态；固定 empty edits 验证非零起点、AAC 裁剪和两种 EOF 尾部；固定 CTTS 验证视频负起点零输出 FORMAT、呈现回退保留首帧/19 块 PCM 后 FORMAT、重复/间隔及 DTS 回退控制，错误一次性/STATE；有效 filler 首包超限零输出 LIMIT。未知 PTS、音频侧异常、其他视频/AAC 参数变化、其他 edit-list、合法极限包、故障/总内存及真机同步仍待门 |
| 混合 AAC 配置变化拒绝 | 同上混合模式；MP4 sample-description 的 NEW_EXTRADATA | 有界子集已验收 | DLL 在送入音频 decoder 前与初始配置逐字节比较，相同描述允许、不同描述 FORMAT；不动态重配置，不判断语义等价，不改变默认/单流路径或 ABI；保留输出格式守卫作为额外防线 | TEST1358 双配置 WM6 门保护重复描述的三帧/60 块及缓存重播；48→44.1 kHz、mono→stereo、stereo→mono、mono→stereo→mono 在两帧/首段 30 块后拒绝，首段 PCM 全字节匹配独立设备 ADTS 参考，变化段无回调；两种 seekability、短读/禁读源、错误一次性/STATE/stop/close。其他 ASC/切换形状、视频参数变化和默认模式动态重配置不在此证据内 |
| MP4 H.264 参数切换守卫 | 固定参数解析器；完整带内 SPS 及 NEW_EXTRADATA 外带 avcC；默认与混合模式 | 有界子集已验收 | 送 decoder 前检查 profile/逐行/布局/应用及 VGA 尺寸边界，避免旧帧标志迟滞；合法尺寸/profile 不冻结，新验证错误在默认模式也锁存 STATE，错误一次性；不保证排空合法队列或任意重配置 | TEST1359/1360 双配置 WM6 门分别验证 AVC3 带内与 AVC1 描述切换：重复参数和 Baseline→Main VGA/B 帧各六帧/29 块，视频有效字节校验值/全部 PCM、到期/背压/暂停/缓存重播保持；默认超限/High/4:2:2/隔行及应用宽度上限保留三帧/29 块后拒绝；混合超限/profile 在 open 零输出拒绝，隔行在 pump 保留一帧/19 块后拒绝。其他描述组合、PPS/其他 NAL 长度、损坏、故障/峰值仍待门 |
| MP4 NAL 长度切换与包内守卫组合 | AVC3 的 avcC 从四字节切至两字节长度；上述默认/混合子集 | 固定组合已验收 | 两个外带 SPS/PPS 均为初始合法 Baseline，实际变化由包内 SPS 提供；守卫必须使用当前长度，不能由外带拒绝掩盖包内漏检；不新增 ABI 或产品代码 | TEST1361 保护同样的合法六帧/29 块、超限/profile/隔行及应用尺寸拒绝、具体 SPS 错误来源、前缀内容、两种 seekability、背压/暂停/缓存重播和失败态。反向/一字节长度、其他描述与损坏 framing 仍待门 |
| MP4 有效视频参数恢复 | AVC3 包内 SPS/PPS、AVC1 外带描述 1→2→1；默认/混合模式 | 固定恢复子集已验收 | 完整 Baseline→Main VGA/B 帧→Baseline，不冻结合法参数；每帧尺寸以 callback 为准，不随打开快照固定画布；无 ABI 或产品代码改动 | TEST1362 双配置 WM6 门与三段重复对照均为九帧/29 块，恢复段尺寸/flags/视频有效字节校验值匹配初始 Baseline，PCM 全字节保持；两个切换点背压/暂停、PTS/截止、两种 seekability、禁读源及缓存重播。其他恢复形状/PPS、坏 framing 和故障/峰值仍待门 |
| 可选流式按需 I/O | ABI 1.4；`PMEDIA_OPEN_STREAMING_IO`、`pm_probe_ex`；便携 WAV 与 FFmpeg 滑动窗口 AVIO | 已实现但有界 | 解除 16 MiB 整文件拷贝上限，32 KiB AVIO + 64 KiB 滑动读窗，单压缩包上限 512 KiB；与旧内存调度标志互斥，拒绝 NATIVE；可 seek 源支持非零 `pm_seek`（AAC/AMR 重建解码器），不可 seek 源支持顺序流与 `WOULD_BLOCK` 无损挂起恢复（`AVSEEK_SIZE` 未知尺寸返回 0 规避 FFmpeg 3.4 `mp3dec` 无符号下溢，部分读后清零粘滞 `eof_reached`/`error`）；打开期阻塞与流中 I/O 错误 fail closed | TEST1403 覆盖 20 MiB 虚拟 WAV 探测/非零 seek/跨 18 MiB 读、`WOULD_BLOCK` 恢复、不可 seek 顺序流、IMA WAV 块内 seek 及 FFmpeg MP4/MP3 流式 AVIO 与流中 I/O fail-closed；Win32 62/62 与 EC T820（ARMv6 192 DPI）Debug/Release 双配置真机门通过（0 错 0 dump） |
| 通用 WaveOut S16LE 播放与硬件主时钟 | ABI 1.5；`PMEDIA_OPEN_AUDIO_WAVEOUT`、`pm_set/get_volume`、`pm_set/get_muted`、`pm_get_playback_clock_us` | 已实现但有界 | 4 槽环形 `WAVEHDR` 队列，可与 `STREAMING_IO`/`SYNC_AV` 组合、与旧 `SCHEDULE_*` 互斥并拒绝 NATIVE；满槽与尾部排空返回 `WOULD_BLOCK`，最后一块播完才发 EOF；软件定点音量（0..65535）与静音不改全局音量；`waveOutGetPosition` 硬件主时钟单调钳制，seek/stop 原子复位 | TEST1404 覆盖标志/参数守卫、4 槽真实硬件背压、单调时钟推进、暂停冻结、非零 seek 重锚、排空 EOF、重复 3 轮开关及 FFmpeg MP3 流式 WaveOut；Win32 62/62 与 EC T820（ARMv6 192 DPI）Debug/Release 双配置真机门通过（0 错 0 dump）；真实公放听感/来电打断留人工验收 |
| RGB565 转换、P4 NEON/VFP/SIMD 加速与音频主时钟 A/V 同步 | ABI 1.6；`pm_convert_video_rgb565`、`PMEDIA_OPEN_SYNC_AV`、`pm_get_sync_stats`；P4 `yuv420_to_rgb565` / `pcm_fltp_to_s16le` / `PositronAccelMediaDsp` | 已实现但有界（ARMv7 NEON 待实机门） | `pm_convert_video_rgb565` 支持有限/全范围 BT.601、奇偶尺寸与非紧凑行距，分发至 P4 加速表（ARMv7 仅 `d0–d15/q0–q7` NEON、ARMv6+VFP11 RunFast `d0–d15` + FFmpeg `float_dsp_vfp.S`、ARMv6 `USAT8`、ARMv5TE/x86，跨 DLL 复用插件钉住引用计数并响应进程禁用标志）并位精确回退内置 C89；`SYNC_AV` 与旧 `SCHEDULE_*` 互斥、拒绝 NATIVE，独立视频待发帧不阻塞音频队列，按 `+15 ms` 提前保持、`-40..-250 ms` 渲染丢帧、`< -250 ms` 非参考解码跳过分级调度并在追平/seek 后自动恢复 | TEST1405 与 TEST1397 覆盖参数守卫、奇偶尺寸与有限/全范围位精确对照、P4 A/B（含 EC T820 S3C6410 VFP11 AAC Float DSP 实测提速）、WAV/MP4 提前保持/准时交付/分级丢帧/seek 复位与静音 Audio-Master 播放；Win32 62/62、CeGCC 双反汇编门与 EC T820（ARMv6+VFP11 192 DPI）Debug/Release 双配置真机门通过（0 错 0 dump）；ARMv7 NEON 实机门待连 PA690 验证 |

Media 首版的目标边界是 decoder/playback only；不包含编码、DRM、字幕、直播协议、长期工作线程、
AV1、HEVC/H.265、VP9、H.264 10-bit/4:2:2/4:4:4 或高于 640×480 的软件视频。DirectShow
当前只做 graph 可创建性探测，原生播放只落实设备接受的 WAV PCM WaveOut；其他
`PMEDIA_BACKEND_NATIVE` 输入仍 fail closed。桌面格式表不能替代设备运行时 filter/codec 探测。
FFmpeg archive 是离线固定构建输入，不在正式工程中联网下载。
`pm_pump` 默认忽略 `clock_us`，可选调度模式例外；`budget_us` 只是处理量提示，不是严格
墙钟预算。所列范围之外的音频/混合格式调度、迟到丢帧和实际设备音频时钟同步尚未实现。纯音频开关的
样本 PTS 不等于源时间戳；EOF 不证明应用音频队列已播完。短小 H.264/AAC/MJPEG/MP3/TS/PS MPEG/AMR/MPEG-4 Part 2/H.263 夹具的解码与 EOF 后 seek
合同不代表其他已编译格式、复杂画面或实时播放已经验收；夹具来源与固定哈希见
[媒体夹具](../test_host/fixtures/media/README.md)。

## Script：`positron_script.dll`

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| context 创建、销毁和 classic evaluation | `PScript_Create[Ex]`、`PScript_Evaluate`、`PScript_Destroy` | 已实现 | 默认 heap 512 KiB，source 128 KiB；超时、内存和 fatal 错误有稳定错误码 | Script 自动回归；任何新 host object 先检查 heap/native-function budget |
| global JSON bridge | `PScript_Set/Get/CallGlobalJson`、register/unregister | 已实现 | global name 128 字节；`PSCRIPT_MAX_NATIVE_FUNCTIONS` 为 40；callback 同步不可重入 | JSON/script 组合门；失败不修改旧 global |
| 显式 native JSON 结果容量 | `PScript_RegisterGlobalJsonFunctionEx`、`PScript_RegisterGlobalJsonFunctionEx2` | 已实现但有界 | v1 256–8192 bytes；Ex2 最高 263168 bytes（256 KiB + 1 KiB 封装及大参数模式），临时 buffer 计入原 heap，旧入口保持 256 bytes，不提高 native/source/执行预算；非法配置保留既有注册 | TEST1341、TEST1399 双配置 ARMV4I 门覆盖旧/Ex/Ex2 容量、非法版本与 Browser 服务载荷 |
| 进程内与静态只读可信字节码缓存 | `PScript_PrecompileToCache`、`PScript_LoadStaticCache`、`PScript_SaveStaticCache`（供 `PBrowser_*BootstrapCache` 调用） | 已实现但有界 | 进程内 LRU 64 项 / 单条 384 KiB / 总计 2048 KiB，ABI 版本 + 128 位哈希 + 逐字节 `memcmp` 精确匹配；静态只读文件仅面向内置固定源码表，校验魔数 `PSBC`/版本/ABI/Duktape 版本/架构与整文件摘要，不开放外部作者字节码输入 | TEST1388 及 PA690 冷启动 `.pbc` 实测（`t_script_init_ms 2774→253 ms`）；不改变脚本隔离或堆预算 |
| module/source provider | `PScript_EvaluateModule`、`PScript_SetModuleSourceProvider`、`PScript_LoadModule` | 有界待扩展 | module 名 128 字节、最多 16 个；缺 source/callback/超限安全失败 | 需要明确模块生命周期和资源取消；当前 Browser 默认不启用完整 module |
| Browser classic session | 由 Browser 使用同一 runtime | 已实现但 opt-in | Browser page heap、native function、listener、字符串、任务和 DOM 对象均固定上限 | Browser/TEST1303–1309 及相邻设备门；`javascript=0` 仍是默认 |
| worker、完整 ECMAScript host、无限异步任务 | 当前没有公共承诺 | 暂缓 | 不引入独立线程 runtime 或无界队列 | 仅在目标应用给出可控资源模型后再评估 |

## Core：`positron_core.dll`

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| HTML/CSS parse、style、layout、page extent 和 GDI paint | `PCore_ParseHTML`、`PCore_ParseCSS`、`PCore_StyleDocument[Ex]`、`PCore_LayoutDocument`、`PCore_PaintDocument*` | 已实现但有界 | 资源、节点、字符串、layout 和 paint 使用项目固定上限；parse/style/layout 失败不泄漏 handle；纵向、自动主轴且子项 `flex-basis:0` 时，已布局实际高度计入父容器 | Core 离线 corpus、正式构建和设备视觉/自动门组合；TEST39 增加 footer 不得覆盖 column-flex 子项的几何断言 |
| 图片发现、异步 fetch/cache、解码与 image box | `PCore_FetchImageResources`、`PCore_FetchImageResourcesEx`、image relation/layout APIs | 已实现但有界 | 旧入口保持同步非零终态失败；Ex 用 READY/PENDING/TERMINAL_FAIL，PENDING 不写 failed cache；cache、SVG/PNG/JPEG/GIF 解码和布局受固定预算，未知状态、坏 body、超限和终态失败 fail closed | TEST18/20/27、TEST1313 离线与 `1313,999` 设备门；真实应用网络图片可见性仍需应用页面门 |
| HTML img 声明尺寸与设备投影 | 既有 style/layout、attribute mutation 和 geometry APIs；不新增 ABI | 已实现但有界 | width/height 每项 ≤128 字节、libcss 22:10 可表示；非法/超限属性不产生 hint，零值保留，作者 CSS 可覆盖；已解码比例、直接 flex image 与 DPI carrier 投影由 Core 拥有，cache 自然尺寸不变；完整现代 aspect-ratio/source 与 replaced-flex sizing 不承诺 | TEST1340 的离线 96/192 DPI cascade、比例、零值、预算、flex、paint/hit、mutation/cache 回归及双配置 ARMV4I 门；真实消费者页面仍须匹配包复核 |
| CSS `data:image/svg+xml` 背景资源 | Core 的 `PCore_FetchImageResources[Ex]` 内部 data-URI 解码；结果复用 Image DLL 和既有背景绘制 | 已实现但有界 | 仅支持 percent-encoded 与 Base64 SVG；URL ≤256 KiB、解码 bytes ≤64 KiB、SVG ≤128 元素/64 `path`；非法 MIME、控制字符、损坏编码和超限 fail closed（可建立 cache key 时记录终态失败），不调用宿主 HTTP callback；background-position/size/repeat 仍由既有 computed-style/paint 路径负责 | TEST1318 覆盖 CSS→Core→Image→GDI、坏 URI 和复杂度超限，`1318,999` Debug ARMV4I 设备门通过；普通网络 SVG/PNG/JPEG/GIF 由 TEST19/20/1316/1317 相邻回归；若需扩大 MIME/解码范围，先提供消费者和新的 bounded ABI |
| DOM/attribute/CharacterData/HTML mutation | `PCore_Node*ById`、`PCore_FormControl*ByIndex`、`PCore_EventDispatchFormControlEx`、relation、serialization 和 Ex mutation callbacks | 已实现但有界 | 失败前预检 id、节点形状、深度、child 数、UTF-8 和容量；native-button target token 只在同步 trusted event 中有效，不创建 DOM id；成功后 layout retained 失效 | TEST1284–1298、1325–1327 及设备门；通用 Node/Fragment mutation 仍不承诺 |
| form owner、validation、selection、reset、modal 和 successful-control snapshot | `PCore_Form*`、`PCore_NodeFormControl*`、interaction/focus APIs | 已实现但有界 | owner、listed controls、fieldset/option state 和提交快照有界；非法/stale target fail closed | TEST1170–1188、1301–1302 和设备门 |
| multipart/default submission 和 FormData encoding | `PCore_MultipartSubmissionEncode`、`PCore_FormDataEncode` | 已实现 | body 上限 1 MiB；file read/free callback 同步借用；缺 callback、读取失败或容量不足不部分写出 | TEST1301/1302；宿主只提供文件 I/O 和 HTTP 调度 |
| File/Blob 对象、异步文件读取和浏览器式上传策略 | native `input type=file` 已由 `positron.exe` 通过 WM6 picker、Core snapshot encoder 和宿主同步 file callback 接入；脚本 File/Blob 仍没有 Browser JS FormData→Core body 交接入口 | 有界待扩展 | Browser 不暴露本地路径或持久 byte handle；Core 只接受自己的 FormData snapshot；缺 callback、权限/大小失败和 stale handle 必须在 body 输出前拒绝 | native picker 进入应用人工门；只有脚本 pairs→Core snapshot 的真实消费者证明阻塞时才提升 |
| 有界 HTML5 `<audio>`/`<video>` 布局与枚举 | `PCore_MediaElementCount`、`PCore_MediaElementInfo`、`PCore_MediaElementInfoById`；UA CSS（`video` 300×150、`audio` `display:none`、`audio[controls]` 240×36、`source/track` `display:none`） | 已实现但有界 | `<video>` 支持 `width`/`height` 表现属性及作者 CSS 覆盖，`<video>`/`<audio>` 作为 replaced box 抑制回退文本子节点；单文档硬顶 8 项（`PCORE_MEDIA_ELEMENT_MAX`），支持 `<source>` 子项选择、`poster` 与 `controls`/`autoplay`/`loop`/`muted`/`preload=none` 标志，不持有解码器或窗口 | TEST1407 覆盖默认/表现/CSS 尺寸、隐藏/带控件音频、`<source>`/`poster`/标志、越界/缺失拒绝及 8 项硬顶；Win32 62/62 与 EC T820（ARMv6 192 DPI）Debug/Release 双配置真机门通过（0 错 0 dump） |
| Range/Selection、MutationObserver、通用 live collection 和完整滚动树 | 当前没有公共承诺 | 暂缓 | 需要额外状态、事件队列和更大资源预算 | 保留在限制文档，不因标准名称直接立项 |

## Browser：`positron_browser.dll`

| 主干能力 | 当前入口/边界 | 状态 | 预算与失败边界 | 证据与提升条件 |
| --- | --- | --- | --- | --- |
| history、fragment、push/replace state、scroll snapshot | `PBrowser_History*` | 已实现但有界 | entry、URL、state 和 scroll snapshot 有界；失败保留旧 entry/旧页面 | next871、history/viewport fixtures 和设备门 |
| navigation candidate/resource transaction | `PBrowser_NavigationCandidate*`、`PBrowser_NavigationResource*`、commit/cleanup snapshot | 已实现但有界 | generation、required/optional gate、retry、fallback、cancel 和 cleanup 都固定；过时 worker 不能提交 | TEST1119–1127、设备门；宿主只调度网络/worker |
| script session、DOM/Event/form/input/lifecycle/viewport bridge | `PBrowser_ScriptSession*` callback tables and dispatch APIs；document delegated `click` 通过 Core `PCORE_DOCUMENT_ELEMENT_TOKEN`，无 id 的 native button 通过同步 target token 暴露属性 | 已实现但有界 | legacy `PBrowser_ScriptSessionCreate` 使用 1.5 MiB heap；`PBrowser_ScriptSessionCreateEx` 允许 0 或 1.5–8 MiB（`PBROWSER_SCRIPT_MAX_MEMORY_LIMIT_BYTES`）的固定 profile，官方应用使用 6 MiB（借 `0x42000000+` 大区）；垃圾回收和 used/peak/limit 查询均为同步有界入口；source 128 KiB、native functions（40）、listeners、collections、strings、FormData/URLSearchParams、Storage、任务队列和 document click listener（64 项）仍固定；支持 `PBrowser_WarmupScriptBootstrap` 与只读 `PBrowser_LoadBootstrapCache`/`SaveBootstrapCache`；超过上限返回 memory error，不创建无界状态；target token 不跨回调保存 | TEST1138/1139、1152–1309、TEST1320/1322/1325–1329/1388/1402 及相邻门；`test_host` 默认关闭、`positron.exe` 默认开启；6 MiB 不是任意网站兼容承诺 |
| 有界产品初始化 | `PBrowser_ScriptSessionBootstrapBegin/Step/Cancel/GetState`；旧 `EvaluateBootstrap` 同步驱动相同目录 | 已实现但需宿主调度 | size/version、非零 generation、最多 40 阶段；Step 最多一个完整产品程序或 GC，不保证固定毫秒；pending/failed/cancelled 拒绝普通入口和 runtime 外借；同一创建线程、空闲取消/销毁，失败不可恢复；既有 heap/source/timeout 不变 | 离线及双配置设备门验证私有 session、取消、失败、错误 generation/线程与原版脚本终态；宿主须在 Step 返回后安排消息，真实应用响应仍须接线验收；单个作者脚本和 task checkpoint 无 continuation |
| File/Blob metadata and multipart consumer bridge | Browser `new FormData(form[, submitter])` 只通过 callback 取得 Core successful-control metadata；`PCore_FormDataEncode()` 只接受 Core-owned snapshot，二者没有 JS pairs 的公共转换入口；native picker→form multipart 已由 EXE 接线 | 有界待扩展 | Browser 不直接读文件、不暴露路径或 byte buffer；Core/宿主的同步 read/free、1 MiB body 和 stale/权限失败边界保持不变 | native picker 由应用人工门验收；脚本 pairs→Core snapshot 只有在真实消费者出现后才提议公共 ABI |
| 受控异步应用服务 | `PBrowser_ScriptSessionRegisterServices[Ex]`、`RevokeServices`、`CompleteService`、`EmitServiceEvent`、`PumpServices` | 已实现但需显式授权/宿主调度 | 默认关闭、宿主可信授权；v1：8 方法×63 ASCII bytes、16 pending、JSON 4096 bytes/16 层、C 副本 ≤16×4097 bytes；v2（`PBROWSER_SERVICE_VERSION_2`）：JSON 上限 256 KiB、深度 32、最多 32 个排队事件与 JS `PositronServices.cancel(token)`；共用原 heap 与 2 个既有 native 槽；完成只复制、owner pump 按完成/事件 FIFO 顺序交付，重复/stale/非法失败不消费请求，撤销/销毁取消等待并丢弃结果；旧 ABI 不变 | TEST1341、TEST1399 双配置 ARMV4I 门覆盖隔离、容量、错误不变性、SSE 事件流、owner/reentry、timeout 与重复销毁；EXE 业务/worker/消息调度、真实界面响应另行验收 |
| 有界 HTML5 `HTMLMediaElement` 脚本桥 | `PBrowser_ScriptSessionRegisterMediaCallbacks`、`PBrowser_ScriptSessionDispatchMediaEvent` | 已实现但有界 | 仅当宿主检测到 `<audio>`/`<video>` 并显式注册时占用 1 个 native 函数槽（`__pcoreMedia`），不改变 `P_BROWSER_BOOTSTRAP_STAGES` 或 `.pbc` 缓存；提供 `play`/`pause`/`load`/`canPlayType` 与 `src`/`currentSrc`/`currentTime`/`duration`/`paused`/`ended`/`volume`/`muted`/`readyState`/`networkState`/`videoWidth`/`videoHeight`/`controls`/`loop`/`autoplay`，允许列表限 11 种媒体事件，其余 fail closed | TEST1407 覆盖注册前后 bootstrap、重复注册拒绝、`canPlayType`/属性读写/`play().then()`/seek/音量静音/pause 与 allowlist 事件派发；EXE `app_page_media` 限制全进程 1 视频 + 2 音频，Win32 62/62 与 EC T820（ARMv6 192 DPI）Debug/Release 双配置真机门通过（0 错 0 dump）；真实页面视觉与交互留人工验收 |
| CORS/referrer、absolute URL policy、完整 image loading | 当前没有完整公共承诺 | 有界待扩展 | 必须为安全边界、旧页保留、generation 和取消建立独立合同；不能由宿主临时决定 | 需要真实页面/消费者和 loopback fixture |
| 多个窗口、bfcache 和跨窗口 history | 当前没有公共承诺 | 暂缓 | 需要额外 browsing context、持久状态和资源预算 | 只有新的明确产品范围才重新评估 |

## 从“有界待扩展”提升为“已实现”

一项能力只有在以下证据齐全后才更新为“已实现”：

1. 真实消费者、页面或可重复失败说明它为何阻塞目标流程；
2. 顶层 DLL 所有者、公开 C ABI、所有权、固定预算和 unsupported/error 分类已经写入头文件；
3. 离线 fixture 覆盖成功、参数错误、容量不足、stale/cancel、失败不变性和释放顺序；
4. 相关 C89 检查、正式 ARMV4I 构建、仓库审计和相称设备门通过；
5. 需要视觉、触摸、SIP/IME、picker、旋转或 DPI 时，人工结果已完成或明确进入允许累计的
   backlog；
6. `HANDOFF.md`、`KNOWN_LIMITATIONS.md`、`ROADMAP.md` 和稳定组件文档各自只更新自身职责。

矩阵不承诺完整现代浏览器标准。它的作用是让应用知道“现在能可靠使用什么、什么会安全失败、
下一步需要什么证据”，而不是用 API 数量替代产品完成度。
