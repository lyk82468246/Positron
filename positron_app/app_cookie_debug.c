#ifdef _DEBUG
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_cookie_debug.h"

struct AppCookieDebugServer {
    CRITICAL_SECTION lock;
    SOCKET listener;
    HANDLE thread;
    volatile LONG stopping;
    unsigned short port;
    int wsa_started;
    AppCookieDebugStats stats;
    char req_buf[8192];
    char resp_buf[4096];
};

static int app_cdbg_send_all(SOCKET sock, const char *data, int len)
{
    int sent;
    int n;
    sent = 0;
    while (sent < len) {
        n = send(sock, data + sent, len - sent, 0);
        if (n <= 0) return 0;
        sent += n;
    }
    return 1;
}

static int app_cdbg_read_req(SOCKET sock, char *buf, int cap)
{
    fd_set rset;
    struct timeval tv;
    DWORD started;
    int used;
    int n;
    int hdr_len;
    int content_len;
    char *sep;
    const char *cl;

    used = 0;
    hdr_len = -1;
    content_len = 0;
    started = GetTickCount();
    buf[0] = '\0';
    while ((DWORD) (GetTickCount() - started) < 5000UL && used < cap - 1) {
        FD_ZERO(&rset);
        FD_SET(sock, &rset);
        tv.tv_sec = 0;
        tv.tv_usec = 100000;
        n = select(0, &rset, NULL, NULL, &tv);
        if (n < 0) return 0;
        if (n == 0) continue;
        n = recv(sock, buf + used, cap - 1 - used, 0);
        if (n <= 0) break;
        used += n;
        buf[used] = '\0';
        if (hdr_len < 0) {
            sep = strstr(buf, "\r\n\r\n");
            if (sep != NULL) {
                hdr_len = (int) ((sep - buf) + 4);
                cl = strstr(buf, "Content-Length:");
                if (cl == NULL) cl = strstr(buf, "content-length:");
                if (cl != NULL && cl < sep) {
                    content_len = atoi(cl + 15);
                    if (content_len < 0) content_len = 0;
                }
            }
        }
        if (hdr_len >= 0 && used >= hdr_len + content_len) return 1;
    }
    return hdr_len >= 0;
}

static int app_cdbg_extract_cookie(const char *req, char *out, int cap)
{
    const char *p;
    const char *end;
    int len;
    out[0] = '\0';
    p = req;
    while (p != NULL && *p != '\0') {
        end = strstr(p, "\r\n");
        if (end == NULL || end == p) break;
        if ((int) (end - p) > 7 && _strnicmp(p, "Cookie:", 7) == 0) {
            p += 7;
            while (p < end && (*p == ' ' || *p == '\t')) ++p;
            len = (int) (end - p);
            if (len >= cap) len = cap - 1;
            if (len > 0) memcpy(out, p, (size_t) len);
            out[len] = '\0';
            return 1;
        }
        p = end + 2;
    }
    return 0;
}

static void app_cdbg_send_resp(SOCKET peer, char *resp_buf, int cap,
        int status, const char *reason, const char *ctype,
        const char *extra_hdrs, const char *body)
{
    int blen;
    int hlen;
    blen = body != NULL ? (int) strlen(body) : 0;
    hlen = _snprintf(resp_buf, (size_t) cap - 1,
            "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n%s"
            "Content-Length: %d\r\nConnection: close\r\n\r\n",
            status, reason, ctype, extra_hdrs ? extra_hdrs : "", blen);
    if (hlen < 0) return;
    resp_buf[cap - 1] = '\0';
    if (app_cdbg_send_all(peer, resp_buf, hlen) && blen > 0) {
        (void) app_cdbg_send_all(peer, body, blen);
    }
}

