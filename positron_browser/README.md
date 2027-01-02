# `positron_browser.dll`

`positron_browser.dll` 是 Positron 的页面 session 层。它把 `positron_core.dll` 的文档/布局关系和 `positron_script.dll` 的 Duktape runtime 组合成一个由宿主显式驱动的、有界浏览器对象模型。它不是窗口库、网络库或完整浏览器。


## 网络 Cookie 接线

应用可在 bootstrap 前注册 `PBrowser_ScriptSessionRegisterCookieCallbacks`，
将 `document.cookie` 接入同一 HTTP profile jar。原生 callback 固定使用当前页面的
可信 URL 和 `script=1`，由 HTTP 排除 HttpOnly 并执行属性规则。
所有权与注销行为见 [Cookie 合同](../docs/HTTP_COOKIES.md)。

## 产物与依赖

正式工程输出 `positron_browser.dll` 与对应 import library。调用方只包含 `positron_browser.h`、`positron_core.h` 和需要的 `positron_script.h`，通过公开 callback table 接入 Core 和宿主；不要直接链接 NetSurf/libdom 静态库或引用 Browser 的内部结构。

Browser 依赖 Core 的 document handle、ID/关系 callback 和布局快照，依赖 Script 的 context/value 生命周期。宿主仍拥有 HWND、消息循环、网络 worker、native 控件、SIP/IME、文件 picker 和实际物理滚动。

## 最小调用流程

1. 宿主创建 Core document 并完成 parse/style/layout。
2. 宿主创建 Browser script/history session，注册 Core read/write、resource、focus、scroll、viewport 和 lifecycle callbacks。
3. 宿主在页面提交、`WM_SIZE`、滚动、焦点和可见性变化时显式通知 Browser。
4. 宿主按消息循环调用任务 checkpoint，读取 Browser 的 callback 请求并执行平台默认动作。
5. 关闭页面时先停止回调和 worker，再 teardown session，最后释放 Core/Script handle。

回调必须同步、有界、不可重入同一 session；借用 buffer 只在调用期间有效。缺失 callback、stale handle、超限参数和不支持的对象返回安全失败或 no-op。

## 页面 session 能力

- history entry、fragment、push/replace state、viewport scroll snapshot 与 `scrollRestoration`；
- navigation candidate/resource observation：generation、取消/退休、终态、required/optional gate、transport retry 预算和脱敏 failure/fallback 摘要；
- `document.readyState`、DOMContentLoaded/load/pageshow、visibility、beforeunload、focus/blur 和显式 teardown；
- `window`、`screen`、`visualViewport`、有限 `matchMedia`、timer/animation-frame/message/idle/microtask queue；
- Browser→宿主的 page scroll、element scroll、resize、focus 和 native-control 请求。

Browser 只报告 CSS/page 坐标和语义结果。宿主负责 clamp、物理坐标换算、style/layout/paint、窗口和实际消息调度；Browser 不直接访问 HWND、网络或设备。

## DOM、表单与资源 facade

Browser wrapper 以 Core ID/关系为真值。live Element、Text、Comment、CDATA 和属性 wrapper 在 mutation 后必须同步 owner、childNodes/children snapshot 与 identity；detached wrapper 只保存 bounded snapshot，不能伪造 connected 关系。

支持的 DOM facade 包括：

