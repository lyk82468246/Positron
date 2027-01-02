# Positron 架构与公共边界

Positron 主线面向 Windows Mobile 6 / Windows CE 5.2 ARMV4I，同时通过 `/subsystem:windowsce,5.00` 与可选系统 DLL 动态解析使同一套二进制向下兼容 Windows Mobile 5.0 与 Windows CE 5.0，提供可组合的 TLS、JSON、数据库、HTTP、图像、媒体、脚本、文档模型、渲染、浏览器会话和资源应用元数据 DLL。公共接口统一使用稳定的 C ABI、UTF-8、opaque handle 和明确的内存所有权；宿主不能通过复制产品语义来绕过这些边界。十一个顶层 DLL 的主干能力状态和提升条件集中在 [`CAPABILITIES.md`](CAPABILITIES.md)，本文件只规定稳定的职责和数据流。

## 设计目标

- 在 VS2008、C89 和 WM6 资源预算下保持可预测的大小、错误码和生命周期。
- 让公共 DLL 拥有可复用的 URL、资源、DOM、事件、表单、图像、脚本和生命周期语义。
- 让 `test_host.exe` 以及未来应用只负责平台接线、调度、fixture、应用策略和断言。
- 对不支持、超限、失效句柄和回调缺失的情况 fail closed，不以静默扩大预算或私有状态补齐标准行为。
- 允许先公开有界的主干接口、再分阶段补实现，但未实现入口必须返回稳定的 unsupported 类错误，
  且不得修改状态、创建伪 handle、调用 callback 或留下部分输出。

## 总体分层

```text
应用宿主 / positron.exe、test_host.exe
    ├─ WM 窗口、消息、DPI/旋转、native 控件、SIP/IME、picker
    ├─ 网络 worker、RAPI/设备部署、应用策略和测试断言
    └─ callback 接线与 Core/Browser 生命周期调度
公共 DLL
    ├─ positron_tls.dll       TLS 会话与证书/握手状态
    ├─ positron_json.dll      有界 JSON 解析与生成
    ├─ positron_db.dll        SQLite 本地数据库、迁移与行级同步状态
    ├─ positron_archive.dll   独立 ZIP 准入、校验、分块读取与新归档创建
    ├─ positron_runtime.dll   资源应用元数据、app 引用与开发目录实例合同
    ├─ positron_http.dll      HTTP 消息、header、body 与 transport 边界
    ├─ positron_image.dll     有界图像解码/元数据接口
    ├─ positron_media.dll     WM6 原生媒体探测与有界软解/播放接口
    ├─ positron_script.dll    独立 Duktape 嵌入服务
    ├─ positron_core.dll      文档、CSS、布局、命中、资源与 Core mutation
    └─ positron_browser.dll   页面 session、有限 Web 对象、事件和队列
可选多 ISA 加速插件（运行时 SEH 探针按需挂载、零泄漏回退纯 ARMV4I 基线）
    └─ positron_accel_{armv5te,armv6,armv6_vfp,armv7}.dll / positron_accel_x86.dll
内部静态库
    └─ NetSurf/libcss/libdom/hubbub、Expat、libsvgtiny、libjpeg、libwebp 等移植依赖
```

宿主可以组合 DLL，但不能直接把内部静态库当作公共 ABI。Core 不访问窗口，Browser 不访问 HWND 或网络；宿主通过头文件中的 callback table 把两者与平台连接起来。

`positron.exe` 是独立应用消费者，将Core/Browser页面、HTTP网络、JSON数据及Runtime/Archive
资源应用与安装能力接入同一WM窗口体系。浏览器主库由单一owner worker动态绑定DB公开API；
实际链接与部署依赖以[应用工程](../positron_app/positron_app.vcproj)为准，不直接消费内部第三方库。
EXE拥有窗口、native地址栏、动态 `aygshell.dll` / CE5 CommandBar 命令栏、菜单、输入、内置无 `commdlg` 文件选择器及应用策略。
`test_host.exe`仅承担回归fixture、平台接线和断言，不是应用UI或公共浏览器语义的所有者。

## 纯资源应用运行时方向

