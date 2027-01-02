/* test_host HTTP GET response cache contract and cold/warm benchmark (TEST 1392).
 * Product caching semantics live in positron_http.dll; this file provides only
 * loopback HTTP/HTTPS fixtures and assertions. */

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "positron_http.h"
#include "positron_tls.h"

static char g_hcache_error[256];
static char g_hcache_summary[256];

static void hcache_set_error(const char *msg, int line)
{
    _snprintf(g_hcache_error, sizeof(g_hcache_error) - 1,
            "%s (line %d)", msg ? msg : "unknown", line);
    g_hcache_error[sizeof(g_hcache_error) - 1] = '\0';
}

#define HCACHE_CHECK(cond, msg) do { \
    if (!(cond)) { hcache_set_error((msg), __LINE__); goto done; } \
} while (0)

typedef struct HCacheServer {
    CRITICAL_SECTION lock;
    SOCKET http_listen;
    unsigned short http_port;
    HANDLE http_thread;
    volatile LONG http_stopping;
    HANDLE tls_id;
    HANDLE tls_listener;
    int tls_port;
    HANDLE tls_thread;
    volatile LONG tls_stopping;
    int hits_static;
    int hits_nostore;
    int hits_nocache;
    int hits_zero;
    int hits_cookie;
    int hits_vary_cookie;
    int hits_vary_star;
    int hits_auth;
    int hits_oversize;
    int hits_large300k;
    int hits_short;
    int hits_private;
    int hits_tls;
    char *payload_32k;
    char *payload_300k;
    char *payload_540k;
    char *payload_16k;
    char req_buf[4096];
    char tls_req_buf[4096];
} HCacheServer;

/* Independent fixture encoder: one stored DEFLATE block and IEEE trailer.
 * Deliberately put payload at offset 15 (unaligned) in each member. */
static int hcache_gzip_member(unsigned char *out, unsigned int len)
{
    unsigned int crc = 0xffffffffU;
    unsigned int i;
    unsigned int bit;
    unsigned int inv = len ^ 0xffffU;
    memset(out, 0, 10);
    out[0] = 0x1f; out[1] = 0x8b; out[2] = 8;
    out[10] = 1;
    out[11] = (unsigned char) len; out[12] = (unsigned char) (len >> 8);
    out[13] = (unsigned char) inv; out[14] = (unsigned char) (inv >> 8);
    for (i = 0; i < len; i++) {
        out[15 + i] = (unsigned char) (i % 251U);
        crc ^= out[15 + i];
        for (bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
        }
    }
    crc = ~crc;
    for (i = 0; i < 4; i++) {
        out[15 + len + i] = (unsigned char) (crc >> (8U * i));
        out[19 + len + i] = (unsigned char) (len >> (8U * i));
    }
    return (int) len + 23;
}

static int hcache_write_all(int is_tls, SOCKET sock, HANDLE tls_conn,
        const char *buf, int len)
{
    int sent;
    int n;
    sent = 0;
    while (sent < len) {
        n = is_tls ? PTls_Write(tls_conn, buf + sent, len - sent) :
                send(sock, buf + sent, len - sent, 0);
        if (n <= 0) return 0;
        sent += n;
    }
    return 1;
}

static int hcache_read_req(int is_tls, SOCKET sock, HANDLE tls_conn,
        char *buf, int cap)
{
    int used;
    int n;
    DWORD started;
    fd_set rset;
    struct timeval tv;
    used = 0;
    started = GetTickCount();
    buf[0] = '\0';
    while ((DWORD)(GetTickCount() - started) < 5000UL && used < cap - 1) {
        if (!is_tls) {
            FD_ZERO(&rset);
            FD_SET(sock, &rset);
            tv.tv_sec = 0;
            tv.tv_usec = 100000;
            n = select(0, &rset, NULL, NULL, &tv);
            if (n < 0) return 0;
            if (n == 0) continue;
            n = recv(sock, buf + used, cap - 1 - used, 0);
        } else {
            n = PTls_Read(tls_conn, buf + used, cap - 1 - used);
        }
        if (n <= 0) break;
        used += n;
        buf[used] = '\0';
        if (strstr(buf, "\r\n\r\n") != NULL) return 1;
    }
    return 0;
}

