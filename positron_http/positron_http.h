/*
 * positron_http.h - HTTP/1.1 client for the Positron framework.
 * Modern HTTPS is built on positron_tls; plaintext HTTP uses WM WinInet.
 *
 * Legacy complete-body transport contract (streaming GET is additive):
 *   - HTTPS uses positron_tls; plaintext HTTP uses WM6 WinInet
 *   - "Connection: close"; no keep-alive
 *   - Response body capped at 1 MB
 *   - Cert chain + hostname verified by default via the embedded
 *     CA bundle. Call PHttp_SetInsecure(TRUE) to bypass (intended
 *     for self-signed peers / diagnostics; not for production).
 */

#ifndef POSITRON_HTTP_H
#define POSITRON_HTTP_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef POSITRON_HTTP_EXPORTS
#  define PHTTP_API __declspec(dllexport)
#else
#  define PHTTP_API __declspec(dllimport)
#endif

/* Scheme values used by additive URL-aware helpers.  The legacy host/port
 * entry points remain ABI-compatible; use the URL entry points when a
 * non-default port must retain an explicit http/https scheme. */
#define PHTTP_SCHEME_HTTP  1
#define PHTTP_SCHEME_HTTPS 2

/* Maximum UTF-8 URL length accepted by URL-aware entry points and returned
 * by PHttp_ResponseGetFinalUrl. */
#define PHTTP_URL_MAX 2048

/* Default User-Agent string shared across direct HTTP/1.1, WinInet, and
 * streaming GET paths unless the caller supplies an explicit User-Agent header.
 * Keeps truthful Windows CE + Mobile + Positron identity while presenting
 * standards-compatible Mozilla/5.0 + Mobile Safari tokens so mobile-aware
 * sites serve lightweight mobile layouts instead of rejecting bare UAs or
 * falling back to broken legacy IE/WAP paths. */
#define PHTTP_DEFAULT_USER_AGENT \
    "Mozilla/5.0 (Windows CE; Mobile) AppleWebKit/537.36 (KHTML, like Gecko) Positron/0.2 Mobile Safari/537.36"
#define PHTTP_DEFAULT_USER_AGENT_W \
    L"Mozilla/5.0 (Windows CE; Mobile) AppleWebKit/537.36 (KHTML, like Gecko) Positron/0.2 Mobile Safari/537.36"

/* One-shot streaming GET. Legacy response/body ABI and 1 MiB ceiling remain
 * unchanged. New path is direct IPv4 TCP/TLS, not WinInet/proxy/cache aware. */
#define PHTTP_STREAM_VERSION 1
#define PHTTP_STREAM_OK 0
#define PHTTP_STREAM_ARGUMENT -1
#define PHTTP_STREAM_STATE -2
#define PHTTP_STREAM_CANCELLED -3
#define PHTTP_STREAM_TIMEOUT -4
#define PHTTP_STREAM_TRANSPORT -5
#define PHTTP_STREAM_PROTOCOL -6
#define PHTTP_STREAM_LIMIT -7
#define PHTTP_STREAM_SINK -8
#define PHTTP_STREAM_UNSUPPORTED -9
#define PHTTP_STREAM_MEMORY -10
#define PHTTP_STREAM_HEADERS_MAX_BYTES 16384
#define PHTTP_STREAM_MAX_HEADER_FIELDS 64
#define PHTTP_STREAM_BLOCK_BYTES 4096
#define PHTTP_STREAM_BODY_MAX_BYTES 1073741824UL

typedef struct PHttpStreamResult {
    unsigned long size;
    unsigned long version;
    int result;          /* STREAM_* terminal; not an HTTP status. */
    int transport_error; /* PTLS_TRANSPORT_* detail, 0 otherwise. */
    int status_code;     /* final response status, 0 before final headers. */
    int redirect_hop;    /* <=5; intermediate bodies are never delivered. */
    __int64 received;    /* transfer-decoded bytes accepted by sink. */
    __int64 total;       /* final Content-Length, or -1. */
    char final_url[PHTTP_URL_MAX];
    char content_type[256];
    char content_disposition[512]; /* metadata only, not a safe file name. */
    char content_encoding[64]; /* identity/empty only supported initially. */
} PHttpStreamResult;
typedef int (*PHttpStreamHeadersFn)(void* user_data,
        const PHttpStreamResult* metadata, const char* headers,
        unsigned long header_bytes);