static void app_cdbg_handle_peer(AppCookieDebugServer *srv, SOCKET peer)
{
    static const char account_html[] =
            "<!doctype html><html><head><title>Account</title>"
            "<link rel=\"stylesheet\" href=\"/style.css\">"
            "<script src=\"/app.js\"></script></head>"
            "<body><div id=\"status\">init</div></body></html>";
    static const char app_js[] =
            "(function(){var s=document.getElementById('status');"
            "if(document.cookie!=='theme=dark'){s.textContent='bad-read:'+document.cookie;return;}"
            "document.cookie='sid=evil; Path=/';"
            "document.cookie='theme=light; Path=/';"
            "if(document.cookie!=='theme=light'){s.textContent='bad-write:'+document.cookie;return;}"
            "s.textContent='cookie-js-ok';})();";
    char cookie[512];
    int has_sid;
    int has_dark;
    int has_light;
    int has_evil;

    if (!app_cdbg_read_req(peer, srv->req_buf, (int) sizeof(srv->req_buf))) {
        return;
    }
    app_cdbg_extract_cookie(srv->req_buf, cookie, (int) sizeof(cookie));
    has_sid = strstr(cookie, "sid=secret123") != NULL;
    has_dark = strstr(cookie, "theme=dark") != NULL;
    has_light = strstr(cookie, "theme=light") != NULL;
    has_evil = strstr(cookie, "sid=evil") != NULL;

    if (strncmp(srv->req_buf, "GET /login ", 11) == 0) {
        app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                200, "OK", "text/html; charset=utf-8", NULL,
                "<!doctype html><html><head><title>Login</title></head>"
                "<body><form id=\"f\" method=\"post\" action=\"/login\">"
                "<input name=\"u\" value=\"wm6\"></form></body></html>");
    } else if (strncmp(srv->req_buf, "POST /login ", 12) == 0) {
        EnterCriticalSection(&srv->lock);
        srv->stats.login_posts += 1;
        LeaveCriticalSection(&srv->lock);
        app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                303, "See Other", "text/plain",
                "Location: /account\r\n"
                "Set-Cookie: sid=secret123; HttpOnly; SameSite=Lax; Path=/\r\n"
                "Set-Cookie: theme=dark; SameSite=Lax; Path=/\r\n", NULL);
    } else if (strncmp(srv->req_buf, "GET /account ", 13) == 0) {
        if (!has_sid) {
            EnterCriticalSection(&srv->lock);
            srv->stats.account_unauth += 1;
            LeaveCriticalSection(&srv->lock);
            app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                    401, "Unauthorized", "text/plain", NULL, "unauthorized");
        } else {
            EnterCriticalSection(&srv->lock);
            srv->stats.account_auth += 1;
            LeaveCriticalSection(&srv->lock);
            app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                    200, "OK", "text/html; charset=utf-8", NULL, account_html);
        }
    } else if (strncmp(srv->req_buf, "GET /style.css ", 15) == 0) {
        /* Style resources fetch after scripts execute in positron_app's commit
         * pipeline, so /style.css observes both HttpOnly sid and JS theme=light. */
        if (has_sid && has_light && !has_evil) {
            EnterCriticalSection(&srv->lock);
            srv->stats.css_auth += 1;
            LeaveCriticalSection(&srv->lock);
            app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                    200, "OK", "text/css", NULL, "body { color: #111; }");
        } else {
            app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                    401, "Unauthorized", "text/plain", NULL, "no-cookie");
        }
    } else if (strncmp(srv->req_buf, "GET /app.js ", 12) == 0) {
        if (has_sid && has_dark) {
            EnterCriticalSection(&srv->lock);
            srv->stats.js_auth += 1;
            LeaveCriticalSection(&srv->lock);
            app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                    200, "OK", "application/javascript", NULL, app_js);
        } else {
            app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                    401, "Unauthorized", "text/plain", NULL, "no-cookie");
        }
    } else if (strncmp(srv->req_buf, "GET /verify ", 12) == 0) {
        if (has_sid && has_light && !has_evil) {
            EnterCriticalSection(&srv->lock);
            srv->stats.verify_ok += 1;
            LeaveCriticalSection(&srv->lock);
            app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                    200, "OK", "text/html; charset=utf-8", NULL,
                    "<!doctype html><html><head><title>Verified</title></head>"
                    "<body><div id=\"v\">verified-ok</div></body></html>");
        } else {
            app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                    403, "Forbidden", "text/plain", NULL, "bad-cookie");
        }
    } else if (strncmp(srv->req_buf, "GET /logout ", 12) == 0) {
        EnterCriticalSection(&srv->lock);
        srv->stats.logout_hits += 1;
        LeaveCriticalSection(&srv->lock);
        app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                302, "Found", "text/plain",
                "Location: /bye\r\n"
                "Set-Cookie: sid=; Max-Age=0; Path=/\r\n"
                "Set-Cookie: theme=; Max-Age=0; Path=/\r\n", NULL);
    } else if (strncmp(srv->req_buf, "GET /bye ", 9) == 0) {
        app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                200, "OK", "text/html; charset=utf-8", NULL,
                "<!doctype html><html><head><title>Bye</title></head>"
                "<body><div id=\"b\">logged-out</div></body></html>");
    } else {
        app_cdbg_send_resp(peer, srv->resp_buf, (int) sizeof(srv->resp_buf),
                404, "Not Found", "text/plain", NULL, "not-found");
    }
}

