/*
 * positron_tls.h - Public API for Positron TLS module.
 * Target: Windows Mobile 6 Professional (WinCE 5.2, ARMV4I).
 *
 * Public strings and file paths are UTF-8. Opaque HANDLE values must only be
 * released by their matching PTls_*Close function.
 */

#ifndef POSITRON_TLS_H
#define POSITRON_TLS_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef POSITRON_TLS_EXPORTS
#  define PTLS_API __declspec(dllexport)
#else
#  define PTLS_API __declspec(dllimport)
#endif

#define PTLS_ABI_VERSION 2
#define PTLS_FINGERPRINT_HEX_CAPACITY 65

/* Additive bounded transport used by streaming protocol adapters. Legacy
 * PTls_Connect/Read/Write behavior and ABI are unchanged. */
#define PTLS_TRANSPORT_VERSION 1
#define PTLS_TRANSPORT_VERSION_2 2
#define PTLS_TRANSPORT_MAX_TIMEOUT_MS 300000UL
#define PTLS_TRANSPORT_OK 0
#define PTLS_TRANSPORT_ARGUMENT -1
#define PTLS_TRANSPORT_CANCELLED -2
#define PTLS_TRANSPORT_TIMEOUT -3
#define PTLS_TRANSPORT_IO -4
#define PTLS_TRANSPORT_TLS -5
#define PTLS_TRANSPORT_DNS -6
#define PTLS_TRANSPORT_LIMIT -7
#define PTLS_TRANSPORT_MEMORY -8

typedef struct PTlsTransportOptions {
    unsigned long size;
    unsigned long version;
    int use_tls;       /* 0 raw TCP for protocol adapters; 1 TLS. */
    int verify_peer;   /* TLS: 1 chain + hostname, 0 diagnostics only. */
    unsigned long timeout_ms; /* lifetime: v1 1..120000, v2 1..300000. */
    HANDLE cancel_event; /* borrowed manual-reset event; NULL allowed. */
} PTlsTransportOptions;

/* Additive, request-scoped transport observation used by higher-level
 * protocols such as positron_http.  The existing connect entry points and
 * PTLS_ABI_VERSION remain unchanged.  RESOLVING_NAME is emitted only for a
 * DNS name (not an IPv4 literal); CONNECTING is emitted before the socket
 * operation and TLS_HANDSHAKE before the mbedTLS handshake. */
#define PTLS_CONNECT_OBSERVER_VERSION 1
#define PTLS_CONNECT_OBSERVER_HOST_CAPACITY 256

typedef enum PTlsConnectPhase {
    PTLS_CONNECT_PHASE_RESOLVING_NAME = 1,
    PTLS_CONNECT_PHASE_CONNECTING = 2,
    PTLS_CONNECT_PHASE_TLS_HANDSHAKE = 3
} PTlsConnectPhase;

typedef struct PTlsConnectObserverEvent {
    unsigned int size;
    unsigned int version;
    int          phase;
    int          port;
    char         host[PTLS_CONNECT_OBSERVER_HOST_CAPACITY];
} PTlsConnectObserverEvent;

typedef void (*PTlsConnectObserverCallback)(
    const PTlsConnectObserverEvent* event,
    void*                            user_data
);

typedef struct PTlsConnectObserver {
    unsigned int                 size;
    unsigned int                 version;
    PTlsConnectObserverCallback callback;
    void*                        user_data;
} PTlsConnectObserver;

/* Open/read/write/close execute on one worker thread. Only SetEvent on the
 * borrowed cancel_event may run concurrently. Never close that event or call
 * Cleanup/Close/unload while an operation is active. Nonblocking socket waits
 * poll cancellation/deadline in <=50ms slices (not a wall-clock guarantee for
 * TLS crypto or user callbacks). DNS is isolated in <=4 copied-data resolver
 * jobs per process; cancellation/deadline returns without waiting for the OS
 * resolver. A late DNS job owns its Winsock reference, DLL pin and event until
 * completion, and never references options, observer or transport. Saturation
 * fails with LIMIT rather than adding unbounded threads. HTTP semantics and
 * proxy policy do not belong here. raw TCP is direct, not WinInet/proxy aware.
 * out_error is caller-owned, required for Open; no process-global error parse.
 * Read/Write return byte count, 0 EOF for Read, or a TRANSPORT_* negative code.
 * Close does not wait for a TLS close_notify exchange. Handles from this family
 * must not be passed to legacy PTls_Read/Write/Close. */
PTLS_API HANDLE PTls_TransportOpenEx(const char* host, int port,
        const PTlsTransportOptions* options,
        const PTlsConnectObserver* observer, int* out_error);
PTLS_API int PTls_TransportRead(HANDLE transport, char* buffer, int bytes);
PTLS_API int PTls_TransportWrite(HANDLE transport, const char* buffer, int bytes);
PTLS_API void PTls_TransportClose(HANDLE transport);

#define PTLS_SERVER_REQUIRE_CLIENT_CERT 0x0001u

/* Available before PTls_Init. Older DLLs do not export this symbol. */
PTLS_API int PTls_GetAbiVersion(void);

/* Initialize Winsock, global TLS state, the embedded CA bundle, and
 * (best-effort) a CryptoAPI random-number provider. Idempotent. */
PTLS_API BOOL  PTls_Init(void);

/* Tear down everything PTls_Init created. */
PTLS_API void  PTls_Cleanup(void);

