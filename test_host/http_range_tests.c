/* Offline public-ABI consumer: HTTP Range/206 + Media streaming fixtures and assertions only. */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "positron_http.h"
#include "positron_media.h"

static char g_range_error[512];

static int range_send_all(SOCKET peer, const void *buf, int bytes)
{
    const char *p;
    int rc;

    p = (const char *)buf;
    while (bytes > 0) {
        rc = send(peer, p, bytes, 0);
        if (rc <= 0) {
            return 0;
        }
        p += rc;
        bytes -= rc;
    }
    return 1;
}

static int range_send_text(SOCKET peer, const char *text)
{
    return range_send_all(peer, text, (int)strlen(text));
}

typedef struct range_fixture {
    SOCKET listener;
    HANDLE server;
    HANDLE release;
    HANDLE seen;
    HANDLE request;
    unsigned short port;
    int mode;
    int error;
    int rc;
    int headers_called;
    int header_parse_ok;
    PHttpRangeInfo header_range_info;
    unsigned long used;
    unsigned char body[1024];
    unsigned char payload[512];
} range_fixture;

static DWORD WINAPI range_server_thread(LPVOID data)
{
    range_fixture *f;
    SOCKET peer;
    char wire[4096];
    char hdr[512];
    int used;
    int bytes;
    int hop;
    int hops;
    DWORD timeout;

    f = (range_fixture *)data;
    hops = (f->mode == 5 || f->mode == 6) ? 2 : 1;
    for (hop = 0; hop < hops; hop++) {
        peer = accept(f->listener, NULL, NULL);
        if (peer == INVALID_SOCKET) {
            f->error = 1;
            return 0;
        }
        timeout = 5000;
        setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
        used = 0;
        wire[0] = '\0';
        while (used < (int)sizeof(wire) - 1) {
            bytes = recv(peer, wire + used, (int)sizeof(wire) - 1 - used, 0);
            if (bytes <= 0) {
                break;
            }
            used += bytes;
            wire[used] = '\0';
            if (strstr(wire, "\r\n\r\n") != NULL) {
                break;
            }
        }
        if (strstr(wire, "\r\nRange: bytes=") == NULL) {
            f->error = 2;
        }
        if (f->mode == 1) {
            if (strstr(wire, "\r\nRange: bytes=0-63\r\n") == NULL) { f->error = 3; }
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Accept-Ranges: bytes\r\n"
                    "Content-Range: bytes 0-63/512\r\n"
                    "Content-Length: 64\r\n\r\n");
            range_send_all(peer, f->payload, 64);
        } else if (f->mode == 2) {
            if (strstr(wire, "\r\nRange: bytes=128-255\r\n") == NULL) { f->error = 4; }
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Accept-Ranges: bytes\r\n"
                    "Content-Range: bytes 128-255/512\r\n"
                    "Content-Length: 128\r\n\r\n");
            range_send_all(peer, f->payload + 128, 128);
        } else if (f->mode == 3) {
            if (strstr(wire, "\r\nRange: bytes=400-\r\n") == NULL) { f->error = 5; }
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Accept-Ranges: bytes\r\n"
                    "Content-Range: bytes 400-511/512\r\n"
                    "Content-Length: 112\r\n\r\n");
            range_send_all(peer, f->payload + 400, 112);
        } else if (f->mode == 4) {
            if (strstr(wire, "\r\nRange: bytes=10-19\r\n") == NULL) { f->error = 6; }
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Content-Range: bytes 10-19/*\r\n"
                    "Content-Length: 10\r\n\r\n");
            range_send_all(peer, f->payload + 10, 10);
        } else if (f->mode == 5 || f->mode == 6) {
            if (hop == 0) {
                if (strstr(wire, "\r\nRange: bytes=32-63\r\n") == NULL) { f->error = 7; }
                _snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %d Redirect\r\nLocation: /final\r\nContent-Length: 0\r\n\r\n",
                        f->mode == 5 ? 302 : 307);
                range_send_text(peer, hdr);
            } else {
                if (strstr(wire, "GET /final HTTP/1.1\r\n") == NULL ||
                        strstr(wire, "\r\nRange: bytes=32-63\r\n") == NULL) { f->error = 8; }
                range_send_text(peer,
                        "HTTP/1.1 206 Partial Content\r\n"
                        "Accept-Ranges: bytes\r\n"
                        "Content-Range: bytes 32-63/512\r\n"
                        "Content-Length: 32\r\n\r\n");
                range_send_all(peer, f->payload + 32, 32);
            }
        } else if (f->mode == 7) {
            /* Cross-origin redirect with Authorization must reject before 2nd hop. */
            _snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 302 Found\r\nLocation: http://localhost:%u/final\r\nContent-Length: 0\r\n\r\n",
                    f->port);
            range_send_text(peer, hdr);
        } else if (f->mode == 8) {
            /* Server ignores Range and replies 200 OK with full entity. */
            range_send_text(peer,
                    "HTTP/1.1 200 OK\r\n"
                    "Accept-Ranges: none\r\n"
                    "Content-Length: 512\r\n\r\n");
            range_send_all(peer, f->payload, 512);
        } else if (f->mode == 9) {
            /* 416 Range Not Satisfiable with complete length. */
            range_send_text(peer,
                    "HTTP/1.1 416 Range Not Satisfiable\r\n"
                    "Content-Range: bytes */512\r\n"
                    "Content-Length: 0\r\n\r\n");
        } else if (f->mode == 10) {
            /* Adversarial: 206 missing Content-Range. */
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Content-Length: 10\r\n\r\n0123456789");
        } else if (f->mode == 11) {
            /* Adversarial: 206 duplicate Content-Range. */
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Content-Range: bytes 0-9/512\r\n"
                    "Content-Range: bytes 0-9/512\r\n"
                    "Content-Length: 10\r\n\r\n0123456789");
        } else if (f->mode == 12) {
            /* Adversarial: 206 start mismatch (requested 100-163, returned 0-63). */
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Content-Range: bytes 0-63/512\r\n"
                    "Content-Length: 64\r\n\r\n");
            range_send_all(peer, f->payload, 64);
        } else if (f->mode == 13) {
            /* Adversarial: 206 end exceeds requested end (requested 100-163, returned 100-200). */
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Content-Range: bytes 100-200/512\r\n"
                    "Content-Length: 101\r\n\r\n");
            range_send_all(peer, f->payload + 100, 101);
        } else if (f->mode == 14) {
            /* Adversarial: 206 Content-Length != end - start + 1. */
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Content-Range: bytes 0-9/512\r\n"
                    "Content-Length: 12\r\n\r\n0123456789AB");
        } else if (f->mode == 15) {
            /* Slow 206 stream for cross-thread cancel verification. */
            range_send_text(peer,
                    "HTTP/1.1 206 Partial Content\r\n"
                    "Accept-Ranges: bytes\r\n"
                    "Content-Range: bytes 0-255/512\r\n"
                    "Content-Length: 256\r\n\r\n");
            range_send_all(peer, f->payload, 32);
            WaitForSingleObject(f->release, 5000);
        }
        closesocket(peer);
    }
    return 0;
}