typedef int (*PHttpStreamSinkFn)(void* user_data, const unsigned char* block,
        unsigned long bytes, __int64 received, __int64 total);
typedef struct PHttpStreamOptions {
    unsigned long size;
    unsigned long version;
    unsigned long timeout_ms; /* total request incl. redirects, 1..120000. */
    unsigned long body_limit; /* 1..BODY_MAX, explicitly selected by host. */
    PHttpStreamHeadersFn headers; /* optional, final response once only. */
    PHttpStreamSinkFn sink;       /* required, 0 accept, nonzero stop. */
    void* user_data;
} PHttpStreamOptions;

#define PHTTP_STREAM_REQUEST_VERSION 1
#define PHTTP_STREAM_REQUEST_BODY_MAX_BYTES (256UL * 1024UL)
#define PHTTP_STREAM_REQUEST_TIMEOUT_MAX_MS 300000UL
typedef struct PHttpStreamRequestOptions {
    unsigned long size;
    unsigned long version;
    const char* method; /* GET, POST, PUT, DELETE, PATCH, HEAD; exact uppercase. */
    const char* url; /* absolute HTTP(S) URL. */
    const char** headers; /* optional NULL-terminated Name: Value array. */
    const void* body;
    unsigned long body_bytes;
} PHttpStreamRequestOptions;

/* Copies body at creation; GET/HEAD reject bodies. Options timeout 1..300000.
 * Same one-shot ownership/callback/cancellation rules as StreamCreateGet.
 * 303 changes unsafe methods to GET without body/Content-Type; 307/308 replay
 * method/body. Unsafe 301/302 and sensitive cross-origin redirects reject.
 * HEAD/204/304 deliver headers only; non-2xx bodies stream normally. */
PHTTP_API int PHttp_StreamCreateRequest(const PHttpStreamRequestOptions* req,
        const PHttpStreamOptions* options, HANDLE* out_request);
/* Execute either CreateGet or CreateRequest handles; StreamGet is an alias. */
PHTTP_API int PHttp_StreamExecute(HANDLE request);

/* Create copies canonical URL, options and <=32 request headers/8192 bytes.
 * Reserved framing/proxy headers and CR/LF are rejected. Authorization/Cookie
 * are allowed, but carrying them through a cross-origin redirect is rejected
 * as UNSUPPORTED before the next connection, never leaked to the new origin.
 * Outputs unchanged on error.
 * Requires Init, but no network or callbacks. Get executes once on one worker;
 * callbacks synchronous there, borrow arguments until return, no request
 * reentry except Cancel. The additive pure naming/matching queries may run
 * inside the headers callback. Header callback can reject before any body bytes. Non-2xx is a normal
 * final response; OK means complete transfer, not 2xx or saved-file success.
 * Cancel is the sole cross-thread request API, idempotent before terminal;
 * cancel/completion linearize under a request lock, late cancel returns STATE
 * without changing terminal result. Cancellation is cooperative: no callbacks
 * after Get returns, no worker termination or second socket closer. Deadlines
 * bound I/O waits, not host callbacks/TLS crypto. DNS jobs are bounded/isolated
 * by TLS. Join Get AND all concurrent Cancel callers before Close/Cleanup.
 * Result/Header queries and Close refuse running requests; Close returns STATE
 * without freeing during callbacks. Freed handles cannot be queried/cancelled.
 * A failed transfer may have accepted partial sink bytes: host must discard or
 * explicitly retain them, never publish them as a completed download.
 * Header text is ASCII/valid UTF-8; other obs-text encodings are UNSUPPORTED.
 * Headers total <=16KiB/64 fields, each line <=1023 bytes. Duplicate framing or
 * singleton download fields, conflicting TE/CL, compression and malformed
 * chunks fail closed. Other duplicate fields are retained in arrival order.
 * HTTPS always verifies chain + hostname, rejects downgrade redirects; no
 * insecure streaming option or implicit HTTP retry. HTTP->HTTPS allowed.
 * Chunked strips chunk framing/extensions/trailers, total=-1; counts are 64-bit,
 * chunk/trailer budgets fixed, no response-body accumulation or file I/O. */
PHTTP_API int PHttp_StreamCreateGet(const char* url, const char** headers,
        const PHttpStreamOptions* options, HANDLE* out_request);