第三方应用的目标交付物是manifest、HTML/JS/CSS及资源，由同一`positron.exe`加载，
不要求应用作者提供原生二进制。资源页使用`app://`，复用浏览器原窗口、标签、软键和
native控件；协议地址本身不赋予权限。`positron_runtime.dll`验证 manifest、规范 ID
和包内路径，并词法解析同 ID 的 app 引用，分离导航 URL、包内 key 与 query/fragment。
开发目录实例通过可信平台 provider 保有规范根、根 manifest、独占 lease 和有界只读资源；
Runtime 拥有准入/身份组合/预算/释放顺序，宿主必须提供真实目录规范化、物理包含性与原生锁/读取。
开发存储由 Runtime 生成独立映射，经 DB 私有完整身份核对后运行 manifest 迁移与受限 typed SQL JSON；
短存储 bucket 不能替代完整身份，错误映射/非空未认领库不得被采用。JSON DLL 拥有通用标量编码，
结果容量在 DB 提交前验证。这不是通用 WM 适配器或 Browser 授权；异步页面服务与
资源组合仍须独立合同，EXE只负责平台窗口、worker与I/O接线，其他公共 DLL 的所有权不变。
JSON 严格语法/预算由 JSON DLL 承担，Runtime 不复制 parser；有效 manifest 句柄不代表
可信发布者、运行实例或服务权限。完整分工、ID、归档前置门及阶段见
[运行时计划](RUNTIME_PLAN.md)；首版不建立恶意代码沙箱或开放任意文件/网络/原生执行。

已批准的安装阶段由 EXE 主库保存原生安装记录和批准能力，Runtime 核验已安装身份、
版本/内容与能力匹配。有效 PXI 安装在安装/更新时确认风险，正常启动不重复提示；
未安装开发目录每次新启动仍确认，不因同 ID 或 `app://` 继承安装授权。风险依据 manifest
声明能力，不扫描 JS 猜权限；具体规则见运行时计划。现有开发目录合同不等同于已安装接口。

Runtime 的[只读安装核验](../positron_runtime/INSTALLED.md)拥有完整清单、SHA-256 framing、
显式批准快照及已提交记录的 generation/资源比较。可信原生 provider 保有规范物理来源、
完整不可变资源视图、SHA-256 backend 和独占安装租约；视图可为可信完整原生只读快照，
所有清单/迁移/读取均来自它，重开重新捕获，不宣称系统阻止任意物理新增；无算法或不能证明包含性时拒绝。完成核验才允许
installed-kind 的有界读取，快照本身不授予服务。Runtime另以独立子job协调不可启动PREPARING意图的原生CAS/读回与取消，保有父资源，未知结果不重放。安装数据子job再绑定独立installed stamp/key，准入全部pending来源后按文件提交迁移，失败不重放前缀并独立记录登记错误。仅revision 1。READY原生存储保有installed父项/位置租约，刷新登记后经DB既有准入复用受限SQL/JSON，无创建/认领/迁移；安装队列复用有界复制与显式Browser授权，实例退休撤销全部队列而页面取消保持局部；最终登记由独立提交子job保有数据/资源/协调租约，精确CAS后读回，未知不重放且READY赢取消。EXE主库通过结构化登记provider消费首次安装合同，原生确认与worker调度不接管Runtime语义；PXI输出/发布与更新仍独立，不改变开发目录警告。

## 公共 DLL

### `positron_tls.dll`

提供 TLS context、证书链、握手、读写和错误分类。调用方拥有输入 buffer 和连接策略，库只在文档规定的 handle 生命周期内借用它们；证书校验、时间、hostname 和 transport 失败必须由调用方记录明确分类。`PTls_ConnectEx`/`PTls_ConnectVerifiedEx` 只为上层适配器提供有界的 DNS、TCP connect 和 TLS handshake 开始通知，不改变旧 connect ABI，也不创建进程级 observer。Mbed TLS 版本固定在仓库 pin，升级需单独审查内存、算法和 WM6 兼容性。

### `positron_json.dll`

提供有界 JSON token/value 解析和生成。输入长度、嵌套深度、字符串和数字预算在入口处检查；库不负责网络、文件、线程或业务 schema。输出 buffer 的所有权和 size-probe 规则以 `positron_json.h` 为准。

### `positron_archive.dll`