static int range_headers_cb(void *data, const PHttpStreamResult *result,
                            const char *headers, unsigned long bytes)
{
    range_fixture *f;

    f = (range_fixture *)data;
    f->headers_called++;
    memset(&f->header_range_info, 0, sizeof(f->header_range_info));
    f->header_range_info.size = sizeof(f->header_range_info);
    f->header_range_info.version = PHTTP_RANGE_VERSION;
    if (PHttp_ParseRangeHeaders(result, headers, bytes, &f->header_range_info) == PHTTP_STREAM_OK) {
        f->header_parse_ok = 1;
    }
    return 0;
}

static int range_sink_cb(void *data, const unsigned char *block,
                         unsigned long bytes, __int64 received, __int64 total)
{
    range_fixture *f;

    (void)total;
    f = (range_fixture *)data;
    if (f->used + bytes > sizeof(f->body) || received != (__int64)(f->used + bytes)) {
        return 1;
    }
    memcpy(f->body + f->used, block, bytes);
    f->used += bytes;
    SetEvent(f->seen);
    return 0;
}

static DWORD WINAPI range_exec_thread(LPVOID data)
{
    range_fixture *f;

    f = (range_fixture *)data;
    f->rc = PHttp_StreamExecute(f->request);
    return 0;
}

static int range_fixture_start(range_fixture *f, int mode)
{
    struct sockaddr_in addr;
    int addr_len;
    int i;

    memset(f, 0, sizeof(*f));
    f->listener = INVALID_SOCKET;
    f->mode = mode;
    for (i = 0; i < (int)sizeof(f->payload); i++) {
        f->payload[i] = (unsigned char)((i * 37 + 11) & 0xFF);
    }
    f->release = CreateEvent(NULL, TRUE, FALSE, NULL);
    f->seen = CreateEvent(NULL, TRUE, FALSE, NULL);
    f->listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (f->listener == INVALID_SOCKET || f->release == NULL || f->seen == NULL) {
        return 0;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr_len = sizeof(addr);
    if (bind(f->listener, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
            getsockname(f->listener, (struct sockaddr *)&addr, &addr_len) != 0 ||
            listen(f->listener, 4) != 0) {
        return 0;
    }
    f->port = ntohs(addr.sin_port);
    f->server = CreateThread(NULL, 0, range_server_thread, f, 0, NULL);
    return f->server != NULL;
}

static void range_fixture_stop(range_fixture *f)
{
    if (f->release != NULL) { SetEvent(f->release); }
    if (f->listener != INVALID_SOCKET) { closesocket(f->listener); f->listener = INVALID_SOCKET; }
    if (f->server != NULL) { WaitForSingleObject(f->server, INFINITE); CloseHandle(f->server); f->server = NULL; }
    if (f->request != NULL) { PHttp_StreamClose(f->request); f->request = NULL; }
    if (f->release != NULL) { CloseHandle(f->release); f->release = NULL; }
    if (f->seen != NULL) { CloseHandle(f->seen); f->seen = NULL; }
}

/* ---- End-to-end HTTP 206 -> positron_media streaming decode fixture ---- */

typedef struct media_range_server {
    SOCKET listener;
    HANDLE thread;
    volatile LONG stop_flag;
    unsigned short port;
    unsigned char *file_data;
    unsigned long file_size;
    unsigned long range_requests;
    unsigned long bytes_served;
} media_range_server;

static __int64 range_parse_i64(const char *p)
{
    __int64 v;

    v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        p++;
    }
    return v;
}

static DWORD WINAPI media_range_server_proc(LPVOID param)
{
    media_range_server *srv;
    SOCKET peer;
    char req[2048];
    char hdr[512];
    char *rng;
    char *dash;
    int used;
    int n;
    __int64 start;
    __int64 end;
    DWORD timeout;

    srv = (media_range_server *)param;
    while (!srv->stop_flag) {
        peer = accept(srv->listener, NULL, NULL);
        if (peer == INVALID_SOCKET) {
            break;
        }
        timeout = 5000;
        setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
        used = 0;
        req[0] = '\0';
        while (used < (int)sizeof(req) - 1) {
            n = recv(peer, req + used, (int)sizeof(req) - 1 - used, 0);
            if (n <= 0) {
                break;
            }
            used += n;
            req[used] = '\0';
            if (strstr(req, "\r\n\r\n") != NULL) {
                break;
            }
        }
        rng = strstr(req, "\r\nRange: bytes=");
        if (rng != NULL) {
            rng += 15;
            start = range_parse_i64(rng);
            dash = strchr(rng, '-');
            if (dash != NULL && dash[1] >= '0' && dash[1] <= '9') {
                end = range_parse_i64(dash + 1);
            } else {
                end = (__int64)srv->file_size - 1;
            }
            if (start < 0 || start >= (__int64)srv->file_size) {
                _snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 416 Range Not Satisfiable\r\n"
                        "Content-Range: bytes */%lu\r\n"
                        "Content-Length: 0\r\n\r\n", srv->file_size);
                range_send_text(peer, hdr);
            } else {
                unsigned long chunk_len;
                if (end >= (__int64)srv->file_size) {
                    end = (__int64)srv->file_size - 1;
                }
                chunk_len = (unsigned long)(end - start + 1);
                _snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 206 Partial Content\r\n"
                        "Accept-Ranges: bytes\r\n"
                        "Content-Type: video/mp4\r\n"
                        "Content-Range: bytes %I64d-%I64d/%lu\r\n"
                        "Content-Length: %lu\r\n\r\n",
                        start, end, srv->file_size, chunk_len);
                range_send_text(peer, hdr);
                range_send_all(peer, srv->file_data + (unsigned long)start, (int)chunk_len);
                srv->range_requests++;
                srv->bytes_served += chunk_len;
            }
        } else {
            _snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 200 OK\r\n"
                    "Accept-Ranges: bytes\r\n"
                    "Content-Type: video/mp4\r\n"
                    "Content-Length: %lu\r\n\r\n", srv->file_size);
            range_send_text(peer, hdr);
            range_send_all(peer, srv->file_data, (int)srv->file_size);
        }
        closesocket(peer);
    }
    return 0;
}