PHTTP_API int PHttp_StreamGet(HANDLE request);
PHTTP_API int PHttp_StreamCancel(HANDLE request);
PHTTP_API int PHttp_StreamGetResult(HANDLE request, PHttpStreamResult* result);
PHTTP_API int PHttp_StreamGetHeader(HANDLE request, const char* name,
        unsigned long occurrence, char* output, unsigned long capacity);
PHTTP_API int PHttp_StreamClose(HANDLE request);

/* Additive bounded HTTP byte-range (RFC 7233) streaming and response parsing.
 * Legacy StreamCreateGet / StreamCreateRequest / Probe ABI is unchanged. */
#define PHTTP_RANGE_VERSION 1
#define PHTTP_RANGE_FLAG_ACCEPT_BYTES   0x00000001UL
#define PHTTP_RANGE_FLAG_HAS_RANGE      0x00000002UL
#define PHTTP_RANGE_FLAG_TOTAL_KNOWN    0x00000004UL
#define PHTTP_RANGE_FLAG_UNSATISFIABLE  0x00000008UL

typedef struct PHttpRangeInfo {
    unsigned long size;
    unsigned long version;
    unsigned long flags;     /* PHTTP_RANGE_FLAG_* bitmask. */
    int status_code;         /* Final HTTP status (e.g. 200, 206, 416). */
    __int64 start;           /* Inclusive byte start when HAS_RANGE, else -1. */
    __int64 end;             /* Inclusive byte end when HAS_RANGE, else -1. */
    __int64 total;           /* Complete entity length when TOTAL_KNOWN, else -1. */
} PHttpRangeInfo;

/* Pure bounded parser for Content-Range / Accept-Ranges from a borrowed final
 * response header block (e.g. inside PHttpStreamHeadersFn). No Init/network.
 * 206 Partial Content requires a single valid "bytes start-end/total|*" header
 * with 0 <= start <= end, (total == -1 || end < total), and Content-Length
 * consistency when metadata->total >= 0. 416 accepts optional "bytes * /total"
 * (setting UNSATISFIABLE). Duplicate or malformed Content-Range fails closed
 * with PHTTP_STREAM_PROTOCOL. Output is unchanged on error. */
PHTTP_API int PHttp_ParseRangeHeaders(const PHttpStreamResult* metadata,
        const char* headers, unsigned long header_bytes,
        PHttpRangeInfo* out_info);

/* Create a bounded single-range GET stream request (timeout 1..300000 ms).
 * start must be >= 0; end == -1 requests "bytes=start-", else end >= start
 * requests "bytes=start-end". Caller headers must not supply Range.
 * On 206 Partial Content, validates Content-Range against the requested bounds
 * (actual start == start, and actual end <= end when end >= 0) BEFORE calling
 * headers/sink callbacks; mismatches fail closed with PHTTP_STREAM_PROTOCOL.
 * 200 OK (server ignored Range) and 416 (unsatisfiable) are delivered cleanly
 * so the host can inspect status_code / RangeInfo and fall back or stop. */
PHTTP_API int PHttp_StreamCreateRangeGet(const char* url,
        __int64 start, __int64 end, const char** headers,
        const PHttpStreamOptions* options, HANDLE* out_request);

/* Query parsed Range metadata from a completed stream handle (after Execute/Get
 * returns and before Close). Refuses running or probe handles with STATE. */
PHTTP_API int PHttp_StreamGetRangeInfo(HANDLE request,
        PHttpRangeInfo* out_info);

/* Additive GET-header preflight. No HEAD, continuation, file sink or thread.
 * Old StreamGet/Options/Result ABI and behavior remain unchanged. */
#define PHTTP_PROBE_VERSION 1
#define PHTTP_PROBE_CHANGED -11
#define PHTTP_PROBE_HTTP_STATUS -12
#define PHTTP_PROBE_FLAG_STRONG_ETAG 1UL
#define PHTTP_DOWNLOAD_NAME_VERSION 1
#define PHTTP_DOWNLOAD_NAME_MAX_BYTES 255
#define PHTTP_DOWNLOAD_DISPOSITION_MAX_BYTES 511
#define PHTTP_NAME_OK 0
#define PHTTP_NAME_MISSING 1
#define PHTTP_NAME_INVALID 2
#define PHTTP_NAME_UNSUPPORTED 3
#define PHTTP_NAME_LIMIT 4
#define PHTTP_NAME_SOURCE_NONE 0
#define PHTTP_NAME_SOURCE_FILENAME_STAR 1
#define PHTTP_NAME_SOURCE_FILENAME 2
#define PHTTP_NAME_SOURCE_URL 3