提供与 Runtime 无关的 ZIP 容器准入、枚举、STORE/DEFLATE 读取及顺序 writer，miniz 静态编入，
不暴露第三方类型。Archive 拥有格式、CRC、路径冲突及内存/输入/输出预算；宿主提供不可变
读取与顺序 sink，拥有物理包含性、临时文件和提交/清理。Read 在 DONE 前、writer 在 Finish
成功前均只有暂定输出；失败不回滚宿主文件。writer 的块间取消不等于可抢占的条目求值，
宿主 worker 独占句柄，DLL 不泵消息或自建线程。PXI manifest/批准/安装仍属于 Runtime/EXE，
HTTP Content-Encoding 属于 HTTP；归档能力不自动增加 gzip 或安装能力。调用见
[Archive README](../positron_archive/README.md)。

### `positron_db.dll`

提供固定版本 SQLite 的本地数据库边界。`PDB_OPEN_LOCAL_FULL_SQL` 用于不参与同步的本地
数据库；`PDB_OPEN_SYNC` 只允许通过版本化 migration 改变 schema，并由注册表、触发器、
row state、outbox、tombstone 和 conflict 表拥有离线双向同步状态。同步 v1 只支持单列
INTEGER 或 UTF-8 TEXT 主键，行值使用显式 NULL/整数/实数/文本/BLOB 类型标签，绝不向服务器
发送 SQL。

DB的`PDb_VerifyExistingLocalUtf8`以私有只读快照核验既有文件的真实元数据、完整身份与精确schema，不创建/认领或返回句柄；它不替代持续保有的原生租约或可写既有句柄准入。DB DLL 不保存 URL、Bearer Token，也不创建网络线程。宿主的 DB worker 在拥有 DB handle
的线程中调用 `PDb_SyncBuildRequest()`，复用 `positron_http.dll` 发送 HTTPS + Bearer
请求，再把成功响应交给 `PDb_SyncApplyResponse()`；非 2xx、超限、schema 不匹配或解析失败
不得推进 outbox、cursor 或本地行。DB handle 不跨线程共享，DLL 内部不创建线程；数据库
文件不启用 WAL、扩展加载或 SQLCipher，默认存储和同步 body 使用固定预算。

### `positron_http.dll`

提供 request/response、header、body、状态码和 transport 结果的窄接口，包含完整正文 Keep-Alive 连接池、有界 RFC 1952 `gzip` 解压（miniz，4 MiB 上限）、显式内存 Cookie jar 以及有界单区间 `Range`/`206 Partial Content` 流式读取。HTTP 是消费者可观察的统一 transport owner：`PHttp_*Ex2` 按请求提供同步、有界、UTF-8 的阶段 observer，并把 TLS 的实际 DNS/TCP/handshake 通知转发给调用方；WinInet 无法区分的 DNS、代理和 socket 边界必须以合并阶段标明，不能伪造细分事件。重试时机、worker、缓存策略和页面提交仍由上层 Browser/宿主拥有；HTTP 层不执行页面脚本、布局或导航提交。旧 `PHttp_*`/`PHttp_*Ex` 与 `PHttpResponse` 布局保持不变。

### `positron_image.dll`

提供有界图像解码和元数据读取（含 WM Imaging、libjpeg-turbo、libwebp 1.4.0 纯 C 解码子集及 libsvgtiny/NanoSVG）。SVG 路径在不改变公共 ABI 的前提下支持简单 class paint、根
viewBox 固有尺寸以及 `rgba()` stroke 的 opacity 与 butt/round/square linecap，并由 Image
自己的 raster adapter 完成 alpha 合成。Core 负责来源选择、资源状态、cache key 和 layout
投影；图像 DLL 不决定 URL、CORS、页面事件或 native 绘制窗口，也不把 CSS data URI 或完整
CSS cascade 复制进 Image。

### `positron_media.dll`

提供 decoder/playback-only 的媒体边界。宿主通过 source callback 提供字节，通过 `pm_pump()` 提供
时钟和预算；媒体 DLL 自己拥有 session、探测结果、软解缓冲、流式按需 AVIO、4 槽 WaveOut S16LE 接收器、硬件主时钟、RGB565 转换与音画同步分级丢帧，但不拥有 URL、HTTP、
直播协议或长期工作线程。`AUTO` 对 WAV PCM 先尝试设备 WaveOut，其他 native graph 能力只作为
运行时探测，不等于固定 codec 保证；软解必须来自仓库固定的 ARMV4I 构建组件（运行时可挂载经 SEH 验证的 P4 加速内核）。公开输出为
borrowed I420 视频帧（含 `pm_convert_video_rgb565`）和 S16LE 交错 PCM，关闭后不再回调；视频软解上限为 VGA，AV1/HEVC/VP9、
编码、DRM 和字幕不属于公共边界。`positron.exe` 通过 `LoadLibraryW` 按需懒加载本 DLL（常态零 Slot-0 占用），DirectShow callback source filter 与 native 视频 renderer
生命周期尚未进入公共承诺。

