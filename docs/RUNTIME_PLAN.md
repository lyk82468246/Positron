# Positron 纯资源应用运行时计划

## 目标与边界

第三方开发者只提供 manifest、HTML、JS、CSS 和资源，不编译或携带 EXE、DLL、原生插件。
统一由 `positron.exe` 执行；它既是浏览器，也是资源应用的宿主。首版以独立的离线笔记示例
验证运行时，再评估内置页面迁移，不先重写 settings/history/downloads。

本文件记录已批准的基础设计和分工。当前 v1–v4 已落地状态、最新设备证据及唯一下一步归
[HANDOFF](../.agents/HANDOFF.md)，公共所有权服从[架构](ARCHITECTURE.md)；后续扩展以 `runtimeApiVersion: 2/3/4` 为准，见 [Runtime README](../positron_runtime/README.md) 与 [宿主合同](../positron_app/RUNTIME_HOST.md)。

- `browser` 模式（v1–v4 默认）应用页面复用现有浏览器窗口、地址栏、标签页、软键、native 控件、焦点、滚动和导航；`runtimeApiVersion: 3/4` 新增 `standalone` 独立窗口模式（独立进程、per-app 单实例锁、隐藏地址栏、自定义图标与声明式 `ui.softkeys`）。
- 支持解压目录和 `.pxi`（Positron eXtension Installer）包；目录模式、首次安装、同版本覆盖/资源更新、卸载与 `.ownership` 安全回收均已落地。
- 全版本为用户明确确认的可信应用，不做签名、不证明发布者身份、不宣称能安全执行恶意代码。
- v1 仅开放离线资源和受限 SQL；后续版本按需增量开放：`v2` 增加 `network.http`（流式 HTTP/SSE）与 `clipboard.write`；`v3` 增加 `launchMode: "standalone"`、`icon` 与 `ui.softkeys`；`v4` 增加 `media.playback`（最多 2 路并发音频槽）。不开放任意文件访问、进程启动、Node.js、原生插件、worker/module、自动更新或热更新。现有普通 HTTP(S) 浏览不因此禁用。

## 分层与工作分配

```text
资源应用：HTML / JS / CSS / manifest
        ↓ 版本化 JS SDK
Browser 受控异步服务桥
        ↓
positron_runtime.dll：应用身份、包规则、资源解析、服务授权、存储服务
        ↓
既有 Core / Browser / DB / JSON 等公共 DLL
```

| 负责人 | 交付边界 |
|---|---|
| 主线与DLL会话 | 新 Runtime DLL、manifest/身份/资源/授权合同、DB 受限执行与预算、Core/Browser 的 `app://` 公共接线、Archive 归档合同与公共安装合同、DLL 构建及设备门 |
| EXE会话 | 命令入口、现有页面/标签接线、平台 worker 与 I/O 回调、安装风险确认、主库安装登记、JS SDK、纯资源示例、宿主回归与完整包部署 |
| EXE发布接线 | 沿已有 CAB 工程加入 Runtime DLL 与 `.pxi` 关联；遵守部署工程 ASCII/CRLF/无 BOM 规则，不改发布版本策略 |

Runtime 不复制 HTML/CSS/DOM、SQLite 或网络实现，不使用其他 DLL 的内部源码。
EXE 拥有 WM 窗口、消息、线程和平台文件操作，通过版本化回调提供平台能力；公共安装规则
与资源校验仍由 Runtime 拥有。DB handle 由 worker 单线程持有，live Core/Browser/JS handle
不送入 worker。公共接口保持 C89、VS2008、WM6 ARMV4I、稳定 C ABI、UTF-8、opaque handle、
size/version、明确长度和所有权。旧 ABI/消费者不变。

公共 DLL 工作投递给主线与DLL会话，EXE会话不代做。若接口不足，停止对应 EXE 接线并协调，
不在 EXE 或 test_host 临时复制 URL、授权或 SQL 产品语义。各阶段独立提交、串行构建和验收；
同一时刻只有一个会话占用正式构建、stage 和设备门。test_host 仅承载 fixture、接线与断言。