typedef struct PHttpDownloadNameInfo {
    unsigned long size;
    unsigned long version;
    int status;             /* NAME_*; non-OK always has empty basename. */
    int source;             /* NAME_SOURCE_*; NONE if no usable name. */
    int disposition_status; /* extended-name fallback reason, otherwise OK. */
    char basename[PHTTP_DOWNLOAD_NAME_MAX_BYTES + 1];
} PHttpDownloadNameInfo;
typedef struct PHttpProbeOptions {
    unsigned long size;
    unsigned long version;
    unsigned long timeout_ms; /* total including redirects, 1..120000. */
} PHttpProbeOptions;
typedef struct PHttpProbeResult {
    unsigned long size;
    unsigned long version;
    /* result: STREAM_* or PROBE_HTTP_STATUS for a final non-2xx response.
     * received is always zero; total is Content-Length or -1. A 2xx header
     * result does not authorize 204/206, a filename, or later body success. */
    PHttpStreamResult metadata;
    PHttpDownloadNameInfo name;
    unsigned long flags;
    char etag[256];
    char last_modified[128]; /* opaque header text, not date interpretation. */
} PHttpProbeResult;

/* Pure bounded naming query; no Init/network. Optional NULL/empty inputs.
 * info must have exact size/version. Bad API arguments leave it unchanged;
 * return OK publishes a NAME_* decision, not necessarily a usable name.
 * UTF-8 filename* (RFC8187) wins; invalid/unsupported extended value may
 * fall back only to a valid ordinary filename, recording disposition_status.
 * Duplicate parameters/malformed syntax reject the whole field. A present
 * invalid naming parameter never silently falls back to URL. With no naming
 * parameter, use the final HTTP(S) URL's last path segment, decoded once;
 * ignore query/fragment, never infer index.html. Quoted ordinary filenames
 * accept ASCII/valid UTF-8 and quoted-pair; token filenames are ASCII tokens.
 * Ordinary '%' is literal, '+' never means space. Other charsets, RFC2047
 * and filename continuations are unsupported, never guessed. Max 32 params,
 * parameter name 63 bytes, field 511 bytes, decoded basename 255 bytes.
 * Reject NUL/C0/DEL/C1, '/', '\\', ':', '.'/'..', leading/trailing ASCII
 * space, invalid UTF-8 and encoded separators. This is advisory basename
 * metadata, not a local path or WM6-safe filename: host validates reserved
 * names, extensions, final paths, overwrite/permissions and user choices. */
PHTTP_API int PHttp_SuggestDownloadName(const char* content_disposition,
        const char* final_url, PHttpDownloadNameInfo* info);

/* Create copies URL/headers using the existing stream budgets/security.
 * Get runs once on one host worker; closes transport after final headers,
 * follows <=5 redirects, verifies TLS chain/hostname, never downgrades.
 * No body parser or application callback; the HTTP reader's <=4096-byte
 * block can coalesce body bytes and is discarded, not delivered/countable.
 * TLS/socket buffering may receive more; this is not zero wire traffic.
 * Framing/encoding/header budgets still checked. No body quota is consumed;
 * host judges known size and unknown-length policy before real download.
 * Non-2xx is PROBE_HTTP_STATUS with metadata, not SINK or local file error.
 * Name decisions are independent of transport result. Failed/cancelled/
 * timed-out requests have no usable name; headers may remain diagnostic.
 * Cancel is the sole cross-thread operation. Join Get and all Cancel callers
 * before querying/Close/Cleanup; running query/Close refuse STATE. Close
 * takes the owned handle slot, clears it on success, and accepts a NULL slot
 * value repeatedly. Never reuse aliases to a freed handle. No GUI wait or
 * callback/message pumping inside this DLL. */
PHTTP_API int PHttp_ProbeCreateGet(const char* url, const char** headers,
        const PHttpProbeOptions* options, HANDLE* out_request);