typedef struct media_http_source {
    char url[256];
    pm_position pos;
    pm_position total;
    unsigned char win[1024]; /* Intentionally small 1 KiB window to force multi-206 fetches. */
    pm_position win_start;
    unsigned long win_len;
} media_http_source;

static int mhs_sink(void *ud, const unsigned char *block, unsigned long bytes,
                    __int64 received, __int64 total)
{
    media_http_source *s;

    (void)received;
    (void)total;
    s = (media_http_source *)ud;
    if (s->win_len + bytes > sizeof(s->win)) {
        return 1;
    }
    memcpy(s->win + s->win_len, block, bytes);
    s->win_len += bytes;
    return 0;
}

static int mhs_fetch(media_http_source *s, pm_position start)
{
    PHttpStreamOptions opts;
    PHttpRangeInfo ri;
    HANDLE req;
    pm_position end;
    int rc;

    if (s->total >= 0 && start >= s->total) {
        return PMEDIA_EOF;
    }
    end = start + (pm_position)sizeof(s->win) - 1;
    if (s->total >= 0 && end >= s->total) {
        end = s->total - 1;
    }
    s->win_start = start;
    s->win_len = 0;

    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.version = PHTTP_STREAM_VERSION;
    opts.timeout_ms = 10000;
    opts.body_limit = sizeof(s->win);
    opts.sink = mhs_sink;
    opts.user_data = s;

    req = NULL;
    rc = PHttp_StreamCreateRangeGet(s->url, start, end, NULL, &opts, &req);
    if (rc != PHTTP_STREAM_OK) {
        return PMEDIA_ERROR_IO;
    }
    rc = PHttp_StreamExecute(req);
    memset(&ri, 0, sizeof(ri));
    ri.size = sizeof(ri);
    ri.version = PHTTP_RANGE_VERSION;
    if (rc != PHTTP_STREAM_OK || PHttp_StreamGetRangeInfo(req, &ri) != PHTTP_STREAM_OK) {
        PHttp_StreamClose(req);
        return PMEDIA_ERROR_IO;
    }
    PHttp_StreamClose(req);
    if (ri.status_code == 416) {
        if (ri.flags & PHTTP_RANGE_FLAG_TOTAL_KNOWN) {
            s->total = ri.total;
        }
        return PMEDIA_EOF;
    }
    if (ri.status_code != 206 || !(ri.flags & PHTTP_RANGE_FLAG_HAS_RANGE)) {
        return PMEDIA_ERROR_IO;
    }
    if (ri.flags & PHTTP_RANGE_FLAG_TOTAL_KNOWN) {
        s->total = ri.total;
    }
    return s->win_len > 0 ? PMEDIA_OK : PMEDIA_EOF;
}

static int mhs_read(void *ctx, unsigned char *dst, int cap, int *out_read)
{
    media_http_source *s;
    unsigned long off;
    unsigned long avail;
    unsigned long copy_n;
    int rc;

    s = (media_http_source *)ctx;
    *out_read = 0;
    if (s->total >= 0 && s->pos >= s->total) {
        return PMEDIA_EOF;
    }
    if (!(s->win_len > 0 && s->pos >= s->win_start &&
            s->pos < s->win_start + (pm_position)s->win_len)) {
        rc = mhs_fetch(s, s->pos);
        if (rc != PMEDIA_OK) {
            return rc;
        }
    }
    off = (unsigned long)(s->pos - s->win_start);
    avail = s->win_len - off;
    copy_n = (unsigned long)cap < avail ? (unsigned long)cap : avail;
    memcpy(dst, s->win + off, copy_n);
    s->pos += (pm_position)copy_n;
    *out_read = (int)copy_n;
    return PMEDIA_OK;
}

static int mhs_seek(void *ctx, pm_position off, int origin, pm_position *out_pos)
{
    media_http_source *s;
    pm_position target;

    s = (media_http_source *)ctx;
    if (origin == PMEDIA_SEEK_SET) { target = off; }
    else if (origin == PMEDIA_SEEK_CUR) { target = s->pos + off; }
    else if (origin == PMEDIA_SEEK_END) {
        if (s->total < 0) { return PMEDIA_ERROR_NOT_SEEKABLE; }
        target = s->total + off;
    } else { return PMEDIA_ERROR_ARGUMENT; }
    if (target < 0 || (s->total >= 0 && target > s->total)) {
        return PMEDIA_ERROR_IO;
    }
    s->pos = target;
    if (out_pos != NULL) { *out_pos = target; }
    return PMEDIA_OK;
}

static int mhs_tell(void *ctx, pm_position *out_pos)
{
    *out_pos = ((media_http_source *)ctx)->pos;
    return PMEDIA_OK;
}