static void hcache_send_resp(int is_tls, SOCKET sock, HANDLE tls_conn,
        const char *extra_hdrs, const char *body, int body_len)
{
    char hdr[512];
    int hlen;
    hlen = _snprintf(hdr, sizeof(hdr) - 1,
            "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n%s"
            "Content-Length: %d\r\nConnection: close\r\n\r\n",
            extra_hdrs ? extra_hdrs : "", body_len);
    if (hlen < 0) return;
    hdr[sizeof(hdr) - 1] = '\0';
    if (hcache_write_all(is_tls, sock, tls_conn, hdr, hlen) && body_len > 0) {
        (void)hcache_write_all(is_tls, sock, tls_conn, body, body_len);
    }
}

static void hcache_serve_one(HCacheServer *srv, int is_tls,
        SOCKET sock, HANDLE tls_conn, char *rbuf, int rcap)
{
    char small_body[64];
    int hit;

    if (!hcache_read_req(is_tls, sock, tls_conn, rbuf, rcap)) return;

    if (strncmp(rbuf, "GET /gzip-", 10) == 0) {
        unsigned char *gzip;
        int bytes;
        int large;
        gzip = (unsigned char *) malloc(40080U);
        if (gzip == NULL) { return; }
        large = strstr(rbuf, "small") == NULL;
        bytes = hcache_gzip_member(gzip, large ? 40001U : 31U);
        if (strstr(rbuf, "concat") != NULL) {
            bytes += hcache_gzip_member(gzip + bytes, 31U);
        }
        if (strstr(rbuf, "badcrc") != NULL) { gzip[bytes - 8] ^= 1; }
        if (strstr(rbuf, "badsize") != NULL) { gzip[bytes - 4] ^= 1; }
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: no-store\r\nContent-Encoding: gzip\r\n",
                (const char *) gzip, bytes);
        free(gzip);
        return;
    }

    EnterCriticalSection(&srv->lock);
    if (strncmp(rbuf, "POST /static.js ", 16) == 0) {
        LeaveCriticalSection(&srv->lock);
        hcache_send_resp(is_tls, sock, tls_conn, NULL, "ok", 2);
        return;
    }
    if (strncmp(rbuf, "GET /static.js ", 15) == 0) {
        srv->hits_static += 1;
        LeaveCriticalSection(&srv->lock);
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: public, max-age=60\r\n",
                srv->payload_32k, 32768);
        return;
    }
    if (strncmp(rbuf, "GET /no-store ", 14) == 0) {
        hit = ++srv->hits_nostore;
        LeaveCriticalSection(&srv->lock);
        _snprintf(small_body, sizeof(small_body) - 1, "nostore-%d", hit);
        small_body[sizeof(small_body) - 1] = '\0';
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: no-store, max-age=60\r\n",
                small_body, (int)strlen(small_body));
        return;
    }
    if (strncmp(rbuf, "GET /no-cache ", 14) == 0) {
        hit = ++srv->hits_nocache;
        LeaveCriticalSection(&srv->lock);
        _snprintf(small_body, sizeof(small_body) - 1, "nocache-%d", hit);
        small_body[sizeof(small_body) - 1] = '\0';
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: no-cache, max-age=60\r\n",
                small_body, (int)strlen(small_body));
        return;
    }
    if (strncmp(rbuf, "GET /zero-age ", 14) == 0) {
        hit = ++srv->hits_zero;
        LeaveCriticalSection(&srv->lock);
        _snprintf(small_body, sizeof(small_body) - 1, "zero-%d", hit);
        small_body[sizeof(small_body) - 1] = '\0';
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: max-age=0\r\n",
                small_body, (int)strlen(small_body));
        return;
    }
    if (strncmp(rbuf, "GET /with-cookie ", 17) == 0) {
        hit = ++srv->hits_cookie;
        LeaveCriticalSection(&srv->lock);
        _snprintf(small_body, sizeof(small_body) - 1, "cookie-%d", hit);
        small_body[sizeof(small_body) - 1] = '\0';
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: public, max-age=60\r\nSet-Cookie: a=1; Path=/\r\n",
                small_body, (int)strlen(small_body));
        return;
    }
    if (strncmp(rbuf, "GET /vary-cookie ", 17) == 0) {
        hit = ++srv->hits_vary_cookie;
        LeaveCriticalSection(&srv->lock);
        _snprintf(small_body, sizeof(small_body) - 1, "vc-%d", hit);
        small_body[sizeof(small_body) - 1] = '\0';
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: public, max-age=60\r\nVary: Cookie\r\n",
                small_body, (int)strlen(small_body));
        return;
    }
    if (strncmp(rbuf, "GET /vary-star ", 15) == 0) {
        hit = ++srv->hits_vary_star;
        LeaveCriticalSection(&srv->lock);
        _snprintf(small_body, sizeof(small_body) - 1, "vs-%d", hit);
        small_body[sizeof(small_body) - 1] = '\0';
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: public, max-age=60\r\nVary: *\r\n",
                small_body, (int)strlen(small_body));
        return;
    }
    if (strncmp(rbuf, "GET /auth ", 10) == 0) {
        hit = ++srv->hits_auth;
        LeaveCriticalSection(&srv->lock);
        _snprintf(small_body, sizeof(small_body) - 1, "auth-%d", hit);
        small_body[sizeof(small_body) - 1] = '\0';
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: public, max-age=60\r\n",
                small_body, (int)strlen(small_body));
        return;
    }
    if (strncmp(rbuf, "GET /oversize ", 14) == 0) {
        srv->hits_oversize += 1;
        LeaveCriticalSection(&srv->lock);
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: public, max-age=60\r\n",
                srv->payload_540k, 552960);
        return;
    }
    if (strncmp(rbuf, "GET /large-300k ", 16) == 0) {
        srv->hits_large300k += 1;
        LeaveCriticalSection(&srv->lock);
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: public, max-age=60\r\n",
                srv->payload_300k, 307200);
        return;
    }
    if (strncmp(rbuf, "GET /short ", 11) == 0) {
        hit = ++srv->hits_short;
        LeaveCriticalSection(&srv->lock);
        _snprintf(small_body, sizeof(small_body) - 1, "short-%d", hit);
        small_body[sizeof(small_body) - 1] = '\0';
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: public, max-age=1\r\n",
                small_body, (int)strlen(small_body));
        return;
    }
    if (strncmp(rbuf, "GET /private ", 13) == 0) {
        hit = ++srv->hits_private;
        LeaveCriticalSection(&srv->lock);
        _snprintf(small_body, sizeof(small_body) - 1, "priv-%d", hit);
        small_body[sizeof(small_body) - 1] = '\0';
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: private, max-age=60\r\n",
                small_body, (int)strlen(small_body));
        return;
    }
    if (strncmp(rbuf, "GET /tls-asset.css ", 19) == 0) {
        srv->hits_tls += 1;
        LeaveCriticalSection(&srv->lock);
        hcache_send_resp(is_tls, sock, tls_conn,
                "Cache-Control: public, max-age=60\r\n",
                srv->payload_16k, 16384);
        return;
    }
    LeaveCriticalSection(&srv->lock);
    hcache_send_resp(is_tls, sock, tls_conn, NULL, "other", 5);
}

