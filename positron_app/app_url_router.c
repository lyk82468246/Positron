/*
 * positron_app/app_url_router.c - private scheme classification and network
 * reference routing for the WM6 application shell.
 *
 * Strictly C89 compatible (VS2008 SP1 / WM6 ARMV4I / CE 5.0 / Win32).
 */

#include <string.h>

#include "app_url_router.h"
#include "positron_http.h"

static int app_url_ascii_prefix_equal(const char *value, const char *prefix)
{
    unsigned char value_char;
    unsigned char prefix_char;

    if (value == NULL || prefix == NULL) {
        return 0;
    }
    while (*prefix != '\0') {
        value_char = (unsigned char) *value++;
        if (value_char == '\0') {
            return 0;
        }
        prefix_char = (unsigned char) *prefix++;
        if (value_char >= 'A' && value_char <= 'Z') {
            value_char = (unsigned char) (value_char + ('a' - 'A'));
        }
        if (prefix_char >= 'A' && prefix_char <= 'Z') {
            prefix_char = (unsigned char) (prefix_char + ('a' - 'A'));
        }
        if (value_char != prefix_char) {
            return 0;
        }
    }
    return 1;
}

static int app_url_scheme_character(int character, int first)
{
    if ((character >= 'A' && character <= 'Z') ||
            (character >= 'a' && character <= 'z')) {
        return 1;
    }
    if (!first && ((character >= '0' && character <= '9') ||
            character == '+' || character == '-' || character == '.')) {
        return 1;
    }
    return 0;
}