static int mhs_size(void *ctx, pm_position *out_size)
{
    media_http_source *s;

    s = (media_http_source *)ctx;
    if (s->total < 0) { return PMEDIA_ERROR_NOT_SEEKABLE; }
    *out_size = s->total;
    return PMEDIA_OK;
}

typedef struct mhs_decode_counts {
    int video_frames;
    int audio_blocks;
    int audio_samples;
} mhs_decode_counts;

static int mhs_video_cb(void *ctx, const pm_video_frame *frame)
{
    mhs_decode_counts *c;

    c = (mhs_decode_counts *)ctx;
    if (frame != NULL && frame->width > 0 && frame->height > 0) {
        c->video_frames++;
    }
    return PMEDIA_OK;
}

static int mhs_audio_cb(void *ctx, const pm_audio_block *block)
{
    mhs_decode_counts *c;

    c = (mhs_decode_counts *)ctx;
    if (block != NULL && block->samples > 0) {
        c->audio_blocks++;
        c->audio_samples += block->samples;
    }
    return PMEDIA_OK;
}

static unsigned char *build_test_pcm_wav(unsigned long data_bytes,
                                         unsigned long *out_total_bytes)
{
    unsigned char *buf;
    unsigned long total;
    unsigned long riff_size;
    unsigned long i;
    short sample;

    total = 44UL + data_bytes;
    buf = (unsigned char *)malloc(total);
    if (buf == NULL) {
        return NULL;
    }
    riff_size = total - 8UL;
    memcpy(buf + 0, "RIFF", 4);
    buf[4] = (unsigned char)(riff_size & 0xFF);
    buf[5] = (unsigned char)((riff_size >> 8) & 0xFF);
    buf[6] = (unsigned char)((riff_size >> 16) & 0xFF);
    buf[7] = (unsigned char)((riff_size >> 24) & 0xFF);
    memcpy(buf + 8, "WAVEfmt ", 8);
    buf[16] = 16; buf[17] = 0; buf[18] = 0; buf[19] = 0; /* fmt size */
    buf[20] = 1;  buf[21] = 0;                           /* PCM */
    buf[22] = 1;  buf[23] = 0;                           /* mono */
    buf[24] = (unsigned char)(8000 & 0xFF);
    buf[25] = (unsigned char)((8000 >> 8) & 0xFF);
    buf[26] = 0;  buf[27] = 0;                           /* 8000 Hz */
    buf[28] = (unsigned char)(16000 & 0xFF);
    buf[29] = (unsigned char)((16000 >> 8) & 0xFF);
    buf[30] = 0;  buf[31] = 0;                           /* byte rate */
    buf[32] = 2;  buf[33] = 0;                           /* block align */
    buf[34] = 16; buf[35] = 0;                           /* 16-bit */
    memcpy(buf + 36, "data", 4);
    buf[40] = (unsigned char)(data_bytes & 0xFF);
    buf[41] = (unsigned char)((data_bytes >> 8) & 0xFF);
    buf[42] = (unsigned char)((data_bytes >> 16) & 0xFF);
    buf[43] = (unsigned char)((data_bytes >> 24) & 0xFF);
    for (i = 0; i < data_bytes / 2UL; i++) {
        sample = (short)(((i % 32UL) * 1000UL) - 16000L);
        buf[44UL + i * 2UL] = (unsigned char)(sample & 0xFF);
        buf[44UL + i * 2UL + 1UL] = (unsigned char)((sample >> 8) & 0xFF);
    }
    *out_total_bytes = total;
    return buf;
}

static int load_media_fixture_file(const WCHAR *rel_name,
                                   unsigned char **out_buf,
                                   unsigned long *out_len)
{
    WCHAR exe_path[MAX_PATH];
    WCHAR full_path[MAX_PATH];
    WCHAR *slash;
    HANDLE h;
    DWORD sz;
    DWORD got;
    unsigned char *buf;

    if (GetModuleFileNameW(NULL, exe_path, MAX_PATH) == 0) {
        return 0;
    }
    slash = wcsrchr(exe_path, L'\\');
    if (slash == NULL) {
        return 0;
    }
    slash[1] = L'\0';
    _snwprintf(full_path, MAX_PATH - 1, L"%sfixtures\\media\\%s", exe_path, rel_name);
    full_path[MAX_PATH - 1] = L'\0';

    h = CreateFileW(full_path, GENERIC_READ, FILE_SHARE_READ, NULL,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    sz = GetFileSize(h, NULL);
    if (sz == 0 || sz == 0xFFFFFFFF || sz > 2UL * 1024UL * 1024UL) {
        CloseHandle(h);
        return 0;
    }
    buf = (unsigned char *)malloc(sz);
    if (buf == NULL) {
        CloseHandle(h);
        return 0;
    }
    got = 0;
    if (!ReadFile(h, buf, sz, &got, NULL) || got != sz) {
        free(buf);
        CloseHandle(h);
        return 0;
    }
    CloseHandle(h);
    *out_buf = buf;
    *out_len = sz;
    return 1;
}

#define RANGE_CHECK(cond, msg) do { if (!(cond)) { \
    _snprintf(g_range_error, sizeof(g_range_error), "%s (line=%d mode=%d rc=%d srv_err=%d)", \
        (msg), __LINE__, mode, f.rc, f.error); \
    goto done; } } while (0)