static DWORD WINAPI hcache_http_thread(LPVOID arg)
{
    HCacheServer *srv;
    SOCKET peer;
    srv = (HCacheServer *)arg;
    while (!srv->http_stopping) {
        peer = accept(srv->http_listen, NULL, NULL);
        if (peer == INVALID_SOCKET) break;
        hcache_serve_one(srv, 0, peer, NULL, srv->req_buf, (int)sizeof(srv->req_buf));
        shutdown(peer, SD_SEND);
        closesocket(peer);
    }
    return 0;
}

static DWORD WINAPI hcache_tls_thread(LPVOID arg)
{
    HCacheServer *srv;
    HANDLE conn;
    srv = (HCacheServer *)arg;
    while (!srv->tls_stopping) {
        conn = PTls_ServerAccept(srv->tls_listener, NULL, 0, NULL);
        if (conn == NULL) break;
        hcache_serve_one(srv, 1, INVALID_SOCKET, conn,
                srv->tls_req_buf, (int)sizeof(srv->tls_req_buf));
        PTls_Close(conn);
    }
    return 0;
}

static void hcache_delete_utf8(const char *path)
{
    WCHAR wp[260];
    if (path != NULL && MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 260) > 0) {
        DeleteFileW(wp);
    }
}

static void hcache_server_destroy(HCacheServer *srv)
{
    if (srv == NULL) return;
    srv->http_stopping = 1;
    if (srv->http_listen != INVALID_SOCKET) {
        closesocket(srv->http_listen);
        srv->http_listen = INVALID_SOCKET;
    }
    if (srv->http_thread != NULL) {
        WaitForSingleObject(srv->http_thread, INFINITE);
        CloseHandle(srv->http_thread);
    }
    srv->tls_stopping = 1;
    if (srv->tls_listener != NULL) {
        PTls_ServerClose(srv->tls_listener);
        srv->tls_listener = NULL;
    }
    if (srv->tls_thread != NULL) {
        WaitForSingleObject(srv->tls_thread, INFINITE);
        CloseHandle(srv->tls_thread);
    }
    if (srv->tls_id != NULL) {
        PTls_IdentityClose(srv->tls_id);
    }
    free(srv->payload_32k);
    free(srv->payload_300k);
    free(srv->payload_540k);
    free(srv->payload_16k);
    DeleteCriticalSection(&srv->lock);
    free(srv);
}