- `textContent`、非编辑元素的 `innerText`、`innerHTML`/`outerHTML`、`document.write` 和 title；
- selector 的 `matches`、`closest`、`querySelector(All)` 有界子集；
- form owner、validation、`form.elements`/`FormData` snapshot、同步 `formdata` 事件、option/select metadata 和有限 `HTMLImageElement` metadata；脚本 `FormData` 的 `append()`、新键 `set()` 与数组构造共享 64 项上限，超限抛出 `QuotaExceededError` 并保留旧 pairs；脚本 `URLSearchParams` 的 `append()`、新键 `set()` 与 pair-sequence 构造共享 `PBROWSER_SCRIPT_URL_SEARCH_PARAMS_MAX_PAIRS`（当前为 64）项上限，同样 fail closed，已有键替换和删除后的追加仍可用；
- `File`/`Blob` 是 session 内的有界内存对象，只接受受限文本/字节序列并暴露名称、类型和大小；Browser 不替宿主读 picker 路径，也不把脚本 `FormData` pairs 转成 Core multipart handle。要发送由 Core DOM successful-control snapshot 产生的 multipart body，应用仍直接调用 `PCore_FormDataEncode()` 并提供同步 file read/free callback；脚本对象到 wire body 的完整桥接尚未实现；
- `Headers`、`Request` 和 `Response` 的有界 metadata/body facade；Header 名称按 ASCII 不敏感规则 canonicalize，最多 128 个 pair，`toJSON()` 与对象初始化对 `hasOwnProperty`、`__proto__`、`constructor`、`toString` 等合法 header 名保持安全，不污染快照原型。
- `sessionStorage` 与 `localStorage` 是 session-owned、彼此独立的 Storage facade；每个对象最多 `PBROWSER_SCRIPT_STORAGE_MAX_ENTRIES`（当前 64）项，键和值分别限制为 256/4096 个 UTF-16 code units。新增条目、named-property 写入或超长键值会在 mutation 前抛出 `QuotaExceededError`；替换既有键和删除后重新占用容量仍可用。`setItem()`、`getItem()` 和 `toJSON()` 对 `hasOwnProperty`、`__proto__`、`constructor`、`toString` 等 object-property 名称保持独立，不破坏 Storage 方法或对象原型。
- DOM id、Browser-created wrapper、事件监听器、dataset JSON 和 BroadcastChannel registry 使用原型安全的内部 map；`__proto__`、`constructor`、`toString` 等作者可控字符串不会返回错误 wrapper、覆盖事件注册表或改变快照原型。`DOMStringMap.set()` 会把有界名称纳入 `keys()`/`toJSON()`，JSON 快照按 own property 定义；这不扩展为完整 named-property 或无限 DOM registry。
- `HTMLImageElement.decode()` 以及 host 驱动的 `load`/`error` 终态桥：宿主必须先让 Core 的
  current source、complete 和 natural size 就绪，再调用通知入口；source 改变或支持的
  `Element.id` setter 改名会回收旧 pending/终态 key，每个 session 的终态映射最多 64 项，
  Browser 不自动抓取、选择、解码或绘制图像。使用
  `PBrowser_ScriptSessionNotifyImageSourceChangeEx` 和
  `PBrowser_ScriptSessionNotifyImageEventEx` 时，宿主为每次 replacement 提供递增的非零
  generation；source A→B→A 的旧 promise/终态以及缺失、过旧或不匹配事件会 fail closed。
  source Ex 只对能解析到带 id `<img>` 的有界 `<picture>` 关系生效，否则宿主应改通知
  该 img；Core 仍拥有 source 选择，宿主仍拥有资源 I/O、解码、layout 和 paint；
