/* Bounded HTTP cookie policy. Network and script callers share this owner. */
#include "positron_http.h"
#include "p_http_cookie.h"
#include "p_http_cache.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define COOKIE_MAGIC 0x50434a31UL
#define COOKIE_COUNT 64
#define COOKIE_TIME_MAX 253402300799i64
typedef struct Cookie {
    char name[128], value[2048], domain[256], path[1024];
    unsigned int used, host_only, secure, http_only, same_site;
    unsigned long order;
    __int64 expires; /* -1 session */
} Cookie;
struct PHttpCookieJar {
    unsigned long magic, serial, requests;
    CRITICAL_SECTION lock;
    int callback_active;
    PHttpCookieJarOptions options;
    Cookie entries[COOKIE_COUNT];
};
typedef char cookie_jar_budget_check[(sizeof(struct PHttpCookieJar) <= 256U * 1024U) ? 1 : -1];
typedef struct CookieUrl {
    char host[256], path[1024];
    int secure;
} CookieUrl;

static int cequal(const char* a, const char* b)
{
    unsigned char x, y;
    do {
        x = (unsigned char)*a++; y = (unsigned char)*b++;
        if (x >= 'A' && x <= 'Z') x += 'a' - 'A';
        if (y >= 'A' && y <= 'Z') y += 'a' - 'A';
        if (x != y) return 0;
    } while (x);
    return 1;
}
static int ctext(const char* value, unsigned int bytes)
{
    unsigned int i;
    for (i = 0; i < bytes; ++i)
        if ((unsigned char)value[i] < 32 || (unsigned char)value[i] >= 127) return 0;
    return 1;
}
static int curl(const char* url, CookieUrl* result)
{
    char canonical[PHTTP_URL_MAX];
    const char *start, *end, *path, *query, *colon;
    char scheme[6];
    unsigned int n, i;
    if (!url || strlen(url) >= PHTTP_URL_MAX) return 0;
    colon = strstr(url, "://");
    if (!colon || colon - url < 4 || colon - url > 5) return 0;
    n = (unsigned int)(colon - url); memcpy(scheme, url, n); scheme[n] = 0;
    if ((!cequal(scheme, "http") && !cequal(scheme, "https")) ||
            PHttp_ResolveReferenceUrl(NULL, url, canonical, sizeof(canonical))) return 0;
    if (!strncmp(canonical, "https://", 8)) { start = canonical + 8; result->secure = 1; }
    else if (!strncmp(canonical, "http://", 7)) { start = canonical + 7; result->secure = 0; }
    else return 0;
    path = strchr(start, '/');
    if (!path) return 0;
    colon = strchr(start, ':'); end = colon && colon < path ? colon : path;
    n = (unsigned int)(end - start);
    if (!n || n >= sizeof(result->host)) return 0;
    for (i = 0; i < n; ++i) {
        char c = start[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '.')) return 0;
        result->host[i] = c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
    }
    result->host[n] = 0;
    if (result->host[n - 1] == '.') return 0;
    query = strchr(path, '?');
    n = query ? (unsigned int)(query - path) : (unsigned int)strlen(path);
    if (!n || n >= sizeof(result->path)) return 0;
    memcpy(result->path, path, n); result->path[n] = 0;
    return ctext(result->path, n);
}
static int ccontext(const PHttpCookieContext* context, CookieUrl* url, int* same)
{
    CookieUrl site;
    if (!context || context->size != sizeof(*context) || context->version != 1 ||
            context->now < 0 || context->now > COOKIE_TIME_MAX ||
            context->top_level_navigation > 1 || context->safe_method > 1 || context->script > 1 || context->redirect_cross_site > 1 ||
            !curl(context->url, url) || (context->site_url && !curl(context->site_url, &site))) return 0;
    *same = context->site_url && !context->redirect_cross_site && url->secure == site.secure && !strcmp(url->host, site.host);
    return 1;
}
static int cdomain(const char* host, const char* domain)
{
    size_t h = strlen(host), d = strlen(domain);
    return h >= d && !strcmp(host + h - d, domain) && (h == d || host[h - d - 1] == '.');
}
static int cpath(const char* path, const char* scope)
{
    size_t p = strlen(path), s = strlen(scope);
    return p >= s && !memcmp(path, scope, s) &&
        (p == s || scope[s - 1] == '/' || path[s] == '/');
}
static void ctrim(char** text)
{
    char* end;
    while (**text == ' ' || **text == '\t') ++*text;
    end = *text + strlen(*text);
    while (end > *text && (end[-1] == ' ' || end[-1] == '\t')) --end;
    *end = 0;
}
/* Cookie-date tokens accept RFC1123, RFC850 and asctime delimiters. */
static int cdate(const char* value, __int64* result)
{
    char text[160], *p, *begin;
    int day = 0, month = 0, year = -1, hour = -1, minute = 0, second = 0;
    int n, i, leap, days_in_month;
    __int64 days;
    static const char* months[] = {"jan","feb","mar","apr","may","jun",
        "jul","aug","sep","oct","nov","dec"};
    static const int lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (strlen(value) >= sizeof(text)) return 0;
    strcpy(text, value); p = text;
    while (*p) {
        while (*p && !((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
                (*p >= 'a' && *p <= 'z'))) ++p;
        if (!*p) break;
        begin = p;
        while ((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
                (*p >= 'a' && *p <= 'z') || *p == ':') ++p;
        if (*p) *p++ = 0;
        if (strchr(begin, ':')) {
            int fields[3], field;
            char* token = begin;
            if (hour >= 0) continue;
            for (field = 0; field < 3; ++field) {
                fields[field] = 0; n = 0;
                while (*token >= '0' && *token <= '9') {
                    if (++n > 2) return 0;
                    fields[field] = fields[field] * 10 + *token++ - '0';
                }
                if (!n || (field < 2 ? *token++ != ':' : *token != 0)) return 0;
            }
            hour = fields[0]; minute = fields[1]; second = fields[2];
        } else if (begin[0] >= '0' && begin[0] <= '9') {
            n = 0;
            for (i = 0; begin[i]; ++i) {
                if (begin[i] < '0' || begin[i] > '9' || i >= 4) return 0;
                n = n * 10 + begin[i] - '0';
            }
            if (!day && i <= 2) day = n;
            else if (year < 0) year = n;
        } else if (!month && strlen(begin) == 3) {
            for (i = 0; i < 12; ++i) if (cequal(begin, months[i])) month = i + 1;
        }
    }
    if (year >= 0 && year <= 69) year += 2000;
    else if (year >= 70 && year <= 99) year += 1900;
    if (year < 1601 || year > 9999 || !month || hour < 0 || hour > 23 ||
            minute > 59 || second > 59 || minute < 0 || second < 0) return 0;
    leap = !(year % 4) && (year % 100 || !(year % 400));
    days_in_month = lengths[month - 1] + (month == 2 && leap);
    if (day < 1 || day > days_in_month) return 0;
    days = 0;
    for (i = 1970; i < year; ++i) days += 365 + (!(i % 4) && (i % 100 || !(i % 400)));
    for (i = year; i < 1970; ++i) days -= 365 + (!(i % 4) && (i % 100 || !(i % 400)));
    for (i = 1; i < month; ++i) days += lengths[i - 1] + (i == 2 && leap);
    *result = (days + day - 1) * 86400 + hour * 3600 + minute * 60 + second;
    if (*result < 0) *result = 0;
    return 1;
}
static int cparse(Cookie* cookie, const CookieUrl* url, const char* value,
        unsigned int bytes, __int64 now, int* domain_seen)
{
    char text[4097], *part, *next, *eq, *key, *val, *slash;
    unsigned int i;
    int max_age = 0, path_seen = 0;
    __int64 age = 0, expires = -1;
    if (!bytes || bytes > 4096 || !ctext(value, bytes)) return PHTTP_COOKIE_ARGUMENT;
    memcpy(text, value, bytes); text[bytes] = 0;
    memset(cookie, 0, sizeof(*cookie)); cookie->expires = -1;
    cookie->host_only = 1; cookie->same_site = 1; /* default Lax */
    strcpy(cookie->domain, url->host); strcpy(cookie->path, url->path);
    slash = strrchr(cookie->path, '/');
    if (slash == cookie->path) cookie->path[1] = 0;
    else if (slash) *slash = 0;
    part = text; next = strchr(part, ';'); if (next) *next++ = 0;
    eq = strchr(part, '=');
    if (!eq) return PHTTP_COOKIE_ARGUMENT;
    *eq++ = 0; ctrim(&part); ctrim(&eq);
    if (!*part || strlen(part) >= sizeof(cookie->name) || strlen(eq) >= sizeof(cookie->value))
        return PHTTP_COOKIE_LIMIT;
    for (i = 0; part[i]; ++i)
        if (part[i] <= 32 || strchr("()<>@,;:\\\"/[]?={}", part[i])) return PHTTP_COOKIE_ARGUMENT;
    for (i = 0; eq[i]; ++i)
        if (eq[i] <= 32 || eq[i] == '"' || eq[i] == ',' || eq[i] == '\\') return PHTTP_COOKIE_ARGUMENT;
    strcpy(cookie->name, part); strcpy(cookie->value, eq);
    while (next) {
        part = next; next = strchr(part, ';'); if (next) *next++ = 0;
        eq = strchr(part, '='); if (eq) *eq++ = 0;
        key = part; val = eq; ctrim(&key); if (val) ctrim(&val);
        if (cequal(key, "Secure")) cookie->secure = 1;
        else if (cequal(key, "HttpOnly")) cookie->http_only = 1;
        else if (cequal(key, "Partitioned")) return PHTTP_COOKIE_DENIED;
        else if (cequal(key, "Domain")) {
            if (!val || !*val) return PHTTP_COOKIE_DENIED;
            if (*val == '.') ++val;
            if (!*val || strlen(val) >= sizeof(cookie->domain)) return PHTTP_COOKIE_DENIED;
            for (i = 0; val[i]; ++i) {
                if (!((val[i] >= 'a' && val[i] <= 'z') || (val[i] >= 'A' && val[i] <= 'Z') ||
                        (val[i] >= '0' && val[i] <= '9') || val[i] == '-' || val[i] == '.'))
                    return PHTTP_COOKIE_DENIED;
                if (val[i] >= 'A' && val[i] <= 'Z') val[i] += 'a' - 'A';
            }
            if (val[i - 1] == '.' || !cdomain(url->host, val)) return PHTTP_COOKIE_DENIED;
            strcpy(cookie->domain, val); cookie->host_only = 0; *domain_seen = 1;
        } else if (cequal(key, "Path") && val && *val == '/') {
            if (strlen(val) >= sizeof(cookie->path)) return PHTTP_COOKIE_LIMIT;
            strcpy(cookie->path, val); path_seen = 1;
        } else if (cequal(key, "SameSite") && val) {
            cookie->same_site = cequal(val, "Strict") ? 2 : cequal(val, "None") ? 0 : 1;
        } else if (cequal(key, "Expires") && val) {
            cdate(val, &expires);
        } else if (cequal(key, "Max-Age") && val && *val) {
            const char* number = val;
            int negative = 0;
            __int64 parsed_age = 0;
            if (*number == '-') { negative = 1; ++number; }
            if (!*number) continue;
            for (; *number >= '0' && *number <= '9'; ++number) {
                if (parsed_age < COOKIE_TIME_MAX) parsed_age = parsed_age * 10 + *number - '0';
                if (parsed_age > COOKIE_TIME_MAX) parsed_age = COOKIE_TIME_MAX;
            }
            if (!*number) { max_age = 1; age = negative ? 0 : parsed_age; }
        }
    }
    cookie->expires = max_age ? (age > COOKIE_TIME_MAX - now ? COOKIE_TIME_MAX : now + age) : expires;
    if (cookie->secure && !url->secure) return PHTTP_COOKIE_DENIED;
    if (!cookie->same_site && !cookie->secure) return PHTTP_COOKIE_DENIED;
    if (!strncmp(cookie->name, "__Secure-", 9) && (!cookie->secure || !url->secure)) return PHTTP_COOKIE_DENIED;
    if (!strncmp(cookie->name, "__Host-", 7) &&
            (!cookie->secure || !cookie->host_only || !path_seen || strcmp(cookie->path, "/"))) return PHTTP_COOKIE_DENIED;
    return PHTTP_COOKIE_OK;
}
static int center(PHttpCookieJarHandle jar)
{
    if (!jar || jar->magic != COOKIE_MAGIC) return 0;
    EnterCriticalSection(&jar->lock);
    if (jar->callback_active) { LeaveCriticalSection(&jar->lock); return 0; }
    return 1;
}
PHTTP_API int PHttp_CookieJarCreate(const PHttpCookieJarOptions* options, PHttpCookieJarHandle* output)
{
    PHttpCookieJarHandle jar;
    if (!options || !output || options->size != sizeof(*options) || options->version != 1)
        return PHTTP_COOKIE_ARGUMENT;
    jar = (PHttpCookieJarHandle)calloc(1, sizeof(*jar));
    if (!jar) return PHTTP_COOKIE_MEMORY;
    jar->options = *options; jar->magic = COOKIE_MAGIC; InitializeCriticalSection(&jar->lock);
    *output = jar; return PHTTP_COOKIE_OK;
}
PHTTP_API int PHttp_CookieJarSet(PHttpCookieJarHandle jar, const PHttpCookieContext* context,
        const char* value, unsigned int bytes)
{
    Cookie cookie;
    CookieUrl url;
    int same, rc, domain_seen = 0, slot = -1, free_slot = -1, i, numeric = 1;
    if (!value || !ccontext(context, &url, &same)) return PHTTP_COOKIE_ARGUMENT;
    rc = cparse(&cookie, &url, value, bytes, context->now, &domain_seen);
    if (rc) return rc;
    if (context->script && cookie.http_only) return PHTTP_COOKIE_DENIED;
    if ((!same && cookie.same_site) && (context->script || !context->top_level_navigation))
        return PHTTP_COOKIE_DENIED;
    if (!center(jar)) return PHTTP_COOKIE_STATE;
    if (domain_seen) {
        for (i = 0; url.host[i]; ++i) if (url.host[i] != '.' &&
                (url.host[i] < '0' || url.host[i] > '9')) numeric = 0;
        jar->callback_active = 1;
        rc = !numeric && jar->options.is_public_suffix ?
            jar->options.is_public_suffix(jar->options.user_data, cookie.domain) : -1;
        jar->callback_active = 0;
        if (rc != 0) { LeaveCriticalSection(&jar->lock); return PHTTP_COOKIE_DENIED; }
    }
    for (i = 0; i < COOKIE_COUNT; ++i) {
        Cookie* old = &jar->entries[i];
        int live = old->used && (old->expires < 0 || old->expires > context->now);
        if (!live) { if (free_slot < 0) free_slot = i; continue; }
        if (!strcmp(old->name, cookie.name)) {
            if (!url.secure && old->secure &&
                    (cdomain(cookie.domain, old->domain) || cdomain(old->domain, cookie.domain)) &&
                    cpath(cookie.path, old->path)) { rc = PHTTP_COOKIE_DENIED; goto done; }
            if (!strcmp(old->domain, cookie.domain) && !strcmp(old->path, cookie.path)) {
                if (context->script && old->http_only) { rc = PHTTP_COOKIE_DENIED; goto done; }
                slot = i;
            }
        }
    }
    if (slot < 0) slot = free_slot;
    if (cookie.expires >= 0 && cookie.expires <= context->now) {
        if (slot >= 0) jar->entries[slot].used = 0;
        rc = PHTTP_COOKIE_OK; goto done;
    }
    if (slot < 0 || (jar->serial == 0xffffffffUL &&
            (!jar->entries[slot].used ||
             (jar->entries[slot].expires >= 0 && jar->entries[slot].expires <= context->now)))) {
        rc = PHTTP_COOKIE_LIMIT; goto done;
    }
    cookie.order = jar->entries[slot].used &&
        (jar->entries[slot].expires < 0 || jar->entries[slot].expires > context->now) ?
        jar->entries[slot].order : ++jar->serial;
    cookie.used = 1; jar->entries[slot] = cookie; rc = PHTTP_COOKIE_OK;
done:
    LeaveCriticalSection(&jar->lock); return rc;
}
PHTTP_API int PHttp_CookieJarGet(PHttpCookieJarHandle jar, const PHttpCookieContext* context,
        char* output, unsigned int capacity)
{
    CookieUrl url;
    int same, indices[COOKIE_COUNT], count = 0, i, j, index;
    unsigned int used = 0, bytes;
    if (!output || !capacity || !ccontext(context, &url, &same)) return PHTTP_COOKIE_ARGUMENT;
    if (!center(jar)) return PHTTP_COOKIE_STATE;
    for (i = 0; i < COOKIE_COUNT; ++i) {
        Cookie* c = &jar->entries[i];
        if (!c->used || (c->expires >= 0 && c->expires <= context->now) ||
                (c->secure && !url.secure) || (context->script && c->http_only) ||
                (c->host_only ? strcmp(c->domain, url.host) != 0 : !cdomain(url.host, c->domain)) ||
                !cpath(url.path, c->path)) continue;
        if (!context->script && !same && (c->same_site == 2 ||
                (c->same_site == 1 && !(context->top_level_navigation && context->safe_method)))) continue;
        j = count;
        while (j && (strlen(jar->entries[indices[j - 1]].path) < strlen(c->path) ||
                (strlen(jar->entries[indices[j - 1]].path) == strlen(c->path) &&
                 jar->entries[indices[j - 1]].order > c->order))) {
            indices[j] = indices[j - 1]; --j;
        }
        indices[j] = i; ++count;
    }
    for (index = 0; index < count; ++index) {
        Cookie* c = &jar->entries[indices[index]];
        bytes = (unsigned int)(strlen(c->name) + strlen(c->value) + 1 + (used ? 2 : 0));
        if (bytes >= PHTTP_COOKIE_HEADER_CAPACITY - used) {
            LeaveCriticalSection(&jar->lock); return PHTTP_COOKIE_LIMIT;
        }
        used += bytes;
    }
    if (capacity <= used) { LeaveCriticalSection(&jar->lock); return PHTTP_COOKIE_LIMIT; }
    used = 0;
    for (index = 0; index < count; ++index) {
        Cookie* c = &jar->entries[indices[index]];
        if (used) { output[used++] = ';'; output[used++] = ' '; }
        strcpy(output + used, c->name); used += (unsigned int)strlen(c->name); output[used++] = '=';
        strcpy(output + used, c->value); used += (unsigned int)strlen(c->value);
    }
    output[used] = 0; LeaveCriticalSection(&jar->lock); return PHTTP_COOKIE_OK;
}
PHTTP_API int PHttp_CookieJarClear(PHttpCookieJarHandle jar)
{
    if (!center(jar)) return PHTTP_COOKIE_STATE;
    if (jar->requests) { LeaveCriticalSection(&jar->lock); return PHTTP_COOKIE_STATE; }
    memset(jar->entries, 0, sizeof(jar->entries)); jar->serial = 0;
    LeaveCriticalSection(&jar->lock);
    phttp_cache_clear_jar(jar);
    return PHTTP_COOKIE_OK;
}
PHTTP_API int PHttp_CookieJarClose(PHttpCookieJarHandle* slot)
{
    PHttpCookieJarHandle jar;
    if (!slot) return PHTTP_COOKIE_ARGUMENT;
    jar = *slot; if (!jar) return PHTTP_COOKIE_OK;
    if (!center(jar)) return PHTTP_COOKIE_STATE;
    if (jar->requests) { LeaveCriticalSection(&jar->lock); return PHTTP_COOKIE_STATE; }
    jar->magic = 0; LeaveCriticalSection(&jar->lock); DeleteCriticalSection(&jar->lock);
    phttp_cache_clear_jar(jar);
    memset(jar, 0, sizeof(*jar)); free(jar); *slot = NULL; return PHTTP_COOKIE_OK;
}
int phttp_cookie_request_pin(PHttpCookieJarHandle jar, int acquire)
{
    if (!center(jar)) return PHTTP_COOKIE_STATE;
    if (acquire) {
        if (jar->requests == 16) { LeaveCriticalSection(&jar->lock); return PHTTP_COOKIE_LIMIT; }
        ++jar->requests;
    } else if (jar->requests) --jar->requests;
    LeaveCriticalSection(&jar->lock); return PHTTP_COOKIE_OK;
}
void phttp_cookie_receive(PHttpCookieJarHandle jar, const PHttpCookieContext* context,
        const char* headers, unsigned int bytes)
{
    unsigned int start = 0, end, value;
    if (!jar) return;
    while (start < bytes) {
        end = start;
        while (end + 1 < bytes && !(headers[end] == '\r' && headers[end + 1] == '\n')) ++end;
        if (end + 1 >= bytes) break;
        if (end - start > 11) {
            char name[12];
            memcpy(name, headers + start, 11); name[11] = 0;
            if (cequal(name, "Set-Cookie:")) {
                value = start + 11;
                while (value < end && (headers[value] == ' ' || headers[value] == '\t')) ++value;
                PHttp_CookieJarSet(jar, context, headers + value, end - value);
            }
        }
        start = end + 2;
    }
}