## 应用标识与 manifest

### 应用 ID

参考 Java/Android 包名形状，但以下规则才是本项目的权威合同：

- 至少两段，由 ASCII `.` 分隔；点不在首尾，不允许空段。
- 每段以 ASCII 字母开头，其余字符仅允许 ASCII 字母、数字、下划线。
- 完整 ID 最多 63 字节，不接受 Unicode 字母、空白、连字符或经过 URL 编码伪装的 ID。
- 接受 ASCII 大小写，统一转小写作为规范身份；安装冲突、更新、锁、资源 authority 和数据
  命名空间都使用同一规范值，不按 locale 做大小写折叠。
- 等价语法为 `[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)+`，并单独检查总长度。

`com.example.notes`、`org.demo_app.v2` 合法；`notes`、`.com.demo`、`com.demo.`、
`com..demo`、`com.2demo`、`com.demo-app`、`com._demo` 不合法。
`Com.Example.Notes` 与 `com.example.notes` 是同一身份，不得形成两份安装或数据。
ID 是逻辑标识，不直接拼为设备文件路径；合法 ID 不因设备保留文件名而被错误解释为路径。

### 根 manifest

根目录使用 UTF-8 `manifest.json`，字段为：

| 字段 | 首版含义 |
|---|---|
| `manifestVersion` | 固定为整数 `1`，未知格式拒绝 |
| `id` | 上述应用 ID |
| `name` | 应用显示名称，不替代规范身份 |
| `version` | 应用版本，更新时递增，不使用文件时间代替 |
| `runtimeApiVersion` | 请求的 SDK/Runtime API 版本（当前支持 `1`–`4`）；不支持则拒绝启动 |
| `entry` | 包内 HTML 相对路径，不接受设备绝对路径或远端 URL |
| `permissions` | v1 接受 `storage.sql`；v2 追加 `network.http`/`clipboard.write`；v3 追加 `ui.softkeys`（仅 `standalone`）；v4 追加 `media.playback`。未知或重复能力拒绝，不静默扩大授权 |
| `migrations` | 按递增 schema 版本登记的包内 SQL 文件 |

最终 C 类型、manifest 字段容量/版本编码和 JS 消息形状由主线与DLL会话先固化为版本化公共
合同及测试，再供 EXE 消费；不能让两侧各写一套解析器或以隐含默认值绕过版本拒绝。

## app 资源与页面生命周期

资源地址为 `app://<规范应用ID>/<路径>`，不使用 `positron-app://`。
`positron://` 继续表示原浏览器内部页面；HTTP(S) 继续走 HTTP DLL，包内资源不送入网络层。
`app` authority 是应用标识而不是 DNS 名称，不套用不允许下划线的网络 hostname 校验。

Runtime 统一解析相对引用、根路径、查询和片段，返回验证后的包内资源映射；EXE 仅执行平台
读取。Core/Browser 仍拥有文档、资源 gate、脚本、导航与 history 语义。拒绝路径穿越、编码后
逃逸、绝对设备路径、跨应用资源、非法 authority 和不支持协议；不能靠字符串前缀判断目录归属。

应用身份来自 Runtime 已验证的实例，不来自地址字符串。普通网页输入、链接或重定向到
`app://` 不自动授权，也不得自动安装包。只有显式加载/安装流程产生的有效身份，才能在对应
session 初始化完成、作者代码运行前注册服务。页面/标签切换、重载及离页继续使用现有
generation/撤销/teardown 流程，回到应用时必须重新验证当前实例和文档，不沿用旧 token。

应用包加载 JS、CSS、图片仍使用统一资源事务和 ScriptSession，不复用“内置演示页不执行
脚本”的快捷路径。网页 JS 设置与显式启动可信应用的作者代码策略分离，不扩大现有脚本
heap/执行预算。应用页面不加载远端脚本、样式、图片；不注册网络/任意文件服务。
用户显式进入 HTTP(S) 网页时沿普通浏览路径运行，离开应用前撤销应用能力；地址栏与菜单
本身不根据应用页面替换为另一套设计。