typedef struct HCacheObs {
    int complete;
    int status;
} HCacheObs;

static void hcache_obs_cb(const PHttpObserverEvent *ev, void *ud)
{
    HCacheObs *o = (HCacheObs *)ud;
    if (ev != NULL && o != NULL && ev->phase == PHTTP_PHASE_COMPLETE) {
        o->complete += 1;
        o->status = ev->status_code;
    }
}

static int hcache_check_uncached(const char *base_url, const char *path,
        const char **headers, int *hit_counter, int expected_len)
{
    char url[160];
    PHttpResponse *r1;
    PHttpResponse *r2;
    int ok;
    _snprintf(url, sizeof(url) - 1, "%s%s", base_url, path);
    url[sizeof(url) - 1] = '\0';
    r1 = PHttp_GetUrl(url, headers);
    r2 = PHttp_GetUrl(url, headers);
    ok = (r1 != NULL && r2 != NULL && r1->status_code == 200 &&
            r2->status_code == 200 && *hit_counter == 2 &&
            (expected_len <= 0 || (r1->body_len == expected_len && r2->body_len == expected_len)));
    PHttp_FreeResponse(r1);
    PHttp_FreeResponse(r2);
    return ok;
}

static DWORD hcache_large_commit_bytes(void)
{
    DWORD addr = 0x42000000UL;
    DWORD total = 0;
    MEMORY_BASIC_INFORMATION mbi;

    while (addr < 0x7E000000UL) {
        DWORD step;
        if (VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) == 0 ||
                mbi.RegionSize == 0) {
            step = 0x10000UL;
        } else {
            if (mbi.State == MEM_COMMIT) {
                total += (DWORD)mbi.RegionSize;
            }
            step = (DWORD)mbi.RegionSize;
        }
        if (step > 0x7E000000UL - addr) break;
        addr += step;
    }
    return total;
}