- Text/CDATA 的 `data`、CharacterData mutator、`wholeText`、`splitText`、`replaceWholeText`、remove/reinsert 和 wrapper 关系。
- `document.createElement(tag)` 的 detached staging：每个 wrapper 可保存有界属性和最多 64 个直接 child，child 可以是 Text、Comment、CDATA 或另一个 Browser-created Element。nested graph 限制为最多 4 层、64 个 Element、每个 Element 64 个 child；每个 Element 都必须有唯一非空 id。`cloneNode(true)`、递归 `textContent`、attach、remove/reinsert 以及带唯一 id 的递归 Core 物化都会保留 wrapper/alias identity；循环、重复/缺失 id、超限或不支持的节点在 mutation 前拒绝。
- 已物化的 Browser-created Element wrapper 还支持 1–4 个 primitive 参数的 `before()`、`after()` 和 `replaceWith()`；同级文本插入复用现有 Core mutation callback，替换成功后 wrapper 回到 detached 状态。未物化目标保持 inert，Element、Fragment、CharacterData 或其他对象参数不在这条窄路径内。
- 已物化的 Browser-created Element wrapper 的 `innerHTML` setter 会在 Core parser 成功后原地刷新 `childNodes` snapshot 并使旧 child wrapper detached；`outerHTML` setter 通过 public wrapper alias 完成既有 Element replacement，成功后清理 alias 并允许同一 staged wrapper 重新设置 id、插入和使用。它不提供第二个 detached HTML parser，也不执行脚本、资源或 mutation event。
- 同一已物化 wrapper 的 `children` 会从 direct-child snapshot 生成有界 HTMLCollection，提供 `item()`、`namedItem()`、`childElementCount`、`firstElementChild` 和 `lastElementChild`；parser-backed child mutation 后这些读取与 `childNodes` 同步。detached staging 的 `children` 只反映直接 Element child，collection 不承诺完整 live 更新。
- 同一已物化 wrapper 的 `insertAdjacentText()` 与 `insertAdjacentHTML()` 覆盖 `beforebegin`、`afterbegin`、`beforeend` 和 `afterend` 四个位置，分别复用既有 Core Text-child callback 与 Ex9 parser 路径；成功后原地同步 `childNodes`、parser-created children 和 CharacterData wrapper identity。wrapper 脱离后仍保留 direct 普通 Text/CDATA 的最近一次数据快照；非法位置、对象/arity、重复 id、超限片段和 detached 调用 fail closed。
- 同一已物化 wrapper 的 `insertAdjacentElement()` 也覆盖四个位置，复用既有 Core element-child mutation；移动 regular 或另一个已物化 Browser-created Element 后，目标/来源的有界 snapshot 与 wrapper identity 会同步。未物化 source、非法位置、对象/arity、自引用和 detached target 在 mutation 前 fail closed；不扩展为任意 detached Node graph 或完整 live collection。
- 同一已物化 wrapper 的 `appendChild()`、`insertBefore()` 和 `removeChild()` 现在也能处理直接 Element child：既支持 regular source，也支持 detached/已物化 Browser-created source 的有界插入、移动和移除，并在成功后保留目标 `childNodes` 与可寻址 source snapshot、wrapper identity 和返回值。detached target、错误 parent/reference、无效对象和超限结构在 mutation 前 fail closed；nested graph 只沿上面的 4 层/64 Element 合同工作。
- 同一已物化 wrapper 的 `replaceChildren()` 对零至四个 primitive 值在 Core 替换后原地重建 Browser-owned Text wrapper，保留 `childNodes` collection identity，并使旧 child wrapper 脱离；对象、Element、CharacterData 或 Fragment 参数继续使用既有有界路径，超限和无效目标 fail closed。detached nested graph 仍受固定预算约束，不提供通用 live collection。

这些路径通过 Ex callback table 把父 ID、未过滤 child index、节点类型和 UTF-8 值转给 Core。宿主不遍历、合并或删除产品节点，也不复制第二份 form/selector/resource 语义。

## `DocumentFragment` 与 normalize

Browser-owned Fragment 是 bounded staging，不是 Core fragment handle。它最多保存公开合同允许的 direct 根和节点形状；嵌套、不支持类型、重复 id、跨 owner、超长文本或超过容量在消费前 fail closed。Element mutation 消费 Fragment 时复用 Core parser/creation callback，并保留 staged wrapper identity。

Detached Element 的 nested staging 与 Fragment 是两条不同边界：前者可在固定预算内保存并递归物化 Browser-created Element/CharacterData graph；Fragment 中的 Element 根仍沿既有 parser 路径，只接受 direct Text 形状，不能借此获得 nested Element、任意 Comment/CDATA 子树或第二套 detached parser。

Element relative mutation 只对已经以唯一 id 物化到 live Element parent 的 Browser-created wrapper 开放 primitive 文本参数。`before()`/`after()` 保留目标 wrapper，`replaceWith()` 成功后同步清除其 live alias；未物化或已脱离的目标不伪造 parent，直接返回 inert。该能力不扩展任意 detached Node graph、Fragment、CharacterData source 或完整节点列表语义。

`Node.normalize()` 有两条实现路径：live Element 通过 Ex5 `normalize_child_text` 调用 `PCore_NodeNormalizeById`，再同步 Browser-created Text/CDATA wrapper；detached Fragment 直接整理 staging。两条路径都删除空 Text/CDATA、合并相邻 Text/CDATA 到首个非空节点，并以 Element、Comment 和其他节点作为边界。Comment 不计入 Fragment `textContent`。成功 mutation 后宿主必须重新 style/layout/paint。

## 事件、输入与 native 桥

Browser 创建有限 Event、listener、属性 handler、validation 和 focus 对象，维护 target/currentTarget、冒泡/取消、可信标志及规定的顺序。它不自动接管 native default action；宿主决定按钮、SELECT、EDIT、file picker、SIP/IME、触摸和键盘行为，再用 typed callback 或通知入口回传实际结果。

