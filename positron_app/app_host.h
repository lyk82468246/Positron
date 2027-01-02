/*
 * positron_app/app_host.h - private WM6 host state and lifecycle boundary.
 *
 * This header is application-private.  It owns no reusable browser semantic;
 * Core and Browser remain the owners of document, history and navigation
 * behavior.  The host context only groups platform handles and the lifetime
 * state needed to connect those public APIs to one WM6 window.
 */

#ifndef POSITRON_APP_HOST_H
#define POSITRON_APP_HOST_H

#include <windows.h>
#include <aygshell.h>

#include "positron_browser.h"
#include "positron_http.h"

#define APP_HOST_URL_MAX       2048
#define APP_HOST_FOCUS_ID_MAX  128
#define APP_HOST_FOCUS_MAX     48
#define APP_HOST_CONTENT_TYPE_MAX 256
#define APP_HOST_TITLE_MAX     256

typedef struct AppNavigationRequest AppNavigationRequest;
typedef struct AppNavigationResource AppNavigationResource;
typedef struct AppScriptContext AppScriptContext;
struct AppRuntimeApp;

struct AppNavigationRequest {
    /* Borrowed process owner, retained until every navigation worker joins. */
    struct AppRuntimeApp *runtime_app;
    PHttpCookieJarHandle cookie_jar;
    HWND hwnd;
    HANDLE candidate;
    HANDLE worker_thread;
    HANDLE resource_transaction;
    AppNavigationRequest *retired_next;
    unsigned long generation;
    unsigned long owner_tab_id;
    int history_mode;
    int history_target;
    int resource_index;
    AppNavigationResource *resources;
    int resource_count;
    int resource_policy;
    unsigned int resource_role_mask;
    HANDLE document_candidate;
    HANDLE stylesheet_candidate;
    AppScriptContext *script_candidate;
    int worker_stage;
    int worker_resume_stage;
    int commit_stage;
    /* Candidate-specific one-shot UI timer. No queued request pointer. */
    UINT script_timer_id;
    /* Worker completion received while this tab is hidden. UI consumes it
     * on activation; the request stays owned by its original host. */
    int completion_pending;
    /* Captured before worker start; never reads the active tab on a worker. */
    int transport_available;
    /* Policy captured when this navigation is accepted, not at commit. */
    int javascript_enabled;
    /* Atomic worker-to-UI presentation only; no candidate decisions. */
    LONG loading_phase;
    int image_scan_found;
    int image_scan_fetched;
    int script_resource_bytes;
    int script_count;
    DWORD nav_started_tick;
    DWORD worker_started_tick;
    DWORD doc_fetch_ms;
    DWORD parse_ms;
    DWORD script_fetch_ms;
    DWORD script_init_ms;
    DWORD script_exec_ms;
    DWORD style_fetch_ms;
    DWORD style_compute_ms;
    DWORD image_fetch_ms;
    DWORD image_decode_ms;
    DWORD layout_ms;
    int resource_registration_failed;
    int worker_succeeded;
    int worker_failure_class;
    int worker_status_code;
    int implicit_https_fallback;
    int method;
    char *body;
    int body_bytes;
    char content_type[APP_HOST_CONTENT_TYPE_MAX];
    char url[APP_HOST_URL_MAX];
    char site_url[APP_HOST_URL_MAX];
    int ui_snapshot_valid;
    char committed_url[APP_HOST_URL_MAX];
    WCHAR committed_caption[APP_HOST_TITLE_MAX];
};

typedef struct AppHostContext {
    /* UI routing identity, never reused when a stable slot is recycled. */
    unsigned long tab_id;
    HWND window;
    HWND address;
    HWND page_window;
    HWND menu_bar;
    WNDPROC address_original_proc;
    SHACTIVATEINFO shell_activate;
    HINSTANCE instance;

    HANDLE document;
    HANDLE stylesheet;
    AppScriptContext *script;
    HANDLE history;
    /* Browser identity bound to the visible GET document; zero for POST. */
    unsigned long history_document_id;
    int core_initialized;
    int http_initialized;

    AppNavigationRequest *navigation_request;
    AppNavigationRequest *retired_navigation;
    LONG navigation_generation;
    int navigation_closing;

    int page_kind;
    int page_width;
    int page_height;
    int document_width;
    int document_height;
    int scroll_x;
    int scroll_y;
    int dpi;
    int nav_focus_index;
    int focus_index;
    int focus_count;
    const char *focus_ids[APP_HOST_FOCUS_MAX];
    char internal_focus_ids[APP_HOST_FOCUS_MAX][APP_HOST_FOCUS_ID_MAX];
    char focus_id[APP_HOST_FOCUS_ID_MAX];
    char current_url[APP_HOST_URL_MAX];
} AppHostContext;

void AppHostContext_Init(AppHostContext *context);
void AppHostContext_SetInstance(AppHostContext *context, HINSTANCE instance);
void AppHostContext_SetWindow(AppHostContext *context, HWND window);
void AppHostContext_SetCoreInitialized(AppHostContext *context, int initialized);
void AppHostContext_SetHttpInitialized(AppHostContext *context, int initialized);
void AppHostContext_SetHistory(AppHostContext *context, HANDLE history);
void AppHostContext_SetAddress(AppHostContext *context, HWND address,
        WNDPROC original_proc);
void AppHostContext_SetPageWindow(AppHostContext *context, HWND page_window);
void AppHostContext_SetMenuBar(AppHostContext *context, HWND menu_bar);
int AppHostContext_ReplacePage(AppHostContext *context, HANDLE document,
        HANDLE stylesheet, int page_kind, const char *url);
int AppHostContext_ReplacePageWithScript(AppHostContext *context,
        HANDLE document, HANDLE stylesheet, AppScriptContext *script,
        int page_kind, const char *url);
void AppHostContext_ReleasePage(AppHostContext *context);
void AppHostContext_Shutdown(AppHostContext *context);

#endif /* POSITRON_APP_HOST_H */
