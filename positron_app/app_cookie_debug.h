/* EXE-private Debug loopback server for HTTP cookie session selftest.
 * Excluded from Release builds. */
#ifndef POSITRON_APP_COOKIE_DEBUG_H
#define POSITRON_APP_COOKIE_DEBUG_H

#ifdef _DEBUG

typedef struct AppCookieDebugServer AppCookieDebugServer;

typedef struct AppCookieDebugStats {
    int login_posts;
    int account_unauth;
    int account_auth;
    int css_auth;
    int js_auth;
    int verify_ok;
    int logout_hits;
} AppCookieDebugStats;

AppCookieDebugServer *AppCookieDebug_Start(char *out_base_url, int base_cap);
void AppCookieDebug_GetStats(AppCookieDebugServer *server,
        AppCookieDebugStats *out_stats);
void AppCookieDebug_Stop(AppCookieDebugServer *server);

#endif /* _DEBUG */

#endif /* POSITRON_APP_COOKIE_DEBUG_H */