`document.addEventListener("click", ...)` 走一个独立的、Core-backed delegated 事件路径，供页面级菜单等有限消费者使用。它只接受 `click`，最多保留 64 个 document listener；相同 callback、相同 capture 选项的重复注册被忽略，移除后的槽位可再次使用，`once` 在当前 dispatch 完成后变为惰性失效，避免在 libdom 遍历 listener 时释放当前节点。Core 的 document target 使用现有 `PCORE_DOCUMENT_ELEMENT_TOKEN`，不新增 ABI；事件仍由宿主 dispatch，Browser 只投影 target/currentTarget、capture/bubble、`once`、`passive`、AbortSignal 和 class/attribute mutation。完整 DOM EventTarget、任意 document 事件类型和未受预算约束的 Bootstrap 兼容性不在承诺范围内。

contenteditable 只支持单元素、纯文本、UTF-16 selection offset 和有界 WM EDIT 代理。`beforeinput` 取消不会修改 Core；允许的 native mutation 由宿主提交后再通知 Browser。完整 IME composition、Range/Selection、async clipboard 和富文本不在边界内。

## 导航与资源组合

宿主为每个请求创建 candidate handle，并用 generation 隔离过时 worker 消息。Browser 持有 resource URL 去重、attempt/终态、required/optional gate 和清理前快照；宿主拥有 DNS/TCP/TLS/HTTP、worker、重试时机、response、页面 swap 和旧页保留策略。提交前调用 commit snapshot，释放前调用 cleanup snapshot，不能在宿主另建分类表。

### 已取得的零字节资源

`PBrowser_NavigationResourceSetDataEx(transaction, index, data, length)` 是支持空正文的
追加入口；旧 `SetData` 仍要求非 NULL、正长度。Ex 接受 `NULL/0` 或非 NULL/0，正长度仍需
有效 buffer。它同步复制正文，成功后宿主可释放输入；内部最小存储不计作正文。READY/0
占一个原有资源槽、增加一次 fetched，但增加零 bytes，不是 pending、失败或解码成功。
原 64 项、2 MiB、重试和 required/optional gate 不变，失败/取消记录不能复活；READY 的
重复有效提交幂等，不覆盖第一次内容。过时/取消的 candidate 仍不能提交页面。

`CopyData` 对 READY/0 返回成功并写 `out_len=0`，不改动输出 buffer，也不追加 NUL；
NULL/0 可以探测长度。非空资源仍先探测并按真实长度分配；Core callback 如需空 buffer，
分配 `length ? length : 1`，保持实际长度零，不能将该存储字节算入 payload。
旧 CopyData 错误语义保留：pending/failed/cancelled 返回 STATE 并写长度零；容量不足返回
LIMIT 和所需长度、不复制正文；非法索引/参数不改输出。不要仅按长度判断资源状态。