static int app_url_hex_val(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int app_url_is_drive_path(const char *s)
{
    if (s == NULL) return 0;
    return (((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) &&
            s[1] == ':' && (s[2] == '\\' || s[2] == '/')) ? 1 : 0;
}

AppUrlSchemeKind AppUrlRouter_ClassifyScheme(const char *url)
{
    const char *cursor;

    if (url == NULL) {
        return APP_URL_SCHEME_RELATIVE;
    }
    while (*url == ' ' || *url == '\t' || *url == '\r' ||
            *url == '\n' || *url == '\f' || *url == '\v') {
        url++;
    }
    /* Windows drive letter path "C:\..." is not a URL scheme. */
    if (app_url_is_drive_path(url)) {
        return APP_URL_SCHEME_RELATIVE;
    }
    if (!app_url_scheme_character((unsigned char) url[0], 1)) {
        return APP_URL_SCHEME_RELATIVE;
    }
    cursor = url + 1;
    while (app_url_scheme_character((unsigned char) *cursor, 0)) {
        cursor++;
    }
    if (*cursor != ':') {
        return APP_URL_SCHEME_RELATIVE;
    }
    if (app_url_ascii_prefix_equal(url, "positron:")) {
        return APP_URL_SCHEME_POSITRON;
    }
    if (app_url_ascii_prefix_equal(url, "http:")) {
        return APP_URL_SCHEME_HTTP;
    }
    if (app_url_ascii_prefix_equal(url, "https:")) {
        return APP_URL_SCHEME_HTTPS;
    }
    if (app_url_ascii_prefix_equal(url, "app:")) {
        return APP_URL_SCHEME_APP;
    }
    if (app_url_ascii_prefix_equal(url, "file:")) {
        return APP_URL_SCHEME_FILE;
    }
    return APP_URL_SCHEME_OTHER;
}

int AppUrlRouter_ResolveNetworkReference(const char *base_url,
        const char *reference, char *out_url, int out_capacity)
{
    AppUrlSchemeKind base_scheme;
    AppUrlSchemeKind reference_scheme;

    if (reference == NULL || out_url == NULL || out_capacity <= 1) {
        return 1;
    }
    reference_scheme = AppUrlRouter_ClassifyScheme(reference);
    if (reference_scheme == APP_URL_SCHEME_APP ||
            reference_scheme == APP_URL_SCHEME_POSITRON ||
            reference_scheme == APP_URL_SCHEME_FILE ||
            reference_scheme == APP_URL_SCHEME_OTHER) {
        return 1;
    }
    if (reference_scheme == APP_URL_SCHEME_HTTP ||
            reference_scheme == APP_URL_SCHEME_HTTPS) {
        /* An absolute network URL does not inherit a local positron:// base. */
        return PHttp_ResolveReferenceUrl(NULL, reference, out_url,
                out_capacity);
    }
    base_scheme = AppUrlRouter_ClassifyScheme(base_url);
    if (base_scheme == APP_URL_SCHEME_APP ||
            base_scheme == APP_URL_SCHEME_POSITRON ||
            base_scheme == APP_URL_SCHEME_FILE ||
            base_scheme == APP_URL_SCHEME_OTHER) {
        return 1;
    }
    return PHttp_ResolveReferenceUrl(base_url, reference, out_url,
            out_capacity);
}

static int app_url_is_ipv4(const char *host, int len)
{
    int i;
    int dots;
    int val;
    int digits;

    if (host == NULL || len < 7 || len > 15) return 0;
    dots = 0;
    val = 0;
    digits = 0;
    for (i = 0; i < len; ++i) {
        char c = host[i];
        if (c >= '0' && c <= '9') {
            val = val * 10 + (c - '0');
            digits++;
            if (digits > 3 || val > 255) return 0;
        } else if (c == '.') {
            if (digits == 0) return 0;
            dots++;
            val = 0;
            digits = 0;
        } else {
            return 0;
        }
    }
    return (dots == 3 && digits > 0) ? 1 : 0;
}

int AppUrlRouter_ShouldDefaultHttp(const char *bare_host_reference)
{
    const char *p;
    const char *host_start;
    const char *host_end;
    const char *port_start;
    int host_len;

    if (bare_host_reference == NULL || bare_host_reference[0] == '\0') {
        return 0;
    }
    p = bare_host_reference;
    /* Bracketed IPv6 literal e.g. [::1] or [::1]:8080 */
    if (*p == '[') {
        return 1;
    }
    host_start = p;
    host_end = NULL;
    port_start = NULL;
    while (*p != '\0' && *p != '/' && *p != '?' && *p != '#') {
        if (*p == ':' && host_end == NULL) {
            host_end = p;
            port_start = p + 1;
        }
        p++;
    }
    if (host_end == NULL) {
        host_end = p;
    }
    host_len = (int) (host_end - host_start);
    if (host_len <= 0) {
        return 0;
    }
    if (host_len == 9 && app_url_ascii_prefix_equal(host_start, "localhost")) {
        return 1;
    }
    if (app_url_is_ipv4(host_start, host_len)) {
        return 1;
    }
    /* Explicit non-443 port (e.g. myhost:8080, example.com:80) -> default http:// */
    if (port_start != NULL && port_start < p) {
        unsigned int port = 0;
        const char *q = port_start;
        while (q < p && *q >= '0' && *q <= '9') {
            port = port * 10U + (unsigned int) (*q - '0');
            if (port > 65535U) break;
            q++;
        }
        if (q == p && port > 0U && port <= 65535U && port != 443U) {
            return 1;
        }
    }
    return 0;
}

int AppUrlRouter_LooksLikeLocalPathOrFileUrl(const char *input)
{
    if (input == NULL) return 0;
    while (*input == ' ' || *input == '\t' || *input == '\r' || *input == '\n') {
        input++;
    }
    if (input[0] == '\0') return 0;
    if (app_url_ascii_prefix_equal(input, "file:")) return 1;
    if (input[0] == '\\') return 1;
    if (app_url_is_drive_path(input)) return 1;
    return 0;
}

int AppUrlRouter_NormalizeFileUrl(const char *input, char *out_url,
        int out_capacity)
{
    const char *p;
    int pos;
    int has_content;

    if (input == NULL || out_url == NULL || out_capacity <= 10) {
        return 1;
    }
    while (*input == ' ' || *input == '\t' || *input == '\r' || *input == '\n') {
        input++;
    }
    p = input;
    if (app_url_ascii_prefix_equal(p, "file://")) {
        p += 7;
        /* Strip optional "localhost" authority in file://localhost/... */
        if (app_url_ascii_prefix_equal(p, "localhost/") ||
                app_url_ascii_prefix_equal(p, "localhost\\")) {
            p += 9;
        }
    } else if (app_url_ascii_prefix_equal(p, "file:")) {
        p += 5;
    } else if (p[0] != '\\' && !app_url_is_drive_path(p)) {
        return 1;
    }
    while (*p == '/' || *p == '\\') {
        p++;
    }
    if (*p == '\0') {
        return 1;
    }

    memcpy(out_url, "file:///", 8);
    pos = 8;
    has_content = 0;
    while (*p != '\0') {
        unsigned char c = (unsigned char) *p++;
        if (c < 32 || c == 127) {
            return 1;
        }
        if (c == '\\') {
            c = '/';
        }
        if (c == '/' && pos > 8 && out_url[pos - 1] == '/') {
            continue;
        }
        if (pos + 1 >= out_capacity) {
            return 1;
        }
        out_url[pos++] = (char) c;
        if (c != '/') {
            has_content = 1;
        }
    }
    while (pos > 8 && (out_url[pos - 1] == ' ' || out_url[pos - 1] == '\t')) {
        pos--;
    }
    if (!has_content || pos <= 8) {
        return 1;
    }
    out_url[pos] = '\0';
    return 0;
}

int AppUrlRouter_FileUrlToLocalPath(const char *file_url, char *out_path,
        int out_capacity)
{
    const char *p;
    int pos;
    int has_drive;

    if (file_url == NULL || out_path == NULL || out_capacity <= 2) {
        return 1;
    }
    if (AppUrlRouter_ClassifyScheme(file_url) == APP_URL_SCHEME_FILE) {
        p = file_url + 5;
        if (p[0] == '/' && p[1] == '/') {
            p += 2;
            if (app_url_ascii_prefix_equal(p, "localhost/") ||
                    app_url_ascii_prefix_equal(p, "localhost\\")) {
                p += 9;
            }
        }
        while (*p == '/' || *p == '\\') {
            p++;
        }
    } else if (file_url[0] == '\\') {
        p = file_url + 1;
    } else if (app_url_is_drive_path(file_url)) {
        p = file_url;
    } else {
        return 1;
    }
    if (*p == '\0') {
        return 1;
    }

    has_drive = app_url_is_drive_path(p);
    pos = 0;
    if (!has_drive) {
        out_path[pos++] = '\\';
    }
    while (*p != '\0' && *p != '?' && *p != '#') {
        unsigned char c;
        if (*p == '%' && p[1] != '\0' && p[2] != '\0') {
            int hi = app_url_hex_val((unsigned char) p[1]);
            int lo = app_url_hex_val((unsigned char) p[2]);
            if (hi >= 0 && lo >= 0) {
                c = (unsigned char) ((hi << 4) | lo);
                p += 3;
            } else {
                c = (unsigned char) *p++;
            }
        } else {
            c = (unsigned char) *p++;
        }
        if (c == '\0' || c < 32 || c == 127) {
            return 1;
        }
        if (c == '/') {
            c = '\\';
        }
        if (pos + 1 >= out_capacity) {
            return 1;
        }
        out_path[pos++] = (char) c;
    }
    if (pos == 0 || (pos == 1 && out_path[0] == '\\')) {
        return 1;
    }
    out_path[pos] = '\0';
    return 0;
}