### `positron_script.dll`

是独立的 Duktape 嵌入服务，负责 context、注册 native function、值转换、进程内可信字节码缓存与内置静态源码只读持久化缓存（`PScript_LoadStaticCache`/`SaveStaticCache`）、任务执行和错误边界。它不拥有 DOM、URL、窗口或设备消息循环。`positron_browser.dll` 可以复用同一引擎，但浏览器对象、事件、导航和宿主 pump 仍属于 Browser session。

### `positron_core.dll`

Core 是文档和渲染的产品边界，内部使用移植后的 NetSurf 组件。它负责：

- UTF-8 HTML 解析、CSS cascade、媒体条件、computed style、资源发现和有界 cache；
- `<img>`、`srcset`、`picture/source` 的有限候选选择，以及 image-map 几何、布局、命中和 GDI paint；
- CSS `data:image/svg+xml` background resource 的有界 percent/Base64 解码和 document-cache 接线；
  Core 复用 Image DLL 与既有 background-position/size/repeat 绘制，宿主不接收 `data:` 网络请求；
- page extent、元素几何、overflow retained scroll、form owner、validation、successful controls、submission/reset 和 modal paint；
- successful-control snapshot 的有界 multipart/form-data wire encoding；Core 为默认 form submission 与独立 `FormData` snapshot 生成 boundary、字段/文件顺序、quoted metadata、binary file bytes 和完整 Content-Type，宿主只提供同步文件读取/释放 callback；
- 以 ID 或受控 child index 执行有界 DOM mutation，并在成功变化后使 retained layout 失效；
- 有界 HTML5 `<audio>`/`<video>` 元素枚举/几何与 Browser `HTMLMediaElement` 脚本桥（单文档最多 8 项，宿主 `app_page_media` 限制全进程 1 路活跃视频 + 2 路音频）。

`positron.exe` 现支持 Runtime API v1–v4：`browser` 标签模式、`standalone` 独立窗口模式（含自定义图标、`<exe_dir>\icons\<id>.dll` 纯资源图标 DLL 与声明式 `ui.softkeys`）、`network.http`、`clipboard.write` 与 `media.playback`（v4）。

图片资源的同步消费者继续使用 `PCore_FetchImageResources()`；异步消费者使用 additive 的
`PCore_FetchImageResourcesEx()`，以 READY/PENDING/TERMINAL_FAIL 区分已取得、已排队和终态
失败。Core 只把 READY bytes 写入有界 image cache；PENDING 不产生终态失败项，宿主 worker
完成后必须重新扫描并触发后续 layout/paint。相对 URL、网络/文件 I/O、取消和重试时机仍由
宿主或 Browser 事务拥有，旧入口 ABI 不变。

CSS data URI 是 Core 的本地资源例外：它只接受 `data:image/svg+xml` 的 percent-encoded 或
Base64 形式，并在 256 KiB URL、64 KiB 解码结果、128 元素/64 path 的独立预算内完成解码。
损坏、超限和不支持的 MIME 在写入 cache 前 fail closed；普通网络 SVG、PNG、JPEG 和 GIF 不
改变原有宿主 callback 路径。

HTML parser mutation 只接受头文件声明的节点类型、深度、节点数、direct-child 和 UTF-8 预算。Core 不派发 DOM 事件、不创建 native 控件、不执行页面 script、不暴露 fragment handle，也不提供完整 live collection。

#### DOM 与 CharacterData 边界

`PCore_NodeNormalizeById` 只整理一个 Element 的 direct children：删除空 Text/CDATA，并把连续 Text/CDATA 合并到首个非空节点；Element、Comment、processing-instruction 和其他节点都是边界。`PCore_NodeSplitTextChildById`、`PCore_NodeReplaceWholeTextChildById` 以及 CharacterData 的 insert/replace/remove/create 入口共享 UTF-8、索引、返回码和 retained-layout 规则。调用方必须在成功 mutation 后重新 style/layout/paint。

`PCore_NodeSetTextContentById`、title、innerHTML、outerHTML、insertAdjacentHTML 和有限的 child-list replacement 都是原子、有界的 Core 操作。失败不留下部分树；成功保留头文件承诺的节点身份，Browser 再负责 wrapper/snapshot reconciliation。