BOOL test1392_http_cache_contract(void)
{
    WSADATA wsa;
    int wsa_ok;
    HCacheServer *srv;
    struct sockaddr_in addr;
    int addr_len;
    char base[96];
    char url[160];
    char final_url[256];
    char cert_path[128];
    char key_path[128];
    DWORD tick;
    DWORD t0;
    DWORD http_cold_ms;
    DWORD http_warm_ms;
    DWORD tls_cold_ms;
    DWORD tls_warm_ms;
    DWORD commit_before;
    DWORD commit_after;
    DWORD commit_cleared;
    PHttpResponse *resp;
    PHttpObserver obs;
    HCacheObs hobs;
    const char *hdr_nocache[2];
    const char *hdr_auth[2];
    PHttpCookieJarOptions jopt;
    PHttpCookieJarHandle jar_a;
    PHttpCookieJarHandle jar_b;
    PHttpCookieContext cctx;
    int i;
    int base_port;
    int ok;

    g_hcache_error[0] = '\0';
    g_hcache_summary[0] = '\0';
    wsa_ok = 0;
    srv = NULL;
    resp = NULL;
    jar_a = NULL;
    jar_b = NULL;
    ok = 0;

    tick = GetTickCount();
    _snprintf(cert_path, sizeof(cert_path) - 1, "\\Temp\\hcache-cert-%lu.pem", (unsigned long)tick);
    cert_path[sizeof(cert_path) - 1] = '\0';
    _snprintf(key_path, sizeof(key_path) - 1, "\\Temp\\hcache-key-%lu.pem", (unsigned long)tick);
    key_path[sizeof(key_path) - 1] = '\0';

    HCACHE_CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0, "WSAStartup failed");
    wsa_ok = 1;
    HCACHE_CHECK(PHttp_Init(), "PHttp_Init failed");
    PHttp_SetInsecure(FALSE);

    srv = (HCacheServer *)calloc(1, sizeof(*srv));
    HCACHE_CHECK(srv != NULL, "alloc server failed");
    InitializeCriticalSection(&srv->lock);
    srv->http_listen = INVALID_SOCKET;
    srv->payload_32k = (char *)malloc(32769);
    srv->payload_300k = (char *)malloc(307201);
    srv->payload_540k = (char *)malloc(552961);
    srv->payload_16k = (char *)malloc(16385);
    HCACHE_CHECK(srv->payload_32k && srv->payload_300k && srv->payload_540k && srv->payload_16k, "alloc payloads failed");
    memset(srv->payload_32k, 'A', 32768); srv->payload_32k[32768] = '\0';
    memset(srv->payload_300k, 'B', 307200); srv->payload_300k[307200] = '\0';
    memset(srv->payload_540k, 'D', 552960); srv->payload_540k[552960] = '\0';
    memset(srv->payload_16k, 'C', 16384); srv->payload_16k[16384] = '\0';

    srv->http_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    HCACHE_CHECK(srv->http_listen != INVALID_SOCKET, "socket failed");
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    addr_len = (int)sizeof(addr);
    HCACHE_CHECK(bind(srv->http_listen, (struct sockaddr *)&addr, addr_len) == 0 &&
            getsockname(srv->http_listen, (struct sockaddr *)&addr, &addr_len) == 0 &&
            listen(srv->http_listen, 8) == 0, "listen failed");
    srv->http_port = ntohs(addr.sin_port);
    srv->http_thread = CreateThread(NULL, 0, hcache_http_thread, srv, 0, NULL);
    HCACHE_CHECK(srv->http_thread != NULL, "http thread failed");
    _snprintf(base, sizeof(base) - 1, "http://127.0.0.1:%u", (unsigned int)srv->http_port);
    base[sizeof(base) - 1] = '\0';

    /* 1. HTTP public max-age=60: cold miss then 5 warm hits + Observer + FinalUrl */
    _snprintf(url, sizeof(url) - 1, "%s/static.js", base);
    url[sizeof(url) - 1] = '\0';
    memset(&obs, 0, sizeof(obs));
    obs.size = sizeof(obs); obs.version = PHTTP_OBSERVER_VERSION;
    obs.callback = hcache_obs_cb; obs.user_data = &hobs;

    memset(&hobs, 0, sizeof(hobs));
    t0 = GetTickCount();
    resp = PHttp_GetUrlEx2(url, NULL, NULL, NULL, &obs);
    http_cold_ms = GetTickCount() - t0;
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && resp->body_len == 32768 &&
            srv->hits_static == 1 && hobs.complete == 1 && hobs.status == 200 &&
            PHttp_ResponseGetFinalUrl(resp, final_url, (int)sizeof(final_url)) == 0 &&
            strcmp(final_url, url) == 0, "HTTP cold static.js failed");
    PHttp_FreeResponse(resp); resp = NULL;

    t0 = GetTickCount();
    for (i = 0; i < 5; ++i) {
        memset(&hobs, 0, sizeof(hobs));
        resp = PHttp_GetUrlEx2(url, NULL, NULL, NULL, &obs);
        HCACHE_CHECK(resp != NULL && resp->status_code == 200 && resp->body_len == 32768 &&
                memcmp(resp->body, srv->payload_32k, 32768) == 0 &&
                srv->hits_static == 1 && hobs.complete == 1 && hobs.status == 200 &&
                PHttp_ResponseGetFinalUrl(resp, final_url, (int)sizeof(final_url)) == 0 &&
                strcmp(final_url, url) == 0, "HTTP warm cache hit failed");
        PHttp_FreeResponse(resp); resp = NULL;
    }
    http_warm_ms = GetTickCount() - t0;

    /* 2. Request no-cache bypass & POST invalidation */
    hdr_nocache[0] = "Cache-Control: no-cache";
    hdr_nocache[1] = NULL;
    resp = PHttp_GetUrl(url, hdr_nocache);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_static == 2,
            "Request no-cache bypass failed");
    PHttp_FreeResponse(resp); resp = NULL;

    resp = PHttp_PostUrl(url, NULL, "x=1", 3);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200, "POST invalidation call failed");
    PHttp_FreeResponse(resp); resp = NULL;
    resp = PHttp_GetUrl(url, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_static == 3,
            "POST did not invalidate cached GET");
    PHttp_FreeResponse(resp); resp = NULL;

    /* 3. Fail-closed non-cacheable responses */
    hdr_auth[0] = "Authorization: Bearer secret";
    hdr_auth[1] = NULL;
    HCACHE_CHECK(hcache_check_uncached(base, "/no-store", NULL, &srv->hits_nostore, 0),
            "no-store must not cache");
    HCACHE_CHECK(hcache_check_uncached(base, "/no-cache", NULL, &srv->hits_nocache, 0),
            "no-cache must not cache");
    HCACHE_CHECK(hcache_check_uncached(base, "/zero-age", NULL, &srv->hits_zero, 0),
            "max-age=0 must not cache");
    HCACHE_CHECK(hcache_check_uncached(base, "/with-cookie", NULL, &srv->hits_cookie, 0),
            "Set-Cookie response must not cache");
    HCACHE_CHECK(hcache_check_uncached(base, "/vary-cookie", NULL, &srv->hits_vary_cookie, 0),
            "Vary: Cookie response must not cache");
    HCACHE_CHECK(hcache_check_uncached(base, "/vary-star", NULL, &srv->hits_vary_star, 0),
            "Vary: * response must not cache");
    HCACHE_CHECK(hcache_check_uncached(base, "/auth", hdr_auth, &srv->hits_auth, 0),
            "Authorization request must not cache");
    HCACHE_CHECK(hcache_check_uncached(base, "/oversize", NULL, &srv->hits_oversize, 552960),
            "Oversize >512KiB response must not cache");

    /* 4. TTL expiry */
    _snprintf(url, sizeof(url) - 1, "%s/short", base);
    url[sizeof(url) - 1] = '\0';
    resp = PHttp_GetUrl(url, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_short == 1,
            "short cold failed");
    PHttp_FreeResponse(resp); resp = NULL;
    resp = PHttp_GetUrl(url, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_short == 1,
            "short warm hit failed");
    PHttp_FreeResponse(resp); resp = NULL;
    Sleep(1200);
    resp = PHttp_GetUrl(url, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_short == 2,
            "short TTL expiry refresh failed");
    PHttp_FreeResponse(resp); resp = NULL;

    /* 5. Private cache isolation across cookie jars + CookieJarClear */
    memset(&jopt, 0, sizeof(jopt));
    jopt.size = sizeof(jopt); jopt.version = 1;
    HCACHE_CHECK(PHttp_CookieJarCreate(&jopt, &jar_a) == PHTTP_COOKIE_OK &&
            PHttp_CookieJarCreate(&jopt, &jar_b) == PHTTP_COOKIE_OK,
            "CookieJarCreate failed");
    _snprintf(url, sizeof(url) - 1, "%s/private", base);
    url[sizeof(url) - 1] = '\0';
    memset(&cctx, 0, sizeof(cctx));
    cctx.size = sizeof(cctx); cctx.version = 1;
    cctx.url = url; cctx.site_url = url; cctx.now = 1700000000I64;
    cctx.top_level_navigation = 1; cctx.safe_method = 1;

    resp = PHttp_GetSessionUrl(jar_a, &cctx, NULL, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_private == 1 &&
            strcmp(resp->body, "priv-1") == 0, "private jar_a cold failed");
    PHttp_FreeResponse(resp); resp = NULL;
    resp = PHttp_GetSessionUrl(jar_a, &cctx, NULL, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_private == 1 &&
            strcmp(resp->body, "priv-1") == 0, "private jar_a warm hit failed");
    PHttp_FreeResponse(resp); resp = NULL;
    resp = PHttp_GetSessionUrl(jar_b, &cctx, NULL, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_private == 2 &&
            strcmp(resp->body, "priv-2") == 0, "private jar_b isolation failed");
    PHttp_FreeResponse(resp); resp = NULL;
    HCACHE_CHECK(PHttp_CookieJarClear(jar_a) == PHTTP_COOKIE_OK, "CookieJarClear failed");
    resp = PHttp_GetSessionUrl(jar_a, &cctx, NULL, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_private == 3 &&
            strcmp(resp->body, "priv-3") == 0, "CookieJarClear did not evict private cache");
    PHttp_FreeResponse(resp); resp = NULL;

    /* 6. HTTPS TLS public max-age=60: cold handshake vs 5 warm zero-network hits */
    srv->tls_id = PTls_IdentityLoadOrCreate(cert_path, key_path);
    HCACHE_CHECK(srv->tls_id != NULL, "PTls_IdentityLoadOrCreate failed");
    base_port = (int)(GetTickCount() % 800);
    for (i = 0; i < 24; ++i) {
        int cand_port = 19443 + ((base_port + i * 29) % 800);
        srv->tls_listener = PTls_ServerListen(srv->tls_id, cand_port, 0, 12000);
        if (srv->tls_listener != NULL) {
            srv->tls_port = cand_port;
            break;
        }
    }
    HCACHE_CHECK(srv->tls_listener != NULL, "PTls_ServerListen failed");
    srv->tls_thread = CreateThread(NULL, 0, hcache_tls_thread, srv, 0, NULL);
    HCACHE_CHECK(srv->tls_thread != NULL, "tls thread failed");

    _snprintf(url, sizeof(url) - 1, "https://127.0.0.1:%d/tls-asset.css", srv->tls_port);
    url[sizeof(url) - 1] = '\0';
    PHttp_SetInsecure(TRUE);
    t0 = GetTickCount();
    resp = PHttp_GetUrl(url, NULL);
    tls_cold_ms = GetTickCount() - t0;
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && resp->body_len == 16384 &&
            memcmp(resp->body, srv->payload_16k, 16384) == 0 && srv->hits_tls == 1,
            "HTTPS cold tls-asset.css failed");
    PHttp_FreeResponse(resp); resp = NULL;

    t0 = GetTickCount();
    for (i = 0; i < 5; ++i) {
        resp = PHttp_GetUrl(url, NULL);
        HCACHE_CHECK(resp != NULL && resp->status_code == 200 && resp->body_len == 16384 &&
                memcmp(resp->body, srv->payload_16k, 16384) == 0 && srv->hits_tls == 1,
                "HTTPS warm cache hit failed");
        PHttp_FreeResponse(resp); resp = NULL;
    }
    tls_warm_ms = GetTickCount() - t0;

    PHttp_SetInsecure(FALSE);
    PHttp_SetInsecure(TRUE);
    resp = PHttp_GetUrl(url, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_tls == 2,
            "PHttp_SetInsecure toggle did not clear cache");
    PHttp_FreeResponse(resp); resp = NULL;
    PHttp_SetInsecure(FALSE);

    /* Public HTTPS gunzip path: small fallback, multi-chunk, member reset,
     * and independently corrupt CRC/ISIZE trailers must fail closed. */
    PHttp_SetInsecure(TRUE);
    for (i = 0; i < 5; i++) {
        static const char *paths[] = {"small", "large", "concat", "badcrc", "badsize"};
        int j;
        int expected = i == 0 ? 31 : (i == 2 ? 40032 : 40001);
        _snprintf(url, sizeof(url) - 1, "https://127.0.0.1:%d/gzip-%s",
                srv->tls_port, paths[i]);
        resp = PHttp_GetUrl(url, NULL);
        HCACHE_CHECK(resp != NULL, "gzip response allocation failed");
        if (i >= 3) {
            HCACHE_CHECK(resp->error_msg[0] != '\0' && resp->body_len == 0,
                    "gzip corrupted CRC/ISIZE accepted");
        } else {
            HCACHE_CHECK(resp->error_msg[0] == '\0' && resp->body_len == expected,
                    "gzip small/large/concatenated length failed");
            for (j = 0; j < expected; j++) {
                HCACHE_CHECK((unsigned char) resp->body[j] ==
                        (unsigned char) ((j >= 40001 ? j - 40001 : j) % 251),
                        "gzip decoded byte parity failed");
            }
        }
        PHttp_FreeResponse(resp); resp = NULL;
    }
    PHttp_SetInsecure(FALSE);

    /* 7. 0x42000000+ large-memory backing & 512KiB entry cap + MEM_DECOMMIT */
    commit_before = hcache_large_commit_bytes();
    _snprintf(url, sizeof(url) - 1, "%s/large-300k", base);
    url[sizeof(url) - 1] = '\0';
    resp = PHttp_GetUrl(url, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && resp->body_len == 307200 &&
            memcmp(resp->body, srv->payload_300k, 307200) == 0 && srv->hits_large300k == 1,
            "large-300k cold failed");
    PHttp_FreeResponse(resp); resp = NULL;
    resp = PHttp_GetUrl(url, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && resp->body_len == 307200 &&
            memcmp(resp->body, srv->payload_300k, 307200) == 0 && srv->hits_large300k == 1,
            "large-300k warm hit failed");
    PHttp_FreeResponse(resp); resp = NULL;
    commit_after = hcache_large_commit_bytes();