PHTTP_API int PHttp_ProbeGet(HANDLE request);
PHTTP_API int PHttp_ProbeCancel(HANDLE request);
PHTTP_API int PHttp_ProbeGetResult(HANDLE request, PHttpProbeResult* result);
PHTTP_API int PHttp_ProbeClose(HANDLE* request);

/* Call in the real StreamGet final-headers callback, before permitting sink
 * bytes. Pass its borrowed metadata/raw headers unchanged. OK means observed
 * final URL/status/type/disposition/encoding/length/ETag/Last-Modified match;
 * CHANGED means different metadata, HTTP_STATUS means actual non-2xx. Other
 * STREAM_* codes describe invalid/unsupported/over-budget input. Map a
 * non-OK result to header refusal and remember this code separately from
 * StreamGet's SINK result. Never wait for GUI in that callback.
 * ProbeGet must have completed OK. The copied probe result survives Close.
 * This is NOT byte identity: absent/weak validators cannot identify a body;
 * even strong ETag matching relies on server correctness. Host may send
 * If-Match using a strong ETag, still check status/metadata and handle 412.
 * No stale-result/UI generation policy, automatic retry, Range or resume. */
PHTTP_API int PHttp_ProbeMatchFinalHeaders(const PHttpProbeResult* probe,
        const PHttpStreamResult* metadata, const char* headers,
        unsigned long header_bytes);

/* Request-scoped network phase observation.  This is additive to the legacy
 * progress callback and does not change PHttpResponse.  All text fields are
 * UTF-8, NUL-terminated, fixed-capacity snapshots; no request headers or
 * body bytes are exposed. */
#define PHTTP_OBSERVER_VERSION 1
#define PHTTP_OBSERVER_SCHEME_CAPACITY 8
#define PHTTP_OBSERVER_HOST_CAPACITY 256
#define PHTTP_OBSERVER_ERROR_CODE_CAPACITY 32
#define PHTTP_OBSERVER_ERROR_MESSAGE_CAPACITY 256

#define PHTTP_OBSERVER_FLAG_PHASE_MERGED 0x00000001u

typedef enum PHttpObserverPhase {
    PHTTP_PHASE_NONE = 0,
    PHTTP_PHASE_RESOLVING_NAME = 1,
    PHTTP_PHASE_CONNECTING = 2,
    PHTTP_PHASE_TLS_HANDSHAKE = 3,
    PHTTP_PHASE_SENDING_REQUEST = 4,
    PHTTP_PHASE_WAITING_RESPONSE = 5,
    PHTTP_PHASE_RECEIVING_HEADERS = 6,
    PHTTP_PHASE_RECEIVING_BODY = 7,
    PHTTP_PHASE_REDIRECTING = 8,
    PHTTP_PHASE_COMPLETE = 9,
    PHTTP_PHASE_FAILED = 10
} PHttpObserverPhase;

typedef struct PHttpObserverEvent {
    unsigned int size;
    unsigned int version;
    int          phase;         /* PHttpObserverPhase. */
    int          failure_phase; /* terminal FAILED phase, else NONE. */
    int          redirect_hop;  /* initial request is hop 0. */
    int          status_code;   /* known HTTP status, else -1. */
    int          received;     /* decoded body bytes, else -1. */
    int          total;         /* decoded total, or -1 if unknown. */
    int          port;          /* current target port, else -1. */
    unsigned int flags;
    char         scheme[PHTTP_OBSERVER_SCHEME_CAPACITY];
    char         host[PHTTP_OBSERVER_HOST_CAPACITY];
    char         error_code[PHTTP_OBSERVER_ERROR_CODE_CAPACITY];
    char         error_message[PHTTP_OBSERVER_ERROR_MESSAGE_CAPACITY];
} PHttpObserverEvent;

typedef void (*PHttpObserverCallback)(const PHttpObserverEvent* event,
                                      void* user_data);

typedef struct PHttpObserver {
    unsigned int         size;
    unsigned int         version;
    PHttpObserverCallback callback;
    void*                user_data;
} PHttpObserver;

/* Response object returned by PHttp_Get / PHttp_Post.
 * Always free with PHttp_FreeResponse. */
typedef struct PHttpResponse {
    int    status_code;     /* e.g. 200, 404. 0 on transport failure. */
    char*  body;            /* heap-allocated, NUL-terminated.
                               Caller MUST NOT free directly; use
                               PHttp_FreeResponse on the parent. */
    int    body_len;        /* byte count of body excl. terminator */
    char   error_msg[256];  /* non-empty iff a transport-level error
                               occurred (resp may still be non-NULL) */
} PHttpResponse;