## 目录、PXI 与安装

### 命令入口与身份隔离

- `positron.exe --app-dir "<目录>"`：运行解压后的开发目录。
- `positron.exe --install-dir "<已冻结目录>"`：当前首次安装消费者入口，明确确认后登记并启动。
- `positron.exe --install "<文件.pxi>"`：完整解包校验后进入原生首次安装确认，不自动批准。
- `positron.exe --app "<应用ID>"`：运行已安装应用。

保留现有浏览器 URL/命令行兼容性，不把普通 URL 误判为应用目录。命令路径支持 Unicode
和正确引号处理；来自网页的路径不能成为上述入口的授权替代。

EXE 旁使用 `apps`、`data` 子目录；不可写、缺卡或损坏时明确失败，不静默改目录或删库。
各应用拥有独立数据，不能访问浏览器的 `positron.db`。开发身份绑定规范目录路径及规范 ID，
与已安装身份分离；仅声明相同 ID 不获得已安装应用的数据。应用身份所用目录映射由 Runtime
管理，不向 JS 暴露数据库或物理资源路径。

同一身份只允许一个运行进程，重复启动明确提示；首版不引入实例 IPC。资源在运行期间不热
更新，修改开发目录后须正常退出重启。首版不要求把现有浏览器改为多进程架构。

EXE 的 WM 平台 callback、保留句柄策略与更严格的目录准入预算见
[宿主适配器](../positron_app/RUNTIME_HOST.md)。其显式 Debug 平台门与完整目录应用门分开，
不能以原生读取/SQL 正常重开代替页面资源、授权队列、SDK 或笔记示例验收。

### PXI 归档前置门

PXI 是标准 ZIP 容器，根目录含同一 manifest，不增加 CRX 签名头、不实现 Chrome 扩展 API。
用户已授权以独立 `positron_archive.dll` 提供可供其他 WM6 应用复用的 ZIP 能力，内部固定
miniz；不再要求系统 ZIP provider，也不改为 CAB 容器。WM6/WM6.5 的系统组件差异取证见
[历史审查](history/WM6_SYSTEM_ZIP_REVIEW.md)，不是当前归档实现的依赖。

Archive 拥有格式、目录项、CRC、危险路径与解压预算，Runtime 拥有 manifest/身份/安装合同，
宿主提供实际 I/O、隔离输出目录、物理包含性和提交/清理。每项仅在完整读取 DONE 后通过
长度/CRC 验证；所有条目和 manifest 验证完成前不发布安装。不把仅能枚举或解出部分文件
等同安装成功。Archive reader 的公共合同见 [调用说明](../positron_archive/README.md)。

须独立证明 Unicode 文件名、输出目录约束、取消/失败清理、不覆盖、路径逃逸拒绝及解包
规模上限；公共 reader 设备门不替代 PXI 平台输出和安装事务验收。目录模式继续独立可用。