Multipart submission 的 wire contract 也由 Core 拥有。调用方先以
`PCore_MultipartSubmissionById()` 或其他公开 snapshot API 取得 opaque submission，再用
`PCore_MultipartSubmissionEncode()` 做 size probe 和第二次完整复制。Core 只同步调用
`PCoreMultipartFileReadFn`/`PCoreMultipartFileFreeFn` 读取文件 bytes，不保存 callback、路径或
buffer；body 总量受 `PCORE_MULTIPART_BODY_MAX_BYTES` 限制，容量不足、缺少 file callback、
读取失败或超限都不产生部分输出。网络发送、文件权限和临时 buffer 的生命周期仍由宿主负责。
`PCore_FormDataById[Ex]()` 创建的成功控件 snapshot 也可以通过
`PCore_FormDataEncode()` 走同一 wire contract；它不受源 form 的 method/enctype/action 或
默认提交事件约束，适合应用自行构造 multipart HTTP 请求。FormData entry 查询仍只返回
文件名/type 元数据，实际路径只作为同步 file callback 的借用参数。

这条 Core encoder 不接收 Browser JavaScript `FormData` 对象。Browser 的 `FormData(form[, submitter])`
只通过 callback 暴露有界的 successful-control metadata，脚本自行 `append()`/`set()` 产生的
pairs 仍留在 Browser session 内；当前没有把这些 pairs 或 Browser `File`/`Blob` bytes 转换成
Core-owned snapshot 的公共入口。因而“文件选择→脚本 FormData→multipart body”仍是待取证的
扩展方向，而不是当前已实现的组合能力。

### `positron_browser.dll`

Browser 把 Core 与有限的页面脚本组合成一个显式驱动的 session。它负责：

- history、navigation candidate/resource observation、页面生命周期、viewport、visualViewport、scroll restoration 和任务检查点；
- 有界 DOM/Element/CharacterData wrapper、属性 facade、selector、form/option metadata、image metadata、Event 和 validation 对象；
- `FormData(form[, submitter])` 的 detached successful-control snapshot、同步 `formdata` 事件和脚本对象；脚本 `append()` 及新键 `set()` 与构造器共享 64 项预算，超限抛出 `QuotaExceededError` 且不部分修改；脚本 `URLSearchParams` 的 `append()`、新键 `set()` 与 pair-sequence 构造共享头文件定义的 `PBROWSER_SCRIPT_URL_SEARCH_PARAMS_MAX_PAIRS`（当前 64）项预算，超限同样不部分修改；
- Browser `File`/`Blob` 目前是有界的 session 内存对象，只保留受限文本、名称、类型和大小；它们不读本地文件，也没有把脚本 `FormData` pairs 交给 Core multipart encoder 的公共入口。实际 picker、权限、同步 file read/free 和 HTTP 发送仍属于宿主/Core 已声明的边界；完整组合流程只有在真实消费者证据出现后才立项；
- 有界 `Headers`/`Request`/`Response` metadata facade；Header 名称按 ASCII 不敏感规则归一化，`Headers` 的对象初始化与 JSON snapshot 对 object-property 名称使用安全 own-property 处理，避免合法 header 名改变快照原型或覆盖方法；
- `sessionStorage`/`localStorage` 的独立 Storage facade；条目、键和值受头文件固定预算约束，新增/超长写入在 mutation 前抛出 `QuotaExceededError`，替换和删除后的容量回收保持可用；内部 map 对 object-property 名称使用安全 own-property 处理，不把 `hasOwnProperty`、`__proto__` 等合法键解释为原型或内部方法；宿主不提供持久磁盘或跨 session 存储。
- Browser 内部以 DOM id、dataset 名称和 BroadcastChannel 名称索引的 bounded registry 使用原型安全 map；`document.getElementById()`、wrapper/事件 listener、`DOMStringMap.toJSON()` 与特殊 channel name 不会因 `__proto__`、`constructor` 或 `toString` 发生 prototype collision。该保证属于 Browser session，不增加 Core ABI，也不承诺完整 named-property 语义。
- 有界图像 `decode()` Promise 与 host 驱动的 `load`/`error` 终态；source 或支持的
  `Element.id` setter 改变会回收旧 pending/终态 key，宿主仍负责 Core relation、资源 I/O、
  解码和通知时机。generation-aware Ex 通知可隔离 source A→B→A 的旧 promise/终态；
  缺失、过旧或不匹配 generation，以及无法解析到带 id `<img>` 的 source 关系，均
  fail closed；