/* Resolve one bounded HTTP(S) reference against an existing request origin.
 *
 * base_host/base_port/base_path describe the current request.  base_port 0
 * means the HTTPS default port.  A NULL or
 * empty base host is accepted only for an absolute http(s) reference or a
 * network-path reference beginning with "//".  The resolver trims
 * surrounding ASCII spaces, follows directory/query/dot-segment rules, strips fragments,
 * and returns caller-owned UTF-8 host/path buffers.  Userinfo, IPv6,
 * unsupported schemes, malformed ports, C0/DEL control characters and truncation
 * fail closed.  The path always begins with '/'.
 *
 * Returns 0 on success and non-zero on invalid input or insufficient output
 * capacity.  This helper does not perform network I/O and does not require
 * PHttp_Init. */
PHTTP_API int PHttp_ResolveReference(
    const char* base_host,
    int         base_port,
    const char* base_path,
    const char* reference,
    char*       out_host,
    int         out_host_capacity,
    char*       out_path,
    int         out_path_capacity,
    int*        out_port
);

/* Resolve a reference and retain the complete absolute URL.  base_url may be
 * NULL/empty only when reference is an absolute, network-path, or
 * scheme-less host reference.  A scheme-less reference is treated as HTTPS;
 * it is never silently downgraded to HTTP.  The returned URL is written to
 * caller-owned UTF-8 storage, has a '/' path, strips fragments, applies the
 * scheme's default port, and preserves explicit non-default ports.  This
 * helper performs no network I/O and does not require PHttp_Init. */
PHTTP_API int PHttp_ResolveReferenceUrl(
    const char* base_url,
    const char* reference,
    char*       out_url,
    int         out_url_capacity
);

/* Called synchronously on the thread running PHttp_GetEx/PHttp_PostEx.
 * received is the decoded response-body byte count accumulated so far.
 * total is Content-Length when known, or -1 for chunked/close-delimited
 * responses. Redirected responses may start a new sequence at zero.
 * Keep callbacks short and do not call PHttp_Cleanup from inside one. */
typedef void (*PHttpProgressCallback)(void* user_data,
                                      int received,
                                      int total);

/* Initialize HTTP module. Internally calls PTls_Init. */
PHTTP_API BOOL PHttp_Init(void);

/* Cleanup. Internally calls PTls_Cleanup. */
PHTTP_API void PHttp_Cleanup(void);

/* Release cached GET responses (MEM_DECOMMIT) and close idle Keep-Alive
 * connections under low-memory pressure (e.g. WM_HIBERNATE). Preserves
 * cookie jars, initialization state, and in-flight requests. */
PHTTP_API void PHttp_TrimCaches(void);

/* Toggle certificate verification for all subsequent PHttp_Get /
 * PHttp_Post calls.
 *   FALSE (default): use PTls_ConnectVerified - chain + hostname check.
 *   TRUE           : use PTls_Connect       - no cert checks.
 * Returns the previous setting. */
PHTTP_API BOOL PHttp_SetInsecure(BOOL insecure);

/*
 * Perform a GET using the legacy host/port ABI.  Port 80 selects plaintext
 * HTTP; port 443 and other positive ports select HTTPS.  Port 0 means HTTPS
 * on the default port.  For an explicit plaintext non-default port use
 * PHttp_GetUrl/PHttp_GetUrlEx with an `http://` URL so the scheme is not
 * ambiguous.
 *
 * host    : "api.example.com"
 * port    : 443
 * path    : "/v1/foo?bar=baz" (must start with '/')
 * headers : NULL or NULL-terminated array of "Key: Value" strings;
 *           must NOT include Host, Content-Length, Connection
 *           (those are added automatically).
 *
 * Returns heap-allocated PHttpResponse, NEVER NULL. On transport
 * failure, returned->status_code is 0 and returned->error_msg is set.
 * Caller MUST free with PHttp_FreeResponse.
 */
PHTTP_API PHttpResponse* PHttp_Get(
    const char*  host,
    int          port,
    const char*  path,
    const char** headers
);

/* Progress-reporting GET. The legacy PHttp_Get ABI is unchanged and is
 * equivalent to calling this function with progress == NULL. */
