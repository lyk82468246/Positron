/*
 * positron_app/app_url_router.h - private scheme classification and network
 * reference routing for the WM6 application shell.
 *
 * This is not a public URL ABI.  The application owns scheme dispatch:
 * positron:// is local to the EXE, file:// is strictly user-initiated local
 * access (never resolved from remote documents), http(s) references are
 * delegated to positron_http.dll, and unsupported explicit schemes fail closed.
 */

#ifndef POSITRON_APP_URL_ROUTER_H
#define POSITRON_APP_URL_ROUTER_H

typedef enum AppUrlSchemeKind {
    APP_URL_SCHEME_RELATIVE = 0,
    APP_URL_SCHEME_POSITRON,
    APP_URL_SCHEME_HTTP,
    APP_URL_SCHEME_HTTPS,
    APP_URL_SCHEME_OTHER,
    APP_URL_SCHEME_APP,
    APP_URL_SCHEME_FILE
} AppUrlSchemeKind;

AppUrlSchemeKind AppUrlRouter_ClassifyScheme(const char *url);
int AppUrlRouter_ResolveNetworkReference(const char *base_url,
        const char *reference, char *out_url, int out_capacity);

/* Returns 1 if a bare-host address (no explicit scheme) should default to
 * http:// instead of https:// (IPv4/IPv6 literal, localhost, or explicit
 * non-443 port). */
int AppUrlRouter_ShouldDefaultHttp(const char *bare_host_reference);

/* Returns 1 if `input` is an explicit file:// URL or local absolute path
 * (\Storage Card\... on WinCE or X:\... on Win32). */
int AppUrlRouter_LooksLikeLocalPathOrFileUrl(const char *input);

/* Normalizes a file:// URL or local absolute path into canonical UTF-8
 * "file:///..." form (forward slashes, no control chars). Returns 0 on OK. */
int AppUrlRouter_NormalizeFileUrl(const char *input, char *out_url,
        int out_capacity);

/* Converts a canonical "file:///..." URL (with optional %XX percent escapes)
 * into a native local path (\Storage Card\... or X:\...). Returns 0 on OK. */
int AppUrlRouter_FileUrlToLocalPath(const char *file_url, char *out_path,
        int out_capacity);

#endif /* POSITRON_APP_URL_ROUTER_H */