/* Append a PEM-encoded root certificate to the trust chain used by
 * PTls_ConnectVerified. Multiple roots can be added; for an enterprise
 * CA bundle, concatenate them in the PEM string. Returns FALSE on
 * parse failure (PTls_LastError describes it). NOT thread-safe; call
 * during process startup before issuing any PTls_ConnectVerified. */
PTLS_API BOOL  PTls_AddRootCA(const char* pem);

/* Resolve host, open TCP socket, perform TLS 1.2 handshake WITHOUT
 * certificate verification. Returned handle is fully usable. Reserved
 * for diagnostic / self-signed scenarios; new code SHOULD prefer
 * PTls_ConnectVerified. */
PTLS_API HANDLE PTls_Connect(const char* host, int port);

/* Same as PTls_Connect but verifies the server certificate chain
 * against the embedded CA bundle (plus any roots added via
 * PTls_AddRootCA) AND verifies that the server's certificate matches
 * `host`. On failure returns NULL; PTls_LastError contains a verify
 * info string. */
PTLS_API HANDLE PTls_ConnectVerified(const char* host, int port);

/* Additive observer variants.  The observer is copied for the duration of
 * this synchronous call; event storage is borrowed until the callback
 * returns.  It is an observation hook only: callbacks must not re-enter or
 * clean up the TLS module.  NULL preserves the old unobserved behavior.
 * TLS does not emit a terminal event; the caller observes connect failure
 * from the return value and its existing PTls_LastError path. */
PTLS_API HANDLE PTls_ConnectEx(const char* host, int port,
                               const PTlsConnectObserver* observer);
PTLS_API HANDLE PTls_ConnectVerifiedEx(const char* host, int port,
                                       const PTlsConnectObserver* observer);

/* Load a PEM certificate/private-key pair, or create an ECDSA P-256
 * self-signed identity when neither file exists. A one-file, malformed, or
 * mismatched pair fails without replacing either target. PTls_Init must have
 * succeeded. The identity must outlive every listener/connection using it. */
PTLS_API HANDLE PTls_IdentityLoadOrCreate(const char* cert_path_utf8,
                                          const char* key_path_utf8);

/* Release an unused identity. NULL-safe. */
PTLS_API void PTls_IdentityClose(HANDLE hIdentity);

/* Copy the identity certificate DER SHA-256 as 64 uppercase hex characters
 * plus NUL. out_capacity must be at least
 * PTLS_FINGERPRINT_HEX_CAPACITY. */
PTLS_API BOOL PTls_IdentityFingerprint(HANDLE hIdentity,
                                       char* out_hex,
                                       int out_capacity);

/* Bind an IPv4 TLS listener. The current ABI accepts ports 1..65535.
 * handshake_timeout_ms applies to each accepted TLS handshake. */
PTLS_API HANDLE PTls_ServerListen(HANDLE hIdentity,
                                  int port,
                                  unsigned int flags,
                                  int handshake_timeout_ms);

/* Accept one TCP peer and finish its TLS handshake. Only one Accept may be
 * active per listener. remote_ip_utf8 is optional; when supplied its capacity
 * must be at least 16. remote_port is optional. Before processing application
 * data, an authenticated server should compare PTls_PeerFingerprint with its
 * own pairing database. A concurrent ServerClose interrupts the blocking
 * accept/handshake. */
PTLS_API HANDLE PTls_ServerAccept(HANDLE hListener,
                                  char* remote_ip_utf8,
                                  int remote_ip_capacity,
                                  int* remote_port);

/* Stop listening, interrupt an active ServerAccept, wait for it to leave the
 * listener, then release the listener. Existing accepted connections remain
 * valid. NULL-safe. */
PTLS_API void PTls_ServerClose(HANDLE hListener);

/* Connect using a peer identity rather than the Internet CA model. The local
 * identity certificate is sent to the server. A non-empty fingerprint must be
 * exactly 64 hexadecimal digits and is checked against the peer certificate
 * before this function returns. NULL/empty enables discovery-only TOFU and
 * does not authenticate which device answered. timeout_ms covers TCP connect
 * and TLS handshake after name resolution. */
PTLS_API HANDLE PTls_ConnectPeer(const char* host_utf8,
                                 int port,
                                 HANDLE hIdentity,
                                 const char* expected_fingerprint,
                                 int timeout_ms);

/* Copy the connected peer leaf-certificate DER SHA-256 using the same output
 * format as PTls_IdentityFingerprint. */
PTLS_API BOOL PTls_PeerFingerprint(HANDLE hConn,
                                   char* out_hex,
                                   int out_capacity);

/* Returns bytes written, or negative on error. */
PTLS_API int   PTls_Write(HANDLE hConn, const char* buf, int len);

/* Returns bytes read, 0 on clean shutdown, negative on error. */
PTLS_API int   PTls_Read(HANDLE hConn, char* buf, int len);

/* Closes TLS, closes socket, frees handle. NULL-safe. */
PTLS_API void  PTls_Close(HANDLE hConn);

/* Legacy borrowed process-global buffer. Concurrent callers should use
 * PTls_CopyLastError instead. */
PTLS_API const char* PTls_LastError(void);

/* Copy an atomic snapshot of the latest process-wide error. Returns bytes
 * copied excluding NUL, or a negative value for invalid arguments. */
PTLS_API int PTls_CopyLastError(char* out_utf8, int out_capacity);

#ifdef __cplusplus
}
#endif

#endif /* POSITRON_TLS_H */
