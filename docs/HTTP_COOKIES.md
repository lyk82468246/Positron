# HTTP Cookie 与会话接线

Cookie 的存储、属性准入、目标匹配和请求头生成由 HTTP DLL 拥有。一个
`PHttpCookieJarHandle` 表示一个浏览配置的内存状态。HTTP worker 和 Browser 的
`document.cookie` 适配器共享这个句柄，页面销毁后仍可复用。创建独立 jar 可以隔离配置。

## 请求与生命周期

通过 `PHttp_CookieJarCreate` 创建 jar，使用 `PHttp_GetSessionUrl` 或
`PHttp_PostSessionUrl` 发起请求。响应仍由 `PHttp_FreeResponse` 释放。
普通入口保持既有语义，不隐式加入全局 jar。

`PHttpCookieContext` 使用精确 size/version，提供请求 URL、可信顶层或发起页面 URL、
UTC Unix 秒、是否顶层导航、是否安全方法及重定向链是否跨站。发起站点由宿主从页面状态取得，
不能接受作者伪造。缺失发起站点按跨站处理。时钟是每次请求的快照。

GET 最多跟随五次重定向，POST 只将 303 转为 GET。每跳先处理独立 Set-Cookie，再按新目标
重新选择 Cookie。跨站重定向使后续链保持跨站。HTTPS 拒绝降级到 HTTP，Authorization
拒绝跨 origin。新会话入口使用 verified TLS；明文请求使用 direct WinInet 并关闭系统 Cookie、
自动认证和 UI。WinInet 使用 30 秒连接/发送/接收等待参数，这些参数不是整次请求的硬期限。

jar 支持多个 worker 的短锁访问。请求保留使用计数，期间 Clear/Close 返回 STATE。
所有用户停止调用后才能 Close。回调同步执行，禁止重入或释放 jar。DLL 不创建工作线程、
窗口或数据库。

## 原生调用示例

```c
PHttpCookieJarOptions options;
PHttpCookieContext context;
PHttpCookieJarHandle jar = NULL;
PHttpResponse* response;

memset(&options, 0, sizeof(options));
options.size = sizeof(options);
options.version = 1;
if (PHttp_CookieJarCreate(&options, &jar) != PHTTP_COOKIE_OK)
    return;

memset(&context, 0, sizeof(context));
context.size = sizeof(context);
context.version = 1;
context.url = "https://service.example/account";
context.site_url = "https://service.example/";
context.now = trusted_utc_seconds;
context.top_level_navigation = 1;
context.safe_method = 1;
if (PHttp_Init()) {
    response = PHttp_GetSessionUrl(jar, &context, NULL, NULL);
    /* Inspect status/error and consume the response before releasing it. */
    if (response) PHttp_FreeResponse(response);
    PHttp_Cleanup();
}
PHttp_CookieJarClose(&jar);
```

此示例没有公共后缀回调，因此只接受 host-only Cookie。生产宿主应在并发请求前完成
模块初始化，保留 jar 至所有请求及页面适配器退出，再关闭 jar 和模块。
`context.now` 由可信平台时钟提供。TLS 校验需要正确的设备时钟和根证书。

## Cookie 属性与预算

支持 host-only、Domain、Path、Secure、HttpOnly、Expires、Max-Age、
SameSite=Strict/Lax/None 和 __Secure-/__Host- 前缀。Max-Age 优先于 Expires，
过期删除和更新保留规则由 DLL 执行。空值可以保存。Cookie 按路径长度降序、创建顺序升序输出。

Domain 属性需要可信的 `is_public_suffix` 数据回调。返回 1 表示公共后缀，0 表示允许的域，
其他值表示无法判断。回调需要完整、维护过的后缀数据；缺失回调时拒绝 Domain 属性。
HTTP DLL 继续核对父域、数值 IP 和请求 host，宿主不自行实现匹配语义。

SameSite 使用 scheme 与精确 host，忽略端口。兄弟子域按跨站处理。缺省为 Lax，
跨站仅允许顶层安全导航发送 Lax Cookie。None 必须为 Secure。Partitioned 暂不支持并拒绝。

固定预算为 64 个 Cookie、每条 Set-Cookie 4096 bytes、名称 127 bytes、值 2047 bytes、
domain 255 bytes、path 1023 bytes。Cookie 请求头最多 8191 bytes。文本采用有界 ASCII，
URL 继续服从现有 HTTP resolver。容量不足保留旧 Cookie 或调用者输出。没有自动驱逐。
内存 jar 本体不超过 256 KiB，解析与传输有额外的固定临时空间。

## document.cookie

Browser 的 `PBrowser_ScriptSessionRegisterCookieCallbacks` 在 bootstrap 前注册一个读写适配器，
使用一个既有 native-function 槽。宿主从当前已提交页面构造 context 并固定
`script=1`，再调用同一 jar 的 Set/Get。

脚本读取排除 HttpOnly，写入不能建立 HttpOnly 或覆盖同 scope 的 HttpOnly Cookie。
注销或失败不会退回另一个外部 Cookie 存储。未注册适配器的旧消费者保留原有内存行为。
Browser 不链接 HTTP，不接触 jar 或本地持久化路径。

## 验证与后续

TEST1390 覆盖属性、拒绝路径、容量、配置隔离，以及设备回环 HTTP 登录、303、
HttpOnly 脚本隐藏、页面脚本写回和退出删除。实际设备结果以当前交接为准。

应用持久化、公共后缀快照、完整 registrable-domain SameSite、第三方 Cookie 产品策略、
CHIPS 和会话恢复仍需后续合同。`positron.exe` 现已将主文档 GET/POST、并发子资源抓取与 HTTP(S) 文档的 `document.cookie` 接入同一个进程内内存 jar（内部 `positron://` 页与 `app://` 应用保持隔离），退出时在排空所有 worker 与脚本会话后关闭 jar。

基础属性和域/路径匹配参照 [RFC 6265](https://httpwg.org/specs/rfc6265.html)。上文明确限定了本项目的容量、文本、SameSite 和公共后缀接线范围。