static DWORD WINAPI app_cdbg_thread(LPVOID arg)
{
    AppCookieDebugServer *srv;
    SOCKET peer;

    srv = (AppCookieDebugServer *) arg;
    while (!srv->stopping) {
        peer = accept(srv->listener, NULL, NULL);
        if (peer == INVALID_SOCKET) break;
        app_cdbg_handle_peer(srv, peer);
        shutdown(peer, SD_SEND);
        closesocket(peer);
    }
    return 0;
}

AppCookieDebugServer *AppCookieDebug_Start(char *out_base_url, int base_cap)
{
    AppCookieDebugServer *srv;
    WSADATA wsa;
    struct sockaddr_in addr;
    int addr_len;

    if (out_base_url == NULL || base_cap < 32) return NULL;
    srv = (AppCookieDebugServer *) calloc(1, sizeof(*srv));
    if (srv == NULL) return NULL;
    InitializeCriticalSection(&srv->lock);
    srv->listener = INVALID_SOCKET;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        DeleteCriticalSection(&srv->lock);
        free(srv);
        return NULL;
    }
    srv->wsa_started = 1;
    srv->listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv->listener == INVALID_SOCKET) {
        AppCookieDebug_Stop(srv);
        return NULL;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    addr_len = (int) sizeof(addr);
    if (bind(srv->listener, (struct sockaddr *) &addr, addr_len) != 0 ||
            getsockname(srv->listener, (struct sockaddr *) &addr, &addr_len) != 0 ||
            listen(srv->listener, 8) != 0) {
        AppCookieDebug_Stop(srv);
        return NULL;
    }
    srv->port = ntohs(addr.sin_port);
    srv->thread = CreateThread(NULL, 0, app_cdbg_thread, srv, 0, NULL);
    if (srv->thread == NULL) {
        AppCookieDebug_Stop(srv);
        return NULL;
    }
    _snprintf(out_base_url, (size_t) base_cap - 1,
            "http://127.0.0.1:%u", (unsigned int) srv->port);
    out_base_url[base_cap - 1] = '\0';
    return srv;
}

void AppCookieDebug_GetStats(AppCookieDebugServer *server,
        AppCookieDebugStats *out_stats)
{
    if (server == NULL || out_stats == NULL) return;
    EnterCriticalSection(&server->lock);
    *out_stats = server->stats;
    LeaveCriticalSection(&server->lock);
}

void AppCookieDebug_Stop(AppCookieDebugServer *server)
{
    if (server == NULL) return;
    server->stopping = 1;
    if (server->listener != INVALID_SOCKET) {
        closesocket(server->listener);
        server->listener = INVALID_SOCKET;
    }
    if (server->thread != NULL) {
        WaitForSingleObject(server->thread, INFINITE);
        CloseHandle(server->thread);
        server->thread = NULL;
    }
    if (server->wsa_started) {
        WSACleanup();
    }
    DeleteCriticalSection(&server->lock);
    free(server);
}
#else
typedef int app_cookie_debug_unused_t;
#endif