BOOL test1406_http_range_contract(void)
{
    range_fixture f;
    PHttpStreamOptions opts;
    PHttpStreamResult res;
    PHttpRangeInfo ri;
    PHttpRangeInfo sentinel;
    HANDLE worker;
    HANDLE unchanged;
    const char *custom_headers[34];
    char url[256];
    int mode;
    int i;
    int ok;
    DWORD started;
    media_range_server msrv;
    media_http_source mhs;
    pm_source_callbacks msrc_cb;
    pm_probe_info probe;
    pm_open_options mopts;
    pm_output_callbacks mout;
    mhs_decode_counts mcnt;
    pm_session msess;
    struct sockaddr_in maddr;
    int maddr_len;
    int mrc;
    int pump_steps;

    memset(&f, 0, sizeof(f));
    f.listener = INVALID_SOCKET;
    memset(&msrv, 0, sizeof(msrv));
    msrv.listener = INVALID_SOCKET;
    worker = NULL;
    msess = NULL;
    mode = 0;
    ok = 0;
    g_range_error[0] = '\0';

    /* ---- Part 1: Pure PHttp_ParseRangeHeaders contract (no Init needed) ---- */
    {
        PHttpStreamResult meta;
        const char *h_206 =
            "HTTP/1.1 206 Partial Content\r\n"
            "Accept-Ranges: bytes\r\n"
            "Content-Range: bytes 10-19/100\r\n"
            "Content-Length: 10\r\n\r\n";
        const char *h_206_unk =
            "HTTP/1.1 206 Partial Content\r\n"
            "Content-Range: bytes 0-4/*\r\n"
            "Content-Length: 5\r\n\r\n";
        const char *h_416 =
            "HTTP/1.1 416 Range Not Satisfiable\r\n"
            "Content-Range: bytes */1024\r\n\r\n";
        const char *h_200_accept =
            "HTTP/1.1 200 OK\r\n"
            "Accept-Ranges: custom, BYTES\r\n"
            "Content-Length: 100\r\n\r\n";
        const char *h_200_none =
            "HTTP/1.1 200 OK\r\n"
            "Accept-Ranges: none\r\n"
            "Content-Length: 100\r\n\r\n";
        const char *h_bad_missing =
            "HTTP/1.1 206 Partial Content\r\nContent-Length: 10\r\n\r\n";
        const char *h_bad_dup =
            "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-9/100\r\n"
            "Content-Range: bytes 0-9/100\r\nContent-Length: 10\r\n\r\n";
        const char *h_bad_unit =
            "HTTP/1.1 206 Partial Content\r\nContent-Range: items 0-9/100\r\nContent-Length: 10\r\n\r\n";
        const char *h_bad_inv =
            "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 20-10/100\r\nContent-Length: 10\r\n\r\n";
        const char *h_bad_oob =
            "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-100/100\r\nContent-Length: 101\r\n\r\n";
        const char *h_bad_cl =
            "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-9/100\r\nContent-Length: 11\r\n\r\n";
        const char *h_bad_416 =
            "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes 0-9/100\r\n\r\n";

        memset(&meta, 0, sizeof(meta));
        meta.size = sizeof(meta);
        meta.version = PHTTP_STREAM_VERSION;
        meta.status_code = 206;
        meta.total = 10;

        memset(&ri, 0, sizeof(ri));
        ri.size = sizeof(ri);
        ri.version = PHTTP_RANGE_VERSION;
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_206, (unsigned long)strlen(h_206), &ri) == PHTTP_STREAM_OK,
                "parse valid 206");
        RANGE_CHECK(ri.status_code == 206 && ri.start == 10 && ri.end == 19 && ri.total == 100 &&
                ri.flags == (PHTTP_RANGE_FLAG_ACCEPT_BYTES | PHTTP_RANGE_FLAG_HAS_RANGE | PHTTP_RANGE_FLAG_TOTAL_KNOWN),
                "206 fields exact");

        meta.total = 5;
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_206_unk, (unsigned long)strlen(h_206_unk), &ri) == PHTTP_STREAM_OK,
                "parse 206 unknown total");
        RANGE_CHECK(ri.start == 0 && ri.end == 4 && ri.total == -1 &&
                (ri.flags & PHTTP_RANGE_FLAG_HAS_RANGE) != 0 &&
                (ri.flags & PHTTP_RANGE_FLAG_TOTAL_KNOWN) == 0,
                "206 unknown total fields");

        meta.status_code = 416;
        meta.total = 0;
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_416, (unsigned long)strlen(h_416), &ri) == PHTTP_STREAM_OK,
                "parse 416");
        RANGE_CHECK(ri.start == -1 && ri.end == -1 && ri.total == 1024 &&
                (ri.flags & (PHTTP_RANGE_FLAG_UNSATISFIABLE | PHTTP_RANGE_FLAG_TOTAL_KNOWN)) ==
                (PHTTP_RANGE_FLAG_UNSATISFIABLE | PHTTP_RANGE_FLAG_TOTAL_KNOWN),
                "416 fields exact");

        meta.status_code = 200;
        meta.total = 100;
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_200_accept, (unsigned long)strlen(h_200_accept), &ri) == PHTTP_STREAM_OK,
                "parse 200 accept-ranges");
        RANGE_CHECK((ri.flags & PHTTP_RANGE_FLAG_ACCEPT_BYTES) != 0 &&
                (ri.flags & PHTTP_RANGE_FLAG_HAS_RANGE) == 0,
                "200 accept-ranges bytes");

        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_200_none, (unsigned long)strlen(h_200_none), &ri) == PHTTP_STREAM_OK,
                "parse 200 accept-ranges none");
        RANGE_CHECK((ri.flags & PHTTP_RANGE_FLAG_ACCEPT_BYTES) == 0, "200 accept-ranges none cleared");

        /* Fail-closed checks must preserve caller struct untouched. */
        memset(&sentinel, 0, sizeof(sentinel));
        sentinel.size = sizeof(sentinel);
        sentinel.version = PHTTP_RANGE_VERSION;
        sentinel.start = 777;
        sentinel.end = 888;
        sentinel.total = 999;

        meta.status_code = 206; meta.total = 10;
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_bad_missing, (unsigned long)strlen(h_bad_missing), &sentinel) == PHTTP_STREAM_PROTOCOL &&
                sentinel.start == 777, "206 missing Content-Range rejected");
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_bad_dup, (unsigned long)strlen(h_bad_dup), &sentinel) == PHTTP_STREAM_PROTOCOL &&
                sentinel.start == 777, "206 duplicate Content-Range rejected");
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_bad_unit, (unsigned long)strlen(h_bad_unit), &sentinel) == PHTTP_STREAM_PROTOCOL,
                "206 non-bytes unit rejected");
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_bad_inv, (unsigned long)strlen(h_bad_inv), &sentinel) == PHTTP_STREAM_PROTOCOL,
                "206 inverted range rejected");
        meta.total = 101;
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_bad_oob, (unsigned long)strlen(h_bad_oob), &sentinel) == PHTTP_STREAM_PROTOCOL,
                "206 end>=total rejected");
        meta.total = 11;
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_bad_cl, (unsigned long)strlen(h_bad_cl), &sentinel) == PHTTP_STREAM_PROTOCOL,
                "206 Content-Length mismatch rejected");
        meta.status_code = 416; meta.total = -1;
        RANGE_CHECK(PHttp_ParseRangeHeaders(&meta, h_bad_416, (unsigned long)strlen(h_bad_416), &sentinel) == PHTTP_STREAM_PROTOCOL &&
                sentinel.total == 999, "416 byte-range-resp rejected");
    }

    /* ---- Part 2: PHttp_StreamCreateRangeGet argument fail-closed checks ---- */
    RANGE_CHECK(PHttp_Init(), "PHttp_Init");
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.version = PHTTP_STREAM_VERSION;
    opts.timeout_ms = 5000;
    opts.body_limit = 1024;
    opts.headers = range_headers_cb;
    opts.sink = range_sink_cb;
    opts.user_data = &f;

    unchanged = (HANDLE)0x1234;
    RANGE_CHECK(PHttp_StreamCreateRangeGet("http://127.0.0.1/x", -1, 10, NULL, &opts, &unchanged) == PHTTP_STREAM_ARGUMENT &&
            unchanged == (HANDLE)0x1234, "negative start rejected");
    RANGE_CHECK(PHttp_StreamCreateRangeGet("http://127.0.0.1/x", 20, 10, NULL, &opts, &unchanged) == PHTTP_STREAM_ARGUMENT,
            "end < start rejected");
    RANGE_CHECK(PHttp_StreamCreateRangeGet("http://127.0.0.1/x", 0, -2, NULL, &opts, &unchanged) == PHTTP_STREAM_ARGUMENT,
            "end == -2 rejected");
    custom_headers[0] = "Range: bytes=0-5";
    custom_headers[1] = NULL;
    RANGE_CHECK(PHttp_StreamCreateRangeGet("http://127.0.0.1/x", 0, 5, custom_headers, &opts, &unchanged) == PHTTP_STREAM_ARGUMENT,
            "duplicate caller Range header rejected");
    for (i = 0; i < 32; i++) { custom_headers[i] = "X-Pad: 1"; }
    custom_headers[32] = NULL;
    RANGE_CHECK(PHttp_StreamCreateRangeGet("http://127.0.0.1/x", 0, 5, custom_headers, &opts, &unchanged) == PHTTP_STREAM_LIMIT,
            "32 caller headers + Range exceeds 32 limit");

    /* ---- Part 3: Live loopback HTTP Range modes 1..15 ---- */
    for (mode = 1; mode <= 15; mode++) {
        __int64 req_start;
        __int64 req_end;
        const char **hdrs;

        RANGE_CHECK(range_fixture_start(&f, mode), "start range server");
        _snprintf(url, sizeof(url), "http://127.0.0.1:%u/media.bin", f.port);
        req_start = 0; req_end = 63; hdrs = NULL;
        if (mode == 2) { req_start = 128; req_end = 255; }
        else if (mode == 3) { req_start = 400; req_end = -1; }
        else if (mode == 4) { req_start = 10; req_end = 19; }
        else if (mode == 5 || mode == 6) { req_start = 32; req_end = 63; }
        else if (mode == 7) {
            req_start = 0; req_end = 31;
            custom_headers[0] = "Authorization: Bearer range-secret";
            custom_headers[1] = NULL;
            hdrs = custom_headers;
        } else if (mode == 9) { req_start = 600; req_end = 699; }
        else if (mode == 10 || mode == 11 || mode == 14) { req_start = 0; req_end = 9; }
        else if (mode == 12 || mode == 13) { req_start = 100; req_end = 163; }
        else if (mode == 15) { req_start = 0; req_end = 255; }

        opts.user_data = &f;
        RANGE_CHECK(PHttp_StreamCreateRangeGet(url, req_start, req_end, hdrs, &opts, &f.request) == PHTTP_STREAM_OK,
                "create range request");

        if (mode == 15) {
            worker = CreateThread(NULL, 0, range_exec_thread, &f, 0, NULL);
            RANGE_CHECK(worker != NULL && WaitForSingleObject(f.seen, 3000) == WAIT_OBJECT_0,
                    "first 206 bytes received");
            started = GetTickCount();
            RANGE_CHECK(PHttp_StreamCancel(f.request) == PHTTP_STREAM_OK &&
                    WaitForSingleObject(worker, 1500) == WAIT_OBJECT_0 &&
                    GetTickCount() - started < 1500,
                    "prompt cross-thread cancel on 206 stream");
            CloseHandle(worker);
            worker = NULL;
        } else {
            f.rc = PHttp_StreamExecute(f.request);
        }

        memset(&res, 0, sizeof(res));
        res.size = sizeof(res);
        res.version = PHTTP_STREAM_VERSION;
        RANGE_CHECK(PHttp_StreamGetResult(f.request, &res) == PHTTP_STREAM_OK && res.result == f.rc,
                "get stream result");

        memset(&ri, 0, sizeof(ri));
        ri.size = sizeof(ri);
        ri.version = PHTTP_RANGE_VERSION;

        if (mode >= 1 && mode <= 6) {
            unsigned long expected_len;
            expected_len = mode == 1 ? 64 : mode == 2 ? 128 : mode == 3 ? 112 : mode == 4 ? 10 : 32;
            RANGE_CHECK(f.rc == PHTTP_STREAM_OK && res.status_code == 206 && f.used == expected_len &&
                    memcmp(f.body, f.payload + req_start, expected_len) == 0,
                    "206 exact byte slice");
            RANGE_CHECK(f.headers_called == 1 && f.header_parse_ok == 1, "headers callback parsed range");
            RANGE_CHECK(PHttp_StreamGetRangeInfo(f.request, &ri) == PHTTP_STREAM_OK &&
                    ri.status_code == 206 && ri.start == req_start &&
                    ri.end == req_start + (__int64)expected_len - 1,
                    "StreamGetRangeInfo exact");
            if (mode == 4) {
                RANGE_CHECK((ri.flags & PHTTP_RANGE_FLAG_TOTAL_KNOWN) == 0 && ri.total == -1,
                        "unknown total flag");
            } else {
                RANGE_CHECK((ri.flags & PHTTP_RANGE_FLAG_TOTAL_KNOWN) != 0 && ri.total == 512 &&
                        (ri.flags & PHTTP_RANGE_FLAG_ACCEPT_BYTES) != 0,
                        "known total and accept-ranges");
            }
            if (mode == 5 || mode == 6) {
                RANGE_CHECK(res.redirect_hop == 1, "redirect hop recorded");
            }
        } else if (mode == 7) {
            RANGE_CHECK(f.rc == PHTTP_STREAM_UNSUPPORTED && f.headers_called == 0 && f.used == 0,
                    "cross-origin auth redirect blocked");
        } else if (mode == 8) {
            RANGE_CHECK(f.rc == PHTTP_STREAM_OK && res.status_code == 200 && f.used == 512 &&
                    memcmp(f.body, f.payload, 512) == 0,
                    "200 OK fallback");
            RANGE_CHECK(PHttp_StreamGetRangeInfo(f.request, &ri) == PHTTP_STREAM_OK &&
                    ri.status_code == 200 && (ri.flags & PHTTP_RANGE_FLAG_HAS_RANGE) == 0 &&
                    (ri.flags & PHTTP_RANGE_FLAG_ACCEPT_BYTES) == 0,
                    "200 fallback range info");
        } else if (mode == 9) {
            RANGE_CHECK(f.rc == PHTTP_STREAM_OK && res.status_code == 416 && f.used == 0,
                    "416 terminal status");
            RANGE_CHECK(PHttp_StreamGetRangeInfo(f.request, &ri) == PHTTP_STREAM_OK &&
                    (ri.flags & PHTTP_RANGE_FLAG_UNSATISFIABLE) != 0 &&
                    (ri.flags & PHTTP_RANGE_FLAG_TOTAL_KNOWN) != 0 && ri.total == 512,
                    "416 total parsed");
        } else if (mode >= 10 && mode <= 14) {
            RANGE_CHECK(f.rc == PHTTP_STREAM_PROTOCOL && f.headers_called == 0 && f.used == 0,
                    "adversarial 206 rejected before headers/sink");
        } else if (mode == 15) {
            RANGE_CHECK(f.rc == PHTTP_STREAM_CANCELLED && f.used == 32, "206 cancel result");
        }

        SetEvent(f.release);
        RANGE_CHECK(WaitForSingleObject(f.server, 5000) == WAIT_OBJECT_0 && f.error == 0,
                "server wire assertions");
        range_fixture_stop(&f);
    }

    /* ---- Part 4A: End-to-end HTTP 206 Range -> positron_media WAV STREAMING_IO (Win32 + ARMV4I) ---- */
    mode = 100;
    msrv.file_data = build_test_pcm_wav(8000UL, &msrv.file_size); /* 0.5s mono PCM16 = 8044 bytes */
    RANGE_CHECK(msrv.file_data != NULL && msrv.file_size == 8044UL, "build 8044-byte WAV");
    msrv.listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    RANGE_CHECK(msrv.listener != INVALID_SOCKET, "media range socket");
    memset(&maddr, 0, sizeof(maddr));
    maddr.sin_family = AF_INET;
    maddr.sin_addr.s_addr = inet_addr("127.0.0.1");
    maddr_len = sizeof(maddr);
    RANGE_CHECK(bind(msrv.listener, (struct sockaddr *)&maddr, sizeof(maddr)) == 0 &&
            getsockname(msrv.listener, (struct sockaddr *)&maddr, &maddr_len) == 0 &&
            listen(msrv.listener, 8) == 0, "media range listen");
    msrv.port = ntohs(maddr.sin_port);
    msrv.thread = CreateThread(NULL, 0, media_range_server_proc, &msrv, 0, NULL);
    RANGE_CHECK(msrv.thread != NULL, "media range server thread");

    memset(&mhs, 0, sizeof(mhs));
    _snprintf(mhs.url, sizeof(mhs.url), "http://127.0.0.1:%u/test.wav", msrv.port);
    mhs.total = -1;
    /* Prime initial 1 KiB range window so size/seekable metadata is known. */
    RANGE_CHECK(mhs_fetch(&mhs, 0) == PMEDIA_OK && mhs.total == (pm_position)msrv.file_size,
            "prime initial 206 range window");

    memset(&msrc_cb, 0, sizeof(msrc_cb));
    msrc_cb.size = sizeof(msrc_cb);
    msrc_cb.context = &mhs;
    msrc_cb.read = mhs_read;
    msrc_cb.seek = mhs_seek;
    msrc_cb.tell = mhs_tell;
    msrc_cb.size_callback = mhs_size;

    memset(&probe, 0, sizeof(probe));
    probe.size = sizeof(probe);
    probe.stream.size = sizeof(probe.stream);
    probe.capabilities.size = sizeof(probe.capabilities);
    RANGE_CHECK(pm_probe_ex(&msrc_cb, PMEDIA_OPEN_STREAMING_IO, &probe) == PMEDIA_OK,
            "pm_probe_ex WAV over HTTP 206");
    RANGE_CHECK(probe.stream.container == PMEDIA_CONTAINER_WAV &&
            probe.stream.has_audio && probe.stream.audio_codec == PMEDIA_CODEC_PCM &&
            probe.stream.sample_rate == 8000 && probe.stream.channels == 1 &&
            probe.stream.file_size == (pm_position)msrv.file_size,
            "probed WAV over HTTP 206 exact");

    memset(&mopts, 0, sizeof(mopts));
    mopts.size = sizeof(mopts);
    mopts.backend = PMEDIA_BACKEND_SOFT;
    mopts.flags = PMEDIA_OPEN_STREAMING_IO;
    memset(&mcnt, 0, sizeof(mcnt));
    memset(&mout, 0, sizeof(mout));
    mout.size = sizeof(mout);
    mout.context = &mcnt;
    mout.video = mhs_video_cb;
    mout.audio = mhs_audio_cb;

    RANGE_CHECK(pm_open(&msrc_cb, &mopts, &mout, &msess) == PMEDIA_OK && msess != NULL,
            "pm_open WAV STREAMING_IO over HTTP 206");

    /* Pump full WAV over 1 KiB HTTP 206 chunks (must issue >= 8 range fetches). */
    mrc = PMEDIA_OK;
    for (pump_steps = 0; pump_steps < 200; pump_steps++) {
        mrc = pm_pump(msess, 0, 0);
        if (mrc == PMEDIA_EOF || mrc < 0) { break; }
    }
    RANGE_CHECK(mrc == PMEDIA_EOF && mcnt.audio_samples == 4000,
            "decoded full WAV 4000 samples over HTTP 206");

    /* Non-zero seek to 250ms (2000 samples remaining) triggering HTTP 206 seek. */
    RANGE_CHECK(pm_seek(msess, 250000) == PMEDIA_OK, "pm_seek(250ms) WAV over HTTP 206");
    mcnt.audio_samples = 0;
    mrc = PMEDIA_OK;
    for (pump_steps = 0; pump_steps < 200; pump_steps++) {
        mrc = pm_pump(msess, 0, 0);
        if (mrc == PMEDIA_EOF || mrc < 0) { break; }
    }
    RANGE_CHECK(mrc == PMEDIA_EOF && mcnt.audio_samples == 2000,
            "post-seek WAV 2000 samples over HTTP 206");
    RANGE_CHECK(msrv.range_requests >= 8, "multi-chunk HTTP 206 requests issued");
    RANGE_CHECK(pm_close(msess) == PMEDIA_OK, "pm_close WAV");
    msess = NULL;

    /* ---- Part 4B: End-to-end HTTP 206 Range -> FFmpeg MP4 H.264/AAC (when FFmpeg video available) ---- */
    if (probe.capabilities.soft_video_available) {
        unsigned char *mp4_buf;
        unsigned long mp4_len;
        mode = 101;
        mp4_buf = NULL; mp4_len = 0;
        RANGE_CHECK(load_media_fixture_file(L"baseline-aac.mp4", &mp4_buf, &mp4_len),
                "load baseline-aac.mp4 fixture");
        free(msrv.file_data);
        msrv.file_data = mp4_buf;
        msrv.file_size = mp4_len;
        msrv.range_requests = 0;
        memset(&mhs, 0, sizeof(mhs));
        _snprintf(mhs.url, sizeof(mhs.url), "http://127.0.0.1:%u/baseline-aac.mp4", msrv.port);
        mhs.total = -1;
        RANGE_CHECK(mhs_fetch(&mhs, 0) == PMEDIA_OK && mhs.total == (pm_position)msrv.file_size,
                "prime MP4 206 window");
        memset(&probe, 0, sizeof(probe));
        probe.size = sizeof(probe);
        probe.stream.size = sizeof(probe.stream);
        probe.capabilities.size = sizeof(probe.capabilities);
        RANGE_CHECK(pm_probe_ex(&msrc_cb, PMEDIA_OPEN_STREAMING_IO, &probe) == PMEDIA_OK &&
                probe.stream.container == PMEDIA_CONTAINER_MP4 &&
                probe.stream.video_codec == PMEDIA_CODEC_H264 &&
                probe.stream.audio_codec == PMEDIA_CODEC_AAC_LC,
                "probed MP4 over HTTP 206");
        memset(&mcnt, 0, sizeof(mcnt));
        RANGE_CHECK(pm_open(&msrc_cb, &mopts, &mout, &msess) == PMEDIA_OK && msess != NULL,
                "pm_open MP4 STREAMING_IO over HTTP 206");
        mrc = PMEDIA_OK;
        for (pump_steps = 0; pump_steps < 200; pump_steps++) {
            mrc = pm_pump(msess, 0, 0);
            if (mrc == PMEDIA_EOF || mrc < 0) { break; }
            if (mcnt.video_frames >= 2 && mcnt.audio_blocks >= 2) { break; }
        }
        RANGE_CHECK(mrc >= 0 && mcnt.video_frames >= 2 && mcnt.audio_blocks >= 2,
                "decoded MP4 A/V over HTTP 206");
        RANGE_CHECK(pm_seek(msess, 100000) == PMEDIA_OK, "pm_seek MP4 over HTTP 206");
        {
            int prev_v = mcnt.video_frames;
            int prev_a = mcnt.audio_blocks;
            for (pump_steps = 0; pump_steps < 400; pump_steps++) {
                mrc = pm_pump(msess, 0, 0);
                if (mrc == PMEDIA_EOF || mrc < 0) { break; }
            }
            RANGE_CHECK(mrc == PMEDIA_EOF && mcnt.video_frames > prev_v && mcnt.audio_blocks > prev_a,
                    "post-seek MP4 decode to EOF over HTTP 206");
        }
        RANGE_CHECK(msrv.range_requests >= 4, "multi-chunk MP4 HTTP 206 requests");
        RANGE_CHECK(pm_close(msess) == PMEDIA_OK, "pm_close MP4");
        msess = NULL;
    }

    ok = 1;

done:
    if (msess != NULL) { pm_close(msess); }
    if (worker != NULL) {
        PHttp_StreamCancel(f.request);
        SetEvent(f.release);
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
    }
    range_fixture_stop(&f);
    msrv.stop_flag = 1;
    if (msrv.listener != INVALID_SOCKET) { closesocket(msrv.listener); msrv.listener = INVALID_SOCKET; }
    if (msrv.thread != NULL) { WaitForSingleObject(msrv.thread, 5000); CloseHandle(msrv.thread); }
    free(msrv.file_data);
    return ok ? TRUE : FALSE;
}

const char *test1406_http_range_last_error(void)
{
    return g_range_error;
}