- `document.activeElement`、focus/blur、`scrollIntoView`、native callback 请求及页面脚本的同步/异步队列。

Browser 不创建窗口、不直接读写网络、不替宿主 clamp 物理坐标，也不决定系统 picker、SIP/IME 或 native 控件默认动作。宿主必须显式调用 resize、scroll、focus、lifecycle 和 task checkpoint 通知；参考宿主把顶层 `WM_SHOWWINDOW` 映射到 visibility lifecycle，其他宿主仍需自行接线；没有 pump，页面异步队列不会自行推进。

受控应用服务由宿主在可信 session 初始化完成后显式注册；Browser 拥有 allowlist、固定
pending/result 队列、不可复用请求 token、owner-thread 交付和撤销，Script 只提供有界
native JSON 容量原语。授权不得由 URL/scheme/重定向推断，默认关闭，不是安全沙箱。
业务 schema、权限、DB/下载与 worker 属于应用；worker 只处理复制数据，结果回到 session
owner 线程、核对 tab/generation 后才完成并 pump。离页/销毁前先撤销；迟到消息不得触碰已
释放 handle。具体容量、错误和调用顺序见 [Browser README](../positron_browser/README.md#受控异步应用服务)。

#### DOM wrapper 与 Fragment

普通 live wrapper 以 Core id/关系为真值；detached wrapper 保存有界快照，连接、移除和失败 mutation 必须同步 owner、childNodes/children snapshot 与 identity。`document.createElement()` 的 Browser-owned Element graph 允许固定预算内的 nested Element/CharacterData staging：深度最多 4 层、总 Element 最多 64、每个 Element 最多 64 个 child，每个 Element 需要唯一非空 id；递归 attach、clone、textContent、remove/reinsert 和 alias identity 都由 Browser 维护，失败在 Core 触碰前回滚。`DocumentFragment` 仍是独立的 bounded staging：最多四个 direct 根，Element 根只接受既有 direct Text 形状；nested Fragment、任意混合节点图、重复 id、跨 owner 或超限输入 fail closed。

`Node.normalize()` 在 live Element 中通过 Ex5 callback 调用 Core，再同步 Browser-created Text/CDATA wrapper；在 detached Fragment 中直接整理 staging。两条路径都删除空 Text/CDATA、合并相邻 Text/CDATA、保留首个非空节点，并以 Comment 作为边界。Fragment 的 `textContent` 排除 Comment，消费时复用既有 Core creation callback，不新增 Core fragment ABI。

`Element.getElementsByTagName()` 是 Browser 当前唯一的 bounded live collection：每次方法调用
返回一个新的 `HTMLCollection`，已连接 owner 的同一对象在读取时按需重扫，最多访问 256 个
节点并返回 64 项；索引、`item()`、`namedItem()`、`forEach()` 和 iterator 共用该结果，
Browser-created wrapper 也保持 identity。刷新超过预算时保留上一次成功结果，detached owner
返回空集合；其他 collection 仍按各自合同提供 bounded snapshot，因此这不是完整 live DOM。

#### 导航、资源与脚本

Browser 持有 candidate generation、取消/退休状态、资源终态、required/optional gate、重试预算和脱敏失败摘要。宿主拥有 worker、response、网络策略和页面提交时机；提交前通过 Browser snapshot 检查 candidate 与 resource gate，清理前复制 cleanup snapshot，再释放 handle。旧页保留、过时消息隔离和 pending 终态不能由宿主另造一套分类。

Script session 的 native function 数量、listener、collection、Fragment、selector、字符串、FormData/URLSearchParams pairs、Storage entries 和任务队列都受固定预算约束。超限、参数错误、回调缺失、stale handle 和不支持的 Web API 均按头文件约定返回安全失败或 no-op，不伪造完整浏览器行为。

## 内部静态库

`positron_netsurf`、`positron_hubbub`、`positron_libcss`、`positron_libdom`、`positron_expat`、`positron_libsvgtiny`、`positron_libjpeg` 以及其他移植工程只产生公共 DLL 所需的目标文件。它们隔离上游 include/object 命名冲突；外部应用直接链接它们会绕过 Positron 的 ABI、所有权和兼容性保证。

## 宿主职责

宿主拥有所有与具体应用或 Windows Mobile UI 绑定的行为：

- 顶层窗口、消息循环、DPI/旋转、page viewport clamp、native child reposition 和 GDI invalidation；
- EDIT、COMBOBOX、button、file picker、SIP/IME、contenteditable 的 WM 代理以及受限剪贴板；
- DNS/TCP/TLS/HTTP worker、响应和取消时机、资源调度、页面 swap、外部协议、下载与文件权限；
- DB worker、DB handle 的线程归属、同步请求重试/退避和 HTTP Bearer Token 的内存生命周期；
  宿主不能把 token 写入数据库，也不能让 DB DLL 直接创建网络线程；
- multipart file callback 的实际文件读取、网络 request 创建/发送和失败重试策略；
- Core/Browser callback 注册、style/layout/paint 调度、平台焦点和 native 控件默认动作；
- 测试 fixture、断言、日志和设备部署。宿主不得编译公共 DLL 的实现源文件，不得把可复用 URL/DOM/Event/表单/资源语义放进 `test_host`。

页面提交遵循固定顺序：worker 完成后按 generation 收敛资源终态，读取 Browser candidate/resource snapshot，成功后由宿主执行 Core style/layout、创建 native child 并提交窗口；失败或过时候选保留旧页。清理顺序是 join worker、终止 pending 资源、复制 Browser cleanup snapshot、停止回调、最后释放 handle。

## ABI、所有权与重入

- 字符串在公共边界使用 UTF-8；size-probe 必须先返回所需字节数，容量不足不得部分改写输出。
- handle 是 opaque，创建者负责销毁，借用 buffer 只在同步调用期间有效；回调不得保存指针、跨线程调用或重入同一个 script session。
- `positron_db.dll` 的 DB/statement handle 由调用者按同一线程使用并释放；列指针只在当前
  statement 行有效，size-probe 输出在容量不足时不部分写出。DB DLL 只通过公共 typed bind/
  column 和 row-level sync API 暴露 SQLite，不暴露 `sqlite3*`。
- 错误码区分成功、参数/容量、目标不可用和 DOM/分配失败；缺失 callback 与 stale handle 不能被解释为成功。
- multipart 编码 callback 只在同步调用内有效；Core 不执行文件 I/O，宿主必须提供成对的
  read/free 实现，并在收到完整 body 后自行释放/发送。
- 新能力优先追加 callback table/Ex 版本，保留旧 ABI 的字段和语义；测试宿主只消费已公开头文件。
- 主干能力可以按矩阵分阶段实现，但“已声明”不等于“已支持”；如果公开暂未实现的入口，
  必须定义 owner、固定预算、unsupported 类错误和失败不变性，并先补离线 fail-closed 测试。

## 线程与移植约束

Core、Browser 和 Script session 的 DOM/脚本状态由宿主在受控线程驱动；DB handle 也由宿主在
单一 owner 线程顺序使用，worker 只能通过消息传递结果，不能直接碰 DOM、窗口、脚本 runtime
或另一个线程的 DB handle。实现必须保持 C89、VS2008、WM6 ARMV4I 兼容，避免隐式 64 位假设、
无界分配、C99 初始化和不可解释的编译器扩展。正式构建只能使用 `scripts\build.bat` 或
`scripts\stage.bat`。

## 明确非目标

Positron 不承诺现代浏览器完整标准、任意网站兼容性、完整 CSS/Selectors、通用 DocumentFragment/Node tree mutation、MutationObserver、Range/Selection、完整 live collection、bfcache、复杂滚动树、pinch zoom、transforms、CORS/绝对 URL 策略或 OEM 视觉。真实触摸、SIP/IME、picker、旋转、DPI、字体和失败网络仍须按测试文档进行人工验收。

数据库同步也不承诺远程任意 SQL、MySQL/PostgreSQL/ODBC 客户端、复合主键、字段级自动
merge、多主服务器、WAL、SQLCipher、超过约 16 MiB 的数据库或 DB DLL 内部网络线程；
服务器 REST fixture、真实 HTTPS Bearer Token、断电恢复和设备离线/重连门仍是宿主集成验收范围。
同步数据库的 `__pdb_meta`、`__pdb_sync_tables`、`__pdb_row_state`、`__pdb_dirty`、
`__pdb_outbox` 与 `__pdb_conflict` 由 DB DLL 私有维护，应用 migration 不得改写这些表。