PHTTP_API PHttpResponse* PHttp_GetEx(
    const char*           host,
    int                   port,
    const char*           path,
    const char**          headers,
    PHttpProgressCallback progress,
    void*                 user_data
);

/* Additive observer variants.  The old progress callback remains unchanged.
 * Pass NULL to keep the request unobserved.  A non-NULL observer must have
 * size >= sizeof(PHttpObserver), the current version, and a callback.
 *
 * Events are synchronous on the request thread.  The event and its fixed
 * strings are borrowed until the callback returns; user_data is the exact
 * pointer supplied in the observer.  Callbacks must not re-enter HTTP/TLS,
 * call PHttp_Cleanup, free the event, or treat observation as cancellation.
 * A valid request produces exactly one COMPLETE or FAILED event before the
 * function returns.  COMPLETE means transport/body processing finished; it
 * does not imply a 2xx status.  FAILED reports the last actual phase and a
 * bounded error snapshot.  RECEIVING_BODY may repeat and retains the legacy
 * decoded received/total meaning.  Redirects emit REDIRECTING and restart
 * the target/phase sequence at the next hop. */
PHTTP_API PHttpResponse* PHttp_GetEx2(
    const char*           host,
    int                   port,
    const char*           path,
    const char**          headers,
    PHttpProgressCallback progress,
    void*                 user_data,
    const PHttpObserver*  observer
);

/* URL-aware GET.  The URL may be absolute http(s), or a scheme-less host
 * reference which defaults to HTTPS.  Omitted ports use 80 for http and 443
 * for https; explicit ports are preserved.  HTTPS failures are not retried
 * over HTTP. */
PHTTP_API PHttpResponse* PHttp_GetUrl(
    const char*           url,
    const char**          headers
);

PHTTP_API PHttpResponse* PHttp_GetUrlEx(
    const char*           url,
    const char**          headers,
    PHttpProgressCallback progress,
    void*                 user_data
);

PHTTP_API PHttpResponse* PHttp_GetUrlEx2(
    const char*           url,
    const char**          headers,
    PHttpProgressCallback progress,
    void*                 user_data,
    const PHttpObserver*  observer
);

/* Explicit per-profile cookie jar, v1. Independent of Init/Cleanup.
 * Fixed 64 entries, 4096-byte Set-Cookie, name 127/value 2047/domain 255/
 * path 1023 bytes; Cookie output <=8192 bytes including NUL.
 * No implicit process jar or WinInet cookies. All text is bounded ASCII.
 * now is trusted UTC Unix seconds, 0..253402300799. One jar may be shared
 * across workers. Close requires externally quiescent users; refuses a live
 * request. Callbacks must not reenter the jar or HTTP/TLS.
 * Domain attributes require the trusted is_public_suffix callback (1 suffix,
 * 0 registrable domain, any other value unknown). Without it Domain is denied.
 * SameSite uses scheme + exact host as a conservative site boundary; ports
 * ignored, sibling subdomains are cross-site. No PSL site inference.
 * No disk persistence, CHIPS, IDNA conversion or browser grant in this v1. */
#define PHTTP_COOKIE_OK 0
#define PHTTP_COOKIE_ARGUMENT -1
#define PHTTP_COOKIE_LIMIT -2
#define PHTTP_COOKIE_DENIED -3
#define PHTTP_COOKIE_STATE -4
#define PHTTP_COOKIE_MEMORY -5
#define PHTTP_COOKIE_HEADER_CAPACITY 8192
typedef struct PHttpCookieJar* PHttpCookieJarHandle;
typedef struct PHttpCookieJarOptions {
    unsigned long size, version;
    int (*is_public_suffix)(void* user_data, const char* domain);
    void* user_data;
} PHttpCookieJarOptions;
typedef struct PHttpCookieContext {
    unsigned long size, version;
    const char* url; /* absolute HTTP(S); query/fragment do not affect path scope */
    const char* site_url; /* trusted top-level/initiator URL, NULL opaque/cross-site */
    __int64 now;
    unsigned int top_level_navigation; /* exactly 0/1 */
    unsigned int safe_method; /* exactly 0/1, GET or HEAD only */
    unsigned int script; /* 0 network, 1 document.cookie */
    unsigned int redirect_cross_site; /* trusted chain taint, exactly 0/1 */
} PHttpCookieContext;
PHTTP_API int PHttp_CookieJarCreate(const PHttpCookieJarOptions* options,
        PHttpCookieJarHandle* output);