目录应用须同时使用匹配的 Core 空 CSS/`PCore_FetchScriptResourcesEx2` 合同，见
[Core 资源说明](../positron_core/README.md#解析样式与资源)。旧宿主无需迁移；新消费者须部署
同一正式配置的 Browser/Core DLL 与 import library/header，不能只替换 EXE 或单个旧 DLL。

## 受控异步应用服务

可信内置/打包页面可以由宿主显式注册 `PBrowser_ScriptSessionRegisterServices()`。这不是根据
URL、scheme 或重定向授予的权限，也不是浏览器安全沙箱：宿主必须先确认页面身份，并提供
方法 allowlist、非零 tab ID/page generation、submit/cancel callbacks。新 session 默认没有
`PositronServices`；外部网络页面不应注册。应用表结构、SQL、权限、文件路径、worker、保存
和下载策略仍在 EXE，本桥不内置任何业务方法。本能力需要匹配的 Browser/Script DLL；
设备证据见 HANDOFF，不能据此声称 EXE 内部页已经接入 ScriptSession。

注册在初始化完成、作者代码执行前的空闲 owner-thread 边界进行。使用 Begin/Step 的宿主
必须先到 COMPLETE，再注册服务；不能先安装服务再 Begin，也不能在 PENDING 中注册。
方法名目录复制进 DLL，
回调和 `pw` 借用到撤销/销毁结束。最多 8 个 ASCII 方法名，每名 63 字节；参数/结果各
4096 JSON bytes，最多 16 层嵌套及 16 个 pending（包含排队结果）。占用两个既有 native function 槽，不提高 `PSCRIPT_MAX_NATIVE_FUNCTIONS`（当前 40）上限；注册失败必须丢弃新候选 session，不能继续使用半安装能力。
JS callback 引用与临时 dispatch buffer 计入原引擎 heap，C 结果副本额外最多
`16*(4096+1)` bytes。错误输入不提交请求，不消费有效 pending；排队满只拒绝新请求。

```c
PBrowserServiceOptions options;
const char *methods[] = { "app.read", "app.write" }; /* 示例目录，不是内置方法。 */

memset(&options, 0, sizeof(options));
options.size = sizeof(options);
options.version = PBROWSER_SERVICE_VERSION;
options.tab_id = tab_id;
options.page_generation = page_generation;
options.methods = methods;
options.method_count = 2;
options.submit = enqueue_request; /* 复制 token/身份/方法/JSON，只入有界队列。 */
options.cancel = cancel_request;  /* 标记 worker 取消，不等待 worker。 */
options.pw = host_page;
if (PBrowser_ScriptSessionRegisterServices(session, &options) != PBROWSER_OK) {
    /* 安装失败：停止使用并销毁该新 session，保留旧页。 */
}
```

JS 使用 `PositronServices.request("app.read", {key:"theme"}, function(ok, value) { ... })`。
返回的字符串仅供页面诊断；宿主使用 submit 中的 `PBrowserServiceToken`，不得从字符串猜
callback 名称、拼接 eval 源码或保存 JS 对象。submit 返回零表示宿主成功复制/排队；非零
使本次 request 抛错并回收 callback。submit 不得同步完成、重入 session、等待 DB/网络
或销毁当前 session。执行预算不会把阻塞的 native callback 变成可抢占代码。

worker 只携带纯数据，不保留/调用 session handle。UI/owner 线程收到结果后，先核对 tab
和 generation 仍有效，再调用 `PBrowser_ScriptSessionCompleteService(session, &token,
ok, result_json, result_bytes)`。该入口验证并复制完整 JSON，不调用 JS；重复、跨 session、
过期、非法或超限结果拒绝且保留原请求。随后在消息边界调用
`PBrowser_ScriptSessionPumpServices(session, limit, &delivered)`，limit 为 1–16；按完成顺序
调用 `callback(ok_boolean, value)`，无需完整 Promise。Pump 不自行驱动其他 timer/microtask，
宿主仍遵守已有 task checkpoint 顺序。一次 callback 仍同步受原 session 执行预算约束。

交付在调用前消费 token 并移除 callback；异常/timeout 后不得重跑这次交付。Pump 遇脚本
错误返回 `PBROWSER_ERROR_STATE`，`delivered` 计已消费的交付尝试，包括错误的一次；引擎
错误细节可从 session GetError 查询。未消费的排队结果保持有界，后续按宿主失败策略继续
Pump 或撤销。内部 delivery gate 在宿主 Pump 之外拒绝页面提前交付或清空请求。

`PBrowser_ScriptSessionRevokeServices()` 永久关闭该注册，丢弃已排队结果、清除 JS callback
引用，对仍等待宿主的请求各调用一次 cancel；不向已离开的页面执行 JS。重复撤销幂等，
不能在同一 session 再授权。PageTeardown 在 lifecycle JS 前撤销并禁止再授权；Destroy 也
先撤销。所有新入口仅在创建线程空闲边界调用，submit/cancel/Pump 中重入拒绝，Destroy
在这些边界内无操作。销毁后的 session 指针不可再调用；应用必须先撤销映射并丢弃迟到
worker 消息，而不是把已释放指针交给 DLL 检测。新注册不回收旧 token，避免同地址新页面误收。

撤销首先关闭 C 入口并取消/释放请求，再尝试清除引擎引用；若引擎已超时或损坏，可能返回
STATE，但这不重新启用注册。宿主仍必须销毁候选，不为清理失败重发任务。v1 仅支持整页撤销；
需要大载荷、流式事件或单请求取消的消费者可使用 additive 入口
`PBrowser_ScriptSessionRegisterServicesEx()`（`PBROWSER_SERVICE_VERSION_2` / `PBrowserServiceOptionsEx`，
请求/响应 JSON 上限 256 KiB、深度 32、最多 32 个排队事件）、
`PBrowser_ScriptSessionEmitServiceEvent()`（与 completion 严格 FIFO 投递）与
JS `PositronServices.cancel(token)`，仍复用同一对 native function 槽位，不提供 Promise、工作线程脚本或任意脚本抢占。

## 预算与错误

native function、listener、collection、Fragment 根、selector 深度、字符串、FormData pairs、资源项和任务队列均有固定 WM6 预算。所有 public entry 都检查 NULL、UTF-8、容量、索引、句柄和 owner；size-probe 不部分写出，超限不部分 mutation。错误码和 callback table 版本以 `positron_browser.h` 为准，新增能力应追加 Ex 版本而不是改变旧字段含义。

脚本 session 的旧入口 `PBrowser_ScriptSessionCreate()` 保持 1.5 MiB heap ceiling，供既有消费者和回归夹具继续使用。需要连续执行多个保留状态的第三方 classic script 时，应用可以选择有界的 Ex profile：

```c
HANDLE session = PBrowser_ScriptSessionCreateEx(
        8000UL, PBROWSER_SCRIPT_APPLICATION_MEMORY_LIMIT_BYTES);
```

`PBrowser_ScriptSessionCreateEx()` 只接受默认 1.5 MiB 到上限 8 MiB（`PBROWSER_SCRIPT_MAX_MEMORY_LIMIT_BYTES`）的范围；传入零选择旧默认，低于默认或超过上限返回 `NULL`，不存在无限制模式。`positron.exe` 使用 6 MiB（`PBROWSER_SCRIPT_APPLICATION_MEMORY_LIMIT_BYTES`，WinCE 上走 `0x42000000+` 大内存区）profile，但单脚本 source 仍受有界上限约束。长生命周期宿主可在两个不重入的脚本之间调用 `PBrowser_ScriptSessionCollectGarbage()`；该操作不改变全局值、DOM bridge 或事件注册。`PBrowser_ScriptSessionMemoryUsed()`、`PBrowser_ScriptSessionPeakMemoryUsed()` 和 `PBrowser_ScriptSessionMemoryLimit()` 只返回当前 session 的诊断快照。

应用外壳的 `--eval` 只是在页面提交后的已有 session 上执行一次 bounded source；它不能扩大
Browser 的 selector/DOM facade。当前 document-level `querySelector(All)` 对稳定 `id` 和少量结构
选择器有界支持，class-only 或没有 Core identity 的装饰节点不保证可寻址；调用者应优先给待
自动化目标提供稳定 `id`，失败时必须接受 fail-closed 结果。

应用外壳为慢速 WM6 设备选择 8 秒的固定单次 evaluation budget，以容纳有界的经典第三方
库初始化；这是 `positron_app` 的策略，不是 Browser 的默认值，也不构成无限执行或任意网站兼容承诺。

## 有界分步初始化

既有消费者可继续调用同步的 `PBrowser_ScriptSessionEvaluateBootstrap()`。希望在初始化期间返回消息循环的宿主，可以选择同一产品阶段顺序的 Begin/Step/Cancel 协议；它不执行窗口消息，也不替宿主创建 worker。

先创建新 session、设置文档/历史 globals、注册所有 callback，并按需开启 Script 计时。不得预先执行作者脚本或继续使用已借用的 runtime。随后开始初始化：

```c
PBrowserScriptBootstrapOptions options;
PBrowserScriptBootstrapInfo state;
int rc;

memset(&options, 0, sizeof(options));
options.size = sizeof(options);
options.version = PBROWSER_SCRIPT_BOOTSTRAP_VERSION;
options.generation = candidate_generation; /* 非零，宿主维护。 */
rc = PBrowser_ScriptSessionBootstrapBegin(session, &options);
```

Begin 成功后，宿主在每次调度时初始化 `state.size`/`state.version`，调用一次 `PBrowser_ScriptSessionBootstrapStep(session, candidate_generation, &state)`。返回 `PSCRIPT_OK` 不表示初始化完成，必须检查 `state.state`：PENDING 时安排下一次宿主消息；COMPLETE 才允许执行作者脚本、事件、task checkpoint 和页面操作。每个 Step 最多执行一个完整产品程序或显式 GC，跳过未配置的 installer；阶段槽位最多 40，不承诺其中一个程序在任意硬件上只耗固定毫秒。

PENDING/FAILED/CANCELLED 的 runtime、结果与对象不对外开放，普通注册/卸载、global 写入、事件及任务调用均 fail closed；只有空闲边界的状态与性能快照可查询。原 callback table 已复制到 DLL，但其 `pw` 和 Core 文档仍由宿主借用到 Destroy；宿主必须保持它们有效，不在初始化期间变更接线。旧 runtime alias 无法由 C ABI 撤销，调用方须停止使用，并在 COMPLETE 后重新借用。

generation 不匹配、错误 size/version 或错误线程拒绝且不推进状态；DLL 不检查 Core generation，宿主必须将过时候选 Cancel 后丢弃。Cancel 在 PENDING 的空闲边界终止初始化、重复调用幂等；它不执行作者代码，不释放 session 存储，随后必须 Destroy。FAILED 也不能恢复或重跑；错误由状态快照 `result` 及已完成的阶段诊断提供。完成后的 Step 可幂等读取状态，不能 Cancel 一个已完成页面。

所有操作在创建线程执行。正在 Step/callback 中的 Cancel、Step 和查询拒绝，Destroy 无操作；宿主必须等调用返回，再于空闲边界真正销毁。旧页由独立 session 保留，不对失败候选派发页面 teardown；宿主 callback 自己造成的副作用不属于 DLL 可回滚状态。单个作者脚本、微任务和引擎 timeout 没有获得 continuation 或任意抢占能力。

跨进程冷启动可搭配 `PBrowser_LoadBootstrapCache(path)` / `PBrowser_SaveBootstrapCache(path)` 与 `PBrowser_WarmupScriptBootstrap()`：二者仅绑定编译期内嵌的 `P_BROWSER_BOOTSTRAP_STAGES` 源码表并委托 `positron_script.dll` 完成 ABI/架构/逐阶段哈希与完整性校验，加载为纯只读，任何不匹配均回退常规编译。

## Bootstrap 耗时诊断

宿主可在初始化开始前，对 `PBrowser_ScriptSessionRuntime(session)` 返回的借用 Script handle 调用 `PScript_SetPerformanceEnabled(..., 1)`；不要单独销毁该 runtime。`PBrowser_ScriptSessionEvaluateBootstrap()` 返回后，在空闲边界调用 `PBrowser_ScriptSessionGetBootstrapPerformanceInfo()`，调用方必须初始化结构的 `size` 和 `PBROWSER_SCRIPT_BOOTSTRAP_PERFORMANCE_VERSION`。

该固定快照最多保存 40 个产品阶段，包含 bootstrap 各段、适用的表单 installer 与显式 GC 的经过时间，以及求值的编译/执行/native/callback 细分。结构复制到调用方，没有借用字符串或源码；标签只供诊断，不是稳定的执行序号或调度协议。失败时保留已经完成及失败阶段的记录，未开启时没有阶段记录。诊断元数据不计入 Duktape heap，现有 heap ceiling 和所有对象预算不变。

旧 `EvaluateBootstrap` 仍是一次同步调用；选择分步协议时，只有 Step 返回才是安全调度边界。分步快照的 `active_ms` 是各 Step 耗时之和，性能快照的 `total_ms` 则包含宿主在两个 Step 之间的等待，不能混为 CPU 时间。任务 checkpoint 和单个作者脚本没有因此获得 yield 或续执行能力。宿主应同时测量完整公共调用，而不是只看最快的内部段；编译/执行可能包含自动 GC，native/callback 是嵌套耗时，不能相加计算总时间。

## 宿主应负责的事情

宿主必须：

- 在 Core layout 后提供 viewport/geometry/scroll/focus 结果并安排重绘；
- 驱动 page lifecycle、resize、scroll、visibility、focus 和任务 checkpoint；
- 执行网络/资源 worker、native 控件默认动作、SIP/IME、picker、剪贴板和窗口策略；
- 在 teardown 前停止回调，按 candidate/resource 清理顺序释放对象。

`test_host.exe` 只能消费这些公开 DLL 接口，提供 fixture、callback 接线和断言；可复用的 URL、DOM、Event、form、resource 或生命周期语义不得回到宿主。

## 不保证

Browser 不承诺完整 DOM/Web API、任意网站兼容性、完整 CSS Selectors、通用 Node/Fragment mutation、MutationObserver、完整 live collection、Range/Selection、bfcache、复杂滚动树、pinch zoom、transforms、完整媒体查询、CORS/绝对 URL 策略或 OEM 视觉。真实设备的字体、边距、触摸、SIP/IME、旋转、DPI、picker、失败网络和布局观感按 [`docs/TESTING.md`](../docs/TESTING.md) 人工验收。
