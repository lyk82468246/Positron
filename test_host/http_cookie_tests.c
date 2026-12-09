/* Consumer fixtures and assertions for the public HTTP cookie session API. */
#include <windows.h>
#include <winsock2.h>
#include <stdio.h>
#include <string.h>
#include "positron_http.h"
#include "positron_browser.h"

static char cookie_error[192];
static void (*cookie_progress)(const char*);
static void cookie_observer(const PHttpObserverEvent* event, void* user)
{
    char text[120];
    (void)user;
    sprintf(text, "network phase=%d hop=%d status=%d", event->phase, event->redirect_hop, event->status_code);
    if (cookie_progress) cookie_progress(text);
}

#define CK(expr) do { if (!(expr)) { _snprintf(cookie_error, sizeof(cookie_error)-1, "Cookie contract failed at line %d", __LINE__); goto failed; } } while (0)
const char* test1390_cookie_error(void) { return cookie_error; }
static int suffix_policy(void* user, const char* domain)
{
    (void)user;
    return !strcmp(domain, "example.test") ? 0 : 1;
}
static int put(PHttpCookieJarHandle jar, PHttpCookieContext* context, const char* text)
{ return PHttp_CookieJarSet(jar, context, text, (unsigned int)strlen(text)); }

typedef struct CookieServer {
    SOCKET listener;
    HANDLE thread;
    int error;
    int done;
    unsigned short port;
} CookieServer;
static int send_all(SOCKET peer, const char* text)
{
    int n, bytes = (int)strlen(text);
    while (bytes) {
        n = send(peer, text, bytes, 0);
        if (n <= 0) return 0;
        text += n; bytes -= n;
    }
    return 1;
}
static DWORD WINAPI cookie_server(void* user)
{
    CookieServer* f = (CookieServer*)user;
    int hop;
    for (hop = 0; hop < 5; ++hop) {
        SOCKET peer;
        fd_set read_set;
        struct timeval timeout;
        char request[16384];
        int used = 0, n;
        FD_ZERO(&read_set); FD_SET(f->listener, &read_set);
        timeout.tv_sec = 20; timeout.tv_usec = 0;
        if (select(0, &read_set, NULL, NULL, &timeout) <= 0) { f->error = 1; return 0; }
        peer = accept(f->listener, NULL, NULL);
        if (peer == INVALID_SOCKET) { f->error = 2; return 0; }
        while (used < sizeof(request) - 1) {
            FD_ZERO(&read_set); FD_SET(peer, &read_set);
            timeout.tv_sec = 20; timeout.tv_usec = 0;
            if (select(0, &read_set, NULL, NULL, &timeout) <= 0) break;
            n = recv(peer, request + used, sizeof(request) - 1 - used, 0);
            if (n <= 0) break;
            used += n; request[used] = 0;
            if (strstr(request, "\r\n\r\n")) break;
        }
        request[used] = 0;
        if (!hop) {
            if (!strstr(request, "POST /login ") || strstr(request, "Cookie:")) f->error = 3;
            send_all(peer, "HTTP/1.1 303 See Other\r\nLocation: /account\r\nSet-Cookie: sid=secret; HttpOnly; Path=/\r\nSet-Cookie: theme=dark; Path=/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        } else if (hop == 1) {
            if (!strstr(request, "GET /account ") || !strstr(request, "sid=secret") ||
                    !strstr(request, "theme=dark")) f->error = 4;
            send_all(peer, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
        } else if (hop == 2) {
            if (!strstr(request, "GET /account ") || strstr(request, "Cookie:")) f->error = 7;
            send_all(peer, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        } else if (hop == 3) {
            if (!strstr(request, "GET /logout ") || !strstr(request, "sid=secret")) f->error = 5;
            send_all(peer, "HTTP/1.1 302 Found\r\nLocation: /account\r\nSet-Cookie: sid=; Max-Age=0; Path=/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        } else {
            if (!strstr(request, "GET /account ") || strstr(request, "sid=secret") ||
                    !strstr(request, "theme=light")) f->error = 6;
            send_all(peer, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        }
        closesocket(peer);
        if (f->error) return 0;
    }
    f->done = 1; return 0;
}
typedef struct CookieWorker {
    PHttpCookieJarHandle jar;
    unsigned int base;
    int error;
} CookieWorker;
static DWORD WINAPI cookie_worker(void* user)
{
    CookieWorker* worker = (CookieWorker*)user;
    PHttpCookieContext context;
    unsigned int i;
    char value[48], output[1024];
    memset(&context, 0, sizeof(context)); context.size = sizeof(context); context.version = 1;
    context.url = context.site_url = "https://parallel.example.test/";
    context.now = 1700000000; context.safe_method = context.top_level_navigation = 1;
    for (i = 0; i < 16; ++i) {
        sprintf(value, "w%u=ok", worker->base + i);
        if (put(worker->jar, &context, value) ||
                PHttp_CookieJarGet(worker->jar, &context, output, sizeof(output)) ||
                !strstr(output, value)) { worker->error = 1; return 0; }
    }
    return 0;
}
static int parallel_cookie_fixture(PHttpCookieJarHandle jar)
{
    CookieWorker workers[2];
    HANDLE threads[2];
    int i, ok = 1;
    memset(workers, 0, sizeof(workers)); memset(threads, 0, sizeof(threads));
    for (i = 0; i < 2; ++i) {
        workers[i].jar = jar; workers[i].base = i * 16;
        threads[i] = CreateThread(NULL, 0, cookie_worker, &workers[i], 0, NULL);
        if (!threads[i]) ok = 0;
    }
    for (i = 0; i < 2; ++i) if (threads[i]) {
        WaitForSingleObject(threads[i], INFINITE);
        if (workers[i].error) ok = 0;
        CloseHandle(threads[i]);
    }
    return ok;
}

typedef struct CookieBridge {
    PHttpCookieJarHandle jar;
    PHttpCookieContext context;
    HANDLE session;
    int reentry_failed;
} CookieBridge;
static int bridge_read(void* user, char* output, unsigned int capacity)
{
    CookieBridge* bridge = (CookieBridge*)user;
    if (PBrowser_ScriptSessionUnregisterCookieCallbacks(bridge->session) == 0)
        bridge->reentry_failed = 1;
    return PHttp_CookieJarGet(bridge->jar, &bridge->context, output, capacity);
}
static int bridge_write(void* user, const char* value, unsigned int bytes)
{
    CookieBridge* bridge = (CookieBridge*)user;
    return PHttp_CookieJarSet(bridge->jar, &bridge->context, value, bytes);
}
static int browser_cookie_fixture(PHttpCookieJarHandle jar, const PHttpCookieContext* context)
{
    CookieBridge bridge;
    PBrowserScriptCookieCallbacks callbacks;
    int rc;
    memset(&bridge, 0, sizeof(bridge)); bridge.jar = jar;
    bridge.context = *context; bridge.context.script = 1;
    bridge.session = PBrowser_ScriptSessionCreate(1000);
    if (!bridge.session) return 0;
    memset(&callbacks, 0, sizeof(callbacks)); callbacks.size = sizeof(callbacks);
    callbacks.version = 1; callbacks.user_data = &bridge;
    callbacks.read = bridge_read; callbacks.write = bridge_write;
    rc = PBrowser_ScriptSessionRegisterCookieCallbacks(bridge.session, &callbacks);
    if (!rc) rc = PBrowser_ScriptSessionEvaluateBootstrap(bridge.session);
    if (!rc) rc = PBrowser_ScriptSessionEvaluate(bridge.session,
        "if(document.cookie!=='theme=dark')throw new Error('leaked HttpOnly');"
        "document.cookie='sid=evil; Path=/';"
        "document.cookie='theme=light; Path=/';"
        "if(document.cookie!=='theme=light')throw new Error('shared store');", -1);
    if (!rc) rc = PBrowser_ScriptSessionUnregisterCookieCallbacks(bridge.session);
    if (!rc) rc = PBrowser_ScriptSessionEvaluate(bridge.session,
        "if(document.cookie!=='')throw new Error('stale store fallback');", -1);
    if (rc && cookie_progress) {
        const char* error = PBrowser_ScriptSessionGetError(bridge.session);
        cookie_progress(error && *error ? error : "Cookie bridge registration/lifecycle error");
    }
    PBrowser_ScriptSessionDestroy(bridge.session);
    return !rc && !bridge.reentry_failed;
}
BOOL test1390_cookie_contract(void (*progress)(const char*))
{
    PHttpCookieJarHandle jar = NULL, other = NULL;
    PHttpCookieJarOptions options;
    PHttpCookieContext context;
    PHttpResponse* response = NULL;
    PHttpObserver observer;
    CookieServer server;
    SOCKADDR_IN address;
    WSADATA wsa;
    int wsa_started = 0, http_started = 0;
    int address_bytes = sizeof(address), i;
    char output[8192], url[128], value[2100];
    cookie_progress = progress;
    memset(&observer, 0, sizeof(observer)); observer.size = sizeof(observer);
    observer.version = PHTTP_OBSERVER_VERSION; observer.callback = cookie_observer;
    memset(&server, 0, sizeof(server)); server.listener = INVALID_SOCKET;
    memset(&options, 0, sizeof(options)); options.size = sizeof(options); options.version = 1;
    options.is_public_suffix = suffix_policy;
    memset(&context, 0, sizeof(context)); context.size = sizeof(context); context.version = 1;
    context.url = context.site_url = "https://example.test/a/page";
    context.now = 1700000000; context.top_level_navigation = context.safe_method = 1;
    CK(PHttp_CookieJarCreate(&options, &jar) == 0);
    CK(put(jar, &context, "sid=one; Secure; HttpOnly; Path=/; SameSite=Strict") == 0);
    CK(put(jar, &context, "sid=narrow; Secure; Path=/a") == 0);
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strcmp(output, "sid=narrow; sid=one"));
    context.script = 1;
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strcmp(output, "sid=narrow"));
    CK(put(jar, &context, "sid=evil; Path=/") == PHTTP_COOKIE_DENIED);
    CK(put(jar, &context, "x=1; HttpOnly") == PHTTP_COOKIE_DENIED);
    context.script = 0;
    CK(put(jar, &context, "parent=yes; Domain=.example.test; Path=/; Secure") == 0);
    CK(put(jar, &context, "bad=1; Domain=test") == PHTTP_COOKIE_DENIED);
    CK(put(jar, &context, "bad=1; Domain=other.test") == PHTTP_COOKIE_DENIED);
    CK(put(jar, &context, "__Host-x=1; Secure") == PHTTP_COOKIE_DENIED);
    CK(put(jar, &context, "__Host-x=1; Secure; Path=/; Domain=example.test") == PHTTP_COOKIE_DENIED);
    CK(put(jar, &context, "__Host-x=1; Secure; Path=/") == 0);
    CK(put(jar, &context, "none=yes; SameSite=None") == PHTTP_COOKIE_DENIED);
    CK(put(jar, &context, "none=yes; SameSite=None; Secure; Path=/") == 0);
    context.url = context.site_url = "https://sub.example.test/";
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strcmp(output, "parent=yes"));
    context.url = context.site_url = "https://example.test/ab";
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strstr(output, "narrow"));
    context.url = "http://example.test/";
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !output[0]);
    CK(put(jar, &context, "sid=evil; Path=/") == PHTTP_COOKIE_DENIED);
    CK(put(jar, &context, "secure=evil; Secure") == PHTTP_COOKIE_DENIED);
    context.url = "https://example.test/a/page"; context.site_url = "https://other.test/";
    context.top_level_navigation = 0;
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strcmp(output, "none=yes"));
    CK(put(jar, &context, "third=1") == PHTTP_COOKIE_DENIED);
    context.top_level_navigation = 1;
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 &&
            strstr(output, "parent=yes") && !strstr(output, "sid=one"));
    context.safe_method = 0;
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strcmp(output, "none=yes"));
    context.site_url = context.url; context.safe_method = 1; context.redirect_cross_site = 1;
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strstr(output, "sid=one"));
    context.redirect_cross_site = 0;
    CK(put(jar, &context, "expired=no; Expires=Wed, 09 Jun 2021 10:18:14 GMT; Path=/") == 0);
    CK(put(jar, &context, "age=yes; Max-Age=10; Expires=Wed, 09 Jun 2021 10:18:14 GMT; Path=/") == 0);
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && strstr(output, "age=yes") && !strstr(output, "expired"));
    context.now += 11;
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strstr(output, "age=yes"));
    CK(put(jar, &context, "sid=; Max-Age=0; Path=/") == 0);
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strstr(output, "sid=one"));
    strcpy(output, "unchanged");
    CK(PHttp_CookieJarGet(jar, &context, output, 2) == PHTTP_COOKIE_LIMIT && !strcmp(output, "unchanged"));
    CK(put(jar, &context, "bad=x\r\nInjected: yes") == PHTTP_COOKIE_ARGUMENT);
    CK(put(jar, &context, "ancient=gone; Expires=Wed, 31 Dec 1969 23:59:59 GMT; Path=/") == 0);
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strstr(output, "ancient="));
    CK(put(jar, &context, "age2=yes; Max-Age=10; Max-Age=bad; Path=/") == 0);
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && strstr(output, "age2=yes"));
    CK(put(jar, &context, "empty=; Path=/") == 0);
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && strstr(output, "empty="));
    CK(PHttp_CookieJarClear(jar) == 0);
    for (i = 0; i < 64; ++i) { sprintf(value, "c%d=v", i); CK(put(jar, &context, value) == 0); }
    CK(put(jar, &context, "overflow=no") == PHTTP_COOKIE_LIMIT);
    CK(put(jar, &context, "c0=updated") == 0);
    CK(PHttp_CookieJarClear(jar) == 0);
    CK(parallel_cookie_fixture(jar));
    CK(PHttp_CookieJarClear(jar) == 0);
    options.is_public_suffix = NULL;
    CK(PHttp_CookieJarCreate(&options, &other) == 0);
    CK(put(other, &context, "domain=no; Domain=example.test") == PHTTP_COOKIE_DENIED);
    CK(PHttp_CookieJarGet(other, &context, output, sizeof(output)) == 0 && !output[0]);
    memset(&address, 0, sizeof(address)); address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CK(PHttp_Init()); http_started = 1;
    CK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0); wsa_started = 1;
    server.listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CK(server.listener != INVALID_SOCKET && !bind(server.listener, (SOCKADDR*)&address, sizeof(address)) &&
            !getsockname(server.listener, (SOCKADDR*)&address, &address_bytes) && !listen(server.listener, 2));
    server.port = ntohs(address.sin_port);
    server.thread = CreateThread(NULL, 0, cookie_server, &server, 0, NULL); CK(server.thread);
    sprintf(url, "http://127.0.0.1:%u/login", server.port);
    context.url = context.site_url = url; context.safe_method = 0;
    if (progress) progress("login");
    response = PHttp_PostSessionUrl(jar, &context, NULL, "", 0, &observer);
    CK(response && response->status_code == 200 && response->body_len == 2 && !memcmp(response->body, "ok", 2));
    PHttp_FreeResponse(response); response = NULL;
    context.script = 1;
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strcmp(output, "theme=dark"));
    if (progress) progress("browser-bridge");
    CK(browser_cookie_fixture(jar, &context));
    context.script = 0; context.safe_method = 1;
    sprintf(url, "http://127.0.0.1:%u/account", server.port);
    response = PHttp_GetSessionUrl(other, &context, NULL, &observer);
    CK(response && response->status_code == 401);
    PHttp_FreeResponse(response); response = NULL;
    sprintf(url, "http://127.0.0.1:%u/logout", server.port);
    response = PHttp_GetSessionUrl(jar, &context, NULL, &observer);
    CK(response && response->status_code == 401);
    PHttp_FreeResponse(response); response = NULL;
    CK(WaitForSingleObject(server.thread, 25000) == WAIT_OBJECT_0 && server.done && !server.error);
    CK(PHttp_CookieJarGet(jar, &context, output, sizeof(output)) == 0 && !strcmp(output, "theme=light"));
    CK(PHttp_CookieJarGet(other, &context, output, sizeof(output)) == 0 && !output[0]);
    closesocket(server.listener); CloseHandle(server.thread);
    CK(PHttp_CookieJarClose(&jar) == 0 && PHttp_CookieJarClose(&other) == 0);
    WSACleanup(); PHttp_Cleanup();
    return TRUE;
failed:
    if (response) PHttp_FreeResponse(response);
    if (server.listener != INVALID_SOCKET) closesocket(server.listener);
    if (server.thread) { WaitForSingleObject(server.thread, INFINITE); CloseHandle(server.thread); }
    PHttp_CookieJarClose(&jar); PHttp_CookieJarClose(&other);
    if (wsa_started) WSACleanup();
    if (http_started) PHttp_Cleanup();
    return FALSE;
}