公共计划上限为压缩包16MiB、解包总量32MiB、单文件8MiB、1024文件、16层目录；
首个EXE消费者采用更严的128条目/4MiB输出和256原生对象上限，调用及清理规则见
[PXI宿主接线](../positron_app/RUNTIME_HOST.md#pxi-输出与首次安装接线)。
Core/Browser 对单项资源已有更严格限制时仍遵守更严格限制。拒绝加密、多卷、ZIP64、链接、
重复/大小写冲突路径、损坏归档及不能验证的头/目录不一致，不以“能解出文件”代表安装成功。

### 安装、更新与系统关联

安装前展示名称、规范 ID、版本、能力及“发布者未验证”提示；无签名意味着 ID 不证明作者。
同 ID 更新须用户确认、版本递增且应用已退出；新代码写入新版本目录，全部验证通过后切换
活动版本。失败保留旧版本及用户数据，不覆盖运行中的资源，不自动回退数据 schema。

安装风险只在 PXI 安装或更新确认时提示；安装完成并登记有效的应用，正常启动、重开、
恢复前台和页内导航不重复警告。手动解压的开发目录未获得安装身份，即使声明同一 ID、
放在 apps 旁或通过 `app://` 启动，仍在每次新启动时显示风险并取得本次授权；该确认不持久化为安装白名单。
开发目录的地址映射仍来自显式目录入口，不由 URL 自动扫描磁盘或授予能力。

风险由 manifest 声明的受控 API 能力清单生成，不靠扫描 JS 字符串猜测实际调用。
所有应用都说明代码执行及发布者未验证；声明 `storage.sql` 时，另说明可读写该应用独立
数据库。未来能力分别登记对应风险；未知能力拒绝安装，未声明或未批准的能力不得注册。
EXE 只负责中英文风险说明与用户决定，能力识别、已安装身份和授权校验由 Runtime 拥有。

主应用 `positron.db` 维护原生安装登记及批准清单，存储策略见
[应用数据设计](../positron_app/APPLICATION_DATA_PLAN.md#安装登记与持久授权)。记录绑定
规范 ID、稳定安装身份、当前版本/revision 与内容身份、API 版本、已批准能力和有效状态，
不能用 ID 或 URL 一项命中便免提示。启动仍核验实际安装资源与登记快照一致；缺失、被替换、
撤销、数据库读取失败或权限不匹配时，不执行作者代码或静默补授权。
同一 ID 的手动目录不继承安装授权或数据；普通网页也不能写安装登记或借 URL 获权。

只有用户确认、资源验证发布且安装记录成功 COMMIT 后才进入免提示状态；安装取消、
未完成或失败不得留下有效白名单。更新保留旧活动记录至新版本提交，新能力须在更新时
明确确认；卸载撤销记录，不删除原定保留的应用数据。数据库事务不等于文件发布的原子性，
安装完成/恢复顺序由 Runtime 公共合同定义。当前开发目录 API 不可充当安装身份证明；
EXE首次安装通过公开InstallIntent、InstallData和InstallCommit接入主库登记与免提示启动，
不取消现有开发目录警告；PXI 输出复用首次安装链。同权限、同 schema 的纯资源更新已经接入。

系统 `.pxi` 关联进入 `--install` 确认流程，不直接执行归档内容；由产品 CAB 登记，不
修改其他应用关联或全局压缩设置。卸载只移除仍归 Positron 所有的关联，保留应用数据。
目录模式不依赖 PXI/系统关联完成；安装、更新的原子发布规则不能宣称物理断电已验收。

### 已安装合同与后续实施

首次安装的只读核验已经实现，精确导出、摘要编码、调用与 provider 合同见
[Runtime 安装核验](../positron_runtime/INSTALLED.md)。本节继续规定安装/更新的目标边界；
EXE 以主库 v5 安装表记录 current，v6 增加更新尝试及登记快照。CAB 的 PXI 关联与 Notes Release 更新均已验收。

#### 身份、内容与批准分别表示

已安装身份由可信原生安装流程分配，不能从作者 manifest、URL、物理目录名或内容摘要生成。
规范应用 ID 是逻辑名称；稳定安装身份表示一次安装及其后续更新的数据沿革。更新保留身份，
revision 则单调递增；manifest 的 app version 继续按现有整数规则递增，两者不能混用。
同 ID 开发目录仍只使用 development 身份，不能转换或强制转换为已安装句柄。

| 字段 | 建议的 v1 合同 |
|---|---|
| 结构头 | 固定 size/version；未知版本、保留位或能力位拒绝 |
| 规范 ID | 沿用 63 UTF-8 字节加 NUL 的现有 ASCII ID 合同 |
| installation ID | 原生分配的非零 128-bit 不透明值，建议快照使用 32 位小写 hex 加 NUL；不是签名或 bearer secret |
| revision / app version | 各为 1..2147483647，溢出拒绝；更新分别检查，不以文件时间替代 |
| content ID | SHA-256 算法标识与 32 字节摘要；只是精确资源身份，不证明发布者 |
| Runtime API | 明确记录 manifest 请求版本，不能从快照结构版本推断 |
| requested / approved | 已知能力 bitset；v1 采用完整批准或拒绝，approved 必须与 requested 相等 |
| approval policy | 固定受支持的策略版本；EXE 可另存时间供展示，时间不决定授权 |
| registry generation / state | 非零登记 generation 及有效/撤销状态，用于比较提交与拒绝旧快照；不能凭调用者填写 active 就授权 |

安装位置由 EXE/provider 持有和规范化，遵守现有 1023 字节根路径限制；它必须与登记的实际
revision 位置匹配，但不参与稳定数据身份。记录按明确定义的字段保存，不把带 padding、指针或
进程句柄的 C struct 原样落库。内容摘要、installation ID 和所有整数的持久编码必须确定。
尚未有登记时，检查结果只能是待确认候选；字段格式合法、资源验证成功均不构成批准。

Runtime 定义资源清单和摘要的确定性编码：规范包内路径、显式长度、文件大小、每文件 SHA-256，
按规范路径 UTF-8 字节排序并带格式域分隔；整数使用固定宽度和字节序。根 manifest 的原始字节
必须纳入，空文件也纳入；新增、删除、改名或改字节都改变 content ID。额外文件不能被漏扫后
在运行期重新读取。摘要不能使用现有非密码学 lease/bucket hash 替代。

原生 provider 负责真实目录枚举、别名/大小写冲突与物理包含性、不可变资源保有、原生锁和
读取；Runtime 负责清单排序、字段 framing、预算和摘要比较。SHA-256 可通过明确的版本化
原生 digest callback 提供，Runtime 控制输入字节与调用次序；目标系统算法缺失返回
UNSUPPORTED，不假定所有 WM6 ROM 都提供，不为本阶段自行引入摘要算法或第二套归档实现。
仅检查时间/大小不足以证明内容不变。校验期间及后续资源使用必须保持同一不可变 root；
provider 无法证明时拒绝，不能校验一个文件后重新打开另一个可变文件供作者代码使用。

#### 接口与生命周期

PrepareRevision、OpenInstalled 和 Revision* 只读入口，以及 InstalledStorageOpen 的
require-existing 存储入口已可链接；后者复用受限SQL/JSON和有界队列，以登记刷新和实例退休守卫显式Browser授权。旧 Development*、ManifestInfo、DirectoryProvider
及 StorageOptions 布局不变。旧 v1 opener 限 revision 1。资源更新后的版本使用版本化 installed opener。

| 接口职责 | 输入与输出 | 权限边界 |
|---|---|---|
| PrepareRevision / Step / GetInfo / Close | 可信原生 root provider；产生 owner-bound 的有界候选及复制的内容/能力信息 | 只读核验，不写登记、不打开私有库、不执行作者代码 |
| RevisionBuildApproval | 已完成 prepare 候选、原生首次安装标识、显式用户批准 | 返回仅供原生登记的快照；未 COMMIT 前无运行权限 |
| OpenInstalled / Step / Close | 可信登记 provider 取得的当前有效记录、对应不可变资源 root | 重新验证精确内容/能力/API/generation 后才发布独立 installed handle |
| InstalledStorageOpen | 已验证 installed handle 及既有受限存储预算/provider | 使用 installed 独立数据身份；不接受 development handle 或裸快照替代 |

登记 provider 从 EXE 主库复制记录并持有协调租约；Runtime 不拥有 app_installs SQL 或主库
DB handle。由 Runtime 比较实际资源和记录，不由 EXE 仅凭 ID 命中取消提示。
可信原生 provider 本身是信任边界，不能证明第三方原生宿主诚实，也不提供对恶意代码的沙箱。
在发布 installed handle 前必须再次核对登记 generation，并保持运行/更新互斥租约；
卸载/更新先停止旧实例和撤销页服务，不能让已撤销登记继续产生新服务队列。

准备和打开状态为 INITIALIZING/PENDING/COMPLETE/FAILED/CANCELLED：只有 COMPLETE
才允许取得可用实例；失败保留原输出，终态不复活。所有操作与 callback 只在创建 worker
线程同步执行，不泵窗口、不重入、不创建内部线程。Close 幂等清空拥有的槽；子资源未释放或
调用活跃时返回 STATE。宿主只在 Step 返回后让步和取消，不能释放仍在执行的 callback。

预算沿用 1024 文件、16 层、单文件 8 MiB、总资源 32 MiB、manifest 8192 字节，并继续遵守
Core/Browser 更严格的单资源限制。新核验 DLL 工作集上限 512 KiB（不含原生 provider/CSP），流式读取 scratch 64 KiB；
每 Step 最多处理 64 KiB 内容或 16 个目录项，分别计数，禁止一次复制整个资源包。
这是字节/项预算，不是对原生 I/O 的硬墙钟保证；编译期检查完整 job 与 JSON/临时余量在预算内。
超限 LIMIT，未知能力/API/digest UNSUPPORTED，未批准或撤销 DENIED，内容/记录不匹配
INVALID，错误线程/阶段 STATE，租约冲突 BUSY，原生读取失败 IO，显式取消 CANCELLED。
失败不能注册服务、发布半初始化句柄、修改已有批准或偷偷改用开发目录身份。

新安装的数据 stamp 应使用独立 `installed` 域与完整规范 ID/installation ID；revision、
资源根和内容摘要不进入稳定数据身份，更新才可保留数据。可复用 DB 已有的完整身份核对，
但绝不改绑 development stamp 或采用未认领的非空库。卸载后的数据身份保留原记录或墓碑；
同 ID 再安装不能自动继承，是否恢复旧数据须另有明确确认合同。

#### 发布、登记与恢复

先准备新 revision 的独立不可变目录并验证全部内容，保留旧活动 revision。原生确认绑定
候选 content ID、版本和能力；确认后资源变化即失效。发布文件只让候选可供核验，不能让
它自动成为活动安装；主库中的有效记录是唯一活动指针，不再另设与它竞争的活动文件。

首次安装在资源就绪后才 COMMIT 有效记录，正常启动仍重新核验。资源准备失败、用户取消、
登记写入失败或结果不明时均不启动候选；结果不明先读回精确 revision/generation，不能重试
一个可能已提交的安装。发布后、登记前中断产生的孤立目录没有授权；登记指向缺失/坏资源时
应拒绝启动并进入原生恢复状态，不能静默切回开发目录或旧批准。
清理只处理持协调租约、确认未被有效/待恢复记录引用的孤立 revision，不顺带清理用户库。

现有 DevelopmentStorageOpen 对每个迁移文件分别 COMMIT，并不是跨文件 catalog 原子事务。
因此不能拿它直接实现“更新迁移失败，旧版本仍可运行且数据原样保留”。即使把 catalog 合成
一个 DB 事务，应用库与主库登记仍是两个提交点，不能声称成为一个原子操作。
需要 schema 改变的更新必须另行设计持久恢复意图、数据准备与最终切换协议；首次安装后首启
迁移失败也必须进入明确的不可启动/修复状态，不能把已登记等同可运行成功。
在这个前置合同完成前，已安装应用仍限纯资源更新。现有开发目录逐文件迁移
合同保持。未来版本更新新增能力仍须在原生更新确认中展示；不能靠扩大旧 approved bits 放行。

卸载先在独占协调下撤销服务与有效登记，确认 COMMIT 后才清理可删除的资源，原定保留的
应用数据不删。清理失败不恢复授权；失败/缺失/撤销的登记均不能通过重新填一条 ID 白名单恢复。
以上是受控中断与正常重开的恢复设计，不代表磁盘/卡硬件断电原子性已验收。

#### 只读核验之后的纵切

原生资源清单、SHA-256 内容身份、显式批准快照和已提交首次安装的只读核验已通过离线及
匹配 ARMV4I 双配置门；范围与证据见[验收记录](history/RUNTIME_REVISION_ACCEPTANCE.md)。
它不执行作者代码，不开放 installed SQL，不迁移 EXE 主库，也不取消开发目录提示。

首次安装采用[存储与登记恢复合同](RUNTIME_INSTALL_RECOVERY.md)：先提交不可启动意图，再准备独立安装数据库，最后提交READY；结果不明必须精确读回。Runtime拥有转换/读回、后缀迁移及最终提交，EXE以主库owner提供持久CAS与原生确认/恢复。成功后关闭准备链，单独OpenInstalled并require-existing打开私有库，再显式授权Browser；不使用旧CREATE打开或开发句柄cast。PREPARING/FAILED需要用户明确恢复，READY普通重开不弹风险框；未知结果不能自动重放。平台调用和更严格的快照预算见[Runtime宿主](../positron_app/RUNTIME_HOST.md#首次安装与普通installed启动)。PXI输出已有独立消费者门，未完成的人工矩阵归交接；纯资源发布和恢复见[更新计划](RUNTIME_UPDATE_PLAN.md)。

## SQL 服务与 JS SDK

### DB 前置合同

先由 DB DLL 提供默认关闭的版本化受限执行能力，不把现有 local-full SQL 直接暴露给 JS：

- 通过 SQLite authorizer 控制语句，EXE 不通过搜索关键词模拟限制。
- 普通请求只允许参数化查询、数据修改；DDL 只允许 manifest 登记的迁移。
- 禁止附加数据库、连接策略修改、扩展加载、私有 metadata 访问及应用自行控制宿主事务。
- 每请求 VM 指令预算和协作取消回调；回调仅读取宿主原子取消状态，不跨线程调用 DB handle，
  不重入数据库，不把预算描述成可抢占 VFS/I/O 的硬墙钟期限。
- 旧 ABI、同步模式和现有浏览器数据行为不变；迁移失败不推进 schema、不删文件。

### SDK 和结果预算

SDK v1 用现有 callback 异步服务桥，不强制 Promise：

```javascript
Positron.db.query(sql, params, callback);
Positron.db.execute(sql, params, callback);
Positron.db.transaction(statements, callback);
```

版本化 SDK 将上述方法映射到显式 allowlist；submit 只复制/入队，不阻塞 UI。
作者 JS 不指定数据库路径或其他应用身份。迁移在作者代码前由 Runtime 从 manifest 读取并
执行，不开放任意文件路径的迁移接口；失败不启动作者代码，不支持 schema 降级。

| 项目 | 首版预算 |
|---|---|
| 请求和结果 JSON | 各最多 4096 字节，服从现有 Browser 桥容量 |
| Runtime 每会话未完成请求 | 最多 8 个，不扩大 Browser 自身上限 |
| SQL / 参数 | 每条最多 2048 UTF-8 字节、16 个绑定参数 |
| 批事务 | 最多 8 条，仍满足整体请求大小限制 |
| 查询结果 | 最多 16 行，JSON 最多 4096 字节；超限失败，不静默截断 |
| 执行预算 | 每请求累计最多一百万 VM 指令，批事务共享 |
| 数据库 | 保持既有约 16 MiB 配额，不新增无限缓存 |

支持 NULL、UTF-8 文本、有限实数、显式类型的十进制 int64；不能把任意 int64 转成会丢精度
的 JS Number。首版不开放 BLOB。应用用绑定游标和 LIMIT 分页，不把数据库行/statement
句柄送给 JS。写入只在 COMMIT 成功后返回成功；错误/预算/取消不留下部分事务或假成功。

worker 只执行复制请求，不接触 DOM/ScriptSession；结果回 UI owner 线程核对应用身份、
tab、generation、token 后交付。离页先撤销服务，迟到结果丢弃且不重新执行写入；关闭先
协作取消、收敛事务并等待 worker，再释放页面和 DLL，不 TerminateThread。

搜索框和记录列表是普通 HTML/CSS/JS 可复用示例，沿现有控件投影；不新增搜索 DLL 或另一套
原生搜索控件。查询执行和权限由原生层实现，笔记、历史、下载各自拥有业务 schema，
不建立混用所有业务的万能记录表。浏览器专属服务不向第三方 SQL 开放。

## 阶段与验收

| 阶段 | 交付与完成条件 |
|---|---|
| 计划与交接 | 本计划进入仓库，架构/交接/路线图按职责引用；审计、提交、推送后向主线与DLL投递前置任务 |
| 公共 DLL 前置 | 主线与DLL完成受限 DB、Runtime、app 资源合同及Archive 归档合同；版本化头文件、示例调用、预算/失败/生命周期和设备门可供宿主消费 |
| 目录应用 | EXE接入原窗口/页面/标签/服务桥及worker；纯资源笔记覆盖新增、编辑、删除、文字搜索、分页、正常重启恢复，两个应用数据隔离 |
| 冻结目录首次安装 | 主库结构化登记、原生确认/恢复、独立installed重开、require-existing私有库与页面队列；结果不明不重放、错误数据不重建 |
| PXI安装与关联 | 完整输出后沿首次安装链确认、登记及免提示启动；系统关联独立验收，目录模式仍可用 |
| 已安装应用更新 | 按[更新计划](RUNTIME_UPDATE_PLAN.md)纯资源更新与恢复已接通；数据迁移和权限变更需要独立合同 |
| 内置页面复用评估 | 示例通过后先评估settings，再独立评估history/downloads，不在首批同时迁移 |

每阶段独立提交、推送及串行正式 Debug/Release 构建；C 改动先运行
`python scripts/test_c89ize.py`，提交前运行 `python scripts/audit_repo.py`、相邻回归与公共 ABI
检查。功能修改必须有定向设备门；文档批准不冒充源码、设备或发布基线。

验收覆盖：

- ID合法/非法/边界长度、大小写等价、相同ID开发/安装隔离、普通网页及伪造URL无授权。
- 目录与PXI资源一致性、中文路径、相对JS/CSS/图片、片段、跨应用/编码目录逃逸拒绝。
- 归档接口失败、损坏/超限包、安装取消、版本冲突、更新失败保持旧版本，用户数据不覆盖。
- 风险按声明能力展示；安装登记成功后重开不警告，手动目录每次启动仍确认；同 ID 冒用、
  内容替换、权限增加、记录缺失/撤销/读取失败不得静默授权；安装失败不留有效登记。
- 参数绑定、中文/引号、int64精度、16行分页、JSON超限、危险SQL拒绝、预算、事务回滚、
  迁移失败/拒绝降级及正常重开；准备足量隔离记录，不只使用零星真实数据。
- session/generation/token撤销、排队拒绝、迟到结果、离页/关闭/正常退出零引用、无新崩溃。
- 现有浏览器地址栏/软键/标签/导航/脚本策略回归，以及真实原生输入、SIP、滚动、旋转和DPI。

使用同一正式stage的完整包，不混用DLL、不重置WMDC、不改用户数据库。
验收要求正常退出；经用户授权的进程恢复清理不能冒充正常退出或事务恢复通过。
原像素间歇失败及完整UI门超时继续独立记录，不借本计划关闭；用户已挂起的断电/FULL
验收不重新开启。稳定调用合同归组件文档，动态证据归 `.agents/`，临时材料不入Git。

## 参考与已知前置事实

- [架构与所有权](ARCHITECTURE.md)、[Browser服务桥](../positron_browser/README.md#受控异步应用服务)、
  [应用数据设计](../positron_app/APPLICATION_DATA_PLAN.md)是既有能力边界，不表示Runtime已交付。
- [Chromium CRX3格式](https://chromium.googlesource.com/chromium/src/+/refs/heads/main/components/crx_file/crx3.proto)
  的额外头部含签名证明；PXI只借鉴manifest加归档，不复制签名格式。
- [Microsoft FDICopy说明](https://learn.microsoft.com/en-us/windows/win32/api/fdi/nf-fdi-fdicopy)
  描述CAB解包和桌面平台要求，不能据此保证WM6系统提供ZIP API。