#ifdef _WIN32_WCE
    HCACHE_CHECK(commit_after >= commit_before + (300UL * 1024UL),
            "HTTP 300KiB cache entry not committed in 0x42000000+");
#endif
    PHttp_TrimCaches();
    commit_cleared = hcache_large_commit_bytes();
#ifdef _WIN32_WCE
    HCACHE_CHECK(commit_cleared <= commit_before,
            "PHttp_TrimCaches did not MEM_DECOMMIT 0x42000000+ pages");
#else
    (void)commit_cleared;
    resp = PHttp_GetUrl(url, NULL);
    HCACHE_CHECK(resp != NULL && resp->status_code == 200 && srv->hits_large300k == 2,
            "PHttp_TrimCaches did not evict 300KiB entry");
    PHttp_FreeResponse(resp); resp = NULL;
#endif

    _snprintf(g_hcache_summary, sizeof(g_hcache_summary) - 1,
            "HTTP cache OK (HTTP %lums/5x=%lums; HTTPS %lums/5x=%lums; 0x42000000+ 300K=+%luK->0K).",
            (unsigned long)http_cold_ms, (unsigned long)http_warm_ms,
            (unsigned long)tls_cold_ms, (unsigned long)tls_warm_ms,
            (unsigned long)((commit_after - commit_before) / 1024UL));
    g_hcache_summary[sizeof(g_hcache_summary) - 1] = '\0';
    ok = 1;

done:
    PHttp_SetInsecure(FALSE);
    if (resp != NULL) PHttp_FreeResponse(resp);
    if (jar_a != NULL) PHttp_CookieJarClose(&jar_a);
    if (jar_b != NULL) PHttp_CookieJarClose(&jar_b);
    hcache_server_destroy(srv);
    if (wsa_ok) WSACleanup();
    hcache_delete_utf8(cert_path);
    hcache_delete_utf8(key_path);
    return ok ? TRUE : FALSE;
}

const char *test1392_http_cache_last_error(void) { return g_hcache_error; }
const char *test1392_http_cache_summary(void) { return g_hcache_summary; }
