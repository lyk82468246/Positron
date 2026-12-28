/* Offline public-ABI consumer: socket fixtures and assertions only. */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "positron_http.h"
#include "positron_tls.h"

static const char json_body[] = "{\"message\":\"hello\"}";
static const char* frames[] = { "data: {\"delta\":\"he\"}\n\n",
    "data: {\"delta\":\"llo\"}\n\n", "data: [DONE]\n\n" };
static char request_error[256];
typedef struct request_fixture {
    SOCKET listener;
    HANDLE server;
    HANDLE release;
    HANDLE seen;
    HANDLE delivered;
    HANDLE request;
    unsigned short port;
    const char* method;
    int mode;
    int error;
    int rc;
    int callbacks;
    int headers;
    unsigned long used;
    char body[512];
} request_fixture;
static int request_send(SOCKET peer, const char* text)
{
    int bytes;
    int rc;
    bytes = (int)strlen(text);
    while (bytes > 0) {
        rc = send(peer, text, bytes, 0);
        if (rc <= 0) { return 0; }
        text += rc; bytes -= rc;
    }
    return 1;
}
static DWORD WINAPI request_server(LPVOID data)
{
    request_fixture* f;
    SOCKET peer;
    char wire[12288];
    char line[256];
    char* end;
    char* length;
    char* ua;
    int used;
    int bytes;
    int wanted;
    int hop;
    int i;
    DWORD timeout;
    f = (request_fixture*)data;
    for (hop = 0; hop < ((f->mode == 7 || f->mode == 8 || f->mode == 12) ? 2 : 1); hop++) {
        peer = accept(f->listener, NULL, NULL);
        if (peer == INVALID_SOCKET) { f->error = 1; return 0; }
        timeout = 5000;
        setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
        used = 0; wire[0] = '\0'; end = NULL; wanted = 0;
        while (used < (int)sizeof(wire) - 1) {
            bytes = recv(peer, wire + used, (int)sizeof(wire) - used - 1, 0);
            if (bytes <= 0) { break; }
            used += bytes; wire[used] = '\0';
            end = strstr(wire, "\r\n\r\n");
            if (end != NULL) {
                length = strstr(wire, "\r\nContent-Length: ");
                wanted = length == NULL ? 0 : atoi(length + 18);
                if (used >= (int)(end + 4 - wire) + wanted) { break; }
            }
        }
        _snprintf(line, sizeof(line), "%s /%s HTTP/1.1\r\n",
                hop != 0 && f->mode == 8 ? "GET" : f->method, hop == 0 ? "start" : "final");
        if (end == NULL || strncmp(wire, line, strlen(line)) != 0) { f->error = 2; }
        _snprintf(line, sizeof(line), "\r\nHost: 127.0.0.1:%u\r\n", f->port);
        if (strstr(wire, line) == NULL) { f->error = 3; }
        if (strcmp(f->method, "HEAD") != 0 && strcmp(f->method, "GET") != 0 &&
                f->mode != 18 && !(hop != 0 && f->mode == 8)) {
            if (wanted != (int)strlen(json_body) || end == NULL ||
                    memcmp(end + 4, json_body, strlen(json_body)) != 0 ||
                    strstr(wire, "\r\nContent-Type: application/json\r\n") == NULL) { f->error = 4; }
        } else if (wanted != 0 || (hop != 0 && strstr(wire, "\r\nContent-Type:") != NULL)) { f->error = 5; }
        ua = strstr(wire, f->mode == 19 ? "\r\nUser-Agent: " PHTTP_DEFAULT_USER_AGENT "\r\n" :
                "\r\nUser-Agent: ChatBox-fixture\r\n");
        if (ua == NULL || strstr(ua + 2, "\r\nUser-Agent:") != NULL) { f->error = 6; }
        if (f->mode == 1 && strstr(wire, "\r\nAuthorization: Bearer fixture\r\n") == NULL) { f->error = 7; }
        if (hop == 0 && (f->mode >= 7 && f->mode <= 12)) {
            if (f->mode == 10 || f->mode == 11) {
                _snprintf(line, sizeof(line), "HTTP/1.1 307 Temporary Redirect\r\nLocation: http://localhost:%u/final\r\nContent-Length: 0\r\n\r\n", f->port);
            } else {
                _snprintf(line, sizeof(line), "HTTP/1.1 %d Redirect\r\nLocation: /final\r\nContent-Length: 0\r\n\r\n",
                        f->mode == 7 ? 307 : f->mode == 8 ? 303 : f->mode == 12 ? 308 : 302);
            }
            request_send(peer, line);
        } else if (f->mode == 20) {
            request_send(peer, "HTTP/1.1 302 Found\r\nContent-Length: 0\r\n\r\n");
        } else if (f->mode == 16 || f->mode == 17) {
            _snprintf(line, sizeof(line), "HTTP/1.1 %d No Body\r\nContent-Length: 1234\r\nContent-Encoding: gzip\r\n\r\n",
                    f->mode == 16 ? 204 : 304);
            request_send(peer, line);
        } else if (f->mode == 5) {
            request_send(peer, "HTTP/1.1 200 OK\r\nContent-Length: 1234\r\n\r\n");
        } else if (f->mode == 6) {
            request_send(peer, "HTTP/1.1 429 Too Many Requests\r\nContent-Type: application/json\r\nContent-Length: 17\r\n\r\n{\"error\":\"quota\"}");
        } else if (f->mode == 1 || f->mode == 13 || f->mode == 14) {
            request_send(peer, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n\r\n");
            for (i = 0; i < 3; i++) {
                _snprintf(line, sizeof(line), "%x\r\n%s\r\n", (unsigned int)strlen(frames[i]), frames[i]);
                request_send(peer, line);
                /* Require sink delivery before sending the next chunk/EOF. */
                if (f->mode == 1 && WaitForSingleObject(f->delivered, 2000) != WAIT_OBJECT_0) { f->error = 8; break; }
                if (f->mode == 13 || f->mode == 14) { WaitForSingleObject(f->release, 5000); break; }
                Sleep(60);
            }
            request_send(peer, "0\r\n\r\n");
        } else { request_send(peer, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"); }
        closesocket(peer);
    }
    return 0;
}
static int request_sink(void* data, const unsigned char* block, unsigned long bytes,
        __int64 received, __int64 total)
{
    request_fixture* f;
    f = (request_fixture*)data;
    (void)total;
    if (f->used + bytes >= sizeof(f->body) || received != f->used + bytes) { return 1; }
    memcpy(f->body + f->used, block, bytes); f->used += bytes; f->body[f->used] = '\0';
    f->callbacks++; SetEvent(f->seen); SetEvent(f->delivered);
    return 0;
}
static int request_headers(void* data, const PHttpStreamResult* result,
        const char* headers, unsigned long bytes)
{
    request_fixture* f;
    f = (request_fixture*)data; f->headers++;
    return result->received != 0 || headers == NULL || bytes == 0;
}
static DWORD WINAPI request_execute(LPVOID data)
{
    request_fixture* f;
    f = (request_fixture*)data; f->rc = PHttp_StreamExecute(f->request); return 0;
}
static void request_stop(request_fixture* f)
{
    if (f->release != NULL) { SetEvent(f->release); }
    if (f->listener != INVALID_SOCKET) { closesocket(f->listener); f->listener = INVALID_SOCKET; }
    if (f->server != NULL) { WaitForSingleObject(f->server, INFINITE); CloseHandle(f->server); }
    PHttp_StreamClose(f->request);
    if (f->release != NULL) { CloseHandle(f->release); }
    if (f->seen != NULL) { CloseHandle(f->seen); }
    if (f->delivered != NULL) { CloseHandle(f->delivered); }
    memset(f, 0, sizeof(*f)); f->listener = INVALID_SOCKET;
}
static int request_start(request_fixture* f, int mode, const char* method)
{
    struct sockaddr_in address;
    int bytes;
    f->mode = mode; f->method = method;
    f->release = CreateEvent(NULL, TRUE, FALSE, NULL);
    f->seen = CreateEvent(NULL, TRUE, FALSE, NULL);
    f->delivered = CreateEvent(NULL, FALSE, FALSE, NULL);
    f->listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (f->listener == INVALID_SOCKET || f->release == NULL || f->seen == NULL || f->delivered == NULL) { return 0; }
    memset(&address, 0, sizeof(address)); address.sin_family = AF_INET;
    address.sin_addr.s_addr = inet_addr("127.0.0.1"); bytes = sizeof(address);
    if (bind(f->listener, (struct sockaddr*)&address, sizeof(address)) != 0 ||
            getsockname(f->listener, (struct sockaddr*)&address, &bytes) != 0 || listen(f->listener, 2) != 0) { return 0; }
    f->port = ntohs(address.sin_port);
    f->server = CreateThread(NULL, 0, request_server, f, 0, NULL);
    return f->server != NULL;
}
static void request_options(PHttpStreamRequestOptions* req, PHttpStreamOptions* options, request_fixture* f)
{
    memset(req, 0, sizeof(*req)); req->size = sizeof(*req); req->version = PHTTP_STREAM_REQUEST_VERSION;
    req->method = "POST"; req->url = "http://127.0.0.1/start";
    req->body = json_body; req->body_bytes = (unsigned long)strlen(json_body);
    memset(options, 0, sizeof(*options)); options->size = sizeof(*options); options->version = PHTTP_STREAM_VERSION;
    options->timeout_ms = 5000; options->body_limit = 512; options->sink = request_sink;
    options->headers = request_headers; options->user_data = f;
}
#define REQUEST_CHECK(c, message) do { if (!(c)) { \
    _snprintf(request_error, sizeof(request_error), "%s line=%d mode=%d rc=%d server=%d", \
    message, __LINE__, mode, f.rc, f.error); goto done; } } while (0)
BOOL test1398_http_stream_request_contract(void)
{
    request_fixture f;
    PHttpStreamRequestOptions req;
    PHttpStreamOptions options;
    PHttpStreamResult result;
    PTlsTransportOptions tls;
    HANDLE worker;
    HANDLE unchanged;
    HANDLE connection;
    char url[256];
    char copied[64];
    char assembled[256];
    char field[64];
    char* maximum_body;
    const char* headers[4];
    const char* forbidden[] = { "Content-Length: 1", "Host: evil", "Transfer-Encoding: chunked",
        "Connection: close", "Accept-Encoding: gzip", "Proxy-Authorization: secret",
        "X-Test: bad\r\nInjected: yes", "X-Test: \xff", "X-Test: \tbad" };
    int mode;
    int i;
    int error;
    int ok;
    DWORD started;
    memset(&f, 0, sizeof(f)); f.listener = INVALID_SOCKET; worker = NULL; maximum_body = NULL; mode = 0; ok = 0;
    request_error[0] = '\0';
    REQUEST_CHECK(PHttp_Init(), "initialize");
    for (i = 0; i < 18; i++) {
        request_options(&req, &options, &f); unchanged = (HANDLE)123;
        if (i == 0) { req.method = "post"; }
        if (i == 1) { req.method = "GET"; }
        if (i == 2) { req.method = "HEAD"; }
        if (i == 3) { req.body_bytes = 262145UL; }
        if (i == 4) { req.body = NULL; }
        if (i == 5) { req.size--; }
        if (i == 6) { req.version++; }
        if (i == 7) { options.timeout_ms = 0; }
        if (i == 8) { options.timeout_ms = 300001UL; }
        if (i >= 9) { headers[0] = forbidden[i - 9]; headers[1] = NULL; req.headers = headers; }
        REQUEST_CHECK(PHttp_StreamCreateRequest(&req, &options, &unchanged) ==
                (i == 3 ? PHTTP_STREAM_LIMIT : PHTTP_STREAM_ARGUMENT) && unchanged == (HANDLE)123, "fail-closed arguments");
    }
    request_options(&req, &options, &f); options.timeout_ms = 300000UL;
    maximum_body = (char*)calloc(1, PHTTP_STREAM_REQUEST_BODY_MAX_BYTES);
    REQUEST_CHECK(maximum_body != NULL, "maximum body allocation");
    req.body = maximum_body; req.body_bytes = PHTTP_STREAM_REQUEST_BODY_MAX_BYTES;
    REQUEST_CHECK(PHttp_StreamCreateRequest(&req, &options, &f.request) == 0, "300s creation");
    free(maximum_body); maximum_body = NULL;
    request_stop(&f); unchanged = (HANDLE)123;
    options.timeout_ms = 120001UL;
    REQUEST_CHECK(PHttp_StreamCreateGet(req.url, NULL, &options, &unchanged) == PHTTP_STREAM_ARGUMENT && unchanged == (HANDLE)123, "legacy timeout unchanged");
    memset(&tls, 0, sizeof(tls)); tls.size = sizeof(tls); tls.version = PTLS_TRANSPORT_VERSION;
    tls.timeout_ms = 120001UL;
    connection = PTls_TransportOpenEx("127.0.0.1", 1, &tls, NULL, &error);
    REQUEST_CHECK(connection == NULL && error == PTLS_TRANSPORT_ARGUMENT, "TLS v1 timeout unchanged");
    tls.version = PTLS_TRANSPORT_VERSION_2; tls.timeout_ms = 300001UL;
    connection = PTls_TransportOpenEx("127.0.0.1", 1, &tls, NULL, &error);
    REQUEST_CHECK(connection == NULL && error == PTLS_TRANSPORT_ARGUMENT, "TLS v2 timeout limit");
    strcpy(assembled, frames[0]); strcat(assembled, frames[1]); strcat(assembled, frames[2]);
    for (mode = 1; mode <= 20; mode++) {
        REQUEST_CHECK(request_start(&f, mode, mode == 2 ? "PUT" : mode == 3 ? "DELETE" :
                mode == 4 ? "PATCH" : mode == 5 ? "HEAD" : mode == 15 ? "GET" : "POST"), "fixture start");
        request_options(&req, &options, &f); req.method = f.method;
        _snprintf(url, sizeof(url), "http://127.0.0.1:%u/start", f.port); req.url = url;
        headers[0] = "Content-Type: application/json"; headers[1] = "User-Agent: ChatBox-fixture";
        headers[2] = mode == 11 ? "x-api-key: fixture" : "Authorization: Bearer fixture"; headers[3] = NULL;
        req.headers = headers; strcpy(copied, json_body); req.body = copied;
        if (mode == 5) { req.body = NULL; req.body_bytes = 0; options.body_limit = 1; }
        if (mode == 15 || mode == 18) { req.body = NULL; req.body_bytes = 0; }
        if (mode == 16 || mode == 17) { options.body_limit = 1; }
        if (mode == 19) { headers[1] = "Authorization: Bearer fixture"; headers[2] = NULL; }
        if (mode == 1) { options.timeout_ms = PHTTP_STREAM_REQUEST_TIMEOUT_MAX_MS; }
        if (mode == 14) { options.timeout_ms = 200; }
        REQUEST_CHECK(PHttp_StreamCreateRequest(&req, &options, &f.request) == 0, "create request");
        memset(copied, 'x', strlen(copied)); /* DLL must own a copy. */
        if (mode == 13) {
            worker = CreateThread(NULL, 0, request_execute, &f, 0, NULL);
            REQUEST_CHECK(worker != NULL && WaitForSingleObject(f.seen, 3000) == WAIT_OBJECT_0, "first SSE chunk");
            started = GetTickCount();
            REQUEST_CHECK(PHttp_StreamCancel(f.request) == 0 && WaitForSingleObject(worker, 1400) == WAIT_OBJECT_0 &&
                    GetTickCount() - started < 1500, "prompt cross-thread cancel");
            CloseHandle(worker); worker = NULL;
        } else { f.rc = mode == 2 ? PHttp_StreamGet(f.request) : PHttp_StreamExecute(f.request); }
        REQUEST_CHECK(f.rc == (mode == 9 || mode == 10 || mode == 11 || mode == 20 ? PHTTP_STREAM_UNSUPPORTED :
                mode == 13 ? PHTTP_STREAM_CANCELLED : mode == 14 ? PHTTP_STREAM_TIMEOUT : PHTTP_STREAM_OK), "execute result");
        memset(&result, 0, sizeof(result)); result.size = sizeof(result); result.version = PHTTP_STREAM_VERSION;
        REQUEST_CHECK(PHttp_StreamGetResult(f.request, &result) == 0 && result.received == f.used && result.result == f.rc, "result query");
        if (mode == 1) {
            REQUEST_CHECK(strcmp(f.body, assembled) == 0 && f.callbacks >= 3 && result.status_code == 200 &&
                    strstr(result.content_type, "text/event-stream") != NULL, "incremental SSE");
            REQUEST_CHECK(PHttp_StreamGetHeader(f.request, "Content-Type", 0, field, sizeof(field)) == 0 &&
                    strcmp(field, "text/event-stream") == 0, "header query");
        }
        if (mode == 5) { REQUEST_CHECK(result.received == 0 && result.total == 1234 && f.headers == 1, "HEAD no body"); }
        if (mode == 16 || mode == 17) { REQUEST_CHECK(result.received == 0 && result.total == 1234 && f.headers == 1, "no-body status"); }
        if (mode == 6) { REQUEST_CHECK(result.status_code == 429 && strcmp(f.body, "{\"error\":\"quota\"}") == 0, "error body"); }
        if (mode == 7 || mode == 8 || mode == 12) { REQUEST_CHECK(result.redirect_hop == 1 && strcmp(f.body, "ok") == 0, "redirect replay"); }
        if (mode == 9 || mode == 10 || mode == 11) { REQUEST_CHECK(result.redirect_hop == 0 && f.used == 0 && f.headers == 0, "redirect fails before leak"); }
        SetEvent(f.release);
        REQUEST_CHECK(WaitForSingleObject(f.server, 5000) == WAIT_OBJECT_0 && f.error == 0, "wire assertions");
        if (f.rc == 0) { REQUEST_CHECK(f.headers == 1 && PHttp_StreamExecute(f.request) == PHTTP_STREAM_STATE, "one-shot final headers"); }
        request_stop(&f);
    }
    ok = 1;
done:
    if (worker != NULL) { PHttp_StreamCancel(f.request); SetEvent(f.release); WaitForSingleObject(worker, INFINITE); CloseHandle(worker); }
    free(maximum_body); request_stop(&f); return ok;
}
const char* test1398_http_stream_request_last_error(void) { return request_error; }