PHTTP_API int PHttp_CookieJarSet(PHttpCookieJarHandle jar,
        const PHttpCookieContext* context, const char* value, unsigned int bytes);
PHTTP_API int PHttp_CookieJarGet(PHttpCookieJarHandle jar,
        const PHttpCookieContext* context, char* output, unsigned int capacity);
PHTTP_API int PHttp_CookieJarClear(PHttpCookieJarHandle jar);
PHTTP_API int PHttp_CookieJarClose(PHttpCookieJarHandle* jar);

/* Explicit session request. now is sampled once for this call. site_url and
 * navigation are fixed across redirects. Custom Cookie/Host/framing headers
 * denied. GET follows up to five redirects; POST follows 303 as GET only.
 * Authorization may not cross origins. HTTPS never downgrades. Response
 * Set-Cookie is processed before redirect/body. Rejected cookies are ignored.
 * old entry points retain their behavior and PHttpResponse layout.
 * Session APIs use normal response ownership and synchronous observer rules. */
PHTTP_API PHttpResponse* PHttp_GetSessionUrl(PHttpCookieJarHandle jar,
        const PHttpCookieContext* context, const char** headers,
        const PHttpObserver* observer);
PHTTP_API PHttpResponse* PHttp_PostSessionUrl(PHttpCookieJarHandle jar,
        const PHttpCookieContext* context, const char** headers,
        const char* body, int body_bytes, const PHttpObserver* observer);

/*
 * Perform a POST using the legacy host/port ABI.  Same conventions as
 * PHttp_Get.  Use PHttp_PostUrl/PHttp_PostUrlEx for an explicit scheme and a
 * non-default port.
 *
 * body     : raw request body bytes (typically JSON)
 * body_len : byte length of body. Pass -1 to use strlen(body).
 *
 * Caller is responsible for setting Content-Type header.
 */
PHTTP_API PHttpResponse* PHttp_Post(
    const char*  host,
    int          port,
    const char*  path,
    const char** headers,
    const char*  body,
    int          body_len
);

/* Progress-reporting POST; response progress has the same semantics as
 * PHttp_GetEx. Upload progress is not reported. */
PHTTP_API PHttpResponse* PHttp_PostEx(
    const char*           host,
    int                   port,
    const char*           path,
    const char**          headers,
    const char*           body,
    int                   body_len,
    PHttpProgressCallback progress,
    void*                 user_data
);

PHTTP_API PHttpResponse* PHttp_PostEx2(
    const char*           host,
    int                   port,
    const char*           path,
    const char**          headers,
    const char*           body,
    int                   body_len,
    PHttpProgressCallback progress,
    void*                 user_data,
    const PHttpObserver*  observer
);

/* URL-aware POST.  Scheme, default port, explicit port and redirect policy
 * follow the URL-aware GET contract. */
PHTTP_API PHttpResponse* PHttp_PostUrl(
    const char*           url,
    const char**          headers,
    const char*           body,
    int                   body_len
);

PHTTP_API PHttpResponse* PHttp_PostUrlEx(
    const char*           url,
    const char**          headers,
    const char*           body,
    int                   body_len,
    PHttpProgressCallback progress,
    void*                 user_data
);

PHTTP_API PHttpResponse* PHttp_PostUrlEx2(
    const char*           url,
    const char**          headers,
    const char*           body,
    int                   body_len,
    PHttpProgressCallback progress,
    void*                 user_data,
    const PHttpObserver*  observer
);

/* Copy the final absolute URL reached by a response, including the last
 * successful redirect target.  Fragments are excluded because they are
 * browser history state and are never sent on the wire.  The response
 * layout remains ABI-compatible; this additive query is the supported way
 * to retrieve the final URL.  Returns 0 on success.  Invalid input, an empty
 * final URL, or insufficient capacity returns non-zero and writes an empty
 * string without partial output. */
PHTTP_API int PHttp_ResponseGetFinalUrl(
    const PHttpResponse* response,
    char*                out_url,
    int                  out_url_capacity
);

/* Free a response returned by PHttp_Get / PHttp_Post. NULL-safe. */
PHTTP_API void PHttp_FreeResponse(PHttpResponse* resp);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_HTTP_H */
