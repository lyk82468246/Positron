/*
 * positron_app/main.c - the first independent Positron browser shell.
 *
 * This is an application consumer, not a second browser engine.  The shell
 * owns the WM6 window, native command controls, input routing and navigation
 * policy.  Page parsing, styling, layout, painting and bounded focus/link
 * queries cross the public positron_core.dll ABI.  Browser history and the
 * navigation candidate/resource transaction cross the public
 * positron_browser.dll ABI.
 *
 * The built-in pages remain available when the network is unavailable.  A
 * network page is fetched on a worker and is not made visible until its
 * candidate has passed the Browser commit gate and the Core document has been
 * parsed, styled and laid out.
 */

#include <windows.h>
#ifdef _WIN32_WCE
#include "positron_ce5_compat.h"
#endif
#include <aygshell.h>
#include <commdlg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "app_shell_compat.h"
#include "app_file_picker.h"
#include "app_debug.h"
#ifdef _DEBUG
#include "app_cookie_debug.h"
#endif
#include "app_runtime_platform.h"
#include "app_runtime_app.h"
#include "app_runtime_icon.h"
#include "app_runtime_shortcut.h"
#include "../positron_archive/positron_archive.h"
#include "app_pxi.h"
#include "app_settings_store.h"
#include "app_downloads.h"
#include "app_media_loader.h"
#include "app_media_player.h"
#include "app_page_media.h"
#include "app_settings_services.h"
#include "app_host.h"
#include "app_tabs.h"
#include "app_loading.h"
#include "app_address_bar.h"
#include "app_controls.h"
#include "app_input.h"
#include "app_script.h"
#include "app_forms.h"
#include "app_resources.h"
#include "app_url_router.h"
#include "app_internal_pages.h"
#include "app_i18n.h"
#include "positron_core.h"
#include "positron_browser.h"
#include "positron_script.h"
#include "positron_http.h"
#include "positron_accel_loader.h"
#include "resource.h"

static PositronAccelMode g_startup_accel_mode = POSITRON_ACCEL_MODE_AUTO;
static AppMediaPlayer *g_media_player = NULL;
static char g_startup_play_target[APP_HOST_URL_MAX];

#ifndef WS_EX_CONTROLPARENT
#define WS_EX_CONTROLPARENT 0x00010000L
#endif

#define APP_URL_MAX             APP_HOST_URL_MAX
#define APP_WIDE_TEXT_MAX       1024
#define APP_FOCUS_ID_MAX        APP_HOST_FOCUS_ID_MAX
#define APP_FOCUS_MAX           APP_HOST_FOCUS_MAX
#define APP_PAGE_CLASS_NAME     L"PositronBrowserPage"
#define APP_CORE_FOCUS_FLAGS \
        (PCORE_FOCUS_FLAG_INCLUDE_FILE | PCORE_FOCUS_FLAG_VISUAL_BOX)

#define APP_ADDRESS_PADDING      2
#define APP_COMMAND_FALLBACK_HEIGHT 26

#define APP_ID_ADDRESS            100

#define APP_PAGE_WELCOME            APP_I18N_PAGE_WELCOME
#define APP_PAGE_CONTROLS           APP_I18N_PAGE_CONTROLS
#define APP_URL_WELCOME             "positron://welcome"
#define APP_URL_CONTROLS            "positron://controls"

#define APP_HISTORY_NEW             1
#define APP_HISTORY_TARGET          2
#define APP_HISTORY_REFRESH         3
#define APP_HISTORY_REPLACE         4

#define APP_WM_ADDRESS_GO       (WM_APP + 1)
#define APP_WM_ADDRESS_CANCEL   (WM_APP + 2)
#define APP_WM_NAV_DONE         (WM_APP + 3)
#define APP_WM_SCRIPT_NAVIGATE  (WM_APP + 4)
#define APP_WM_CONTROLS_REFRESH (WM_APP + 5)
#define APP_WM_FILE_PICKER      (WM_APP + 6)
#define APP_WM_DOWNLOAD_SAVE    (WM_APP + 7)
#define APP_WM_SETTINGS_WAKE    (WM_APP + 8)
#define APP_WM_RUNTIME_WAKE     (WM_APP + 9)
#define APP_WM_SCRIPT_WAKE      (WM_APP + 10)
#define APP_WM_MEDIA_CLOSE      (WM_APP + 11)
#define APP_CONTROLS_REFRESH_FORM_RESET 1
#define APP_SCRIPT_TIMER_ID     7
#define APP_LOADING_TIMER_ID    8
#define APP_SETTINGS_TIMER_ID   9
#define APP_RUNTIME_TIMER_ID    10
#define APP_HEADLESS_TIMER_ID   11
#define APP_BACK_HINT_TIMER_ID  12
#define APP_PAGE_MEDIA_TIMER_ID 13
#define APP_LOW_MEM_DISCARD_BG_BYTES  (14UL * 1024UL * 1024UL)
#define APP_LOW_MEM_DISCARD_ALL_BYTES (8UL * 1024UL * 1024UL)
#define APP_BACK_EXIT_WINDOW_MS 1500UL
#define APP_BACK_HINT_MS        2000U
#define APP_HEADLESS_DEFAULT_WIDTH      480
#define APP_HEADLESS_DEFAULT_HEIGHT     640
#define APP_HEADLESS_DEFAULT_TIMEOUT_MS 20000UL
#define APP_NAV_SCRIPT_TIMER_BASE 0x10000UL
#define APP_NAV_SCRIPT_INTERVAL_MS 1U
#define APP_NAV_SCRIPT_SLICE_MS   32UL
#define APP_NAV_SCRIPT_COLD_SLICE_MS 250UL
#define APP_COMMAND_ARG_MAX     16384
#define APP_STARTUP_SCRIPT_MAX_BYTES 8192
#define APP_STARTUP_SELECTOR_MAX_BYTES 512

#define APP_NAV_MAX_RETIRED     4
#define APP_NAV_SCRIPT_BYTES_CAP (2 * 1024 * 1024)
#define APP_NAV_SCRIPT_SINGLE_MAX (384 * 1024)
#define APP_NAV_WORK_DOCUMENT   1
#define APP_NAV_WORK_RESOURCES  2
#define APP_NAV_COMMIT_NONE     0
#define APP_NAV_COMMIT_SCRIPTS  1
#define APP_NAV_COMMIT_STYLE    2
#define APP_NAV_COMMIT_IMAGES   3
#define APP_NAV_COMMIT_LAYOUT   4
#define APP_NAV_COMMIT_SCRIPT_INIT 5
#define APP_NAV_COMMIT_SCRIPT_EXECUTE 6

/* Keep the existing UI/navigation helper names stable while the ownership of
 * all host state moves into one private lifecycle object. */
static AppTab g_tabs[APP_TAB_MAX];
static AppTab *g_tab = &g_tabs[0];
static int g_tab_order[APP_TAB_MAX];
static int g_tab_count;
static int g_tabs_enabled;
static int g_tabs_closing;
static AppRuntimeApp *g_runtime_app;
static int g_standalone_mode;
static char g_standalone_id[64];
static WCHAR g_standalone_title[128]=L"App";
static HICON g_standalone_small_icon;
static HICON g_standalone_big_icon;
static AppRuntimeSoftkeys g_standalone_softkeys;
static HMENU g_standalone_left_popup;
static AppRuntimeServices *g_standalone_softkeys_owner;
static unsigned long g_apps_open_tab;
static HANDLE g_apps_open_document;
static int g_apps_redrawing;
static struct AppUninstallJob {
    HANDLE thread;
    AppSettingsStore *store;
    struct AppInstalledRow row;
    int result;
} g_uninstall;
static struct AppReclaimJob {
    HANDLE thread;
    AppSettingsStore *store;
    LONG cancel;
    int result;
    AppPxiReclaimSummary summary;
} g_reclaim;
static unsigned long g_runtime_tab_id;
static char g_startup_app_directory[1024];
static int g_startup_runtime_kind;
static int g_startup_approve_pxi;
#ifdef _DEBUG
static int g_runtime_debug_mode;
static int g_runtime_debug_phase;
static DWORD g_runtime_debug_started;
static HANDLE g_runtime_debug_document;
static AppScriptContext *g_runtime_debug_script;
static int g_runtime_debug_history;
static int g_runtime_debug_fallbacks;
static int g_runtime_debug_empty_resources;
static const char *g_runtime_sql_seed;
static void app_runtime_debug_tick(HWND hwnd);
static void app_runtime_notes_debug_result(const char *message);
static void app_runtime_sql_debug_tick(HWND hwnd);
#endif
static UINT g_script_timer_sequence = APP_NAV_SCRIPT_TIMER_BASE;
#define g_app (g_tab->host)
#define g_controls (g_tab->controls)
#define g_page_media (g_tab->page_media)
static AppAddressBar *g_address_bar;
#define g_window                 (g_app.window)
#define g_address                (g_app.address)
#define g_page_window            (g_app.page_window)
#define g_menu_bar               (g_app.menu_bar)
#define g_address_original_proc  (g_app.address_original_proc)
#define g_shell_activate         (g_app.shell_activate)
#define g_instance               (g_app.instance)
#define g_document               (g_app.document)
#define g_stylesheet             (g_app.stylesheet)
#define g_script                 (g_app.script)
#define g_history                (g_app.history)
#define g_core_initialized       (g_app.core_initialized)
#define g_http_initialized       (g_app.http_initialized)
#define g_navigation_request     (g_app.navigation_request)
#define g_retired_navigation     (g_app.retired_navigation)
#define g_navigation_generation  (g_app.navigation_generation)
#define g_navigation_closing     (g_app.navigation_closing)
#define g_page_kind              (g_app.page_kind)
#define g_page_width             (g_app.page_width)
#define g_page_height            (g_app.page_height)
#define g_document_width         (g_app.document_width)
#define g_document_height        (g_app.document_height)
#define g_scroll_x               (g_app.scroll_x)
#define g_scroll_y               (g_app.scroll_y)
#define g_dpi                    (g_app.dpi)
#define g_focus_index            (g_app.focus_index)
#define g_focus_count            (g_app.focus_count)
#define g_focus_ids              (g_app.focus_ids)
#define g_focus_id               (g_app.focus_id)
#define g_nav_focus_index        (g_app.nav_focus_index)
#define g_current_url            (g_app.current_url)

static int g_file_picker_pending;
static int g_file_picker_active;
static HANDLE g_file_picker_document;
static AppScriptContext *g_file_picker_script;
static unsigned int g_file_picker_index;
static int g_file_picker_x;
static int g_file_picker_y;
static char g_file_picker_pending_id[PBROWSER_SCRIPT_DIALOG_ID_MAX];
#define g_overflow_pointer (g_tab->overflow_pointer)
#define g_overflow_pointer_point (g_tab->overflow_pointer_point)
#define g_script_pointer_captured (g_tab->script_pointer_captured)
#define g_script_pointer_last (g_tab->script_pointer_last)
#define g_page_pointer (g_tab->page_pointer)
#define g_page_pointer_document (g_tab->page_pointer_document)
#define g_page_pointer_scroll_x (g_tab->page_pointer_scroll_x)
#define g_page_pointer_scroll_y (g_tab->page_pointer_scroll_y)
#ifdef _DEBUG
static unsigned long g_page_layout_count;
static int g_scroll_paint_probe;
static unsigned long g_scroll_debug_paints;
/* Non-NULL only inside the independent startup fixture. It parks a real
 * worker without HTTP so interleavings are deterministic and offline. */
static HANDLE g_navigation_debug_worker_gate;
static unsigned int g_script_debug_probes;
static unsigned int g_script_debug_ticks;
#endif
static HDC g_page_paint_buffer_dc;
static HBITMAP g_page_paint_buffer_bitmap;
static int g_page_paint_buffer_width;
static int g_page_paint_buffer_height;
static int g_scrollbar_settle_depth;
#define g_script_refresh_pending (g_tab->refresh_pending)
#define g_script_refresh_form_reset (g_tab->refresh_form_reset)
#define g_script_refresh_context (g_tab->refresh_context)
static char g_startup_reference[APP_URL_MAX];
static char g_startup_script[APP_STARTUP_SCRIPT_MAX_BYTES + 1];
static char g_startup_click_selector[APP_STARTUP_SELECTOR_MAX_BYTES + 1];
static int g_startup_script_armed;
static int g_startup_click_armed;
static unsigned long g_startup_script_generation;
static unsigned long g_startup_script_tab_id;
static int g_headless_mode;
static int g_headless_width = APP_HEADLESS_DEFAULT_WIDTH;
static int g_headless_height = APP_HEADLESS_DEFAULT_HEIGHT;
static unsigned long g_headless_timeout_ms = APP_HEADLESS_DEFAULT_TIMEOUT_MS;
static int g_headless_exit_code;
static int g_headless_done;
static WCHAR g_headless_screenshot_path[MAX_PATH];
static WCHAR g_headless_metrics_path[MAX_PATH];
static int g_viewport_scale_override = -1;

#define APP_INSTANCE_SHARED_MAGIC 0x504F5349UL
#define APP_INSTANCE_COPYDATA_URL 0x504F5331UL
#define APP_INSTANCE_COPYDATA_APP 0x504F5332UL
#define APP_INSTANCE_COPYDATA_VISIT 0x504F5333UL
static int g_pending_implicit_https_fallback = 0;

typedef struct AppInstanceSharedState {
    DWORD magic;
    DWORD pid;
    DWORD hwnd_low;
    DWORD settings_ready;
} AppInstanceSharedState;

typedef struct AppInstanceGuard {
    HANDLE mutex;
    HANDLE multi_event;
    HANDLE hwnd_map;
    AppInstanceSharedState *shared;
    int owns_mutex;
} AppInstanceGuard;

static AppInstanceGuard g_instance_guard;
static HANDLE g_script_warmup_thread;
static LONG g_script_warmup_cancel;
static char g_bootstrap_cache_path[APP_SETTINGS_PATH_MAX];
static LONG g_bootstrap_cache_loaded;
static LONG g_bootstrap_cache_saved;
static int g_window_active = 1;
static UINT g_script_timer_ms;
static void app_page_media_timer_sync(HWND hwnd);

static void app_script_timer_sync(HWND hwnd)
{
    UINT want_ms;

    app_page_media_timer_sync(hwnd);
    if (hwnd == NULL || g_tabs_closing || g_script == NULL) {
        if (g_script_timer_ms != 0 && hwnd != NULL) {
            KillTimer(hwnd, APP_SCRIPT_TIMER_ID);
        }
        g_script_timer_ms = 0;
        return;
    }
    if (AppScript_HasActiveRuntimeWork(g_script)) {
        want_ms = 16U;
    } else if (g_window_active) {
        want_ms = 250U;
    } else {
        want_ms = 1000U;
    }
    if (want_ms != g_script_timer_ms) {
        if (SetTimer(hwnd, APP_SCRIPT_TIMER_ID, want_ms, NULL) != 0) {
            g_script_timer_ms = want_ms;
        }
    }
}

static void app_instance_apply_policy(AppInstanceGuard *guard,
        int allow_multi, int settings_ready);
static void app_instance_release(AppInstanceGuard *guard);
static int app_handle_instance_url(HWND hwnd, const COPYDATASTRUCT *cds);
static void app_bootstrap_cache_try_load(void);
static void app_bootstrap_cache_try_save(void);
static void app_script_warmup_start(void);
static void app_script_warmup_stop(void);

#ifdef _DEBUG
static int g_script_debug_single_step;
#endif
typedef struct AppHeadlessProfile {
    int valid;
    int last_stage;
    int worker_stage;
    int loading_phase;
    int worker_status;
    int worker_failure;
    int script_count;
    int script_bytes;
    int res_total;
    int res_ready;
    int res_failed;
    int res_pending;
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
    DWORD total_ms;
} AppHeadlessProfile;

static AppHeadlessProfile g_headless_profile;

static void app_headless_capture_profile(const AppNavigationRequest *request)
{
    PBrowserNavigationResourceStats stats;

    if (request == NULL) {
        return;
    }
    memset(&g_headless_profile, 0, sizeof(g_headless_profile));
    g_headless_profile.valid = 1;
    g_headless_profile.last_stage = request->commit_stage;
    g_headless_profile.worker_stage = request->worker_stage;
    g_headless_profile.loading_phase = (int) request->loading_phase;
    g_headless_profile.worker_status = request->worker_status_code;
    g_headless_profile.worker_failure = request->worker_failure_class;
    g_headless_profile.script_count = request->script_count;
    g_headless_profile.script_bytes = request->script_resource_bytes;
    g_headless_profile.doc_fetch_ms = request->doc_fetch_ms;
    g_headless_profile.parse_ms = request->parse_ms;
    g_headless_profile.script_fetch_ms = request->script_fetch_ms;
    g_headless_profile.script_init_ms = request->script_init_ms;
    g_headless_profile.script_exec_ms = request->script_exec_ms;
    g_headless_profile.style_fetch_ms = request->style_fetch_ms;
    g_headless_profile.style_compute_ms = request->style_compute_ms;
    g_headless_profile.image_fetch_ms = request->image_fetch_ms;
    g_headless_profile.image_decode_ms = request->image_decode_ms;
    g_headless_profile.layout_ms = request->layout_ms;
    if (request->nav_started_tick != 0) {
        g_headless_profile.total_ms = GetTickCount() - request->nav_started_tick;
    }
    if (request->resource_transaction != NULL) {
        memset(&stats, 0, sizeof(stats));
        stats.size = sizeof(stats);
        if (PBrowser_NavigationResourceGetStats(
                request->resource_transaction, &stats) == PBROWSER_OK) {
            g_headless_profile.res_total = stats.resource_count;
            g_headless_profile.res_ready = stats.resources_ready;
            g_headless_profile.res_failed = stats.resources_failed;
            g_headless_profile.res_pending = stats.resources_pending;
        }
    }
}
static void app_headless_complete(HWND hwnd, int committed, int timed_out);
static unsigned long g_tab_sequence;
static AppSettingsStore *g_settings_store;
static AppDownloads *g_downloads;
static int g_downloads_redrawing;
static char g_download_message[512];
static DWORD g_download_progress_tick;
static unsigned long g_download_revision;
static int g_download_picker_open;
static AppDownloadRecord g_download_preview[APP_DOWNLOAD_TASK_MAX];
static AppSettingsStartPage g_settings_start_page = APP_SETTINGS_START_NEWTAB;
static AppSettingsValues g_settings_values;

static int app_effective_page_dpi(int is_web_page)
{
    int base_dpi;
    int pct;
    int css_width;
    int effective_dpi;

    base_dpi = (g_dpi > 0) ? g_dpi : 96;
    if (!is_web_page) {
        return base_dpi;
    }
    pct = (g_viewport_scale_override >= 0) ?
            g_viewport_scale_override :
            g_settings_values.viewport_scale_pct;
    if (pct == 0) {
        int ref_width;
        RECT outer;

        /* Derive Auto scale from the outer page window width so toggling
         * WS_VSCROLL never oscillates effective_dpi and rescales the page. */
        ref_width = g_page_width;
        if (!g_headless_mode && g_page_window != NULL &&
                GetWindowRect(g_page_window, &outer) &&
                outer.right - outer.left > 0) {
            ref_width = outer.right - outer.left;
        }
        if (ref_width > 0) {
            css_width = MulDiv(ref_width, 96, base_dpi);
            if (css_width < 360) {
                effective_dpi = MulDiv(ref_width, 96, 360);
                if (effective_dpi < 36) {
                    effective_dpi = 36;
                }
                if (effective_dpi > base_dpi) {
                    effective_dpi = base_dpi;
                }
                return effective_dpi;
            }
        }
        return base_dpi;
    }
    if (pct != 100 && pct != 125 && pct != 150 && pct != 200) {
        return base_dpi;
    }
    effective_dpi = MulDiv(base_dpi, 100, pct);
    if (effective_dpi < 36) {
        effective_dpi = 36;
    }
    if (effective_dpi > 384) {
        effective_dpi = 384;
    }
    return effective_dpi;
}
static int g_settings_ready;
static int g_settings_bootstrapping;
static DWORD g_settings_bootstrap_started;
static unsigned long g_settings_page_sequence;
static int g_visits_enabled;
static int g_visits_redrawing;
static int g_visits_confirm_open;
static int g_dpad_scroll_mode;
static int g_back_press_count;
static DWORD g_back_press_tick;
static int g_back_hotkey_held;
#ifdef _DEBUG
static int g_ui_selftest_active;
static int g_settings_live_mode;
static int g_settings_live_phase;
static int g_settings_live_write_ok;
static DWORD g_settings_live_started;
static AppLanguage g_settings_live_initial_language;
static int g_downloads_ui_mode;
static int g_downloads_ui_phase;
static __int64 g_visits_ui_delete_id;
static int g_visits_ui_count;
static HANDLE g_visits_ui_document;
static DWORD g_downloads_ui_started;
static char g_downloads_ui_url[96];
static int g_downloads_ui_ticks;
static int g_downloads_ui_pickers;
static WCHAR g_downloads_ui_name[256];
static WCHAR g_downloads_ui_extension[256];
static WCHAR g_downloads_ui_type[256];
#endif

static PHttpCookieJarHandle g_cookie_jar = NULL;

static int app_cookie_is_http_url(const char *url)
{
    if (url == NULL) return 0;
    return _strnicmp(url, "http://", 7) == 0 ||
            _strnicmp(url, "https://", 8) == 0;
}

static __int64 app_cookie_utc_now(void)
{
    SYSTEMTIME st;
    FILETIME ft;
    ULARGE_INTEGER uli;
    static const unsigned __int64 epoch_100ns = 116444736000000000UI64;
    __int64 sec;

    GetSystemTime(&st);
    if (!SystemTimeToFileTime(&st, &ft)) return 0;
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    if (uli.QuadPart < epoch_100ns) return 0;
    sec = (__int64) ((uli.QuadPart - epoch_100ns) / 10000000UI64);
    if (sec < 0) return 0;
    if (sec > 253402300799I64) return 253402300799I64;
    return sec;
}

static int app_cookie_jar_init(void)
{
    PHttpCookieJarOptions options;

    if (g_cookie_jar != NULL) return 0;
    memset(&options, 0, sizeof(options));
    options.size = sizeof(options);
    options.version = 1;
    return PHttp_CookieJarCreate(&options, &g_cookie_jar) == PHTTP_COOKIE_OK ?
            0 : 1;
}

static void app_cookie_jar_shutdown(void)
{
    int rc;
    if (g_cookie_jar != NULL) {
        rc = PHttp_CookieJarClose(&g_cookie_jar);
#ifdef _DEBUG
        AppDebug_Log(rc == PHTTP_COOKIE_OK ?
                "positron cookie-jar close OK\r\n" :
                "positron cookie-jar close FAILED\r\n");
#else
        (void) rc;
#endif
    }
}

static void app_cookie_build_context(PHttpCookieContext *ctx, const char *url,
        const char *site_url, int top_level, int safe_method)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->size = sizeof(*ctx);
    ctx->version = 1;
    ctx->url = url;
    ctx->site_url = app_cookie_is_http_url(site_url) ? site_url : NULL;
    ctx->now = app_cookie_utc_now();
    ctx->top_level_navigation = top_level ? 1U : 0U;
    ctx->safe_method = safe_method ? 1U : 0U;
    ctx->script = 0;
    ctx->redirect_cross_site = 0;
}

static int app_relayout(void);
static int app_load_page(HWND hwnd, const char *url, int history_mode,
        int history_target);
static int app_load_page_from(HWND hwnd, const char *url, int history_mode,
        int history_target, AppNavigationSource source);
static void app_page_paint_buffer_release(void);
static int app_load_form_request(HWND hwnd, const AppFormRequest *request);
static void app_update_history_buttons(void);
static int app_visits_request(__int64 before_id, int clear);
static void app_visits_redraw(HWND hwnd);
static void app_visits_record(void);
static void app_visits_result(HWND hwnd, AppSettingsResult *result);
static void app_downloads_request(__int64 before_id, int clear);
static void app_downloads_redraw(HWND hwnd);
static void app_downloads_result(const AppSettingsResult *result);
static void app_downloads_command(HWND hwnd, const char *url);
static void app_downloads_progress(HWND hwnd);
static void app_download_prepare_sync(int read_name);
static void app_download_prepare_tick(void);
static void app_download_save_post(void);
static void app_tabs_update_menu(void);
static int app_standalone_softkeys_apply(void *pw, const AppRuntimeSoftkeys *softkeys);
static void app_address_refresh(void);
static int app_probe_startup_pxi_mode(int kind,const char *target,unsigned int *mode,char id[64]);
static int app_spawn_installed_app(const char *id);
static int app_handle_instance_app(HWND hwnd,const COPYDATASTRUCT *cds);
static int app_tabs_select(int slot);
static int app_tabs_new(void);
static int app_tabs_discard_for_memory_pressure(int for_video_launch,
        int allow_active_if_critical);
static void app_tab_restore_discarded(HWND hwnd, AppTab *tab);
#ifdef _WIN32_WCE
static void app_set_class_icon(HWND hwnd, HICON big_icon, HICON small_icon)
{
    typedef DWORD (WINAPI *PFN_SetClassLongW)(HWND, int, LONG);
    HMODULE coredll;
    PFN_SetClassLongW fn;

    (void) small_icon;
    coredll = GetModuleHandleW(L"coredll.dll");
    if (coredll == NULL) {
        return;
    }
    fn = (PFN_SetClassLongW) GetProcAddressW(coredll, L"SetClassLongW");
    if (fn == NULL) {
        fn = (PFN_SetClassLongW) GetProcAddressW(coredll, L"SetClassLong");
    }
    if (fn != NULL) {
        (void) fn(hwnd, GCL_HICON, (LONG) big_icon);
    }
}
#else
static void app_set_class_icon(HWND hwnd, HICON big_icon, HICON small_icon)
{
    (void) SetClassLongPtrW(hwnd, GCLP_HICON, (LONG_PTR) big_icon);
    (void) SetClassLongPtrW(hwnd, GCLP_HICONSM, (LONG_PTR) small_icon);
}
#endif

static void app_show_error(AppTextId message);
static DWORD WINAPI app_uninstall_worker(void *parameter)
{
    struct AppUninstallJob *job;
    AppRuntimeRegistry *registry;
    PRuntimeRegistrationRecord expected;
    job=(struct AppUninstallJob *)parameter;
    registry=(AppRuntimeRegistry *)calloc(1,sizeof(*registry));
    if(!registry) { job->result=PRUNTIME_MEMORY; return 0; }
    AppRuntimeRegistry_Init(registry,job->store);
    job->result=AppRuntimeRegistry_FindApp(registry,job->row.id,&expected);
    if(job->result==PRUNTIME_OK) {
        if(expected.state!=PRUNTIME_REG_READY ||
                strcmp(expected.approval.installation_id,job->row.installation_id) ||
                expected.approval.revision!=job->row.revision ||
                expected.generation!=job->row.generation ||
                expected.approval.app_version!=job->row.version)
            job->result=PRUNTIME_STATE;
        else {
            unsigned int mode;
            char id[64];
            WCHAR name[128];
            PRuntimeManifestHandle manifest;
            PRuntimeManifestInfo info;
            char json[8192];
            WCHAR path[1024];
            HANDLE file;
            DWORD bytes;
            name[0]=0; manifest=NULL;
            (void)app_probe_startup_pxi_mode(APP_RUNTIME_INSTALLED,job->row.id,&mode,id);
            if(mode==PRUNTIME_LAUNCH_STANDALONE &&
                    MultiByteToWideChar(CP_UTF8,0,expected.directory,-1,path,1008)) {
                wcscat(path,L"\\manifest.json");
                file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
                if(file!=INVALID_HANDLE_VALUE) {
                    bytes=0;
                    if(ReadFile(file,json,sizeof(json),&bytes,NULL) &&
                            PRuntime_ManifestCreate(json,bytes,&manifest)==PRUNTIME_OK) {
                        info.size=sizeof(info); info.version=PRUNTIME_VERSION;
                        if(PRuntime_ManifestGetInfo(manifest,&info)==PRUNTIME_OK)
                            MultiByteToWideChar(CP_UTF8,0,info.name,-1,name,128);
                    }
                    CloseHandle(file);
                }
                (void)PRuntime_ManifestClose(&manifest);
            }
            job->result=AppRuntimeRegistry_Revoke(registry,&expected,NULL,NULL);
            if(job->result==PRUNTIME_OK && mode==PRUNTIME_LAUNCH_STANDALONE) {
                if(name[0]) (void)AppRuntimeShortcut_Remove(name,job->row.id,NULL);
                else AppRuntimeShortcut_RemoveIconDll(job->row.id);
            }
        }
    }
    free(registry);
    return 0;
}
static int app_reclaim_cancelled(void *user)
{
    return (int) InterlockedCompareExchange(&((struct AppReclaimJob *) user)->cancel, 0, 0);
}
static DWORD WINAPI app_reclaim_worker(void *parameter)
{
    struct AppReclaimJob *job;
    job = (struct AppReclaimJob *) parameter;
    job->result = AppPxi_ReclaimUnused(job->store, app_reclaim_cancelled, job, &job->summary);
    return 0;
}
static void app_tabs_close(void);
static void app_tabs_handle_done(HWND hwnd, AppNavigationRequest *request,
        unsigned long tab_id);
static void app_tabs_close_all(HWND hwnd);
static void app_tabs_shutdown(void);
static void app_tabs_finish_close(void);
static int app_can_show_modal(void);
static int app_show_dialog_wide(HWND owner, const WCHAR *text, UINT flags);
static int app_show_dialog_text(HWND owner, AppTextId text_id, UINT flags);
static void app_apply_sip_preferences(void);
static void app_bind_controls(AppControlsContext *controls);
static void app_page_click(HWND hwnd, int x, int y);
static int app_nav_focus_is_native(int kind);
static int app_nav_focus_set(HWND hwnd, int index);
static int app_nav_focus_move(HWND hwnd, int direction, int wrap);
static int app_nav_focus_find_at(int doc_x, int doc_y);
static int app_nav_focus_activate(HWND hwnd, WPARAM key);
static int app_nav_focus_move_cb(void *pw, int direction);
static void app_nav_focus_sync_point(void *pw, int doc_x, int doc_y);
static void app_stop_navigation(void);
static void app_controls_changed(void *pw);
static int app_startup_click_form_selector(const char *selector);
static void app_handle_form_submit(void *pw, int document_x,
        int document_y, int validation_valid);
static void app_handle_form_enter(void *pw, unsigned int text_index);
static void app_handle_invalid_form(unsigned int text_index);
static void app_handle_invalid_validation(
        PCoreFormValidationInfo *validation);
static int app_script_validate_form_submit(void *pw,
        AppScriptContext *context, HANDLE document,
        const PBrowserScriptFormSubmitInfo *info, int *out_valid);
static int app_script_submit_form(void *pw, AppScriptContext *context,
        HANDLE document, const char *document_url,
        const PBrowserScriptFormSubmitInfo *info,
        AppFormRequest *out_request);
static int app_script_submit_form_direct(void *pw,
        AppScriptContext *context, HANDLE document, const char *document_url,
        const PBrowserScriptFormSubmitInfo *info,
        AppFormRequest *out_request);
static int app_script_build_form_request(void *pw,
        AppScriptContext *context, HANDLE document, const char *document_url,
        const PBrowserScriptFormSubmitInfo *info,
        AppFormRequest *out_request, int validate);
static int app_script_form_navigation(void *pw, AppScriptContext *context);
static int app_script_programmatic_click_target(void *pw,
        AppScriptContext *context, const char *element_id,
        PBrowserScriptProgrammaticClickTargetInfo *out_info);
static int app_script_programmatic_click_validate(void *pw,
        AppScriptContext *context,
        const PBrowserScriptProgrammaticClickInfo *info,
        const PBrowserScriptProgrammaticClickTargetInfo *target,
        int *out_valid);
static int app_script_programmatic_click_default(void *pw,
        AppScriptContext *context,
        const PBrowserScriptProgrammaticClickDefaultInfo *info);
static int app_script_programmatic_click_generic(void *pw,
        AppScriptContext *context,
        const PBrowserScriptProgrammaticClickInfo *info);
static int app_script_programmatic_anchor_target(void *pw,
        AppScriptContext *context, const char *element_id,
        PBrowserScriptProgrammaticAnchorTargetInfo *out_info);
static int app_file_input_at(HANDLE document, int x, int y,
        unsigned int *out_index, int *out_disabled);
static int app_file_input_open(HWND hwnd, HANDLE document,
        AppScriptContext *script, unsigned int file_index, int x, int y,
        int picker_requested);
static int app_file_picker_queue_by_id(HWND hwnd, HANDLE document,
        AppScriptContext *script, const char *element_id);
static int app_file_picker_process(HWND hwnd);
static void app_file_picker_cancel_pending(void);
static void app_forms_adapter_init(AppFormsAdapter *adapter);
static int app_handle_disclosure(HWND hwnd, int x, int y);
static int app_handle_label(HWND hwnd, int x, int y);
static int app_navigation_cancel_active(void);
static int app_history_bound(void);
static void app_history_save_scroll(void);
static int app_history_traverse(HWND hwnd, int target_index);
static int app_navigate_fragment(HWND hwnd, const char *url, int replace);
static void app_page_pointer_cancel(HWND hwnd);
static void app_page_pointer_cancel_layout(HWND hwnd);
static int app_create_controls(HWND hwnd);
static void app_dispatch_ui_message(MSG *message);
static LRESULT CALLBACK app_window_proc(HWND hwnd, UINT message,
        WPARAM wparam, LPARAM lparam);
#ifdef _DEBUG
static int app_pointer_debug_check(void);
static int app_scroll_paint_debug_check(void);
static LRESULT CALLBACK app_page_window_proc(HWND hwnd, UINT message,
        WPARAM wparam, LPARAM lparam);
#endif

static const char g_app_css[] =
        "body{margin:0;padding:0 0 12px 0;font-family:sans-serif;font-size:13px;"
        "line-height:1.45;color:#172331;background:#eef2f6}"
        "p{margin:0 0 8px 0}"
        "strong{color:#102338}"
        "a{color:#1a5fb4;text-decoration:none}"
        "a:hover{color:#0f3f7a;text-decoration:underline}"
        "a:focus{color:#0b2d56;background-color:#d8e9fc}"
        ".hero{background:#162d47;color:#ffffff;padding:10px 10px 9px 10px;"
        "border-bottom:3px solid #2e77c7;margin:0 0 8px 0}"
        ".hero-row{display:flex;align-items:center;gap:8px;margin:0 0 3px 0}"
        ".hero-title{font-size:18px;font-weight:bold;color:#ffffff;margin:0;"
        "line-height:1.2}"
        ".hero-sub{font-size:12px;color:#c3d8ee;margin:0;line-height:1.35}"
        ".hero-nav{display:flex;flex-wrap:wrap;gap:6px;margin:8px 0 0 0}"
        ".hero-nav a{display:block;flex:1;text-align:center;padding:6px 8px;"
        "background:#224267;color:#ffffff;border:1px solid #416d9e;"
        "font-size:12px;font-weight:bold;text-decoration:none}"
        ".hero-nav a:hover{background:#2c5482;color:#ffffff;text-decoration:none}"
        ".hero-nav a:focus{background:#ffffff;color:#162d47;"
        "border-color:#8ec0f5;text-decoration:none}"
        ".page-head{background:#ffffff;padding:8px 10px;"
        "border-bottom:1px solid #cfd9e4;border-left:4px solid #1a5fb4;"
        "margin:0 0 8px 0}"
        ".page-kicker{font-size:10px;font-weight:bold;color:#1a5fb4;"
        "margin:0 0 1px 0;line-height:1.2}"
        ".page-head h1{font-size:17px;font-weight:bold;color:#13263d;"
        "margin:0;line-height:1.25}"
        ".page-lead{font-size:12px;color:#526478;margin:3px 0 0 0;line-height:1.35}"
        ".wrap{padding:0 8px}"
        "h1{font-size:18px;font-weight:bold;color:#13263d;margin:0 0 6px 0}"
        "h2{font-size:12px;font-weight:bold;color:#465b73;margin:10px 0 5px 0;"
        "padding:0 0 3px 0;border-bottom:1px solid #d5dfe9}"
        ".card{background:#ffffff;border:1px solid #d3dde8;padding:8px 9px;"
        "margin:0 0 8px 0}"
        ".card p:last-child{margin-bottom:0}"
        ".tip-card{background:#f2f6fb;border:1px solid #c9daec;"
        "border-left:3px solid #1a5fb4;padding:7px 9px;margin:0 0 8px 0;"
        "font-size:12px;color:#273b52;line-height:1.4}"
        ".tip-card p:last-child{margin-bottom:0}"
        ".note-card{background:#f7f9fc;border:1px solid #d8e0ea;"
        "padding:7px 9px;margin:0 0 8px 0;font-size:11px;color:#526478;"
        "line-height:1.4}"
        ".note-card p{margin:0 0 5px 0}"
        ".note-card p:last-child{margin-bottom:0}"
        ".status-box{background:#f2f6fb;border:1px solid #ccdbed;"
        "padding:6px 8px;margin:6px 0 0 0;font-size:12px;color:#1f3d5e;"
        "line-height:1.35;overflow-wrap:break-word}"
        ".err-box{background:#fdf4f4;border:1px solid #e4bcbc;"
        "padding:6px 8px;margin:0 0 8px 0;font-size:12px;color:#8e1e1e;"
        "line-height:1.35}"
        ".card .err-box{margin:6px 0 0 0}"
        ".status-empty{margin:0;padding:0}"
        ".empty-box{background:#ffffff;border:1px solid #d3dde8;"
        "padding:11px 9px;margin:0 0 8px 0;font-size:12px;color:#5b6d80;"
        "text-align:center}"
        ".kv-card{background:#ffffff;border:1px solid #d3dde8;margin:0 0 8px 0}"
        ".kv-row{padding:6px 9px;border-bottom:1px solid #e7edf3;"
        "font-size:12px;line-height:1.35;overflow-wrap:break-word}"
        ".kv-row:last-child{border-bottom:0}"
        ".kv-k{color:#5a6c80;font-weight:bold}"
        ".kv-v{color:#162230}"
        ".kv-note{padding:6px 9px;background:#f7f9fc;"
        "border-bottom:1px solid #e7edf3;font-size:11px;color:#5a6c80;"
        "line-height:1.35}"
        ".btn-row{display:flex;flex-wrap:wrap;gap:6px;margin:6px 0 0 0}"
        "a.btn,button.btn{display:block;padding:6px 6px;font-size:12px;"
        "font-weight:bold;text-align:center;text-decoration:none;"
        "border:1px solid #bfd0e2;background:#f3f7fb;color:#183a63;"
        "line-height:1.3;box-sizing:border-box}"
        ".btn-row a.btn,.btn-row button.btn{flex:1}"
        "a.btn:hover{background:#e5effa;color:#0f3460;border-color:#98b7da;"
        "text-decoration:none}"
        "a.btn:focus{background:#d4e7fc;color:#0a2a52;border-color:#1a5fb4;"
        "text-decoration:none}"
        "a.btn-primary,button.btn-primary{background:#1a5fb4;color:#ffffff;"
        "border:1px solid #144a8e}"
        "a.btn-primary:hover{background:#154f96;color:#ffffff;"
        "border-color:#0f3b73;text-decoration:none}"
        "a.btn-primary:focus{background:#0e3d78;color:#ffffff;"
        "border-color:#072347;text-decoration:none}"
        "a.btn-danger{background:#fdf4f4;color:#a32424;border:1px solid #e4bcbc}"
        "a.btn-danger:hover{background:#fbe6e6;color:#821919;"
        "border-color:#d49898;text-decoration:none}"
        "a.btn-danger:focus{background:#f8d4d4;color:#6e1111;"
        "border-color:#a32424;text-decoration:none}"
        ".btn-full{width:100%;margin:6px 0 0 0}"
        ".nav-grid{display:flex;flex-wrap:wrap;justify-content:space-between;"
        "gap:6px;margin:0 0 8px 0}"
        ".nav-grid a{display:block;width:48%;box-sizing:border-box;"
        "padding:7px 8px;background:#ffffff;border:1px solid #cfdbe7;"
        "border-left:3px solid #2e77c7;color:#16314f;font-size:12px;"
        "font-weight:bold;text-decoration:none;line-height:1.25}"
        ".nav-grid a:hover{background:#eef5fd;border-color:#9cbce0;"
        "border-left-color:#1a5fb4;color:#0d2c52;text-decoration:none}"
        ".nav-grid a:focus{background:#d8e9fc;border-color:#1a5fb4;"
        "border-left-color:#0d3b75;color:#082242;text-decoration:none}"
        ".nav-grid a.nav-cur{background:#e9f1fb;border-color:#9abae0;"
        "border-left-color:#162d47;color:#162d47}"
        ".field{margin:0 0 8px 0}"
        ".field:last-child{margin-bottom:0}"
        ".field-label{display:block;font-size:12px;font-weight:bold;"
        "color:#273b52;margin:0 0 3px 0}"
        ".field-hint{font-size:11px;color:#5c6e82;margin:4px 0 0 0;"
        "line-height:1.35}"
        ".field-warn{color:#a32424}"
        ".check-row{padding:6px 0;border-top:1px solid #e8eef4;"
        "font-size:12px;color:#172331;line-height:1.35}"
        ".check-row:first-child{border-top:0;padding-top:2px}"
        ".check-row label{margin-left:4px}"
        ".full-ctl{width:100%;box-sizing:border-box}"
        ".input-ctl{border:1px solid #b5c4d6;background:#ffffff;color:#172331}"
        ".editor-box{border:1px solid #b9c9da;background:#fafcfe;"
        "padding:6px 8px;margin:4px 0 6px 0}"
        "body.internal .history-entry{overflow-wrap:break-word;"
        "background:#ffffff;border:1px solid #d3dde8;padding:7px 9px;"
        "margin:0 0 7px 0}"
        ".rec-title{font-size:13px;font-weight:bold;color:#162230;"
        "margin:0 0 2px 0;line-height:1.3}"
        ".rec-title a{display:block;color:#144d94;text-decoration:none;"
        "padding:2px 0}"
        ".rec-title a:hover{color:#0c3569;text-decoration:underline}"
        ".rec-title a:focus{background:#d8e9fc;color:#082242;text-decoration:none}"
        ".rec-url{font-size:11px;color:#53667a;margin:0 0 2px 0;"
        "line-height:1.3;overflow-wrap:break-word}"
        ".rec-time{font-size:11px;color:#6c7d90;margin:0 0 3px 0;"
        "line-height:1.25}"
        ".rec-status{font-size:11px;color:#2c4663;background:#f3f6fa;"
        "border:1px solid #dce4ee;padding:3px 6px;margin:3px 0 0 0;"
        "line-height:1.3}"
        ".rec-temp{font-size:11px;color:#6a5218;background:#fdf8ea;"
        "border:1px solid #e6d5a3;padding:3px 6px;margin:3px 0 0 0;"
        "line-height:1.3}"
        ".rec-actions{display:flex;flex-wrap:wrap;gap:6px;margin:6px 0 0 0}"
        ".rec-actions a{flex:1}"
        ".session-item{display:block;padding:6px 9px;background:#ffffff;"
        "border:1px solid #d3dde8;margin:0 0 6px 0;font-size:12px;"
        "overflow-wrap:break-word;color:#2c4259}"
        ".session-item a{display:block;color:#144d94;font-weight:bold;"
        "text-decoration:none}"
        ".session-item a:focus{background:#d8e9fc;color:#082242}";

static void app_copy_text(char *target, int target_capacity,
        const char *source)
{
    int length;

    if (target == NULL || target_capacity <= 0) {
        return;
    }
    target[0] = '\0';
    if (source == NULL || target_capacity == 1) {
        return;
    }
    length = (int) strlen(source);
    if (length >= target_capacity) {
        length = target_capacity - 1;
    }
    memcpy(target, source, (size_t) length);
    target[length] = '\0';
}

static void app_utf8_to_wide(const char *source, WCHAR *target,
        int target_capacity)
{
    int chars;

    if (target == NULL || target_capacity <= 0) {
        return;
    }
    target[0] = L'\0';
    if (source == NULL) {
        return;
    }
    chars = MultiByteToWideChar(CP_UTF8, 0, source, -1,
            target, target_capacity - 1);
    if (chars <= 0) {
        chars = MultiByteToWideChar(CP_ACP, 0, source, -1,
                target, target_capacity - 1);
    }
    if (chars > 0) {
        target[chars] = L'\0';
    }
}

static int app_wide_to_utf8(HWND edit, char *target, int target_capacity)
{
    WCHAR source[APP_WIDE_TEXT_MAX];
    int chars;
    int bytes;

    if (edit == NULL || target == NULL || target_capacity <= 1) {
        return 1;
    }
    chars = GetWindowTextW(edit, source,
            sizeof(source) / sizeof(source[0]));
    if (chars < 0 || chars >= (int) (sizeof(source) / sizeof(source[0]))) {
        return 1;
    }
    bytes = WideCharToMultiByte(CP_UTF8, 0, source, chars,
            target, target_capacity - 1, NULL, NULL);
    if (bytes <= 0) {
        bytes = WideCharToMultiByte(CP_ACP, 0, source, chars,
                target, target_capacity - 1, NULL, NULL);
    }
    if (bytes <= 0 || bytes >= target_capacity) {
        target[0] = '\0';
        return 1;
    }
    target[bytes] = '\0';
    return 0;
}

static void app_set_status(AppTextId text_id)
{
    WCHAR wide[APP_WIDE_TEXT_MAX];

    if(g_standalone_mode) { app_address_refresh(); return; }
    if (g_window == NULL) {
        return;
    }
    if (AppI18n_LoadString(text_id, wide,
            sizeof(wide) / sizeof(wide[0])) <= 0) {
        return;
    }
    SetWindowTextW(g_window, wide);
}

/* UI thread owns caption/timer. Workers publish only the atomic phase on
 * their own request; retired requests can never repaint the current UI. */
static void app_navigation_loading_render(AppNavigationRequest *request)
{
    LONG phase;

    if(g_standalone_mode) { app_address_refresh(); return; }
    if (request == NULL || request != g_navigation_request ||
            request->generation != (unsigned long) g_navigation_generation ||
            g_navigation_closing) return;
    phase = InterlockedCompareExchange(&request->loading_phase, 0, 0);
    AppLoading_Render(g_window, (AppLoadingPhase) phase);
}

static void app_navigation_loading_phase(AppNavigationRequest *request,
        AppLoadingPhase phase)
{
    LONG previous;

    if (request == NULL || request != g_navigation_request ||
            phase < 0 || phase >= APP_LOADING_COUNT) return;
    previous = InterlockedExchange(&request->loading_phase, (LONG) phase);
#ifdef _DEBUG
    if (previous != (LONG) phase) {
        char message[96];

        _snprintf(message, sizeof(message) - 1,
                "positron loading-phase gen=%lu phase=%d\r\n",
                request->generation, (int) phase);
        message[sizeof(message) - 1] = '\0';
        AppDebug_Log(message);
    }
#else
    (void) previous;
#endif
    app_navigation_loading_render(request);
}

static void app_address_refresh(void)
{
    /* UI-thread-only scratch, avoiding a 12 KiB addition to the CE stack. */
    static char title[PCORE_DOCUMENT_TITLE_MAX_BYTES + 1U];
    static WCHAR wide[PCORE_DOCUMENT_TITLE_MAX_BYTES + 1U];
    int bytes;

    if (g_address_bar == NULL && !g_standalone_mode) return;
    AppAddressBar_SetLoading(g_address_bar,
            g_navigation_request != NULL && !g_navigation_closing);
    title[0] = '\0';
    bytes = 0;
    if (g_document != NULL && PCore_DocumentTitle(g_document, title,
            sizeof(title), &bytes) == 0 && bytes >= 0 && bytes < (int) sizeof(title)) {
        app_utf8_to_wide(title, wide, sizeof(wide) / sizeof(wide[0]));
        AppAddressBar_SetTitle(g_address_bar, wide);
    } else {
        AppAddressBar_SetTitle(g_address_bar, L"");
    }
    if(g_standalone_mode && g_window) {
        if(title[0]) app_utf8_to_wide(title,wide,sizeof(wide)/sizeof(wide[0]));
        SetWindowTextW(g_window,title[0] ? wide : g_standalone_title);
    }
}

static void app_restore_page_status(void)
{
    app_address_refresh();
    if(g_standalone_mode) return;
    if (g_navigation_request != NULL && !g_navigation_closing) {
        app_navigation_loading_render(g_navigation_request);
        return;
    }
    app_set_status(APP_TEXT_APP_TITLE);
}

static void app_set_address(const char *url)
{
    WCHAR wide[APP_WIDE_TEXT_MAX];

    if (g_address == NULL) {
        return;
    }
    app_utf8_to_wide(url, wide, sizeof(wide) / sizeof(wide[0]));
    if (g_address_bar != NULL) {
        AppAddressBar_SetUrl(g_address_bar, wide);
        app_address_refresh();
    } else {
        SetWindowTextW(g_address, wide);
    }
}

/* Capture the UI belonging to the last committed page.  A second navigation
 * can begin while the first candidate is still loading, so reading the
 * visible controls directly would capture "Loading" and the first pending
 * URL.  In that case inherit the first request's snapshot instead. */
static void app_navigation_capture_ui(AppNavigationRequest *request)
{
    AppNavigationRequest *active;
    int length;

    if (request == NULL) {
        return;
    }
    request->ui_snapshot_valid = 0;
    active = g_navigation_request;
    if (active != NULL && active->ui_snapshot_valid) {
        app_copy_text(request->committed_url,
                sizeof(request->committed_url), active->committed_url);
        memcpy(request->committed_caption, active->committed_caption,
                sizeof(request->committed_caption));
        request->ui_snapshot_valid = 1;
        return;
    }
    app_copy_text(request->committed_url,
            sizeof(request->committed_url), g_current_url);
    memset(request->committed_caption, 0,
            sizeof(request->committed_caption));
    if (g_window != NULL) {
        length = GetWindowTextW(g_window, request->committed_caption,
                APP_HOST_TITLE_MAX);
        if (length < 0) {
            request->committed_caption[0] = L'\0';
        }
    }
    request->committed_caption[APP_HOST_TITLE_MAX - 1] = L'\0';
    request->ui_snapshot_valid = 1;
}

static void app_navigation_restore_ui(AppNavigationRequest *request)
{
    if (request == NULL || !request->ui_snapshot_valid) {
        return;
    }
    app_set_address(request->committed_url);
    if (g_window != NULL) {
        SetWindowTextW(g_window, request->committed_caption);
    }
}

/* A fragment/pushState changes the displayed document, not the pending
 * network candidate. Keep its loading UI, but refresh the committed URL
 * used if that candidate fails (or a later candidate inherits rollback UI).
 * Never capture the visible "Loading" caption as the old page's title. */
static void app_same_document_update_ui(void)
{
    AppNavigationRequest *request;

    request = g_navigation_request;
    if (request != NULL) {
        if (request->ui_snapshot_valid) {
            app_copy_text(request->committed_url,
                    sizeof(request->committed_url), g_current_url);
        }
        app_set_address(request->url);
    } else {
        app_set_address(g_current_url);
        app_restore_page_status();
    }
}

static int app_device_dpi(void)
{
    HDC dc;
    int dpi;

    dpi = 96;
    dc = GetDC(NULL);
    if (dc != NULL) {
        if (GetDeviceCaps(dc, LOGPIXELSX) > 0) {
            dpi = GetDeviceCaps(dc, LOGPIXELSX);
        }
        ReleaseDC(NULL, dc);
    }
    return dpi;
}

static int app_scale_dpi(int logical_pixels)
{
    int scaled;

    if (logical_pixels <= 0) {
        return 0;
    }
    scaled = MulDiv(logical_pixels, (g_dpi > 0) ? g_dpi : 96, 96);
    if (scaled < 1) {
        scaled = 1;
    }
    return scaled;
}

static int app_address_font_height(HWND address)
{
    HDC dc;
    HFONT font;
    HFONT old_font;
    TEXTMETRIC metrics;
    int height;

    if (address == NULL) {
        return 0;
    }
    font = (HFONT) SendMessage(address, WM_GETFONT, 0, 0);
    if (font == NULL) {
        font = (HFONT) GetStockObject(SYSTEM_FONT);
    }
    dc = GetDC(address);
    if (dc == NULL) {
        return 0;
    }
    old_font = (HFONT) SelectObject(dc, font);
    memset(&metrics, 0, sizeof(metrics));
    if (!GetTextMetrics(dc, &metrics)) {
        SelectObject(dc, old_font);
        ReleaseDC(address, dc);
        return 0;
    }
    height = metrics.tmHeight;
    SelectObject(dc, old_font);
    ReleaseDC(address, dc);
    return height;
}

static int app_address_outer_height(HWND address, int client_height)
{
    RECT rect;
    LONG style;
    LONG ex_style;
    int outer_height;

    if (client_height < 1) {
        client_height = 1;
    }
    memset(&rect, 0, sizeof(rect));
    rect.right = 1;
    rect.bottom = client_height;
    style = WS_CHILD | WS_BORDER;
    ex_style = 0;
    if (address != NULL) {
        style = GetWindowLong(address, GWL_STYLE);
        ex_style = GetWindowLong(address, GWL_EXSTYLE);
        if (style == 0) {
            style = WS_CHILD | WS_BORDER;
        }
    }
    if (!AdjustWindowRectEx(&rect, (DWORD) style, FALSE,
            (DWORD) ex_style)) {
        return client_height;
    }
    outer_height = rect.bottom - rect.top;
    if (outer_height < client_height) {
        outer_height = client_height;
    }
    return outer_height;
}

static int app_address_height(void)
{
    int font_height;
    int padding;
    int client_height;

    if(g_standalone_mode) return 0;
    font_height = app_address_font_height(g_address);
    if (font_height < 1) {
        /* This is only a pre-control/failure fallback.  The normal path uses
         * the physical height reported for the EDIT's actual font. */
        font_height = app_scale_dpi(16);
    }
    padding = app_scale_dpi(APP_ADDRESS_PADDING);
    /* TEXTMETRIC describes the line inside the EDIT client area.  Convert
     * that client size to the actual outer child-window size so WS_BORDER
     * does not consume the bottom of the native line box.  The EDIT keeps
     * its own formatting rectangle and therefore performs its normal
     * vertical centering; the host never shifts the text. */
    client_height = font_height + (padding * 2);
    return app_address_outer_height(g_address, client_height);
}

static int g_menu_bar_is_ce5_cmdbar;

static int app_top_chrome_height(void)
{
#ifdef _WIN32_WCE
    if (g_menu_bar_is_ce5_cmdbar && g_menu_bar != NULL) {
        int h = CommandBar_Height(g_menu_bar);
        return h > 0 ? h : 0;
    }
#endif
    return 0;
}

static HMENU app_menu_bar_get_submenu(HWND menu_bar, UINT cmd_id)
{
    if (menu_bar == NULL) {
        return NULL;
    }
#ifdef _WIN32_WCE
    if (g_menu_bar_is_ce5_cmdbar) {
        HMENU bar = CommandBar_GetMenu(menu_bar, 0);
        if (bar == NULL) {
            return NULL;
        }
        return GetSubMenu(bar, (cmd_id == APP_CMD_MENU) ? 1 : 0);
    }
#endif
    return (HMENU) SendMessage(menu_bar, SHCMBM_GETSUBMENU, 0,
            (LPARAM) cmd_id);
}

static int app_command_bar_top(HWND hwnd, const RECT *client)
{
    RECT command_bar;
    POINT point;

    if (client == NULL) {
        return 0;
    }
    if (g_menu_bar_is_ce5_cmdbar) {
        return client->bottom;
    }
    if (g_menu_bar != NULL && GetWindowRect(g_menu_bar, &command_bar)) {
        point.x = command_bar.left;
        point.y = command_bar.top;
        if (ScreenToClient(hwnd, &point)) {
            if (point.y >= client->top && point.y <= client->bottom) {
                return point.y;
            }
            return client->bottom;
        }
    }
    return client->bottom - app_scale_dpi(APP_COMMAND_FALLBACK_HEIGHT);
}

static void app_page_rect(HWND hwnd, RECT *rect)
{
    RECT client;

    if (rect == NULL) {
        return;
    }
    memset(rect, 0, sizeof(*rect));
    if (g_headless_mode) {
        rect->left = 0;
        rect->top = 0;
        rect->right = g_headless_width;
        rect->bottom = g_headless_height;
        return;
    }
    GetClientRect(hwnd, &client);
    rect->left = 0;
    rect->right = client.right;
    rect->top = app_top_chrome_height() + app_address_height();
    rect->bottom = app_command_bar_top(hwnd, &client);
    if (rect->right < rect->left) {
        rect->right = rect->left;
    }
    if (rect->bottom < rect->top + 1) {
        rect->bottom = rect->top + 1;
    }
}

static void app_reposition_controls(HWND hwnd)
{
    RECT client;
    int top_offset;
    int address_height;
    int width;

    GetClientRect(hwnd, &client);
    top_offset = app_top_chrome_height();
    address_height = app_address_height();
    width = client.right - client.left;
    if(g_standalone_mode) { AppAddressBar_SetVisible(g_address_bar,0); return; }
    if (width < 1) {
        width = 1;
    }
    if (g_address != NULL) {
        if (address_height < 1) {
            address_height = 1;
        }
        /* The address EDIT is a child of the same top-level window as the
         * command bar and page.  Keep its outer rectangle flush with the
         * client edge; WS_BORDER already supplies the control's own border.
         * An EXE-side inset leaves stale pixels behind after rotation and
         * makes the page origin disagree with the address control's bottom. */
        if (g_address_bar != NULL) {
            AppAddressBar_MoveAt(g_address_bar, top_offset, width,
                    address_height, g_dpi);
        } else {
            MoveWindow(g_address, 0, top_offset, width, address_height, TRUE);
        }
    }
}

static void app_media_close_active(void)
{
    if (g_media_player != NULL) {
        AppMediaPlayer_Close(g_media_player);
        g_media_player = NULL;
        if (g_page_window != NULL) {
            ShowWindow(g_page_window, SW_SHOW);
            InvalidateRect(g_page_window, NULL, FALSE);
            SetFocus(g_page_window);
        }
    }
}

static int app_media_open_target(HWND hwnd, const char *target, int is_local)
{
    WCHAR exe[MAX_PATH];
    WCHAR wide_target[PHTTP_URL_MAX];
    WCHAR command[PHTTP_URL_MAX + MAX_PATH + 32];
    DWORD count;
    PROCESS_INFORMATION process;
    BOOL ok;
#ifndef _WIN32_WCE
    STARTUPINFOW startup;
#endif

    (void)hwnd;
    (void)is_local;
    if (target == NULL || target[0] == '\0') {
        return 0;
    }
    count = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (count == 0 || count >= MAX_PATH ||
            MultiByteToWideChar(CP_UTF8, 0, target, -1, wide_target, PHTTP_URL_MAX) == 0) {
        return 0;
    }
    /* Proactively trim caches and discard inactive background tabs (plus
     * critical-OOM foreground discard) before launching the standalone player. */
    (void)app_tabs_discard_for_memory_pressure(1, 1);
    /* Launch dedicated lightweight player process (independent WM6 32 MB slot
     * and separate single-instance mutex so browser stays alive in background). */
#ifdef _WIN32_WCE
    _snwprintf(command, (sizeof(command) / sizeof(command[0])) - 1,
            L"--play \"%s\"", wide_target);
#else
    _snwprintf(command, (sizeof(command) / sizeof(command[0])) - 1,
            L"\"%s\" --play \"%s\"", exe, wide_target);
#endif
    command[(sizeof(command) / sizeof(command[0])) - 1] = L'\0';
    memset(&process, 0, sizeof(process));
#ifdef _WIN32_WCE
    ok = CreateProcessW(exe, command, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &process);
#else
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    ok = CreateProcessW(exe, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process);
#endif
    if (ok) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return 1;
    }
    return 0;
}

static void app_reposition_page(HWND hwnd)
{
    RECT page;

    if (g_page_window == NULL) {
        return;
    }
    app_page_rect(hwnd, &page);
    MoveWindow(g_page_window, page.left, page.top,
            page.right - page.left, page.bottom - page.top, TRUE);
    if (g_media_player != NULL) {
        AppMediaPlayer_SetBounds(g_media_player, &page);
    }
}

static void app_clamp_scroll(void)
{
    int max_x;
    int max_y;

    max_x = g_document_width - g_page_width;
    max_y = g_document_height - g_page_height;
    if (max_x < 0) {
        max_x = 0;
    }
    if (max_y < 0) {
        max_y = 0;
    }
    if (g_scroll_x < 0) {
        g_scroll_x = 0;
    }
    if (g_scroll_y < 0) {
        g_scroll_y = 0;
    }
    if (g_scroll_x > max_x) {
        g_scroll_x = max_x;
    }
    if (g_scroll_y > max_y) {
        g_scroll_y = max_y;
    }
}

/* Configure native page scrollbars from the current document extent.  A
 * scrollbar consumes client space, so adding one can make the other one
 * necessary; settle both styles before publishing the final page size.  This
 * follows the reference host's WM6 path and keeps an incidental small width
 * overrun from becoming a permanent horizontal scrollbar. */
static int app_update_scrollbars(HWND hwnd)
{
    SCROLLINFO info;
    RECT client;
    int client_width;
    int client_height;
    int needed_horz;
    int needed_vert;
    int size_changed;
    LONG style;
    LONG next_style;

    if (hwnd == NULL) {
        return 0;
    }
    if (g_headless_mode) {
        g_page_width = g_headless_width;
        g_page_height = g_headless_height;
        app_clamp_scroll();
        return 0;
    }
    size_changed = 0;
    g_scrollbar_settle_depth++;
    /* Evaluate scrollbars once against the current layout metrics so toggling
     * WS_VSCROLL does not re-check a stale document width and falsely flash
     * WS_HSCROLL before the caller re-lays out at the updated client width. */
    if (GetClientRect(hwnd, &client)) {
        client_width = client.right - client.left;
        client_height = client.bottom - client.top;
        needed_horz = g_document_width > client_width;
        needed_vert = g_document_height > client_height;
        style = GetWindowLong(hwnd, GWL_STYLE);
        next_style = style;
        if (needed_horz) {
            next_style |= WS_HSCROLL;
        } else {
            next_style &= ~WS_HSCROLL;
        }
        if (needed_vert) {
            next_style |= WS_VSCROLL;
        } else {
            next_style &= ~WS_VSCROLL;
        }
        if (next_style != style) {
            SetWindowLong(hwnd, GWL_STYLE, next_style);
            SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                    SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    }
    if (!GetClientRect(hwnd, &client)) {
        g_scrollbar_settle_depth--;
        return 0;
    }
    client_width = client.right - client.left;
    client_height = client.bottom - client.top;
    if (client_width < 1) {
        client_width = 1;
    }
    if (client_height < 1) {
        client_height = 1;
    }
    if (g_page_width != client_width || g_page_height != client_height) {
        size_changed = 1;
    }
    g_page_width = client_width;
    g_page_height = client_height;
    app_clamp_scroll();
    memset(&info, 0, sizeof(info));
    info.cbSize = sizeof(info);
    info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    info.nMin = 0;
    info.nMax = (g_document_width > 0) ? g_document_width - 1 : 0;
    info.nPage = (UINT) client_width;
    info.nPos = g_scroll_x;
    SetScrollInfo(hwnd, SB_HORZ, &info, TRUE);
    info.nMax = (g_document_height > 0) ? g_document_height - 1 : 0;
    info.nPage = (UINT) client_height;
    info.nPos = g_scroll_y;
    SetScrollInfo(hwnd, SB_VERT, &info, TRUE);
    g_scrollbar_settle_depth--;
    return size_changed;
}

/* Keep the scrollbar range/page stable during a drag or keyboard scroll.
 * Reapplying the full SCROLLINFO causes the native scrollbar and its parent
 * to redraw on every thumb-track message.  The range is owned by layout;
 * scrolling only changes the current positions. */
static void app_set_scrollbar_positions(HWND hwnd)
{
    if (hwnd == NULL) {
        return;
    }
    SetScrollPos(hwnd, SB_HORZ, g_scroll_x, TRUE);
    SetScrollPos(hwnd, SB_VERT, g_scroll_y, TRUE);
}

/* Move an already laid-out page without changing its document geometry.
 * This mirrors the test_host viewport path: shift retained pixels, invalidate
 * only the newly exposed strip, then synchronously paint that strip.  Layout
 * and native-control reconciliation remain on the resize/content paths. */
static int app_scroll_to_position(HWND hwnd, int target_x, int target_y)
{
    RECT client;
    RECT scroll_rect;
    int old_x;
    int old_y;
    int applied_x;
    int applied_y;
    int scroll_result;
    int horizontal_result;
    int vertical_result;

    if (hwnd == NULL || !IsWindow(hwnd) ||
            !GetClientRect(hwnd, &client)) {
        return 0;
    }
    old_x = g_scroll_x;
    old_y = g_scroll_y;
    g_scroll_x = target_x;
    g_scroll_y = target_y;
    app_clamp_scroll();
    applied_x = g_scroll_x - old_x;
    applied_y = g_scroll_y - old_y;
    if (applied_x == 0 && applied_y == 0) {
        return 0;
    }
    app_set_scrollbar_positions(hwnd);
    if (g_controls != NULL) {
        AppControls_PrepareForScroll(g_controls);
    }
    scroll_rect = client;
    /* Shift retained parent pixels and visible native children together in
     * one atomic ScrollWindowEx pass so COMBOBOX/BUTTON/EDIT controls track
     * page text without double-moving or forcing full child repaints.
     * CE can reject a diagonal ScrollWindowEx even though each single-axis
     * move succeeds. Accumulate both invalid strips before one WM_PAINT.
     * Never retain old pixels after a failed GDI scroll: the document offsets
     * already changed, so repaint the viewport without doing layout again. */
    horizontal_result = NULLREGION;
    vertical_result = NULLREGION;
    if (applied_x != 0) {
        horizontal_result = ScrollWindowEx(hwnd, -applied_x, 0,
                &scroll_rect, &scroll_rect, NULL, NULL,
                SW_INVALIDATE | SW_SCROLLCHILDREN);
    }
    if (applied_y != 0) {
        vertical_result = ScrollWindowEx(hwnd, 0, -applied_y,
                &scroll_rect, &scroll_rect, NULL, NULL,
                SW_INVALIDATE | SW_SCROLLCHILDREN);
    }
    scroll_result = horizontal_result == ERROR || vertical_result == ERROR ?
            ERROR : horizontal_result;
    if (scroll_result == ERROR) InvalidateRect(hwnd, NULL, FALSE);
    if (g_controls != NULL) {
        AppControls_RepositionForScroll(g_controls, g_document, g_scroll_x,
                g_scroll_y);
    }
    if (g_page_media != NULL) {
        AppPageMedia_RepositionForScroll(g_page_media, g_scroll_x, g_scroll_y);
    }
#ifdef _DEBUG
    if (scroll_result == ERROR || g_scroll_paint_probe) {
        char message[160];
        RECT update;
        int pending;

        pending = GetUpdateRect(hwnd, &update, FALSE);
        _snprintf(message, sizeof(message) - 1,
                "positron scroll-pixels result=%d axes=%d,%d pending=%d delta=%d,%d client=%d,%d\r\n",
                scroll_result, horizontal_result, vertical_result,
                pending, applied_x, applied_y,
                client.right, client.bottom);
        message[sizeof(message) - 1] = '\0';
        AppDebug_Log(message);
    }
#endif
    UpdateWindow(hwnd);
    if (g_controls != NULL) {
        AppControls_FlushScrollPaints(g_controls);
    }
    return 1;
}

static void app_scroll_by(HWND hwnd, int dx, int dy)
{
    int effective_dpi;

    if (app_scroll_to_position(hwnd, g_scroll_x + dx,
            g_scroll_y + dy)) {
        if (g_script != NULL) {
            effective_dpi = app_effective_page_dpi(
                    g_page_kind == 0 && g_runtime_app == NULL);
            (void) AppScript_NotifyScroll(g_script,
                    MulDiv(g_scroll_x, 96, effective_dpi),
                    MulDiv(g_scroll_y, 96, effective_dpi));
        }
    }
}

/* These are platform viewport adapters. Browser owns entry identity/state;
 * Core owns fragment lookup. Never infer same-document identity from a URL. */
static int app_history_bound(void)
{
    return g_document != NULL && g_app.history_document_id != 0 &&
            g_app.history_document_id == PBrowser_HistoryEntryDocumentId(
            g_history, PBrowser_HistoryIndex(g_history));
}

static void app_history_save_scroll(void)
{
    if (app_history_bound()) {
        (void) PBrowser_HistorySetEntryScroll(g_history,
                PBrowser_HistoryIndex(g_history), g_scroll_x, g_scroll_y);
    }
}

static void app_history_bind_page(void)
{
    g_app.history_document_id = PBrowser_HistoryEntryDocumentId(g_history,
            PBrowser_HistoryIndex(g_history));
}

static void app_history_notify_scroll(void)
{
    int effective_dpi;

    if (g_script != NULL) {
        effective_dpi = app_effective_page_dpi(
                g_page_kind == 0 && g_runtime_app == NULL);
        (void) AppScript_NotifyScroll(g_script,
                MulDiv(g_scroll_x, 96, effective_dpi),
                MulDiv(g_scroll_y, 96, effective_dpi));
    }
}

static int app_scroll_to_fragment(const char *url)
{
    const char *fragment;
    int x;
    int y;

    fragment = url != NULL ? strchr(url, '#') : NULL;
    if (g_document == NULL || fragment == NULL) {
        return 0;
    }
    if (strchr(fragment + 1, '%') != NULL) {
        return 0;
    }
    x = 0;
    y = 0;
    /* The Core API accepts decoded UTF-8 tokens, not URL percent decoding.
     * Do not add a second URL decoder to the application. */
    if (fragment[1] != '\0' &&
            PCore_FragmentInfoByToken(g_document, fragment + 1, &x, &y,
            NULL, NULL) != 0) {
        return 0;
    }
    (void) app_scroll_to_position(g_page_window, app_scale_dpi(x),
            app_scale_dpi(y));
    app_history_notify_scroll();
    return 1;
}

static void app_history_restore_scroll(int index)
{
    int mode;
    int x;
    int y;

    if (AppScript_GetScrollRestoration(g_script, &mode) != 0 ||
            mode == PBROWSER_SCROLL_RESTORATION_MANUAL) {
        return;
    }
    x = 0;
    y = 0;
    (void) PBrowser_HistoryEntryScroll(g_history, index, &x, &y);
    (void) app_scroll_to_position(g_page_window, x, y);
    app_history_notify_scroll();
}

/* Core owns nested overflow geometry and scrollbar state.  The EXE only
 * translates the retained dirty rectangle into the page child window so a
 * table drag does not force a full page repaint. */
static void app_invalidate_overflow(HWND hwnd)
{
    RECT client;
    RECT dirty;
    int x;
    int y;
    int w;
    int h;

    if (g_document == NULL || !PCore_OverflowDirtyRect(g_document,
            &x, &y, &w, &h)) {
        InvalidateRect(hwnd, NULL, FALSE);
        return;
    }
    GetClientRect(hwnd, &client);
    dirty.left = x - g_scroll_x - 1;
    dirty.top = y - g_scroll_y - 1;
    dirty.right = x + w - g_scroll_x + 1;
    dirty.bottom = y + h - g_scroll_y + 1;
    if (dirty.left < client.left) {
        dirty.left = client.left;
    }
    if (dirty.top < client.top) {
        dirty.top = client.top;
    }
    if (dirty.right > client.right) {
        dirty.right = client.right;
    }
    if (dirty.bottom > client.bottom) {
        dirty.bottom = client.bottom;
    }
    if (dirty.left < dirty.right && dirty.top < dirty.bottom) {
        InvalidateRect(hwnd, &dirty, FALSE);
    }
}

/* Keep Browser's element scroll state in step with Core when a retained
 * overflow scrollbar is moved by native pointer input. */
static void app_sync_overflow_scroll(void)
{
    char element_id[256];
    int element_bytes;
    int scroll_x;
    int scroll_y;

    if (g_document == NULL || g_script == NULL) {
        return;
    }
    memset(element_id, 0, sizeof(element_id));
    element_bytes = 0;
    scroll_x = 0;
    scroll_y = 0;
    if (PCore_OverflowScrollSnapshot(g_document, element_id,
            sizeof(element_id), &element_bytes, &scroll_x, &scroll_y) != 0 ||
            element_bytes <= 0 || element_bytes >= (int) sizeof(element_id) ||
            element_id[0] == '\0') {
        return;
    }
    (void) AppScript_NotifyElementScroll(g_script, element_id,
            scroll_x, scroll_y);
}

#ifdef _DEBUG
static void app_script_debug_refresh(const char *event, int result,
        int form_reset)
{
    char message[256];

    _snprintf(message, sizeof(message) - 1,
            "positron script-refresh event=%s result=%d form_reset=%d\r\n",
            event != NULL ? event : "unknown", result,
            form_reset ? 1 : 0);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

static void app_debug_pointer_down(int x, int y, int document_x,
        int document_y, int scroll_x, int scroll_y)
{
    char message[224];

    _snprintf(message, sizeof(message) - 1,
            "positron pointer-down x=%d y=%d document_x=%d document_y=%d "
            "scroll_x=%d scroll_y=%d\r\n", x, y, document_x, document_y,
            scroll_x, scroll_y);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}
#endif

static void app_set_focus_ids(int page_kind)
{
    g_focus_count = 0;
    g_focus_index = -1;
    g_focus_id[0] = '\0';
    if (page_kind > APP_PAGE_CONTROLS) {
        int i;

        g_focus_count = AppInternalPages_FocusIds(g_document,
                g_app.internal_focus_ids);
        for (i = 0; i < g_focus_count; i++) {
            g_focus_ids[i] = g_app.internal_focus_ids[i];
        }
    } else if (page_kind == APP_PAGE_WELCOME) {
        g_focus_ids[g_focus_count++] = "controls";
        g_focus_ids[g_focus_count++] = "reload";
        g_focus_ids[g_focus_count++] = "final";
    } else if (page_kind == APP_PAGE_CONTROLS) {
        g_focus_ids[g_focus_count++] = "welcome";
        g_focus_ids[g_focus_count++] = "welcome2";
        g_focus_ids[g_focus_count++] = "home";
    }
}

static void app_script_schedule_refresh(void *pw, AppScriptContext *context,
        int form_reset)
{
    AppHostContext *host;

    host = (AppHostContext *) pw;
    if (host == NULL || context == NULL || host->script != context ||
            host->document == NULL) {
        return;
    }
    if (g_script_refresh_pending && g_script_refresh_context == context) {
        if (form_reset) {
            g_script_refresh_form_reset = 1;
        }
#ifdef _DEBUG
        app_script_debug_refresh("coalesced", 0, g_script_refresh_form_reset);
#endif
        return;
    }
    g_script_refresh_pending = 1;
    g_script_refresh_form_reset = form_reset ? 1 : 0;
    g_script_refresh_context = context;
    if (host->window == NULL || !PostMessage(host->window,
            APP_WM_CONTROLS_REFRESH,
            (host->tab_id << 1) | (g_script_refresh_form_reset ?
            APP_CONTROLS_REFRESH_FORM_RESET : 0),
            (LPARAM) context)) {
#ifdef _DEBUG
        app_script_debug_refresh("post-failed", 0, form_reset);
#endif
        g_script_refresh_pending = 0;
        g_script_refresh_form_reset = 0;
        g_script_refresh_context = NULL;
    } else {
#ifdef _DEBUG
        app_script_debug_refresh("posted", 0, form_reset);
#endif
    }
}

static void app_script_mutated(void *pw, AppScriptContext *context)
{
    app_script_schedule_refresh(pw, context, 0);
}

static void app_script_title_changed(void *pw, AppScriptContext *context)
{
    AppHostContext *host;

    host = (AppHostContext *) pw;
    if (host == NULL || context == NULL || host != &g_app ||
            host->script != context || host->document == NULL ||
            AppScript_Document(context) != host->document) {
        return;
    }
    app_address_refresh();
}

static void app_script_form_reset_applied(void *pw,
        AppScriptContext *context)
{
    app_script_schedule_refresh(pw, context, 1);
}

static int app_script_contenteditable_selection_get(void *pw,
        AppScriptContext *context, const char *element_id, int *out_start,
        int *out_end, int *out_direction)
{
    AppHostContext *host;

    host = (AppHostContext *) pw;
    if (host == NULL || context == NULL || host->script != context ||
            host->document == NULL ||
            AppScript_Document(context) != host->document ||
            g_controls == NULL) {
        return 0;
    }
    return AppControls_GetContentEditableSelection(g_controls, context,
            element_id, out_start, out_end, out_direction);
}

static int app_script_contenteditable_selection_set(void *pw,
        AppScriptContext *context, const char *element_id, int start,
        int end, int direction)
{
    AppHostContext *host;

    host = (AppHostContext *) pw;
    if (host == NULL || context == NULL || host->script != context ||
            host->document == NULL ||
            AppScript_Document(context) != host->document ||
            g_controls == NULL) {
        return 0;
    }
    return AppControls_SetContentEditableSelection(g_controls, context,
            element_id, start, end, direction);
}

static void app_controls_changed(void *pw)
{
    AppHostContext *host;

    host = (AppHostContext *) pw;
    if (host == NULL || host != &g_app || g_controls == NULL ||
            host->document == NULL) {
        return;
    }
    if (host->page_kind == APP_I18N_PAGE_DOWNLOADS)
        app_download_prepare_sync(1);
    if (host->page_kind == APP_I18N_PAGE_HISTORY)
        (void) PCore_NodeValueById(host->document, "visits-query", g_tab->visits_input,
                sizeof(g_tab->visits_input), NULL);
    if (!AppControls_LastChangeNeedsRelayout(g_controls)) {
        return;
    }
    if (app_relayout() != 0) {
        app_set_status(APP_TEXT_STATUS_LAYOUT);
        return;
    }
    InvalidateRect(host->page_window, NULL, FALSE);
}

static int app_script_scroll(void *pw, AppScriptContext *context,
        const PBrowserScriptScrollInfo *info, int *out_x, int *out_y)
{
    AppHostContext *host;
    int device_x;
    int device_y;
    int result;

    host = (AppHostContext *) pw;
    if (host == NULL || context == NULL || info == NULL || out_x == NULL ||
            out_y == NULL || info->size < sizeof(*info) ||
            info->scroll_x < 0 || info->scroll_y < 0) {
        return -1;
    }
    if (host->script != context || host->document == NULL) {
        *out_x = info->scroll_x;
        *out_y = info->scroll_y;
        return 0;
    }
    if (info->element_id != NULL && info->element_id[0] != '\0') {
        result = PCore_NodeOverflowScrollToById(host->document,
                info->element_id, info->scroll_x, info->scroll_y,
                out_x, out_y);
        if (result == 2) {
            *out_x = 0;
            *out_y = 0;
            return 0;
        }
        if (result != 0) {
            return -1;
        }
        InvalidateRect(host->page_window, NULL, FALSE);
        return 0;
    }
    device_x = MulDiv(info->scroll_x, host->dpi > 0 ? host->dpi : 96,
            96);
    device_y = MulDiv(info->scroll_y, host->dpi > 0 ? host->dpi : 96,
            96);
    (void) app_scroll_to_position(host->page_window, device_x, device_y);
    *out_x = MulDiv(host->scroll_x, 96, host->dpi > 0 ? host->dpi : 96);
    *out_y = MulDiv(host->scroll_y, 96, host->dpi > 0 ? host->dpi : 96);
    return 0;
}

static int app_forms_read_file(void *pw, const char *path,
        char **out_data, int *out_len)
{
    int wide_chars;
    WCHAR *wide_path;
    HANDLE file;
    DWORD high;
    DWORD low;
    DWORD read_count;
    char *data;
    DWORD offset;

    (void) pw;
    if (path == NULL || path[0] == '\0' || out_data == NULL ||
            out_len == NULL) {
        return 1;
    }
    *out_data = NULL;
    *out_len = 0;
    wide_chars = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wide_chars <= 0) {
        wide_chars = MultiByteToWideChar(CP_ACP, 0, path, -1, NULL, 0);
    }
    if (wide_chars <= 0) {
        return 1;
    }
    wide_path = (WCHAR *) malloc((size_t) wide_chars * sizeof(WCHAR));
    if (wide_path == NULL) {
        return 1;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wide_path,
            wide_chars) <= 0 && MultiByteToWideChar(CP_ACP, 0, path, -1,
            wide_path, wide_chars) <= 0) {
        free(wide_path);
        return 1;
    }
    file = CreateFileW(wide_path, GENERIC_READ, FILE_SHARE_READ, NULL,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wide_path);
    if (file == INVALID_HANDLE_VALUE) {
        return 1;
    }
    high = 0;
    low = GetFileSize(file, &high);
    if ((low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) ||
            high != 0 || low > APP_FORMS_BODY_MAX_BYTES) {
        CloseHandle(file);
        return 1;
    }
    data = (char *) malloc(low > 0 ? (size_t) low : 1U);
    if (data == NULL) {
        CloseHandle(file);
        return 1;
    }
    offset = 0;
    while (offset < low) {
        read_count = 0;
        if (!ReadFile(file, data + offset, low - offset, &read_count, NULL) ||
                read_count == 0) {
            free(data);
            CloseHandle(file);
            return 1;
        }
        offset += read_count;
    }
    CloseHandle(file);
    *out_data = data;
    *out_len = (int) low;
    return 0;
}

static void app_forms_free_file(void *pw, char *data)
{
    (void) pw;
    free(data);
}

static int app_wide_text_to_utf8(const WCHAR *source, char *target,
        int target_capacity)
{
    int source_length;
    int bytes;

    if (source == NULL || target == NULL || target_capacity <= 1) {
        return 1;
    }
    target[0] = '\0';
    source_length = lstrlenW(source);
    bytes = WideCharToMultiByte(CP_UTF8, 0, source, source_length,
            target, target_capacity - 1, NULL, NULL);
    if (bytes <= 0) {
        bytes = WideCharToMultiByte(CP_ACP, 0, source, source_length,
                target, target_capacity - 1, NULL, NULL);
    }
    if (bytes <= 0 || bytes >= target_capacity) {
        target[0] = '\0';
        return 1;
    }
    target[bytes] = '\0';
    return 0;
}

static int app_wide_buffer_to_utf8(const WCHAR *source, int source_chars,
        char *target, int target_capacity)
{
    int bytes;

    if (source == NULL || source_chars < 0 || target == NULL ||
            target_capacity <= 1) {
        return 1;
    }
    target[0] = '\0';
    if (source_chars == 0) {
        return 0;
    }
    bytes = WideCharToMultiByte(CP_UTF8, 0, source, source_chars,
            target, target_capacity - 1, NULL, NULL);
    if (bytes <= 0) {
        bytes = WideCharToMultiByte(CP_ACP, 0, source, source_chars,
                target, target_capacity - 1, NULL, NULL);
    }
    if (bytes <= 0 || bytes >= target_capacity) {
        target[0] = '\0';
        return 1;
    }
    target[bytes] = '\0';
    return 0;
}

static int app_command_space(WCHAR value)
{
    return value == L' ' || value == L'\t' || value == L'\r' ||
            value == L'\n' || value == L'\f' || value == L'\v';
}

static int app_command_looks_like_path(const WCHAR *text, int length)
{
    const WCHAR *value;
    int i;

    value = text;
    for (i = 0; i < length; ++i) {
        if (text[i] == L'=') {
            value = text + i + 1;
            length -= i + 1;
            break;
        }
    }
    if (length >= 1 && value[0] == L'\\') {
        return 1;
    }
    if (length >= 3 && ((value[0] >= L'A' && value[0] <= L'Z') ||
            (value[0] >= L'a' && value[0] <= L'z')) &&
            value[1] == L':' && value[2] == L'\\') {
        return 1;
    }
    return 0;
}

/* Read one bounded Windows command-line argument without depending on
 * CommandLineToArgvW, which is not present on every WM6 image.  Backslash-
 * quote is accepted so a JavaScript string can be passed inside a quoted
 * --eval value, while trailing backslashes in quoted Windows paths are kept. */
static int app_command_line_next_arg(const WCHAR **cursor, WCHAR *output,
        int output_capacity)
{
    const WCHAR *current;
    int length;
    int quoted;

    if (cursor == NULL || *cursor == NULL || output == NULL ||
            output_capacity <= 1) {
        return -1;
    }
    current = *cursor;
    while (app_command_space(*current)) {
        current++;
    }
    if (*current == L'\0') {
        *cursor = current;
        output[0] = L'\0';
        return 0;
    }
    length = 0;
    quoted = 0;
    while (*current != L'\0') {
        if (*current == L'\\' && current[1] == L'"') {
            if (quoted &&
                    (current[2] == L'\0' || app_command_space(current[2])) &&
                    app_command_looks_like_path(output, length)) {
                if (length + 1 >= output_capacity) {
                    return -1;
                }
                output[length++] = L'\\';
                quoted = 0;
                current += 2;
                continue;
            }
            if (length + 1 >= output_capacity) {
                return -1;
            }
            output[length++] = L'"';
            current += 2;
            continue;
        }
        if (*current == L'"') {
            quoted = !quoted;
            current++;
            continue;
        }
        if (!quoted && app_command_space(*current)) {
            break;
        }
        if (length + 1 >= output_capacity) {
            return -1;
        }
        output[length++] = *current++;
    }
    if (quoted) {
        return -1;
    }
    output[length] = L'\0';
    while (app_command_space(*current)) {
        current++;
    }
    *cursor = current;
    return 1;
}

static int app_command_ascii_equal(const WCHAR *value, const char *ascii)
{
    int index;
    WCHAR wide;
    char character;

    if (value == NULL || ascii == NULL) {
        return 0;
    }
    index = 0;
    while (ascii[index] != '\0') {
        wide = value[index];
        character = ascii[index];
        if (wide >= L'A' && wide <= L'Z') {
            wide = (WCHAR) (wide + (L'a' - L'A'));
        }
        if (character >= 'A' && character <= 'Z') {
            character = (char) (character + ('a' - 'A'));
        }
        if (wide != (WCHAR) (unsigned char) character) {
            return 0;
        }
        index++;
    }
    return value[index] == L'\0';
}

static int app_command_ascii_prefix(const WCHAR *value, const char *ascii)
{
    int index;
    WCHAR wide;
    char character;

    if (value == NULL || ascii == NULL) {
        return 0;
    }
    index = 0;
    while (ascii[index] != '\0') {
        wide = value[index];
        character = ascii[index];
        if (wide == L'\0') {
            return 0;
        }
        if (wide >= L'A' && wide <= L'Z') {
            wide = (WCHAR) (wide + (L'a' - L'A'));
        }
        if (character >= 'A' && character <= 'Z') {
            character = (char) (character + ('a' - 'A'));
        }
        if (wide != (WCHAR) (unsigned char) character) {
            return 0;
        }
        index++;
    }
    return 1;
}

static int app_command_copy_value(const WCHAR *argument, const char *prefix,
        WCHAR *output, int output_capacity)
{
    int prefix_length;
    int length;

    if (argument == NULL || prefix == NULL || output == NULL ||
            output_capacity <= 1 || !app_command_ascii_prefix(argument,
            prefix)) {
        return 0;
    }
    prefix_length = (int) strlen(prefix);
    if (argument[prefix_length] != L'=') {
        return 0;
    }
    length = lstrlenW(argument + prefix_length + 1);
    if (length <= 0 || length >= output_capacity) {
        return -1;
    }
    memcpy(output, argument + prefix_length + 1,
            (size_t) (length + 1) * sizeof(WCHAR));
    return 1;
}

/* Build the private --click convenience source without allowing the selector
 * to escape the bounded JavaScript string literal.  The selector remains
 * page-provided input; this helper only quotes it and does not broaden the
 * document facade or create a second automation language. */
static int app_build_startup_click_script(const char *selector,
        char *output, int output_capacity)
{
    static const char prefix[] =
            "var e=document.querySelector('";
    static const char suffix[] =
            "');if(!e){throw new Error('startup click target not found');}"
            "e.click();";
    size_t selector_length;
    size_t prefix_length;
    size_t suffix_length;
    size_t i;
    int position;
    unsigned char byte;

    if (selector == NULL || output == NULL || output_capacity <= 1) {
        return 1;
    }
    output[0] = '\0';
    selector_length = strlen(selector);
    if (selector_length == 0 ||
            selector_length > APP_STARTUP_SELECTOR_MAX_BYTES) {
        return 1;
    }
    prefix_length = strlen(prefix);
    suffix_length = strlen(suffix);
    if (prefix_length + suffix_length + selector_length * 2U + 1U >=
            (size_t) output_capacity) {
        return 1;
    }
    position = 0;
    memcpy(output + position, prefix, prefix_length);
    position += (int) prefix_length;
    for (i = 0; i < selector_length; i++) {
        byte = (unsigned char) selector[i];
        if (byte < 0x20U || byte == 0x7fU) {
            output[0] = '\0';
            return 1;
        }
        if (byte == '\\' || byte == '\'') {
            output[position++] = '\\';
        }
        output[position++] = (char) byte;
    }
    memcpy(output + position, suffix, suffix_length);
    position += (int) suffix_length;
    output[position] = '\0';
    return 0;
}

static int app_parse_headless_ulong(const WCHAR *text,
        unsigned long *out_value)
{
    unsigned long value;
    int digits;

    if (text == NULL || out_value == NULL) {
        return 1;
    }
    value = 0;
    digits = 0;
    while (*text >= L'0' && *text <= L'9') {
        if (value > 400000000UL) {
            return 1;
        }
        value = value * 10UL + (unsigned long) (*text - L'0');
        digits++;
        text++;
    }
    if (digits == 0 || *text != L'\0') {
        return 1;
    }
    *out_value = value;
    return 0;
}

static int app_parse_headless_window_size(const WCHAR *text,
        int *out_width, int *out_height)
{
    unsigned long width;
    unsigned long height;
    int digits;

    if (text == NULL || out_width == NULL || out_height == NULL) {
        return 1;
    }
    width = 0;
    digits = 0;
    while (*text >= L'0' && *text <= L'9') {
        if (width > 10000UL) {
            return 1;
        }
        width = width * 10UL + (unsigned long) (*text - L'0');
        digits++;
        text++;
    }
    if (digits == 0 || (*text != L',' && *text != L'x' && *text != L'X')) {
        return 1;
    }
    text++;
    if (app_parse_headless_ulong(text, &height) != 0) {
        return 1;
    }
    if (width < 120UL || width > 4096UL || height < 120UL || height > 4096UL) {
        return 1;
    }
    *out_width = (int) width;
    *out_height = (int) height;
    return 0;
}

static int app_parse_viewport_scale(const WCHAR *text, int *out_pct)
{
    if (text == NULL || out_pct == NULL) {
        return 1;
    }
    if (app_command_ascii_equal(text, "auto") ||
            app_command_ascii_equal(text, "0")) {
        *out_pct = 0;
        return 0;
    }
    if (app_command_ascii_equal(text, "1") ||
            app_command_ascii_equal(text, "1x") ||
            app_command_ascii_equal(text, "100") ||
            app_command_ascii_equal(text, "100%")) {
        *out_pct = 100;
        return 0;
    }
    if (app_command_ascii_equal(text, "1.25") ||
            app_command_ascii_equal(text, "1.25x") ||
            app_command_ascii_equal(text, "125") ||
            app_command_ascii_equal(text, "125%")) {
        *out_pct = 125;
        return 0;
    }
    if (app_command_ascii_equal(text, "1.5") ||
            app_command_ascii_equal(text, "1.5x") ||
            app_command_ascii_equal(text, "150") ||
            app_command_ascii_equal(text, "150%")) {
        *out_pct = 150;
        return 0;
    }
    if (app_command_ascii_equal(text, "2") ||
            app_command_ascii_equal(text, "2x") ||
            app_command_ascii_equal(text, "200") ||
            app_command_ascii_equal(text, "200%")) {
        *out_pct = 200;
        return 0;
    }
    return 1;
}

static int app_parse_startup_arguments(LPWSTR command_line,
        char *out_reference, int reference_capacity, int *out_has_reference,
        char *out_script, int script_capacity, int *out_has_script,
        char *out_click_selector, int click_selector_capacity,
        int *out_has_click)
{
    static WCHAR argument[APP_COMMAND_ARG_MAX];
    static WCHAR value[APP_COMMAND_ARG_MAX];
    static char selector[APP_STARTUP_SELECTOR_MAX_BYTES + 1];
    static char canonical_app[64];
    const WCHAR *cursor;
    int result;
    int value_result;
    int has_reference;
    int has_script;

    if (out_reference == NULL || reference_capacity <= 1 ||
            out_has_reference == NULL || out_script == NULL ||
            script_capacity <= 1 || out_has_script == NULL ||
            out_click_selector == NULL || click_selector_capacity <= 1 ||
            out_has_click == NULL) {
        return 1;
    }
    out_reference[0] = '\0';
    g_startup_app_directory[0] = '\0';
    g_startup_runtime_kind=APP_RUNTIME_DEVELOPMENT;
    g_startup_approve_pxi=0;
    g_headless_mode = 0;
    g_headless_width = APP_HEADLESS_DEFAULT_WIDTH;
    g_headless_height = APP_HEADLESS_DEFAULT_HEIGHT;
    g_headless_timeout_ms = APP_HEADLESS_DEFAULT_TIMEOUT_MS;
    g_headless_exit_code = 0;
    g_headless_done = 0;
    g_headless_screenshot_path[0] = L'\0';
    g_headless_metrics_path[0] = L'\0';
    g_viewport_scale_override = -1;
    g_startup_accel_mode = POSITRON_ACCEL_MODE_AUTO;
    g_startup_play_target[0] = '\0';
    out_script[0] = '\0';
    out_click_selector[0] = '\0';
    *out_has_reference = 0;
    *out_has_script = 0;
    *out_has_click = 0;
    has_reference = 0;
    has_script = 0;
    cursor = command_line != NULL ? command_line : L"";
    for (;;) {
        result = app_command_line_next_arg(&cursor, argument,
                sizeof(argument) / sizeof(argument[0]));
        if (result < 0) {
            return 1;
        }
        if (result == 0) {
            break;
        }
#ifdef _DEBUG
        if(app_command_ascii_equal(argument,"--selftest-runtime-installed")) {
            if(g_runtime_debug_mode) return 1;
            g_runtime_debug_mode=4; wcscpy(argument,L"--app");
        }
        if (app_command_ascii_equal(argument, "--selftest-runtime-app") ||
                app_command_ascii_equal(argument, "--selftest-runtime-sql") ||
                app_command_ascii_equal(argument, "--selftest-runtime-notes")) {
            if (g_runtime_debug_mode) return 1;
            g_runtime_debug_mode = app_command_ascii_equal(argument, "--selftest-runtime-notes") ? 3 :
                    (app_command_ascii_equal(argument, "--selftest-runtime-sql") ? 2 : 1);
            wcscpy(argument, L"--app-dir");
        }
#endif
        if (app_command_ascii_equal(argument,"--approve-pxi")) {
            if (g_startup_approve_pxi) return 1;
            g_startup_approve_pxi=1;
            continue;
        }
        if (app_command_ascii_equal(argument, "--force-ce5-shell")) {
            AppShell_SetForceCe5(1);
            continue;
        }
        value_result = app_command_copy_value(argument, "--play", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result != 0 || app_command_ascii_equal(argument, "--play")) {
            if (value_result < 0 || g_startup_play_target[0] != '\0') {
                return 1;
            }
            if (value_result == 0 && app_command_line_next_arg(&cursor, value,
                    sizeof(value) / sizeof(value[0])) != 1) {
                return 1;
            }
            if (app_wide_buffer_to_utf8(value, lstrlenW(value),
                    g_startup_play_target, sizeof(g_startup_play_target)) != 0 ||
                    g_startup_play_target[0] == '\0') {
                return 1;
            }
            continue;
        }
        value_result = app_command_copy_value(argument, "--accel", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result != 0 ||
                app_command_ascii_equal(argument, "--accel")) {
            char mode_utf8[32];
            PositronAccelMode parsed_mode;

            if (value_result < 0) {
                return 1;
            }
            if (value_result == 0 && app_command_line_next_arg(&cursor, value,
                    sizeof(value) / sizeof(value[0])) != 1) {
                return 1;
            }
            if (app_wide_buffer_to_utf8(value, lstrlenW(value), mode_utf8,
                    sizeof(mode_utf8)) != 0 ||
                    !PositronAccel_ParseMode(mode_utf8, &parsed_mode)) {
                return 1;
            }
            g_startup_accel_mode = parsed_mode;
            continue;
        }
        if (app_command_ascii_equal(argument, "--headless") ||
                app_command_ascii_equal(argument, "--headless=new")) {
            if (g_headless_mode) {
                return 1;
            }
            g_headless_mode = 1;
            continue;
        }
        value_result = app_command_copy_value(argument, "--window-size", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result != 0 ||
                app_command_ascii_equal(argument, "--window-size")) {
            if (value_result < 0) {
                return 1;
            }
            if (value_result == 0 && app_command_line_next_arg(&cursor, value,
                    sizeof(value) / sizeof(value[0])) != 1) {
                return 1;
            }
            if (app_parse_headless_window_size(value, &g_headless_width,
                    &g_headless_height) != 0) {
                return 1;
            }
            continue;
        }
        value_result = app_command_copy_value(argument, "--screenshot", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result != 0 ||
                app_command_ascii_equal(argument, "--screenshot")) {
            if (value_result < 0 || g_headless_screenshot_path[0] != L'\0') {
                return 1;
            }
            if (value_result == 0 && app_command_line_next_arg(&cursor, value,
                    sizeof(value) / sizeof(value[0])) != 1) {
                return 1;
            }
            if (value[0] == L'\0' ||
                    lstrlenW(value) >= (int) (sizeof(g_headless_screenshot_path) /
                    sizeof(g_headless_screenshot_path[0]))) {
                return 1;
            }
            lstrcpyW(g_headless_screenshot_path, value);
            continue;
        }
        value_result = app_command_copy_value(argument, "--dump-metrics", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result != 0 ||
                app_command_ascii_equal(argument, "--dump-metrics")) {
            if (value_result < 0 || g_headless_metrics_path[0] != L'\0') {
                return 1;
            }
            if (value_result == 0 && app_command_line_next_arg(&cursor, value,
                    sizeof(value) / sizeof(value[0])) != 1) {
                return 1;
            }
            if (value[0] == L'\0' ||
                    lstrlenW(value) >= (int) (sizeof(g_headless_metrics_path) /
                    sizeof(g_headless_metrics_path[0]))) {
                return 1;
            }
            lstrcpyW(g_headless_metrics_path, value);
            continue;
        }
        value_result = app_command_copy_value(argument, "--timeout-ms", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result != 0 ||
                app_command_ascii_equal(argument, "--timeout-ms")) {
            unsigned long timeout_ms;

            if (value_result < 0) {
                return 1;
            }
            if (value_result == 0 && app_command_line_next_arg(&cursor, value,
                    sizeof(value) / sizeof(value[0])) != 1) {
                return 1;
            }
            if (app_parse_headless_ulong(value, &timeout_ms) != 0 ||
                    timeout_ms < 1000UL || timeout_ms > 120000UL) {
                return 1;
            }
            g_headless_timeout_ms = timeout_ms;
            continue;
        }
        value_result = app_command_copy_value(argument, "--viewport-scale",
                value, sizeof(value) / sizeof(value[0]));
        if (value_result != 0 ||
                app_command_ascii_equal(argument, "--viewport-scale")) {
            int scale_pct;

            if (value_result < 0) {
                return 1;
            }
            if (value_result == 0 && app_command_line_next_arg(&cursor, value,
                    sizeof(value) / sizeof(value[0])) != 1) {
                return 1;
            }
            if (app_parse_viewport_scale(value, &scale_pct) != 0) {
                return 1;
            }
            g_viewport_scale_override = scale_pct;
            continue;
        }
        value_result=app_command_copy_value(argument,"--install",value,sizeof(value)/sizeof(value[0]));
        if(value_result || app_command_ascii_equal(argument,"--install")) {
            if(value_result<0 || g_startup_app_directory[0]) return 1;
            if(!value_result && app_command_line_next_arg(&cursor,value,sizeof(value)/sizeof(value[0]))!=1) return 1;
            if(app_wide_buffer_to_utf8(value,lstrlenW(value),g_startup_app_directory,sizeof(g_startup_app_directory)) ||
                    !g_startup_app_directory[0]) return 1;
            g_startup_runtime_kind=APP_RUNTIME_INSTALL_PXI; continue;
        }
        value_result=app_command_copy_value(argument,"--install-dir",value,sizeof(value)/sizeof(value[0]));
        if(value_result || app_command_ascii_equal(argument,"--install-dir")) {
            if(value_result<0 || g_startup_app_directory[0]) return 1;
            if(!value_result && app_command_line_next_arg(&cursor,value,sizeof(value)/sizeof(value[0]))!=1) return 1;
            if(app_wide_buffer_to_utf8(value,lstrlenW(value),g_startup_app_directory,sizeof(g_startup_app_directory)) ||
                    !g_startup_app_directory[0]) return 1;
            g_startup_runtime_kind=APP_RUNTIME_INSTALL_DIRECTORY; continue;
        }
        value_result=app_command_copy_value(argument,"--app",value,sizeof(value)/sizeof(value[0]));
        if(value_result || app_command_ascii_equal(argument,"--app")) {
            if(value_result<0 || g_startup_app_directory[0]) return 1;
            if(!value_result && app_command_line_next_arg(&cursor,value,sizeof(value)/sizeof(value[0]))!=1) return 1;
            if(app_wide_buffer_to_utf8(value,lstrlenW(value),g_startup_app_directory,sizeof(g_startup_app_directory)) ||
                    PRuntime_NormalizeId(g_startup_app_directory,(unsigned int)strlen(g_startup_app_directory),
                    canonical_app,sizeof(canonical_app))!=PRUNTIME_OK) return 1;
            strcpy(g_startup_app_directory,canonical_app);
            g_startup_runtime_kind=APP_RUNTIME_INSTALLED; continue;
        }
        value_result = app_command_copy_value(argument, "--app-dir", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result != 0 || app_command_ascii_equal(argument, "--app-dir")) {
            if (value_result < 0 || g_startup_app_directory[0]) return 1;
            if (value_result == 0 && app_command_line_next_arg(&cursor, value,
                    sizeof(value) / sizeof(value[0])) != 1) return 1;
            if (app_wide_buffer_to_utf8(value, lstrlenW(value),
                    g_startup_app_directory, sizeof(g_startup_app_directory)) != 0 ||
                    !g_startup_app_directory[0]) return 1;
            continue;
        }
        value_result = app_command_copy_value(argument, "--url", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result == 0) {
            value_result = app_command_copy_value(argument, "-u", value,
                    sizeof(value) / sizeof(value[0]));
        }
        if (value_result == 0) {
            value_result = app_command_copy_value(argument, "/url", value,
                    sizeof(value) / sizeof(value[0]));
        }
        if (value_result != 0 || app_command_ascii_equal(argument, "--url") ||
                app_command_ascii_equal(argument, "-u") ||
                app_command_ascii_equal(argument, "/url")) {
            if (value_result < 0 || has_reference) {
                return 1;
            }
            if (value_result == 0) {
                result = app_command_line_next_arg(&cursor, value,
                        sizeof(value) / sizeof(value[0]));
                if (result != 1) {
                    return 1;
                }
            }
            if (app_wide_buffer_to_utf8(value, lstrlenW(value),
                    out_reference, reference_capacity) != 0 ||
                    out_reference[0] == '\0') {
                return 1;
            }
            has_reference = 1;
            continue;
        }
        value_result = app_command_copy_value(argument, "--eval", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result == 0) {
            value_result = app_command_copy_value(argument, "-e", value,
                    sizeof(value) / sizeof(value[0]));
        }
        if (value_result == 0) {
            value_result = app_command_copy_value(argument, "/eval", value,
                    sizeof(value) / sizeof(value[0]));
        }
        if (value_result != 0 || app_command_ascii_equal(argument, "--eval") ||
                app_command_ascii_equal(argument, "-e") ||
                app_command_ascii_equal(argument, "/eval")) {
            if (value_result < 0 || has_script) {
                return 1;
            }
            if (value_result == 0) {
                result = app_command_line_next_arg(&cursor, value,
                        sizeof(value) / sizeof(value[0]));
                if (result != 1) {
                    return 1;
                }
            }
            if (app_wide_buffer_to_utf8(value, lstrlenW(value), out_script,
                    script_capacity) != 0 || out_script[0] == '\0') {
                return 1;
            }
            has_script = 1;
            continue;
        }
        value_result = app_command_copy_value(argument, "--click", value,
                sizeof(value) / sizeof(value[0]));
        if (value_result == 0) {
            value_result = app_command_copy_value(argument, "-c", value,
                    sizeof(value) / sizeof(value[0]));
        }
        if (value_result == 0) {
            value_result = app_command_copy_value(argument, "/click", value,
                    sizeof(value) / sizeof(value[0]));
        }
        if (value_result != 0 || app_command_ascii_equal(argument, "--click") ||
                app_command_ascii_equal(argument, "-c") ||
                app_command_ascii_equal(argument, "/click")) {
            if (value_result < 0 || has_script) {
                return 1;
            }
            if (value_result == 0) {
                result = app_command_line_next_arg(&cursor, value,
                        sizeof(value) / sizeof(value[0]));
                if (result != 1) {
                    return 1;
                }
            }
            if (app_wide_buffer_to_utf8(value, lstrlenW(value), selector,
                    sizeof(selector)) != 0 ||
                    app_build_startup_click_script(selector, out_script,
                    script_capacity) != 0) {
                return 1;
            }
            if (strlen(selector) >= (size_t) click_selector_capacity) {
                return 1;
            }
            memcpy(out_click_selector, selector, strlen(selector) + 1U);
            *out_has_click = 1;
            has_script = 1;
            continue;
        }
        if (argument[0] == L'-' || argument[0] == L'/') {
            return 1;
        }
        if (has_reference || app_wide_buffer_to_utf8(argument,
                lstrlenW(argument), out_reference, reference_capacity) != 0 ||
                out_reference[0] == '\0') {
            return 1;
        }
        has_reference = 1;
    }
    *out_has_reference = has_reference;
    *out_has_script = has_script;
    if (g_startup_app_directory[0] && (has_reference || has_script)) return 1;
    if (g_startup_approve_pxi && g_startup_runtime_kind!=APP_RUNTIME_INSTALL_PXI) return 1;
    if ((g_headless_screenshot_path[0] != L'\0' ||
            g_headless_metrics_path[0] != L'\0') && !g_headless_mode) {
        return 1;
    }
    if (g_headless_mode && g_startup_app_directory[0] &&
            g_startup_runtime_kind!=APP_RUNTIME_INSTALL_PXI &&
            g_startup_runtime_kind!=APP_RUNTIME_INSTALL_DIRECTORY) {
        return 1;
    }
    return 0;
}

/* The Browser DOM facade intentionally exposes persistent wrappers by id.
 * Startup automation also needs to exercise the same native button path as a
 * user tap for common id-less controls (for example Bootstrap's
 * .navbar-toggler).  Keep this adapter application-private and bounded: it
 * matches one simple selector against the Core form-control snapshot, then
 * lets AppControls dispatch the normal trusted click transaction.  Complex
 * selectors and non-form elements still use the --eval fallback. */
static int app_startup_selector_name_char(unsigned char value)
{
    return (value >= (unsigned char) 'a' && value <= (unsigned char) 'z') ||
            (value >= (unsigned char) 'A' && value <= (unsigned char) 'Z') ||
            (value >= (unsigned char) '0' && value <= (unsigned char) '9') ||
            value == (unsigned char) '_' || value == (unsigned char) '-';
}

static int app_startup_form_attribute(HANDLE document, unsigned int index,
        const char *name, char *value, int capacity)
{
    int bytes;
    int result;

    if (value == NULL || capacity <= 1 || document == NULL || name == NULL) {
        return 0;
    }
    value[0] = '\0';
    bytes = 0;
    result = PCore_FormControlAttributeByIndex(document, index, name, value,
            capacity, &bytes);
    if (result != 0 || bytes < 0 || bytes >= capacity) {
        value[0] = '\0';
        return 0;
    }
    value[bytes] = '\0';
    return 1;
}

static int app_startup_class_contains(const char *classes, const char *wanted)
{
    const char *cursor;
    const char *start;
    size_t wanted_len;
    size_t length;

    if (classes == NULL || wanted == NULL || wanted[0] == '\0') {
        return 0;
    }
    wanted_len = strlen(wanted);
    cursor = classes;
    while (*cursor != '\0') {
        while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' ||
                *cursor == '\n' || *cursor == '\f') {
            cursor++;
        }
        start = cursor;
        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t' &&
                *cursor != '\r' && *cursor != '\n' && *cursor != '\f') {
            cursor++;
        }
        length = (size_t) (cursor - start);
        if (length == wanted_len && memcmp(start, wanted, wanted_len) == 0) {
            return 1;
        }
    }
    return 0;
}

static int app_startup_click_form_selector(const char *selector)
{
    HANDLE document;
    const char *cursor;
    char tag[16];
    char id[128];
    char classes[4][64];
    char attribute_names[4][64];
    char attribute_values[4][160];
    int attribute_has_value[4];
    int tag_len;
    int id_len;
    int class_count;
    int attribute_count;
    int selector_len;
    int i;
    int start;
    int quote;
    int found;
    int x;
    int y;
    int width;
    int height;
    int kind;
    int disabled;
    char actual[256];
    int class_match;
    int attribute_match;
    int value_start;
    int value_length;

    document = g_document;
    if (document == NULL || selector == NULL || selector[0] == '\0' ||
            g_controls == NULL) {
        return 0;
    }
    selector_len = (int) strlen(selector);
    if (selector_len <= 0 || selector_len > APP_STARTUP_SELECTOR_MAX_BYTES) {
        return 0;
    }
    memset(tag, 0, sizeof(tag));
    memset(id, 0, sizeof(id));
    memset(classes, 0, sizeof(classes));
    memset(attribute_names, 0, sizeof(attribute_names));
    memset(attribute_values, 0, sizeof(attribute_values));
    memset(attribute_has_value, 0, sizeof(attribute_has_value));
    tag_len = 0;
    id_len = 0;
    class_count = 0;
    attribute_count = 0;
    cursor = selector;
    while (*cursor != '\0' && *cursor != '#' && *cursor != '.' &&
            *cursor != '[') {
        if (!app_startup_selector_name_char((unsigned char) *cursor) ||
                tag_len >= (int) sizeof(tag) - 1) {
            return 0;
        }
        tag[tag_len++] = *cursor++;
    }
    tag[tag_len] = '\0';
    while (*cursor != '\0') {
        if (*cursor == '#') {
            cursor++;
            start = 0;
            while (app_startup_selector_name_char((unsigned char) cursor[start])) {
                start++;
            }
            if (start <= 0 || id_len != 0 || start >= (int) sizeof(id)) {
                return 0;
            }
            memcpy(id, cursor, (size_t) start);
            id[start] = '\0';
            id_len = start;
            cursor += start;
        } else if (*cursor == '.') {
            cursor++;
            start = 0;
            while (app_startup_selector_name_char((unsigned char) cursor[start])) {
                start++;
            }
            if (start <= 0 || class_count >= 4 ||
                    start >= (int) sizeof(classes[0])) {
                return 0;
            }
            memcpy(classes[class_count], cursor, (size_t) start);
            classes[class_count][start] = '\0';
            class_count++;
            cursor += start;
        } else if (*cursor == '[') {
            cursor++;
            if (attribute_count >= 4) {
                return 0;
            }
            start = 0;
            while (app_startup_selector_name_char((unsigned char) cursor[start])) {
                start++;
            }
            if (start <= 0 || start >= (int) sizeof(attribute_names[0])) {
                return 0;
            }
            memcpy(attribute_names[attribute_count], cursor, (size_t) start);
            attribute_names[attribute_count][start] = '\0';
            cursor += start;
            if (*cursor == ']') {
                cursor++;
                attribute_count++;
                continue;
            }
            if (*cursor != '=') {
                return 0;
            }
            cursor++;
            quote = 0;
            if (*cursor == '\'' || *cursor == '"') {
                quote = (int) (unsigned char) *cursor++;
            }
            value_start = 0;
            while (cursor[value_start] != '\0' &&
                    ((quote != 0 && (int) (unsigned char) cursor[value_start] !=
                    quote) || (quote == 0 && cursor[value_start] != ']'))) {
                value_start++;
            }
            value_length = value_start;
            if (value_length <= 0 || value_length >=
                    (int) sizeof(attribute_values[0])) {
                return 0;
            }
            memcpy(attribute_values[attribute_count], cursor,
                    (size_t) value_length);
            attribute_values[attribute_count][value_length] = '\0';
            cursor += value_length;
            if (quote != 0) {
                if (*cursor != (char) quote) {
                    return 0;
                }
                cursor++;
            }
            if (*cursor != ']') {
                return 0;
            }
            cursor++;
            attribute_has_value[attribute_count] = 1;
            attribute_count++;
        } else {
            return 0;
        }
    }
    if (tag_len == 0 && id_len == 0 && class_count == 0 &&
            attribute_count == 0) {
        return 0;
    }
    found = 0;
    for (i = 0; i < 64; i++) {
        x = 0;
        y = 0;
        width = 0;
        height = 0;
        kind = 0;
        disabled = 0;
        if (PCore_FormControlInfo(document, (unsigned int) i, &x, &y,
                &width, &height, &kind, NULL, &disabled) != 0) {
            break;
        }
        if (disabled || width <= 0 || height <= 0 ||
                (kind != 7 && kind != 8 && kind != 9)) {
            continue;
        }
        if (tag_len != 0 && _stricmp(tag, "button") != 0) {
            continue;
        }
        if (id_len != 0 && (!app_startup_form_attribute(document,
                (unsigned int) i, "id", actual, sizeof(actual)) ||
                strcmp(actual, id) != 0)) {
            continue;
        }
        class_match = 1;
        if (class_count > 0) {
            if (!app_startup_form_attribute(document, (unsigned int) i,
                    "class", actual, sizeof(actual))) {
                class_match = 0;
            } else {
                for (start = 0; start < class_count; start++) {
                    if (!app_startup_class_contains(actual, classes[start])) {
                        class_match = 0;
                        break;
                    }
                }
            }
        }
        if (!class_match) {
            continue;
        }
        attribute_match = 1;
        for (start = 0; start < attribute_count; start++) {
            if (!app_startup_form_attribute(document, (unsigned int) i,
                    attribute_names[start], actual, sizeof(actual))) {
                attribute_match = 0;
                break;
            }
            if (attribute_has_value[start] && strcmp(actual,
                    attribute_values[start]) != 0) {
                attribute_match = 0;
                break;
            }
        }
        if (!attribute_match) {
            continue;
        }
        if (AppControls_HandleButtonPointer(g_controls,
                x + width / 2, y + height / 2)) {
            found = 1;
            break;
        }
    }
    return found;
}

static int app_script_programmatic_click_target(void *pw,
        AppScriptContext *context, const char *element_id,
        PBrowserScriptProgrammaticClickTargetInfo *out_info)
{
    HANDLE document;
    int core_kind;
    int core_disabled;

    (void) pw;
    document = AppScript_Document(context);
    if (document == NULL || element_id == NULL || element_id[0] == '\0' ||
            out_info == NULL || out_info->size < sizeof(*out_info)) {
        return -1;
    }
    out_info->found = 0;
    out_info->x = 0;
    out_info->y = 0;
    out_info->width = 0;
    out_info->height = 0;
    out_info->kind = 0;
    out_info->disabled = 0;
    if (PCore_DisclosureInfoById(document, element_id, &out_info->x,
            &out_info->y, &out_info->width, &out_info->height, NULL) == 0) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_DISCLOSURE;
        out_info->found = 1;
        return 0;
    }
    core_kind = 0;
    core_disabled = 0;
    if (PCore_FormControlInfoById(document, element_id, &out_info->x,
            &out_info->y, &out_info->width, &out_info->height, &core_kind,
            NULL, &core_disabled) != 0) {
        return 0;
    }
    if (core_kind == 1) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_CHECKBOX;
    } else if (core_kind == 2) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_RADIO;
    } else if (core_kind == 7) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_SUBMIT;
    } else if (core_kind == 8) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_RESET;
    } else if (core_kind == 10) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_FILE;
    } else if (core_kind == 3) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_TEXT;
    } else if (core_kind == 4) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_PASSWORD;
    } else if (core_kind == 5) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_TEXTAREA;
    } else if (core_kind == 6) {
        out_info->kind = PBROWSER_SCRIPT_CLICK_TARGET_SELECT;
    } else {
        return 0;
    }
    out_info->disabled = core_disabled ? 1 : 0;
    out_info->found = 1;
    return 0;
}

static int app_script_programmatic_click_validate(void *pw,
        AppScriptContext *context,
        const PBrowserScriptProgrammaticClickInfo *info,
        const PBrowserScriptProgrammaticClickTargetInfo *target,
        int *out_valid)
{
    HANDLE document;
    PCoreFormValidationInfo validation;

    (void) pw;
    if (info == NULL || target == NULL || out_valid == NULL ||
            info->size < sizeof(*info) || target->size < sizeof(*target)) {
        return -1;
    }
    document = AppScript_Document(context);
    if (document == NULL) {
        return -1;
    }
    *out_valid = 1;
    if (target->kind != PBROWSER_SCRIPT_CLICK_TARGET_SUBMIT) {
        return 0;
    }
    memset(&validation, 0, sizeof(validation));
    if (PCore_FormValidationAt(document,
            target->x + target->width / 2,
            target->y + target->height / 2, &validation) != 1 ||
            !validation.valid) {
        *out_valid = 0;
    }
    return 0;
}

static int app_script_programmatic_click_generic(void *pw,
        AppScriptContext *context,
        const PBrowserScriptProgrammaticClickInfo *info)
{
    HANDLE document;
    int default_allowed;
    int result;

    (void) pw;
    document = AppScript_Document(context);
    if (document == NULL || info == NULL || info->size < sizeof(*info) ||
            info->element_id == NULL || info->element_id[0] == '\0') {
        return -1;
    }
    default_allowed = 1;
    result = PCore_EventDispatchToId(document, info->element_id, "click",
            1, 1, &default_allowed);
    return result < 0 ? -1 : 0;
}

static int app_script_programmatic_anchor_target(void *pw,
        AppScriptContext *context, const char *element_id,
        PBrowserScriptProgrammaticAnchorTargetInfo *out_info)
{
    HANDLE document;

    (void) pw;
    document = AppScript_Document(context);
    if (document == NULL || element_id == NULL || element_id[0] == '\0' ||
            out_info == NULL || out_info->size < sizeof(*out_info) ||
            out_info->href == NULL || out_info->href_capacity <= 0 ||
            out_info->target == NULL || out_info->target_capacity <= 0 ||
            out_info->rel == NULL || out_info->rel_capacity <= 0) {
        return -1;
    }
    out_info->found = 0;
    out_info->x = 0;
    out_info->y = 0;
    out_info->width = 0;
    out_info->height = 0;
    out_info->href[0] = '\0';
    out_info->target[0] = '\0';
    out_info->rel[0] = '\0';
    if (PCore_LinkInfoByIdEx(document, element_id, &out_info->x,
            &out_info->y, &out_info->width, &out_info->height,
            out_info->href, out_info->href_capacity, out_info->target,
            out_info->target_capacity, out_info->rel,
            out_info->rel_capacity) != 0) {
        return 0;
    }
    out_info->found = 1;
    return 0;
}

static int app_file_input_at(HANDLE document, int x, int y,
        unsigned int *out_index, int *out_disabled)
{
    if (document == NULL || out_index == NULL || out_disabled == NULL) {
        return 0;
    }
    *out_index = 0;
    *out_disabled = 0;
    return PCore_FileInputAt(document, x, y, out_index, out_disabled) ?
            1 : 0;
}

static int app_file_picker_system(HWND owner, WCHAR *file_path,
        int file_path_capacity, WCHAR *file_title, int file_title_capacity)
{
#ifdef _WIN32_WCE
    OPENFILENAMEEX picker;
#else
    OPENFILENAMEW picker;
#endif
    WCHAR title[APP_WIDE_TEXT_MAX];
    WCHAR filter[128];
    int filter_length;

    if (file_path == NULL || file_path_capacity <= 0 ||
            file_title == NULL || file_title_capacity <= 0) {
        return -1;
    }
    memset(&picker, 0, sizeof(picker));
    memset(title, 0, sizeof(title));
    memset(filter, 0, sizeof(filter));
    if (AppI18n_LoadString(APP_TEXT_FILE_PICKER_TITLE, title,
            sizeof(title) / sizeof(title[0])) <= 0) {
        app_utf8_to_wide("Choose a file", title,
                sizeof(title) / sizeof(title[0]));
    }
    filter_length = AppI18n_LoadString(APP_TEXT_FILE_FILTER_ALL, filter, 112);
    if (filter_length > 0 && filter_length + 6 < (int) (sizeof(filter) /
            sizeof(filter[0]))) {
        filter[filter_length] = L'\0';
        wcscpy(filter + filter_length + 1, L"*.*");
        filter[filter_length + 5] = L'\0';
        picker.lpstrFilter = filter;
    } else {
        picker.lpstrFilter = L"All files (*.*)\0*.*\0\0";
    }
    picker.lStructSize = sizeof(picker);
    picker.hwndOwner = owner;
    picker.lpstrFile = file_path;
    picker.nMaxFile = (DWORD) file_path_capacity;
    picker.lpstrFileTitle = file_title;
    picker.nMaxFileTitle = (DWORD) file_title_capacity;
    picker.lpstrTitle = title;
    picker.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
#ifdef _WIN32_WCE
    if (!AppShell_IsSmartphone() && !AppShell_IsForceCe5()) {
        int ex_rc;
        picker.ExFlags = OFN_EXFLAG_NOFILECREATE;
        ex_rc = AppShell_GetOpenFileNameEx(&picker);
        if (ex_rc >= 0) {
            return ex_rc;
        }
    }
    if (AppFilePicker_HasNativeCommDlg()) {
        OPENFILENAMEW std_picker;
        memset(&std_picker, 0, sizeof(std_picker));
        std_picker.lStructSize = sizeof(std_picker);
        std_picker.hwndOwner = owner;
        std_picker.lpstrFilter = picker.lpstrFilter;
        std_picker.lpstrFile = file_path;
        std_picker.nMaxFile = (DWORD) file_path_capacity;
        std_picker.lpstrFileTitle = file_title;
        std_picker.nMaxFileTitle = (DWORD) file_title_capacity;
        std_picker.lpstrTitle = title;
        std_picker.Flags = picker.Flags;
        return GetOpenFileNameW(&std_picker) ? 1 : 0;
    }
    return AppFilePicker_OpenFile(owner,
            g_instance != NULL ? g_instance : GetModuleHandle(NULL),
            title, AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN,
            file_path, file_path_capacity, file_title, file_title_capacity);
#else
    return GetOpenFileNameW(&picker) ? 1 : 0;
#endif
}

static void app_file_picker_clear(void)
{
    g_file_picker_pending = 0;
    g_file_picker_document = NULL;
    g_file_picker_script = NULL;
    g_file_picker_index = 0;
    g_file_picker_x = 0;
    g_file_picker_y = 0;
    g_file_picker_pending_id[0] = '\0';
}

static void app_file_picker_cancel_pending(void)
{
    int accepted;

    if (g_file_picker_pending && g_file_picker_script != NULL) {
        accepted = 0;
        (void) AppScript_DispatchNativeFilePicker(g_file_picker_script,
                (unsigned long) g_file_picker_index + 1UL,
                g_file_picker_x, g_file_picker_y,
                PBROWSER_SCRIPT_NATIVE_FILE_PICKER_CANCEL, &accepted);
    }
    app_file_picker_clear();
}

static int app_file_input_open(HWND hwnd, HANDLE document,
        AppScriptContext *script, unsigned int file_index, int x, int y,
        int picker_requested)
{
    PCoreFileInputInfo core_info;
    WCHAR file_path[MAX_PATH];
    WCHAR file_title[MAX_PATH];
    char *path;
    char *value;
    int disabled;
    int selection_started;
    int picker_opened;
    int accepted;
    int picker_result;
    int result;

    if (document == NULL || hwnd == NULL ||
            PCore_FileInputInfo(document, file_index, &core_info, NULL, 0,
            NULL, 0) != 0) {
        return 1;
    }
    disabled = core_info.disabled ? 1 : 0;
    if (disabled) {
        return 1;
    }
    selection_started = 0;
    picker_opened = picker_requested ? 1 : 0;
    if (script != NULL && script == g_script && document == g_document) {
        if (AppScript_DispatchNativeFileSelection(script,
                (unsigned long) file_index + 1UL, x, y,
                PBROWSER_SCRIPT_NATIVE_FILE_SELECTION_BEGIN) != 0) {
            app_set_status(APP_TEXT_STATUS_FILE_FAILED);
            return 1;
        }
        selection_started = 1;
        if (!picker_requested) {
            accepted = 0;
            if (AppScript_DispatchNativeFilePicker(script,
                    (unsigned long) file_index + 1UL, x, y,
                    PBROWSER_SCRIPT_NATIVE_FILE_PICKER_REQUEST,
                    &accepted) != 0 || !accepted) {
                (void) AppScript_DispatchNativeFileSelection(script,
                        (unsigned long) file_index + 1UL, x, y,
                        PBROWSER_SCRIPT_NATIVE_FILE_SELECTION_CANCEL);
                return 1;
            }
            picker_opened = 1;
        }
        if (picker_opened) {
            accepted = 0;
            if (AppScript_DispatchNativeFilePicker(script,
                    (unsigned long) file_index + 1UL, x, y,
                    PBROWSER_SCRIPT_NATIVE_FILE_PICKER_OPEN,
                    &accepted) != 0 || !accepted) {
                (void) AppScript_DispatchNativeFilePicker(script,
                        (unsigned long) file_index + 1UL, x, y,
                        PBROWSER_SCRIPT_NATIVE_FILE_PICKER_CANCEL,
                        &accepted);
                (void) AppScript_DispatchNativeFileSelection(script,
                        (unsigned long) file_index + 1UL, x, y,
                        PBROWSER_SCRIPT_NATIVE_FILE_SELECTION_CANCEL);
                return 1;
            }
        }
    }
    memset(file_path, 0, sizeof(file_path));
    memset(file_title, 0, sizeof(file_title));
    g_file_picker_active = 1;
    picker_result = app_file_picker_system(hwnd, file_path, MAX_PATH,
            file_title, MAX_PATH);
    g_file_picker_active = 0;
    if (picker_result < 0) {
        app_set_status(APP_TEXT_STATUS_FILE_FAILED);
        result = 1;
    } else if (picker_result == 0) {
        result = 0;
    } else {
        if (file_title[0] == L'\0') {
            memcpy(file_title, file_path, sizeof(file_title));
            file_title[MAX_PATH - 1] = L'\0';
        }
        path = (char *) malloc(APP_FORMS_URL_MAX);
        value = (char *) malloc(APP_FORMS_URL_MAX);
        if (path == NULL || value == NULL ||
                app_wide_text_to_utf8(file_path, path, APP_FORMS_URL_MAX) !=
                0 || app_wide_text_to_utf8(file_title, value,
                APP_FORMS_URL_MAX) != 0 ||
                PCore_FileInputSetPath(document, file_index, value, path) !=
                0) {
            app_set_status(APP_TEXT_STATUS_FILE_FAILED);
            result = 1;
        } else {
            result = 0;
        }
        free(path);
        free(value);
    }
    if (result != 0 || picker_result == 0) {
        if (selection_started) {
            (void) AppScript_DispatchNativeFileSelection(script,
                    (unsigned long) file_index + 1UL, x, y,
                    PBROWSER_SCRIPT_NATIVE_FILE_SELECTION_CANCEL);
        }
    } else if (selection_started) {
        if (AppScript_DispatchNativeFileSelection(script,
                (unsigned long) file_index + 1UL, x, y,
                PBROWSER_SCRIPT_NATIVE_FILE_SELECTION_COMMIT) != 0) {
            app_set_status(APP_TEXT_STATUS_FILE_FAILED);
        }
    } else {
        (void) PCore_EventDispatchAt(document, x, y, "input", 1, 0, NULL);
        (void) PCore_EventDispatchAt(document, x, y, "change", 1, 0, NULL);
    }
    if (picker_opened && script != NULL && script == g_script) {
        accepted = 0;
        (void) AppScript_DispatchNativeFilePicker(script,
                (unsigned long) file_index + 1UL, x, y,
                PBROWSER_SCRIPT_NATIVE_FILE_PICKER_CLOSE, &accepted);
    }
    if (result == 0 && g_document == document) {
        if (g_script != NULL) {
            app_script_schedule_refresh(&g_app, g_script, 0);
        } else {
            (void) app_relayout();
            if (g_page_window != NULL) {
                InvalidateRect(g_page_window, NULL, TRUE);
            }
        }
    }
    return 1;
}

static int app_file_picker_queue_by_id(HWND hwnd, HANDLE document,
        AppScriptContext *script, const char *element_id)
{
    int x;
    int y;
    int width;
    int height;
    int kind;
    int disabled;
    unsigned int file_index;
    int accepted;

    if (hwnd == NULL || document == NULL || script == NULL ||
            script != g_script || document != g_document || element_id == NULL ||
            element_id[0] == '\0' || g_file_picker_pending ||
            g_file_picker_active) {
        return 0;
    }
    if (PCore_FormControlInfoById(document, element_id, &x, &y, &width,
            &height, &kind, NULL, &disabled) != 0 || kind != 10 || disabled ||
            width <= 0 || height <= 0 || !app_file_input_at(document,
            x + width / 2, y + height / 2, &file_index, &disabled) ||
            disabled) {
        return 0;
    }
    accepted = 0;
    if (AppScript_DispatchNativeFilePicker(script,
            (unsigned long) file_index + 1UL, x + width / 2,
            y + height / 2, PBROWSER_SCRIPT_NATIVE_FILE_PICKER_REQUEST,
            &accepted) != 0 || !accepted) {
        return 0;
    }
    g_file_picker_pending = 1;
    g_file_picker_document = document;
    g_file_picker_script = script;
    g_file_picker_index = file_index;
    g_file_picker_x = x + width / 2;
    g_file_picker_y = y + height / 2;
    app_copy_text(g_file_picker_pending_id,
            sizeof(g_file_picker_pending_id), element_id);
    if (!PostMessage(hwnd, APP_WM_FILE_PICKER, g_app.tab_id, 0)) {
        app_file_picker_cancel_pending();
        return -1;
    }
    return 0;
}

static int app_file_picker_process(HWND hwnd)
{
    HANDLE document;
    AppScriptContext *script;
    unsigned int file_index;
    int x;
    int y;
    int width;
    int height;
    int kind;
    int disabled;
    if (!g_file_picker_pending) {
        return 0;
    }
    document = g_file_picker_document;
    script = g_file_picker_script;
    file_index = g_file_picker_index;
    x = g_file_picker_x;
    y = g_file_picker_y;
    if (document != g_document || script != g_script || hwnd != g_window) {
        app_file_picker_cancel_pending();
        return 0;
    }
    if (g_file_picker_pending_id[0] != '\0') {
        if (PCore_FormControlInfoById(document, g_file_picker_pending_id,
                &x, &y, &width, &height, &kind, NULL, &disabled) != 0 ||
                kind != 10 || disabled || width <= 0 || height <= 0 ||
                !app_file_input_at(document, x + width / 2, y + height / 2,
                &file_index, &disabled) || disabled) {
            app_file_picker_cancel_pending();
            return 0;
        }
        x += width / 2;
        y += height / 2;
    }
    app_file_picker_clear();
    return app_file_input_open(hwnd, document, script, file_index, x, y, 1);
}

static int app_script_programmatic_click_default(void *pw,
        AppScriptContext *context,
        const PBrowserScriptProgrammaticClickDefaultInfo *info)
{
    AppHostContext *host;
    HANDLE document;
    AppFormsAdapter adapter;
    AppFormRequest request;
    int center_x;
    int center_y;
    int native_kind;
    int dirty_x;
    int dirty_y;
    int dirty_width;
    int dirty_height;
    int result;

    host = (AppHostContext *) pw;
    document = AppScript_Document(context);
    if (host == NULL || context == NULL || info == NULL ||
            info->size < sizeof(*info) || document == NULL) {
        return -1;
    }
    /* A candidate session may evaluate script before it becomes the visible
     * page. It may mutate its own Core document, but must not open WM UI or
     * schedule navigation from the candidate worker path. */
    if (host != &g_app || host->script != context ||
            host->document != document) {
        if (info->action == PBROWSER_SCRIPT_CLICK_DEFAULT_TOGGLE) {
            dirty_x = 0;
            dirty_y = 0;
            dirty_width = 0;
            dirty_height = 0;
            (void) PCore_FormActivateAt(document,
                    info->x + info->width / 2, info->y + info->height / 2,
                    &dirty_x, &dirty_y, &dirty_width, &dirty_height);
        } else if (info->action == PBROWSER_SCRIPT_CLICK_DEFAULT_DISCLOSURE) {
            (void) PCore_DisclosureToggleById(document, info->element_id,
                    NULL);
        }
        return 0;
    }
    center_x = info->x + info->width / 2;
    center_y = info->y + info->height / 2;
    if (info->action == PBROWSER_SCRIPT_CLICK_DEFAULT_TOGGLE) {
        dirty_x = 0;
        dirty_y = 0;
        dirty_width = 0;
        dirty_height = 0;
        result = PCore_FormActivateAt(document, center_x, center_y,
                &dirty_x, &dirty_y, &dirty_width, &dirty_height);
        if (result < 0) {
            return -1;
        }
        app_script_schedule_refresh(host, context, 0);
        return 0;
    }
    if (info->action == PBROWSER_SCRIPT_CLICK_DEFAULT_DISCLOSURE) {
        if (PCore_DisclosureToggleById(document, info->element_id,
                NULL) < 0) {
            return -1;
        }
        app_script_schedule_refresh(host, context, 0);
        return 0;
    }
    if (info->action == PBROWSER_SCRIPT_CLICK_DEFAULT_FILE) {
        return app_file_picker_queue_by_id(host->window, document, context,
                info->element_id);
    }
    if (info->action == PBROWSER_SCRIPT_CLICK_DEFAULT_FOCUS) {
        native_kind = 0;
        if (info->kind == PBROWSER_SCRIPT_CLICK_TARGET_TEXT) {
            native_kind = 3;
        } else if (info->kind == PBROWSER_SCRIPT_CLICK_TARGET_PASSWORD) {
            native_kind = 4;
        } else if (info->kind == PBROWSER_SCRIPT_CLICK_TARGET_TEXTAREA) {
            native_kind = 5;
        } else if (info->kind == PBROWSER_SCRIPT_CLICK_TARGET_SELECT) {
            native_kind = 6;
        }
        if (native_kind == 0 || g_controls == NULL ||
                !AppControls_FocusFormControlAt(g_controls, native_kind,
                center_x, center_y)) {
            return 0;
        }
        return 0;
    }
    if (info->action == PBROWSER_SCRIPT_CLICK_DEFAULT_RESET) {
        result = PCore_FormResetAt(document, center_x, center_y);
        if (result == 1) {
            app_script_schedule_refresh(host, context, 1);
        }
        return result < 0 ? -1 : 0;
    }
    if (info->action != PBROWSER_SCRIPT_CLICK_DEFAULT_SUBMIT) {
        return -1;
    }
    app_forms_adapter_init(&adapter);
    AppForms_InitRequest(&request);
    result = AppForms_BuildAt(document, AppScript_DocumentUrl(context),
            center_x, center_y, &adapter, &request);
    if (result != APP_FORMS_RESULT_OK || !request.valid) {
        AppForms_ClearRequest(&request);
        if (result == APP_FORMS_RESULT_INVALID) {
            app_set_status(APP_TEXT_STATUS_FORM_INVALID);
        } else if (result == APP_FORMS_RESULT_UNSUPPORTED) {
            app_set_status(APP_TEXT_STATUS_FORM_UNSUPPORTED);
        } else {
            app_set_status(APP_TEXT_STATUS_FORM_FAILED);
        }
        return 0;
    }
    if (AppScript_QueueFormNavigation(context, &request) != 0) {
        AppForms_ClearRequest(&request);
        app_set_status(APP_TEXT_STATUS_FORM_FAILED);
        return 0;
    }
    if (app_script_form_navigation(host, context) != 0) {
        AppScript_ClearPendingNavigation(context);
        app_set_status(APP_TEXT_STATUS_FORM_FAILED);
    }
    return 0;
}

static int app_script_navigate(void *pw, AppScriptContext *context,
        const PBrowserScriptNavigationInfo *info, int *out_value)
{
    AppHostContext *host;
    int history_result;

    host = (AppHostContext *) pw;
    if (host == NULL || context == NULL || info == NULL ||
            out_value == NULL || info->size < sizeof(*info)) {
        return -1;
    }
    *out_value = 0;
    if (info->kind == PBROWSER_SCRIPT_NAVIGATION_PUSH_STATE ||
            info->kind == PBROWSER_SCRIPT_NAVIGATION_REPLACE_STATE) {
        if (host->script != context || host->history == NULL ||
                !app_history_bound() ||
                info->url == NULL || info->state_json == NULL ||
                info->url[0] == '\0' || info->state_json[0] == '\0' ||
                PBrowser_HistorySameOriginUrl(host->current_url,
                info->url) != 1) {
            return 0;
        }
        if (info->kind == PBROWSER_SCRIPT_NAVIGATION_PUSH_STATE) {
            app_history_save_scroll();
            history_result = PBrowser_HistoryPushState(host->history,
                    info->url, info->state_json);
        } else {
            history_result = PBrowser_HistoryReplaceState(host->history,
                    info->url, info->state_json);
        }
        if (history_result != PBROWSER_OK) {
            return 0;
        }
        app_copy_text(host->current_url, sizeof(host->current_url),
                info->url);
        (void) AppScript_SetDocumentUrl(context, host->current_url);
        app_history_save_scroll();
        app_same_document_update_ui();
        app_update_history_buttons();
        if (info->kind == PBROWSER_SCRIPT_NAVIGATION_PUSH_STATE) {
            *out_value = PBrowser_HistoryCount(host->history);
        }
        return 1;
    }
    if (info->kind != PBROWSER_SCRIPT_NAVIGATION_BACK &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_FORWARD &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_GO &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_ASSIGN &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_RELOAD &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_REPLACE &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_FRAGMENT &&
            info->kind != PBROWSER_SCRIPT_NAVIGATION_FRAGMENT_REPLACE) {
        return 0;
    }
    if (info->target_kind == PBROWSER_SCRIPT_NAVIGATION_TARGET_BLANK ||
            info->target_kind == PBROWSER_SCRIPT_NAVIGATION_TARGET_NAMED) {
        return 0;
    }
    if (AppScript_QueueNavigation(context, info) != 0) {
        return 0;
    }
    if (host->script == context && host->window != NULL) {
        PostMessage(host->window, APP_WM_SCRIPT_NAVIGATE, host->tab_id,
                (LPARAM) context);
    }
    return 1;
}

static int app_focus_set(HWND hwnd, int index)
{
    PCoreFocusTargetInfo info;

    if (g_document == NULL || index < 0 || index >= g_focus_count) {
        return 0;
    }
    if (PCore_FocusTargetInfoById(g_document, g_focus_ids[index],
            &info) != 0) {
        return 0;
    }
    AppControls_ClearButtonFocus(g_controls);
    if (PCore_InteractionFocusById(g_document, g_focus_ids[index]) < 0) {
        return 0;
    }
    g_focus_index = index;
    app_copy_text(g_focus_id, sizeof(g_focus_id), g_focus_ids[index]);
    if (info.width > 0 && info.height > 0) {
        int x;
        int y;

        /* PCore_FocusTargetInfoById returns layout device pixels; do not
         * apply DPI scaling a second time. */
        x = g_scroll_x;
        y = g_scroll_y;
        if (info.y < y) y = info.y;
        else if (info.y + info.height > y + g_page_height)
            y = info.y + info.height - g_page_height;
        if (info.x < x) x = info.x;
        else if (info.x + info.width > x + g_page_width)
            x = info.x + info.width - g_page_width;
        (void) app_scroll_to_position(hwnd, x, y);
    }
    SetFocus(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
    return 1;
}

static int app_nav_focus_is_native(int kind)
{
    /* PCore_FormControlInfo kinds 1..6 (text, password, textarea, checkbox,
     * radio, select) and contenteditable (14) are projected to native HWNDs. */
    return (kind >= 1 && kind <= 6) ||
            kind == PCORE_FOCUS_TARGET_CONTENTEDITABLE;
}

static int app_nav_focus_set(HWND hwnd, int index)
{
    PCoreFocusTargetInfo info;
    int cx;
    int cy;

    if (hwnd == NULL || g_document == NULL || index < 0) return 0;
    if (PCore_FocusTargetInfoEx(g_document, (unsigned int) index,
            APP_CORE_FOCUS_FLAGS, &info) != 0) {
        return 0;
    }
    if (info.width <= 0 || info.height <= 0) return 0;
    AppControls_ClearButtonFocus(g_controls);
    if (PCore_InteractionFocusTargetEx(g_document, (unsigned int) index,
            APP_CORE_FOCUS_FLAGS) < 0) {
        return 0;
    }
    g_nav_focus_index = index;
    g_focus_index = -1;
    g_focus_id[0] = '\0';
    {
        int x;
        int y;
        int margin;

        /* PCore_FocusTargetInfoEx returns layout device pixels; do not apply
         * DPI scaling a second time to info coordinates. */
        margin = app_scale_dpi(6);
        x = g_scroll_x;
        y = g_scroll_y;
        if (info.y - margin < y) y = info.y - margin;
        else if (info.y + info.height + margin > y + g_page_height)
            y = info.y + info.height + margin - g_page_height;
        if (info.x - margin < x) x = info.x - margin;
        else if (info.x + info.width + margin > x + g_page_width)
            x = info.x + info.width + margin - g_page_width;
        (void) app_scroll_to_position(hwnd, x, y);
    }
    cx = info.x + info.width / 2;
    cy = info.y + info.height / 2;
    if (app_nav_focus_is_native(info.kind) &&
            AppControls_FocusFormControlAt(g_controls, info.kind, cx, cy)) {
        InvalidateRect(hwnd, NULL, FALSE);
        return 1;
    }
    SetFocus(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
    return 1;
}

static int app_nav_focus_move(HWND hwnd, int direction, int wrap)
{
    unsigned int count;
    int total;
    int i;
    int next;
    int has_current;

    if (hwnd == NULL || g_document == NULL) return 0;
    count = 0;
    if (PCore_FocusTargetCountEx(g_document, APP_CORE_FOCUS_FLAGS,
            &count) != 0 || count == 0) {
        return 0;
    }
    total = (int) count;
    has_current = g_nav_focus_index >= 0 && g_nav_focus_index < total;
    next = has_current ? g_nav_focus_index : (direction > 0 ? 0 : total - 1);
    for (i = 0; i < total; ++i) {
        if (has_current || i > 0) {
            next += direction;
        }
        if (next < 0) {
            if (!wrap) return 0;
            next = total - 1;
        } else if (next >= total) {
            if (!wrap) return 0;
            next = 0;
        }
        if (app_nav_focus_set(hwnd, next)) return 1;
    }
    return 0;
}

static int app_nav_focus_find_at(int doc_x, int doc_y)
{
    unsigned int count;
    unsigned int i;
    PCoreFocusTargetInfo info;
    int best_native;
    int best_dist;
    int slop;

    if (g_document == NULL) return -1;
    count = 0;
    if (PCore_FocusTargetCountEx(g_document, APP_CORE_FOCUS_FLAGS,
            &count) != 0 || count == 0) {
        return -1;
    }
    best_native = -1;
    slop = app_scale_dpi(12);
    if (slop < 12) slop = 12;
    best_dist = slop + 1;
    for (i = 0; i < count; ++i) {
        if (PCore_FocusTargetInfoEx(g_document, i, APP_CORE_FOCUS_FLAGS,
                &info) != 0 || info.width <= 0 || info.height <= 0) {
            continue;
        }
        if (doc_x >= info.x && doc_x < info.x + info.width &&
                doc_y >= info.y && doc_y < info.y + info.height) {
            return (int) i;
        }
        if (app_nav_focus_is_native(info.kind)) {
            int dx;
            int dy;
            int dist;

            dx = doc_x < info.x ? info.x - doc_x :
                    (doc_x > info.x + info.width ? doc_x - (info.x + info.width) : 0);
            dy = doc_y < info.y ? info.y - doc_y :
                    (doc_y > info.y + info.height ? doc_y - (info.y + info.height) : 0);
            dist = dx > dy ? dx : dy;
            if (dist < best_dist) {
                best_dist = dist;
                best_native = (int) i;
            }
        }
    }
    return best_native;
}

static int app_nav_focus_activate(HWND hwnd, WPARAM key)
{
    PCoreFocusTargetInfo info;
    int cx;
    int cy;

    if (hwnd == NULL || g_document == NULL || g_nav_focus_index < 0) return 0;
    if (PCore_FocusTargetInfoEx(g_document, (unsigned int) g_nav_focus_index,
            APP_CORE_FOCUS_FLAGS, &info) != 0 ||
            info.width <= 0 || info.height <= 0) {
        return 0;
    }
    if (app_nav_focus_is_native(info.kind)) return 0;
    if (key == VK_SPACE && info.kind == PCORE_FOCUS_TARGET_LINK) return 0;
    cx = info.x + info.width / 2;
    cy = info.y + info.height / 2;
    app_page_click(hwnd, cx - g_scroll_x, cy - g_scroll_y);
    return 1;
}

static int app_nav_focus_move_cb(void *pw, int direction)
{
    int is_tab;

    (void) pw;
    if (g_page_window == NULL || g_document == NULL) return 0;
    is_tab = (GetKeyState(VK_TAB) & 0x8000) != 0;
    if (is_tab) {
        if (!app_nav_focus_move(g_page_window, direction, 0)) {
            AppAddressBar_BeginEdit(g_address_bar);
        }
        return 1;
    }
    return app_nav_focus_move(g_page_window, direction, 1);
}

static void app_nav_focus_sync_point(void *pw, int doc_x, int doc_y)
{
    int index;

    (void) pw;
    if (g_document == NULL) return;
    index = app_nav_focus_find_at(doc_x, doc_y);
    if (index >= 0) {
        g_nav_focus_index = index;
        g_focus_index = -1;
        g_focus_id[0] = '\0';
        (void) PCore_InteractionFocusTargetEx(g_document, (unsigned int) index,
                APP_CORE_FOCUS_FLAGS);
    }
}

static int app_focus_at(int x, int y)
{
    char href[APP_URL_MAX];
    int i;
    int left;
    int top;
    int width;
    int height;

    if (g_document == NULL) {
        return -1;
    }
    for (i = 0; i < g_focus_count; i++) {
        if (PCore_LinkInfoById(g_document, g_focus_ids[i], &left, &top,
                &width, &height, href, sizeof(href)) == 0 &&
                x >= left && x < left + width &&
                y >= top && y < top + height) {
            return i;
        }
    }
    return -1;
}

static int app_activate_focus(HWND hwnd)
{
    char href[APP_URL_MAX];
    int left;
    int top;
    int width;
    int height;
    HWND target;

    if (g_document == NULL || g_focus_index < 0 ||
            g_focus_index >= g_focus_count) {
        return 0;
    }
    if (PCore_LinkInfoById(g_document, g_focus_ids[g_focus_index],
            &left, &top, &width, &height, href, sizeof(href)) != 0) {
        return 0;
    }
    target = (g_window != NULL) ? g_window : GetParent(hwnd);
    /* These are trusted document controls, not address-bar submissions.
     * Keep keyboard activation under the same source checks as a tap. */
    if ((g_page_kind == APP_I18N_PAGE_HISTORY &&
            !strncmp(href, "#app-visits-", 12)) ||
            (g_page_kind == APP_I18N_PAGE_DOWNLOADS &&
            !strncmp(href, "#app-download-", 14)) ||
            (g_page_kind == APP_I18N_PAGE_APPS &&
            (!strncmp(href, "#app-open-", 10) ||
            !strncmp(href, "#app-uninstall-", 15) ||
            !strcmp(href, "#app-reclaim")))) {
        return app_load_page_from(target, href, APP_HISTORY_NEW, -1,
                APP_NAV_SOURCE_DOCUMENT);
    }
    return (int) SendMessage(target, APP_WM_ADDRESS_GO, g_app.tab_id,
            (LPARAM) href);
}

static int app_ascii_prefix_equal(const char *value, const char *prefix)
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

static int app_page_kind(const char *url)
{
    AppInternalRoute route;

    return AppInternalPages_Resolve(url, APP_NAV_SOURCE_DOCUMENT,
            &route) == 0 ? route.page_kind : 0;
}

static int app_canonicalize_url(const char *base_url, const char *reference,
        char *output, int output_capacity)
{
    AppUrlSchemeKind reference_scheme;
    AppInternalRoute route;
    int length;

    if (reference == NULL || output == NULL || output_capacity <= 1) {
        return 1;
    }
    reference_scheme = AppUrlRouter_ClassifyScheme(reference);
    if (reference_scheme == APP_URL_SCHEME_APP ||
            (reference_scheme == APP_URL_SCHEME_RELATIVE &&
            AppUrlRouter_ClassifyScheme(base_url) == APP_URL_SCHEME_APP)) {
        if (g_app.tab_id != g_runtime_tab_id) return 1;
        return AppRuntimeApp_Resolve(g_runtime_app,
                reference_scheme == APP_URL_SCHEME_APP ? NULL : base_url, reference,
                output, output_capacity);
    }
    if (reference_scheme == APP_URL_SCHEME_POSITRON) {
        if (AppInternalPages_Resolve(reference, APP_NAV_SOURCE_DOCUMENT,
                &route) != 0) return 1;
        length = (int) strlen(route.url);
        if (length >= output_capacity) return 1;
        memcpy(output, route.url, (size_t) length + 1);
        return 0;
    }
    if (reference_scheme == APP_URL_SCHEME_OTHER) {
        return 1;
    }
    return AppUrlRouter_ResolveNetworkReference(base_url, reference, output,
            output_capacity);
}

static int app_resolve_app_url(const char *base_url, const char *reference,
        char *output, int output_capacity)
{
    char local[APP_URL_MAX];
    const char *fragment;
    size_t base_length;

    if (reference == NULL || output == NULL || output_capacity <= 1)
        return 1;
    if (reference[0] == '#' &&
            AppUrlRouter_ClassifyScheme(base_url) == APP_URL_SCHEME_POSITRON) {
        fragment = strchr(base_url, '#');
        base_length = fragment != NULL ? (size_t) (fragment - base_url) :
                strlen(base_url);
        if (base_length + strlen(reference) >= sizeof(local)) return 1;
        memcpy(local, base_url, base_length);
        strcpy(local + base_length, reference);
        return app_canonicalize_url(base_url, local, output, output_capacity);
    }
    return app_canonicalize_url(base_url, reference, output, output_capacity);
}

static int app_forms_resolve_url(void *pw, const char *base_url,
        const char *reference, char *output, int output_capacity)
{
    (void) pw;
    return app_resolve_app_url(base_url, reference, output, output_capacity);
}

static void app_forms_adapter_init(AppFormsAdapter *adapter)
{
    if (adapter == NULL) {
        return;
    }
    memset(adapter, 0, sizeof(*adapter));
    adapter->size = sizeof(*adapter);
    adapter->resolve_url = app_forms_resolve_url;
    adapter->read_file = app_forms_read_file;
    adapter->free_file = app_forms_free_file;
}

static int app_style_and_layout(HANDLE document, HANDLE stylesheet)
{
    if (document == NULL || stylesheet == NULL || g_page_width <= 0 ||
            g_page_height <= 0) {
        return 1;
    }
    PCore_SetDeviceViewport(g_page_width, g_page_height, g_dpi);
    if (PCore_StyleDocument(document, stylesheet) != 0) {
        return 1;
    }
    if (PCore_LayoutDocument(document, g_page_width, g_page_height) != 0) {
        return 1;
    }
    return 0;
}

static int app_build_page(const char *url, HANDLE *out_document,
        HANDLE *out_stylesheet, int *out_page_kind)
{
    HANDLE document;
    HANDLE stylesheet;
    char *html;
    unsigned int html_length;
    int page_kind;
    AppInternalPageData data;

    if (out_document == NULL || out_stylesheet == NULL ||
            out_page_kind == NULL) {
        return 1;
    }
    *out_document = NULL;
    *out_stylesheet = NULL;
    *out_page_kind = 0;
    page_kind = app_page_kind(url);
    if (page_kind == 0) {
        return 1;
    }
    html = NULL;
    html_length = 0;
    memset(&data, 0, sizeof(data));
    data.history = g_history;
    data.dpi = g_dpi;
    data.viewport_width = g_page_width;
    data.viewport_height = g_page_height;
    if (page_kind == APP_I18N_PAGE_APPS) {
        if (!g_apps_redrawing) {
            g_tab->installed_loaded=0;
            g_tab->installed_request=0;
            if (g_settings_store && SetTimer(g_window,APP_SETTINGS_TIMER_ID,50,NULL))
                (void)AppSettingsStore_ListInstalled(g_settings_store,g_app.tab_id,
                        &g_tab->installed_request);
        }
        data.installed=g_tab->installed_loaded ? &g_tab->installed : NULL;
        data.installed_loading=g_tab->installed_request!=0;
    }
    if (page_kind == APP_I18N_PAGE_HISTORY && g_visits_enabled) {
        if (!g_visits_redrawing) app_visits_request(0, 0);
        data.visits = g_tab->visits;
        data.visits_status = g_tab->visits_status;
        data.visits_query = g_tab->visits_query;
        data.visits_input = g_tab->visits_input;
        data.visits_search_error = g_tab->visits_search_error;
    }
    if (page_kind == APP_I18N_PAGE_DOWNLOADS) {
        if (g_tab->download_prepare == NULL)
            g_tab->download_prepare = AppDownloadPrepare_Create();
        if (!g_downloads_redrawing) app_downloads_request(0, 0);
        data.downloads = g_tab->downloads;
        data.downloads_status = g_tab->downloads_status;
        data.download_url = g_tab->download_url;
        data.download_message = g_download_message;
        data.download_prepare = g_tab->download_prepare;
    }
    if (AppInternalPages_Build(page_kind, &data, &html, &html_length) != 0) {
        return 1;
    }
    document = PCore_ParseHTML(html, html_length);
    AppI18n_FreePage(html);
    if (document == NULL) {
        return 1;
    }
    stylesheet = PCore_ParseCSS(g_app_css, 0,
            "https://positron.invalid/app.css");
    if (stylesheet == NULL || app_style_and_layout(document, stylesheet) != 0) {
        PCore_FreeStylesheet(stylesheet);
        PCore_FreeDocument(document);
        return 1;
    }
    *out_document = document;
    *out_stylesheet = stylesheet;
    *out_page_kind = page_kind;
    return 0;
}

static int app_document_resolve(void *pw, const char *base,
        const char *reference, char *url, int capacity)
{
    (void) pw;
    if (AppUrlRouter_ClassifyScheme(base) == APP_URL_SCHEME_APP) {
        if (g_app.tab_id != g_runtime_tab_id) return 1;
        return AppRuntimeApp_Resolve(g_runtime_app, base, reference, url, capacity);
    }
    return AppResources_Resolve(NULL, base, reference, url, capacity);
}

static int app_relayout(void)
{
    int pass;
    int old_page_width;
    int old_page_height;
#ifdef _DEBUG
    DWORD pass_started;
    DWORD style_finished;
    DWORD layout_finished;
    char timing_message[256];
#endif

    if (g_document == NULL) {
        return 0;
    }
    app_page_pointer_cancel_layout(g_page_window);
#ifdef _DEBUG
    g_page_layout_count++;
#endif
    for (pass = 0; pass < 3; pass++) {
#ifdef _DEBUG
        pass_started = GetTickCount();
#endif
        old_page_width = g_page_width;
        old_page_height = g_page_height;
        PCore_SetDeviceViewport(g_page_width, g_page_height,
                app_effective_page_dpi(g_page_kind == 0 && g_runtime_app == NULL));
        if (g_page_kind == 0) {
            if (g_current_url[0] == '\0' ||
                    PCore_StyleDocumentEx2(g_document, NULL, g_current_url,
                    app_document_resolve, NULL, NULL, NULL) != 0) {
                return 1;
            }
#ifdef _DEBUG
            style_finished = GetTickCount();
#endif
            if (PCore_LayoutDocument(g_document, g_page_width,
                    g_page_height) != 0) {
                return 1;
            }
        } else if (g_stylesheet == NULL ||
                app_style_and_layout(g_document, g_stylesheet) != 0) {
            return 1;
        }
#ifdef _DEBUG
        layout_finished = GetTickCount();
        if (g_page_kind != 0) {
            style_finished = layout_finished;
        }
#endif
        g_document_width = PCore_DocumentWidth(g_document);
        g_document_height = PCore_DocumentHeight(g_document);
        if (g_document_width < g_page_width) {
            g_document_width = g_page_width;
        }
        if (g_document_height < g_page_height) {
            g_document_height = g_page_height;
        }
        app_clamp_scroll();
        (void) app_update_scrollbars(g_page_window);
#ifdef _DEBUG
        _snprintf(timing_message, sizeof(timing_message) - 1,
                "positron relayout pass=%d network=%d style_ms=%lu "
                "layout_ms=%lu viewport_ms=%lu size=%dx%d extent=%dx%d\r\n",
                pass, g_page_kind == 0,
                (unsigned long) (style_finished - pass_started),
                (unsigned long) (layout_finished - style_finished),
                (unsigned long) (GetTickCount() - layout_finished),
                g_page_width, g_page_height, g_document_width,
                g_document_height);
        timing_message[sizeof(timing_message) - 1] = '\0';
        AppDebug_Log(timing_message);
#endif
        if (old_page_width == g_page_width &&
                old_page_height == g_page_height) {
            break;
        }
    }
    if (g_controls != NULL) {
        AppControls_Reposition(g_controls, g_document, g_scroll_x,
                g_scroll_y);
    }
    return 0;
}

static int app_handle_disclosure(HWND hwnd, int x, int y)
{
    int default_allowed;
    int result;

    if (g_document == NULL || PCore_DisclosureInfoAt(g_document, x, y,
            NULL, NULL, NULL, NULL, NULL) != 1) {
        return 0;
    }
    default_allowed = 1;
    if (g_script != NULL) {
        if (AppScript_DispatchClickEvent(g_script, x, y,
                &default_allowed) != 0) {
            return 1;
        }
    } else {
        result = PCore_EventDispatchAt(g_document, x, y, "click", 1, 1,
                &default_allowed);
        if (result < 0) {
            return 1;
        }
    }
    if (!default_allowed) {
        return 1;
    }
    result = PCore_DisclosureToggleAt(g_document, x, y, NULL);
    if (result > 0) {
        if (app_relayout() != 0) {
            app_set_status(APP_TEXT_STATUS_LAYOUT);
        } else {
            InvalidateRect(hwnd, NULL, TRUE);
        }
    }
    return 1;
}

static int app_handle_label(HWND hwnd, int x, int y)
{
    int target_x;
    int target_y;
    int target_kind;
    int default_allowed;
    unsigned int file_index;
    int file_disabled;

    if (g_document == NULL || PCore_LabelTargetAt(g_document, x, y,
            &target_x, &target_y, &target_kind) != 1) {
        return 0;
    }
    if (PCore_InteractionSetAt(g_document, target_x, target_y,
            PCORE_INTERACTION_FOCUS) > 0) {
        InvalidateRect(hwnd, NULL, FALSE);
    }
    AppControls_ClearButtonFocus(g_controls);
    default_allowed = 1;
    if (g_script != NULL) {
        if (AppScript_DispatchClickEvent(g_script, x, y,
                &default_allowed) != 0) {
            return 1;
        }
    } else {
        if (PCore_EventDispatchAt(g_document, x, y, "click", 1, 1,
                &default_allowed) < 0) {
            return 1;
        }
    }
    if (!default_allowed) {
        return 1;
    }
    if (target_kind >= 7 && target_kind <= 9) {
        (void) AppControls_HandleButtonPointer(g_controls, target_x,
                target_y);
        return 1;
    }
    if (target_kind == 1 || target_kind == 2) {
        (void) AppControls_HandleTogglePointer(g_controls, target_x,
                target_y);
        return 1;
    }
    if (target_kind == 10) {
        file_index = 0;
        file_disabled = 0;
        if (!app_file_input_at(g_document, target_x, target_y,
                &file_index, &file_disabled) || file_disabled) {
            return 1;
        }
        default_allowed = 1;
        if (g_script != NULL) {
            if (AppScript_DispatchClickEvent(g_script, target_x, target_y,
                    &default_allowed) != 0) {
                return 1;
            }
        } else {
            if (PCore_EventDispatchAt(g_document, target_x, target_y,
                    "click", 1, 1, &default_allowed) < 0) {
                return 1;
            }
        }
        if (default_allowed && !g_file_picker_pending) {
            (void) app_file_input_open(hwnd, g_document, g_script,
                    file_index, target_x, target_y, 0);
        }
        return 1;
    }
    if (target_kind >= 3 && target_kind <= 6) {
        default_allowed = 1;
        if (g_script != NULL) {
            if (AppScript_DispatchClickEvent(g_script, target_x, target_y,
                    &default_allowed) != 0) {
                return 1;
            }
        } else {
            if (PCore_EventDispatchAt(g_document, target_x, target_y,
                    "click", 1, 1, &default_allowed) < 0) {
                return 1;
            }
        }
        if (default_allowed) {
            (void) AppControls_FocusFormControlAt(g_controls, target_kind,
                    target_x, target_y);
        }
    }
    return 1;
}

static int app_init_shell_dialog(HWND hwnd)
{
    SHINITDLGINFO shell_init;

    if (!AppShell_IsAygShellAvailable()) {
        return 0;
    }
    memset(&shell_init, 0, sizeof(shell_init));
    shell_init.dwMask = SHIDIM_FLAGS;
    shell_init.dwFlags = SHIDIF_SIZEDLGFULLSCREEN | SHIDIF_SIPDOWN;
    shell_init.hDlg = hwnd;
    return AppShell_InitDialog(&shell_init) ? 0 : 1;
}

static int app_create_menu_bar(HWND hwnd)
{
#ifdef _WIN32_WCE
    HINSTANCE res_inst;
    UINT bar_id;

    g_menu_bar_is_ce5_cmdbar = 0;
    res_inst = (g_instance != NULL) ? g_instance : GetModuleHandle(NULL);
    bar_id = AppI18n_MenuBarResource();
    if (bar_id == 0) {
        AppHostContext_SetMenuBar(&g_app, NULL);
        return 1;
    }
    if (AppShell_IsAygShellAvailable()) {
        SHMENUBARINFO menu_info;

        memset(&menu_info, 0, sizeof(menu_info));
        menu_info.cbSize = sizeof(menu_info);
        menu_info.hwndParent = hwnd;
        menu_info.nToolBarId = bar_id;
        menu_info.hInstRes = res_inst;
        if (AppShell_CreateMenuBar(&menu_info) && menu_info.hwndMB != NULL) {
            AppShell_OverrideBackKey(menu_info.hwndMB);
            AppHostContext_SetMenuBar(&g_app, menu_info.hwndMB);
            return 0;
        }
    }
    /* Pure Windows CE 5.0 (or --force-ce5-shell) fallback: standard commctrl
     * top CommandBar with Menus + Close adornment (zero aygshell.dll). */
    {
        HWND cmdbar;
        UINT menu_id;
        HMENU bar_menu;
        WCHAR left_label[64];
        WCHAR right_label[64];
        MENUITEMINFOW mii;

        menu_id = (bar_id == IDR_APP_MENUBAR_ZH) ?
                IDR_APP_MENU_ZH : IDR_APP_MENU_EN;
        cmdbar = CommandBar_Create(res_inst, hwnd, 1);
        if (cmdbar == NULL) {
            AppHostContext_SetMenuBar(&g_app, NULL);
            return 1;
        }
        if (!CommandBar_InsertMenubar(cmdbar, res_inst, menu_id, 0)) {
            CommandBar_Destroy(cmdbar);
            AppHostContext_SetMenuBar(&g_app, NULL);
            return 1;
        }
        CommandBar_AddAdornments(cmdbar, 0, 0);
        bar_menu = CommandBar_GetMenu(cmdbar, 0);
        if (bar_menu != NULL) {
            if (LoadStringW(res_inst, (bar_id == IDR_APP_MENUBAR_ZH) ?
                    IDS_APP_TABS_ZH : IDS_APP_TABS_EN, left_label, 64) <= 0) {
                wcscpy(left_label, L"Tabs");
            }
            if (LoadStringW(res_inst, (bar_id == IDR_APP_MENUBAR_ZH) ?
                    IDS_APP_MENU_ZH : IDS_APP_MENU_EN, right_label, 64) <= 0) {
                wcscpy(right_label, L"Menu");
            }
            memset(&mii, 0, sizeof(mii));
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_TYPE;
            mii.fType = MFT_STRING;
            mii.dwTypeData = left_label;
            SetMenuItemInfoW(bar_menu, 0, TRUE, &mii);
            mii.dwTypeData = right_label;
            SetMenuItemInfoW(bar_menu, 1, TRUE, &mii);
            CommandBar_DrawMenuBar(cmdbar, 0);
        }
        g_menu_bar_is_ce5_cmdbar = 1;
        AppHostContext_SetMenuBar(&g_app, cmdbar);
        return 0;
    }
#else
    HINSTANCE res_inst;
    UINT bar_id;
    UINT menu_id;
    HMENU menu;
    WCHAR left_label[64];
    WCHAR right_label[64];

    res_inst = (g_instance != NULL) ? g_instance : GetModuleHandleW(NULL);
    bar_id = AppI18n_MenuBarResource();
    menu_id = (bar_id == IDR_APP_MENUBAR_ZH) ? IDR_APP_MENU_ZH : IDR_APP_MENU_EN;
    menu = LoadMenuW(res_inst, MAKEINTRESOURCEW(menu_id));
    if (menu == NULL) {
        AppHostContext_SetMenuBar(&g_app, NULL);
        return 1;
    }
    if (LoadStringW(res_inst,
            (bar_id == IDR_APP_MENUBAR_ZH) ? IDS_APP_TABS_ZH : IDS_APP_TABS_EN,
            left_label, 64) <= 0) {
        wcscpy(left_label, L"Tabs");
    }
    if (LoadStringW(res_inst,
            (bar_id == IDR_APP_MENUBAR_ZH) ? IDS_APP_MENU_ZH : IDS_APP_MENU_EN,
            right_label, 64) <= 0) {
        wcscpy(right_label, L"Menu");
    }
    ModifyMenuW(menu, 0, MF_BYPOSITION | MF_POPUP | MF_STRING,
            (UINT_PTR) GetSubMenu(menu, 0), left_label);
    ModifyMenuW(menu, 1, MF_BYPOSITION | MF_POPUP | MF_STRING,
            (UINT_PTR) GetSubMenu(menu, 1), right_label);
    SetMenu(hwnd, menu);
    DrawMenuBar(hwnd);
    AppHostContext_SetMenuBar(&g_app, hwnd);
    return 0;
#endif
}

static void app_update_history_buttons(void)
{
    /* Navigation commands belong to the current tab's left softkey menu. */
    app_tabs_update_menu();
}

static int app_load_local_page(HWND hwnd, const char *url, int history_mode,
        int history_target)
{
    HANDLE new_document;
    HANDLE new_stylesheet;
    int new_page_kind;
    int history_rc;
    int restore_x;
    int restore_y;

    restore_x = 0;
    restore_y = 0;
    if (history_mode == APP_HISTORY_REFRESH) {
        restore_x = g_scroll_x;
        restore_y = g_scroll_y;
    } else if (history_mode == APP_HISTORY_TARGET) {
        (void) PBrowser_HistoryEntryScroll(g_history, history_target,
                &restore_x, &restore_y);
    }
    if (app_build_page(url, &new_document, &new_stylesheet,
            &new_page_kind) != 0) {
        app_set_address(g_current_url);
        return 0;
    }
    if (g_script != NULL) {
        int prevented;

        prevented = 0;
        if (AppScript_BeforeUnload(g_script, &prevented) != 0 ||
                prevented) {
            PCore_FreeStylesheet(new_stylesheet);
            PCore_FreeDocument(new_document);
            app_set_address(g_current_url);
            return 0;
        }
    }
    app_history_save_scroll();
    history_rc = PBROWSER_OK;
    if (history_mode == APP_HISTORY_NEW) {
        history_rc = PBrowser_HistoryCommitNavigation(g_history, url,
                PBROWSER_HISTORY_METHOD_GET, PBROWSER_HISTORY_TARGET_NEW);
    } else if (history_mode == APP_HISTORY_TARGET) {
        history_rc = PBrowser_HistoryCommitTargetDocument(g_history,
                history_target);
    } else if (history_mode == APP_HISTORY_REPLACE) {
        history_rc = PBrowser_HistoryCommitNavigation(g_history, url,
                PBROWSER_HISTORY_METHOD_GET,
                PBROWSER_HISTORY_TARGET_REPLACE_CURRENT);
    } else if (history_mode == APP_HISTORY_REFRESH) {
        history_rc = PBrowser_HistoryCommitTargetDocument(g_history,
                PBrowser_HistoryIndex(g_history));
    }
    if (history_rc != PBROWSER_OK) {
        PCore_FreeStylesheet(new_stylesheet);
        PCore_FreeDocument(new_document);
        app_set_address(g_current_url);
        return 0;
    }
    app_page_pointer_cancel(g_page_window);
    if (g_script != NULL) {
        (void) AppScript_PageTeardown(g_script);
    }
    if (g_controls != NULL) {
        AppControls_ClearPage(g_controls);
    }
    if (g_page_media != NULL) {
        AppPageMedia_ClearPage(g_page_media);
    }
    if (AppHostContext_ReplacePage(&g_app, new_document, new_stylesheet,
            new_page_kind, url) != 0) {
        PCore_FreeStylesheet(new_stylesheet);
        PCore_FreeDocument(new_document);
        app_set_address(g_current_url);
        return 0;
    }
    g_tab->discarded = 0;
    g_tab->discarded_url[0] = '\0';
    g_tab->discarded_title[0] = '\0';
    app_set_address(g_current_url);
    app_history_bind_page();
    /* Permission comes from this successful embedded-resource construction,
     * not URL classification or a page-supplied attribute. Other local pages
     * remain script-free; a missing store leaves the settings UI disabled. */
    if (new_page_kind == APP_I18N_PAGE_SETTINGS && g_settings_store != NULL &&
            g_settings_page_sequence != 0xffffffffUL) {
        AppScriptHostCallbacks callbacks;

        memset(&callbacks, 0, sizeof(callbacks));
        callbacks.size = sizeof(callbacks);
        callbacks.pw = &g_app;
        callbacks.navigate = app_script_navigate;
        callbacks.scroll = app_script_scroll;
        callbacks.mutation = app_script_mutated;
        callbacks.title_changed = app_script_title_changed;
        callbacks.form_reset_applied = app_script_form_reset_applied;
        callbacks.control_value_applied = app_script_form_reset_applied;
        callbacks.get_contenteditable_selection =
                app_script_contenteditable_selection_get;
        callbacks.set_contenteditable_selection =
                app_script_contenteditable_selection_set;
        callbacks.validate_form_submit = app_script_validate_form_submit;
        callbacks.submit_form = app_script_submit_form;
        callbacks.submit_form_direct = app_script_submit_form_direct;
        callbacks.form_navigation = app_script_form_navigation;
        callbacks.get_programmatic_click_target = app_script_programmatic_click_target;
        callbacks.validate_programmatic_click = app_script_programmatic_click_validate;
        callbacks.programmatic_click_default = app_script_programmatic_click_default;
        callbacks.programmatic_click_generic = app_script_programmatic_click_generic;
        callbacks.get_programmatic_anchor_target = app_script_programmatic_anchor_target;
        ++g_settings_page_sequence;
        g_script = AppScript_CreatePending(g_document, g_current_url,
                PBrowser_HistoryCount(g_history), PBrowser_HistoryIndex(g_history),
                1, PBrowser_HistoryCurrentState(g_history), g_page_width,
                g_page_height, g_dpi, &callbacks, g_settings_page_sequence);
        if (g_script != NULL)
            AppScript_BindSettings(g_script, g_settings_store, g_app.tab_id,
                    g_settings_page_sequence);
    }
    if (app_relayout() != 0) {
        app_set_status(APP_TEXT_STATUS_LAYOUT);
    }
    app_set_focus_ids(g_page_kind);
    if (g_controls != NULL) {
        (void) AppControls_Rebuild(g_controls, g_document, g_script,
                g_scroll_x, g_scroll_y);
    }
    app_update_history_buttons();
    app_script_timer_sync(hwnd);
    app_restore_page_status();
    (void) app_scroll_to_position(g_page_window, restore_x, restore_y);
    if (history_mode != APP_HISTORY_TARGET &&
            history_mode != APP_HISTORY_REFRESH) {
        (void) app_scroll_to_fragment(url);
    }
#ifdef _DEBUG
    {
        char message[1280];

        _snprintf(message, sizeof(message) - 1,
                "positron internal-page commit url=%s kind=%d history=%d "
                "focus=%d scroll=%d,%d script=%d\r\n",
                g_current_url, g_page_kind, PBrowser_HistoryCount(g_history),
                g_focus_count, g_scroll_x, g_scroll_y, g_script != NULL);
        message[sizeof(message) - 1] = '\0';
        AppDebug_Log(message);
    }
#endif
    if (g_page_window != NULL) {
        InvalidateRect(g_page_window, NULL, TRUE);
    } else {
        InvalidateRect(hwnd, NULL, TRUE);
    }
    return 1;
}

/* App visit data never substitutes for Browser's navigation stack. These
 * jobs carry copied data only; page results are leased to a stable tab and
 * a non-reused local generation, not merely to positron://history. */
static int app_visits_request(__int64 before_id, int clear)
{
    unsigned long request_id;
    int rc;

    if (g_tabs_closing || g_tab->closing) return APP_SETTINGS_CLOSING;
    if (g_tab->visits_generation == 0xffffffffUL) {
        g_tab->visits_status = 3;
        return APP_SETTINGS_INVALID;
    }
    request_id = 0;
    rc = clear ? AppSettingsStore_ClearVisits(g_settings_store, g_app.tab_id,
            g_tab->visits_generation + 1, &request_id) :
            (g_tab->visits_query[0] ? AppSettingsStore_SearchVisits(g_settings_store,
            g_tab->visits_query, before_id, g_app.tab_id,
            g_tab->visits_generation + 1, &request_id) :
            AppSettingsStore_ReadVisits(g_settings_store, before_id,
            g_app.tab_id, g_tab->visits_generation + 1, &request_id));
    if (rc != APP_SETTINGS_OK) {
        g_tab->visits_search_error = 1;
        if (g_tab->visits == NULL) g_tab->visits_status = 3;
        return rc;
    }
    ++g_tab->visits_generation;
    g_tab->visits_request_id = 0;
    g_tab->visits_redraw_pending = 0;
    g_tab->visits_reload_pending = 0;
    g_tab->visits_before_id = before_id;
    g_tab->visits_status = 1;
    g_tab->visits_request_id = request_id;
    return APP_SETTINGS_OK;
}

static void app_visits_redraw(HWND hwnd)
{
    if (g_visits_confirm_open || g_tabs_closing || g_tab->closing ||
            g_page_kind != APP_I18N_PAGE_HISTORY || g_navigation_request != NULL ||
            GetParent(GetFocus()) == g_page_window || g_page_pointer.active)
        return;
    if (g_document != NULL)
        (void) PCore_NodeValueById(g_document, "visits-query", g_tab->visits_input,
                sizeof(g_tab->visits_input), NULL);
    g_tab->visits_redraw_pending = 0;
    g_visits_redrawing = 1;
    (void) app_load_local_page(hwnd, "positron://history", APP_HISTORY_REFRESH, -1);
    g_visits_redrawing = 0;
}

static void app_visits_result(HWND hwnd, AppSettingsResult *result)
{
    AppTab *owner;
    int slot;

    if (result->operation != APP_VISITS_LOAD && result->operation != APP_VISITS_SEARCH &&
            result->operation != APP_VISITS_CLEAR && result->operation != APP_VISITS_DELETE) return;
    /* A committed clear survives the requesting page/tab. Invalidate every
     * cached read, including completions already queued before the clear. */
    if ((result->operation == APP_VISITS_CLEAR || result->operation == APP_VISITS_DELETE) &&
            result->result == APP_SETTINGS_OK && !g_tabs_closing) {
        for (slot = 0; slot < APP_TAB_MAX; ++slot) {
            if (!g_tabs[slot].used || g_tabs[slot].closing) continue;
            free(g_tabs[slot].visits);
            g_tabs[slot].visits = NULL;
            g_tabs[slot].visits_request_id = 0;
            g_tabs[slot].visits_status = 1;
            g_tabs[slot].visits_reload_pending = 1;
        }
        if (g_page_kind == APP_I18N_PAGE_HISTORY) {
            app_visits_request(0, 0);
            g_tab->visits_redraw_pending = 1;
            app_visits_redraw(hwnd);
        }
        return;
    }
    owner = NULL;
    for (slot = 0; slot < APP_TAB_MAX; ++slot) {
        if (g_tabs[slot].used && !g_tabs[slot].closing &&
                g_tabs[slot].host.tab_id == result->tab_id) {
            owner = &g_tabs[slot];
            break;
        }
    }
    if (g_tabs_closing || owner == NULL ||
            owner->host.page_kind != APP_I18N_PAGE_HISTORY ||
            owner->visits_request_id != result->request_id ||
            owner->visits_generation != result->generation) return;
    owner->visits_request_id = 0;
    if (result->result == APP_SETTINGS_OK &&
            (result->operation == APP_VISITS_CLEAR || result->operation == APP_VISITS_DELETE)) {
        free(owner->visits);
        owner->visits = NULL;
        owner->visits_status = 2;
        /* Clearing is global app data, not any tab's Back/Forward stack. */
        if (owner == g_tab) app_visits_request(0, 0);
        else owner->visits_status = 3;
    } else if (result->result == APP_SETTINGS_OK && result->visits != NULL) {
        free(owner->visits);
        owner->visits = result->visits;
        result->visits = NULL;
        owner->visits_status = 2;
    } else owner->visits_status = 3;
    owner->visits_redraw_pending = 1;
    if (owner == g_tab) app_visits_redraw(hwnd);
}

/* Only a literal action from the current trusted list can select a row.
 * Recheck page identity after the modal confirmation; never retain a row pointer. */
static int app_visits_search_command(HWND hwnd, const char *url)
{
    char previous[APP_VISITS_QUERY_MAX];
    int reset;

    reset = !strcmp(url, "#app-visits-reset");
    if (!reset && strcmp(url, "#app-visits-search")) return 0;
    if (g_visits_confirm_open || g_tabs_closing || g_tab->closing ||
            !g_visits_enabled || g_navigation_request != NULL) return 1;
    if (reset) {
        if (PCore_NodeSetValueById(g_document, "visits-query", "") != 0 ||
                AppControls_ReconcileAfterFormReset(g_controls, g_document,
                g_script, g_scroll_x, g_scroll_y) != 0) return 1;
    }
    if (PCore_NodeValueById(g_document, "visits-query", g_tab->visits_input,
            sizeof(g_tab->visits_input), NULL) != 0) return 1;
    g_tab->visits_search_error = 0;
    if (strlen(g_tab->visits_input) >= APP_VISITS_QUERY_MAX) {
        g_tab->visits_search_error = 1;
    } else {
        strcpy(previous, g_tab->visits_query);
        strcpy(g_tab->visits_query, g_tab->visits_input);
        if (app_visits_request(0, 0) != APP_SETTINGS_OK)
            strcpy(g_tab->visits_query, previous);
    }
    g_tab->visits_redraw_pending = 1;
    SetFocus(g_page_window);
    return 1;
}

static int app_visits_delete_command(HWND hwnd, const char *url)
{
    char action[64];
    __int64 id;
    HANDLE document;
    unsigned long tab_id;
    unsigned long generation;
    int i;
    int chosen;
    int rc;

    if (strncmp(url, "#app-visits-delete-", 19)) return 0;
    if (g_visits_confirm_open || g_tabs_closing || g_tab->closing ||
            !g_visits_enabled || g_page_kind != APP_I18N_PAGE_HISTORY ||
            g_navigation_request != NULL || g_tab->visits_request_id ||
            g_tab->visits_redraw_pending || g_tab->visits_status != 2 ||
            g_tab->visits == NULL) return 1;
    id = 0;
    for (i = 0; i < g_tab->visits->count && i < APP_VISITS_PAGE_MAX; ++i) {
        _snprintf(action, sizeof(action) - 1, "#app-visits-delete-%I64d",
                g_tab->visits->entries[i].id);
        action[sizeof(action) - 1] = 0;
        if (!strcmp(url, action)) { id = g_tab->visits->entries[i].id; break; }
    }
    if (id <= 0 || g_tab->visits_generation == ~0UL) return 1;
    document = g_document;
    tab_id = g_app.tab_id;
    generation = g_tab->visits_generation;
    g_visits_confirm_open = 1;
#ifdef _DEBUG
    if (g_downloads_ui_mode && g_downloads_ui_phase == 10) chosen = IDNO;
    else if (g_downloads_ui_mode && g_downloads_ui_phase == 11) chosen = IDYES;
    else
#endif
    chosen = MessageBoxW(hwnd, AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN ?
            L"\x5220\x9664\x8fd9\x6761\x8bbf\x95ee\x8bb0\x5f55\xff1f" :
            L"Delete this visit record?", L"Positron", MB_YESNO | MB_ICONQUESTION);
    g_visits_confirm_open = 0;
    if (chosen != IDYES || g_tabs_closing || g_app.tab_id != tab_id ||
            g_document != document || g_page_kind != APP_I18N_PAGE_HISTORY ||
            g_navigation_request != NULL || g_tab->visits_request_id ||
            g_tab->visits_generation != generation) return 1;
    ++g_tab->visits_generation;
    rc = AppSettingsStore_DeleteVisit(g_settings_store, id, tab_id,
            g_tab->visits_generation, &g_tab->visits_request_id);
    if (rc != APP_SETTINGS_OK) {
        g_tab->visits_status = 3;
        g_tab->visits_redraw_pending = 1;
    }
    return 1;
}

static void app_visits_record_url(const char *url, const char *title)
{
    FILETIME utc;
    SYSTEMTIME system_time;
    ULARGE_INTEGER stamp;
    unsigned long request_id;
    int rc;
    AppUrlSchemeKind scheme;

    if (!g_visits_enabled || g_settings_store == NULL || g_tabs_closing ||
            url == NULL || url[0] == '\0') return;
    scheme = AppUrlRouter_ClassifyScheme(url);
    if (scheme != APP_URL_SCHEME_HTTP && scheme != APP_URL_SCHEME_HTTPS &&
            scheme != APP_URL_SCHEME_FILE) return;
    GetSystemTime(&system_time);
    if (!SystemTimeToFileTime(&system_time, &utc)) {
        app_set_status(APP_TEXT_STATUS_STORAGE_UNAVAILABLE);
        return;
    }
    stamp.LowPart = utc.dwLowDateTime;
    stamp.HighPart = utc.dwHighDateTime;
    request_id = 0;
    rc = AppSettingsStore_AddVisit(g_settings_store, url,
            title != NULL ? title : "",
            ((__int64) stamp.QuadPart / 10000000 - (__int64) 11644473600),
            &request_id);
    if (rc != APP_SETTINGS_OK) app_set_status(APP_TEXT_STATUS_STORAGE_UNAVAILABLE);
}

static void app_visits_record(void)
{
    char title[APP_VISITS_TITLE_MAX];
    AppUrlSchemeKind scheme;

    scheme = AppUrlRouter_ClassifyScheme(g_current_url);
    if (!g_visits_enabled || g_settings_store == NULL || g_tabs_closing ||
            g_document == NULL || (scheme != APP_URL_SCHEME_HTTP &&
            scheme != APP_URL_SCHEME_HTTPS)) return;
    title[0] = '\0';
    if (PCore_DocumentTitle(g_document, title, sizeof(title), NULL) != 0)
        title[0] = '\0';
    app_visits_record_url(g_current_url, title);
}

/* File policy belongs to this EXE. Resolve from the executable, never CWD,
 * registry or a DLL location. Do not mkdir, reset or silently switch DBs. */
static int app_settings_start(HWND hwnd)
{
    WCHAR executable[APP_SETTINGS_PATH_MAX];
    WCHAR dll[APP_SETTINGS_PATH_MAX];
    WCHAR roundtrip[APP_SETTINGS_PATH_MAX];
    WCHAR *slash;
    char database[APP_SETTINGS_PATH_MAX];
    DWORD count;
    int directory_length;
    int rc;

    count = GetModuleFileNameW(NULL, executable, APP_SETTINGS_PATH_MAX);
#ifdef _WIN32_WCE
    if (!count || count >= APP_SETTINGS_PATH_MAX || executable[0] != L'\\')
        return APP_SETTINGS_PLATFORM_FAILED;
#else
    if (!count || count >= APP_SETTINGS_PATH_MAX)
        return APP_SETTINGS_PLATFORM_FAILED;
#endif
    slash = wcsrchr(executable, L'\\');
    if (slash == NULL) return APP_SETTINGS_PLATFORM_FAILED;
    directory_length = (int) (slash - executable) + 1;
    if (directory_length + 16 >= APP_SETTINGS_PATH_MAX)
        return APP_SETTINGS_PLATFORM_FAILED;
    wcscpy(executable + directory_length, L"positron.db");
#ifdef _DEBUG
    if (g_settings_live_mode) {
        const WCHAR *prefix;
        DWORD attributes;

        prefix = L"\\Storage Card\\Temp\\Positron-device-gate\\app-settings-live-";
        attributes = GetFileAttributesW(executable);
        if (wcsncmp(executable, prefix, wcslen(prefix)) != 0 ||
                (g_settings_live_mode == 1 && attributes != 0xffffffffUL) ||
                (g_settings_live_mode != 1 && attributes == 0xffffffffUL))
            return APP_SETTINGS_BAD_DATA;
    }
#endif
    if (!WideCharToMultiByte(CP_UTF8, 0, executable, -1, database,
            sizeof(database), NULL, NULL)) return APP_SETTINGS_PLATFORM_FAILED;
    if (!MultiByteToWideChar(CP_UTF8, 0, database, -1, roundtrip,
            APP_SETTINGS_PATH_MAX) || wcscmp(roundtrip, executable))
        return APP_SETTINGS_PLATFORM_FAILED;
    wcsncpy(dll, executable, directory_length);
    wcscpy(dll + directory_length, L"positron_db.dll");
    /* Portable package first; CAB installs shared DLLs in \\Windows. This
     * chooses an explicit DLL path, never changes the database location. */
    if (GetFileAttributesW(dll) == 0xffffffffUL)
        wcscpy(dll, L"\\Windows\\positron_db.dll");
    if (!SetTimer(hwnd, APP_SETTINGS_TIMER_ID, 50, NULL))
        return APP_SETTINGS_PLATFORM_FAILED;
    /* Headless installers already bypass the browser-instance mutex; use the
     * same serialized shared DB admission as standalone applications rather
     * than failing its exclusive lease while the interactive browser runs. */
    rc = (g_standalone_mode || (g_headless_mode &&
            (g_startup_runtime_kind==APP_RUNTIME_INSTALL_PXI ||
             g_startup_runtime_kind==APP_RUNTIME_INSTALL_DIRECTORY))) ?
            AppSettingsStore_CreateShared(dll,database,&g_settings_store) :
            AppSettingsStore_Create(dll, database, &g_settings_store);
    if (rc == APP_SETTINGS_OK) {
        AppSettingsStore_SetNotify(g_settings_store, hwnd, APP_WM_SETTINGS_WAKE);
        if (!g_standalone_mode) g_downloads = AppDownloads_Create(g_settings_store);
    }
    g_visits_enabled = rc == APP_SETTINGS_OK && !g_standalone_mode;
    if (rc != APP_SETTINGS_OK) KillTimer(hwnd, APP_SETTINGS_TIMER_ID);
#ifdef _DEBUG
    {
        char message[1280];
        _snprintf(message, sizeof(message) - 1,
                "positron settings-start result=%d path=%s\r\n", rc, database);
        message[sizeof(message) - 1] = '\0';
        AppDebug_Log(message);
    }
#endif
    return rc;
}

#ifdef _DEBUG
/* Real embedded page, public DOM/native click path and production store.
 * Exact modes are confined to a fresh app-settings-live-* deployment. */
static int app_settings_live_native(const char *url, int language, int javascript)
{
    HWND child;
    WCHAR class_name[32];
    WCHAR wide[APP_HOST_URL_MAX];
    char text[APP_HOST_URL_MAX];
    char diagnostic[256];
    RECT client;
    RECT format;
    TEXTMETRICW metrics;
    HDC dc;
    HFONT font;
    HGDIOBJ previous_font;
    HWND toggles[4];
    int toggle_top[4];
    int toggle_count;
    int seen;

    seen = 0;
    toggle_count = 0;
    for (child = GetWindow(g_page_window, GW_CHILD); child != NULL;
            child = GetWindow(child, GW_HWNDNEXT)) {
        if (!GetClassNameW(child, class_name, 32)) return 0;
        if (!lstrcmpiW(class_name, L"EDIT")) {
            memset(&metrics, 0, sizeof(metrics));
            if (!GetClientRect(child, &client)) return 0;
            memset(&format, 0, sizeof(format));
            SendMessage(child, EM_GETRECT, 0, (LPARAM) &format);
            dc = GetDC(child);
            if (dc == NULL) return 0;
            font = (HFONT) SendMessage(child, WM_GETFONT, 0, 0);
            previous_font = font != NULL ? SelectObject(dc, font) : NULL;
            GetTextMetricsW(dc, &metrics);
            if (previous_font != NULL) SelectObject(dc, previous_font);
            ReleaseDC(child, dc);
            _snprintf(diagnostic, sizeof(diagnostic) - 1,
                    "settings-native geometry client=%ldx%ld font_height=%ld "
                    "format=%ld,%ld,%ld,%ld ascent=%ld descent=%ld\r\n",
                    (long) (client.right - client.left),
                    (long) (client.bottom - client.top), (long) metrics.tmHeight,
                    (long) format.left, (long) format.top,
                    (long) format.right, (long) format.bottom,
                    (long) metrics.tmAscent, (long) metrics.tmDescent);
            diagnostic[sizeof(diagnostic) - 1] = 0;
            AppDebug_Log(diagnostic);
            if (metrics.tmHeight <= 0 || client.bottom - client.top < metrics.tmHeight ||
                    client.right <= client.left) return 0;
            /* The native formatting rectangle, not merely the HWND client,
             * must contain the complete line including its descenders. */
            if (format.top < client.top || format.bottom > client.bottom ||
                    format.bottom - format.top < metrics.tmHeight ||
                    format.right <= format.left) return 0;
            wide[0] = 0;
            text[0] = 0;
            GetWindowTextW(child, wide, APP_HOST_URL_MAX);
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, sizeof(text), NULL, NULL);
            _snprintf(diagnostic, sizeof(diagnostic) - 1,
                    "settings-native edit enabled=%d bytes=%u expected=%u equal=%d phase=%d\r\n",
                    IsWindowEnabled(child), (unsigned int) strlen(text), (unsigned int) strlen(url),
                    !strcmp(text, url), g_settings_live_phase);
            diagnostic[sizeof(diagnostic) - 1] = 0;
            AppDebug_Log(diagnostic);
            if (!IsWindowEnabled(child) ||
                    (GetWindowTextW(child, wide, APP_HOST_URL_MAX) == 0 && url[0] != '\0') ||
                    !WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, sizeof(text), NULL, NULL) ||
                    strcmp(text, url)) return 0;
            seen |= 1;
        } else if (!lstrcmpiW(class_name, L"COMBOBOX")) {
            _snprintf(diagnostic, sizeof(diagnostic) - 1,
                    "settings-native select enabled=%d selected=%ld expected=%d phase=%d\r\n",
                    IsWindowEnabled(child), (long) SendMessage(child, CB_GETCURSEL, 0, 0), language,
                    g_settings_live_phase);
            diagnostic[sizeof(diagnostic) - 1] = 0;
            AppDebug_Log(diagnostic);
            if (!IsWindowEnabled(child) || SendMessage(child, CB_GETCURSEL, 0, 0) != language)
                return 0;
            seen |= 2;
        } else if (!lstrcmpiW(class_name, L"BUTTON")) {
            RECT toggle_rect;
            int pos;

            if (toggle_count >= 4 || !GetWindowRect(child, &toggle_rect)) return 0;
            pos = toggle_count++;
            while (pos > 0 && toggle_top[pos - 1] > toggle_rect.top) {
                toggles[pos] = toggles[pos - 1];
                toggle_top[pos] = toggle_top[pos - 1];
                pos--;
            }
            toggles[pos] = child;
            toggle_top[pos] = toggle_rect.top;
        }
    }
    if (toggle_count == 4) {
        int i;

        for (i = 0; i < toggle_count; ++i) {
            int expected;

            expected = (i == 0) ? javascript : (i == 3 ? 0 : 1);
            _snprintf(diagnostic, sizeof(diagnostic) - 1,
                    "settings-native toggle index=%d enabled=%d checked=%ld expected=%d phase=%d\r\n",
                    i, IsWindowEnabled(toggles[i]),
                    (long) SendMessage(toggles[i], BM_GETCHECK, 0, 0),
                    expected, g_settings_live_phase);
            diagnostic[sizeof(diagnostic) - 1] = 0;
            AppDebug_Log(diagnostic);
            if (!IsWindowEnabled(toggles[i]) ||
                    SendMessage(toggles[i], BM_GETCHECK, 0, 0) !=
                    (expected ? BST_CHECKED : BST_UNCHECKED)) return 0;
        }
        seen |= 4;
    }
    return seen == 7;
}

static void app_settings_live_finish(HWND hwnd, int success)
{
    char message[256];

    if (g_settings_live_phase == 99) return;
    _snprintf(message, sizeof(message) - 1,
            "settings-live %s mode=%d history=%d page=%d drained=%d\r\n",
            success ? "PASS" : "FAIL", g_settings_live_mode,
            PBrowser_HistoryCount(g_history), g_settings_start_page,
            g_settings_live_write_ok);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
    g_settings_live_phase = 99;
    if (success) AppDebug_Log("positron preferences-live selftest OK "
            "snapshot=committed language=restart script=policy startup=single\r\n");
    if (success && (g_settings_live_mode == 1 || g_settings_live_mode == 3))
        AppDebug_Log("positron settings-input-height selftest OK "
                "empty=1 filled=1 client=font format=font\r\n");
    if (!g_tabs_closing) PostMessage(hwnd, WM_CLOSE, 0, 0);
}

static void app_settings_live_step(HWND hwnd)
{
    PCoreFocusTargetInfo focus;
    char status[256];
    const char *source;

    if (!g_settings_live_mode || g_settings_live_phase == 99) return;
    if (GetTickCount() - g_settings_live_started > 120000UL) {
        app_settings_live_finish(hwnd, 0);
        return;
    }
    if (g_settings_live_mode == 2) {
        if (g_settings_bootstrapping) return;
        app_settings_live_finish(hwnd,
                g_settings_start_page == APP_SETTINGS_START_WELCOME &&
                !strcmp(g_current_url, APP_URL_WELCOME) &&
                g_settings_values.language == APP_SETTINGS_LANGUAGE_CHINESE &&
                !g_settings_values.javascript_enabled &&
                AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN &&
                PBrowser_HistoryCount(g_history) == 1);
        return;
    }
    if (g_settings_live_mode == 4) {
        if (g_settings_bootstrapping) return;
        app_settings_live_finish(hwnd,
                g_settings_start_page == APP_SETTINGS_START_NEWTAB &&
                !strcmp(g_current_url, APP_URL_NEWTAB) &&
                g_settings_values.language == APP_SETTINGS_LANGUAGE_ENGLISH &&
                g_settings_values.javascript_enabled &&
                AppI18n_CurrentLanguage() == APP_LANGUAGE_EN_US &&
                PBrowser_HistoryCount(g_history) == 1);
        return;
    }
    if (g_settings_live_phase == 0) {
        if (strcmp(g_current_url, "positron://settings") != 0) {
            app_settings_live_finish(hwnd, 0);
            return;
        }
        if (g_script == NULL || PCore_FocusTargetInfoById(g_document,
                "settings-save", &focus) != 0) return;
        if (!app_settings_live_native(g_settings_values.startup_url,
                g_settings_values.language, g_settings_values.javascript_enabled)) {
            app_settings_live_finish(hwnd, 0);
            return;
        }
        source = "var liveHome=document.getElementById('settings-startup'),"
                "liveLanguage=document.getElementById('settings-language'),"
                "liveJavascript=document.getElementById('settings-javascript');"
                "liveHome.value='';";
        if (AppScript_Evaluate(g_script, source, (int) strlen(source)) != 0) {
            app_settings_live_finish(hwnd, 0);
            return;
        }
        g_settings_live_phase = 4;
        return;
    }
    if (g_settings_live_phase == 4) {
        if (PCore_FocusTargetInfoById(g_document, "settings-save", &focus) != 0)
            return;
        if (!app_settings_live_native("", g_settings_values.language,
                g_settings_values.javascript_enabled)) {
            app_settings_live_finish(hwnd, 0);
            return;
        }
        source = g_settings_live_mode == 1 ?
                "liveHome.value='positron://welcome';liveLanguage.selectedIndex=2;"
                "liveJavascript.checked=false;" :
                "liveHome.value='positron://newtab';liveLanguage.selectedIndex=1;"
                "liveJavascript.checked=true;";
        if (AppScript_Evaluate(g_script, source, (int) strlen(source)) != 0) {
            app_settings_live_finish(hwnd, 0);
            return;
        }
        g_settings_live_phase = 1;
        return;
    }
    if (g_settings_live_phase == 1) {
        /* Value mutations post the normal layout/native reconciliation.
         * Click only after that message has restored real button geometry. */
        if (PCore_FocusTargetInfoById(g_document, "settings-save", &focus) != 0)
            return;
        if (!app_settings_live_native(g_settings_live_mode == 1 ? APP_URL_WELCOME : APP_URL_NEWTAB,
                g_settings_live_mode == 1 ? APP_SETTINGS_LANGUAGE_CHINESE : APP_SETTINGS_LANGUAGE_ENGLISH,
                g_settings_live_mode == 1 ? 0 : 1)) {
            app_settings_live_finish(hwnd, 0);
            return;
        }
        source = "document.getElementById('settings-save').click();";
        if (AppScript_Evaluate(g_script, source, (int) strlen(source)) != 0) {
            app_settings_live_finish(hwnd, 0);
            return;
        }
        g_settings_live_phase = 2;
        if (g_settings_live_mode == 3) PostMessage(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (g_settings_live_mode == 1 && g_settings_live_write_ok &&
            PCore_NodeTextContentById(g_document, "settings-status", status,
            sizeof(status), NULL) == 0 &&
            (strstr(status, "Saved.") != NULL ||
            strstr(status, "\345\267\262\344\277\235\345\255\230") != NULL))
        app_settings_live_finish(hwnd, PBrowser_HistoryCount(g_history) == 1 &&
                g_settings_values.language == APP_SETTINGS_LANGUAGE_CHINESE &&
                !g_settings_values.javascript_enabled &&
                AppI18n_CurrentLanguage() == g_settings_live_initial_language);
}
#endif

static void app_download_prepare_sync(int read_name)
{
    char url[APP_URL_MAX];
    char name[256];
    char id[32];
    int previous;

    if (g_page_kind != APP_I18N_PAGE_DOWNLOADS || g_document == NULL ||
            g_tab->download_prepare == NULL) return;
    previous = AppDownloadPrepare_State(g_tab->download_prepare);
    if (PCore_NodeValueById(g_document, "download-url", url, sizeof(url), NULL) != 0) {
        AppDownloadPrepare_ChangeUrl(g_tab->download_prepare, "");
        g_tab->download_url[0] = 0;
        AppDownloadPrepare_Cancel(g_tab->download_prepare);
    } else {
        AppDownloadPrepare_ChangeUrl(g_tab->download_prepare, url);
        app_copy_text(g_tab->download_url, sizeof(g_tab->download_url), url);
        if (read_name && PCore_NodeAttributeById(g_document, "download-name", "id", id, sizeof(id), NULL) == 0) {
            if (PCore_NodeValueById(g_document, "download-name", name, sizeof(name), NULL) != 0) name[0] = 0;
            AppDownloadPrepare_SetName(g_tab->download_prepare, name);
        }
    }
    if (previous != AppDownloadPrepare_State(g_tab->download_prepare))
        g_tab->downloads_redraw_pending = 1;
    if (g_tab->download_save_pending && g_tab->download_save_generation !=
            AppDownloadPrepare_Generation(g_tab->download_prepare)) g_tab->download_save_pending = 0;
}

static void app_download_prepare_tick(void)
{
    int slot;
    AppTab *owner;

    if (!g_tabs_closing) app_download_prepare_sync(0);
    for (slot = 0; slot < APP_TAB_MAX; ++slot) {
        owner = &g_tabs[slot];
        if (!owner->used || owner->download_prepare == NULL) continue;
        if ((g_tabs_closing || owner->closing || owner->host.page_kind != APP_I18N_PAGE_DOWNLOADS ||
                owner->host.navigation_request != NULL) &&
                AppDownloadPrepare_State(owner->download_prepare) != APP_PREPARE_CANCELLED)
            AppDownloadPrepare_Cancel(owner->download_prepare);
        if (AppDownloadPrepare_Tick(owner->download_prepare)) owner->downloads_redraw_pending = 1;
        if (owner->download_save_pending && (owner != g_tab || g_tabs_closing || owner->closing ||
                owner->host.page_kind != APP_I18N_PAGE_DOWNLOADS || owner->host.navigation_request != NULL ||
                owner->download_save_generation != AppDownloadPrepare_Generation(owner->download_prepare)))
            owner->download_save_pending = 0;
        if (owner == g_tab && owner->download_save_pending == 1 &&
                AppDownloadPrepare_State(owner->download_prepare) != APP_PREPARE_CHECKING) {
            owner->download_save_pending = 0;
            if (AppDownloadPrepare_CanDownload(owner->download_prepare)) app_download_save_post();
        }
    }
}

static void app_download_save_post(void)
{
    if (g_tab->download_save_pending || g_download_picker_open || g_tabs_closing) return;
    g_tab->download_save_generation = AppDownloadPrepare_Generation(g_tab->download_prepare);
    g_tab->download_save_pending = 2;
    if (!PostMessage(g_window, APP_WM_DOWNLOAD_SAVE, g_app.tab_id,
            (LPARAM) g_tab->download_save_generation)) g_tab->download_save_pending = 0;
}

static void app_downloads_request(__int64 before_id, int clear)
{
    int rc;

    if (g_tabs_closing || g_tab->closing || g_tab->downloads_generation == ~0UL) return;
    ++g_tab->downloads_generation;
    g_tab->downloads_request_id = 0;
    g_tab->downloads_before_id = before_id;
    rc = clear ? AppSettingsStore_ClearDownloads(g_settings_store, g_app.tab_id,
            g_tab->downloads_generation, &g_tab->downloads_request_id) :
            AppSettingsStore_ReadDownloads(g_settings_store, before_id, g_app.tab_id,
            g_tab->downloads_generation, &g_tab->downloads_request_id);
    g_tab->downloads_status = rc == APP_SETTINGS_OK ? 1 : 3;
}

static void app_downloads_redraw(HWND hwnd)
{
    int bytes;

    if (g_tabs_closing || g_page_kind != APP_I18N_PAGE_DOWNLOADS ||
            g_download_picker_open ||
            g_navigation_request != NULL || GetParent(GetFocus()) == g_page_window ||
            g_page_pointer.active) return;
    /* Keep user input through a snapshot refresh, never replace it with an
     * empty template or steal the native EDIT selection while focused. */
    bytes = 0;
    if (g_document != NULL)
        (void) PCore_NodeValueById(g_document, "download-url", g_tab->download_url,
                sizeof(g_tab->download_url), &bytes);
    g_tab->downloads_redraw_pending = 0;
    g_downloads_redrawing = 1;
    (void) app_load_local_page(hwnd, "positron://downloads", APP_HISTORY_REFRESH, -1);
    g_downloads_redrawing = 0;
}

static void app_downloads_result(const AppSettingsResult *result)
{
    AppTab *owner;
    int slot;

    AppDownloads_AcceptResult(g_downloads, result);
    if (result->operation != APP_DOWNLOADS_LOAD && result->operation != APP_DOWNLOADS_CLEAR &&
            result->operation != APP_DOWNLOADS_DELETE)
        return;
    /* A committed mutation invalidates every cache even after its page closed.
     * Accepted DB work drains independently of the originating tab. */
    if ((result->operation == APP_DOWNLOADS_CLEAR || result->operation == APP_DOWNLOADS_DELETE) &&
            result->result == APP_SETTINGS_OK) {
        for (slot = 0; slot < APP_TAB_MAX; ++slot) {
            free(g_tabs[slot].downloads);
            g_tabs[slot].downloads = NULL;
            g_tabs[slot].downloads_status = 0;
            g_tabs[slot].downloads_request_id = 0;
            if (g_tabs[slot].used && !g_tabs[slot].closing &&
                    g_tabs[slot].host.page_kind == APP_I18N_PAGE_DOWNLOADS)
                g_tabs[slot].downloads_redraw_pending = 1;
        }
        if (g_page_kind == APP_I18N_PAGE_DOWNLOADS && !g_tabs_closing)
            app_downloads_request(0, 0);
        return;
    }
    owner = NULL;
    for (slot = 0; slot < APP_TAB_MAX; ++slot)
        if (g_tabs[slot].used && !g_tabs[slot].closing &&
                g_tabs[slot].host.tab_id == result->tab_id) owner = &g_tabs[slot];
    if (owner == NULL || owner->host.page_kind != APP_I18N_PAGE_DOWNLOADS ||
            owner->downloads_request_id != result->request_id ||
            owner->downloads_generation != result->generation) return;
    owner->downloads_request_id = 0;
    if (result->operation != APP_DOWNLOADS_LOAD) {
        strcpy(g_download_message, AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN ?
                "\345\210\240\351\231\244\350\256\260\345\275\225\345\244\261\350\264\245\343\200\202" : "Could not delete records.");
        owner->downloads_status = owner->downloads != NULL ? 2 : 3;
    } else {
        free(owner->downloads);
        owner->downloads = NULL;
        if (result->result == APP_SETTINGS_OK && result->downloads != NULL) {
            owner->downloads = (AppDownloadSnapshot *) malloc(sizeof(*owner->downloads));
            if (owner->downloads != NULL) *owner->downloads = *result->downloads;
        }
        owner->downloads_status = owner->downloads != NULL ? 2 : 3;
    }
    owner->downloads_redraw_pending = 1;
}

/* Match only a terminal record in the current typed snapshot. Never interpret
 * a client supplied SQL ID/index, filesystem path or URL command as authority. */
#ifdef _DEBUG
static void app_downloads_record_debug(const char *stage, __int64 id, int result)
{
    char message[256];
    _snprintf(message, sizeof(message) - 1,
            "download-record stage=%s id=%I64d result=%d scroll=%d,%d prepare=%d pending=%d redraw=%d\r\n",
            stage, id, result, g_scroll_x, g_scroll_y,
            AppDownloadPrepare_State(g_tab->download_prepare),
            g_tab->download_save_pending, g_tab->downloads_redraw_pending);
    message[sizeof(message) - 1] = 0;
    AppDebug_Log(message);
}
#define APP_DOWNLOAD_RECORD_LOG(stage, id, result) app_downloads_record_debug(stage, id, result)
#else
#define APP_DOWNLOAD_RECORD_LOG(stage, id, result) ((void) 0)
#endif
static int app_downloads_record_command(HWND hwnd, const char *url)
{
    const AppDownloadRecord *record;
    char action[64];
    char source[APP_URL_MAX];
    __int64 id;
    HANDLE document;
    unsigned long tab_id;
    unsigned long generation;
    int i;
    int remove;
    int chosen;
    int rc;
    int chinese;

    remove = !strncmp(url, "#app-download-delete-", 21);
    if (!remove && strncmp(url, "#app-download-retry-", 20)) return 0;
    APP_DOWNLOAD_RECORD_LOG("dispatch", 0, 0);
    if (g_download_picker_open || g_tab->download_save_pending ||
            AppDownloadPrepare_State(g_tab->download_prepare) == APP_PREPARE_CHECKING ||
            g_tab->downloads_status != 2 || g_tab->downloads == NULL ||
            g_tab->downloads_request_id || g_tab->downloads_redraw_pending) return 1;
    record = NULL;
    for (i = 0; i < g_tab->downloads->count && i < APP_DOWNLOAD_PAGE_MAX; ++i) {
        _snprintf(action, sizeof(action) - 1, remove ?
                "#app-download-delete-%I64d" : "#app-download-retry-%I64d",
                g_tab->downloads->entries[i].id);
        action[sizeof(action) - 1] = 0;
        if (!strcmp(url, action)) { record = &g_tab->downloads->entries[i]; break; }
    }
    if (record == NULL || record->id <= 0 || record->state < APP_DOWNLOAD_COMPLETE ||
            record->state > APP_DOWNLOAD_INTERRUPTED) return 1;
    id = record->id;
    if (!remove) {
        if (strlen(record->url) >= sizeof(source) ||
                (AppUrlRouter_ClassifyScheme(record->url) != APP_URL_SCHEME_HTTP &&
                AppUrlRouter_ClassifyScheme(record->url) != APP_URL_SCHEME_HTTPS)) return 1;
        strcpy(source, record->url);
        rc = PCore_NodeSetValueById(g_document, "download-url", source);
        APP_DOWNLOAD_RECORD_LOG("set-url", id, rc);
        if (rc != 0) return 1;
        rc = AppControls_ReconcileAfterFormReset(g_controls, g_document,
                g_script, g_scroll_x, g_scroll_y);
        APP_DOWNLOAD_RECORD_LOG("sync-input", id, rc);
        if (rc != 0) return 1;
        g_tab->download_save_pending = 0;
        AppDownloadPrepare_Cancel(g_tab->download_prepare);
        AppDownloadPrepare_ChangeUrl(g_tab->download_prepare, source);
        app_copy_text(g_tab->download_url, sizeof(g_tab->download_url), source);
        rc = AppDownloadPrepare_Begin(g_tab->download_prepare);
        APP_DOWNLOAD_RECORD_LOG("probe-begin", id, rc);
        if (rc == 0) {
            g_tab->download_save_generation = AppDownloadPrepare_Generation(g_tab->download_prepare);
            g_tab->download_save_pending = 1;
        }
        g_tab->downloads_redraw_pending = 1;
        SetFocus(g_page_window);
        return 1;
    }
    chinese = AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN;
    document = g_document;
    tab_id = g_app.tab_id;
    generation = g_tab->downloads_generation;
    g_download_picker_open = 1;
#ifdef _DEBUG
    if (g_downloads_ui_mode && g_downloads_ui_phase == 6) chosen = IDYES;
    else
#endif
    chosen = MessageBoxW(hwnd, chinese ?
            L"\x5220\x9664\x8fd9\x6761\x4e0b\x8f7d\x8bb0\x5f55\xff1f\x4e0d\x5220\x9664\x6587\x4ef6\x3002" :
            L"Delete this download record? Files will not be deleted.", L"Positron", MB_YESNO | MB_ICONQUESTION);
    g_download_picker_open = 0;
    if (chosen != IDYES || g_tabs_closing || g_app.tab_id != tab_id ||
            g_document != document || g_page_kind != APP_I18N_PAGE_DOWNLOADS ||
            g_tab->downloads_generation != generation || g_tab->downloads_request_id ||
            generation == ~0UL) return 1;
    ++g_tab->downloads_generation;
    rc = AppSettingsStore_DeleteDownload(g_settings_store, id, tab_id,
            g_tab->downloads_generation, &g_tab->downloads_request_id);
    if (rc != APP_SETTINGS_OK) {
        strcpy(g_download_message, chinese ? "\346\227\240\346\263\225\345\210\240\351\231\244\350\256\260\345\275\225\343\200\202" : "Cannot delete record.");
        g_tab->downloads_redraw_pending = 1;
    }
    return 1;
}

static void app_downloads_command(HWND hwnd, const char *url)
{
    OPENFILENAMEW picker;
    char canonical[APP_URL_MAX];
    WCHAR path[APP_DOWNLOAD_PATH_MAX];
    HANDLE document;
    unsigned long tab_id;
    unsigned long prepare_generation;
    const PHttpProbeResult *checked;
    WCHAR *leaf;
    char selected_name[256];
    int chinese;
    int bytes;
    int rc;
    int chosen;

    if (g_tabs_closing || g_page_kind != APP_I18N_PAGE_DOWNLOADS ||
            g_navigation_request != NULL || url == NULL) return;
    chinese = AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN;
    if (app_downloads_record_command(hwnd, url)) return;
    app_download_prepare_sync(strcmp(url, "#app-download-save") != 0);
    if (!strcmp(url, "#app-download-start")) {
        if (g_tab->download_save_pending || g_download_picker_open) return;
        if (AppDownloadPrepare_CanDownload(g_tab->download_prepare)) app_download_save_post();
        else if (AppDownloadPrepare_Result(g_tab->download_prepare) == NULL &&
                g_settings_store != NULL && g_downloads != NULL &&
                AppDownloadPrepare_Begin(g_tab->download_prepare) == 0) {
            g_tab->download_save_generation = AppDownloadPrepare_Generation(g_tab->download_prepare);
            g_tab->download_save_pending = 1;
        }
        g_tab->downloads_redraw_pending = 1;
        return;
    }
    if (!strcmp(url, "#app-download-probe-cancel")) {
        g_tab->download_save_pending = 0;
        AppDownloadPrepare_Cancel(g_tab->download_prepare);
        g_tab->downloads_redraw_pending = 1;
        return;
    }
    if (!strcmp(url, "#app-download-cancel-0") || !strcmp(url, "#app-download-cancel-1")) {
        AppDownloads_Cancel(g_downloads, url[strlen(url) - 1] == '0' ? 0 : 1);
        return;
    }
    if (!strcmp(url, "#app-download-save")) {
        if (g_tab->download_save_pending != 3) return;
        g_tab->download_save_pending = 0;
        document = g_document;
        tab_id = g_app.tab_id;
        if (!AppDownloadPrepare_CanDownload(g_tab->download_prepare)) {
            g_tab->downloads_redraw_pending = 1;
            return;
        }
        prepare_generation = AppDownloadPrepare_Generation(g_tab->download_prepare);
        checked = AppDownloadPrepare_Result(g_tab->download_prepare);
        bytes = 0;
        if (PCore_NodeValueById(document, "download-url", g_tab->download_url,
                sizeof(g_tab->download_url), &bytes) != 0 ||
                bytes <= 0 || bytes >= sizeof(g_tab->download_url) ||
                (AppUrlRouter_ClassifyScheme(g_tab->download_url) != APP_URL_SCHEME_HTTP &&
                AppUrlRouter_ClassifyScheme(g_tab->download_url) != APP_URL_SCHEME_HTTPS) ||
                AppUrlRouter_ResolveNetworkReference(NULL, g_tab->download_url,
                canonical, sizeof(canonical)) != 0) {
            strcpy(g_download_message, chinese ? "\350\257\267\350\276\223\345\205\245\346\234\211\346\225\210\347\232\204 HTTP(S) \344\270\213\350\275\275\345\234\260\345\235\200\343\200\202" :
                    "Enter a valid HTTP(S) download URL.");
            g_tab->downloads_redraw_pending = 1;
            return;
        }
        memset(&picker, 0, sizeof(picker));
        if (!MultiByteToWideChar(CP_UTF8, 0, AppDownloadPrepare_Name(g_tab->download_prepare), -1,
                path, APP_DOWNLOAD_PATH_MAX)) return;
        picker.lStructSize = sizeof(picker);
        picker.hwndOwner = hwnd;
        /* The full basename is editable, not split into Name + fixed Type.
         * No suffix filter/default extension or app-side suffix completion. */
        picker.lpstrFilter = chinese ?
                L"\x6240\x6709\x6587\x4ef6 (*.*)\0*.*\0\0" : L"All files (*.*)\0*.*\0\0";
        picker.nFilterIndex = 1;
        picker.lpstrFile = path;
        picker.nMaxFile = APP_DOWNLOAD_PATH_MAX;
        picker.lpstrDefExt = NULL;
        picker.lpstrTitle = chinese ? L"\x4e0b\x8f7d\x4fdd\x5b58\x4f4d\x7f6e" : L"Save download";
        picker.Flags = OFN_PATHMUSTEXIST;
        g_download_picker_open = 1;
#ifdef _DEBUG
        if (g_downloads_ui_mode) {
            ++g_downloads_ui_pickers;
            wcscpy(g_downloads_ui_name, path);
            wcscpy(g_downloads_ui_extension, picker.lpstrDefExt != NULL ? picker.lpstrDefExt : L"");
            wcscpy(g_downloads_ui_type, picker.lpstrFilter + wcslen(picker.lpstrFilter) + 1);
            chosen = 0; /* Only explicit Debug fixture: observe seed, cancel. */
        } else
#endif
        if (AppFilePicker_HasNativeCommDlg()) {
            chosen = GetSaveFileNameW(&picker);
        } else {
            chosen = AppFilePicker_SaveFile(hwnd,
                    g_instance != NULL ? g_instance : GetModuleHandle(NULL),
                    picker.lpstrTitle, chinese, path, APP_DOWNLOAD_PATH_MAX);
        }
        g_download_picker_open = 0;
        if (!chosen) return;
        if (g_tabs_closing || g_app.tab_id != tab_id || g_document != document ||
                g_page_kind != APP_I18N_PAGE_DOWNLOADS ||
                AppDownloadPrepare_Generation(g_tab->download_prepare) != prepare_generation ||
                !AppDownloadPrepare_CanDownload(g_tab->download_prepare)) return;
        leaf = wcsrchr(path, L'\\');
        if (leaf == NULL || !WideCharToMultiByte(CP_UTF8, 0, leaf + 1, -1,
                selected_name, sizeof(selected_name), NULL, NULL) ||
                !AppDownloadPrepare_NameValid(selected_name)) {
            AppDownloadPrepare_SetName(g_tab->download_prepare, "");
            g_tab->downloads_redraw_pending = 1;
            return;
        }
        rc = AppDownloads_Start(g_downloads, g_tab->download_url, path, checked);
        if (rc == APP_SETTINGS_OK)
            strcpy(g_download_message, chinese ? "\344\270\213\350\275\275\345\267\262\346\216\222\351\230\237\357\274\214\350\257\267\346\237\245\347\234\213\344\270\213\351\235\242\347\232\204\350\277\233\345\272\246\343\200\202" : "Download queued. Watch progress below.");
        else if (rc == APP_SETTINGS_QUEUE_FULL)
            strcpy(g_download_message, chinese ? "\345\267\262\346\234\211\344\270\244\344\270\252\344\273\273\345\212\241\357\274\214\350\257\267\347\255\211\345\276\205\346\210\226\345\217\226\346\266\210\344\270\200\344\270\252\344\273\273\345\212\241\343\200\202" : "Two tasks are already queued or running. Wait or cancel one.");
        else
            strcpy(g_download_message, chinese ? "\346\227\240\346\263\225\345\274\200\345\247\213\344\270\213\350\275\275\343\200\202\350\257\267\347\241\256\350\256\244\345\234\260\345\235\200\346\234\211\346\225\210\343\200\201\344\277\235\345\255\230\350\267\257\345\276\204\346\230\257\346\226\260\346\226\207\344\273\266\357\274\214\344\270\224\345\255\230\345\202\250\345\217\257\347\224\250\343\200\202" :
                    "Cannot start. Check the URL, choose a new file path, and ensure storage is available.");
        if (rc == APP_SETTINGS_OK) {
            AppDownloadPrepare_Cancel(g_tab->download_prepare);
            app_downloads_request(0, 0);
        }
        g_tab->downloads_redraw_pending = 1;
        return;
    }
    if (g_tab->downloads_request_id != 0) return;
    if (!strcmp(url, "#app-download-clear")) {
        document = g_document;
        tab_id = g_app.tab_id;
        g_download_picker_open = 1;
        chosen = MessageBoxW(hwnd, chinese ?
                L"\x6e05\x9664\x5df2\x7ed3\x675f\x4e0b\x8f7d\x8bb0\x5f55\xff1f\x4e0d\x5220\x9664\x6587\x4ef6\x3002" :
                L"Clear finished download records? Files will not be deleted.",
                L"Positron", MB_YESNO | MB_ICONQUESTION);
        g_download_picker_open = 0;
        if (chosen != IDYES ||
                g_tabs_closing || g_app.tab_id != tab_id || g_document != document) return;
        app_downloads_request(0, 1);
    } else if (!strcmp(url, "#app-download-older")) {
        if (g_tab->downloads == NULL || !g_tab->downloads->has_more ||
                g_tab->downloads->count == 0) return;
        app_downloads_request(g_tab->downloads->entries[g_tab->downloads->count - 1].id, 0);
    } else if (!strcmp(url, "#app-download-latest")) app_downloads_request(0, 0);
    else return;
    g_tab->downloads_redraw_pending = 1;
}

static void app_downloads_progress(HWND hwnd)
{
    char previous[512];
    char line[192];
    const AppDownloadRecord *record;
    unsigned long revision;
    int slot;
    int bytes;
    int chinese;
    int count;

    if (g_tabs_closing || g_page_kind != APP_I18N_PAGE_DOWNLOADS ||
            g_download_picker_open ||
            g_navigation_request != NULL || g_page_pointer.active ||
            GetTickCount() - g_download_progress_tick < 1000UL) return;
    g_download_progress_tick = GetTickCount();
    chinese = AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN;
    count = AppDownloads_Snapshot(g_downloads, g_download_preview);
    if (AppDownloads_LastError(g_downloads) != 0) {
        _snprintf(g_download_message, sizeof(g_download_message) - 1,
                chinese ? "\344\270\213\350\275\275\345\255\230\345\202\250\345\244\261\350\264\245\357\274\232%d\357\274\233\350\257\267\344\277\235\347\225\231\346\226\207\344\273\266\345\271\266\351\207\215\345\220\257\346\243\200\346\237\245\343\200\202" :
                "Download journal failed: %d; retain files and restart to inspect.",
                AppDownloads_LastError(g_downloads));
        g_download_message[sizeof(g_download_message) - 1] = 0;
    } else if (count != 0) {
        g_download_message[0] = 0;
        for (slot = 0; slot < APP_DOWNLOAD_TASK_MAX; ++slot) {
            record = &g_download_preview[slot];
            if (record->state < 0) continue;
            if (record->total < 0)
                _snprintf(line, sizeof(line) - 1,
                        chinese ? "\344\273\273\345\212\241 %d\357\274\232%s\357\274\214%I64d \345\255\227\350\212\202\357\274\210\346\200\273\351\207\217\346\234\252\347\237\245\357\274\211 | " :
                        "Task %d: %s, %I64d bytes (total unknown) | ",
                        slot + 1, AppDownloads_StateText(record->state, chinese), record->received);
            else _snprintf(line, sizeof(line) - 1,
                    chinese ? "\344\273\273\345\212\241 %d\357\274\232%s\357\274\214%I64d / %I64d \345\255\227\350\212\202 | " :
                    "Task %d: %s, %I64d / %I64d bytes | ",
                    slot + 1, AppDownloads_StateText(record->state, chinese), record->received, record->total);
            line[sizeof(line) - 1] = 0;
            strcat(g_download_message, line);
        }
    } else if (g_download_revision != AppDownloads_Revision(g_downloads)) {
        strcpy(g_download_message, chinese ? "\345\275\223\345\211\215\346\262\241\346\234\211\346\264\273\345\212\250\344\273\273\345\212\241\357\274\233\347\273\223\346\236\234\350\257\267\346\237\245\347\234\213\344\270\213\350\275\275\350\256\260\345\275\225\343\200\202" :
                "No active tasks; see download records for results.");
    }
    bytes = 0;
    if (PCore_NodeTextContentById(g_document, "download-progress", previous, sizeof(previous), &bytes) == 0 &&
            strcmp(previous, g_download_message) != 0 &&
            PCore_NodeSetTextContentById(g_document, "download-progress", g_download_message) == 0) {
        (void) app_relayout();
        InvalidateRect(g_page_window, NULL, TRUE);
    }
    revision = AppDownloads_Revision(g_downloads);
    if (g_download_revision != revision) {
        g_download_revision = revision;
        if (g_tab->downloads_request_id == 0)
            app_downloads_request(g_tab->downloads_before_id, 0);
    }
    if (g_tab->downloads_redraw_pending) app_downloads_redraw(hwnd);
}

#ifdef _DEBUG
static void app_downloads_ui_check(HWND hwnd)
{
    HWND child;
    HWND edit;
    WCHAR name[32];
    RECT client;
    RECT format;
    TEXTMETRICW font_metrics;
    HDC dc;
    HFONT font;
    HGDIOBJ old_font;
    char value[64];
    WCHAR wide_url[128];
    WCHAR window_text[128];
    int bytes;
    int ok;
    int check;
    int link_x;
    int link_y;
    int link_w;
    int link_h;
    char link_url[64];

    if (!g_downloads_ui_mode || g_downloads_ui_phase == 99) return;
    check = 0;
    memset(&client, 0, sizeof(client));
    memset(&format, 0, sizeof(format));
    memset(&font_metrics, 0, sizeof(font_metrics));
    if (GetTickCount() - g_downloads_ui_started > 20000UL) goto failed;
    if (g_downloads_ui_phase >= 13 && g_downloads_ui_phase <= 16) {
        check = 40 + g_downloads_ui_phase;
        if (g_tab->visits_request_id || g_tab->visits_status != 2) return;
        if (g_page_kind != APP_I18N_PAGE_HISTORY || g_script != NULL ||
                PBrowser_HistoryCount(g_history) != 1 || g_tab->visits == NULL) goto failed;
        edit = GetWindow(g_page_window, GW_CHILD);
        while (edit != NULL && (!GetClassNameW(edit, name, 32) || lstrcmpiW(name, L"EDIT")))
            edit = GetWindow(edit, GW_HWNDNEXT);
        if (edit == NULL) goto failed;
        if (g_downloads_ui_phase == 13) {
            DWORD start;
            DWORD end;
            WCHAR draft[32];
            start = end = 0;
            GetWindowTextW(edit, draft, 32);
            SendMessage(edit, EM_GETSEL, (WPARAM) &start, (LPARAM) &end);
            if (g_tab->visits->count != 0 || g_document != g_visits_ui_document ||
                    !g_tab->visits_redraw_pending || lstrcmpW(draft, L"draft-kept") ||
                    start != 2 || end != 4) goto failed;
            SetFocus(g_page_window);
            g_downloads_ui_phase = 14;
            return;
        }
        if (g_tab->visits_redraw_pending) return;
        if (g_downloads_ui_phase == 14) {
            int index;
            SetFocus(edit);
            SetWindowTextW(edit, L"missing-first");
            for (index = 0; index < g_focus_count; ++index)
                if (!strcmp(g_focus_ids[index], "visits-search")) break;
            if (index == g_focus_count || !app_focus_set(g_page_window, index) ||
                    !app_activate_focus(g_page_window)) goto failed;
            SetFocus(edit);
            SetWindowTextW(edit, L"EXAMPLE");
            SendMessage(edit, WM_KEYDOWN, VK_RETURN, 0);
            if (strcmp(g_tab->visits_query, "EXAMPLE") || !g_tab->visits_request_id) goto failed;
            g_downloads_ui_phase = 15;
            return;
        }
        if (g_downloads_ui_phase == 15) {
            WCHAR oversized[51];
            int index;
            if (g_tab->visits->count == 0 || strcmp(g_tab->visits_query, "EXAMPLE")) goto failed;
            for (index = 0; index < 50; ++index) oversized[index] = 0x4e2d;
            oversized[50] = 0;
            SetFocus(edit);
            SetWindowTextW(edit, oversized);
            SendMessage(edit, WM_KEYDOWN, VK_RETURN, 0);
            if (!g_tab->visits_search_error || g_tab->visits_request_id ||
                    strcmp(g_tab->visits_query, "EXAMPLE")) goto failed;
            if (PCore_LinkInfoById(g_document, "visits-reset", &link_x, &link_y,
                    &link_w, &link_h, link_url, sizeof(link_url)) != 0) goto failed;
            app_scroll_by(g_page_window, -g_scroll_x, link_y - g_scroll_y - g_page_height / 2);
            link_x += link_w / 2 - g_scroll_x;
            link_y += link_h / 2 - g_scroll_y;
            SendMessage(g_page_window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(link_x, link_y));
            SendMessage(g_page_window, WM_LBUTTONUP, 0, MAKELPARAM(link_x, link_y));
            if (!g_tab->visits_request_id) goto failed;
            g_downloads_ui_phase = 16;
            return;
        }
        if (g_tab->visits_query[0] || g_tab->visits_input[0] || g_tab->visits_search_error ||
                !g_tab->visits->count) goto failed;
        AppDebug_Log("visit-search-ui selftest OK enter=1 stale=isolated draft=selection_kept reset=all budget=rejected history=single\r\n");
        AppDebug_Log("downloads-ui selftest OK input=font authority=document history=single\r\n");
        g_downloads_ui_phase = 99;
        PostMessage(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (g_downloads_ui_phase >= 10 && g_downloads_ui_phase <= 12) {
        check = 30;
        if (g_page_kind != APP_I18N_PAGE_HISTORY || g_tab->visits_request_id ||
                g_tab->visits_redraw_pending || g_tab->visits_status != 2) return;
        if (g_script != NULL || PBrowser_HistoryCount(g_history) != 1 ||
                g_tab->visits == NULL) goto failed;
        if (g_downloads_ui_phase == 12) {
            int index;
            for (index = 0; index < g_tab->visits->count; ++index)
                if (g_tab->visits->entries[index].id == g_visits_ui_delete_id) goto failed;
            if (g_visits_ui_count < APP_VISITS_PAGE_MAX &&
                    g_tab->visits->count != g_visits_ui_count - 1) goto failed;
            AppDebug_Log("visit-delete-ui selftest OK cancel=retained pointer=committed history=single\r\n");
            edit = GetWindow(g_page_window, GW_CHILD);
            while (edit != NULL && (!GetClassNameW(edit, name, 32) || lstrcmpiW(name, L"EDIT")))
                edit = GetWindow(edit, GW_HWNDNEXT);
            if (edit == NULL) goto failed;
            SetFocus(edit);
            SetWindowTextW(edit, L"no-match-%_' --");
            SendMessage(edit, WM_KEYDOWN, VK_RETURN, 0);
            if (!g_tab->visits_request_id) goto failed;
            SetFocus(edit);
            SetWindowTextW(edit, L"draft-kept");
            SendMessage(edit, EM_SETSEL, 2, 4);
            g_visits_ui_document = g_document;
            g_downloads_ui_phase = 13;
            return;
        }
        if (!g_tab->visits->count) goto failed;
        g_visits_ui_count = g_tab->visits->count;
        g_visits_ui_delete_id = g_tab->visits->entries[0].id;
        if (PCore_LinkInfoById(g_document, "visit-delete-0", &link_x, &link_y,
                &link_w, &link_h, link_url, sizeof(link_url)) != 0) goto failed;
        app_scroll_by(g_page_window, -g_scroll_x, link_y - g_scroll_y - g_page_height / 2);
        link_x += link_w / 2 - g_scroll_x;
        link_y += link_h / 2 - g_scroll_y;
        if (link_x < 0 || link_x >= g_page_width || link_y < 0 || link_y >= g_page_height) goto failed;
        SendMessage(g_page_window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(link_x, link_y));
        SendMessage(g_page_window, WM_LBUTTONUP, 0, MAKELPARAM(link_x, link_y));
        if (g_tab->visits_request_id || g_tab->visits->count != g_visits_ui_count) goto failed;
        g_downloads_ui_phase = 11;
        SendMessage(g_page_window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(link_x, link_y));
        SendMessage(g_page_window, WM_LBUTTONUP, 0, MAKELPARAM(link_x, link_y));
        if (!g_tab->visits_request_id) goto failed;
        g_downloads_ui_phase = 12;
        return;
    }
    if (g_downloads_ui_phase == 1 &&
            AppDownloadPrepare_State(g_tab->download_prepare) == APP_PREPARE_CHECKING) {
        ++g_downloads_ui_ticks;
        return;
    }
    if (g_downloads_ui_phase == 3 &&
            AppDownloadPrepare_State(g_tab->download_prepare) == APP_PREPARE_CHECKING) return;
    if (g_page_kind != APP_I18N_PAGE_DOWNLOADS || g_tab->downloads_status != 2 ||
            g_tab->downloads_request_id || g_tab->downloads_redraw_pending) return;
    if (g_script != NULL || PBrowser_HistoryCount(g_history) != 1) goto failed;
    if (g_downloads_ui_phase == 8) {
        check = 20;
        if (PCore_LinkInfoById(g_document, "download-retry-0", &link_x, &link_y,
                &link_w, &link_h, link_url, sizeof(link_url)) != 0 ||
                strcmp(link_url, "#app-download-retry-88")) goto failed;
        app_scroll_by(g_page_window, -g_scroll_x, link_y - g_scroll_y - g_page_height / 2);
        link_x += link_w / 2 - g_scroll_x;
        link_y += link_h / 2 - g_scroll_y;
        if (link_x < 0 || link_x >= g_page_width || link_y < 0 || link_y >= g_page_height) goto failed;
        SendMessage(g_page_window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(link_x, link_y));
        SendMessage(g_page_window, WM_LBUTTONUP, 0, MAKELPARAM(link_x, link_y));
        check = 21;
        if (AppDownloadPrepare_State(g_tab->download_prepare) != APP_PREPARE_CHECKING ||
                g_tab->download_save_pending != 1) goto failed;
        g_downloads_ui_phase = 5;
        return;
    }
    if (g_downloads_ui_phase == 5) {
        if (g_downloads_ui_pickers < 4) return;
        if (g_downloads_ui_pickers != 4 || g_tab->download_save_pending ||
                strcmp(AppDownloadPrepare_Url(g_tab->download_prepare), g_downloads_ui_url) ||
                lstrcmpW(g_downloads_ui_name, L"file.png") ||
                AppDownloads_Snapshot(g_downloads, g_download_preview) != 0) goto failed;
        AppDownloads_DebugUiServerStop();
        g_downloads_ui_phase = 6;
        (void) app_load_page_from(hwnd, "#app-download-delete-88", APP_HISTORY_NEW, -1,
                APP_NAV_SOURCE_DOCUMENT);
        if (!g_tab->downloads_request_id) goto failed;
        g_downloads_ui_phase = 7;
        return;
    }
    if (g_downloads_ui_phase == 7) {
        if (g_tab->downloads == NULL || g_tab->downloads->count != 0 ||
                AppDownloads_Snapshot(g_downloads, g_download_preview) != 0) goto failed;
        AppDebug_Log("download-record-ui selftest OK retry=fresh_probe cancel=no_task delete=committed history=single\r\n");
        {
            unsigned long request;
            if (AppSettingsStore_AddVisit(g_settings_store, "https://example.com/visit-delete-ui",
                    "Isolated delete fixture", 1700000000, &request) != APP_SETTINGS_OK) goto failed;
        }
        g_downloads_ui_phase = 10;
        if (!app_load_page_from(hwnd, "positron://history", APP_HISTORY_REPLACE, -1,
                APP_NAV_SOURCE_MENU)) goto failed;
        return;
    }
    if (g_downloads_ui_phase == 3) {
        if (AppDownloadPrepare_Error(g_tab->download_prepare) != PHTTP_PROBE_HTTP_STATUS ||
                g_downloads_ui_pickers != 3 || g_tab->download_save_pending ||
                AppDownloads_Snapshot(g_downloads, g_download_preview) != 0) goto failed;
        AppDownloads_DebugUiServerStop();
        AppDebug_Log("download-picker-name selftest OK full=png,zip,none default_extension=none filter=all_files\r\n");
        AppDebug_Log("download-implicit-ui selftest OK automatic=once suffix=png failure=no_picker cancel=no_task stale=rejected\r\n");
        AppDebug_Log("download-prepare-ui selftest OK async=responsive name=validated input=invalidated history=single\r\n");
        if (!AppDownloads_DebugUiServer(g_downloads_ui_url, sizeof(g_downloads_ui_url), 200)) goto failed;
        /* Isolated typed snapshot; no user DB row or file is manufactured.
         * A missing-ID delete must still COMMIT and invalidate this cache. */
        memset(g_tab->downloads, 0, sizeof(*g_tab->downloads));
        g_tab->downloads->count = 1;
        g_tab->downloads->entries[0].id = 88;
        g_tab->downloads->entries[0].state = APP_DOWNLOAD_FAILED;
        strcpy(g_tab->downloads->entries[0].url, g_downloads_ui_url);
        g_downloads_ui_phase = 8;
        (void) app_load_page_from(hwnd, "#app-download-retry-89", APP_HISTORY_NEW, -1,
                APP_NAV_SOURCE_DOCUMENT);
        if (g_tab->download_save_pending) goto failed;
        g_tab->downloads_redraw_pending = 1;
        return;
    }
    if (g_downloads_ui_phase == 0) {
        check = 1;
        edit = NULL;
        for (child = GetWindow(g_page_window, GW_CHILD); child != NULL;
                child = GetWindow(child, GW_HWNDNEXT))
            if (GetClassNameW(child, name, 32) && !lstrcmpiW(name, L"EDIT")) edit = child;
        if (edit == NULL || !GetClientRect(edit, &client)) goto failed;
        check = 2;
        memset(&format, 0, sizeof(format));
        SendMessage(edit, EM_GETRECT, 0, (LPARAM) &format);
        dc = GetDC(edit);
        if (dc == NULL) goto failed;
        font = (HFONT) SendMessage(edit, WM_GETFONT, 0, 0);
        old_font = SelectObject(dc, font != NULL ? font : GetStockObject(SYSTEM_FONT));
        memset(&font_metrics, 0, sizeof(font_metrics));
        ok = GetTextMetricsW(dc, &font_metrics);
        SelectObject(dc, old_font);
        ReleaseDC(edit, dc);
        if (!ok || font_metrics.tmHeight <= 0 || format.top < 0 ||
                format.bottom > client.bottom || format.bottom - format.top < font_metrics.tmHeight)
            goto failed;
        check = 3;
        SetFocus(edit);
        SetWindowTextW(edit, L"positron://quit");
        SetFocus(g_page_window);
        bytes = 0;
        if (PCore_NodeValueById(g_document, "download-url", value, sizeof(value), &bytes) != 0 ||
                strcmp(value, "positron://quit")) goto failed;
        check = 4;
        (void) app_load_page_from(hwnd, "#app-download-start", APP_HISTORY_NEW, -1,
                APP_NAV_SOURCE_DOCUMENT);
        if (AppDownloadPrepare_Error(g_tab->download_prepare) != PHTTP_STREAM_ARGUMENT ||
                AppDownloadPrepare_CanDownload(g_tab->download_prepare)) goto failed;
        check = 5;
        (void) app_load_page_from(hwnd, "#app-download-start", APP_HISTORY_NEW, -1,
                APP_NAV_SOURCE_DOCUMENT);
        if (g_tabs_closing || g_navigation_request != NULL ||
                PBrowser_HistoryCount(g_history) != 1) goto failed;
        if (!AppDownloads_DebugUiServer(g_downloads_ui_url, sizeof(g_downloads_ui_url), 200) ||
                !MultiByteToWideChar(CP_UTF8, 0, g_downloads_ui_url, -1, wide_url, 128)) goto failed;
        SetWindowTextW(edit, wide_url);
        (void) app_load_page_from(hwnd, "#app-download-start", APP_HISTORY_NEW, -1,
                APP_NAV_SOURCE_DOCUMENT);
        (void) app_load_page_from(hwnd, "#app-download-start", APP_HISTORY_NEW, -1,
                APP_NAV_SOURCE_DOCUMENT);
        g_downloads_ui_phase = 1;
        return;
    }
    if (g_downloads_ui_pickers == 0 ||
            (g_downloads_ui_phase == 2 && g_downloads_ui_pickers < 2) ||
            (g_downloads_ui_phase == 4 && g_downloads_ui_pickers < 3)) return;
    if (g_downloads_ui_phase == 2) {
        if (g_downloads_ui_pickers != 2 || lstrcmpW(g_downloads_ui_name, L"manual.zip") ||
                g_downloads_ui_extension[0] != 0 ||
                lstrcmpW(g_downloads_ui_type, L"*.*")) goto failed;
        if (PCore_NodeSetValueById(g_document, "download-name", "README") != 0) goto failed;
        (void) app_load_page_from(hwnd, "#app-download-start", APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT);
        g_downloads_ui_phase = 4;
        return;
    }
    if (g_downloads_ui_phase == 4) {
        if (g_downloads_ui_pickers != 3 || lstrcmpW(g_downloads_ui_name, L"README") ||
                g_downloads_ui_extension[0] != 0 || lstrcmpW(g_downloads_ui_type, L"*.*")) goto failed;
        if (!MultiByteToWideChar(CP_UTF8, 0, g_downloads_ui_url, -1, wide_url, 128)) goto failed;
        edit = NULL;
        for (child = GetWindow(g_page_window, GW_CHILD); child != NULL; child = GetWindow(child, GW_HWNDNEXT))
            if (GetClassNameW(child, name, 32) && !lstrcmpiW(name, L"EDIT") &&
                    GetWindowTextW(child, window_text, 128) && !lstrcmpW(window_text, wide_url)) edit = child;
        if (edit == NULL) goto failed;
        SetWindowTextW(edit, L"https://example.invalid/changed");
        SetWindowTextW(edit, wide_url);
        if (AppDownloadPrepare_CanDownload(g_tab->download_prepare)) goto failed;
        SendMessage(hwnd, APP_WM_DOWNLOAD_SAVE, g_app.tab_id,
                (LPARAM) g_tab->download_save_generation);
        if (g_downloads_ui_pickers != 3) goto failed;
        AppDownloads_DebugUiServerStop();
        if (!AppDownloads_DebugUiServer(g_downloads_ui_url, sizeof(g_downloads_ui_url), 404) ||
                !MultiByteToWideChar(CP_UTF8, 0, g_downloads_ui_url, -1, wide_url, 128)) goto failed;
        SetWindowTextW(edit, wide_url);
        (void) app_load_page_from(hwnd, "#app-download-start", APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT);
        g_downloads_ui_phase = 3;
        return;
    }
    if (g_downloads_ui_pickers != 1 || lstrcmpW(g_downloads_ui_name, L"file.png") ||
            g_downloads_ui_extension[0] != 0 ||
            lstrcmpW(g_downloads_ui_type, L"*.*") ||
            !AppDownloadPrepare_CanDownload(g_tab->download_prepare) || g_downloads_ui_ticks == 0 ||
            PCore_NodeValueById(g_document, "download-name", value, sizeof(value), NULL) != 0 ||
            strcmp(value, "file.png") ||
            PCore_NodeSetValueById(g_document, "download-name", "CON.txt") != 0) goto failed;
    check = 6;
    edit = NULL;
    for (child = GetWindow(g_page_window, GW_CHILD); child != NULL; child = GetWindow(child, GW_HWNDNEXT))
        if (GetClassNameW(child, name, 32) && !lstrcmpiW(name, L"EDIT") &&
                GetWindowTextW(child, window_text, 128) && !lstrcmpW(window_text, L"file.png")) edit = child;
    if (edit == NULL || !GetClientRect(edit, &client)) goto failed;
    SendMessage(edit, EM_GETRECT, 0, (LPARAM) &format);
    dc = GetDC(edit);
    if (dc == NULL) goto failed;
    font = (HFONT) SendMessage(edit, WM_GETFONT, 0, 0);
    old_font = SelectObject(dc, font != NULL ? font : GetStockObject(SYSTEM_FONT));
    ok = GetTextMetricsW(dc, &font_metrics);
    SelectObject(dc, old_font);
    ReleaseDC(edit, dc);
    if (!ok || format.top < 0 || format.bottom > client.bottom ||
            format.bottom - format.top < font_metrics.tmHeight) goto failed;
    check = 7;
    app_download_prepare_sync(1);
    if (AppDownloadPrepare_CanDownload(g_tab->download_prepare)) goto failed;
    (void) app_load_page_from(hwnd, "#app-download-start", APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT);
    if (PCore_NodeSetValueById(g_document, "download-name", "manual.zip") != 0) goto failed;
    (void) app_load_page_from(hwnd, "#app-download-start", APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT);
    if (!AppDownloadPrepare_CanDownload(g_tab->download_prepare)) goto failed;
    g_downloads_ui_phase = 2;
    return;
failed:
    {
        char diagnostic[192];
        _snprintf(diagnostic, sizeof(diagnostic) - 1,
                "download-prepare-ui detail phase=%d check=%d state=%d error=%d client=%d format=%d font=%d\r\n",
                g_downloads_ui_phase, check, AppDownloadPrepare_State(g_tab->download_prepare),
                AppDownloadPrepare_Error(g_tab->download_prepare), client.bottom, format.bottom - format.top,
                font_metrics.tmHeight);
        diagnostic[sizeof(diagnostic) - 1] = 0;
        AppDebug_Log(diagnostic);
    }
    AppDownloads_DebugUiServerStop();
    AppDebug_Log("downloads-ui selftest FAILED\r\n");
    g_downloads_ui_phase = 99;
    PostMessage(hwnd, WM_CLOSE, 0, 0);
}
#endif

static void app_settings_tick(HWND hwnd)
{
    AppSettingsResult result;
    int i;
    int count;
    int bootstrapping;

    app_download_prepare_tick();
    if (g_settings_store == NULL) return;
    if (g_uninstall.thread && WaitForSingleObject(g_uninstall.thread,0)==WAIT_OBJECT_0) {
        CloseHandle(g_uninstall.thread);
        g_uninstall.thread=NULL;
        if (!g_tabs_closing) {
            if (g_page_kind==APP_I18N_PAGE_APPS && !g_navigation_request)
                (void)app_load_local_page(hwnd,"positron://apps",APP_HISTORY_REFRESH,-1);
            if (g_uninstall.result!=PRUNTIME_OK)
                app_show_error(g_uninstall.result==PRUNTIME_BUSY ? APP_TEXT_UNINSTALL_BUSY :
                        g_uninstall.result==PRUNTIME_UNRESOLVED ? APP_TEXT_UNINSTALL_UNKNOWN :
                        APP_TEXT_UNINSTALL_FAILED);
        }
    }
    if (g_reclaim.thread && WaitForSingleObject(g_reclaim.thread,0)==WAIT_OBJECT_0) {
        CloseHandle(g_reclaim.thread);
        g_reclaim.thread=NULL;
        if (!g_tabs_closing) {
            WCHAR format[256],message[320];
            if (g_page_kind==APP_I18N_PAGE_APPS && !g_navigation_request)
                (void)app_load_local_page(hwnd,"positron://apps",APP_HISTORY_REFRESH,-1);
            if (g_reclaim.result==PRUNTIME_BUSY) {
                app_show_error(APP_TEXT_RECLAIM_BUSY);
            } else if (g_reclaim.result!=PRUNTIME_OK && g_reclaim.result!=PRUNTIME_CANCELLED) {
                app_show_error(APP_TEXT_RECLAIM_FAILED);
            } else if (g_reclaim.result==PRUNTIME_OK) {
                if (g_reclaim.summary.skipped>0) {
                    if (AppI18n_LoadString(APP_TEXT_RECLAIM_PARTIAL,format,256)) {
                        _snwprintf(message,319,format,g_reclaim.summary.reclaimed,
                                g_reclaim.summary.skipped);
                        message[319]=0;
                        MessageBoxW(g_window,message,L"Positron",MB_OK|MB_ICONINFORMATION);
                    }
                } else if (g_reclaim.summary.reclaimed>0) {
                    if (AppI18n_LoadString(APP_TEXT_RECLAIM_DONE,format,256)) {
                        unsigned long kb;
                        kb=(g_reclaim.summary.reclaimed_bytes+1023UL)/1024UL;
                        _snwprintf(message,319,format,g_reclaim.summary.reclaimed,kb);
                        message[319]=0;
                        MessageBoxW(g_window,message,L"Positron",MB_OK|MB_ICONINFORMATION);
                    }
                } else if (AppI18n_LoadString(APP_TEXT_RECLAIM_NONE,message,320)) {
                    MessageBoxW(g_window,message,L"Positron",MB_OK|MB_ICONINFORMATION);
                }
            }
        }
    }
    AppDownloads_Tick(g_downloads);
    bootstrapping = g_settings_bootstrapping;
    for (count = 0; count < APP_SETTINGS_QUEUE_MAX; ++count) {
        if (AppSettingsStore_Poll(g_settings_store, &result) != APP_SETTINGS_OK)
            break;
        if (result.request_id == 1) g_settings_bootstrapping = 0;
        if (result.result == APP_SETTINGS_OK &&
                (result.operation == APP_SETTINGS_LOAD || result.operation == APP_SETTINGS_SAVE)) {
            g_settings_start_page = result.start_page;
            g_settings_values = result.values;
            g_settings_ready = 1;
            app_apply_sip_preferences();
            app_instance_apply_policy(&g_instance_guard,
                    g_settings_values.allow_multi_instance,
                    g_settings_bootstrapping ? 0 : 1);
            for (i = APP_SETTINGS_START_NEWTAB; i <= APP_SETTINGS_START_CONTROLS; ++i)
                if (!strcmp(result.values.startup_url,
                        AppSettingsStore_StartPageUrl((AppSettingsStartPage) i)))
                    g_settings_start_page = (AppSettingsStartPage) i;
        } else if (result.request_id == 1) {
            app_instance_apply_policy(&g_instance_guard, 0, 1);
        }
        app_visits_result(hwnd, &result);
        app_downloads_result(&result);
        if (result.operation==APP_INSTALLED_LIST) {
            for (i=0;i<APP_TAB_MAX;++i) {
                AppTab *tab;
                tab=&g_tabs[i];
                if (!tab->used || tab->closing || tab->host.tab_id!=result.tab_id ||
                        tab->installed_request!=result.request_id) continue;
                tab->installed_request=0;
                tab->installed_loaded=result.result==APP_SETTINGS_OK;
                if (tab->installed_loaded) tab->installed=result.installed;
                if (tab==g_tab && g_page_kind==APP_I18N_PAGE_APPS && !g_tabs_closing) {
                    g_apps_redrawing=1;
                    (void)app_load_local_page(hwnd,"positron://apps",APP_HISTORY_REFRESH,-1);
                    g_apps_redrawing=0;
                }
                break;
            }
        }
#ifdef _DEBUG
        if (g_settings_live_mode && result.operation == APP_SETTINGS_SAVE &&
                result.result == APP_SETTINGS_OK)
            g_settings_live_write_ok = 1;
        {
            char message[256];
            _snprintf(message, sizeof(message) - 1,
                    "positron settings-result request=%lu op=%d result=%d "
                    "db=%d page=%d tab=%lu gen=%lu err=%.80s\r\n",
                    result.request_id, result.operation, result.result,
                    result.db_result, result.start_page,
                    result.tab_id, result.generation,
                    result.error.message);
            message[sizeof(message) - 1] = '\0';
            AppDebug_Log(message);
        }
#endif
        for (i = 0; i < APP_TAB_MAX; ++i) {
            if (g_tabs[i].used && !g_tabs[i].closing)
                AppScript_SettingsResult(g_tabs[i].host.script, &result);
        }
        if (result.request_id == 1 && result.result != APP_SETTINGS_OK &&
                !g_tabs_closing && g_navigation_request == NULL)
            app_set_status(APP_TEXT_STATUS_STORAGE_UNAVAILABLE);
        if (result.operation == APP_VISITS_ADD && result.result != APP_SETTINGS_OK &&
                !g_tabs_closing)
            app_set_status(APP_TEXT_STATUS_STORAGE_UNAVAILABLE);
        AppSettingsResult_Release(&result);
    }
    if (g_tabs_closing) {
        if (g_reclaim.thread) { InterlockedExchange(&g_reclaim.cancel, 1); return; }
        if (g_uninstall.thread) return;
        /* Runtime's synchronous registration providers still need the main
         * DB owner during cancellation/close. Revoke UI aliases and join it
         * before draining and destroying that database service. */
        for (i=0;i<APP_TAB_MAX;++i) {
            if (g_tabs[i].host.navigation_request || g_tabs[i].host.retired_navigation) return;
            AppScript_RevokeRuntime(g_tabs[i].host.script);
        }
        AppRuntimeApp_RequestClose(g_runtime_app);
        if (AppRuntimeApp_TryDestroy(&g_runtime_app)!=0) return;
        for (i = 0; i < APP_TAB_MAX; ++i)
            if (AppDownloadPrepare_TryDestroy(&g_tabs[i].download_prepare) != 0) return;
        AppDownloads_Tick(g_downloads);
        if (AppDownloads_TryDestroy(&g_downloads) != APP_SETTINGS_OK) return;
        (void) AppSettingsStore_RequestClose(g_settings_store);
        if (AppSettingsStore_TryDestroy(&g_settings_store) == APP_SETTINGS_OK) {
#ifdef _DEBUG
            if (g_settings_live_mode == 3)
                app_settings_live_finish(hwnd, g_settings_live_write_ok &&
                        g_settings_start_page == APP_SETTINGS_START_NEWTAB &&
                        PBrowser_HistoryCount(g_history) == 1);
#endif
            KillTimer(hwnd, APP_SETTINGS_TIMER_ID);
            app_tabs_finish_close();
        }
        return;
    }
    if (bootstrapping) {
        /* Keep the shell's UI/close message loop alive while the DB owner
         * reads. Never show a default page or mix locale resources first. */
        if (GetTickCount() - g_settings_bootstrap_started >= 2000UL)
            g_settings_bootstrapping = 0;
        return;
    }
    if (g_standalone_mode && !g_settings_bootstrapping && !g_tabs_closing &&
            !g_reclaim.thread && !g_uninstall.thread) {
        KillTimer(hwnd, APP_SETTINGS_TIMER_ID);
        return;
    }
    (void) AppScript_SettingsStep(g_script);
    if (g_tab->visits_redraw_pending) app_visits_redraw(hwnd);
    app_downloads_progress(hwnd);
#ifdef _DEBUG
    app_settings_live_step(hwnd);
    app_downloads_ui_check(hwnd);
#endif
}

static int app_navigation_retired_count(void)
{
    AppNavigationRequest *request;
    int count;
    int slot;

    count = 0;
    if (g_tabs_enabled) {
        for (slot = 0; slot < APP_TAB_MAX; slot++) {
            for (request = g_tabs[slot].host.retired_navigation; request != NULL;
                    request = request->retired_next) count++;
        }
        return count;
    }
    for (request = g_retired_navigation; request != NULL;
            request = request->retired_next) {
        count++;
    }
    return count;
}

static int app_navigation_is_cancelled(AppNavigationRequest *request)
{
    PBrowserNavigationCandidateInfo info;

    if (request == NULL || request->candidate == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (PBrowser_NavigationCandidateGetInfo(request->candidate,
            request->generation, &info) != PBROWSER_OK) {
        return 1;
    }
    return (info.cancel_requested || info.retired) ? 1 : 0;
}

static int app_navigation_can_apply(AppNavigationRequest *request)
{
    if (request == NULL || request->candidate == NULL ||
            request->resource_transaction == NULL) {
        return 0;
    }
    return PBrowser_NavigationCandidateCanApply(request->candidate,
            (unsigned long) g_navigation_generation) == 1;
}

static int app_navigation_commit_ready(AppNavigationRequest *request)
{
    PBrowserNavigationCommitInfo info;

    if (!app_navigation_can_apply(request)) {
        return 0;
    }
    if (PBrowser_NavigationResourceCommitGate(
            request->resource_transaction) != PBROWSER_OK) {
        return 0;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (PBrowser_NavigationCommitGetInfo(request->candidate,
            request->resource_transaction,
            (unsigned long) g_navigation_generation, &info) != PBROWSER_OK) {
        return 0;
    }
    return info.decision == PBROWSER_NAVIGATION_COMMIT_READY &&
            info.can_commit;
}

#ifdef _DEBUG
static const char *app_navigation_debug_stage(int stage)
{
    switch (stage) {
    case APP_NAV_COMMIT_SCRIPTS:
        return "scripts";
    case APP_NAV_COMMIT_SCRIPT_INIT:
        return "script-init";
    case APP_NAV_COMMIT_SCRIPT_EXECUTE:
        return "script-execute";
    case APP_NAV_COMMIT_STYLE:
        return "style";
    case APP_NAV_COMMIT_IMAGES:
        return "images";
    case APP_NAV_COMMIT_LAYOUT:
        return "layout";
    default:
        return "none";
    }
}

static void app_navigation_debug_log_url(const char *event,
        const char *url, const char *detail)
{
    char message[768];

    _snprintf(message, sizeof(message) - 1,
            "positron nav event=%s requested=%.*s visible=%.*s detail=%s\r\n",
            event != NULL ? event : "unknown",
            240, url != NULL ? url : "",
            240, g_current_url,
            detail != NULL ? detail : "");
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

static void app_navigation_debug_log_request(AppNavigationRequest *request,
        const char *event, const char *detail)
{
    char message[1024];

    if (request == NULL) {
        return;
    }
    _snprintf(message, sizeof(message) - 1,
            "positron nav event=%s gen=%lu requested=%.*s visible=%.*s "
            "stage=%s worker=%d status=%d failure=%d current=%d detail=%s\r\n",
            event != NULL ? event : "unknown", request->generation,
            240, request->url, 240, g_current_url,
            app_navigation_debug_stage(request->commit_stage),
            request->worker_succeeded, request->worker_status_code,
            request->worker_failure_class,
            request == g_navigation_request ? 1 : 0,
            detail != NULL ? detail : "");
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

static void app_navigation_debug_log_script_count(
        AppNavigationRequest *request, int count)
{
    char message[768];

    if (request == NULL) {
        return;
    }
    _snprintf(message, sizeof(message) - 1,
            "positron script-scan gen=%lu page=%.*s count=%d\r\n",
            request->generation, 600, request->url, count);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

static void app_navigation_image_resource_counts(
        AppNavigationRequest *request, int *out_queued, int *out_ready,
        int *out_failed, int *out_pending)
{
    AppNavigationResource *resource;
    PBrowserNavigationResourceInfo info;

    if (out_queued != NULL) { *out_queued = 0; }
    if (out_ready != NULL) { *out_ready = 0; }
    if (out_failed != NULL) { *out_failed = 0; }
    if (out_pending != NULL) { *out_pending = 0; }
    if (request == NULL) {
        return;
    }
    for (resource = request->resources; resource != NULL;
            resource = resource->next) {
        if (AppResources_GetInfo(request, resource, &info) != 0 ||
                (info.role_mask & PBROWSER_NAVIGATION_RESOURCE_ROLE_IMAGE) ==
                0) {
            continue;
        }
        if (out_queued != NULL) { (*out_queued)++; }
        if (info.state == PBROWSER_NAVIGATION_RESOURCE_READY) {
            if (out_ready != NULL) { (*out_ready)++; }
        } else if (info.state == PBROWSER_NAVIGATION_RESOURCE_FAILED) {
            if (out_failed != NULL) { (*out_failed)++; }
        } else if (info.state == PBROWSER_NAVIGATION_RESOURCE_PENDING) {
            if (out_pending != NULL) { (*out_pending)++; }
        }
    }
}

/* Keep the EXE-only resource transaction diagnosable without changing the
 * public ABI or making telemetry part of the visible WM6 UI. The image scan
 * counters come from Core; the resource counters come from Browser; the box
 * and SVG counters are the closest public boundary for decoded/layout work. */
static void app_navigation_trace_image_state(AppNavigationRequest *request)
{
    PBrowserNavigationResourceStats resource_stats;
    PCoreBoxStats box_stats;
    PCoreImageDecodeStats image_stats;
    char message[640];
    int queued;
    int ready;
    int failed;
    int pending;
    int resource_ok;
    int box_ok;
    int image_ok;

    if (request == NULL) {
        return;
    }
    queued = 0;
    ready = 0;
    failed = 0;
    pending = 0;
    app_navigation_image_resource_counts(request, &queued, &ready,
            &failed, &pending);
    memset(&resource_stats, 0, sizeof(resource_stats));
    resource_stats.size = sizeof(resource_stats);
    resource_ok = request->resource_transaction != NULL &&
            PBrowser_NavigationResourceGetStats(
            request->resource_transaction, &resource_stats) == PBROWSER_OK;
    memset(&box_stats, 0, sizeof(box_stats));
    box_ok = request->document_candidate != NULL &&
            PCore_GetBoxStats(request->document_candidate, &box_stats) == 0;
    memset(&image_stats, 0, sizeof(image_stats));
    image_ok = request->document_candidate != NULL &&
            PCore_GetImageDecodeStats(request->document_candidate,
            &image_stats) == 0;
    _snprintf(message, sizeof(message) - 1,
            "positron image-state gen=%lu url=%.*s "
            "scan=%d/%d resources=%d/%d/%d/%d "
            "browser=%d/%d/%d box=%d/%u/%u/%u svg=%d/%u\r\n",
            request->generation, 240, request->url,
            request->image_scan_found,
            request->image_scan_fetched, queued, ready, failed, pending,
            resource_ok ? resource_stats.resources_ready : -1,
            resource_ok ? resource_stats.resources_fetched : -1,
            resource_ok ? resource_stats.resource_fallback_images : -1,
            box_ok ? 1 : 0,
            box_ok ? box_stats.image_calls : 0,
            box_ok ? box_stats.image_reuses : 0,
            box_ok ? box_stats.image_markup_first : 0,
            image_ok ? 1 : 0, image_ok ? image_stats.svg_creates : 0);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}

/* Keep the final application's Core form snapshot diagnosable without
 * changing the public ABI or treating a test-host fixture as product state.
 * Ordinary HTML buttons are Core-painted, so their presence and geometry are
 * the boundary needed to distinguish a missing visual box from an input that
 * never reached the page window. */
static void app_navigation_trace_controls(AppNavigationRequest *request)
{
    unsigned int index;
    unsigned int form_count;
    unsigned int button_count;
    int x;
    int y;
    int width;
    int height;
    int kind;
    int first_x;
    int first_y;
    int first_width;
    int first_height;
    int first_kind;
    int first_found;
    char message[384];

    if (request == NULL || request->document_candidate == NULL) {
        return;
    }
    form_count = 0;
    button_count = 0;
    first_x = 0;
    first_y = 0;
    first_width = 0;
    first_height = 0;
    first_kind = 0;
    first_found = 0;
    for (index = 0; index < 64; index++) {
        if (PCore_FormControlInfo(request->document_candidate, index, &x, &y,
                &width, &height, &kind, NULL, NULL) != 0) {
            break;
        }
        form_count++;
        if (kind >= 7 && kind <= 9) {
            button_count++;
            if (!first_found) {
                first_x = x;
                first_y = y;
                first_width = width;
                first_height = height;
                first_kind = kind;
                first_found = 1;
            }
        }
    }
    _snprintf(message, sizeof(message) - 1,
            "positron controls gen=%lu forms=%u buttons=%u first=%d,%d,%dx%d/k%d\r\n",
            request->generation, form_count, button_count, first_x, first_y,
            first_width, first_height, first_kind);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}
#endif

static void app_navigation_request_destroy(AppNavigationRequest *request)
{
    if (request == NULL) {
        return;
    }
    if (request->script_timer_id != 0) {
        KillTimer(request->hwnd, request->script_timer_id);
        request->script_timer_id = 0;
    }
    if (request->worker_thread != NULL) {
        WaitForSingleObject(request->worker_thread, INFINITE);
        CloseHandle(request->worker_thread);
        request->worker_thread = NULL;
    }
    if (request->script_candidate != NULL) {
        AppScript_Destroy(request->script_candidate);
        request->script_candidate = NULL;
    }
    if (request->document_candidate != NULL) {
        PCore_FreeDocument(request->document_candidate);
        request->document_candidate = NULL;
    }
    if (request->stylesheet_candidate != NULL) {
        PCore_FreeStylesheet(request->stylesheet_candidate);
        request->stylesheet_candidate = NULL;
    }
    AppResources_DestroyRequest(request);
    if (request->resource_transaction != NULL) {
        PBrowser_NavigationResourceDestroy(request->resource_transaction);
        request->resource_transaction = NULL;
    }
    if (request->candidate != NULL) {
        PBrowser_NavigationCandidateDestroy(request->candidate);
        request->candidate = NULL;
    }
    free(request->body);
    request->body = NULL;
    request->body_bytes = 0;
    free(request);
}

static int app_navigation_cancel_active(void)
{
    AppNavigationRequest *request;

    request = g_navigation_request;
    if (request == NULL) {
        return 0;
    }
    if (request->worker_thread != NULL &&
            app_navigation_retired_count() >= APP_NAV_MAX_RETIRED) {
        return 1;
    }
    (void) PBrowser_NavigationCandidateRequestCancel(request->candidate);
    (void) PBrowser_NavigationCandidateRetire(request->candidate);
    /* Retired resource workers may outlive this UI dispatch. Revoke the
     * candidate bridge now; its committed predecessor remains usable. */
    AppScript_RevokeRuntime(request->script_candidate);
    if (request->worker_thread == NULL) {
        /* A UI-stepped candidate has no outstanding worker completion.
         * Cancel its private bootstrap at idle and destroy immediately. */
        g_navigation_request = NULL;
        KillTimer(g_window, APP_LOADING_TIMER_ID);
        app_navigation_request_destroy(request);
        return 0;
    }
    request->retired_next = g_retired_navigation;
    g_retired_navigation = request;
    g_navigation_request = NULL;
    KillTimer(g_window, APP_LOADING_TIMER_ID);
    return 0;
}

static void app_stop_navigation(void)
{
    AppNavigationRequest *request;
    char committed_url[APP_HOST_URL_MAX];
    WCHAR committed_caption[APP_HOST_TITLE_MAX];
    int has_snapshot;

    request = g_navigation_request;
    if (request == NULL || g_navigation_closing) {
        return;
    }
    has_snapshot = request->ui_snapshot_valid;
    committed_url[0] = '\0';
    committed_caption[0] = L'\0';
    if (has_snapshot) {
        app_copy_text(committed_url, sizeof(committed_url),
                request->committed_url);
        wcsncpy(committed_caption, request->committed_caption,
                APP_HOST_TITLE_MAX - 1);
        committed_caption[APP_HOST_TITLE_MAX - 1] = L'\0';
    }
    if (app_navigation_cancel_active() != 0) {
        return;
    }
    if (has_snapshot) {
        app_set_address(committed_url);
        if (g_window != NULL) {
            SetWindowTextW(g_window, committed_caption);
        }
    } else {
        app_set_address(g_current_url);
        app_restore_page_status();
    }
    app_address_refresh();
    app_tabs_update_menu();
}

static void app_navigation_cancel_all(void)
{
    AppNavigationRequest *request;
    AppNavigationRequest *next;
    AppNavigationRequest *previous;

    if (g_navigation_request != NULL) {
        (void) PBrowser_NavigationCandidateRequestCancel(
                g_navigation_request->candidate);
        (void) PBrowser_NavigationCandidateRetire(
                g_navigation_request->candidate);
        AppScript_RevokeRuntime(g_navigation_request->script_candidate);
        g_navigation_request->retired_next = g_retired_navigation;
        g_retired_navigation = g_navigation_request;
        g_navigation_request = NULL;
    }
    previous = NULL;
    for (request = g_retired_navigation; request != NULL; request = next) {
        next = request->retired_next;
        (void) PBrowser_NavigationCandidateRequestCancel(
                request->candidate);
        (void) PBrowser_NavigationCandidateRetire(request->candidate);
        AppScript_RevokeRuntime(request->script_candidate);
        if (request->worker_thread == NULL) {
            if (previous == NULL) g_retired_navigation = next;
            else previous->retired_next = next;
            app_navigation_request_destroy(request);
        } else {
            previous = request;
        }
    }
}

static int app_navigation_resource_fail(AppNavigationRequest *request,
        int index, int failure_class)
{
    if (request == NULL || request->resource_transaction == NULL ||
            index < 0) {
        return 1;
    }
    return PBrowser_NavigationResourceFail(request->resource_transaction,
            index, failure_class) == PBROWSER_OK ? 0 : 1;
}

/* HTTP invokes this synchronously on the worker. No HWND operation or
 * posted request pointer: only its own atomic presentation field changes. */
static void app_navigation_http_progress(const PHttpObserverEvent *event,
        void *pw)
{
    AppNavigationRequest *request;
    AppLoadingPhase phase;

    request = (AppNavigationRequest *) pw;
    if (request != NULL && request->worker_stage == APP_NAV_WORK_DOCUMENT &&
            AppLoading_FromHttp(event, &phase)) {
        InterlockedExchange(&request->loading_phase, (LONG) phase);
    }
}

static int app_navigation_fetch_resource(AppNavigationRequest *request,
        int index, const char *reference)
{
    PBrowserNavigationResourceInfo info;
    PHttpResponse *response;
    PHttpObserver observer;
    PHttpCookieContext cookie_ctx;
    int retry;
    int transport_failure;
    int is_main_request;
    int retry_allowed;
    char content_type_header[APP_HOST_CONTENT_TYPE_MAX + 32];
    char final_url[PHTTP_URL_MAX];
    char resolved_url[PHTTP_URL_MAX];
    const char *fetch_url;
    const char *headers[2];

    if (request == NULL || request->resource_transaction == NULL ||
            reference == NULL) {
        return 1;
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (PBrowser_NavigationResourceGet(request->resource_transaction, index,
            &info) != PBROWSER_OK) {
        return 1;
    }
    if (info.state != PBROWSER_NAVIGATION_RESOURCE_PENDING ||
            info.attempted) {
        return 0;
    }
    if (request->runtime_app != NULL) {
        PRuntimeResourceReference resolved;
        unsigned int bytes;
        void *data;
        int rc;
        int failure;

        if (app_navigation_is_cancelled(request)) return 1;
        if (PBrowser_NavigationResourceBeginAttempt(request->resource_transaction,
                index) != PBROWSER_OK) return 1;
        data = NULL;
        resolved.size = sizeof(resolved);
        resolved.version = PRUNTIME_VERSION;
        bytes = 0;
        rc = AppRuntimeApp_ReadAlloc(request->runtime_app,
                request->url, reference, PBROWSER_NAVIGATION_RESOURCE_BYTES_MAX,
                &data, &bytes, &resolved);
        if (app_navigation_is_cancelled(request)) {
            free(data);
            (void) PBrowser_NavigationResourceCancelAll(request->resource_transaction);
            return 1;
        }
        if (rc == PRUNTIME_OK &&
                AppResources_SetEffectiveUrl(request, index, resolved.url) == 0 &&
                PBrowser_NavigationResourceSetDataEx(request->resource_transaction,
                index, (const char *) data, (int) bytes) == PBROWSER_OK) {
            request->worker_status_code = 0; /* No fabricated HTTP response. */
            free(data);
            return 0;
        }
        failure = rc == PRUNTIME_LIMIT ? PBROWSER_NAVIGATION_FAILURE_BUDGET :
                (rc == PRUNTIME_MEMORY ? PBROWSER_NAVIGATION_FAILURE_MEMORY :
                PBROWSER_NAVIGATION_FAILURE_RESOLVE);
        request->worker_failure_class = failure;
        (void) app_navigation_resource_fail(request, index, failure);
        free(data);
        return 0;
    }
    /* PCore_FetchImageResources reports the selected image source directly;
     * unlike script/style discovery it has no resolver callback parameter.
     * TEST13 resolves that source against the document's effective URL before
     * calling HTTP. Do the same in the EXE so `/img/logo.svg` does not reach
     * PHttp_GetUrlEx as an origin-less URL. */
    resolved_url[0] = '\0';
    if (AppResources_Resolve(request, request->url, reference,
            resolved_url, sizeof(resolved_url)) != 0) {
        request->worker_failure_class = PBROWSER_NAVIGATION_FAILURE_RESOLVE;
        (void) app_navigation_resource_fail(request, index,
                PBROWSER_NAVIGATION_FAILURE_RESOLVE);
        return 0;
    }
    fetch_url = resolved_url;
    if (app_navigation_is_cancelled(request)) {
        (void) PBrowser_NavigationResourceCancelAll(
                request->resource_transaction);
        return 1;
    }
    response = NULL;
    retry = 0;
    is_main_request = index == request->resource_index;
    memset(&observer, 0, sizeof(observer));
    observer.size = sizeof(observer);
    observer.version = PHTTP_OBSERVER_VERSION;
    observer.callback = app_navigation_http_progress;
    observer.user_data = request;
    retry_allowed = !is_main_request || request->method ==
            PCORE_FORM_METHOD_GET;
    for (;;) {
        if (app_navigation_is_cancelled(request)) {
            (void) PBrowser_NavigationResourceCancelAll(
                    request->resource_transaction);
            return 1;
        }
        if (PBrowser_NavigationResourceBeginAttempt(
                request->resource_transaction, index) != PBROWSER_OK) {
            (void) app_navigation_resource_fail(request, index,
                    PBROWSER_NAVIGATION_FAILURE_MEMORY);
            return 0;
        }
        if (is_main_request) {
            InterlockedExchange(&request->loading_phase, APP_LOADING_REQUEST);
        }
        if (is_main_request && request->method != PCORE_FORM_METHOD_GET) {
            if (request->content_type[0] != '\0') {
                _snprintf(content_type_header,
                        sizeof(content_type_header) - 1,
                        "Content-Type: %s", request->content_type);
                content_type_header[sizeof(content_type_header) - 1] = '\0';
                headers[0] = content_type_header;
            } else {
                headers[0] = "Content-Type: application/x-www-form-urlencoded";
            }
            headers[1] = NULL;
            app_cookie_build_context(&cookie_ctx, fetch_url,
                    request->site_url, 1, 0);
            response = PHttp_PostSessionUrl(request->cookie_jar, &cookie_ctx,
                    headers, request->body, request->body_bytes, &observer);
        } else {
            app_cookie_build_context(&cookie_ctx, fetch_url,
                    is_main_request ? request->site_url : request->url,
                    is_main_request ? 1 : 0, 1);
            response = PHttp_GetSessionUrl(request->cookie_jar, &cookie_ctx,
                    NULL, is_main_request ? &observer : NULL);
        }
        if (app_navigation_is_cancelled(request)) {
            PHttp_FreeResponse(response);
            response = NULL;
            (void) PBrowser_NavigationResourceCancelAll(
                    request->resource_transaction);
            return 1;
        }
        transport_failure = response == NULL || response->status_code == 0 ||
                (response != NULL && response->error_msg[0] != '\0');
        if (transport_failure && retry_allowed &&
                PBrowser_NavigationResourceShouldRetry(
                request->resource_transaction, index, 1,
                &retry) == PBROWSER_OK && retry) {
            PHttp_FreeResponse(response);
            response = NULL;
            continue;
        }
        if (index == request->resource_index && response != NULL) {
            request->worker_status_code = response->status_code;
        }
        if (response != NULL && response->status_code >= 200 &&
                response->status_code < 300 && response->body != NULL &&
                response->body_len > 0 &&
                response->body_len <= (int)
                PBROWSER_NAVIGATION_RESOURCE_BYTES_MAX) {
            final_url[0] = '\0';
            if (PHttp_ResponseGetFinalUrl(response, final_url,
                    sizeof(final_url)) != 0) {
                request->worker_failure_class =
                        PBROWSER_NAVIGATION_FAILURE_TRANSPORT;
                (void) app_navigation_resource_fail(request, index,
                        PBROWSER_NAVIGATION_FAILURE_TRANSPORT);
            } else if (strlen(final_url) >= APP_HOST_URL_MAX) {
                request->worker_failure_class =
                        PBROWSER_NAVIGATION_FAILURE_BUDGET;
                (void) app_navigation_resource_fail(request, index,
                        PBROWSER_NAVIGATION_FAILURE_BUDGET);
            } else if (AppResources_SetEffectiveUrl(request, index,
                    final_url) != 0) {
                request->worker_failure_class =
                        PBROWSER_NAVIGATION_FAILURE_MEMORY;
                (void) app_navigation_resource_fail(request, index,
                        PBROWSER_NAVIGATION_FAILURE_MEMORY);
            } else if (PBrowser_NavigationResourceSetData(
                    request->resource_transaction, index, response->body,
                    response->body_len) == PBROWSER_OK) {
                if (is_main_request) {
                    memcpy(request->url, final_url, strlen(final_url) + 1);
                }
                PHttp_FreeResponse(response);
                return 0;
            }
            request->worker_failure_class =
                    PBROWSER_NAVIGATION_FAILURE_MEMORY;
            (void) app_navigation_resource_fail(request, index,
                    PBROWSER_NAVIGATION_FAILURE_MEMORY);
        } else if (transport_failure) {
            request->worker_failure_class =
                    PBROWSER_NAVIGATION_FAILURE_TRANSPORT;
            (void) app_navigation_resource_fail(request, index,
                    PBROWSER_NAVIGATION_FAILURE_TRANSPORT);
        } else if (response != NULL && response->body_len >
                (int) PBROWSER_NAVIGATION_RESOURCE_BYTES_MAX) {
            request->worker_failure_class =
                    PBROWSER_NAVIGATION_FAILURE_BUDGET;
            (void) app_navigation_resource_fail(request, index,
                    PBROWSER_NAVIGATION_FAILURE_BUDGET);
        } else {
            request->worker_failure_class =
                    PBROWSER_NAVIGATION_FAILURE_HTTP;
            (void) app_navigation_resource_fail(request, index,
                    PBROWSER_NAVIGATION_FAILURE_HTTP);
        }
        PHttp_FreeResponse(response);
        response = NULL;
        return 0;
    }
}

#ifdef _WIN32_WCE
/* Keep 3 subresource workers on WM/CE (1 main + 2 helpers) so two slow or
 * blackholed third-party ad/analytics hosts cannot starve framework scripts
 * on other hosts, while bounding Slot-0 stacks. */
#define APP_NAV_SUBRESOURCE_WORKERS 3
#else
#define APP_NAV_SUBRESOURCE_WORKERS 4
#endif
/* Allow enough headroom beyond a 5s per-host TCP connect timeout so slow or
 * blocked third-party hosts do not trip the batch deadline and mass-abort
 * remaining framework scripts (e.g. jQuery/Bootstrap) or page subresources. */
#define APP_NAV_OPTIONAL_SCRIPT_BATCH_MS 15000UL
#define APP_NAV_OPTIONAL_OTHER_BATCH_MS  15000UL

typedef struct AppSubresourceBatch {
    AppNavigationRequest *request;
    CRITICAL_SECTION lock;
    LONG abort_flag;
    int has_deadline;
    DWORD deadline_tick;
} AppSubresourceBatch;

typedef struct AppSubresourceUrls {
    char resolved_url[PHTTP_URL_MAX];
    char final_url[PHTTP_URL_MAX];
} AppSubresourceUrls;

/* Windows CE 5.2 commits thread stacks one 4 KiB page at a time and VS2008
 * ARM does not emit __chkstk probes.  Commit 24 KiB in 2 KiB steps on fresh
 * worker threads so no downstream HTTP/TLS frame can skip the guard page. */
static void app_worker_probe_stack_step(int remaining_steps)
{
    volatile unsigned char probe[2048];

    probe[0] = (unsigned char) remaining_steps;
    probe[sizeof(probe) - 1] = probe[0];
    if (remaining_steps > 1) {
        app_worker_probe_stack_step(remaining_steps - 1);
    }
}

static int app_navigation_fetch_subresource_concurrent(
        AppSubresourceBatch *batch)
{
    AppNavigationRequest *request;
    AppNavigationResource *resource;
    AppSubresourceUrls *urls;
    PHttpCookieContext cookie_ctx;
    PHttpResponse *response;
    int index;
    int retry;
    int transport_failure;

    if (batch == NULL || batch->request == NULL) {
        return 1;
    }
    request = batch->request;
    urls = (AppSubresourceUrls *) malloc(sizeof(*urls));
    if (urls == NULL) {
        return 1;
    }

    for (;;) {
        if (InterlockedCompareExchange(&batch->abort_flag, 0, 0) != 0) {
            free(urls);
            return 1;
        }
        EnterCriticalSection(&batch->lock);
        if (InterlockedCompareExchange(&batch->abort_flag, 0, 0) != 0) {
            LeaveCriticalSection(&batch->lock);
            free(urls);
            return 1;
        }
        if (app_navigation_is_cancelled(request)) {
            InterlockedExchange(&batch->abort_flag, 1);
            (void) PBrowser_NavigationResourceCancelAll(
                    request->resource_transaction);
            LeaveCriticalSection(&batch->lock);
            free(urls);
            return 1;
        }
        if (AppResources_FindPending(request, &resource) != 0) {
            LeaveCriticalSection(&batch->lock);
            free(urls);
            return 0;
        }
        index = resource->index;
        {
            PBrowserNavigationResourceInfo rinfo;
            int is_script_res = 0;

            memset(&rinfo, 0, sizeof(rinfo));
            rinfo.size = sizeof(rinfo);
            if (PBrowser_NavigationResourceGet(request->resource_transaction,
                    index, &rinfo) == PBROWSER_OK &&
                    (rinfo.role_mask & PBROWSER_NAVIGATION_RESOURCE_ROLE_SCRIPT) != 0) {
                is_script_res = 1;
            }
            if (batch->has_deadline &&
                    (LONG) (GetTickCount() - batch->deadline_tick) >= 0) {
                (void) app_navigation_resource_fail(request, index,
                        PBROWSER_NAVIGATION_FAILURE_TRANSPORT);
                LeaveCriticalSection(&batch->lock);
                continue;
            }
            if (is_script_res &&
                    request->runtime_app == NULL &&
                    request->script_resource_bytes >= APP_NAV_SCRIPT_BYTES_CAP) {
                (void) app_navigation_resource_fail(request, index,
                        PBROWSER_NAVIGATION_FAILURE_BUDGET);
                LeaveCriticalSection(&batch->lock);
                continue;
            }
        }
        urls->resolved_url[0] = '\0';
        if (AppResources_Resolve(request, request->url, resource->url,
                urls->resolved_url, sizeof(urls->resolved_url)) != 0) {
            request->worker_failure_class = PBROWSER_NAVIGATION_FAILURE_RESOLVE;
            (void) app_navigation_resource_fail(request, index,
                    PBROWSER_NAVIGATION_FAILURE_RESOLVE);
            LeaveCriticalSection(&batch->lock);
            continue;
        }
        if (PBrowser_NavigationResourceBeginAttempt(
                request->resource_transaction, index) != PBROWSER_OK) {
            (void) app_navigation_resource_fail(request, index,
                    PBROWSER_NAVIGATION_FAILURE_MEMORY);
            LeaveCriticalSection(&batch->lock);
            continue;
        }
        LeaveCriticalSection(&batch->lock);

        response = NULL;
        for (;;) {
            app_cookie_build_context(&cookie_ctx, urls->resolved_url,
                    request->url, 0, 1);
            response = PHttp_GetSessionUrl(request->cookie_jar, &cookie_ctx,
                    NULL, NULL);

            EnterCriticalSection(&batch->lock);
            if (InterlockedCompareExchange(&batch->abort_flag, 0, 0) != 0 ||
                    app_navigation_is_cancelled(request)) {
                InterlockedExchange(&batch->abort_flag, 1);
                (void) PBrowser_NavigationResourceCancelAll(
                        request->resource_transaction);
                LeaveCriticalSection(&batch->lock);
                PHttp_FreeResponse(response);
                free(urls);
                return 1;
            }
            transport_failure = response == NULL || response->status_code == 0 ||
                    (response != NULL && response->error_msg[0] != '\0');
            retry = 0;
            if (transport_failure &&
                    request->runtime_app != NULL &&
                    !(batch->has_deadline &&
                    (LONG) (GetTickCount() - batch->deadline_tick) >= 0) &&
                    PBrowser_NavigationResourceShouldRetry(
                    request->resource_transaction, index, 1,
                    &retry) == PBROWSER_OK && retry) {
                if (PBrowser_NavigationResourceBeginAttempt(
                        request->resource_transaction, index) == PBROWSER_OK) {
                    LeaveCriticalSection(&batch->lock);
                    PHttp_FreeResponse(response);
                    response = NULL;
                    continue;
                }
                request->worker_failure_class =
                        PBROWSER_NAVIGATION_FAILURE_MEMORY;
                (void) app_navigation_resource_fail(request, index,
                        PBROWSER_NAVIGATION_FAILURE_MEMORY);
                LeaveCriticalSection(&batch->lock);
                PHttp_FreeResponse(response);
                response = NULL;
                break;
            }
            {
                PBrowserNavigationResourceInfo rinfo;
                int is_script_res = 0;

                memset(&rinfo, 0, sizeof(rinfo));
                rinfo.size = sizeof(rinfo);
                if (PBrowser_NavigationResourceGet(request->resource_transaction,
                        index, &rinfo) == PBROWSER_OK &&
                        (rinfo.role_mask & PBROWSER_NAVIGATION_RESOURCE_ROLE_SCRIPT) != 0) {
                    is_script_res = 1;
                }
                if (response != NULL && response->status_code >= 200 &&
                        response->status_code < 300 && response->body != NULL &&
                        response->body_len > 0 &&
                        response->body_len <= (int)
                        PBROWSER_NAVIGATION_RESOURCE_BYTES_MAX &&
                        !(is_script_res &&
                        request->runtime_app == NULL &&
                        (response->body_len > APP_NAV_SCRIPT_SINGLE_MAX ||
                        request->script_resource_bytes + response->body_len >
                        APP_NAV_SCRIPT_BYTES_CAP))) {
                    urls->final_url[0] = '\0';
                    if (PHttp_ResponseGetFinalUrl(response, urls->final_url,
                            sizeof(urls->final_url)) != 0) {
                        request->worker_failure_class =
                                PBROWSER_NAVIGATION_FAILURE_TRANSPORT;
                        (void) app_navigation_resource_fail(request, index,
                                PBROWSER_NAVIGATION_FAILURE_TRANSPORT);
                    } else if (strlen(urls->final_url) >= APP_HOST_URL_MAX) {
                        request->worker_failure_class =
                                PBROWSER_NAVIGATION_FAILURE_BUDGET;
                        (void) app_navigation_resource_fail(request, index,
                                PBROWSER_NAVIGATION_FAILURE_BUDGET);
                    } else if (AppResources_SetEffectiveUrl(request, index,
                            urls->final_url) != 0) {
                        request->worker_failure_class =
                                PBROWSER_NAVIGATION_FAILURE_MEMORY;
                        (void) app_navigation_resource_fail(request, index,
                                PBROWSER_NAVIGATION_FAILURE_MEMORY);
                    } else if (PBrowser_NavigationResourceSetData(
                            request->resource_transaction, index, response->body,
                            response->body_len) != PBROWSER_OK) {
                        request->worker_failure_class =
                                PBROWSER_NAVIGATION_FAILURE_MEMORY;
                        (void) app_navigation_resource_fail(request, index,
                                PBROWSER_NAVIGATION_FAILURE_MEMORY);
                    } else if (is_script_res) {
                        request->script_resource_bytes += response->body_len;
                    }
                } else if (transport_failure) {
                    request->worker_failure_class =
                            PBROWSER_NAVIGATION_FAILURE_TRANSPORT;
                    (void) app_navigation_resource_fail(request, index,
                            PBROWSER_NAVIGATION_FAILURE_TRANSPORT);
                } else if (response != NULL && (response->body_len >
                        (int) PBROWSER_NAVIGATION_RESOURCE_BYTES_MAX ||
                        (is_script_res &&
                        request->runtime_app == NULL &&
                        response->status_code >= 200 &&
                        response->status_code < 300))) {
                    request->worker_failure_class =
                            PBROWSER_NAVIGATION_FAILURE_BUDGET;
                    (void) app_navigation_resource_fail(request, index,
                            PBROWSER_NAVIGATION_FAILURE_BUDGET);
                } else {
                    request->worker_failure_class =
                            PBROWSER_NAVIGATION_FAILURE_HTTP;
                    (void) app_navigation_resource_fail(request, index,
                            PBROWSER_NAVIGATION_FAILURE_HTTP);
                }
            }
            LeaveCriticalSection(&batch->lock);
            PHttp_FreeResponse(response);
            response = NULL;
            break;
        }
    }
}

static DWORD WINAPI app_navigation_subresource_helper(LPVOID parameter)
{
    AppSubresourceBatch *batch;

    app_worker_probe_stack_step(12);
    batch = (AppSubresourceBatch *) parameter;
    if (batch != NULL) {
        (void) app_navigation_fetch_subresource_concurrent(batch);
    }
    return 0;
}

static DWORD WINAPI app_navigation_worker(LPVOID parameter)
{
    AppNavigationRequest *request;
    AppNavigationResource *resource;
    PBrowserNavigationResourceInfo info;

    app_worker_probe_stack_step(12);
    request = (AppNavigationRequest *) parameter;
    if (request == NULL) {
        return 0;
    }
    request->worker_succeeded = 0;
    request->worker_failure_class = PBROWSER_NAVIGATION_FAILURE_TRANSPORT;
    request->worker_status_code = 0;
    if (!request->transport_available || app_navigation_is_cancelled(request)) {
        goto done;
    }
    if (request->worker_stage == APP_NAV_WORK_DOCUMENT) {
        if (app_navigation_fetch_resource(request, request->resource_index,
                request->url) != 0) {
            goto done;
        }
    } else if (request->runtime_app == NULL &&
            AppResources_PendingCount(request) >= 1) {
        AppSubresourceBatch batch;
        HANDLE helpers[APP_NAV_SUBRESOURCE_WORKERS - 1];
        int helper_target;
        int helper_count;
        int i;

        batch.request = request;
        batch.abort_flag = 0;
        batch.has_deadline = (request->runtime_app == NULL) ? 1 : 0;
        batch.deadline_tick = GetTickCount() +
                (request->worker_resume_stage == APP_NAV_COMMIT_SCRIPTS ?
                APP_NAV_OPTIONAL_SCRIPT_BATCH_MS :
                APP_NAV_OPTIONAL_OTHER_BATCH_MS);
        InitializeCriticalSection(&batch.lock);
        helper_target = AppResources_PendingCount(request) - 1;
        if (helper_target > APP_NAV_SUBRESOURCE_WORKERS - 1) {
            helper_target = APP_NAV_SUBRESOURCE_WORKERS - 1;
        }
        helper_count = 0;
        for (i = 0; i < helper_target; i++) {
            HANDLE h = CreateThread(NULL, 0, app_navigation_subresource_helper,
                    &batch, 0, NULL);
            if (h != NULL) {
                helpers[helper_count++] = h;
            }
        }
        (void) app_navigation_fetch_subresource_concurrent(&batch);
        for (i = 0; i < helper_count; i++) {
            WaitForSingleObject(helpers[i], INFINITE);
            CloseHandle(helpers[i]);
        }
        DeleteCriticalSection(&batch.lock);
        if (batch.abort_flag != 0) {
            goto done;
        }
    } else {
        for (;;) {
            if (app_navigation_is_cancelled(request)) {
                (void) PBrowser_NavigationResourceCancelAll(
                        request->resource_transaction);
                goto done;
            }
            if (AppResources_FindPending(request, &resource) != 0) {
                break;
            }
            if (app_navigation_fetch_resource(request, resource->index,
                    resource->url) != 0) {
                goto done;
            }
        }
    }
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (PBrowser_NavigationResourceGet(request->resource_transaction,
            request->resource_index, &info) == PBROWSER_OK &&
            info.state == PBROWSER_NAVIGATION_RESOURCE_READY &&
            info.data_bytes > 0) {
        request->worker_succeeded = 1;
    }
done:
    if (!PostMessage(request->hwnd, APP_WM_NAV_DONE, request->owner_tab_id,
            (LPARAM) request)) {
        /* The UI keeps the window alive until this message is processed. */
    }
    return 0;
}

static int app_navigation_parse_document(AppNavigationRequest *request)
{
    PBrowserNavigationResourceInfo info;
    HANDLE document;
    char *bytes;
    int copied;

    if (request == NULL || request->resource_transaction == NULL) {
        return 1;
    }
    request->document_candidate = NULL;
    request->stylesheet_candidate = NULL;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    if (PBrowser_NavigationResourceGet(request->resource_transaction,
            request->resource_index, &info) != PBROWSER_OK ||
            info.state != PBROWSER_NAVIGATION_RESOURCE_READY ||
            info.data_bytes <= 0) {
        return 1;
    }
    bytes = (char *) malloc((size_t) info.data_bytes + 1U);
    if (bytes == NULL) {
        return 1;
    }
    copied = 0;
    if (PBrowser_NavigationResourceCopyData(
            request->resource_transaction, request->resource_index, bytes,
            info.data_bytes + 1, &copied) != PBROWSER_OK ||
            copied != info.data_bytes) {
        free(bytes);
        return 1;
    }
    bytes[copied] = '\0';
    app_navigation_loading_phase(request, APP_LOADING_PARSE);
    {
        DWORD parse_started = GetTickCount();
        document = PCore_ParseHTML(bytes, (unsigned int) copied);
        request->parse_ms += GetTickCount() - parse_started;
    }
    free(bytes);
    if (document == NULL) {
        return 1;
    }
    request->document_candidate = document;
    /* The embedded application stylesheet belongs only to welcome/controls.
     * Network pages supply their own inline/link author sheets to Core. */
    request->stylesheet_candidate = NULL;
    return 0;
}

static int app_navigation_pending_count(AppNavigationRequest *request)
{
    return AppResources_PendingCount(request);
}

#ifdef _DEBUG
static DWORD WINAPI app_navigation_debug_wait_worker(void *parameter)
{
    (void) WaitForSingleObject((HANDLE) parameter, 10000);
    return 0;
}
#endif

static int app_navigation_start_worker(AppNavigationRequest *request)
{
    if (request == NULL || request->worker_thread != NULL) {
        return 1;
    }
    request->worker_started_tick = GetTickCount();
#ifdef _DEBUG
    if (g_navigation_debug_worker_gate != NULL) {
        request->worker_thread = CreateThread(NULL, 0,
                app_navigation_debug_wait_worker,
                g_navigation_debug_worker_gate, 0, NULL);
    } else
#endif
    {
        request->worker_thread = CreateThread(NULL, 0, app_navigation_worker,
                request, 0, NULL);
    }
    return request->worker_thread == NULL ? 1 : 0;
}

static void app_navigation_finish(AppNavigationRequest *request,
        int committed)
{
    int current;
    int show_error;
    int error_status;
    int do_http_fallback;
    char failed_url[APP_URL_MAX];
    char fallback_http_url[APP_URL_MAX];

    current = request == g_navigation_request;
    show_error = 0;
    error_status = 0;
    do_http_fallback = 0;
    failed_url[0] = '\0';
    fallback_http_url[0] = '\0';
#ifdef _DEBUG
    app_navigation_debug_log_request(request,
            committed ? "finish-commit" : "finish-rollback",
            committed ? "candidate-committed" : "candidate-failed");
#endif
    if (current) {
        g_navigation_request = NULL;
        KillTimer(g_window, APP_LOADING_TIMER_ID);
        app_address_refresh();
        if (committed) app_restore_page_status();
    }
    if (!committed) {
        if (current) {
            int cancelled;

            cancelled = app_navigation_is_cancelled(request);
            app_navigation_restore_ui(request);
            if (!cancelled && request->implicit_https_fallback &&
                    request->worker_status_code == 0 &&
                    _strnicmp(request->url, "https://", 8) == 0 &&
                    strlen(request->url + 8) + 8 < sizeof(fallback_http_url)) {
                memcpy(fallback_http_url, "http://", 7);
                strcpy(fallback_http_url + 7, request->url + 8);
                do_http_fallback = 1;
            } else if (!cancelled && request->url[0] != '\0' &&
                    app_can_show_modal()) {
                show_error = 1;
                error_status = request->worker_status_code;
                app_copy_text(failed_url, sizeof(failed_url), request->url);
            }
        }
        if (request->candidate != NULL) {
            (void) PBrowser_NavigationCandidateMarkFailed(
                    request->candidate);
        }
    }
    {
        int pending_script_nav;

        if (g_headless_mode && current && !do_http_fallback) {
            app_headless_capture_profile(request);
        }
        pending_script_nav = (committed && g_script != NULL &&
                AppScript_HasPendingNavigation(g_script));
        app_navigation_request_destroy(request);
        if (do_http_fallback && g_window != NULL && IsWindow(g_window) &&
                !g_tabs_closing && !g_navigation_closing &&
                g_navigation_request == NULL) {
            g_pending_implicit_https_fallback = 0;
            (void) app_load_page_from(g_window, fallback_http_url,
                    APP_HISTORY_NEW, -1, APP_NAV_SOURCE_ADDRESS);
            return;
        }
        if (g_headless_mode && !g_headless_done && current) {
            if (!committed || !pending_script_nav) {
                app_headless_complete(g_window, committed, 0);
            }
            return;
        }
    }
    if (!g_tabs_enabled && g_navigation_closing && g_navigation_request == NULL &&
            g_retired_navigation == NULL) {
        DestroyWindow(g_window);
        return;
    }
    if (show_error && g_window != NULL && IsWindow(g_window)) {
        WCHAR format[192];
        WCHAR message[256];
        int choice;

        choice = IDCANCEL;
        if (error_status >= 400) {
            if (AppI18n_LoadString(APP_TEXT_NOTICE_HTTP_ERROR,
                    format, sizeof(format) / sizeof(format[0])) > 0) {
                _snwprintf(message,
                        sizeof(message) / sizeof(message[0]) - 1,
                        format, error_status);
                message[sizeof(message) / sizeof(message[0]) - 1] = L'\0';
                choice = app_show_dialog_wide(g_window, message,
                        MB_RETRYCANCEL | MB_ICONWARNING);
            }
        } else {
            choice = app_show_dialog_text(g_window,
                    APP_TEXT_NOTICE_NETWORK_ERROR,
                    MB_RETRYCANCEL | MB_ICONWARNING);
        }
        if (choice == IDRETRY && g_window != NULL && IsWindow(g_window) &&
                !g_tabs_closing && !g_navigation_closing &&
                g_navigation_request == NULL && failed_url[0] != '\0') {
            (void) app_load_page_from(g_window, failed_url, APP_HISTORY_NEW,
                    -1, APP_NAV_SOURCE_ADDRESS);
        }
    }
}

static void app_navigation_remove_retired(AppNavigationRequest *request)
{
    AppNavigationRequest *current;
    AppNavigationRequest *previous;

    previous = NULL;
    current = g_retired_navigation;
    while (current != NULL && current != request) {
        previous = current;
        current = current->retired_next;
    }
    if (current == NULL) {
        return;
    }
    if (previous == NULL) {
        g_retired_navigation = current->retired_next;
    } else {
        previous->retired_next = current->retired_next;
    }
    current->retired_next = NULL;
}

static int app_ui_input_pending_ex(int include_paint)
{
    MSG peek_msg;

    if (PeekMessage(&peek_msg, NULL, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE) ||
            PeekMessage(&peek_msg, NULL, WM_LBUTTONDOWN, WM_LBUTTONUP, PM_NOREMOVE)) {
        return 1;
    }
    return include_paint &&
            PeekMessage(&peek_msg, NULL, WM_PAINT, WM_PAINT, PM_NOREMOVE);
}

static int app_navigation_schedule_script(AppNavigationRequest *request)
{
    UINT timer_id;

    if (!app_navigation_can_apply(request) || request->worker_thread != NULL ||
            g_script_timer_sequence == 0xffffffffUL)
        return 1;
    if (request->script_timer_id != 0) return 0;
    /* Shared HWND requires unique IDs across tabs and retired candidates. */
    timer_id = ++g_script_timer_sequence;
    if (SetTimer(request->hwnd, timer_id, APP_NAV_SCRIPT_INTERVAL_MS,
            NULL) == 0) return 1;
    request->script_timer_id = timer_id;
    return 0;
}

static int app_navigation_advance(HWND hwnd, AppNavigationRequest *request)
{
    int result;
    int history_rc;

    if (request == NULL) {
        return -1;
    }
    for (;;) {
        if (!app_navigation_can_apply(request)) {
            return -1;
        }
        if (request->commit_stage == APP_NAV_COMMIT_SCRIPTS) {
            AppScriptHostCallbacks script_callbacks;
            const char *history_state;
            int history_length;
            int history_index;
            int script_count;

            if (!request->javascript_enabled) {
                request->commit_stage = APP_NAV_COMMIT_STYLE;
                continue;
            }

            app_navigation_loading_phase(request, APP_LOADING_SCRIPT_FETCH);
            request->resource_policy =
                    PBROWSER_NAVIGATION_RESOURCE_OPTIONAL;
            request->resource_role_mask =
                    PBROWSER_NAVIGATION_RESOURCE_ROLE_SCRIPT;
            /* Skip non-render-blocking <script async> external fetches on web
             * pages so third-party analytics/ad scripts do not stall first
             * paint or exhaust the worker/JS compile budget. */
            result = PCore_FetchScriptResourcesEx3(request->document_candidate,
                    request->url, AppResources_Resolve, AppResources_Fetch,
                    AppResources_Free, request,
                    request->runtime_app == NULL ?
                    PCORE_FETCH_SCRIPTS_SKIP_ASYNC : 0U, NULL, NULL);
            if (request->runtime_app == NULL) {
                /* Prefetch initial <link rel="stylesheet"> sheets in the same
                 * parallel network pass as synchronous scripts so styling runs
                 * with zero extra network wait after JS completes. */
                request->resource_policy =
                        PBROWSER_NAVIGATION_RESOURCE_OPTIONAL;
                request->resource_role_mask =
                        PBROWSER_NAVIGATION_RESOURCE_ROLE_STYLESHEET;
                (void) PCore_PrefetchStylesheetResources(
                        request->document_candidate, request->url,
                        AppResources_Resolve, AppResources_Fetch,
                        AppResources_Free, request, NULL);
            }
            request->resource_policy =
                    PBROWSER_NAVIGATION_RESOURCE_OPTIONAL;
            request->resource_role_mask =
                    PBROWSER_NAVIGATION_RESOURCE_ROLE_NONE;
            if (result != 0) {
                /* Script discovery is optional; the document may still
                 * commit when Core reports a non-fatal scan limitation. */
            }
            if (app_navigation_pending_count(request) > 0) {
                request->worker_stage = APP_NAV_WORK_RESOURCES;
                request->worker_resume_stage = APP_NAV_COMMIT_SCRIPTS;
                if (app_navigation_start_worker(request) != 0) {
                    return -1;
                }
                return 0;
            }
            script_count = PCore_GetScriptCount(request->document_candidate);
            request->script_count = script_count;
#ifdef _DEBUG
            app_navigation_debug_log_script_count(request, script_count);
#endif
            if ((script_count > 0 && AppScript_HasRunnableScript(
                    request->document_candidate, request->url, 1,
                    AppResources_Resolve, request)) ||
                    AppRuntimeApp_HasServices(request->runtime_app) ||
                    AppRuntimeApp_ApiVersion(request->runtime_app) >= PRUNTIME_API_VERSION_2 ||
                    (g_startup_script_armed &&
                    request->generation == g_startup_script_generation &&
                    request->owner_tab_id == g_startup_script_tab_id)) {
                app_navigation_loading_phase(request, APP_LOADING_SCRIPT_EXECUTE);
                if (request->history_mode == APP_HISTORY_NEW) {
                    history_length = PBrowser_HistoryNavigationLength(
                            g_history, request->url,
                            PBROWSER_HISTORY_METHOD_GET,
                            PBROWSER_HISTORY_TARGET_NEW);
                    history_index = PBrowser_HistoryNavigationIndex(
                            g_history, request->url,
                            PBROWSER_HISTORY_METHOD_GET,
                            PBROWSER_HISTORY_TARGET_NEW);
                    history_state = PBrowser_HistoryNavigationState(
                            g_history, request->url,
                            PBROWSER_HISTORY_METHOD_GET,
                            PBROWSER_HISTORY_TARGET_NEW);
                } else if (request->history_mode == APP_HISTORY_TARGET) {
                    history_length = PBrowser_HistoryNavigationLength(
                            g_history, request->url,
                            PBROWSER_HISTORY_METHOD_GET,
                            request->history_target);
                    history_index = PBrowser_HistoryNavigationIndex(
                            g_history, request->url,
                            PBROWSER_HISTORY_METHOD_GET,
                            request->history_target);
                    history_state = PBrowser_HistoryNavigationState(
                            g_history, request->url,
                            PBROWSER_HISTORY_METHOD_GET,
                            request->history_target);
                } else {
                    history_length = PBrowser_HistoryCount(g_history);
                    history_index = PBrowser_HistoryIndex(g_history);
                    history_state = PBrowser_HistoryCurrentState(g_history);
                }
                memset(&script_callbacks, 0, sizeof(script_callbacks));
                script_callbacks.size = sizeof(script_callbacks);
                script_callbacks.pw = &g_app;
                script_callbacks.navigate = app_script_navigate;
                script_callbacks.scroll = app_script_scroll;
                script_callbacks.mutation = app_script_mutated;
                script_callbacks.title_changed = app_script_title_changed;
                script_callbacks.form_reset_applied =
                        app_script_form_reset_applied;
                script_callbacks.control_value_applied =
                        app_script_form_reset_applied;
                script_callbacks.get_contenteditable_selection =
                        app_script_contenteditable_selection_get;
                script_callbacks.set_contenteditable_selection =
                        app_script_contenteditable_selection_set;
                script_callbacks.validate_form_submit =
                        app_script_validate_form_submit;
                script_callbacks.submit_form = app_script_submit_form;
                script_callbacks.submit_form_direct =
                        app_script_submit_form_direct;
                script_callbacks.form_navigation =
                        app_script_form_navigation;
                script_callbacks.get_programmatic_click_target =
                        app_script_programmatic_click_target;
                script_callbacks.validate_programmatic_click =
                        app_script_programmatic_click_validate;
                script_callbacks.programmatic_click_default =
                        app_script_programmatic_click_default;
                script_callbacks.programmatic_click_generic =
                        app_script_programmatic_click_generic;
                script_callbacks.get_programmatic_anchor_target =
                        app_script_programmatic_anchor_target;
                script_callbacks.cookie_jar = request->runtime_app == NULL ?
                        request->cookie_jar : NULL;
                request->script_candidate = AppScript_CreatePending(
                        request->document_candidate, request->url,
                        history_length, history_index, 1, history_state,
                        g_page_width, g_page_height,
                        app_effective_page_dpi(request->runtime_app == NULL),
                        &script_callbacks, request->generation);
                if (request->script_candidate != NULL) {
                    if (AppScript_BindRuntime(request->script_candidate,
                            request->runtime_app, request->owner_tab_id, request->generation)) return -1;
                    {
                        AppRuntimeServices *services;
                        services=AppScript_RuntimeServices(request->script_candidate);
                        if (services) {
                            AppRuntimeServices_SetWake(services, hwnd, APP_WM_SCRIPT_WAKE);
                            if (g_standalone_mode) {
                                services->softkeys_host=app_standalone_softkeys_apply;
                                services->softkeys_pw=services;
                            }
                        }
                    }
                    request->commit_stage = APP_NAV_COMMIT_SCRIPT_INIT;
#ifdef _DEBUG
                    if (g_script_debug_single_step) {
                        return app_navigation_schedule_script(request) == 0 ? 0 : -1;
                    }
#endif
                    /* Cold initial window has no prior page to keep responsive;
                     * enter step 0 immediately instead of waiting a timer tick. */
                    if (g_document == NULL && !g_tabs_closing) {
                        continue;
                    }
                    return app_navigation_schedule_script(request) == 0 ? 0 : -1;
#ifdef _DEBUG
                } else {
                    app_navigation_debug_log_request(request, "script-fail",
                            "script-create");
#endif
                }
            }
            if (AppRuntimeApp_HasServices(request->runtime_app) ||
                    AppRuntimeApp_ApiVersion(request->runtime_app) >= PRUNTIME_API_VERSION_2) return -1;
            request->commit_stage = APP_NAV_COMMIT_STYLE;
            continue;
        }
        if (request->commit_stage == APP_NAV_COMMIT_SCRIPT_INIT ||
                request->commit_stage == APP_NAV_COMMIT_SCRIPT_EXECUTE) {
            DWORD slice_started = GetTickCount();
            DWORD slice_budget = (g_document == NULL && !g_tabs_closing) ?
                    APP_NAV_SCRIPT_COLD_SLICE_MS : APP_NAV_SCRIPT_SLICE_MS;
            int include_paint = (g_document != NULL);
            int single_step = 0;
#ifdef _DEBUG
            single_step = g_script_debug_single_step;
#endif
            for (;;) {
                DWORD step_started = GetTickCount();
                /* Rotation/SIP can now occur between dispatches. Do not touch
                 * a frozen bootstrap; refresh its viewport once it is usable. */
                if (request->commit_stage == APP_NAV_COMMIT_SCRIPT_EXECUTE &&
                        AppScript_NotifyResize(request->script_candidate,
                        g_page_width, g_page_height,
                        app_effective_page_dpi(request->runtime_app == NULL)) != 0) {
                    result = -1;
                } else {
                    result = request->commit_stage == APP_NAV_COMMIT_SCRIPT_INIT ?
                            AppScript_InitializeStep(request->script_candidate,
                            request->generation) :
                            AppScript_ExecuteStep(request->script_candidate, 1,
                            AppResources_Resolve, request);
                }
                if (request->commit_stage == APP_NAV_COMMIT_SCRIPT_INIT) {
                    request->script_init_ms += GetTickCount() - step_started;
                } else {
                    request->script_exec_ms += GetTickCount() - step_started;
                }
                if (result < 0) {
#ifdef _DEBUG
                    app_navigation_debug_log_request(request, "script-fail",
                            "stepped-session-failed");
#endif
                    /* Optional script capability fails closed; parsed page and
                     * Browser resource commit still follow the original gate. */
                    AppScript_Destroy(request->script_candidate);
                    request->script_candidate = NULL;
                    if (AppRuntimeApp_HasServices(request->runtime_app) ||
                            AppRuntimeApp_ApiVersion(request->runtime_app) >= PRUNTIME_API_VERSION_2) return -1;
                    request->commit_stage = APP_NAV_COMMIT_STYLE;
                    break;
                }
                if (result > 0) {
                    if (request->commit_stage == APP_NAV_COMMIT_SCRIPT_INIT) {
                        app_bootstrap_cache_try_save();
                        request->commit_stage = APP_NAV_COMMIT_SCRIPT_EXECUTE;
                        if (single_step) {
                            return app_navigation_schedule_script(request) == 0 ? 0 : -1;
                        }
                        if ((DWORD) (GetTickCount() - slice_started) >= slice_budget ||
                                app_ui_input_pending_ex(include_paint)) {
                            return app_navigation_schedule_script(request) == 0 ? 0 : -1;
                        }
                        continue;
                    }
                    request->commit_stage = APP_NAV_COMMIT_STYLE;
                    if (single_step) {
                        return app_navigation_schedule_script(request) == 0 ? 0 : -1;
                    }
                    break;
                }
                if (single_step ||
                        (DWORD) (GetTickCount() - slice_started) >= slice_budget ||
                        app_ui_input_pending_ex(include_paint)) {
                    return app_navigation_schedule_script(request) == 0 ? 0 : -1;
                }
            }
            continue;
        }
        if (request->commit_stage == APP_NAV_COMMIT_STYLE) {
            app_navigation_loading_phase(request, APP_LOADING_STYLE);
            /* Media queries are evaluated while Core selects computed styles,
             * not when the later layout pass starts.  Install the physical
             * device viewport before collecting/selecting the candidate page;
             * otherwise a freshly navigated WM6 page is styled with the
             * previous/default viewport and responsive assets (for example
             * IANA's 128px header SVG) remain on the desktop branch. */
            PCore_SetDeviceViewport(g_page_width, g_page_height,
                    app_effective_page_dpi(request->runtime_app == NULL));
            request->resource_policy = (request->runtime_app != NULL) ?
                    PBROWSER_NAVIGATION_RESOURCE_REQUIRED :
                    PBROWSER_NAVIGATION_RESOURCE_OPTIONAL;
            request->resource_role_mask =
                    PBROWSER_NAVIGATION_RESOURCE_ROLE_STYLESHEET;
            {
                DWORD style_started = GetTickCount();
                result = PCore_StyleDocumentEx2(request->document_candidate,
                        NULL, request->url,
                        AppResources_Resolve, AppResources_Fetch,
                        AppResources_Free, request);
                request->style_compute_ms += GetTickCount() - style_started;
            }
            request->resource_policy =
                    PBROWSER_NAVIGATION_RESOURCE_OPTIONAL;
            request->resource_role_mask =
                    PBROWSER_NAVIGATION_RESOURCE_ROLE_NONE;
            if (result != 0 || request->resource_registration_failed) {
                return -1;
            }
            if (app_navigation_pending_count(request) > 0) {
                request->worker_stage = APP_NAV_WORK_RESOURCES;
                request->worker_resume_stage = APP_NAV_COMMIT_STYLE;
                if (app_navigation_start_worker(request) != 0) {
                    return -1;
                }
                return 0;
            }
            request->commit_stage = APP_NAV_COMMIT_IMAGES;
            continue;
        }
        if (request->commit_stage == APP_NAV_COMMIT_IMAGES) {
            app_navigation_loading_phase(request, APP_LOADING_IMAGES);
            request->image_scan_found = 0;
            request->image_scan_fetched = 0;
            request->resource_policy =
                    PBROWSER_NAVIGATION_RESOURCE_OPTIONAL;
            request->resource_role_mask =
                    PBROWSER_NAVIGATION_RESOURCE_ROLE_IMAGE;
            {
                DWORD img_started = GetTickCount();
                (void) PCore_FetchImageResourcesEx(request->document_candidate,
                        AppResources_FetchImage, AppResources_Free, request,
                        &request->image_scan_found,
                        &request->image_scan_fetched);
                request->image_decode_ms += GetTickCount() - img_started;
            }
            request->resource_policy =
                    PBROWSER_NAVIGATION_RESOURCE_OPTIONAL;
            request->resource_role_mask =
                    PBROWSER_NAVIGATION_RESOURCE_ROLE_NONE;
            if (app_navigation_pending_count(request) > 0) {
                request->worker_stage = APP_NAV_WORK_RESOURCES;
                request->worker_resume_stage = APP_NAV_COMMIT_IMAGES;
                request->commit_stage = APP_NAV_COMMIT_IMAGES;
                if (app_navigation_start_worker(request) != 0) {
                    return -1;
                }
                return 0;
            }
            if (!app_navigation_commit_ready(request)) {
                return -1;
            }
            request->commit_stage = APP_NAV_COMMIT_LAYOUT;
            continue;
        }
        if (request->commit_stage != APP_NAV_COMMIT_LAYOUT ||
                request->document_candidate == NULL ||
                !app_navigation_commit_ready(request)) {
            return -1;
        }
        app_navigation_loading_phase(request, APP_LOADING_LAYOUT);
        PCore_SetDeviceViewport(g_page_width, g_page_height,
                app_effective_page_dpi(request->runtime_app == NULL));
        {
            DWORD layout_started = GetTickCount();
            if (PCore_LayoutDocument(request->document_candidate, g_page_width,
                    g_page_height) != 0) {
                return -1;
            }
            request->layout_ms += GetTickCount() - layout_started;
        }
        (void) PBrowser_NavigationResourceObserveFallbacks(
                request->resource_transaction);
#ifdef _DEBUG
        app_navigation_trace_controls(request);
        app_navigation_trace_image_state(request);
#endif
        if (g_script != NULL) {
            int prevented;

            prevented = 0;
            if (AppScript_BeforeUnload(g_script, &prevented) != 0 ||
                    prevented) {
                return -1;
            }
        }
        app_history_save_scroll();
        if (request->method != PCORE_FORM_METHOD_GET) {
            /* The current Browser history ABI records GET document entries;
             * POST/multipart still replace the visible document but do not
             * invent a replayable history entry. */
            history_rc = PBROWSER_OK;
        } else if (request->history_mode == APP_HISTORY_NEW) {
            history_rc = PBrowser_HistoryCommitNavigation(g_history,
                    request->url, PBROWSER_HISTORY_METHOD_GET,
                    PBROWSER_HISTORY_TARGET_NEW);
        } else if (request->history_mode == APP_HISTORY_TARGET) {
            history_rc = PBrowser_HistoryCommitTargetDocument(g_history,
                    request->history_target);
        } else if (request->history_mode == APP_HISTORY_REPLACE) {
            history_rc = PBrowser_HistoryCommitNavigation(g_history,
                    request->url, PBROWSER_HISTORY_METHOD_GET,
                    PBROWSER_HISTORY_TARGET_REPLACE_CURRENT);
        } else if (request->history_mode == APP_HISTORY_REFRESH) {
            history_rc = PBrowser_HistoryCommitTargetDocument(g_history,
                    PBrowser_HistoryIndex(g_history));
        } else {
            history_rc = PBROWSER_OK;
        }
        if (history_rc != PBROWSER_OK ||
                PBrowser_NavigationCandidateMarkCommitted(request->candidate,
                (unsigned long) g_navigation_generation) != PBROWSER_OK) {
            return -1;
        }
        app_page_pointer_cancel(g_page_window);
        if (g_script != NULL) {
            (void) AppScript_PageTeardown(g_script);
        }
        if (g_controls != NULL) {
            AppControls_ClearPage(g_controls);
        }
        if (g_page_media != NULL) {
            AppPageMedia_ClearPage(g_page_media);
        }
        if (AppHostContext_ReplacePageWithScript(&g_app,
                request->document_candidate, request->stylesheet_candidate,
                request->script_candidate, 0, request->url) != 0) {
            return -1;
        }
        request->document_candidate = NULL;
        request->stylesheet_candidate = NULL;
        request->script_candidate = NULL;
        app_script_timer_sync(hwnd);
        if (request->method == PCORE_FORM_METHOD_GET) {
            app_history_bind_page();
        }
        app_set_focus_ids(g_page_kind);
        app_set_address(g_current_url);
        {
            int old_w;
            int old_h;

            old_w = g_page_width;
            old_h = g_page_height;
            g_document_width = PCore_DocumentWidth(g_document);
            g_document_height = PCore_DocumentHeight(g_document);
            if (g_document_width < g_page_width) {
                g_document_width = g_page_width;
            }
            if (g_document_height < g_page_height) {
                g_document_height = g_page_height;
            }
            app_clamp_scroll();
            (void) app_update_scrollbars(g_page_window);
            if ((old_w != g_page_width || old_h != g_page_height) &&
                    app_relayout() != 0) {
                app_set_status(APP_TEXT_STATUS_LAYOUT);
            }
        }
        if (g_controls != NULL) {
            (void) AppControls_Rebuild(g_controls, g_document, g_script,
                    g_scroll_x, g_scroll_y);
        }
        if (g_page_media != NULL) {
            AppPageMedia_Rebuild(g_page_media, g_document, g_current_url,
                    AppScript_Session(g_script), g_scroll_x, g_scroll_y);
        }
        app_update_history_buttons();
        if (request->method == PCORE_FORM_METHOD_GET &&
                (request->history_mode == APP_HISTORY_TARGET ||
                request->history_mode == APP_HISTORY_REFRESH)) {
            app_history_restore_scroll(PBrowser_HistoryIndex(g_history));
        }
        app_navigation_loading_phase(request, APP_LOADING_PAINT);
        InvalidateRect(g_page_window, NULL, TRUE);
        /* First paint is synchronous, without pumping navigation messages.
         * Caption completion follows this draw, not just HTTP completion. */
        UpdateWindow(g_page_window);
#ifdef _DEBUG
        if (g_runtime_debug_mode && request->runtime_app != NULL &&
                g_runtime_debug_phase == 0) {
            PBrowserNavigationResourceStats stats;
            AppNavigationResource *resource;
            PBrowserNavigationResourceInfo info;

            memset(&stats, 0, sizeof(stats));
            stats.size = sizeof(stats);
            if (PBrowser_NavigationResourceGetStats(request->resource_transaction,
                    &stats) == PBROWSER_OK) g_runtime_debug_fallbacks = stats.resources_failed;
            g_runtime_debug_empty_resources = 0;
            for (resource = request->resources; resource != NULL; resource = resource->next) {
                memset(&info, 0, sizeof(info));
                info.size = sizeof(info);
                if (PBrowser_NavigationResourceGet(request->resource_transaction,
                        resource->index, &info) == PBROWSER_OK &&
                        info.state == PBROWSER_NAVIGATION_RESOURCE_READY && info.data_bytes == 0)
                    ++g_runtime_debug_empty_resources;
            }
        }
#endif
        if (request->method == PCORE_FORM_METHOD_GET) app_visits_record();
        if (g_script != NULL) {
            (void) AppScript_SetVisibility(g_script,
                    IsWindowVisible(g_window) ? 0 : 1);
            (void) AppScript_SetFocus(g_script,
                    GetForegroundWindow() == g_window ? 1 : 0);
            (void) AppScript_PageLifecycleComplete(g_script);
            if (g_startup_script_armed && request->generation ==
                    g_startup_script_generation && request->owner_tab_id ==
                    g_startup_script_tab_id) {
                int startup_result;
                int native_click;
#ifdef _DEBUG
                char startup_detail[64];
#endif

                native_click = 0;
                if (g_startup_click_armed) {
                    native_click = app_startup_click_form_selector(
                            g_startup_click_selector);
                }
                if (native_click) {
                    startup_result = PSCRIPT_OK;
                    g_startup_click_armed = 0;
#ifdef _DEBUG
                    if (g_navigation_request == request) {
                        app_navigation_debug_log_request(request,
                                "startup-script", "native-button");
                    }
#endif
                } else {
                    startup_result = AppScript_Evaluate(g_script,
                            g_startup_script, (int) strlen(g_startup_script));
                    g_startup_click_armed = 0;
                }
                g_startup_script_armed = 0;
#ifdef _DEBUG
                if (!native_click && g_navigation_request == request) {
                    _snprintf(startup_detail, sizeof(startup_detail) - 1,
                            "result=%d", startup_result);
                    startup_detail[sizeof(startup_detail) - 1] = '\0';
                    app_navigation_debug_log_request(request, "startup-script",
                            startup_result == PSCRIPT_OK ? "executed" :
                            startup_detail);
                }
#endif
                if (g_navigation_request != request) {
                    /* Startup click/script synchronously began a new navigation
                     * and already retired/destroyed this request. */
                    return 0;
                }
            }
            if (g_script != NULL && AppScript_HasPendingNavigation(g_script)) {
                PostMessage(g_window, APP_WM_SCRIPT_NAVIGATE, g_app.tab_id,
                        (LPARAM) g_script);
            }
        }
        return 1;
    }
}

static void app_navigation_handle_done(HWND hwnd,
        AppNavigationRequest *request)
{
    int advance_result;

    if (request == NULL) {
        return;
    }
    if (request->worker_thread != NULL) {
        WaitForSingleObject(request->worker_thread, INFINITE);
        CloseHandle(request->worker_thread);
        request->worker_thread = NULL;
    }
    if (request != g_navigation_request) {
        app_navigation_remove_retired(request);
#ifdef _DEBUG
        app_navigation_debug_log_request(request, "finish-stale",
                "retired-request");
#endif
        app_navigation_request_destroy(request);
        if (!g_tabs_enabled && g_navigation_closing && g_retired_navigation == NULL &&
                g_navigation_request == NULL) {
            DestroyWindow(hwnd);
        }
        return;
    }
    if (!request->worker_succeeded || !app_navigation_can_apply(request)) {
        app_navigation_finish(request, 0);
        return;
    }
    {
        DWORD worker_elapsed = request->worker_started_tick != 0 ?
                (GetTickCount() - request->worker_started_tick) : 0;
        if (request->worker_stage == APP_NAV_WORK_DOCUMENT) {
            request->doc_fetch_ms += worker_elapsed;
        } else if (request->worker_stage == APP_NAV_WORK_RESOURCES) {
            if (request->worker_resume_stage == APP_NAV_COMMIT_SCRIPTS) {
                request->script_fetch_ms += worker_elapsed;
            } else if (request->worker_resume_stage == APP_NAV_COMMIT_STYLE) {
                request->style_fetch_ms += worker_elapsed;
            } else if (request->worker_resume_stage == APP_NAV_COMMIT_IMAGES) {
                request->image_fetch_ms += worker_elapsed;
            }
        }
    }
    if (request->worker_stage == APP_NAV_WORK_DOCUMENT) {
        if (app_navigation_parse_document(request) != 0) {
            app_navigation_finish(request, 0);
            return;
        }
        request->worker_stage = APP_NAV_WORK_RESOURCES;
        request->worker_resume_stage = APP_NAV_COMMIT_NONE;
    } else if (request->worker_stage == APP_NAV_WORK_RESOURCES) {
        if (request->worker_resume_stage != APP_NAV_COMMIT_NONE) {
            request->commit_stage = request->worker_resume_stage;
        } else {
            request->commit_stage = APP_NAV_COMMIT_STYLE;
        }
        request->worker_resume_stage = APP_NAV_COMMIT_NONE;
    }
    advance_result = app_navigation_advance(hwnd, request);
    if (advance_result < 0) {
        app_navigation_finish(request, 0);
    } else if (advance_result > 0) {
        app_navigation_finish(request, 1);
    }
}

static int app_navigation_start(HWND hwnd, const char *url,
        const char *site_url, int method,
        const void *body, int body_bytes, const char *content_type,
        int history_mode, int history_target)
{
    AppNavigationRequest *request;
    char canonical[APP_HOST_URL_MAX];
    LONG generation;
    int index;

    if (url == NULL || url[0] == '\0' ||
            (!g_http_initialized && AppUrlRouter_ClassifyScheme(url) != APP_URL_SCHEME_APP) ||
            (method != PCORE_FORM_METHOD_GET && method !=
            PCORE_FORM_METHOD_POST && method != PCORE_FORM_METHOD_MULTIPART) ||
            body_bytes < 0 || body_bytes > APP_FORMS_BODY_MAX_BYTES ||
            (body_bytes > 0 && body == NULL) || (content_type != NULL &&
            (int) strlen(content_type) >= APP_HOST_CONTENT_TYPE_MAX)) {
#ifdef _DEBUG
        app_navigation_debug_log_url("reject", url, "invalid-arguments");
#endif
        app_restore_page_status();
        return 0;
    }
    app_file_picker_cancel_pending();
    g_tab->discarded = 0;
    g_tab->discarded_url[0] = '\0';
    g_tab->discarded_title[0] = '\0';
    if (AppUrlRouter_ClassifyScheme(url) != APP_URL_SCHEME_APP) {
        (void)app_tabs_discard_for_memory_pressure(0, 0);
    }
    if (g_navigation_request != NULL && g_navigation_request->worker_thread != NULL &&
            app_navigation_retired_count() >= APP_NAV_MAX_RETIRED) {
#ifdef _DEBUG
        app_navigation_debug_log_url("reject", url, "retired-limit");
#endif
        app_restore_page_status();
        return 0;
    }
    request = (AppNavigationRequest *) malloc(sizeof(*request));
    if (request == NULL) {
#ifdef _DEBUG
        app_navigation_debug_log_url("reject", url, "request-allocation");
#endif
        app_restore_page_status();
        return 0;
    }
    memset(request, 0, sizeof(*request));
    request->hwnd = hwnd;
    request->owner_tab_id = g_app.tab_id;
    request->transport_available = g_http_initialized;
    if (AppUrlRouter_ClassifyScheme(url) == APP_URL_SCHEME_APP) {
        if (g_app.tab_id != g_runtime_tab_id || method != PCORE_FORM_METHOD_GET ||
                AppRuntimeApp_Resolve(g_runtime_app, NULL, url, canonical,
                sizeof(canonical)) != 0) {
            free(request);
            return 0;
        }
        request->runtime_app = g_runtime_app;
        request->transport_available = 1;
    } else {
        request->cookie_jar = g_cookie_jar;
        if (app_cookie_is_http_url(site_url)) {
            app_copy_text(request->site_url, sizeof(request->site_url), site_url);
        }
    }
    request->method = method;
    request->history_mode = history_mode;
    request->history_target = history_target;
    request->implicit_https_fallback = g_pending_implicit_https_fallback;
    g_pending_implicit_https_fallback = 0;
    if (body_bytes > 0) {
        request->body = (char *) malloc((size_t) body_bytes);
        if (request->body == NULL) {
#ifdef _DEBUG
            app_navigation_debug_log_url("reject", url, "body-allocation");
#endif
            free(request);
            app_restore_page_status();
            return 0;
        }
        memcpy(request->body, body, (size_t) body_bytes);
        request->body_bytes = body_bytes;
    }
    app_copy_text(request->content_type,
            sizeof(request->content_type), content_type);
    if (request->runtime_app == NULL && AppUrlRouter_ResolveNetworkReference(NULL, url, canonical,
            sizeof(canonical)) != 0) {
#ifdef _DEBUG
        app_navigation_debug_log_url("reject", url, "network-url-router");
#endif
        free(request);
        app_restore_page_status();
        return 0;
    }
    app_copy_text(request->url, sizeof(request->url), canonical);
    request->resource_transaction = PBrowser_NavigationResourceCreate();
    if (request->resource_transaction == NULL ||
            AppResources_Register(request, request->url,
            PBROWSER_NAVIGATION_RESOURCE_REQUIRED,
            PBROWSER_NAVIGATION_RESOURCE_ROLE_NONE, &index) != 0) {
#ifdef _DEBUG
        app_navigation_debug_log_url("reject", request->url,
                "resource-registration");
#endif
        app_navigation_request_destroy(request);
        app_restore_page_status();
        return 0;
    }
    request->resource_index = index;
    request->worker_stage = APP_NAV_WORK_DOCUMENT;
    request->commit_stage = APP_NAV_COMMIT_SCRIPTS;
    generation = InterlockedIncrement(&g_navigation_generation);
    if (generation <= 0) {
        generation = InterlockedIncrement(&g_navigation_generation);
    }
    request->generation = (unsigned long) generation;
    request->javascript_enabled = request->runtime_app != NULL ? 1 :
            g_settings_values.javascript_enabled;
    request->candidate = PBrowser_NavigationCandidateCreate(
            request->generation);
    if (request->candidate == NULL) {
#ifdef _DEBUG
        app_navigation_debug_log_request(request, "reject",
                "candidate-allocation");
#endif
        app_navigation_request_destroy(request);
        app_restore_page_status();
        return 0;
    }
    app_navigation_capture_ui(request);
    if (g_navigation_request != NULL && app_navigation_cancel_active() != 0) {
        app_navigation_request_destroy(request);
        app_restore_page_status();
        return 0;
    }
    g_navigation_request = request;
    request->nav_started_tick = GetTickCount();
#ifdef _DEBUG
    app_navigation_debug_log_request(request, "start", "worker-queued");
#endif
    app_navigation_loading_phase(request, APP_LOADING_REQUEST);
    SetTimer(g_window, APP_LOADING_TIMER_ID, APP_LOADING_INTERVAL_MS, NULL);
    app_set_address(request->url);
    if (app_navigation_start_worker(request) != 0) {
        app_navigation_finish(request, 0);
        return 0;
    }
    app_tabs_update_menu();
    return 1;
}

/* Return zero only when a full document navigation is needed. A negative
 * result rejects this operation without falling through to a network reload. */
static int app_history_traverse(HWND hwnd, int target_index)
{
    const char *entry;
    char url[APP_URL_MAX];
    char state[PBROWSER_HISTORY_STATE_MAX];
    char old_url[APP_URL_MAX];
    int old_index;

    if (!app_history_bound() || !PBrowser_HistoryIsSameDocumentTarget(
            g_history, target_index)) {
        return 0;
    }
    entry = PBrowser_HistoryEntryUrl(g_history, target_index);
    if (entry == NULL || strlen(entry) >= sizeof(url)) return -1;
    app_copy_text(url, sizeof(url), entry);
    entry = PBrowser_HistoryEntryState(g_history, target_index);
    if (entry == NULL || strlen(entry) >= sizeof(state)) return -1;
    app_copy_text(state, sizeof(state), entry);
    app_copy_text(old_url, sizeof(old_url), g_current_url);
    old_index = PBrowser_HistoryIndex(g_history);
    if (app_navigation_cancel_active() != 0) return -1;
    app_history_save_scroll();
    if (PBrowser_HistoryCommitTarget(g_history, target_index) != PBROWSER_OK)
        return -1;
    app_copy_text(g_current_url, sizeof(g_current_url), url);
    if (g_script != NULL) {
        (void) AppScript_SetDocumentUrl(g_script, url);
        if (AppScript_DispatchHistoryTraversal(g_script, state, url) != 0) {
            /* Do not overwrite a pushState performed by an event handler. */
            if (PBrowser_HistoryIndex(g_history) == target_index &&
                    strcmp(g_current_url, url) == 0) {
                (void) PBrowser_HistoryCommitTarget(g_history, old_index);
                app_copy_text(g_current_url, sizeof(g_current_url), old_url);
                (void) AppScript_SetDocumentUrl(g_script, old_url);
            }
            app_set_address(g_current_url);
            app_update_history_buttons();
            app_restore_page_status();
            return -1;
        }
    }
    app_set_address(g_current_url);
    app_update_history_buttons();
    app_restore_page_status();
    /* Follow the reference host: fragments reveal their live target; other
     * entries use the saved viewport unless Browser requests manual mode. */
    if (strchr(g_current_url, '#') != NULL) {
        (void) app_scroll_to_fragment(g_current_url);
    } else {
        app_history_restore_scroll(PBrowser_HistoryIndex(g_history));
    }
#ifdef _DEBUG
    AppDebug_Log("positron history same-document traversal OK\r\n");
#endif
    (void) hwnd;
    return 1;
}

static int app_navigate_fragment(HWND hwnd, const char *url, int replace)
{
    char target[APP_URL_MAX];
    const char *hash;
    size_t base_length;
    int result;

    if (!app_history_bound() || url == NULL) return 0;
    if (url[0] == '#') {
        /* The anchor callback borrows a fragment-only href. Retain it as
         * document-location metadata, never send it through transport. */
        hash = strchr(g_current_url, '#');
        base_length = hash != NULL ? (size_t) (hash - g_current_url) :
                strlen(g_current_url);
        if (base_length + strlen(url) >= sizeof(target)) return -1;
        memcpy(target, g_current_url, base_length);
        strcpy(target + base_length, url);
    } else {
        if (strchr(url, '#') == NULL ||
                !PBrowser_HistorySameBaseUrl(g_current_url, url)) return 0;
        if (strlen(url) >= sizeof(target)) return -1;
        app_copy_text(target, sizeof(target), url);
    }
    /* Browser identified a same-document fragment. No worker or candidate
     * is replaced here: a pending cross-document load must keep running. */
    if (strcmp(g_current_url, target) != 0) {
        app_history_save_scroll();
        result = replace ? PBrowser_HistoryReplaceState(g_history,
                target, "null") : PBrowser_HistoryPushState(g_history,
                target, "null");
        if (result != PBROWSER_OK) return -1;
        app_copy_text(g_current_url, sizeof(g_current_url), target);
        if (g_script != NULL) {
            (void) AppScript_SetDocumentUrl(g_script, target);
            (void) AppScript_DispatchHashNavigation(g_script, target,
                    PBrowser_HistoryCount(g_history));
        }
    }
    app_same_document_update_ui();
    app_update_history_buttons();
    (void) app_scroll_to_fragment(g_current_url);
    (void) hwnd;
    return 1;
}

static int app_load_page_from(HWND hwnd, const char *url, int history_mode,
        int history_target, AppNavigationSource source)
{
    char canonical[APP_URL_MAX];
    AppInternalRoute route;
    int same_document;

    if (source==APP_NAV_SOURCE_DOCUMENT && g_page_kind==APP_I18N_PAGE_APPS &&
            url && !strcmp(url,"#app-reclaim")) {
        WCHAR message[256];
        HANDLE document;
        unsigned long tab_id;
        if (g_uninstall.thread || g_reclaim.thread || !g_tab->installed_loaded ||
                g_tabs_closing || g_navigation_request || !g_settings_store) return 0;
        document=g_document; tab_id=g_app.tab_id;
        if (!AppI18n_LoadString(APP_TEXT_RECLAIM_CONFIRM,message,256)) return 0;
        if (MessageBoxW(g_window,message,L"Positron",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES)
            return 1;
        if (g_uninstall.thread || g_reclaim.thread || g_tabs_closing ||
                tab_id!=g_app.tab_id || document!=g_document ||
                g_navigation_request || !g_settings_store) return 0;
        if (!SetTimer(g_window,APP_SETTINGS_TIMER_ID,50,NULL)) return 0;
        memset(&g_reclaim,0,sizeof(g_reclaim));
        g_reclaim.store=g_settings_store;
        g_reclaim.thread=CreateThread(NULL,0,app_reclaim_worker,&g_reclaim,0,NULL);
        if (!g_reclaim.thread) { app_show_error(APP_TEXT_RECLAIM_FAILED); return 0; }
        return 1;
    }
    if (source==APP_NAV_SOURCE_DOCUMENT && g_page_kind==APP_I18N_PAGE_APPS &&
            url && !strncmp(url,"#app-uninstall-",15)) {
        struct AppInstalledRow row;
        WCHAR name[64],format[256],message[384];
        HANDLE document;
        unsigned long tab_id;
        int i;
        if (g_uninstall.thread || g_reclaim.thread || !g_tab->installed_loaded || g_tabs_closing ||
                g_navigation_request || !g_settings_store) return 0;
        for (i=0;i<g_tab->installed.count;++i)
            if (!strcmp(url+15,g_tab->installed.rows[i].id)) break;
        if (i==g_tab->installed.count) return 0;
        row=g_tab->installed.rows[i];
        document=g_document; tab_id=g_app.tab_id;
        if (!MultiByteToWideChar(CP_UTF8,0,row.id,-1,name,64) ||
                !AppI18n_LoadString(APP_TEXT_UNINSTALL_CONFIRM,format,256)) return 0;
        _snwprintf(message,383,format,name,row.version);
        message[383]=0;
        if (MessageBoxW(g_window,message,L"Positron",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)!=IDYES)
            return 1;
        if (g_uninstall.thread || g_reclaim.thread || g_tabs_closing || tab_id!=g_app.tab_id ||
                document!=g_document || g_navigation_request || !g_settings_store) return 0;
        if (!SetTimer(g_window,APP_SETTINGS_TIMER_ID,50,NULL)) return 0;
        g_uninstall.row=row;
        g_uninstall.store=g_settings_store;
        g_uninstall.thread=CreateThread(NULL,0,app_uninstall_worker,&g_uninstall,0,NULL);
        if (!g_uninstall.thread) { app_show_error(APP_TEXT_UNINSTALL_FAILED); return 0; }
        return 1;
    }
    if (source==APP_NAV_SOURCE_DOCUMENT && g_page_kind==APP_I18N_PAGE_APPS &&
            url && !strncmp(url,"#app-open-",10)) {
        int i;
        unsigned int mode;
        char id[64];
        if (!g_tab->installed_loaded || g_tabs_closing || g_navigation_request) return 0;
        for(i=0;i<g_tab->installed.count;++i)
            if(!strcmp(url+10,g_tab->installed.rows[i].id)) break;
        if(i==g_tab->installed.count) return 0;
        (void)app_probe_startup_pxi_mode(APP_RUNTIME_INSTALLED,g_tab->installed.rows[i].id,&mode,id);
        if(mode==PRUNTIME_LAUNCH_STANDALONE) return app_spawn_installed_app(id);
        if (g_runtime_app) {
            app_set_status(APP_TEXT_STATUS_APP_BUSY);
            if (app_can_show_modal()) {
                (void) app_show_dialog_text(g_window, APP_TEXT_STATUS_APP_BUSY,
                        MB_OK | MB_ICONINFORMATION);
            }
            return 0;
        }
        for (i=0;i<g_tab->installed.count;++i) {
            if (strcmp(url+10,g_tab->installed.rows[i].id)) continue;
            if (!SetTimer(g_window,APP_RUNTIME_TIMER_ID,100,NULL)) return 0;
            g_runtime_app=AppRuntimeApp_StartKind(APP_RUNTIME_INSTALLED,
                    g_tab->installed.rows[i].id,g_settings_store);
            if (!g_runtime_app) { KillTimer(g_window,APP_RUNTIME_TIMER_ID); return 0; }
            AppRuntimeApp_SetNotify(g_runtime_app, g_window, APP_WM_RUNTIME_WAKE);
            g_apps_open_tab=g_app.tab_id;
            g_apps_open_document=g_document;
            return 1;
        }
        return 0;
    }
    /* Application-owned history controls, never a command from a network
     * page, startup argument or replayed navigation. Do not change history. */
    if (source == APP_NAV_SOURCE_DOCUMENT &&
            g_page_kind == APP_I18N_PAGE_HISTORY && url != NULL) {
        UINT command;

        command = 0;
        if (app_visits_search_command(hwnd, url)) return 1;
        if (app_visits_delete_command(hwnd, url)) return 1;
        if (strcmp(url, "#app-visits-latest") == 0)
            command = APP_CMD_VISITS_LATEST;
        else if (strcmp(url, "#app-visits-older") == 0)
            command = APP_CMD_VISITS_OLDER;
        else if (strcmp(url, "#app-visits-clear") == 0)
            command = APP_CMD_VISITS_CLEAR;
        if (command != 0) {
            SendMessage(g_window, WM_COMMAND, command, 0);
            return 1;
        }
    }
    if (source == APP_NAV_SOURCE_DOCUMENT && g_page_kind == APP_I18N_PAGE_DOWNLOADS &&
            url != NULL && !strncmp(url, "#app-download-", 14)) {
        app_downloads_command(g_window, url);
        return 1;
    }
    if (url == NULL || url[0] == '\0') return 0;
    if (AppUrlRouter_ClassifyScheme(url) == APP_URL_SCHEME_FILE ||
            AppUrlRouter_LooksLikeLocalPathOrFileUrl(url)) {
        char norm_file[APP_URL_MAX];
        char local_path[APP_URL_MAX];
        int trusted_local_nav;

        /* Strict security boundary: remote web documents/scripts/forms/redirects
         * may NEVER navigate to local file:// paths. Only direct user address
         * entry, CLI startup, or trusted positron://history records are allowed. */
        trusted_local_nav = (source == APP_NAV_SOURCE_ADDRESS ||
                source == APP_NAV_SOURCE_STARTUP ||
                (source == APP_NAV_SOURCE_DOCUMENT &&
                g_page_kind == APP_I18N_PAGE_HISTORY));
        if (!trusted_local_nav ||
                AppUrlRouter_NormalizeFileUrl(url, norm_file, sizeof(norm_file)) != 0 ||
                AppUrlRouter_FileUrlToLocalPath(norm_file, local_path,
                sizeof(local_path)) != 0) {
            app_set_address(g_current_url);
            return 0;
        }
        if (!g_headless_mode && AppMediaLoader_IsMediaUrl(norm_file)) {
            if (app_media_open_target(hwnd, local_path, 1)) {
                app_set_address(g_current_url);
                return 1;
            }
        }
        app_set_status(APP_TEXT_STATUS_ADDRESS_INVALID);
        app_set_address(g_current_url);
        return 0;
    }
    if (g_media_player != NULL) {
        app_media_close_active();
    }
    if (AppUrlRouter_ClassifyScheme(url) == APP_URL_SCHEME_APP &&
            (g_app.tab_id != g_runtime_tab_id ||
            (AppRuntimeApp_RequiresSql(g_runtime_app) && !AppRuntimeApp_SqlReady(g_runtime_app)) ||
            ((source == APP_NAV_SOURCE_DOCUMENT || source == APP_NAV_SOURCE_SCRIPT ||
            source == APP_NAV_SOURCE_FORM || source == APP_NAV_SOURCE_REDIRECT) &&
            AppUrlRouter_ClassifyScheme(g_current_url) != APP_URL_SCHEME_APP)))
        return 0;
    if (history_mode == APP_HISTORY_TARGET) {
        same_document = app_history_traverse(hwnd, history_target);
        if (same_document != 0) return same_document > 0;
    }
    if (AppUrlRouter_ClassifyScheme(url) == APP_URL_SCHEME_POSITRON) {
        if (AppInternalPages_Resolve(url, source, &route) != 0) {
            app_set_address(g_current_url);
            return 0;
        }
        if (route.kind == APP_INTERNAL_COMMAND) {
            return PostMessage(hwnd, WM_CLOSE, 0, 0) ? 1 : 0;
        }
        g_tab->download_save_pending = 0;
        if (g_page_kind == APP_I18N_PAGE_DOWNLOADS && route.page_kind != APP_I18N_PAGE_DOWNLOADS)
            AppDownloadPrepare_Cancel(g_tab->download_prepare);
        if (history_mode == APP_HISTORY_NEW ||
                history_mode == APP_HISTORY_REPLACE) {
            same_document = app_navigate_fragment(hwnd, route.url,
                    history_mode == APP_HISTORY_REPLACE);
            if (same_document != 0) return same_document > 0;
        }
        if (g_navigation_request != NULL &&
                app_navigation_cancel_active() != 0) {
            app_set_address(g_current_url);
            return 0;
        }
        return app_load_local_page(hwnd, route.url, history_mode,
                history_target);
    }
    if (history_mode == APP_HISTORY_NEW ||
            history_mode == APP_HISTORY_REPLACE) {
        same_document = app_navigate_fragment(hwnd, url,
                history_mode == APP_HISTORY_REPLACE);
        if (same_document != 0) return same_document > 0;
    }
    if (app_canonicalize_url(g_current_url, url, canonical,
            sizeof(canonical)) != 0) {
#ifdef _DEBUG
        app_navigation_debug_log_url("reject", url, "canonicalize");
#endif
        app_set_address(g_current_url);
        return 0;
    }
    if (!g_headless_mode && source != APP_NAV_SOURCE_HISTORY &&
            AppMediaLoader_IsMediaUrl(canonical)) {
        if (app_media_open_target(hwnd, canonical, 0)) {
            app_set_address(canonical);
            return 1;
        }
    }
    if (g_page_kind == APP_I18N_PAGE_DOWNLOADS)
        AppDownloadPrepare_Cancel(g_tab->download_prepare);
    g_tab->download_save_pending = 0;
    return app_navigation_start(hwnd, canonical,
            (source == APP_NAV_SOURCE_ADDRESS ||
            source == APP_NAV_SOURCE_MENU ||
            source == APP_NAV_SOURCE_STARTUP ||
            source == APP_NAV_SOURCE_HISTORY) ? canonical :
            (app_cookie_is_http_url(g_current_url) ? g_current_url : NULL),
            PCORE_FORM_METHOD_GET,
            NULL, 0, NULL, history_mode, history_target);
}

#ifdef _DEBUG
static int app_history_debug_eval(const char *source)
{
    return AppScript_Evaluate(g_script, source, (int) strlen(source));
}

static LRESULT CALLBACK app_history_debug_window_proc(HWND hwnd, UINT message,
        WPARAM wparam, LPARAM lparam)
{
    if (message == WM_PAINT) ++g_scroll_debug_paints;
    /* Use production command/submission dispatch, but not WM_CREATE's Shell
     * fullscreen setup in this independent hidden viewport. */
    if (message == WM_NULL) {
        g_script_debug_probes++;
        return 0;
    }
    if (message == WM_TIMER && wparam >= APP_NAV_SCRIPT_TIMER_BASE) {
        if (g_navigation_request != NULL &&
                g_navigation_request->script_timer_id == (UINT) wparam)
            g_script_debug_ticks++;
        return app_window_proc(hwnd, message, wparam, lparam);
    }
    if (message == APP_WM_ADDRESS_GO || message == APP_WM_ADDRESS_CANCEL ||
            (message == WM_COMMAND && (HWND) lparam == g_address))
        return app_window_proc(hwnd, message, wparam, lparam);
    return app_page_window_proc(hwnd, message, wparam, lparam);
}

static int app_script_scheduling_debug_prepare(HWND viewport, const char *url)
{
    static const char response[] =
            "<html><head><title>initial</title>"
            "<script>window.__appScriptOrder='a';"
            "document.getElementById('result').textContent='first';</script>"
            "<script>var broken=;</script>"
            "<script>__appScriptOrder+='b';"
            "document.getElementById('result').textContent=__appScriptOrder;</script>"
            "</head><body><div id='result'>initial</div></body></html>";
    AppNavigationRequest *request;

    if (!app_load_page_from(viewport, url, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_ADDRESS)) return 1;
    request = g_navigation_request;
    if (request == NULL || request->worker_thread == NULL ||
            WaitForSingleObject(request->worker_thread, 10000) != WAIT_OBJECT_0)
        return 1;
    CloseHandle(request->worker_thread);
    request->worker_thread = NULL;
    if (PBrowser_NavigationResourceSetData(request->resource_transaction,
            request->resource_index, response, sizeof(response) - 1) != PBROWSER_OK ||
            app_navigation_parse_document(request) != 0 ||
            app_navigation_advance(viewport, request) != 0 ||
            request->commit_stage != APP_NAV_COMMIT_SCRIPT_INIT ||
            request->script_timer_id == 0 || request->script_candidate == NULL)
        return 1;
    return 0;
}

/* Pump only at the fixture's outer dispatch boundary, never inside a DLL
 * evaluation or callback. A posted input probe precedes each real timer. */
static int app_script_scheduling_debug_tick(HWND viewport)
{
    unsigned int probes;
    unsigned int ticks;
    DWORD started;
    MSG message;

    probes = g_script_debug_probes;
    ticks = g_script_debug_ticks;
    started = GetTickCount();
    if (!PostMessage(viewport, WM_NULL, 0, 0)) return 1;
    while (g_script_debug_ticks == ticks) {
        if ((DWORD) (GetTickCount() - started) > 10000UL) return 1;
        if (PeekMessage(&message, viewport, 0, 0, PM_REMOVE))
            app_dispatch_ui_message(&message);
        else Sleep(1);
    }
    return g_script_debug_probes == probes ? 1 : 0;
}

static int app_script_scheduling_debug_check(HWND viewport)
{
    AppNavigationRequest *request;
    HANDLE document;
    UINT stale_timer;
    int count;
    int steps;
    int phase;
    int result;
    int saved_width;
    int saved_height;
    char title[64];
    char message[128];
    WCHAR actual[APP_HOST_TITLE_MAX];

    document = g_document;
    saved_width = g_page_width;
    saved_height = g_page_height;
    count = PBrowser_HistoryCount(g_history);
    result = 1;
    phase = 1;
    g_script_debug_single_step = 1;
    if (app_script_scheduling_debug_prepare(viewport,
            "https://example.com/stepped-cancel") != 0) goto done;
    request = g_navigation_request;
    if (AppScript_Evaluate(request->script_candidate, "throw 1;", 8) ==
            PSCRIPT_OK || app_script_scheduling_debug_tick(viewport) != 0 ||
            g_navigation_request != request || g_document != document) goto done;
    stale_timer = request->script_timer_id;
    if (app_navigation_cancel_active() != 0 || g_navigation_request != NULL ||
            g_retired_navigation != NULL || g_document != document) goto done;
    phase = 2;
    if (app_script_scheduling_debug_prepare(viewport,
            "https://example.com/stepped-close") != 0) goto done;
    request = g_navigation_request;
    SendMessage(viewport, WM_TIMER, stale_timer, 0);
    if (g_navigation_request != request ||
            request->commit_stage != APP_NAV_COMMIT_SCRIPT_INIT) goto done;
    g_navigation_closing = 1;
    app_navigation_cancel_all();
    g_navigation_closing = 0;
    if (g_navigation_request != NULL || g_retired_navigation != NULL ||
            g_document != document || PBrowser_HistoryCount(g_history) != count)
        goto done;
    phase = 3;
    if (app_script_scheduling_debug_prepare(viewport,
            "https://example.com/stepped-complete") != 0) goto done;
    request = g_navigation_request;
    AppAddressBar_BeginEdit(g_address_bar);
    SetWindowTextW(g_address, L"https://example.com/unsubmitted-script-edit");
    SendMessage(g_address, EM_SETSEL, 3, 7);
    /* Simulate rotation/SIP while bootstrap is frozen. */
    g_page_width = saved_width + 24;
    g_page_height = saved_height + 16;
    steps = 0;
    while (request->commit_stage == APP_NAV_COMMIT_SCRIPT_INIT) {
        if (++steps > (int) PBROWSER_SCRIPT_BOOTSTRAP_MAX_STEPS ||
                app_script_scheduling_debug_tick(viewport) != 0 ||
                g_navigation_request != request || g_document != document ||
                PBrowser_HistoryCount(g_history) != count ||
                PCore_DocumentTitle(request->document_candidate, title,
                sizeof(title), NULL) != 0 || strcmp(title, "initial")) goto done;
    }
    phase = 4;
    /* A viewport change while the private session was frozen must be applied
     * before the first author program, not by calling pending session APIs. */
    if (request->commit_stage != APP_NAV_COMMIT_SCRIPT_EXECUTE ||
            app_script_scheduling_debug_tick(viewport) != 0 ||
            g_navigation_request != request || g_document != document ||
            PCore_NodeTextContentById(request->document_candidate, "result", title,
            sizeof(title), NULL) != 0 || strcmp(title, "first")) goto done;
    {
        int effective_dpi;
        int expected_w;
        int expected_h;

        effective_dpi = app_effective_page_dpi(1);
        expected_w = MulDiv(g_page_width, 96, effective_dpi);
        expected_h = MulDiv(g_page_height, 96, effective_dpi);
        _snprintf(message, sizeof(message) - 1,
                "if(Math.abs(innerWidth-%d)>1||Math.abs(innerHeight-%d)>1)throw 1;",
                expected_w, expected_h);
    }
    message[sizeof(message) - 1] = '\0';
    if (AppScript_Evaluate(request->script_candidate, message,
            (int) strlen(message)) != PSCRIPT_OK) goto done;
    g_page_width = saved_width;
    g_page_height = saved_height;
    steps = 0;
    while (g_navigation_request != NULL) {
        if (++steps > 6 || app_script_scheduling_debug_tick(viewport) != 0)
            goto done;
    }
    phase = 5;
    if (g_document == document || g_script == NULL ||
            PBrowser_HistoryCount(g_history) != count + 1 ||
            PCore_NodeTextContentById(g_document, "result", title,
            sizeof(title), NULL) != 0 ||
            strcmp(title, "ab") ||
            app_history_debug_eval("if(__appScriptOrder!=='ab')throw 1;") !=
            PSCRIPT_OK) goto done;
    GetWindowTextW(g_address, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(actual, L"https://example.com/unsubmitted-script-edit") ||
            (DWORD) SendMessage(g_address, EM_GETSEL, 0, 0) != MAKELONG(3, 7))
        goto done;
    AppAddressBar_EndEdit(g_address_bar);
    result = 0;
done:
    g_script_debug_single_step = 0;
    g_page_width = saved_width;
    g_page_height = saved_height;
    g_navigation_closing = 0;
    _snprintf(message, sizeof(message) - 1,
            "positron script-scheduling selftest %s phase=%d\r\n",
            result == 0 ? "OK" : "FAILED", phase);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
    return result;
}

/* Run the real route/start/cancel/rollback/commit adapters against a parked
 * worker and Browser-owned resources. The HTTP response below is a fixture,
 * not a second navigation implementation; no live network is contacted. */
static int app_fragment_pending_debug_check(HWND viewport, int chapter_y)
{
    static const char response[] =
            "<html><head><title>Page B</title></head><body>completed B</body></html>";
    AppNavigationRequest *pending;
    AppNavigationRequest *replacement;
    HANDLE document;
    AppScriptContext *script;
    LONG generation;
    int phase;
    int count;
    int result;
    WCHAR caption[APP_HOST_TITLE_MAX];
    WCHAR actual[APP_HOST_TITLE_MAX];
    WCHAR expected[APP_HOST_TITLE_MAX];
    unsigned long layouts;
    PHttpObserverEvent event;
    MSG input_message;
    char message[128];

    result = 1;
    phase = 0;
    document = g_document;
    script = g_script;
    g_window = viewport;
    if (app_create_controls(viewport) != 0) goto done;
    AppAddressBar_Move(g_address_bar, 240, 32, 96);
    g_navigation_debug_worker_gate = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (g_address == NULL || g_navigation_debug_worker_gate == NULL) goto done;
    /* The transport is deliberately replaced only within this Debug fixture. */
    g_http_initialized = 1;
    SetWindowTextW(viewport, L"Page A");
    phase = 1;
    if (!app_load_page_from(viewport, "https://example.com/pending-b",
            APP_HISTORY_NEW, -1, APP_NAV_SOURCE_ADDRESS)) goto done;
    pending = g_navigation_request;
    generation = g_navigation_generation;
    if (pending == NULL || pending->loading_phase != APP_LOADING_REQUEST) goto done;
    layouts = g_page_layout_count;
    memset(&event, 0, sizeof(event));
    event.size = sizeof(event);
    event.version = PHTTP_OBSERVER_VERSION;
    event.phase = PHTTP_PHASE_RECEIVING_BODY;
    event.received = 12;
    event.total = -1;
    app_navigation_http_progress(&event, pending);
    app_navigation_loading_render(pending);
    GetWindowTextW(viewport, actual, APP_HOST_TITLE_MAX);
    if (pending->loading_phase != APP_LOADING_RECEIVE ||
            AppLoading_Format(APP_LOADING_RECEIVE, expected,
            APP_HOST_TITLE_MAX) == 0 || wcscmp(actual, expected) ||
            g_page_layout_count != layouts) goto done;
    GetWindowTextW(viewport, caption, APP_HOST_TITLE_MAX);
    if (pending == NULL || pending->worker_thread == NULL ||
            app_navigation_pending_count(pending) != 1 ||
            !app_load_page_from(viewport, "#chapter", APP_HISTORY_NEW,
            -1, APP_NAV_SOURCE_DOCUMENT) || g_navigation_request != pending ||
            g_retired_navigation != NULL || g_navigation_generation != generation ||
            app_navigation_is_cancelled(pending) || !app_navigation_can_apply(pending) ||
            g_document != document || g_script != script || g_scroll_y != chapter_y ||
            strcmp(pending->committed_url, g_current_url)) goto done;
    GetWindowTextW(viewport, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(caption, actual) || wcscmp(pending->committed_caption, L"Page A")) goto done;
    GetWindowTextW(g_address, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(actual, L"https://example.com/pending-b")) goto done;
    count = PBrowser_HistoryCount(g_history);
    if (!app_load_page_from(viewport, g_current_url, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_DOCUMENT) || PBrowser_HistoryCount(g_history) != count ||
            !app_load_page_from(viewport, "#missing", APP_HISTORY_REPLACE,
            -1, APP_NAV_SOURCE_DOCUMENT) || g_scroll_y != chapter_y ||
            !app_load_page_from(viewport, "#chapter", APP_HISTORY_REPLACE,
            -1, APP_NAV_SOURCE_DOCUMENT) || g_navigation_request != pending ||
            app_navigation_is_cancelled(pending)) goto done;
    phase = 2;
    if (app_history_debug_eval("history.replaceState(null,'','#legacy');") !=
            PSCRIPT_OK || strcmp(pending->committed_url, g_current_url) ||
            g_navigation_request != pending || app_navigation_is_cancelled(pending)) goto done;
    /* Failure restores A's most recent location, not the pre-load URL. */
    SetEvent(g_navigation_debug_worker_gate);
    app_navigation_finish(pending, 0);
    GetWindowTextW(g_address, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(actual, L"https://example.com/other#legacy") ||
            g_document != document || g_script != script || g_navigation_request != NULL) goto done;
    GetWindowTextW(viewport, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(actual, L"Page A")) goto done;
    phase = 3;
    ResetEvent(g_navigation_debug_worker_gate);
    if (!app_load_page_from(viewport, "https://example.com/pending-b",
            APP_HISTORY_NEW, -1, APP_NAV_SOURCE_ADDRESS)) goto done;
    pending = g_navigation_request;
    if (!app_load_page_from(viewport, "#chapter", APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_DOCUMENT) || g_navigation_request != pending) goto done;
    /* An actual HTTP(S) route C supersedes B. B's late continuation is stale
     * and must not restore the address/title over C's loading UI. */
    AppAddressBar_BeginEdit(g_address_bar);
    SetWindowTextW(g_address, L"https://example.com/replacement-c");
    memset(&input_message, 0, sizeof(input_message));
    input_message.hwnd = g_address;
    input_message.message = WM_KEYDOWN;
    input_message.wParam = VK_RETURN;
    app_dispatch_ui_message(&input_message);
    if (!PeekMessage(&input_message, viewport, APP_WM_ADDRESS_GO,
            APP_WM_ADDRESS_GO, PM_REMOVE)) goto done;
    app_dispatch_ui_message(&input_message);
    AppAddressBar_EndEdit(g_address_bar);
    replacement = g_navigation_request;
    if (replacement == NULL || replacement == pending ||
            g_retired_navigation != pending || !app_navigation_is_cancelled(pending) ||
            app_navigation_can_apply(pending) || app_navigation_advance(viewport, pending) != -1 ||
            g_document != document || strcmp(replacement->committed_url, g_current_url)) goto done;
    GetWindowTextW(viewport, caption, APP_HOST_TITLE_MAX);
    event.received = 99;
    event.total = 100;
    app_navigation_http_progress(&event, pending);
    app_navigation_loading_render(pending);
    GetWindowTextW(viewport, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(actual, caption) ||
            replacement->loading_phase != APP_LOADING_REQUEST) goto done;
    SetEvent(g_navigation_debug_worker_gate);
    app_navigation_remove_retired(pending);
    app_navigation_finish(pending, 0);
    GetWindowTextW(g_address, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(actual, L"https://example.com/replacement-c") ||
            g_navigation_request != replacement) goto done;
    app_navigation_finish(replacement, 0);
    GetWindowTextW(g_address, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(actual, L"https://example.com/other#chapter") || g_document != document) goto done;
    phase = 4;
    ResetEvent(g_navigation_debug_worker_gate);
    if (!app_load_page_from(viewport, "https://example.com/pending-b",
            APP_HISTORY_NEW, -1, APP_NAV_SOURCE_ADDRESS)) goto done;
    pending = g_navigation_request;
    generation = g_navigation_generation;
    count = PBrowser_HistoryCount(g_history);
    memset(&input_message, 0, sizeof(input_message));
    input_message.hwnd = AppAddressBar_View(g_address_bar);
    input_message.message = WM_LBUTTONDOWN;
    input_message.wParam = MK_LBUTTON;
    input_message.lParam = MAKELPARAM(8, 8);
    app_dispatch_ui_message(&input_message);
    input_message.message = WM_LBUTTONUP;
    input_message.wParam = 0;
    app_dispatch_ui_message(&input_message);
    SetWindowTextW(g_address, L"https://example.com/not-submitted");
    SendMessage(g_address, EM_SETSEL, 3, 7);
    if (g_navigation_request != pending || g_navigation_generation != generation ||
            app_navigation_is_cancelled(pending) || !app_navigation_can_apply(pending) ||
            PBrowser_HistoryCount(g_history) != count || g_document != document ||
            g_script != script || PeekMessage(&input_message, viewport,
            APP_WM_ADDRESS_GO, APP_WM_ADDRESS_GO, PM_NOREMOVE)) goto done;
    if (!app_load_page_from(viewport, "#legacy", APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_DOCUMENT) || g_navigation_request != pending) goto done;
    count = PBrowser_HistoryCount(g_history);
    SetEvent(g_navigation_debug_worker_gate);
    if (WaitForSingleObject(pending->worker_thread, 10000) != WAIT_OBJECT_0) goto done;
    CloseHandle(pending->worker_thread);
    pending->worker_thread = NULL;
    if (PBrowser_NavigationResourceSetData(pending->resource_transaction,
            pending->resource_index, response, sizeof(response) - 1) != PBROWSER_OK ||
            app_navigation_parse_document(pending) != 0 ||
            app_navigation_advance(viewport, pending) != 1 ||
            g_document == document || g_script != NULL ||
            strcmp(g_current_url, "https://example.com/pending-b") ||
            PBrowser_HistoryCount(g_history) != count + 1) goto done;
    app_navigation_finish(pending, 1);
    GetWindowTextW(g_address, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(actual, L"https://example.com/not-submitted") ||
            (DWORD) SendMessage(g_address, EM_GETSEL, 0, 0) != MAKELONG(3, 7) ||
            g_navigation_request != NULL || g_retired_navigation != NULL) goto done;
    AppAddressBar_EndEdit(g_address_bar);
    GetWindowTextW(g_address, actual, APP_HOST_TITLE_MAX);
    if (wcscmp(actual, L"https://example.com/pending-b")) goto done;
    GetWindowTextW(viewport, actual, APP_HOST_TITLE_MAX);
    if (AppI18n_LoadString(APP_TEXT_APP_TITLE, expected,
            APP_HOST_TITLE_MAX) <= 0 || wcscmp(actual, expected)) goto done;
    phase = 5;
    if (app_script_scheduling_debug_check(viewport) != 0) goto done;
    result = 0;
done:
    if (g_navigation_debug_worker_gate != NULL) SetEvent(g_navigation_debug_worker_gate);
    if (g_navigation_request != NULL) app_navigation_finish(g_navigation_request, 0);
    while (g_retired_navigation != NULL) {
        pending = g_retired_navigation;
        app_navigation_remove_retired(pending);
        app_navigation_finish(pending, 0);
    }
    if (g_navigation_debug_worker_gate != NULL) CloseHandle(g_navigation_debug_worker_gate);
    g_navigation_debug_worker_gate = NULL;
    AppAddressBar_Destroy(g_address_bar);
    g_address_bar = NULL;
    g_address = NULL;
    g_window = NULL;
    g_http_initialized = 0;
    _snprintf(message, sizeof(message) - 1,
            "positron fragment-pending selftest %s phase=%d\r\n",
            result == 0 ? "OK" : "FAILED", phase);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
    return result;
}

/* Exercise the real EXE adapters with an independent page/history and a
 * hidden native viewport. No network, live history or Release fixture. */
static int app_history_debug_check(int scroll_only)
{
    static const char html[] =
            "<html><body style='margin:0'><a id='panlink' href='#chapter' "
            "style='display:block;width:100px;height:24px'>link</a>"
            "<div style='height:700px'>top</div>"
            "<h2 id='chapter'>chapter</h2>"
            "<p>Saved visits<br><a href='https://www.iana.org/help/example-domains'>"
            "Example Domains</a><br>https://www.iana.org/help/example-domains"
            "<br>2026-10-06 15:15:32 UTC</p>"
            "<p>No older records remain after this page. Reload newest returns "
            "to the latest records.</p>"
            "<p>https://www.iana.org/help/example-domains?long-query=abcdefghijklmnopqrstuvwxyz"
            "</p>"
            "<a name='legacy' style='display:block;height:24px'>legacy</a>"
            "<div style='height:700px;width:600px'>tail</div></body></html>";
    AppHostContext *saved;
    AppScriptHostCallbacks callbacks;
    HANDLE document;
    AppScriptContext *script;
    HWND viewport;
    WNDCLASSW pointer_class;
    int result;
    int x;
    int y;
    int chapter_x;
    int chapter_y;
    int phase;
    char message[192];

    saved = (AppHostContext *) malloc(sizeof(*saved));
    if (saved == NULL) return 1;
    memcpy(saved, &g_app, sizeof(*saved));
    AppHostContext_Init(&g_app);
    g_instance = saved->instance;
    g_dpi = 96;
    result = 1;
    phase = 0;
    memset(&pointer_class, 0, sizeof(pointer_class));
    pointer_class.lpfnWndProc = app_history_debug_window_proc;
    pointer_class.hInstance = g_instance;
    pointer_class.lpszClassName = L"PositronPointerSelftest";
    (void) RegisterClassW(&pointer_class);
    viewport = CreateWindowW(L"PositronPointerSelftest", L"", WS_POPUP, 0, 0, 120, 80,
            NULL, NULL, g_instance, NULL);
    g_page_window = viewport;
    g_page_width = 120;
    g_page_height = 80;
    g_history = PBrowser_HistoryCreate();
    g_document = PCore_ParseHTML(html, (unsigned int) strlen(html));
    if (viewport == NULL || g_history == NULL || g_document == NULL)
        goto done;
    PCore_SetDeviceViewport(120, 80, 96);
    if (PCore_StyleDocumentEx2(g_document, NULL, "https://example.com/",
            AppResources_Resolve, NULL, NULL, NULL) != 0 ||
            PCore_LayoutDocument(g_document, 120, 80) != 0) goto done;
    g_document_width = PCore_DocumentWidth(g_document);
    g_document_height = PCore_DocumentHeight(g_document);
    if (PCore_FragmentInfoByToken(g_document, "chapter", &chapter_x,
            &chapter_y, NULL, NULL) != 0 || chapter_y < 100 ||
            PCore_FragmentInfoByToken(g_document, "legacy", &x, &y,
            NULL, NULL) != 0 ||
            PBrowser_HistoryCommitNavigation(g_history,
            "https://example.com/", PBROWSER_HISTORY_METHOD_GET,
            PBROWSER_HISTORY_TARGET_NEW) != PBROWSER_OK) goto done;
    app_copy_text(g_current_url, sizeof(g_current_url),
            "https://example.com/");
    app_history_bind_page();
    if (scroll_only) {
        result = app_scroll_paint_debug_check();
        goto done;
    }
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.size = sizeof(callbacks);
    callbacks.pw = &g_app;
    callbacks.navigate = app_script_navigate;
    callbacks.scroll = app_script_scroll;
    g_script = AppScript_Create(g_document, g_current_url, 1, 0, 1,
            "null", 120, 80, 96, &callbacks);
    if (g_script == NULL) goto done;
    if (app_scroll_paint_debug_check() != 0 ||
            app_pointer_debug_check() != 0) goto done;
    phase = 1;
    document = g_document;
    script = g_script;
    if (app_history_debug_eval(
            "var kept=17,pops=0,hashes=0,unloads=0;"
            "addEventListener('popstate',function(e){pops++;});"
            "addEventListener('beforeunload',function(e){unloads++;});"
            "addEventListener('hashchange',function(e){hashes++;});")
            != PSCRIPT_OK) goto done;
    (void) app_scroll_to_position(viewport, 32, 41);
    phase = 2;
    if (app_history_debug_eval(
            "history.pushState({n:1},'', '/other');") != PSCRIPT_OK ||
            PBrowser_HistoryIndex(g_history) != 1) goto done;
    (void) app_scroll_to_position(viewport, 5, 250);
    phase = 3;
    if (app_history_traverse(NULL, 0) != 1 || g_document != document ||
            g_script != script || g_scroll_x != 32 || g_scroll_y != 41 ||
            app_history_debug_eval(
            "if(kept!==17||pops!==1||history.state!==null||"
            "location.href!=='https://example.com/'||pageYOffset!==41)"
            "throw Error('back');") != PSCRIPT_OK) goto done;
    phase = 4;
    if (app_history_traverse(NULL, 1) != 1 || g_scroll_x != 5 ||
            g_scroll_y != 250 || app_history_debug_eval(
            "if(pops!==2||history.state.n!==1)throw Error('forward');"
            "history.scrollRestoration='manual';") != PSCRIPT_OK ||
            app_history_traverse(NULL, 0) != 1 || g_scroll_y != 250)
        goto done;
    phase = 5;
    if (app_history_debug_eval(
            "history.scrollRestoration='auto';") != PSCRIPT_OK ||
            app_history_traverse(NULL, 1) != 1 ||
            app_navigate_fragment(NULL, "#chapter", 0) != 1 ||
            g_document != document || g_script != script ||
            g_scroll_x != chapter_x || g_scroll_y != chapter_y ||
            PBrowser_HistoryCount(g_history) != 3 ||
            app_history_debug_eval(
            "if(hashes!==1||location.hash!=='#chapter'||pops!==4||unloads!==0)"
            "throw Error('fragment');") != PSCRIPT_OK) goto done;
    phase = 6;
    if (app_navigate_fragment(NULL, "#chapter", 0) != 1 ||
            PBrowser_HistoryCount(g_history) != 3 ||
            app_navigate_fragment(NULL, "#missing", 1) != 1 ||
            g_scroll_y != chapter_y ||
            app_navigate_fragment(NULL, "#", 1) != 1 ||
            g_scroll_x != 0 || g_scroll_y != 0) goto done;
    phase = 7;
    if (PCore_FragmentInfoByToken(g_document, "legacy", &x, &y,
            NULL, NULL) != 0 ||
            app_navigate_fragment(NULL, "#legacy", 1) != 1 ||
            g_scroll_y != y ||
            app_navigate_fragment(NULL, "https://other.example/#chapter", 0)
            != 0) goto done;
    phase = 8;
    /* A displayed non-history page must neither reuse old same-document
     * entries nor overwrite their viewport. */
    g_app.history_document_id = 0;
    if (app_history_traverse(NULL, 1) != 0 ||
            app_navigate_fragment(NULL, "#chapter", 0) != 0) goto done;
    /* A reloaded document receives a fresh Browser identity but preserves
     * the entry's saved viewport. Old pushState siblings must reload. */
    app_history_bind_page();
    (void) app_scroll_to_position(viewport, 19, 123);
    app_history_save_scroll();
    if (PBrowser_HistoryCommitTargetDocument(g_history,
            PBrowser_HistoryIndex(g_history)) != PBROWSER_OK) goto done;
    app_history_bind_page();
    (void) app_scroll_to_position(viewport, 0, 0);
    app_history_restore_scroll(PBrowser_HistoryIndex(g_history));
    if (g_scroll_x != 19 || g_scroll_y != 123 ||
            app_history_traverse(NULL, 1) != 0) goto done;
    phase = 9;
    if (app_fragment_pending_debug_check(viewport, chapter_y) != 0) goto done;
    result = 0;
done:
    app_page_pointer_cancel(viewport);
    if (result != 0) {
        _snprintf(message, sizeof(message) - 1,
                "positron history check phase=%d scroll=%d,%d extent=%d,%d "
                "index=%d count=%d\r\n", phase, g_scroll_x, g_scroll_y,
                g_document_width, g_document_height,
                PBrowser_HistoryIndex(g_history), PBrowser_HistoryCount(g_history));
        message[sizeof(message) - 1] = '\0';
        AppDebug_Log(message);
    }
    AppHostContext_ReleasePage(&g_app);
    PBrowser_HistoryDestroy(g_history);
    if (viewport != NULL) DestroyWindow(viewport);
    memcpy(&g_app, saved, sizeof(g_app));
    free(saved);
    PCore_SetDeviceViewport(g_page_width > 0 ? g_page_width : 1,
            g_page_height > 0 ? g_page_height : 1, g_dpi);
    if (!scroll_only)
        AppDebug_Log(result == 0 ? "positron history selftest OK\r\n" :
                "positron history selftest FAILED\r\n");
    return result;
}
#endif

static int app_load_page(HWND hwnd, const char *url, int history_mode,
        int history_target)
{
    return app_load_page_from(hwnd, url, history_mode, history_target,
            APP_NAV_SOURCE_DOCUMENT);
}

static int app_load_form_request(HWND hwnd, const AppFormRequest *request)
{
    char canonical[APP_URL_MAX];

    if (request == NULL || !request->valid || request->target_url[0] == '\0' ||
            request->method == PCORE_FORM_METHOD_DIALOG) {
        return 0;
    }
    if (request->method == PCORE_FORM_METHOD_GET) {
        return app_load_page_from(hwnd, request->target_url,
                APP_HISTORY_NEW, -1, APP_NAV_SOURCE_FORM);
    }
    if (app_page_kind(request->target_url) != 0 ||
            app_canonicalize_url(g_current_url, request->target_url,
            canonical, sizeof(canonical)) != 0) {
        app_restore_page_status();
        return 0;
    }
    return app_navigation_start(hwnd, canonical,
            app_cookie_is_http_url(g_current_url) ? g_current_url : NULL,
            request->method,
            request->body, request->body_bytes, request->content_type,
            APP_HISTORY_NEW, -1);
}

static void app_apply_form_request(int result, AppFormRequest *request)
{
    int closed;

    if (request == NULL) {
        app_set_status(APP_TEXT_STATUS_FORM_FAILED);
        return;
    }
    if (result == APP_FORMS_RESULT_INVALID) {
        app_set_status(APP_TEXT_STATUS_FORM_INVALID);
        AppForms_ClearRequest(request);
        return;
    }
    if (result == APP_FORMS_RESULT_UNSUPPORTED) {
        app_set_status(APP_TEXT_STATUS_FORM_UNSUPPORTED);
        AppForms_ClearRequest(request);
        return;
    }
    if (result != APP_FORMS_RESULT_OK || !request->valid) {
        app_set_status(APP_TEXT_STATUS_FORM_FAILED);
        AppForms_ClearRequest(request);
        return;
    }
    if (request->method == PCORE_FORM_METHOD_DIALOG) {
        closed = 0;
        if (g_script == NULL || AppScript_CloseDialog(g_script,
                request->dialog_id, request->return_value, &closed) != 0 ||
                !closed) {
            app_set_status(APP_TEXT_STATUS_FORM_UNSUPPORTED);
        } else {
            app_script_schedule_refresh(&g_app, g_script, 0);
        }
        AppForms_ClearRequest(request);
        return;
    }
    if (!app_load_form_request(g_window, request)) {
        app_set_status(APP_TEXT_STATUS_FORM_FAILED);
    }
    AppForms_ClearRequest(request);
}

static void app_handle_form_submit(void *pw, int document_x,
        int document_y, int validation_valid)
{
    AppFormsAdapter adapter;
    AppFormRequest request;
    int result;

    if (pw != &g_app || g_document == NULL) {
        return;
    }
    if (!validation_valid) {
        PCoreFormValidationInfo validation;

        memset(&validation, 0, sizeof(validation));
        if (PCore_FormValidationAt(g_document, document_x, document_y,
                &validation) == 1) {
            app_handle_invalid_validation(&validation);
        } else {
            app_set_status(APP_TEXT_STATUS_FORM_INVALID);
        }
        return;
    }
    app_forms_adapter_init(&adapter);
    AppForms_InitRequest(&request);
    result = AppForms_BuildAt(g_document, g_current_url, document_x,
            document_y, &adapter, &request);
    app_apply_form_request(result, &request);
}

static void app_handle_form_enter(void *pw, unsigned int text_index)
{
    AppFormsAdapter adapter;
    AppFormRequest request;
    PCoreFormSubmissionInfo submission;
    PCoreTextInputInfo text_info;
    char action_probe[1];
    char body_probe[1];
    int result;
    int default_allowed;
    int event_result;
    int event_x;
    int event_y;

    if (pw != &g_app || g_document == NULL) {
        return;
    }
    /* Trusted history markup owns exactly one text input. This is an app
     * search command, not a synthetic form submission or page navigation. */
    if (g_page_kind == APP_I18N_PAGE_HISTORY && text_index == 0) {
        (void) app_visits_search_command(g_window, "#app-visits-search");
        return;
    }
    memset(&submission, 0, sizeof(submission));
    action_probe[0] = '\0';
    body_probe[0] = '\0';
    result = PCore_FormSubmissionForTextInput(g_document, text_index,
            &submission, action_probe, sizeof(action_probe), body_probe,
            sizeof(body_probe));
    if (result == 0 || result == 2) {
        return;
    }
    if (result == 5) {
        app_handle_invalid_form(text_index);
        return;
    }
    if (result != 1 && result != 3 && result != 4 && result != 6) {
        app_set_status(APP_TEXT_STATUS_FORM_FAILED);
        return;
    }
    memset(&text_info, 0, sizeof(text_info));
    if (PCore_TextInputInfo(g_document, text_index, &text_info, NULL, 0) != 0 ||
            text_info.width <= 0 || text_info.height <= 0) {
        app_set_status(APP_TEXT_STATUS_FORM_FAILED);
        return;
    }
    event_x = text_info.x + text_info.width / 2;
    event_y = text_info.y + text_info.height / 2;
    default_allowed = 1;
    if (g_script != NULL) {
        event_result = AppScript_DispatchFormEvent(g_script, event_x,
                event_y, "submit", &default_allowed);
        if (event_result != 0) {
            app_set_status(APP_TEXT_STATUS_FORM_FAILED);
            return;
        }
    } else {
        event_result = PCore_EventDispatchAt(g_document, event_x, event_y,
                "submit", 1, 1, &default_allowed);
        if (event_result < 0) {
            app_set_status(APP_TEXT_STATUS_FORM_FAILED);
            return;
        }
    }
    if (!default_allowed) {
        return;
    }
    app_forms_adapter_init(&adapter);
    AppForms_InitRequest(&request);
    result = AppForms_BuildForTextInput(g_document, g_current_url,
            text_index, &adapter, &request);
    app_apply_form_request(result, &request);
}

static void app_handle_invalid_form(unsigned int text_index)
{
    PCoreFormValidationInfo validation;
    int result;

    if (g_document == NULL) {
        return;
    }
    memset(&validation, 0, sizeof(validation));
    result = PCore_FormValidationForTextInput(g_document, text_index,
            &validation);
    if (!result || validation.valid || validation.invalid_count <= 0) {
        app_set_status(APP_TEXT_STATUS_FORM_FAILED);
        return;
    }
    app_handle_invalid_validation(&validation);
}

static void app_handle_invalid_validation(
        PCoreFormValidationInfo *validation)
{
    int result;
    int event_result;
    int default_allowed;
    int target_scroll_x;
    int target_scroll_y;
    int left;
    int right;
    int top;
    int bottom;
    int center_x;
    int center_y;

    if (g_document == NULL || validation == NULL || validation->valid ||
            validation->invalid_count <= 0) {
        app_set_status(APP_TEXT_STATUS_FORM_INVALID);
        return;
    }
    center_x = validation->first_x + validation->first_width / 2;
    center_y = validation->first_y + validation->first_height / 2;
    default_allowed = 1;
    if (g_script != NULL) {
        event_result = AppScript_DispatchInvalidEvent(g_script, center_x,
                center_y, &default_allowed);
        if (event_result != 0) {
            app_set_status(APP_TEXT_STATUS_FORM_FAILED);
            return;
        }
    } else {
        result = PCore_EventDispatchAt(g_document, center_x, center_y,
                "invalid", 0, 1, &default_allowed);
        if (result < 0) {
            app_set_status(APP_TEXT_STATUS_FORM_FAILED);
            return;
        }
    }
    if (!default_allowed) {
        return;
    }

    if (validation->first_width > 0 && validation->first_height > 0) {
        left = validation->first_x;
        right = left + validation->first_width;
        target_scroll_x = g_scroll_x;
        if (left < g_scroll_x + 8) {
            target_scroll_x = left - 8;
        } else if (right > g_scroll_x + g_page_width - 8) {
            target_scroll_x = right - g_page_width + 8;
        }
        top = validation->first_y;
        bottom = top + validation->first_height;
        target_scroll_y = g_scroll_y;
        if (top < g_scroll_y + 8) {
            target_scroll_y = top - 8;
        } else if (bottom > g_scroll_y + g_page_height - 8) {
            target_scroll_y = bottom - g_page_height + 8;
        }
        app_scroll_by(g_page_window, target_scroll_x - g_scroll_x,
                target_scroll_y - g_scroll_y);
        if (g_controls != NULL) {
            (void) AppControls_FocusFormControlAt(g_controls,
                    validation->first_control_kind, center_x, center_y);
        }
    }
    MessageBeep(MB_ICONEXCLAMATION);
    app_set_status(APP_TEXT_STATUS_FORM_INVALID);
}

static int app_script_validate_form_submit(void *pw,
        AppScriptContext *context, HANDLE document,
        const PBrowserScriptFormSubmitInfo *info, int *out_valid)
{
    AppHostContext *host;
    PCoreFormValidationInfo validation;

    host = (AppHostContext *) pw;
    if (out_valid == NULL) {
        return -1;
    }
    *out_valid = -1;
    if (host != &g_app || context == NULL || document == NULL ||
            AppScript_Document(context) != document || info == NULL ||
            info->size < sizeof(*info) || info->form_id == NULL ||
            info->form_id[0] == '\0') {
        return 0;
    }
    memset(&validation, 0, sizeof(validation));
    if (PCore_FormValidationSubmitById(document, info->form_id,
            info->submitter_id, &validation) != 0) {
        return 0;
    }
    *out_valid = validation.valid ? 1 : 0;
    if (!*out_valid && host->script == context) {
        app_set_status(APP_TEXT_STATUS_FORM_INVALID);
    }
    return 0;
}

static int app_script_submit_form(void *pw, AppScriptContext *context,
        HANDLE document, const char *document_url,
        const PBrowserScriptFormSubmitInfo *info,
        AppFormRequest *out_request)
{
    return app_script_build_form_request(pw, context, document, document_url,
            info, out_request, 1);
}

static int app_script_submit_form_direct(void *pw,
        AppScriptContext *context, HANDLE document, const char *document_url,
        const PBrowserScriptFormSubmitInfo *info,
        AppFormRequest *out_request)
{
    if (info == NULL || info->submitter_id == NULL ||
            info->submitter_id[0] != '\0') {
        return -1;
    }
    return app_script_build_form_request(pw, context, document, document_url,
            info, out_request, 0);
}

static int app_script_build_form_request(void *pw,
        AppScriptContext *context, HANDLE document, const char *document_url,
        const PBrowserScriptFormSubmitInfo *info,
        AppFormRequest *out_request, int validate)
{
    AppHostContext *host;
    AppFormsAdapter adapter;
    int result;

    host = (AppHostContext *) pw;
    if (host != &g_app || context == NULL || document == NULL ||
            AppScript_Document(context) != document || document_url == NULL ||
            document_url[0] == '\0' || info == NULL ||
            info->size < sizeof(*info) || info->form_id == NULL ||
            info->form_id[0] == '\0' || out_request == NULL) {
        return -1;
    }
    app_forms_adapter_init(&adapter);
    AppForms_InitRequest(out_request);
    result = AppForms_BuildById(document, document_url, info->form_id,
            info->submitter_id, validate, &adapter, out_request);
    if (result == APP_FORMS_RESULT_OK) {
        return 1;
    }
    AppForms_ClearRequest(out_request);
    if (host->script == context) {
        if (result == APP_FORMS_RESULT_INVALID) {
            app_set_status(APP_TEXT_STATUS_FORM_INVALID);
        } else if (result == APP_FORMS_RESULT_UNSUPPORTED) {
            app_set_status(APP_TEXT_STATUS_FORM_UNSUPPORTED);
        } else if (result != APP_FORMS_RESULT_NONE) {
            app_set_status(APP_TEXT_STATUS_FORM_FAILED);
        }
    }
    return result == APP_FORMS_RESULT_NONE ||
            result == APP_FORMS_RESULT_INVALID ||
            result == APP_FORMS_RESULT_UNSUPPORTED ? 0 : -1;
}

static int app_script_form_navigation(void *pw, AppScriptContext *context)
{
    AppHostContext *host;

    host = (AppHostContext *) pw;
    if (host == NULL || host != &g_app || context == NULL ||
            host->script != context || host->window == NULL) {
        return 1;
    }
    return PostMessage(host->window, APP_WM_SCRIPT_NAVIGATE, host->tab_id,
            (LPARAM) context) ? 1 : 0;
}

static int app_looks_like_bare_host(const char *reference)
{
    const char *p;
    const char *host_end;
    int has_dot;
    int prev_dot;
    int host_len;

    if (reference == NULL || reference[0] == '\0') return 0;
    if (reference[0] == '/' || reference[0] == '?' || reference[0] == '#' ||
            reference[0] == '.' || reference[0] == ':') return 0;
    /* Bracketed IPv6 literal e.g. [::1] or [::1]:8080/path */
    if (reference[0] == '[') {
        const char *close = strchr(reference + 1, ']');
        if (close == NULL || close <= reference + 1) return 0;
        p = close + 1;
        if (*p == ':') {
            unsigned int port = 0;
            int digits = 0;
            p++;
            while (*p >= '0' && *p <= '9') {
                port = port * 10U + (unsigned int) (*p - '0');
                digits++;
                if (digits > 5 || port > 65535U) return 0;
                p++;
            }
            if (digits == 0 || port == 0U) return 0;
        }
        if (*p != '\0' && *p != '/' && *p != '?' && *p != '#') return 0;
        for (; *p != '\0'; p++) {
            unsigned char c = (unsigned char) *p;
            if (c <= 32 || c >= 127 || c == '\\') return 0;
        }
        return 1;
    }
    host_end = NULL;
    has_dot = 0;
    prev_dot = 0;
    for (p = reference; *p != '\0'; p++) {
        unsigned char c;

        c = (unsigned char) *p;
        if (c <= 32 || c >= 127 || c == '\\') return 0;
        if (host_end == NULL) {
            if (c == '/' || c == '?' || c == '#' || c == ':') {
                host_end = p;
                if (c == ':') {
                    unsigned int port = 0;
                    int digits = 0;
                    const char *q = p + 1;
                    while (*q >= '0' && *q <= '9') {
                        port = port * 10U + (unsigned int) (*q - '0');
                        digits++;
                        if (digits > 5 || port > 65535U) return 0;
                        q++;
                    }
                    if (digits == 0 || port == 0U) return 0;
                    if (*q != '\0' && *q != '/' && *q != '?' && *q != '#') return 0;
                    p = q - 1;
                }
            } else if (c == '.') {
                if (prev_dot) return 0;
                has_dot = 1;
                prev_dot = 1;
            } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-') {
                prev_dot = 0;
            } else {
                return 0;
            }
        }
    }
    if (host_end == NULL) host_end = p;
    host_len = (int) (host_end - reference);
    if (host_len <= 0 || reference[host_len - 1] == '.') return 0;
    if (has_dot) return 1;
    if (host_len == 9 && _strnicmp(reference, "localhost", 9) == 0) return 1;
    return 0;
}

static int app_normalize_address_ex(const char *input, char *output,
        int output_capacity, int allow_bare_host, int *out_implicit_https)
{
    const char *start;
    const char *end;
    int length;

    if (out_implicit_https != NULL) {
        *out_implicit_https = 0;
    }
    if (input == NULL || output == NULL || output_capacity <= 1) {
        return 1;
    }
    start = input;
    while (*start == ' ' || *start == '\t' || *start == '\r' ||
            *start == '\n') {
        start++;
    }
    end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' ||
            end[-1] == '\r' || end[-1] == '\n')) {
        end--;
    }
    length = (int) (end - start);
    if (length == 0) {
        app_copy_text(output, output_capacity, APP_URL_NEWTAB);
        return 0;
    }
    if (length == 7 && strncmp(start, "welcome", 7) == 0) {
        app_copy_text(output, output_capacity, APP_URL_WELCOME);
        return 0;
    }
    if (length == 8 && strncmp(start, "controls", 8) == 0) {
        app_copy_text(output, output_capacity, APP_URL_CONTROLS);
        return 0;
    }
    if (length >= output_capacity) {
        return 1;
    }
    {
        char reference[APP_URL_MAX];
        AppUrlSchemeKind scheme;

        memcpy(reference, start, (size_t) length);
        reference[length] = '\0';
        if (AppUrlRouter_LooksLikeLocalPathOrFileUrl(reference)) {
            return AppUrlRouter_NormalizeFileUrl(reference, output,
                    output_capacity);
        }
        scheme = AppUrlRouter_ClassifyScheme(reference);
        if (scheme == APP_URL_SCHEME_POSITRON) {
            AppInternalRoute route;

            if (AppInternalPages_Resolve(reference, APP_NAV_SOURCE_ADDRESS,
                    &route) != 0) return 1;
            app_copy_text(output, output_capacity, route.url);
            return 0;
        }
        if (allow_bare_host &&
                (scheme == APP_URL_SCHEME_RELATIVE ||
                 scheme == APP_URL_SCHEME_OTHER) &&
                app_looks_like_bare_host(reference) &&
                length + 8 < (int) sizeof(reference)) {
            char prefixed[APP_URL_MAX];

            if (AppUrlRouter_ShouldDefaultHttp(reference)) {
                memcpy(prefixed, "http://", 7);
                memcpy(prefixed + 7, reference, (size_t) length + 1U);
            } else {
                const char *colon = strchr(reference, ':');
                const char *slash = strchr(reference, '/');
                int has_explicit_port = (colon != NULL &&
                        (slash == NULL || colon < slash));

                memcpy(prefixed, "https://", 8);
                memcpy(prefixed + 8, reference, (size_t) length + 1U);
                if (out_implicit_https != NULL && !has_explicit_port) {
                    *out_implicit_https = 1;
                }
            }
            return app_canonicalize_url(NULL, prefixed, output,
                    output_capacity);
        }
        return app_canonicalize_url(NULL, reference, output,
                output_capacity);
    }
}

static int app_normalize_address(const char *input, char *output,
        int output_capacity, int allow_bare_host)
{
    return app_normalize_address_ex(input, output, output_capacity,
            allow_bare_host, NULL);
}

static void app_go_from_address(HWND hwnd)
{
    char input[APP_URL_MAX];
    char url[APP_URL_MAX];
    int implicit_https;

    implicit_https = 0;
    if (app_wide_to_utf8(g_address, input, sizeof(input)) != 0 ||
            app_normalize_address_ex(input, url, sizeof(url), 1,
            &implicit_https) != 0) {
        app_set_status(APP_TEXT_STATUS_ADDRESS_INVALID);
        if (app_can_show_modal()) {
            (void) app_show_dialog_text(hwnd, APP_TEXT_STATUS_ADDRESS_INVALID,
                    MB_OK | MB_ICONWARNING);
        }
        if (g_address != NULL && IsWindow(g_address)) {
            SetFocus(g_address);
            SendMessage(g_address, EM_SETSEL, 0, -1);
        }
        return;
    }
    g_pending_implicit_https_fallback = implicit_https;
    app_load_page_from(hwnd, url, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_ADDRESS);
    g_pending_implicit_https_fallback = 0;
    SetFocus(g_page_window != NULL ? g_page_window : hwnd);
}

static void app_go_home(HWND hwnd)
{
    (void) app_load_page_from(hwnd,
            g_settings_values.startup_url,
            APP_HISTORY_NEW, -1, APP_NAV_SOURCE_MENU);
}

static void app_go_back(HWND hwnd)
{
    const char *target;
    char url[APP_URL_MAX];
    int index;

    target = PBrowser_HistoryBackTarget(g_history, &index);
    if (target == NULL || strlen(target) >= sizeof(url)) {
        app_set_status(APP_TEXT_STATUS_NO_BACK);
        return;
    }
    app_copy_text(url, sizeof(url), target);
    (void) app_load_page_from(hwnd, url, APP_HISTORY_TARGET, index,
            APP_NAV_SOURCE_HISTORY);
}

static void app_go_forward(HWND hwnd)
{
    const char *target;
    char url[APP_URL_MAX];
    int index;

    target = PBrowser_HistoryForwardTarget(g_history, &index);
    if (target == NULL || strlen(target) >= sizeof(url)) {
        app_set_status(APP_TEXT_STATUS_NO_FORWARD);
        return;
    }
    app_copy_text(url, sizeof(url), target);
    (void) app_load_page_from(hwnd, url, APP_HISTORY_TARGET, index,
            APP_NAV_SOURCE_HISTORY);
}

static void app_refresh(HWND hwnd)
{
    if (g_current_url[0] != '\0') {
        (void) app_load_page(hwnd, g_current_url,
                APP_HISTORY_REFRESH, -1);
    }
}

static void app_handle_script_navigation(HWND hwnd,
        AppScriptContext *context)
{
    AppScriptPendingNavigation navigation;
    const char *target;
    int target_index;

    if (context == NULL || context != g_script ||
            AppScript_TakeNavigation(context, &navigation) != 0) {
        return;
    }
    if (navigation.form_valid) {
        app_apply_form_request(APP_FORMS_RESULT_OK, &navigation.form);
        return;
    }
    if (navigation.kind == PBROWSER_SCRIPT_NAVIGATION_BACK) {
        app_go_back(hwnd);
        return;
    }
    if (navigation.kind == PBROWSER_SCRIPT_NAVIGATION_FORWARD) {
        app_go_forward(hwnd);
        return;
    }
    if (navigation.kind == PBROWSER_SCRIPT_NAVIGATION_GO) {
        target = PBrowser_HistoryGoTarget(g_history, navigation.delta,
                &target_index);
        if (target != NULL) {
            app_load_page_from(hwnd, target, APP_HISTORY_TARGET,
                    target_index, APP_NAV_SOURCE_HISTORY);
        }
        return;
    }
    if (navigation.kind == PBROWSER_SCRIPT_NAVIGATION_RELOAD) {
        app_refresh(hwnd);
        return;
    }
    if (navigation.kind == PBROWSER_SCRIPT_NAVIGATION_FRAGMENT ||
            navigation.kind == PBROWSER_SCRIPT_NAVIGATION_FRAGMENT_REPLACE) {
        (void) app_navigate_fragment(hwnd, navigation.url,
                navigation.kind == PBROWSER_SCRIPT_NAVIGATION_FRAGMENT_REPLACE);
        return;
    }
    if (navigation.kind == PBROWSER_SCRIPT_NAVIGATION_REPLACE) {
        if (navigation.url[0] != '\0') {
            app_load_page_from(hwnd, navigation.url, APP_HISTORY_REPLACE,
                    -1, APP_NAV_SOURCE_SCRIPT);
        }
        return;
    }
    if (navigation.kind == PBROWSER_SCRIPT_NAVIGATION_ASSIGN &&
            navigation.url[0] != '\0') {
        app_load_page_from(hwnd, navigation.url, APP_HISTORY_NEW, -1,
                APP_NAV_SOURCE_SCRIPT);
    }
}

static LRESULT CALLBACK app_address_proc(HWND hwnd, UINT message,
        WPARAM wparam, LPARAM lparam)
{
    HWND parent;

    parent = GetParent(hwnd);
    if (message == WM_KEYDOWN && wparam == VK_RETURN) {
        PostMessage(parent, APP_WM_ADDRESS_GO, g_app.tab_id, 0);
        return 0;
    }
    if (message == WM_KEYDOWN && wparam == VK_ESCAPE) {
        PostMessage(parent, APP_WM_ADDRESS_CANCEL, g_app.tab_id, 0);
        return 0;
    }
    if (message == WM_KEYDOWN && wparam == VK_DOWN) {
        PostMessage(parent, APP_WM_ADDRESS_CANCEL, g_app.tab_id, 0);
        return 0;
    }
    if (message == WM_KEYDOWN && wparam == VK_TAB) {
        int reverse;

        reverse = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        g_nav_focus_index = -1;
        if (!app_nav_focus_move(g_page_window, reverse ? -1 : 1, 0)) {
            SetFocus(g_page_window != NULL ? g_page_window : parent);
        }
        return 0;
    }
    if (message == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE ||
            wparam == VK_TAB)) return 0;
    if (message == WM_KILLFOCUS && g_address_bar != NULL) {
        LRESULT result;

        result = CallWindowProc(g_address_original_proc, hwnd, message,
                wparam, lparam);
        AppAddressBar_EndEdit(g_address_bar);
        return result;
    }
    if (g_address_original_proc != NULL) {
        return CallWindowProc(g_address_original_proc, hwnd, message,
                wparam, lparam);
    }
    return DefWindowProc(hwnd, message, wparam, lparam);
}

/* Keep the page's default paint target out of the visible window while a
 * retained dirty region is composed.  WM6's GDI can expose the intermediate
 * white clear when a page is painted directly into the window DC; a bounded
 * compatible bitmap lets the user see one completed frame instead. */
static void app_page_paint_buffer_release(void)
{
    if (g_page_paint_buffer_dc != NULL) {
        DeleteDC(g_page_paint_buffer_dc);
        g_page_paint_buffer_dc = NULL;
    }
    if (g_page_paint_buffer_bitmap != NULL) {
        DeleteObject(g_page_paint_buffer_bitmap);
        g_page_paint_buffer_bitmap = NULL;
    }
    g_page_paint_buffer_width = 0;
    g_page_paint_buffer_height = 0;
}

static int app_page_paint_buffer_prepare(HDC target, int width, int height)
{
    HDC buffer_dc;
    HBITMAP buffer_bitmap;

    if (target == NULL || width <= 0 || height <= 0) {
        return 1;
    }
    if (g_page_paint_buffer_dc != NULL &&
            g_page_paint_buffer_bitmap != NULL &&
            g_page_paint_buffer_width >= width &&
            g_page_paint_buffer_height >= height) {
        return 0;
    }
    app_page_paint_buffer_release();
    buffer_dc = CreateCompatibleDC(target);
    if (buffer_dc == NULL) {
        return 1;
    }
    buffer_bitmap = CreateCompatibleBitmap(target, width, height);
    if (buffer_bitmap == NULL) {
        DeleteDC(buffer_dc);
        return 1;
    }
    if (SelectObject(buffer_dc, buffer_bitmap) == NULL) {
        DeleteObject(buffer_bitmap);
        DeleteDC(buffer_dc);
        return 1;
    }
    g_page_paint_buffer_dc = buffer_dc;
    g_page_paint_buffer_bitmap = buffer_bitmap;
    g_page_paint_buffer_width = width;
    g_page_paint_buffer_height = height;
    return 0;
}

static COLORREF app_focus_ring_color(void)
{
    COLORREF highlight;
    int luma;

    highlight = GetSysColor(COLOR_HIGHLIGHT);
    luma = (299 * (int) GetRValue(highlight) +
            587 * (int) GetGValue(highlight) +
            114 * (int) GetBValue(highlight)) / 1000;
    /* Keep strong contrast against white page backgrounds; fall back to
     * classic dark blue if an OEM/custom theme uses a pale highlight. */
    if (255 - luma >= 70) {
        return highlight;
    }
    return RGB(0, 64, 128);
}

static void app_paint_page_contents(HDC dc, const RECT *client,
        const RECT *clear)
{
    RECT focus_rect;
    PCoreFocusTargetInfo focus_info;
    int saved;

    saved = SaveDC(dc);
    IntersectClipRect(dc, client->left, client->top,
            client->right, client->bottom);
    IntersectClipRect(dc, clear->left, clear->top,
            clear->right, clear->bottom);
    FillRect(dc, clear, (HBRUSH) GetStockObject(WHITE_BRUSH));
    if (g_document != NULL) {
        int draw_focus;

        draw_focus = 0;
        PCore_PaintDocument(g_document, dc, g_scroll_x, g_scroll_y);
        if (g_page_media != NULL) {
            AppPageMedia_Paint(g_page_media, dc, g_scroll_x, g_scroll_y, g_dpi);
        }
        if (g_nav_focus_index >= 0 &&
                PCore_FocusTargetInfoEx(g_document,
                (unsigned int) g_nav_focus_index, APP_CORE_FOCUS_FLAGS,
                &focus_info) == 0 &&
                !app_nav_focus_is_native(focus_info.kind) &&
                focus_info.width > 0 && focus_info.height > 0) {
            draw_focus = 1;
        } else if (g_focus_index >= 0 && g_focus_id[0] != '\0' &&
                PCore_FocusTargetInfoById(g_document, g_focus_id,
                &focus_info) == 0) {
            draw_focus = 1;
        }
        if (draw_focus) {
            int outset;
            int thickness;
            HBRUSH brush;
            RECT edge;

            outset = app_scale_dpi(1);
            thickness = app_scale_dpi(2);
            focus_rect.left = focus_info.x - g_scroll_x - outset;
            focus_rect.top = focus_info.y - g_scroll_y - outset;
            focus_rect.right = focus_info.x + focus_info.width -
                    g_scroll_x + outset;
            focus_rect.bottom = focus_info.y + focus_info.height -
                    g_scroll_y + outset;
            brush = CreateSolidBrush(app_focus_ring_color());
            if (brush != NULL) {
                edge.left = focus_rect.left;
                edge.top = focus_rect.top;
                edge.right = focus_rect.right;
                edge.bottom = focus_rect.top + thickness;
                FillRect(dc, &edge, brush);

                edge.left = focus_rect.left;
                edge.top = focus_rect.bottom - thickness;
                edge.right = focus_rect.right;
                edge.bottom = focus_rect.bottom;
                FillRect(dc, &edge, brush);

                edge.left = focus_rect.left;
                edge.top = focus_rect.top + thickness;
                edge.right = focus_rect.left + thickness;
                edge.bottom = focus_rect.bottom - thickness;
                if (edge.bottom > edge.top) {
                    FillRect(dc, &edge, brush);
                }

                edge.left = focus_rect.right - thickness;
                edge.top = focus_rect.top + thickness;
                edge.right = focus_rect.right;
                edge.bottom = focus_rect.bottom - thickness;
                if (edge.bottom > edge.top) {
                    FillRect(dc, &edge, brush);
                }

                DeleteObject(brush);
            } else {
                DrawFocusRect(dc, &focus_rect);
            }
        }
    }
    RestoreDC(dc, saved);
}

static void app_paint_page(HWND hwnd, HDC dc, const RECT *paint_rect)
{
    RECT client;
    RECT clear;
    int width;
    int height;

    GetClientRect(hwnd, &client);
    if (paint_rect != NULL) {
        clear = *paint_rect;
    } else {
        clear = client;
    }
    if (clear.left < client.left) {
        clear.left = client.left;
    }
    if (clear.top < client.top) {
        clear.top = client.top;
    }
    if (clear.right > client.right) {
        clear.right = client.right;
    }
    if (clear.bottom > client.bottom) {
        clear.bottom = client.bottom;
    }
    width = clear.right - clear.left;
    height = clear.bottom - clear.top;
    if (width <= 0 || height <= 0) {
        return;
    }
    if (app_page_paint_buffer_prepare(dc, width, height) != 0) {
        app_paint_page_contents(dc, &client, &clear);
        return;
    }
    SetViewportOrgEx(g_page_paint_buffer_dc, -clear.left, -clear.top,
            NULL);
    app_paint_page_contents(g_page_paint_buffer_dc, &client, &clear);
    SetViewportOrgEx(g_page_paint_buffer_dc, 0, 0, NULL);
    BitBlt(dc, clear.left, clear.top, width, height,
            g_page_paint_buffer_dc, 0, 0, SRCCOPY);
}

static void app_headless_composite_children(HDC dc, HWND page_window,
        int width, int height)
{
    HWND child;

    if (page_window == NULL || !IsWindow(page_window)) {
        return;
    }
    for (child = GetWindow(page_window, GW_CHILD); child != NULL;
            child = GetWindow(child, GW_HWNDNEXT)) {
        RECT rc;
        LONG style;
        int child_w;
        int child_h;
        int saved;

        style = GetWindowLong(child, GWL_STYLE);
        if ((style & WS_VISIBLE) == 0) {
            continue;
        }
        if (!GetWindowRect(child, &rc)) {
            continue;
        }
        MapWindowPoints(NULL, page_window, (LPPOINT) &rc, 2);
        child_w = rc.right - rc.left;
        child_h = rc.bottom - rc.top;
        if (child_w <= 0 || child_h <= 0 ||
                rc.right <= 0 || rc.bottom <= 0 ||
                rc.left >= width || rc.top >= height) {
            continue;
        }
        saved = SaveDC(dc);
        IntersectClipRect(dc, 0, 0, width, height);
        IntersectClipRect(dc, rc.left, rc.top, rc.right, rc.bottom);
#ifndef _WIN32_WCE
        SetViewportOrgEx(dc, rc.left, rc.top, NULL);
        SendMessage(child, WM_PRINT, (WPARAM) dc,
                (LPARAM) (PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND |
                PRF_CHILDREN));
#else
        if ((style & WS_BORDER) != 0) {
            HPEN pen;
            HGDIOBJ old_pen;
            HGDIOBJ old_brush;

            pen = CreatePen(PS_SOLID, 1, RGB(128, 128, 128));
            old_pen = pen != NULL ? SelectObject(dc, pen) : NULL;
            old_brush = SelectObject(dc, GetStockObject(WHITE_BRUSH));
            Rectangle(dc, rc.left, rc.top, rc.right, rc.bottom);
            SelectObject(dc, old_brush);
            if (old_pen != NULL) {
                SelectObject(dc, old_pen);
            }
            if (pen != NULL) {
                DeleteObject(pen);
            }
        }
#endif
        RestoreDC(dc, saved);
    }
}

static int app_headless_capture_screenshot(const WCHAR *path)
{
    BITMAPINFO bmi;
    BITMAPFILEHEADER file_header;
    HDC screen_dc;
    HDC mem_dc;
    HBITMAP dib;
    HGDIOBJ old_bmp;
    void *bits;
    RECT client;
    HANDLE file;
    DWORD stride;
    DWORD image_bytes;
    DWORD written;
    int width;
    int height;
    int rc;

    if (path == NULL || path[0] == L'\0') {
        return 0;
    }
    width = g_page_width > 0 ? g_page_width : g_headless_width;
    height = g_page_height > 0 ? g_page_height : g_headless_height;
    if (width <= 0 || height <= 0) {
        return 1;
    }
    rc = 1;
    bits = NULL;
    screen_dc = GetDC(NULL);
    mem_dc = screen_dc != NULL ? CreateCompatibleDC(screen_dc) : NULL;
    if (screen_dc != NULL) {
        ReleaseDC(NULL, screen_dc);
    }
    if (mem_dc == NULL) {
        return 1;
    }
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 24;
    bmi.bmiHeader.biCompression = BI_RGB;
    stride = (DWORD) (((width * 3) + 3) & ~3);
    image_bytes = stride * (DWORD) height;
    bmi.bmiHeader.biSizeImage = image_bytes;
    dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (dib == NULL || bits == NULL) {
        if (dib != NULL) {
            DeleteObject(dib);
        }
        DeleteDC(mem_dc);
        return 1;
    }
    old_bmp = SelectObject(mem_dc, dib);
    client.left = 0;
    client.top = 0;
    client.right = width;
    client.bottom = height;
    app_paint_page_contents(mem_dc, &client, &client);
    app_headless_composite_children(mem_dc, g_page_window, width, height);
#ifndef _WIN32_WCE
    GdiFlush();
#endif
    memset(&file_header, 0, sizeof(file_header));
    file_header.bfType = 0x4D42;
    file_header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    file_header.bfSize = file_header.bfOffBits + image_bytes;
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        written = 0;
        if (WriteFile(file, &file_header, sizeof(file_header), &written, NULL) &&
                written == sizeof(file_header) &&
                WriteFile(file, &bmi.bmiHeader, sizeof(BITMAPINFOHEADER),
                &written, NULL) &&
                written == sizeof(BITMAPINFOHEADER) &&
                WriteFile(file, bits, image_bytes, &written, NULL) &&
                written == image_bytes) {
            rc = 0;
        }
        CloseHandle(file);
    }
    SelectObject(mem_dc, old_bmp);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    return rc;
}

static void app_headless_write_metrics(int committed, int timed_out,
        int screenshot_rc)
{
    char buffer[2048];
    int length;
    int effective_dpi;
    int css_width;
    int css_height;
    PositronAccelStatus accel;
    HANDLE file;
    DWORD written;

    PositronAccel_GetStatus(&accel);
    effective_dpi = app_effective_page_dpi(
            g_page_kind == 0 && g_runtime_app == NULL);
    css_width = MulDiv(g_page_width, 96, effective_dpi);
    css_height = MulDiv(g_page_height, 96, effective_dpi);
    length = _snprintf(buffer, sizeof(buffer) - 1,
            "committed=%d\r\n"
            "timed_out=%d\r\n"
            "screenshot_rc=%d\r\n"
            "url=%s\r\n"
            "viewport_width=%d\r\n"
            "viewport_height=%d\r\n"
            "effective_dpi=%d\r\n"
            "css_viewport_width=%d\r\n"
            "css_viewport_height=%d\r\n"
            "document_width=%d\r\n"
            "document_height=%d\r\n"
            "accel_backend=%s\r\n"
            "accel_dll=%s\r\n"
            "accel_reason=%s\r\n"
            "accel_probe=%s\r\n"
            "t_total_ms=%lu\r\n"
            "t_doc_ms=%lu\r\n"
            "t_parse_ms=%lu\r\n"
            "t_script_fetch_ms=%lu\r\n"
            "t_script_init_ms=%lu\r\n"
            "t_script_exec_ms=%lu\r\n"
            "t_style_fetch_ms=%lu\r\n"
            "t_style_compute_ms=%lu\r\n"
            "t_img_fetch_ms=%lu\r\n"
            "t_img_decode_ms=%lu\r\n"
            "t_layout_ms=%lu\r\n"
            "last_stage=%d\r\n"
            "loading_phase=%d\r\n"
            "worker_status=%d\r\n"
            "worker_failure=%d\r\n"
            "script_count=%d\r\n"
            "script_bytes=%d\r\n"
            "res_total=%d\r\n"
            "res_ready=%d\r\n"
            "res_failed=%d\r\n"
            "res_pending=%d\r\n",
            committed ? 1 : 0, timed_out ? 1 : 0, screenshot_rc,
            g_current_url, g_page_width, g_page_height,
            effective_dpi, css_width, css_height,
            g_document_width, g_document_height,
            accel.backend_name[0] ? accel.backend_name : "built-in",
            accel.loaded_dll[0] ? accel.loaded_dll : "(built-in)",
            accel.last_reason[0] ? accel.last_reason : "OK",
            accel.probe_log[0] ? accel.probe_log : "-",
            (unsigned long) g_headless_profile.total_ms,
            (unsigned long) g_headless_profile.doc_fetch_ms,
            (unsigned long) g_headless_profile.parse_ms,
            (unsigned long) g_headless_profile.script_fetch_ms,
            (unsigned long) g_headless_profile.script_init_ms,
            (unsigned long) g_headless_profile.script_exec_ms,
            (unsigned long) g_headless_profile.style_fetch_ms,
            (unsigned long) g_headless_profile.style_compute_ms,
            (unsigned long) g_headless_profile.image_fetch_ms,
            (unsigned long) g_headless_profile.image_decode_ms,
            (unsigned long) g_headless_profile.layout_ms,
            g_headless_profile.last_stage,
            g_headless_profile.loading_phase,
            g_headless_profile.worker_status,
            g_headless_profile.worker_failure,
            g_headless_profile.script_count,
            g_headless_profile.script_bytes,
            g_headless_profile.res_total,
            g_headless_profile.res_ready,
            g_headless_profile.res_failed,
            g_headless_profile.res_pending);
    if (length < 0) {
        length = (int) sizeof(buffer) - 1;
    }
    buffer[length] = '\0';
    AppDebug_Log(buffer);
    if (g_headless_metrics_path[0] == L'\0') {
        return;
    }
    file = CreateFileW(g_headless_metrics_path, GENERIC_WRITE, 0, NULL,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        written = 0;
        (void) WriteFile(file, buffer, (DWORD) length, &written, NULL);
        CloseHandle(file);
    }
}

static void app_headless_complete(HWND hwnd, int committed, int timed_out)
{
    int screenshot_rc;

    if (g_headless_done) {
        return;
    }
    g_headless_done = 1;
    if (g_navigation_request != NULL) {
        app_headless_capture_profile(g_navigation_request);
    }
    if (hwnd != NULL && IsWindow(hwnd)) {
        KillTimer(hwnd, APP_HEADLESS_TIMER_ID);
    }
    screenshot_rc = 0;
    if (g_headless_screenshot_path[0] != L'\0' &&
            (committed || g_document != NULL)) {
        screenshot_rc = app_headless_capture_screenshot(
                g_headless_screenshot_path);
    }
    app_headless_write_metrics(committed, timed_out, screenshot_rc);
    if (timed_out) {
        g_headless_exit_code = 2;
    } else if (!committed) {
        g_headless_exit_code = 1;
    } else if (screenshot_rc != 0) {
        g_headless_exit_code = 3;
    } else {
        g_headless_exit_code = 0;
    }
    if (hwnd != NULL && IsWindow(hwnd)) {
        PostMessage(hwnd, WM_CLOSE, 0, 0);
    }
}

/* Release capture before callbacks or page teardown. A cancelled press must
 * never be reinterpreted as a click by a late WM_LBUTTONUP. */
static int app_device_to_css_px(int px)
{
    int dpi;

    dpi = app_effective_page_dpi(g_page_kind == 0 && g_runtime_app == NULL);
    if (dpi <= 0) {
        dpi = 96;
    }
    return MulDiv(px, 96, dpi);
}

static const char *app_primary_pointer_type(void)
{
#ifdef _WIN32_WCE
    return "touch";
#else
    return "mouse";
#endif
}

static void app_page_pointer_cancel_layout(HWND hwnd)
{
    int had_host_pointer;

    had_host_pointer = g_page_pointer.active || g_overflow_pointer;
    AppInput_PointerCancel(&g_page_pointer);
    g_page_pointer_document = NULL;
    if (g_overflow_pointer) {
        g_overflow_pointer = 0;
        if (g_document != NULL) {
            (void) PCore_OverflowPointer(g_document, PCORE_POINTER_UP,
                    g_overflow_pointer_point.x, g_overflow_pointer_point.y);
        }
    }
    if (had_host_pointer && hwnd != NULL && g_document != NULL &&
            PCore_InteractionClear(g_document, PCORE_INTERACTION_ACTIVE) > 0) {
        InvalidateRect(hwnd, NULL, FALSE);
    }
    if (had_host_pointer && !g_script_pointer_captured && hwnd != NULL &&
            GetCapture() == hwnd) {
        ReleaseCapture();
    }
}

static void app_page_pointer_cancel(HWND hwnd)
{
    int had_pointer;
    int had_script_pointer;
    POINT last_script_point;

    had_script_pointer = g_script_pointer_captured;
    last_script_point = g_script_pointer_last;
    g_script_pointer_captured = 0;
    had_pointer = g_page_pointer.active || g_overflow_pointer ||
            had_script_pointer;
    AppInput_PointerCancel(&g_page_pointer);
    g_page_pointer_document = NULL;
    if (g_overflow_pointer) {
        g_overflow_pointer = 0;
        if (g_document != NULL) {
            (void) PCore_OverflowPointer(g_document, PCORE_POINTER_UP,
                    g_overflow_pointer_point.x, g_overflow_pointer_point.y);
        }
    }
    if (had_pointer && hwnd != NULL && g_document != NULL &&
            PCore_InteractionClear(g_document, PCORE_INTERACTION_ACTIVE) > 0) {
        InvalidateRect(hwnd, NULL, FALSE);
    }
    if (had_pointer && hwnd != NULL && GetCapture() == hwnd) ReleaseCapture();
    if (had_script_pointer && g_script != NULL && g_document != NULL) {
        int default_allowed = 1;
        (void) AppScript_DispatchPointerEvent(g_script,
                last_script_point.x + g_scroll_x,
                last_script_point.y + g_scroll_y,
                "pointercancel",
                app_device_to_css_px(last_script_point.x),
                app_device_to_css_px(last_script_point.y),
                0, 0U, 1, app_primary_pointer_type(), 0, 0, 0,
                &default_allowed);
    }
}

static void app_page_pointer_move(HWND hwnd, int x, int y)
{
    int dx;
    int dy;
    int was_dragging;

    if (!g_page_pointer.active) return;
    if (g_document != g_page_pointer_document || GetCapture() != hwnd ||
            (!g_page_pointer.dragging &&
            (g_scroll_x != g_page_pointer_scroll_x ||
            g_scroll_y != g_page_pointer_scroll_y))) {
        app_page_pointer_cancel(hwnd);
        return;
    }
    was_dragging = g_page_pointer.dragging;
    if (AppInput_PointerMove(&g_page_pointer, x, y, &dx, &dy)) {
        if (!was_dragging && PCore_InteractionClear(g_document,
                PCORE_INTERACTION_ACTIVE) > 0) {
            InvalidateRect(hwnd, NULL, FALSE);
        }
        app_scroll_by(hwnd, dx, dy);
    }
}

/* Existing Core/Browser activation path, called only after a confirmed tap.
 * Native EDIT/SELECT/toggle children retain their own window procedures. */
static void app_page_click(HWND hwnd, int x, int y)
{
    int document_x;
    int document_y;
    int focus_index;
    int default_allowed;
    unsigned int file_index;
    int file_disabled;
    char href[APP_URL_MAX];
    char link_target[APP_SCRIPT_TARGET_MAX];
    char link_rel[APP_SCRIPT_REL_MAX];
    int link_found;
    int navigated;

    document_x = x + g_scroll_x;
    document_y = y + g_scroll_y;
    if (g_document != NULL) {
        int nav_index;

        nav_index = app_nav_focus_find_at(document_x, document_y);
        if (nav_index >= 0) g_nav_focus_index = nav_index;
        if (PCore_InteractionSetAt(g_document,
                document_x, document_y, PCORE_INTERACTION_FOCUS) > 0) {
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    if (g_page_media != NULL &&
            AppPageMedia_HandleTap(g_page_media, document_x, document_y, g_dpi)) {
        app_page_media_timer_sync(g_window);
        return;
    }
    if (AppControls_HandleButtonPointer(g_controls, document_x,
            document_y)) return;
    file_index = 0;
    file_disabled = 0;
    if (g_document != NULL && app_file_input_at(g_document,
            document_x, document_y, &file_index, &file_disabled)) {
        if (file_disabled) return;
        default_allowed = 1;
        if (g_script != NULL) {
            if (AppScript_DispatchClickEvent(g_script, document_x,
                    document_y, &default_allowed) != 0) return;
        } else {
            (void) PCore_EventDispatchAt(g_document, document_x,
                    document_y, "click", 1, 1, &default_allowed);
        }
        if (default_allowed && !g_file_picker_pending) {
            (void) app_file_input_open(hwnd, g_document, g_script,
                    file_index, document_x, document_y, 0);
        }
        return;
    }
    if (g_document != NULL && PCore_DisclosureInfoAt(g_document,
            document_x, document_y, NULL, NULL, NULL, NULL, NULL) == 1) {
        (void) app_handle_disclosure(hwnd, document_x, document_y);
        return;
    }
    if (g_document != NULL && app_handle_label(hwnd, document_x,
            document_y)) return;
    href[0] = '\0';
    link_target[0] = '\0';
    link_rel[0] = '\0';
    link_found = g_document != NULL && PCore_LinkAtEx(g_document,
            document_x, document_y, href, sizeof(href),
            link_target, sizeof(link_target), link_rel,
            sizeof(link_rel)) == 0;
#ifdef _DEBUG
    if (g_page_kind == APP_I18N_PAGE_DOWNLOADS) {
        char diagnostic[256];
        _snprintf(diagnostic, sizeof(diagnostic) - 1,
                "download-pointer hit=%d doc=%d,%d href=%.160s\r\n",
                link_found, document_x, document_y, href);
        diagnostic[sizeof(diagnostic) - 1] = 0;
        AppDebug_Log(diagnostic);
    }
#endif
    if (link_found && g_script != NULL) {
        navigated = 0;
        (void) AppScript_DispatchAnchorClick(g_script, document_x,
                document_y, href, link_target, link_rel, &navigated);
        return;
    }
    AppControls_ClearButtonFocus(g_controls);
    focus_index = app_focus_at(document_x, document_y);
    if (focus_index >= 0) (void) app_focus_set(hwnd, focus_index);
    default_allowed = 1;
    if (g_document != NULL) {
        if (g_script != NULL) {
            if (AppScript_DispatchClickEvent(g_script, document_x,
                    document_y, &default_allowed) != 0) return;
        } else {
            (void) PCore_EventDispatchAt(g_document, document_x,
                    document_y, "click", 1, 1, &default_allowed);
        }
    }
    if (default_allowed && link_found) {
        (void) app_load_page(g_window, href, APP_HISTORY_NEW, -1);
    }
}

#ifdef _DEBUG
/* Compare retained pixels plus the production dirty-region compositor with
 * an independent full repaint. Includes the non-rectangular update region
 * produced by a diagonal scroll; checking scroll offsets alone misses tears. */
static int app_scroll_paint_debug_check(void)
{
    static const int moves[][2] = {
        {13, 17}, {-9, -11}, {7, -5}, {-11, 9},
        {0, 23}, {0, -19}, {25, 0}, {-17, 0}, {150, 100}
    };
    HDC screen;
    HDC window_dc;
    HDC retained;
    HDC reference;
    HBITMAP retained_bitmap;
    HBITMAP reference_bitmap;
    HGDIOBJ old_retained;
    HGDIOBJ old_reference;
    HRGN dirty;
    HRGN strip;
    RECT client;
    RECT bounds;
    COLORREF actual;
    COLORREF expected;
    int saved_x;
    int saved_y;
    int saved_dpi;
    int dpi;
    int move;
    int dx;
    int dy;
    int x;
    int y;
    int chapter_y;
    int ink;
    int window_probe;
    int was_visible;
    int result;
    POINT sample;
    HWND sample_window;
    RECT clip;
    int clip_kind;
    unsigned long paints_before;
    char message[160];

    screen = NULL;
    window_dc = NULL;
    retained = NULL;
    reference = NULL;
    retained_bitmap = NULL;
    reference_bitmap = NULL;
    old_retained = NULL;
    old_reference = NULL;
    dirty = NULL;
    strip = NULL;
    saved_x = g_scroll_x;
    saved_y = g_scroll_y;
    saved_dpi = g_dpi;
    result = 1;
    move = -1;
    dpi = 96;
    x = 0;
    y = 0;
    window_probe = 0;
    actual = CLR_INVALID;
    expected = CLR_INVALID;
    paints_before = g_scroll_debug_paints;
    clip_kind = ERROR;
    SetRectEmpty(&clip);
    was_visible = IsWindowVisible(g_page_window);
    if (!GetClientRect(g_page_window, &client) ||
            client.right != 120 || client.bottom != 80) goto done;
    screen = GetDC(g_page_window);
    if (screen == NULL) goto done;
    retained = CreateCompatibleDC(screen);
    reference = CreateCompatibleDC(screen);
    retained_bitmap = CreateCompatibleBitmap(screen, 120, 80);
    reference_bitmap = CreateCompatibleBitmap(screen, 120, 80);
    dirty = CreateRectRgn(0, 0, 0, 0);
    strip = CreateRectRgn(0, 0, 0, 0);
    if (retained == NULL || reference == NULL || retained_bitmap == NULL ||
            reference_bitmap == NULL || dirty == NULL || strip == NULL)
        goto done;
    old_retained = SelectObject(retained, retained_bitmap);
    old_reference = SelectObject(reference, reference_bitmap);
    if (old_retained == NULL || old_reference == NULL) goto done;
    for (dpi = 96; dpi <= 192; dpi += 96) {
        PCore_SetDeviceViewport(120, 80, dpi);
        if (PCore_LayoutDocument(g_document, 120, 80) != 0 ||
                PCore_FragmentInfoByToken(g_document, "chapter", NULL,
                &chapter_y, NULL, NULL) != 0) goto done;
        ink = 0;
        for (move = 0; move < (int) (sizeof(moves) / sizeof(moves[0]));
                ++move) {
            dx = moves[move][0];
            dy = moves[move][1];
            g_scroll_x = 40;
            g_scroll_y = MulDiv(chapter_y, dpi, 96) - 30;
            SelectClipRgn(reference, NULL);
            app_paint_page_contents(reference, &client, &client);
            SelectClipRgn(retained, NULL);
            FillRect(retained, &client, (HBRUSH) GetStockObject(BLACK_BRUSH));
            if (!BitBlt(retained, -dx, -dy, 120, 80,
                    reference, 0, 0, SRCCOPY)) goto done;
            SetRectRgn(dirty, 0, 0, 0, 0);
            if (dx >= 120 || dx <= -120 || dy >= 80 || dy <= -80) {
                SetRectRgn(dirty, 0, 0, 120, 80);
            } else {
                if (dx != 0) {
                    SetRectRgn(strip, dx > 0 ? 120 - dx : 0, 0,
                            dx > 0 ? 120 : -dx, 80);
                    CombineRgn(dirty, dirty, strip, RGN_OR);
                }
                if (dy != 0) {
                    SetRectRgn(strip, 0, dy > 0 ? 80 - dy : 0,
                            120, dy > 0 ? 80 : -dy);
                    CombineRgn(dirty, dirty, strip, RGN_OR);
                }
            }
            if (GetRgnBox(dirty, &bounds) == ERROR ||
                    SelectClipRgn(retained, dirty) == ERROR) goto done;
            g_scroll_x += dx;
            g_scroll_y += dy;
            app_paint_page(g_page_window, retained, &bounds);
            app_paint_page_contents(reference, &client, &client);
            SelectClipRgn(retained, NULL);
            for (y = 0; y < 80; ++y) {
                for (x = 0; x < 120; ++x) {
                    actual = GetPixel(retained, x, y);
                    expected = GetPixel(reference, x, y);
                    if (actual == CLR_INVALID || expected == CLR_INVALID ||
                            actual != expected) goto done;
                    if (expected != RGB(255, 255, 255)) ++ink;
                }
            }
        }
        if (ink == 0) goto done;
        /* Exercise CE's actual window invalid region as well as the bitmap
         * model. Keep the small, independent fixture above other windows. */
        window_probe = 1;
        g_scroll_paint_probe = 1;
        g_dpi = dpi;
        g_document_width = PCore_DocumentWidth(g_document);
        g_document_height = PCore_DocumentHeight(g_document);
        SetWindowPos(g_page_window, HWND_TOPMOST, 40, 80, 0, 0,
                SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        for (move = 0; move < (int) (sizeof(moves) / sizeof(moves[0]));
                ++move) {
            g_scroll_x = 40;
            g_scroll_y = MulDiv(chapter_y, dpi, 96) - 30;
            paints_before = g_scroll_debug_paints;
            InvalidateRect(g_page_window, NULL, FALSE);
            UpdateWindow(g_page_window);
            window_probe = 2;
            window_dc = GetDC(g_page_window);
            if (window_dc != NULL) clip_kind = GetClipBox(window_dc, &clip);
            if (window_dc == NULL || !BitBlt(retained, 0, 0, 120, 80,
                    window_dc, 0, 0, SRCCOPY)) goto done;
            ReleaseDC(g_page_window, window_dc);
            window_dc = NULL;
            SelectClipRgn(retained, NULL);
            app_paint_page_contents(reference, &client, &client);
            for (y = 0; y < 80; ++y) {
                for (x = 0; x < 120; ++x) {
                    actual = GetPixel(retained, x, y);
                    expected = GetPixel(reference, x, y);
                    if (actual == CLR_INVALID || expected == CLR_INVALID ||
                            actual != expected) goto done;
                }
            }
            window_probe = 1;
            (void) app_scroll_to_position(g_page_window,
                    g_scroll_x + moves[move][0],
                    g_scroll_y + moves[move][1]);
            SelectClipRgn(retained, NULL);
            window_dc = GetDC(g_page_window);
            if (window_dc == NULL || !BitBlt(retained, 0, 0, 120, 80,
                    window_dc, 0, 0, SRCCOPY))
                goto done;
            ReleaseDC(g_page_window, window_dc);
            window_dc = NULL;
            app_paint_page_contents(reference, &client, &client);
            for (y = 0; y < 80; ++y) {
                for (x = 0; x < 120; ++x) {
                    actual = GetPixel(retained, x, y);
                    expected = GetPixel(reference, x, y);
                    if (actual == CLR_INVALID || expected == CLR_INVALID ||
                            actual != expected) goto done;
                }
            }
        }
        if (!was_visible) ShowWindow(g_page_window, SW_HIDE);
        window_probe = 0;
        g_scroll_paint_probe = 0;
    }
    result = 0;
done:
    /* Capture the failing scene before hiding/restoring the fixture. */
    if (result != 0) {
        sample.x = x;
        sample.y = y;
        (void) ClientToScreen(g_page_window, &sample);
        sample_window = WindowFromPoint(sample);
        _snprintf(message, sizeof(message) - 1,
                "positron scroll-paint scene visible=%d foreground=%d hit=%d "
                "paints=%lu clip=%d rect=%ld,%ld,%ld,%ld screen=%ld,%ld\r\n",
                IsWindowVisible(g_page_window),
                GetForegroundWindow() == g_page_window,
                sample_window == g_page_window,
                g_scroll_debug_paints - paints_before, clip_kind,
                clip.left, clip.top, clip.right, clip.bottom, sample.x, sample.y);
        message[sizeof(message) - 1] = '\0';
        AppDebug_Log(message);
    }
    g_scroll_x = saved_x;
    g_scroll_paint_probe = 0;
    g_scroll_y = saved_y;
    g_dpi = saved_dpi;
    PCore_SetDeviceViewport(120, 80, saved_dpi);
    if (PCore_LayoutDocument(g_document, 120, 80) != 0) result = 1;
    g_document_width = PCore_DocumentWidth(g_document);
    g_document_height = PCore_DocumentHeight(g_document);
    if (!was_visible) ShowWindow(g_page_window, SW_HIDE);
    if (old_retained != NULL) SelectObject(retained, old_retained);
    if (old_reference != NULL) SelectObject(reference, old_reference);
    if (retained_bitmap != NULL) DeleteObject(retained_bitmap);
    if (reference_bitmap != NULL) DeleteObject(reference_bitmap);
    if (retained != NULL) DeleteDC(retained);
    if (reference != NULL) DeleteDC(reference);
    if (screen != NULL) ReleaseDC(g_page_window, screen);
    if (window_dc != NULL) ReleaseDC(g_page_window, window_dc);
    if (dirty != NULL) DeleteObject(dirty);
    if (strip != NULL) DeleteObject(strip);
    if (result == 0) {
        AppDebug_Log("positron scroll-paint selftest OK dpi=96,192 moves=9 pixels=exact\r\n");
    } else {
        _snprintf(message, sizeof(message) - 1,
                "positron scroll-paint selftest FAILED dpi=%d move=%d pixel=%d,%d window=%d actual=%lu expected=%lu\r\n",
                dpi, move, x, y, window_probe,
                (unsigned long) actual, (unsigned long) expected);
        message[sizeof(message) - 1] = '\0';
        AppDebug_Log(message);
    }
    return result;
}

/* Runs inside the independent history fixture, through the production page
 * window procedure. Physical input messages, not a second gesture path. */
static int app_pointer_debug_check(void)
{
    AppInputPointer pointer;
    unsigned long layouts;
    HANDLE document;
    AppScriptContext *script;
    HWND hwnd;
    int phase;
    int x;
    int y;
    int dx;
    int dy;
    int found;
    char href[128];
    char message[128];

    phase = 1;
    AppInput_PointerBegin(&pointer, 96, 0, 0);
    if (pointer.threshold != 4 ||
            AppInput_PointerMove(&pointer, 4, -4, &dx, &dy) ||
            !AppInput_PointerMove(&pointer, 5, -5, &dx, &dy) ||
            dx != -5 || dy != 5 ||
            !AppInput_PointerMove(&pointer, 0, 0, &dx, &dy)) goto failed;
    AppInput_PointerBegin(&pointer, 192, 0, 0);
    if (pointer.threshold != 8 ||
            AppInput_PointerMove(&pointer, 8, -8, &dx, &dy) ||
            !AppInput_PointerMove(&pointer, 9, -9, &dx, &dy)) goto failed;
    AppInput_PointerCancel(&pointer);
    if (AppInput_PointerMove(&pointer, 40, 40, &dx, &dy) ||
            pointer.active || dx || dy) goto failed;
    hwnd = g_page_window;
    document = g_document;
    script = g_script;
    layouts = g_page_layout_count;
    phase = 2;
    if (app_history_debug_eval(
            "var panClicks=0;document.getElementById('panlink')."
            "addEventListener('click',function(e){panClicks++;e.preventDefault();});")
            != PSCRIPT_OK) goto failed;
    found = 0;
    for (y = 1; y < 24 && !found; y++) {
        for (x = 1; x < 100; x++) {
            if (PCore_LinkAt(document, x, y, href, sizeof(href)) == 1) {
                found = 1;
                break;
            }
        }
    }
    if (!found) goto failed;
    y--;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    if (!g_page_pointer.active || GetCapture() != hwnd ||
            app_history_debug_eval("if(panClicks!==0)throw Error('down');")
            != PSCRIPT_OK) goto failed;
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x + 1, y + 1));
    if (g_page_pointer.active || GetCapture() == hwnd ||
            app_history_debug_eval("if(panClicks!==1)throw Error('tap');")
            != PSCRIPT_OK) goto failed;
    phase = 3;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x - 20, y - 30));
    if (g_scroll_x != 20 || g_scroll_y != 30) goto failed;
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    if (g_scroll_x || g_scroll_y || g_page_pointer.active ||
            app_history_debug_eval("if(panClicks!==1)throw Error('drag-click');")
            != PSCRIPT_OK) goto failed;
    phase = 4;
    /* A release beyond slop is still a drag if the driver omitted MOVE. */
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, y - 35));
    if (g_scroll_y != 35 || app_history_debug_eval(
            "if(panClicks!==1||pageYOffset!==35)throw Error('coalesced');")
            != PSCRIPT_OK) goto failed;
    (void) app_scroll_to_position(hwnd, 0, 0);
    phase = 5;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_CANCELMODE, 0, 0);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    if (g_page_pointer.active || GetCapture() == hwnd) goto failed;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    ReleaseCapture();
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    if (g_page_pointer.active) goto failed;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    if (g_page_pointer.active) goto failed;
    phase = 6;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    (void) app_scroll_to_position(hwnd, 0, 10);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    if (g_page_pointer.active || app_history_debug_eval(
            "if(panClicks!==1)throw Error('cancel-click');") != PSCRIPT_OK ||
            g_document != document || g_script != script ||
            layouts != g_page_layout_count) goto failed;
    (void) app_scroll_to_position(hwnd, 0, 0);
    phase = 7;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    g_page_pointer_document = NULL;
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    if (g_page_pointer.active || app_history_debug_eval(
            "if(panClicks!==1)throw Error('stale-focus-click');") != PSCRIPT_OK)
        goto failed;
    phase = 8;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(-32000, -32000));
    if (g_scroll_x != g_document_width - g_page_width ||
            g_scroll_y != g_document_height - g_page_height) goto failed;
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(32000, 32000));
    if (g_scroll_x || g_scroll_y || g_page_pointer.active ||
            layouts != g_page_layout_count ||
            app_history_debug_eval("if(panClicks!==1)throw Error('clamp-click');")
            != PSCRIPT_OK) goto failed;
    AppDebug_Log("positron pointer selftest OK\r\n");
    return 0;
failed:
    _snprintf(message, sizeof(message) - 1,
            "positron pointer selftest FAILED phase=%d scroll=%d,%d\r\n",
            phase, g_scroll_x, g_scroll_y);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
    app_page_pointer_cancel(g_page_window);
    return 1;
}
#endif

static void app_page_ensure_focus_visible(HWND hwnd)
{
    HWND focused;
    RECT child_rect;
    RECT client;
    int margin;
    int dx;
    int dy;

    if (!g_settings_values.sip_avoid_enabled) return;
    if (hwnd == NULL || g_document == NULL) return;
    focused = GetFocus();
    if (focused == NULL || !IsChild(hwnd, focused)) return;
    if (!GetWindowRect(focused, &child_rect) || !GetClientRect(hwnd, &client))
        return;
    MapWindowPoints(NULL, hwnd, (LPPOINT) &child_rect, 2);
    margin = app_scale_dpi(6);
    dx = 0;
    dy = 0;
    if (child_rect.bottom > client.bottom - margin) {
        dy = child_rect.bottom - (client.bottom - margin);
    }
    if (child_rect.top - dy < client.top + margin) {
        dy = child_rect.top - (client.top + margin);
    }
    if (child_rect.right > client.right - margin) {
        dx = child_rect.right - (client.right - margin);
    }
    if (child_rect.left - dx < client.left + margin) {
        dx = child_rect.left - (client.left + margin);
    }
    if (dx != 0 || dy != 0) {
        app_scroll_by(hwnd, dx, dy);
    }
}

static int app_can_show_modal(void)
{
    if (g_headless_mode) return 0;
    if (g_window == NULL || !IsWindow(g_window) ||
            g_tabs_closing || g_navigation_closing) return 0;
#ifdef _DEBUG
    if (g_ui_selftest_active || g_settings_live_mode ||
            g_downloads_ui_mode || g_runtime_debug_mode) return 0;
#endif
    return 1;
}

static int app_show_dialog_wide(HWND owner, const WCHAR *text, UINT flags)
{
    WCHAR title[128];

    if (text == NULL || text[0] == L'\0') return IDCANCEL;
    if (AppI18n_LoadString(APP_TEXT_APP_TITLE, title,
            sizeof(title) / sizeof(title[0])) <= 0) {
        wcscpy(title, L"Positron");
    }
    return MessageBoxW(owner != NULL ? owner : g_window, text, title, flags);
}

static int app_show_dialog_text(HWND owner, AppTextId text_id, UINT flags)
{
    WCHAR wide[256];

    if (AppI18n_LoadString(text_id, wide,
            sizeof(wide) / sizeof(wide[0])) <= 0) {
        return IDCANCEL;
    }
    return app_show_dialog_wide(owner, wide, flags);
}

static void app_apply_sip_preferences(void)
{
    int i;

    if (g_address_bar != NULL) {
        AppAddressBar_SetSipAuto(g_address_bar,
                g_settings_values.sip_auto_enabled);
    }
    for (i = 0; i < APP_TAB_MAX; ++i) {
        if (g_tabs[i].used && g_tabs[i].controls != NULL) {
            AppControls_SetSipAuto(g_tabs[i].controls,
                    g_settings_values.sip_auto_enabled);
        }
    }
}

static void app_bind_controls(AppControlsContext *controls)
{
    if (controls == NULL) return;
    AppControls_SetSipAuto(controls, g_settings_values.sip_auto_enabled);
    AppControls_SetFocusCallbacks(controls, app_nav_focus_move_cb,
            app_nav_focus_sync_point);
}

static int app_is_editing_text(void)
{
    HWND focus;
    WCHAR class_name[32];

    if (g_address_bar != NULL && AppAddressBar_IsEditing(g_address_bar)) {
        return 1;
    }
    focus = GetFocus();
    if (focus == NULL) {
        return 0;
    }
    if (g_address != NULL && focus == g_address) {
        return 1;
    }
    class_name[0] = L'\0';
    if (GetClassNameW(focus, class_name,
            (int) (sizeof(class_name) / sizeof(class_name[0]))) > 0 &&
            lstrcmpiW(class_name, L"EDIT") == 0) {
        return 1;
    }
    return 0;
}

static int app_is_combobox_dropped(void)
{
    HWND focus;
    WCHAR class_name[32];

    focus = GetFocus();
    if (focus == NULL) {
        return 0;
    }
    class_name[0] = L'\0';
    if (GetClassNameW(focus, class_name,
            (int) (sizeof(class_name) / sizeof(class_name[0]))) > 0 &&
            lstrcmpiW(class_name, L"COMBOBOX") == 0) {
        return SendMessage(focus, CB_GETDROPPEDSTATE, 0, 0) != 0;
    }
    return 0;
}

static void app_update_dpad_menu(void)
{
    HMENU right;
    WCHAR label[96];
    MENUITEMINFOW mii;

    if (g_menu_bar == NULL) {
        return;
    }
    right = app_menu_bar_get_submenu(g_menu_bar, APP_CMD_MENU);
    if (right == NULL) {
        return;
    }
    if (AppI18n_LoadString(g_dpad_scroll_mode ?
            APP_TEXT_DPAD_MENU_SCROLL : APP_TEXT_DPAD_MENU_FOCUS,
            label, (int) (sizeof(label) / sizeof(label[0]))) > 0) {
        memset(&mii, 0, sizeof(mii));
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_TYPE;
        mii.fType = MFT_STRING;
        mii.dwTypeData = label;
        SetMenuItemInfoW(right, APP_CMD_DPAD_MODE, FALSE, &mii);
    }
    CheckMenuItem(right, APP_CMD_DPAD_MODE, MF_BYCOMMAND |
            (g_dpad_scroll_mode ? MF_CHECKED : MF_UNCHECKED));
}

static void app_update_dpad_ui(void)
{
    WCHAR badge[32];

    if (g_address_bar != NULL) {
        if (AppI18n_LoadString(g_dpad_scroll_mode ?
                APP_TEXT_DPAD_BADGE_SCROLL : APP_TEXT_DPAD_BADGE_FOCUS,
                badge, (int) (sizeof(badge) / sizeof(badge[0]))) <= 0) {
            wcscpy(badge, g_dpad_scroll_mode ? L"Scroll" : L"Focus");
        }
        AppAddressBar_SetBadge(g_address_bar, badge, g_dpad_scroll_mode,
                APP_CMD_DPAD_MODE);
    }
    app_update_dpad_menu();
}

static void app_set_dpad_scroll_mode(int scroll_mode, int show_hint)
{
    g_dpad_scroll_mode = scroll_mode ? 1 : 0;
    if (g_dpad_scroll_mode && g_page_window != NULL &&
            IsWindow(g_page_window) && !app_is_editing_text() &&
            GetFocus() != g_page_window) {
        SetFocus(g_page_window);
    }
    app_update_dpad_ui();
    if (show_hint && g_window != NULL && IsWindow(g_window)) {
        app_set_status(g_dpad_scroll_mode ?
                APP_TEXT_STATUS_DPAD_SCROLL : APP_TEXT_STATUS_DPAD_FOCUS);
        SetTimer(g_window, APP_BACK_HINT_TIMER_ID, APP_BACK_HINT_MS, NULL);
    }
}

static void app_handle_back_key(HWND hwnd)
{
    DWORD now;

    if (hwnd == NULL || !IsWindow(hwnd) || g_tabs_closing) {
        return;
    }
    now = GetTickCount();
    if (g_back_press_count > 0 &&
            (DWORD) (now - g_back_press_tick) <= APP_BACK_EXIT_WINDOW_MS) {
        g_back_press_count++;
    } else {
        g_back_press_count = 1;
    }
    g_back_press_tick = now;
    if (g_back_press_count >= 3) {
        g_back_press_count = 0;
        KillTimer(hwnd, APP_BACK_HINT_TIMER_ID);
        PostMessage(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (g_back_press_count == 2) {
        app_set_dpad_scroll_mode(!g_dpad_scroll_mode, 0);
        app_set_status(APP_TEXT_STATUS_BACK_EXIT);
        SetTimer(hwnd, APP_BACK_HINT_TIMER_ID, APP_BACK_HINT_MS, NULL);
    } else {
        app_set_dpad_scroll_mode(!g_dpad_scroll_mode, 1);
    }
}

static int app_vk_to_dom_key(WPARAM wparam, int shift, char *out_key,
        size_t out_capacity, unsigned int *out_char_code)
{
    const char *named;
    unsigned int ch;

    if (out_key == NULL || out_capacity < 2U) {
        return 0;
    }
    out_key[0] = '\0';
    if (out_char_code != NULL) {
        *out_char_code = 0;
    }
    named = NULL;
    ch = 0;
    switch (wparam) {
    case VK_UP: named = "ArrowUp"; break;
    case VK_DOWN: named = "ArrowDown"; break;
    case VK_LEFT: named = "ArrowLeft"; break;
    case VK_RIGHT: named = "ArrowRight"; break;
    case VK_RETURN: named = "Enter"; ch = 13U; break;
    case VK_SPACE: named = " "; ch = 32U; break;
    case VK_TAB: named = "Tab"; break;
    case VK_BACK: named = "Backspace"; break;
    case VK_DELETE: named = "Delete"; break;
    case VK_HOME: named = "Home"; break;
    case VK_END: named = "End"; break;
    case VK_PRIOR: named = "PageUp"; break;
    case VK_NEXT: named = "PageDown"; break;
    case VK_F1: named = "F1"; break;
    case VK_F2: named = "F2"; break;
    case VK_F3: named = "F3"; break;
    case VK_F4: named = "F4"; break;
    case VK_F5: named = "F5"; break;
    case VK_F6: named = "F6"; break;
    case VK_F7: named = "F7"; break;
    case VK_F8: named = "F8"; break;
    case VK_F9: named = "F9"; break;
    case VK_F10: named = "F10"; break;
    case VK_F11: named = "F11"; break;
    case VK_F12: named = "F12"; break;
    default:
        if (wparam >= '0' && wparam <= '9') {
            ch = (unsigned int) wparam;
            out_key[0] = (char) ch;
            out_key[1] = '\0';
        } else if (wparam >= 'A' && wparam <= 'Z') {
            ch = (unsigned int) (shift ? wparam : (wparam - 'A' + 'a'));
            out_key[0] = (char) ch;
            out_key[1] = '\0';
        } else {
            return 0;
        }
        break;
    }
    if (named != NULL) {
        size_t len = strlen(named);
        if (len + 1U > out_capacity) {
            return 0;
        }
        memcpy(out_key, named, len + 1U);
    }
    if (out_char_code != NULL) {
        *out_char_code = ch;
    }
    return 1;
}

static LRESULT CALLBACK app_page_window_proc(HWND hwnd, UINT message,
        WPARAM wparam, LPARAM lparam)
{
    /* Hidden tabs retain native children, but cannot dispatch input, resize
     * or paint through the selected tab's adapter. Resize on activation. */
    if (g_tabs_enabled && hwnd != g_page_window)
        return DefWindowProc(hwnd, message, wparam, lparam);
    if (message == WM_COMMAND && g_controls != NULL &&
            AppControls_HandleCommand(g_controls, wparam, lparam)) {
        return 0;
    }
    switch (message) {
    case WM_SIZE:
        {
            RECT client;

            app_page_pointer_cancel(hwnd);
            GetClientRect(hwnd, &client);
            g_page_width = client.right - client.left;
            g_page_height = client.bottom - client.top;
            if (g_page_width < 1) {
                g_page_width = 1;
            }
            if (g_page_height < 1) {
                g_page_height = 1;
            }
            if (g_document != NULL && g_scrollbar_settle_depth == 0 &&
                    app_relayout() != 0) {
                app_set_status(APP_TEXT_STATUS_LAYOUT);
            }
            if (g_scrollbar_settle_depth > 0) {
                return 0;
            }
            if (g_script != NULL) {
                (void) AppScript_NotifyResize(g_script, g_page_width,
                        g_page_height,
                        app_effective_page_dpi(
                                g_page_kind == 0 && g_runtime_app == NULL));
            }
            app_page_ensure_focus_visible(hwnd);
            InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;
    case WM_PAINT:
        {
            PAINTSTRUCT paint;
            HDC dc;

#ifdef _DEBUG
            DWORD paint_started;

            paint_started = GetTickCount();
#endif
            dc = BeginPaint(hwnd, &paint);
            app_paint_page(hwnd, dc, &paint.rcPaint);
            EndPaint(hwnd, &paint);
#ifdef _DEBUG
            AppDebug_LogElapsed("page-paint", paint_started);
#endif
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
        {
            int x;
            int y;
            int document_x;
            int document_y;

            app_page_pointer_cancel(hwnd);
            x = (int) (short) LOWORD(lparam);
            y = (int) (short) HIWORD(lparam);
            SetFocus(hwnd);
            document_x = x + g_scroll_x;
            document_y = y + g_scroll_y;
#ifdef _DEBUG
            app_debug_pointer_down(x, y, document_x, document_y, g_scroll_x,
                    g_scroll_y);
#endif
            if (g_document == NULL) return 0;
            /* Core's internal scrollbar drag wins over page panning. */
            if (PCore_OverflowPointer(g_document, PCORE_POINTER_DOWN,
                    document_x, document_y)) {
                g_overflow_pointer = 1;
                g_overflow_pointer_point.x = document_x;
                g_overflow_pointer_point.y = document_y;
                SetCapture(hwnd);
                if (GetCapture() != hwnd) app_page_pointer_cancel(hwnd);
                app_sync_overflow_scroll();
                app_invalidate_overflow(hwnd);
                return 0;
            }
            if (g_script != NULL) {
                int default_allowed;
                int shift;
                int ctrl;
                int alt;

                shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0 ? 1 : 0;
                ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0 ? 1 : 0;
                alt = (GetKeyState(VK_MENU) & 0x8000) != 0 ? 1 : 0;
                default_allowed = 1;
                if (AppScript_DispatchPointerEvent(g_script, document_x,
                        document_y, "pointerdown",
                        app_device_to_css_px(x), app_device_to_css_px(y),
                        0, 1U, 1, app_primary_pointer_type(),
                        shift, ctrl, alt, &default_allowed) == 0 &&
                        !default_allowed) {
                    g_script_pointer_captured = 1;
                    g_script_pointer_last.x = x;
                    g_script_pointer_last.y = y;
                    SetCapture(hwnd);
                    if (GetCapture() != hwnd) {
                        app_page_pointer_cancel(hwnd);
                    }
                    return 0;
                }
            }
            AppInput_PointerBegin(&g_page_pointer, g_dpi, x, y);
            g_page_pointer_document = g_document;
            g_page_pointer_scroll_x = g_scroll_x;
            g_page_pointer_scroll_y = g_scroll_y;
            SetCapture(hwnd);
            if (GetCapture() != hwnd) {
                app_page_pointer_cancel(hwnd);
                return 0;
            }
            if (PCore_InteractionSetAt(g_document, document_x, document_y,
                    PCORE_INTERACTION_ACTIVE) > 0) {
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    case WM_MOUSEMOVE:
        if (g_script_pointer_captured) {
            int x;
            int y;
            int default_allowed;

            if ((wparam & MK_LBUTTON) == 0) {
                app_page_pointer_cancel(hwnd);
                return 0;
            }
            x = (int) (short) LOWORD(lparam);
            y = (int) (short) HIWORD(lparam);
            g_script_pointer_last.x = x;
            g_script_pointer_last.y = y;
            if (g_script != NULL && g_document != NULL) {
                default_allowed = 1;
                (void) AppScript_DispatchPointerEvent(g_script,
                        x + g_scroll_x, y + g_scroll_y, "pointermove",
                        app_device_to_css_px(x), app_device_to_css_px(y),
                        -1, 1U, 1, app_primary_pointer_type(),
                        (wparam & MK_SHIFT) != 0 ? 1 : 0,
                        (wparam & MK_CONTROL) != 0 ? 1 : 0,
                        (GetKeyState(VK_MENU) & 0x8000) != 0 ? 1 : 0,
                        &default_allowed);
            }
            return 0;
        }
        if ((g_page_pointer.active || g_overflow_pointer) &&
                (wparam & MK_LBUTTON) == 0) {
            app_page_pointer_cancel(hwnd);
            return 0;
        }
        if (g_overflow_pointer && g_document != NULL) {
            g_overflow_pointer_point.x =
                    (int) (short) LOWORD(lparam) + g_scroll_x;
            g_overflow_pointer_point.y =
                    (int) (short) HIWORD(lparam) + g_scroll_y;
            (void) PCore_OverflowPointer(g_document, PCORE_POINTER_MOVE,
                    g_overflow_pointer_point.x, g_overflow_pointer_point.y);
            app_sync_overflow_scroll();
            app_invalidate_overflow(hwnd);
            return 0;
        }
        if (g_page_pointer.active) {
            app_page_pointer_move(hwnd, (int) (short) LOWORD(lparam),
                    (int) (short) HIWORD(lparam));
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (g_script_pointer_captured) {
            int x;
            int y;
            int default_allowed;

            x = (int) (short) LOWORD(lparam);
            y = (int) (short) HIWORD(lparam);
            g_script_pointer_captured = 0;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (g_script != NULL && g_document != NULL) {
                default_allowed = 1;
                (void) AppScript_DispatchPointerEvent(g_script,
                        x + g_scroll_x, y + g_scroll_y, "pointerup",
                        app_device_to_css_px(x), app_device_to_css_px(y),
                        0, 0U, 1, app_primary_pointer_type(),
                        (wparam & MK_SHIFT) != 0 ? 1 : 0,
                        (wparam & MK_CONTROL) != 0 ? 1 : 0,
                        (GetKeyState(VK_MENU) & 0x8000) != 0 ? 1 : 0,
                        &default_allowed);
            }
            return 0;
        }
        if (g_overflow_pointer) {
            g_overflow_pointer_point.x =
                    (int) (short) LOWORD(lparam) + g_scroll_x;
            g_overflow_pointer_point.y =
                    (int) (short) HIWORD(lparam) + g_scroll_y;
            app_page_pointer_cancel(hwnd);
            app_sync_overflow_scroll();
            app_invalidate_overflow(hwnd);
            return 0;
        }
        if (g_page_pointer.active) {
            RECT client;
            int x;
            int y;
            int tap_x;
            int tap_y;
            int tap;

            x = (int) (short) LOWORD(lparam);
            y = (int) (short) HIWORD(lparam);
            /* Some drivers coalesce moves; the release coordinate must also
             * pass the drag threshold before it can be treated as a tap. */
            app_page_pointer_move(hwnd, x, y);
            GetClientRect(hwnd, &client);
            tap = g_page_pointer.active && !g_page_pointer.dragging &&
                    x >= client.left && x < client.right &&
                    y >= client.top && y < client.bottom;
            tap_x = g_page_pointer.down.x;
            tap_y = g_page_pointer.down.y;
#ifdef _DEBUG
            if (g_page_kind == APP_I18N_PAGE_DOWNLOADS) {
                char diagnostic[192];
                _snprintf(diagnostic, sizeof(diagnostic) - 1,
                        "download-pointer up=%d,%d down=%d,%d tap=%d dragging=%d scroll=%d,%d\r\n",
                        x, y, tap_x, tap_y, tap, g_page_pointer.dragging,
                        g_scroll_x, g_scroll_y);
                diagnostic[sizeof(diagnostic) - 1] = 0;
                AppDebug_Log(diagnostic);
            }
#endif
            app_page_pointer_cancel(hwnd);
            if (tap) app_page_click(hwnd, tap_x, tap_y);
            return 0;
        }
        break;
    case WM_RBUTTONUP:
        if (g_script != NULL && g_document != NULL) {
            int x;
            int y;
            int default_allowed;

            x = (int) (short) LOWORD(lparam);
            y = (int) (short) HIWORD(lparam);
            default_allowed = 1;
            if (AppScript_DispatchPointerEvent(g_script,
                    x + g_scroll_x, y + g_scroll_y, "contextmenu",
                    app_device_to_css_px(x), app_device_to_css_px(y),
                    2, 0U, 1, app_primary_pointer_type(),
                    (wparam & MK_SHIFT) != 0 ? 1 : 0,
                    (wparam & MK_CONTROL) != 0 ? 1 : 0,
                    (GetKeyState(VK_MENU) & 0x8000) != 0 ? 1 : 0,
                    &default_allowed) == 0 && !default_allowed) {
                return 0;
            }
        }
        break;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
    case WM_KILLFOCUS:
        app_page_pointer_cancel(hwnd);
        if (message == WM_KILLFOCUS) AppControls_ClearButtonFocus(g_controls);
        break;
    case WM_DESTROY:
        app_page_pointer_cancel(hwnd);
        break;
    case WM_SHOWWINDOW:
        if (!wparam) app_page_pointer_cancel(hwnd);
        break;
    case WM_VSCROLL:
        {
            SCROLLINFO info;
            int line_step;
            int page_step;
            int overlap;

            line_step = app_scale_dpi(24);
            if (line_step < 16) line_step = 16;
            overlap = line_step;
            page_step = g_page_height > overlap * 2 ?
                    g_page_height - overlap : g_page_height;
            if (page_step < 16) page_step = 16;
            switch (LOWORD(wparam)) {
            case SB_LINEUP:
                app_scroll_by(hwnd, 0, -line_step);
                break;
            case SB_LINEDOWN:
                app_scroll_by(hwnd, 0, line_step);
                break;
            case SB_PAGEUP:
                app_scroll_by(hwnd, 0, -page_step);
                break;
            case SB_PAGEDOWN:
                app_scroll_by(hwnd, 0, page_step);
                break;
            case SB_TOP:
                app_scroll_to_position(hwnd, g_scroll_x, 0);
                break;
            case SB_BOTTOM:
                app_scroll_to_position(hwnd, g_scroll_x, g_document_height);
                break;
            case SB_THUMBPOSITION:
            case SB_THUMBTRACK:
                memset(&info, 0, sizeof(info));
                info.cbSize = sizeof(info);
                info.fMask = SIF_TRACKPOS;
                if (GetScrollInfo(hwnd, SB_VERT, &info)) {
                    app_scroll_by(hwnd, 0, info.nTrackPos - g_scroll_y);
                } else {
                    app_scroll_by(hwnd, 0, (int) HIWORD(wparam) - g_scroll_y);
                }
                break;
            case SB_ENDSCROLL:
            default:
                break;
            }
        }
        return 0;
    case WM_HSCROLL:
        {
            SCROLLINFO info;
            int line_step;
            int page_step;
            int overlap;

            line_step = app_scale_dpi(24);
            if (line_step < 16) line_step = 16;
            overlap = line_step;
            page_step = g_page_width > overlap * 2 ?
                    g_page_width - overlap : g_page_width;
            if (page_step < 16) page_step = 16;
            switch (LOWORD(wparam)) {
            case SB_LINELEFT:
                app_scroll_by(hwnd, -line_step, 0);
                break;
            case SB_LINERIGHT:
                app_scroll_by(hwnd, line_step, 0);
                break;
            case SB_PAGELEFT:
                app_scroll_by(hwnd, -page_step, 0);
                break;
            case SB_PAGERIGHT:
                app_scroll_by(hwnd, page_step, 0);
                break;
            case SB_LEFT:
                app_scroll_to_position(hwnd, 0, g_scroll_y);
                break;
            case SB_RIGHT:
                app_scroll_to_position(hwnd, g_document_width, g_scroll_y);
                break;
            case SB_THUMBPOSITION:
            case SB_THUMBTRACK:
                memset(&info, 0, sizeof(info));
                info.cbSize = sizeof(info);
                info.fMask = SIF_TRACKPOS;
                if (GetScrollInfo(hwnd, SB_HORZ, &info)) {
                    app_scroll_by(hwnd, info.nTrackPos - g_scroll_x, 0);
                } else {
                    app_scroll_by(hwnd, (int) HIWORD(wparam) - g_scroll_x, 0);
                }
                break;
            case SB_ENDSCROLL:
            default:
                break;
            }
        }
        return 0;
    case WM_KEYDOWN:
        {
            int line_step;
            int page_step;

            if (GetFocus() != hwnd) {
                break;
            }
            if (wparam == VK_ESCAPE) {
                if ((lparam & 0x40000000L) == 0) {
                    app_handle_back_key(g_window);
                }
                return 0;
            }
            if (AppControls_HandleButtonKey(g_controls, WM_KEYDOWN, wparam,
                    lparam)) {
                return 0;
            }
            if (g_script != NULL) {
                char key_name[32];
                unsigned int char_code;
                int shift;
                int ctrl;
                int alt;
                int repeat;
                int default_allowed;

                shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0 ? 1 : 0;
                ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0 ? 1 : 0;
                alt = (GetKeyState(VK_MENU) & 0x8000) != 0 ? 1 : 0;
                repeat = (lparam & 0x40000000L) != 0 ? 1 : 0;
                char_code = 0;
                if (app_vk_to_dom_key(wparam, shift, key_name,
                        sizeof(key_name), &char_code)) {
                    default_allowed = 1;
                    if (AppScript_DispatchDocumentKeyEvent(g_script, "keydown",
                            key_name, (unsigned int) wparam, char_code, repeat,
                            shift, ctrl, alt, 0, &default_allowed) == 0 &&
                            !default_allowed) {
                        return 0;
                    }
                }
            }
            line_step = app_scale_dpi(24);
            if (line_step < 16) line_step = 16;
            page_step = g_page_height > line_step * 2 ?
                    g_page_height - line_step : g_page_height;
            if (page_step < 16) page_step = 16;
            if (g_dpad_scroll_mode && (wparam == VK_UP || wparam == VK_DOWN ||
                    wparam == VK_LEFT || wparam == VK_RIGHT)) {
                int scroll_step;

                scroll_step = app_scale_dpi(32);
                if (scroll_step < 20) scroll_step = 20;
                if (wparam == VK_UP) {
                    app_scroll_by(hwnd, 0, -scroll_step);
                } else if (wparam == VK_DOWN) {
                    app_scroll_by(hwnd, 0, scroll_step);
                } else if (wparam == VK_LEFT) {
                    app_scroll_by(hwnd, -scroll_step, 0);
                } else {
                    app_scroll_by(hwnd, scroll_step, 0);
                }
                return 0;
            }
            if (wparam == VK_UP) {
                if (g_nav_focus_index >= 0) {
                    if (!app_nav_focus_move(hwnd, -1, 1)) {
                        app_scroll_by(hwnd, 0, -line_step);
                    }
                } else if (g_scroll_y > 0) {
                    app_scroll_by(hwnd, 0, -line_step);
                } else if (!app_nav_focus_move(hwnd, -1, 1)) {
                    app_scroll_by(hwnd, 0, -line_step);
                }
                return 0;
            }
            if (wparam == VK_DOWN) {
                if (!app_nav_focus_move(hwnd, 1, 1)) {
                    app_scroll_by(hwnd, 0, line_step);
                }
                return 0;
            }
            if (wparam == VK_LEFT) {
                app_scroll_by(hwnd, -line_step, 0);
                return 0;
            }
            if (wparam == VK_RIGHT) {
                app_scroll_by(hwnd, line_step, 0);
                return 0;
            }
            if (wparam == VK_PRIOR) {
                app_scroll_by(hwnd, 0, -page_step);
                return 0;
            }
            if (wparam == VK_NEXT) {
                app_scroll_by(hwnd, 0, page_step);
                return 0;
            }
            if (wparam == VK_SPACE) {
                if (g_nav_focus_index >= 0 &&
                        app_nav_focus_activate(hwnd, VK_SPACE)) {
                    return 0;
                }
                app_scroll_by(hwnd, 0, page_step);
                return 0;
            }
            if (wparam == VK_RETURN) {
                if (g_nav_focus_index >= 0) {
                    (void) app_nav_focus_activate(hwnd, VK_RETURN);
                } else {
                    (void) app_activate_focus(hwnd);
                }
                return 0;
            }
            if (wparam == VK_F5) {
                app_refresh(g_window);
                return 0;
            }
            if (wparam == VK_TAB) {
                int reverse;

                reverse = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                if (!app_nav_focus_move(hwnd, reverse ? -1 : 1, 0)) {
                    AppAddressBar_BeginEdit(g_address_bar);
                }
                return 0;
            }
        }
        return 0;
    case WM_KEYUP:
        if (GetFocus() == hwnd) {
            if (AppControls_HandleButtonKey(g_controls, WM_KEYUP, wparam,
                    lparam)) {
                return 0;
            }
            if (g_script != NULL && wparam != VK_ESCAPE) {
                char key_name[32];
                unsigned int char_code;
                int shift;
                int ctrl;
                int alt;
                int default_allowed;

                shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0 ? 1 : 0;
                ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0 ? 1 : 0;
                alt = (GetKeyState(VK_MENU) & 0x8000) != 0 ? 1 : 0;
                char_code = 0;
                if (app_vk_to_dom_key(wparam, shift, key_name,
                        sizeof(key_name), &char_code)) {
                    default_allowed = 1;
                    (void) AppScript_DispatchDocumentKeyEvent(g_script, "keyup",
                            key_name, (unsigned int) wparam, char_code, 0,
                            shift, ctrl, alt, 0, &default_allowed);
                }
            }
        }
        break;
    }
    return DefWindowProc(hwnd, message, wparam, lparam);
}

static LRESULT CALLBACK app_window_proc(HWND hwnd, UINT message,
        WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_CREATE:
        memset(&g_shell_activate, 0, sizeof(g_shell_activate));
        g_shell_activate.cbSize = sizeof(g_shell_activate);
        if (app_init_shell_dialog(hwnd) != 0) {
            return -1;
        }
        g_script_timer_ms = 0;
        return 0;
    case WM_INITMENUPOPUP:
        app_tabs_update_menu();
        app_update_dpad_menu();
        break;
    case WM_HOTKEY:
        if (HIWORD(lparam) == VK_ESCAPE) {
            if (app_is_editing_text()) {
                AppShell_SendBackToFocusWindow(message, wparam, lparam);
                return 0;
            }
            if ((LOWORD(lparam) & 0x1000) != 0) {
                g_back_hotkey_held = 0;
                return 0;
            }
            if (app_is_combobox_dropped()) {
                SendMessage(GetFocus(), CB_SHOWDROPDOWN, FALSE, 0);
                return 0;
            }
            if (!g_back_hotkey_held) {
                g_back_hotkey_held = 1;
                app_handle_back_key(hwnd);
            }
            return 0;
        }
        break;
#ifndef _WIN32_WCE
    case SHCMBM_GETSUBMENU:
        {
            HMENU bar = GetMenu(hwnd);
            if (bar == NULL) return 0;
            return (LRESULT) GetSubMenu(bar, (lparam == (LPARAM) APP_CMD_MENU) ? 1 : 0);
        }
#endif
    case WM_SIZE:
        app_reposition_controls(hwnd);
        app_reposition_page(hwnd);
        return 0;
    case WM_ACTIVATE:
        g_window_active = (LOWORD(wparam) != WA_INACTIVE) ? 1 : 0;
        AppMediaPlayer_HandleActivate(g_media_player, g_window_active);
        if (LOWORD(wparam) == WA_INACTIVE) {
            g_back_hotkey_held = 0;
            app_page_pointer_cancel(g_page_window);
        }
        AppShell_HandleWMActivate(hwnd, wparam, lparam, &g_shell_activate,
                FALSE);
        if (g_script != NULL) {
            (void) AppScript_SetFocus(g_script,
                    LOWORD(wparam) != WA_INACTIVE ? 1 : 0);
        }
        if (g_window_active && !g_tabs_closing && g_tab != NULL &&
                g_tab->used && g_tab->discarded &&
                g_navigation_request == NULL) {
            app_tab_restore_discarded(hwnd, g_tab);
        }
        app_script_timer_sync(hwnd);
        return 0;
    case WM_SHOWWINDOW:
        if (g_script != NULL) {
            (void) AppScript_SetVisibility(g_script, wparam ? 0 : 1);
        }
        return 0;
    case WM_SETTINGCHANGE:
        AppShell_HandleWMSettingChange(hwnd, wparam, lparam, &g_shell_activate);
        return 0;
    case WM_SYSCOLORCHANGE:
        if (g_address_bar != NULL) {
            HWND view;

            view = AppAddressBar_View(g_address_bar);
            if (view != NULL && IsWindow(view)) {
                SendMessage(view, WM_SYSCOLORCHANGE, wparam, lparam);
            }
        }
        if (!g_tabs_closing && g_document != NULL &&
                g_page_window != NULL && IsWindow(g_page_window)) {
            (void) app_relayout();
            InvalidateRect(g_page_window, NULL, TRUE);
        }
        return 0;
    case WM_HIBERNATE:
        {
            int slot;
            AppMediaPlayer_HandleHibernate(g_media_player);
            for (slot = 0; slot < APP_TAB_MAX; slot++) {
                if (g_tabs[slot].used && g_tabs[slot].page_media != NULL) {
                    AppPageMedia_HandleHibernate(g_tabs[slot].page_media);
                }
            }
            (void)app_tabs_discard_for_memory_pressure(1, !g_window_active);
            app_page_media_timer_sync(hwnd);
        }
        return 0;
    case WM_COPYDATA:
        if (lparam && ((const COPYDATASTRUCT *)lparam)->dwData == APP_INSTANCE_COPYDATA_APP)
            return app_handle_instance_app(hwnd, (const COPYDATASTRUCT *)lparam);
        if (lparam && ((const COPYDATASTRUCT *)lparam)->dwData == APP_INSTANCE_COPYDATA_VISIT) {
            const COPYDATASTRUCT *cds = (const COPYDATASTRUCT *)lparam;
            if (!g_standalone_mode && !g_tabs_closing &&
                    cds->lpData != NULL && cds->cbData > 1 &&
                    cds->cbData < APP_URL_MAX + APP_VISITS_TITLE_MAX) {
                char buf[APP_URL_MAX + APP_VISITS_TITLE_MAX];
                char *nl;
                const char *title_part;
                size_t n = cds->cbData;
                if (n >= sizeof(buf)) n = sizeof(buf) - 1;
                memcpy(buf, cds->lpData, n);
                buf[n] = '\0';
                nl = strchr(buf, '\n');
                if (nl != NULL) {
                    *nl = '\0';
                    title_part = nl + 1;
                } else {
                    title_part = "";
                }
                if (AppUrlRouter_ClassifyScheme(buf) == APP_URL_SCHEME_FILE) {
                    app_visits_record_url(buf, title_part);
                    return 1;
                }
            }
            return 0;
        }
        return app_handle_instance_url(hwnd, (const COPYDATASTRUCT *) lparam);
    case WM_PAINT:
        {
            PAINTSTRUCT paint;
            HDC dc;

            dc = BeginPaint(hwnd, &paint);
            if (g_page_window == NULL) {
                FillRect(dc, &paint.rcPaint, GetSysColorBrush(COLOR_WINDOW));
            }
            EndPaint(hwnd, &paint);
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_COMMAND:
        /* EDIT notifications must never be interpreted as menu/navigation
         * commands. Enter submission is a separate, explicit WM_APP message. */
        if (g_tabs_closing) return 0;
        if (g_standalone_mode && (lparam==0 ||
                ((HWND)lparam!=g_address && (HWND)lparam!=g_page_window))) {
            char command_id[33];
            if (AppRuntimeSoftkeys_FindCommand(&g_standalone_softkeys,LOWORD(wparam),command_id)) {
                (void)AppRuntimeServices_EmitSoftkeyCommand(g_standalone_softkeys_owner,command_id);
                return 0;
            }
        }
        if(g_standalone_mode && LOWORD(wparam)!=APP_CMD_REFRESH &&
                LOWORD(wparam)!=APP_CMD_DPAD_MODE && LOWORD(wparam)!=APP_CMD_EXIT &&
                (lparam==0 || (HWND)lparam==g_menu_bar ||
                (g_menu_bar!=NULL && IsChild(g_menu_bar,(HWND)lparam)))) return 0;
        if (lparam != 0 && (HWND) lparam == g_address) {
#ifdef _DEBUG
            if (HIWORD(wparam) == EN_SETFOCUS && g_navigation_request != NULL)
                app_navigation_debug_log_request(g_navigation_request,
                        "address-edit", "focus-only-no-submit");
#endif
            return 0;
        }
        if (g_tabs_enabled && LOWORD(wparam) >= APP_CMD_TAB_FIRST &&
                LOWORD(wparam) < APP_CMD_TAB_FIRST + APP_TAB_MAX) {
            (void) app_tabs_select((int) LOWORD(wparam) - APP_CMD_TAB_FIRST);
            return 0;
        }
        switch (LOWORD(wparam)) {
        case APP_CMD_NEW_TAB:
            (void) app_tabs_new();
            return 0;
        case APP_CMD_CLOSE_TAB:
            app_tabs_close();
            return 0;
        case APP_CMD_BACK:
            app_go_back(hwnd);
            return 0;
        case APP_CMD_FORWARD:
            app_go_forward(hwnd);
            return 0;
        case APP_CMD_HOME:
            app_go_home(hwnd);
            return 0;
        case APP_CMD_ADDRESS:
            AppAddressBar_BeginEdit(g_address_bar);
            return 0;
        case APP_CMD_DPAD_MODE:
            g_back_press_count = 0;
            app_set_dpad_scroll_mode(!g_dpad_scroll_mode, 1);
            return 0;
        case APP_CMD_REFRESH:
            app_refresh(hwnd);
            return 0;
        case APP_CMD_STOP:
            app_stop_navigation();
            return 0;
        case APP_CMD_VISITS_LATEST:
        case APP_CMD_VISITS_OLDER:
        case APP_CMD_VISITS_CLEAR:
            if (g_tabs_closing || !g_visits_enabled ||
                    g_page_kind != APP_I18N_PAGE_HISTORY ||
                    g_tab->visits_request_id || g_navigation_request != NULL)
                return 0;
            if (LOWORD(wparam) == APP_CMD_VISITS_CLEAR) {
                WCHAR prompt[512];
                unsigned long tab_id;
                unsigned long generation;

                tab_id = g_app.tab_id;
                generation = (unsigned long) g_app.navigation_generation;
                AppI18n_LoadString(APP_TEXT_ERROR_VISITS_CLEAR_CONFIRM,
                        prompt, 512);
                if (MessageBoxW(hwnd, prompt, L"Positron",
                        MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
                if (g_tabs_closing || g_app.tab_id != tab_id ||
                        (unsigned long) g_app.navigation_generation != generation ||
                        g_page_kind != APP_I18N_PAGE_HISTORY ||
                        g_navigation_request != NULL) return 0;
                app_visits_request(0, 1);
            } else if (LOWORD(wparam) == APP_CMD_VISITS_OLDER) {
                if (g_tab->visits == NULL || !g_tab->visits->has_more ||
                        g_tab->visits->count <= 0) return 0;
                app_visits_request(g_tab->visits->entries[
                        g_tab->visits->count - 1].id, 0);
            } else app_visits_request(0, 0);
            g_tab->visits_redraw_pending = 1;
            app_visits_redraw(hwnd);
            return 0;
        case APP_CMD_HISTORY:
            (void) app_load_page_from(hwnd, "positron://history",
                    APP_HISTORY_NEW, -1, APP_NAV_SOURCE_MENU);
            return 0;
        case APP_CMD_DOWNLOADS:
            (void) app_load_page_from(hwnd, "positron://downloads",
                    APP_HISTORY_NEW, -1, APP_NAV_SOURCE_MENU);
            return 0;
        case APP_CMD_SETTINGS:
            (void) app_load_page_from(hwnd, "positron://settings",
                    APP_HISTORY_NEW, -1, APP_NAV_SOURCE_MENU);
            return 0;
        case APP_CMD_ABOUT:
            (void) app_load_page_from(hwnd, "positron://about",
                    APP_HISTORY_NEW, -1, APP_NAV_SOURCE_MENU);
            return 0;
        case APP_CMD_EXIT:
            PostMessage(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        break;
    case APP_WM_ADDRESS_GO:
        if (g_tabs_closing || wparam != g_app.tab_id) return 0;
#ifdef _DEBUG
        if (g_navigation_request != NULL)
            app_navigation_debug_log_request(g_navigation_request,
                    "address-submit", "explicit-go-message");
#endif
        if (lparam != 0) {
            (void) app_load_page(hwnd, (const char *) lparam,
                    APP_HISTORY_NEW, -1);
        } else {
            app_go_from_address(hwnd);
        }
        return 0;
    case APP_WM_ADDRESS_CANCEL:
        if (g_tabs_closing || wparam != g_app.tab_id) return 0;
        app_set_address(g_navigation_request != NULL ?
                g_navigation_request->url : g_current_url);
        app_restore_page_status();
        SetFocus((g_page_window != NULL) ? g_page_window : hwnd);
        return 0;
    case APP_WM_NAV_DONE:
        app_tabs_handle_done(hwnd, (AppNavigationRequest *) lparam,
                (unsigned long) wparam);
        return 0;
    case APP_WM_SCRIPT_NAVIGATE:
        if (g_tabs_closing || wparam != g_app.tab_id) return 0;
        app_handle_script_navigation(hwnd, (AppScriptContext *) lparam);
        return 0;
    case APP_WM_FILE_PICKER:
        if (g_tabs_closing || wparam != g_app.tab_id) return 0;
        (void) app_file_picker_process(hwnd);
        return 0;
    case APP_WM_DOWNLOAD_SAVE:
        if (g_tabs_closing || wparam != g_app.tab_id || g_tab->download_save_pending != 2 ||
                (unsigned long) lparam != g_tab->download_save_generation) return 0;
        g_tab->download_save_pending = 0;
        app_download_prepare_sync(0);
        if (g_page_kind != APP_I18N_PAGE_DOWNLOADS || g_navigation_request != NULL ||
                (unsigned long) lparam != AppDownloadPrepare_Generation(g_tab->download_prepare) ||
                !AppDownloadPrepare_CanDownload(g_tab->download_prepare) || g_download_picker_open ||
                GetForegroundWindow() != hwnd) return 0;
        g_tab->download_save_pending = 3; /* Private posted continuation, not URL permission. */
        app_downloads_command(hwnd, "#app-download-save");
        g_tab->download_save_pending = 0;
        return 0;
    case APP_WM_CONTROLS_REFRESH:
        {
            int form_reset;

            if (g_tabs_closing || (wparam >> 1) != g_app.tab_id ||
                    !g_script_refresh_pending ||
                    lparam != (LPARAM) g_script_refresh_context) {
                return 0;
            }
            form_reset = g_script_refresh_form_reset ||
                    ((wparam & 1) == APP_CONTROLS_REFRESH_FORM_RESET);
            g_script_refresh_pending = 0;
            g_script_refresh_form_reset = 0;
            g_script_refresh_context = NULL;
            if (lparam == (LPARAM) g_script && g_document != NULL &&
                    g_controls != NULL) {
                int refresh_result;
#ifdef _DEBUG
                DWORD refresh_started;

                refresh_started = GetTickCount();
#endif

                AppControls_PrepareReconcile(g_controls);
                refresh_result = app_relayout();
                if (refresh_result != 0 ||
                        (form_reset ?
                        AppControls_ReconcileAfterFormReset(g_controls,
                        g_document, g_script, g_scroll_x, g_scroll_y) :
                        AppControls_Reconcile(g_controls, g_document,
                        g_script, g_scroll_x, g_scroll_y)) != 0) {
#ifdef _DEBUG
                    app_script_debug_refresh("failed", refresh_result,
                            form_reset);
#endif
                    app_set_status(APP_TEXT_STATUS_LAYOUT);
                } else {
#ifdef _DEBUG
                    app_script_debug_refresh("complete", 0, form_reset);
#endif
                    InvalidateRect(g_page_window, NULL, FALSE);
                }
#ifdef _DEBUG
                AppDebug_LogElapsed("controls-refresh", refresh_started);
#endif
            }
        }
        return 0;
    case APP_WM_SETTINGS_WAKE:
        app_settings_tick(hwnd);
        return 0;
    case APP_WM_RUNTIME_WAKE:
        if (g_apps_open_tab) {
            SendMessageW(hwnd, WM_TIMER, APP_RUNTIME_TIMER_ID, 0);
        }
        return 0;
    case APP_WM_SCRIPT_WAKE:
        app_script_timer_sync(hwnd);
        return 0;
    case APP_WM_MEDIA_CLOSE:
        app_media_close_active();
        return 0;
    case WM_TIMER:
        if (wparam == APP_PAGE_MEDIA_TIMER_ID) {
            int slot;
            int any_active;

            any_active = 0;
            for (slot = 0; slot < APP_TAB_MAX; slot++) {
                if (g_tabs[slot].used && !g_tabs[slot].closing &&
                        g_tabs[slot].page_media != NULL) {
                    if (AppPageMedia_Tick(g_tabs[slot].page_media)) {
                        any_active = 1;
                    }
                }
            }
            if (!any_active) {
                KillTimer(hwnd, APP_PAGE_MEDIA_TIMER_ID);
            }
            return 0;
        }
        if (wparam == APP_BACK_HINT_TIMER_ID) {
            KillTimer(hwnd, APP_BACK_HINT_TIMER_ID);
            g_back_press_count = 0;
            app_restore_page_status();
            return 0;
        }
        if (wparam == APP_HEADLESS_TIMER_ID) {
            KillTimer(hwnd, APP_HEADLESS_TIMER_ID);
            if (g_headless_mode && !g_headless_done) {
                app_headless_complete(hwnd, 0, 1);
            }
            return 0;
        }
        if (wparam == APP_RUNTIME_TIMER_ID) {
            if (g_apps_open_tab) {
                int state;
                int rc;
                PRuntimeManifestInfo info;
                char url[APP_URL_MAX];
                state=AppRuntimeApp_State(g_runtime_app);
                if (g_tabs_closing || g_apps_open_tab!=g_app.tab_id ||
                        g_apps_open_document!=g_document || g_navigation_request) {
                    AppRuntimeApp_RequestClose(g_runtime_app);
                    g_apps_open_tab=0;
                } else if (state!=APP_RUNTIME_OPENING) {
                    g_apps_open_tab=0;
                    rc=state==APP_RUNTIME_READY && !AppRuntimeApp_InstallationAction(g_runtime_app) ?
                        AppRuntimeApp_Accept(g_runtime_app,&info,url,sizeof(url)) : PRUNTIME_STATE;
                    if (rc==PRUNTIME_OK) {
                        if(AppRuntimeApp_LaunchMode(g_runtime_app)==PRUNTIME_LAUNCH_STANDALONE) {
                            (void)app_spawn_installed_app(info.id);
                            AppRuntimeApp_RequestClose(g_runtime_app);
                            return 0;
                        }
                        g_runtime_tab_id=g_app.tab_id;
                        if (app_load_page_from(hwnd,url,APP_HISTORY_NEW,-1,APP_NAV_SOURCE_MENU)) return 0;
                        g_runtime_tab_id=0;
                    }
                    AppRuntimeApp_RequestClose(g_runtime_app);
                    app_show_error(APP_TEXT_INSTALL_FAILED);
                }
                if (g_apps_open_tab) return 0;
            }
            if (g_tabs_closing) app_tabs_finish_close();
            else if (!g_runtime_tab_id &&
                    AppRuntimeApp_TryDestroy(&g_runtime_app) == 0) {
#ifdef _DEBUG
                if ((g_runtime_debug_mode == 2 || g_runtime_debug_mode == 4) && g_runtime_debug_phase == 5)
                    app_runtime_sql_debug_tick(hwnd);
#endif
                KillTimer(hwnd, APP_RUNTIME_TIMER_ID);
            }
#ifdef _DEBUG
            else if (g_runtime_debug_mode) app_runtime_debug_tick(hwnd);
#endif
            return 0;
        }
        if (wparam == APP_SETTINGS_TIMER_ID) {
            app_settings_tick(hwnd);
            return 0;
        }
        if (g_tabs_closing) return 0;
        if (wparam >= APP_NAV_SCRIPT_TIMER_BASE) {
            AppNavigationRequest *request;
            int advance_result;

            request = g_navigation_request;
            /* ID is process-unique, not a borrowed pointer or per-tab counter.
             * Late timers from cancelled/closed pages cannot advance C. */
            if (request == NULL || request->script_timer_id != (UINT) wparam ||
                    !app_navigation_can_apply(request)) return 0;
            KillTimer(hwnd, request->script_timer_id);
            request->script_timer_id = 0;
            advance_result = app_navigation_advance(hwnd, request);
            if (advance_result < 0) app_navigation_finish(request, 0);
            else if (advance_result > 0) app_navigation_finish(request, 1);
            return 0;
        }
        if (wparam == APP_LOADING_TIMER_ID) {
            app_navigation_loading_render(g_navigation_request);
            return 0;
        }
        if (wparam == APP_SCRIPT_TIMER_ID && g_script != NULL) {
#ifdef _DEBUG
            DWORD checkpoint_started;
            DWORD checkpoint_elapsed;
            int checkpoint_result;
            char checkpoint_message[160];

            checkpoint_started = GetTickCount();
            checkpoint_result = AppScript_RunTaskCheckpoint(g_script,
                    checkpoint_started);
            checkpoint_elapsed = GetTickCount() - checkpoint_started;
            if (checkpoint_result != 0 || checkpoint_elapsed >= 250UL) {
                _snprintf(checkpoint_message,
                        sizeof(checkpoint_message) - 1,
                        "positron script-checkpoint result=%d elapsed_ms=%lu\r\n",
                        checkpoint_result,
                        (unsigned long) checkpoint_elapsed);
                checkpoint_message[sizeof(checkpoint_message) - 1] = '\0';
                AppDebug_Log(checkpoint_message);
            }
#else
            (void) AppScript_RunTaskCheckpoint(g_script, GetTickCount());
#endif
            app_script_timer_sync(hwnd);
        }
        return 0;
#ifdef WM_GETICON
    case WM_GETICON:
        if (g_standalone_mode) {
            if (wparam == ICON_SMALL && g_standalone_small_icon != NULL)
                return (LRESULT) g_standalone_small_icon;
            if (wparam == ICON_BIG && g_standalone_big_icon != NULL)
                return (LRESULT) g_standalone_big_icon;
        }
        break;
#endif
    case WM_CLOSE:
        app_media_close_active();
        if (g_tabs_enabled) {
            app_tabs_close_all(hwnd);
            return 0;
        }
        app_page_pointer_cancel(g_page_window);
        KillTimer(hwnd, APP_LOADING_TIMER_ID);
        if (g_navigation_request != NULL || g_retired_navigation != NULL) {
            g_navigation_closing = 1;
            app_navigation_cancel_all();
            if (g_retired_navigation != NULL) {
                EnableWindow(hwnd, FALSE);
                return 0;
            }
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        app_media_close_active();
        KillTimer(hwnd, APP_PAGE_MEDIA_TIMER_ID);
        {
            int slot;
            for (slot = 0; slot < APP_TAB_MAX; slot++) {
                if (g_tabs[slot].page_media != NULL) {
                    AppPageMedia_Destroy(g_tabs[slot].page_media);
                    g_tabs[slot].page_media = NULL;
                }
            }
        }
        AppMediaLoader_Shutdown();
        /* Navigation has already drained before WM_DESTROY.  The private
         * host context is the single owner of the remaining page, history,
         * command bar and DLL shutdown sequence. */
        SendMessageW(hwnd,WM_SETICON,ICON_SMALL,0);
        SendMessageW(hwnd,WM_SETICON,ICON_BIG,0);
        if (g_standalone_big_icon != NULL || g_standalone_small_icon != NULL) {
            app_set_class_icon(hwnd, NULL, NULL);
        }
        AppRuntimeIcon_Destroy(&g_standalone_small_icon,&g_standalone_big_icon);
        KillTimer(hwnd, APP_SCRIPT_TIMER_ID);
        g_script_timer_ms = 0;
        KillTimer(hwnd, APP_RUNTIME_TIMER_ID);
        KillTimer(hwnd, APP_LOADING_TIMER_ID);
        KillTimer(hwnd, APP_HEADLESS_TIMER_ID);
        KillTimer(hwnd, APP_BACK_HINT_TIMER_ID);
        g_script_refresh_pending = 0;
        g_script_refresh_form_reset = 0;
        g_script_refresh_context = NULL;
        app_file_picker_cancel_pending();
        if (g_tabs_enabled) {
            app_tabs_shutdown();
        } else if (g_controls != NULL) {
            AppControls_Destroy(g_controls);
            g_controls = NULL;
        }
        app_page_paint_buffer_release();
        AppAddressBar_Destroy(g_address_bar);
        g_address_bar = NULL;
        app_cookie_jar_shutdown();
        AppHostContext_Shutdown(&g_app);
        AppDebug_EndSession();
        PostQuitMessage(g_headless_mode ? g_headless_exit_code : 0);
        return 0;
    }
    return DefWindowProc(hwnd, message, wparam, lparam);
}

static int app_create_controls(HWND hwnd)
{
    HWND address;
    WNDPROC original_proc;

    g_address_bar = AppAddressBar_Create(g_instance, hwnd, APP_ID_ADDRESS);
    if(g_standalone_mode) AppAddressBar_SetVisible(g_address_bar,0);
    address = AppAddressBar_Edit(g_address_bar);
    if (address == NULL) {
        return 1;
    }
    SendMessage(address, WM_SETFONT, (WPARAM) GetStockObject(SYSTEM_FONT),
            TRUE);
    original_proc = (WNDPROC) SetWindowLong(address,
            GWL_WNDPROC, (LONG) app_address_proc);
    AppHostContext_SetAddress(&g_app, address, original_proc);
    if (original_proc == NULL) {
        return 1;
    }
    AppAddressBar_SetSipAuto(g_address_bar,
            g_settings_values.sip_auto_enabled);
    app_update_dpad_ui();
    return 0;
}

static void app_dispatch_ui_message(MSG *message)
{
    int address_message;

    address_message = message->hwnd != NULL &&
            g_address_bar != NULL && (message->hwnd == g_address ||
            message->hwnd == AppAddressBar_View(g_address_bar));
    if (message->message == WM_KEYDOWN && message->wParam == VK_ESCAPE &&
            !address_message && !app_is_editing_text() &&
            !app_is_combobox_dropped()) {
        if ((message->lParam & 0x40000000L) == 0) {
            app_handle_back_key(g_window);
        }
        return;
    }
    /* These are native EDIT/custom presentation messages, not a dialog or
     * command-bar interaction. Keep pointer/focus/typing and private worker
     * completion out of the modeless-dialog navigation filter. */
    if (address_message || (message->message >= APP_WM_ADDRESS_GO &&
            message->message <= APP_WM_DOWNLOAD_SAVE) ||
            ((g_menu_bar == NULL ||
            !IsCommandBarMessage(g_menu_bar, message)) &&
            !IsDialogMessage(g_window, message))) {
        TranslateMessage(message);
        DispatchMessage(message);
    }
}

static int app_create_page_window(HWND hwnd)
{
    HWND page_window;
    DWORD style;

    /* Match the WM6 SDK PViewCE pattern: the parent owns the command bar,
     * while the same top-level window's content child owns native scrolling. */
    style = WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    if (!g_headless_mode) {
        style |= WS_HSCROLL | WS_VSCROLL;
    }
    page_window = CreateWindowExW(WS_EX_CONTROLPARENT, APP_PAGE_CLASS_NAME, L"",
            style,
            0, 0, 1, 1, hwnd, NULL, g_instance, NULL);
    AppHostContext_SetPageWindow(&g_app, page_window);
    return (page_window == NULL) ? 1 : 0;
}

/* Tabs are a platform owner, not a second history or navigation engine.
 * Stable slots keep callback pw valid until every worker has been joined. */
static int app_standalone_softkeys_apply(void *pw, const AppRuntimeSoftkeys *softkeys)
{
    AppRuntimeSoftkeys defaults;
    if (!g_standalone_mode || !IsWindow(g_window)) return 0;
    if (!softkeys) {
        if (g_standalone_softkeys_owner!=(AppRuntimeServices *)pw) return 1;
        /* Reattach the saved popup before the root menu or page is destroyed.
         * The root owns it again; no detached HMENU is leaked or double-freed. */
        memset(&defaults,0,sizeof(defaults)); defaults.configured=1;
        strcpy(defaults.left.label,"App"); strcpy(defaults.right.label,"Menu");
        (void)AppRuntimeSoftkeys_Apply(&defaults,g_window,g_menu_bar,
                g_menu_bar_is_ce5_cmdbar,g_dpad_scroll_mode,&g_standalone_left_popup);
        memset(&g_standalone_softkeys,0,sizeof(g_standalone_softkeys));
        g_standalone_softkeys_owner=NULL; g_standalone_left_popup=NULL;
        app_tabs_update_menu();
        return 1;
    }
    if (!AppRuntimeSoftkeys_Apply(softkeys,g_window,g_menu_bar,
            g_menu_bar_is_ce5_cmdbar,g_dpad_scroll_mode,&g_standalone_left_popup)) return 0;
    g_standalone_softkeys=*softkeys;
    g_standalone_softkeys_owner=(AppRuntimeServices *)pw;
    return 1;
}

static void app_tabs_update_menu(void)
{
    HMENU menu;
    WCHAR text[160];
    WCHAR title[120];
    static char utf8_title[PCORE_DOCUMENT_TITLE_MAX_BYTES + 1U];
    static WCHAR wide_title[PCORE_DOCUMENT_TITLE_MAX_BYTES + 2U];
    AppTab *tab;
    int i;
    int j;
    int n;
    int bytes;
    UINT flags;

    if (!g_tabs_enabled || g_menu_bar == NULL) return;
    if (g_standalone_mode && g_standalone_softkeys.configured) {
        (void)AppRuntimeSoftkeys_Apply(&g_standalone_softkeys,g_window,g_menu_bar,
                g_menu_bar_is_ce5_cmdbar,g_dpad_scroll_mode,&g_standalone_left_popup);
        return;
    }
    menu = app_menu_bar_get_submenu(g_menu_bar, APP_CMD_TABS);
    if (menu == NULL) return;
    /* GetMenuItemCount is not exported by the WM6 SDK. Bounded positional
     * deletion works with the native two-softkey menu implementation. */
    for (i = 0; i < APP_TAB_MAX + 7; i++) {
        if (!DeleteMenu(menu, 0, MF_BYPOSITION)) break;
    }
    if(g_standalone_mode) {
        HMENU right;
        HMENU root;
        AppI18n_LoadString(APP_TEXT_MENU_REFRESH,text,160);
        AppendMenuW(menu,MF_STRING,APP_CMD_REFRESH,text);
        right=app_menu_bar_get_submenu(g_menu_bar,APP_CMD_MENU);
        if(right) {
            for(i=0;i<32;++i) if(!DeleteMenu(right,0,MF_BYPOSITION)) break;
            AppI18n_LoadString(g_dpad_scroll_mode ? APP_TEXT_DPAD_MENU_FOCUS : APP_TEXT_DPAD_MENU_SCROLL,text,160);
            AppendMenuW(right,MF_STRING,APP_CMD_DPAD_MODE,text);
            AppendMenuW(right,MF_SEPARATOR,0,NULL);
            AppI18n_LoadString(APP_TEXT_MENU_EXIT,text,160);
            AppendMenuW(right,MF_STRING,APP_CMD_EXIT,text);
        }
        root=NULL;
#ifdef _WIN32_WCE
        if(g_menu_bar_is_ce5_cmdbar) root=CommandBar_GetMenu(g_menu_bar,0);
        else {
            TBBUTTONINFO button;
            memset(&button,0,sizeof(button)); button.cbSize=sizeof(button);
            button.dwMask=TBIF_TEXT; button.pszText=g_standalone_title;
            SendMessage(g_menu_bar,TB_SETBUTTONINFO,APP_CMD_TABS,(LPARAM)&button);
        }
#else
        root=GetMenu(g_window);
#endif
        if(root) {
#ifdef _WIN32_WCE
            MENUITEMINFOW item;
            memset(&item,0,sizeof(item)); item.cbSize=sizeof(item);
            item.fMask=MIIM_TYPE; item.fType=MFT_STRING; item.dwTypeData=g_standalone_title;
            SetMenuItemInfoW(root,0,TRUE,&item);
            AppI18n_LoadString(APP_TEXT_MENU_MENU,text,160); item.dwTypeData=text;
            SetMenuItemInfoW(root,1,TRUE,&item);
#else
            ModifyMenuW(root,0,MF_BYPOSITION|MF_POPUP|MF_STRING,(UINT_PTR)menu,g_standalone_title);
            AppI18n_LoadString(APP_TEXT_MENU_MENU,text,160);
            ModifyMenuW(root,1,MF_BYPOSITION|MF_POPUP|MF_STRING,(UINT_PTR)right,text);
#endif
#ifdef _WIN32_WCE
            CommandBar_DrawMenuBar(g_menu_bar,0);
#else
            DrawMenuBar(g_window);
#endif
        }
        return;
    }
    AppI18n_LoadString(APP_TEXT_MENU_BACK, text, 160);
    flags = PBrowser_HistoryBackTarget(g_history, &i) != NULL ?
            MF_ENABLED : MF_GRAYED;
    AppendMenuW(menu, MF_STRING | flags, APP_CMD_BACK, text);
    if (PBrowser_HistoryForwardTarget(g_history, &i) != NULL) {
        AppI18n_LoadString(APP_TEXT_MENU_FORWARD, text, 160);
        AppendMenuW(menu, MF_STRING, APP_CMD_FORWARD, text);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    for (i = 0; i < g_tab_count; i++) {
        tab = &g_tabs[g_tab_order[i]];
        utf8_title[0] = '\0';
        bytes = 0;
        if (tab->host.navigation_request != NULL) {
            app_copy_text(utf8_title, sizeof(utf8_title),
                    tab->host.navigation_request->url);
        } else if (tab->discarded && tab->discarded_title[0] != '\0') {
            app_copy_text(utf8_title, sizeof(utf8_title),
                    tab->discarded_title);
        } else if (tab->host.document != NULL) {
            (void) PCore_DocumentTitle(tab->host.document, utf8_title,
                    sizeof(utf8_title), &bytes);
        }
        if (utf8_title[0] == '\0') app_copy_text(utf8_title,
                sizeof(utf8_title), tab->host.current_url);
        if (strcmp(utf8_title, APP_URL_NEWTAB) == 0 ||
                utf8_title[0] == '\0') {
            AppI18n_LoadString(APP_TEXT_MENU_NEW_TAB, title, 120);
        } else {
            app_utf8_to_wide(utf8_title, wide_title,
                    sizeof(wide_title) / sizeof(wide_title[0]));
            j = lstrlenW(wide_title);
            if (j > 119) j = 119;
            memcpy(title, wide_title, (size_t) j * sizeof(WCHAR));
            title[j] = L'\0';
            j = lstrlenW(title);
            if (j > 0 && title[j - 1] >= 0xd800 && title[j - 1] <= 0xdbff)
                title[j - 1] = L'\0';
        }
        /* Menu ampersands are markup; page titles must remain literal. */
        n = 0;
        text[n++] = (WCHAR) (L'1' + i);
        text[n++] = L'.';
        text[n++] = L' ';
        for (j = 0; title[j] != L'\0' && n < 156; j++) {
            if (title[j] < L' ') continue;
            if (title[j] == L'&') text[n++] = L'&';
            text[n++] = title[j];
        }
        text[n] = L'\0';
        AppendMenuW(menu, MF_STRING | (tab == g_tab ? MF_CHECKED : 0),
                APP_CMD_TAB_FIRST + g_tab_order[i], text);
    }
    if (g_tab_count > 0) {
        tab = &g_tabs[g_tab_order[g_tab_count - 1]];
        if (tab->host.navigation_request != NULL ||
                strcmp(tab->host.current_url, APP_URL_NEWTAB) != 0) {
            AppI18n_LoadString(APP_TEXT_MENU_NEW_TAB, text, 160);
            AppendMenuW(menu, MF_STRING | (g_tab_count >= APP_TAB_MAX ?
                    MF_GRAYED : 0), APP_CMD_NEW_TAB, text);
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    if (g_navigation_request != NULL && !g_navigation_closing) {
        AppI18n_LoadString(APP_TEXT_MENU_STOP, text, 160);
        AppendMenuW(menu, MF_STRING, APP_CMD_STOP, text);
    } else {
        AppI18n_LoadString(APP_TEXT_MENU_REFRESH, text, 160);
        AppendMenuW(menu, MF_STRING, APP_CMD_REFRESH, text);
    }
    AppI18n_LoadString(APP_TEXT_MENU_CLOSE_TAB, text, 160);
    AppendMenuW(menu, MF_STRING, APP_CMD_CLOSE_TAB, text);
}

static int app_page_media_launch_video(void *pw, const char *url)
{
    return app_media_open_target((HWND)pw, url, 0);
}

static void app_page_media_timer_sync(HWND hwnd)
{
    int slot;
    int any_active;

    if (hwnd == NULL || !IsWindow(hwnd)) return;
    any_active = 0;
    for (slot = 0; slot < APP_TAB_MAX; slot++) {
        if (g_tabs[slot].used && !g_tabs[slot].closing &&
                AppPageMedia_HasActiveAudio(g_tabs[slot].page_media)) {
            any_active = 1;
            break;
        }
    }
    if (any_active) {
        SetTimer(hwnd, APP_PAGE_MEDIA_TIMER_ID, 250, NULL);
    } else {
        KillTimer(hwnd, APP_PAGE_MEDIA_TIMER_ID);
    }
}

static int app_tab_can_discard(const AppTab *tab, int allow_active)
{
    if (tab == NULL || !tab->used || tab->closing || tab->discarded) return 0;
    if (!allow_active && tab == g_tab) return 0;
    if (tab->host.document == NULL || tab->host.navigation_request != NULL) return 0;
    if (tab->host.tab_id == g_runtime_tab_id) return 0;
    if (tab->host.current_url[0] == '\0' ||
            strcmp(tab->host.current_url, APP_URL_NEWTAB) == 0) return 0;
    if (AppPageMedia_HasActiveAudio(tab->page_media)) return 0;
    return 1;
}

static int app_tab_discard(AppTab *tab)
{
    AppTab *saved;
    char title[APP_HOST_TITLE_MAX];
    int bytes;

    if (!app_tab_can_discard(tab, 1)) return 0;
    title[0] = '\0';
    bytes = 0;
    (void) PCore_DocumentTitle(tab->host.document, title, sizeof(title), &bytes);
    if (title[0] == '\0') {
        app_copy_text(title, sizeof(title), tab->host.current_url);
    }
    app_copy_text(tab->discarded_url, sizeof(tab->discarded_url),
            tab->host.current_url);
    app_copy_text(tab->discarded_title, sizeof(tab->discarded_title), title);
    tab->discarded_scroll_x = tab->host.scroll_x;
    tab->discarded_scroll_y = tab->host.scroll_y;

    saved = g_tab;
    g_tab = tab;
    app_history_save_scroll();
    if (g_page_media != NULL) {
        AppPageMedia_ClearPage(g_page_media);
    }
    if (g_script != NULL) {
        (void) AppScript_PageTeardown(g_script);
    }
    if (g_controls != NULL) {
        AppControls_ClearPage(g_controls);
    }
    AppHostContext_ReleasePage(&g_app);
    free(tab->visits);
    tab->visits = NULL;
    free(tab->downloads);
    tab->downloads = NULL;
    tab->discarded = 1;
    g_tab = saved;
    return 1;
}

static int app_tabs_discard_for_memory_pressure(int for_video_launch,
        int allow_active_if_critical)
{
    MEMORYSTATUS ms;
    int slot;
    int discarded;

    discarded = 0;
    PHttp_TrimCaches();
    PCore_TrimCaches();
    if (!g_tabs_closing) {
        for (slot = 0; slot < APP_TAB_MAX; slot++) {
            if (g_tabs[slot].used && !g_tabs[slot].closing &&
                    g_tabs[slot].host.script != NULL) {
                AppScript_CollectGarbage(g_tabs[slot].host.script);
            }
        }
    }
    if (g_tabs_closing) {
        AppMediaLoader_UnloadIfIdle();
        return 0;
    }

    memset(&ms, 0, sizeof(ms));
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);

    if (for_video_launch || ms.dwAvailPhys < APP_LOW_MEM_DISCARD_BG_BYTES) {
        for (slot = 0; slot < APP_TAB_MAX; slot++) {
            if (app_tab_can_discard(&g_tabs[slot], 0)) {
                if (app_tab_discard(&g_tabs[slot])) {
                    discarded++;
                }
            }
        }
    }

    memset(&ms, 0, sizeof(ms));
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);

    if (allow_active_if_critical && ms.dwAvailPhys < APP_LOW_MEM_DISCARD_ALL_BYTES) {
        if (g_tab != NULL && app_tab_can_discard(g_tab, 1)) {
            if (app_tab_discard(g_tab)) {
                discarded++;
                if (g_page_window != NULL && IsWindow(g_page_window)) {
                    InvalidateRect(g_page_window, NULL, TRUE);
                }
            }
        }
    }

    AppMediaLoader_UnloadIfIdle();
    if (discarded > 0) {
        app_tabs_update_menu();
    }
    return discarded;
}

static void app_tab_restore_discarded(HWND hwnd, AppTab *tab)
{
    char url[APP_HOST_URL_MAX];

    if (tab == NULL || !tab->used || tab->closing || !tab->discarded ||
            tab->discarded_url[0] == '\0') {
        return;
    }
    app_copy_text(url, sizeof(url), tab->discarded_url);
    tab->discarded = 0;
    tab->discarded_url[0] = '\0';
    tab->discarded_title[0] = '\0';
    (void) app_load_page_from(hwnd, url, APP_HISTORY_REFRESH, -1,
            APP_NAV_SOURCE_MENU);
}

static void app_tab_release(AppTab *tab)
{
    AppTab *saved;

    saved = g_tab;
    g_tab = tab;
    tab->discarded = 0;
    (void) AppDownloadPrepare_TryDestroy(&tab->download_prepare);
    if (g_page_media != NULL) {
        AppPageMedia_Destroy(g_page_media);
        g_page_media = NULL;
    }
    if (g_script != NULL) (void) AppScript_PageTeardown(g_script);
    if (g_controls != NULL) AppControls_Destroy(g_controls);
    g_controls = NULL;
    AppHostContext_ReleasePage(&g_app);
    free(tab->visits);
    tab->visits = NULL;
    free(tab->downloads);
    tab->downloads = NULL;
    if (g_history != NULL) PBrowser_HistoryDestroy(g_history);
    g_history = NULL;
    if (g_page_window != NULL) DestroyWindow(g_page_window);
    g_page_window = NULL;
    if (tab->host.tab_id == g_runtime_tab_id) {
        g_runtime_tab_id = 0;
        AppRuntimeApp_RequestClose(g_runtime_app);
    }
    g_tab = saved;
}

static void app_tabs_finish_close(void)
{
    int i;

    if (!g_tabs_enabled) return;
    if (g_tabs_closing) {
        if (g_settings_store != NULL) return;
        for (i = 0; i < APP_TAB_MAX; i++) {
            if (AppDownloadPrepare_TryDestroy(&g_tabs[i].download_prepare) != 0) return;
            if (g_tabs[i].used && (g_tabs[i].host.navigation_request != NULL ||
                    g_tabs[i].host.retired_navigation != NULL ||
                    g_tabs[i].download_prepare != NULL)) return;
        }
        /* No session may retain a queue alias while its worker is closing. */
        for (i = 0; i < APP_TAB_MAX; ++i)
            AppScript_RevokeRuntime(g_tabs[i].host.script);
        AppRuntimeApp_RequestClose(g_runtime_app);
        if (AppRuntimeApp_TryDestroy(&g_runtime_app) != 0) return;
        DestroyWindow(g_window);
        return;
    }
    for (i = 0; i < APP_TAB_MAX; i++) {
        if (g_tabs[i].used && g_tabs[i].closing &&
                g_tabs[i].host.navigation_request == NULL &&
                g_tabs[i].host.retired_navigation == NULL &&
                AppDownloadPrepare_TryDestroy(&g_tabs[i].download_prepare) == 0) {
            app_tab_release(&g_tabs[i]);
            memset(&g_tabs[i], 0, sizeof(g_tabs[i]));
        }
    }
}

static void app_tabs_handle_done(HWND hwnd, AppNavigationRequest *request,
        unsigned long tab_id)
{
    AppTab *saved;
    AppTab *owner;
    AppNavigationRequest *retired;
    int i;

    if (!g_tabs_enabled) {
        app_navigation_handle_done(hwnd, request);
        return;
    }
    if (request == NULL) return;
    owner = NULL;
    for (i = 0; i < APP_TAB_MAX && owner == NULL; i++) {
        if (!g_tabs[i].used || g_tabs[i].host.tab_id != tab_id) continue;
        if (g_tabs[i].host.navigation_request == request) owner = &g_tabs[i];
        for (retired = g_tabs[i].host.retired_navigation; retired != NULL;
                retired = retired->retired_next) {
            if (retired == request) owner = &g_tabs[i];
        }
    }
    /* A queued completion must prove ownership before dereferencing lparam. */
    if (owner == NULL) return;
    if (owner != g_tab && !owner->closing &&
            owner->host.navigation_request == request) {
        if (request->worker_thread != NULL) {
            WaitForSingleObject(request->worker_thread, INFINITE);
            CloseHandle(request->worker_thread);
            request->worker_thread = NULL;
        }
        request->completion_pending = 1;
        return;
    }
    saved = g_tab;
    g_tab = owner;
    request->completion_pending = 0;
    app_navigation_handle_done(hwnd, request);
    g_tab = saved;
    app_tabs_finish_close();
}

static int app_tabs_select(int slot)
{
    AppTab *old;
    AppNavigationRequest *request;
    RECT page;
    RECT outer;
    int result;

    if (!g_tabs_enabled || g_tabs_closing || slot < 0 || slot >= APP_TAB_MAX ||
            !g_tabs[slot].used || g_tabs[slot].closing || g_file_picker_active)
        return 0;
    if (&g_tabs[slot] == g_tab) return 1;
    old = g_tab;
    old->download_save_pending = 0;
    old->saved_focus = GetFocus();
    old->address_editing = AppAddressBar_IsEditing(g_address_bar);
    if (old->address_editing) {
        GetWindowTextW(g_address, old->address_text, APP_HOST_URL_MAX);
        SendMessage(g_address, EM_GETSEL, (WPARAM) &old->address_start,
                (LPARAM) &old->address_end);
    }
    SetFocus(g_page_window);
    AppAddressBar_EndEdit(g_address_bar);
    app_file_picker_cancel_pending();
    app_page_pointer_cancel(g_page_window);
    KillTimer(g_window, APP_LOADING_TIMER_ID);
    request = g_navigation_request;
    if (request != NULL && request->script_timer_id != 0) {
        KillTimer(g_window, request->script_timer_id);
        request->script_timer_id = 0;
    }
    if (g_script != NULL) {
        (void) AppScript_SetFocus(g_script, 0);
        (void) AppScript_SetVisibility(g_script, 1);
    }
    ShowWindow(g_page_window, SW_HIDE);
    g_tab = &g_tabs[slot];
    /* Keep the shared shell activation state, not a stale per-tab snapshot. */
    g_shell_activate = old->host.shell_activate;
    request = g_navigation_request;
    app_set_address(request != NULL ? request->url : g_current_url);
    app_restore_page_status();
    app_page_rect(g_window, &page);
    GetWindowRect(g_page_window, &outer);
    if (outer.right - outer.left != page.right - page.left ||
            outer.bottom - outer.top != page.bottom - page.top)
        app_reposition_page(g_window);
    ShowWindow(g_page_window, SW_SHOW);
    if (g_script != NULL) {
        (void) AppScript_SetVisibility(g_script, 0);
        (void) AppScript_SetFocus(g_script, 1);
        if (AppScript_HasPendingNavigation(g_script))
            PostMessage(g_window, APP_WM_SCRIPT_NAVIGATE, g_app.tab_id,
                    (LPARAM) g_script);
    }
    if (g_script_refresh_pending)
        PostMessage(g_window, APP_WM_CONTROLS_REFRESH,
                (g_app.tab_id << 1) | (g_script_refresh_form_reset ?
                APP_CONTROLS_REFRESH_FORM_RESET : 0),
                (LPARAM) g_script_refresh_context);
    if (g_tab->address_editing) {
        AppAddressBar_BeginEdit(g_address_bar);
        SetWindowTextW(g_address, g_tab->address_text);
        SendMessage(g_address, EM_SETSEL, g_tab->address_start,
                g_tab->address_end);
    } else if (g_tab->saved_focus != NULL &&
            IsWindow(g_tab->saved_focus) &&
            IsChild(g_page_window, g_tab->saved_focus)) {
        SetFocus(g_tab->saved_focus);
    } else {
        SetFocus(g_page_window);
    }
    app_tabs_update_menu();
    InvalidateRect(g_page_window, NULL, FALSE);
    if (g_page_kind == APP_I18N_PAGE_HISTORY && g_tab->visits_reload_pending) {
        app_visits_request(0, 0);
        g_tab->visits_redraw_pending = 1;
    }
    if (g_page_kind == APP_I18N_PAGE_DOWNLOADS && g_tab->downloads_request_id == 0) {
        app_downloads_request(g_tab->downloads_before_id, 0);
        g_tab->downloads_redraw_pending = 1;
    }
    if (g_page_kind == APP_I18N_PAGE_APPS && request == NULL)
        (void)app_load_local_page(g_window,"positron://apps",APP_HISTORY_REFRESH,-1);
    if (g_tab->visits_redraw_pending) app_visits_redraw(g_window);
    if (request != NULL) {
        SetTimer(g_window, APP_LOADING_TIMER_ID, APP_LOADING_INTERVAL_MS, NULL);
        if (request->completion_pending) {
            app_tabs_handle_done(g_window, request, g_app.tab_id);
        } else if (request->worker_thread == NULL) {
            result = app_navigation_schedule_script(request);
            if (result != 0) app_navigation_finish(request, 0);
        }
    }
    if (g_tab->discarded && request == NULL) {
        app_tab_restore_discarded(g_window, g_tab);
    }
    app_script_timer_sync(g_window);
    app_page_media_timer_sync(g_window);
    return 1;
}

static int app_tabs_new(void)
{
    AppTab *old;
    AppTab *tab;
    int slot;

    if (!g_tabs_enabled || g_tabs_closing || g_file_picker_active ||
            g_tab_sequence >= 0x3fffffffUL) return 0;
    for (slot = 0; slot < APP_TAB_MAX && g_tabs[slot].used; slot++) { }
    if (slot == APP_TAB_MAX) {
        app_set_status(APP_TEXT_STATUS_TAB_LIMIT);
        return 0;
    }
    old = g_tab;
    tab = &g_tabs[slot];
    memset(tab, 0, sizeof(*tab));
    AppHostContext_Init(&tab->host);
    tab->host.tab_id = ++g_tab_sequence;
    tab->host.instance = g_instance;
    tab->host.window = g_window;
    tab->host.menu_bar = g_menu_bar;
    tab->host.address = g_address;
    tab->host.address_original_proc = g_address_original_proc;
    tab->host.shell_activate = g_shell_activate;
    tab->host.core_initialized = g_core_initialized;
    tab->host.http_initialized = g_http_initialized;
    tab->host.dpi = g_dpi;
    tab->host.history = PBrowser_HistoryCreate();
    if (tab->host.history == NULL) goto failed;
    /* Construct an empty native owner before touching the selected page. */
    g_tab = tab;
    if (app_create_page_window(g_window) != 0) goto failed;
    ShowWindow(g_page_window, SW_HIDE);
    g_controls = AppControls_Create(g_page_window, g_instance, &g_app,
            app_controls_changed, app_handle_form_submit, app_handle_form_enter);
    if (g_controls == NULL) goto failed;
    g_page_media = AppPageMedia_Create(g_page_window, g_instance,
            app_page_media_launch_video, g_window);
    app_bind_controls(g_controls);
    g_tab = old;
    tab->used = 1;
    g_tab_order[g_tab_count++] = slot;
    if (!app_tabs_select(slot)) goto failed;
    if (!app_load_page_from(g_window, APP_URL_NEWTAB, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_MENU)) {
        app_tabs_close();
        app_set_status(APP_TEXT_STATUS_TAB_FAILED);
        return 0;
    }
    return 1;
failed:
    g_tab = old;
    if (tab->used && g_tab_count > 0 &&
            g_tab_order[g_tab_count - 1] == slot) g_tab_count--;
    app_tab_release(tab);
    memset(tab, 0, sizeof(*tab));
    app_set_status(APP_TEXT_STATUS_TAB_FAILED);
    return 0;
}

static void app_tabs_close(void)
{
    AppTab *tab;
    AppTab *selected;
    int prevented;
    int i;
    int j;
    int target;

    if (!g_tabs_enabled || g_tabs_closing || g_file_picker_active) return;
    tab = g_tab;
    prevented = 0;
    if (g_script != NULL && (AppScript_BeforeUnload(g_script, &prevented) != 0 ||
            prevented)) return;
    if (g_tab_count == 1) {
        if (!app_tabs_new()) return;
        /* Allocate replacement first; failure must keep the last page. */
    }
    selected = g_tab;
    g_tab = tab;
    tab->closing = 1;
    g_navigation_closing = 1;
    app_navigation_cancel_all();
    target = -1;
    for (i = 0; i < g_tab_count; i++) {
        if (&g_tabs[g_tab_order[i]] == tab) {
            for (j = i; j + 1 < g_tab_count; j++)
                g_tab_order[j] = g_tab_order[j + 1];
            g_tab_count--;
            if (g_tab_count > 0)
                target = g_tab_order[i < g_tab_count ? i : g_tab_count - 1];
            break;
        }
    }
    if (selected != tab) target = (int) (selected - g_tabs);
    if (target >= 0) (void) app_tabs_select(target);
    app_tabs_finish_close();
    app_tabs_update_menu();
}

static void app_tabs_close_all(HWND hwnd)
{
    AppTab *saved;
    int i;

    saved = g_tab;
    g_tabs_closing = 1;
    if (g_runtime_app != NULL) SetTimer(hwnd, APP_RUNTIME_TIMER_ID, 100, NULL);
    if (g_settings_store != NULL) SetTimer(hwnd, APP_SETTINGS_TIMER_ID, 50, NULL);
    g_settings_bootstrapping = 0;
    for (i = 0; i < APP_TAB_MAX; ++i) {
        AppScript_RevokeSettings(g_tabs[i].host.script);
        AppScript_RevokeRuntime(g_tabs[i].host.script);
        if (g_tabs[i].host.navigation_request != NULL)
            AppScript_RevokeRuntime(g_tabs[i].host.navigation_request->script_candidate);
    }
    AppDownloads_RequestClose(g_downloads);
    if (g_downloads == NULL && g_settings_store != NULL)
        (void) AppSettingsStore_RequestClose(g_settings_store);
    KillTimer(hwnd, APP_SCRIPT_TIMER_ID);
    app_file_picker_cancel_pending();
    app_page_pointer_cancel(g_page_window);
    KillTimer(hwnd, APP_LOADING_TIMER_ID);
    for (i = 0; i < APP_TAB_MAX; i++) {
        if (!g_tabs[i].used) continue;
        g_tab = &g_tabs[i];
        g_tab->closing = 1;
        g_navigation_closing = 1;
        app_navigation_cancel_all();
    }
    g_tab = saved;
    EnableWindow(hwnd, FALSE);
    app_tabs_finish_close();
}

static void app_tabs_shutdown(void)
{
    int i;

    for (i = 0; i < APP_TAB_MAX; i++) {
        if (g_tabs[i].used) app_tab_release(&g_tabs[i]);
    }
    /* Shared address/menu and DLL init are released once by the shell. */
    g_tabs_enabled = 0;
    g_tab_count = 0;
}

#ifdef _DEBUG
static int app_tabs_debug_menu(int expect_forward)
{
    HMENU left;
    HMENU right;
    MENUITEMINFOW info;
    int i;
    int count;
    int back_count;
    int forward_count;
    int refresh_position;
    int close_position;

    left = app_menu_bar_get_submenu(g_menu_bar, APP_CMD_TABS);
    right = app_menu_bar_get_submenu(g_menu_bar, APP_CMD_MENU);
    if (left == NULL || right == NULL) return 1;
    /* Rebuild repeatedly to catch incomplete bounded deletion/duplicates. */
    for (i = 0; i < 3; i++) app_tabs_update_menu();
    back_count = 0;
    forward_count = 0;
    refresh_position = -1;
    close_position = -1;
    count = 0;
    for (i = 0; i < APP_TAB_MAX + 7; i++) {
        memset(&info, 0, sizeof(info));
        info.cbSize = sizeof(info);
        info.fMask = MIIM_ID | MIIM_STATE | MIIM_TYPE;
        if (!GetMenuItemInfoW(left, i, TRUE, &info)) break;
        count++;
        if (info.wID == APP_CMD_BACK) {
            back_count++;
            if (i != 0) return 1;
        } else if (info.wID == APP_CMD_FORWARD) {
            forward_count++;
            if (i != 1 || (info.fState & MF_GRAYED)) return 1;
        } else if (info.wID == APP_CMD_REFRESH) {
            refresh_position = i;
        } else if (info.wID == APP_CMD_CLOSE_TAB) {
            close_position = i;
        }
        if (i == (expect_forward ? 2 : 1) &&
                !(info.fType & MFT_SEPARATOR)) return 1;
    }
    if (back_count != 1 || forward_count != expect_forward ||
            refresh_position != count - 2 || close_position != count - 1)
        return 1;
    memset(&info, 0, sizeof(info));
    info.cbSize = sizeof(info);
    info.fMask = MIIM_ID;
    if (GetMenuItemInfoW(left, count, TRUE, &info) ||
            GetMenuItemInfoW(right, APP_CMD_BACK, FALSE, &info) ||
            GetMenuItemInfoW(right, APP_CMD_FORWARD, FALSE, &info) ||
            GetMenuItemInfoW(right, APP_CMD_REFRESH, FALSE, &info) ||
            GetMenuItemInfoW(right, APP_CMD_VISITS_LATEST, FALSE, &info) ||
            GetMenuItemInfoW(right, APP_CMD_VISITS_OLDER, FALSE, &info) ||
            GetMenuItemInfoW(right, APP_CMD_VISITS_CLEAR, FALSE, &info)) return 1;
    return 0;
}

static int app_tabs_debug_native_controls(void)
{
    PCoreTextInputInfo info;
    int x;
    int y;
    int result;

    memset(&info, 0, sizeof(info));
    if (PCore_TextInputInfo(g_document, 0, &info, NULL, 0) != 0) return 1;
    x = g_scroll_x;
    y = g_scroll_y;
    /* At 240x320 the form is below the fold. Paint assertions require real
     * visible children, not just a shown top-level window. */
    (void) app_scroll_to_position(g_page_window, 0, info.y);
    result = AppControls_DebugCheckNativeDispatch(g_controls);
    (void) app_scroll_to_position(g_page_window, x, y);
    return result;
}

/* Production adapters, independent new tabs, real native children and a
 * parked transport worker. No HTTP or fixtures leak into Release. */
static int app_tabs_debug_check(void)
{
    static const char response[] =
            "<html><head><title>Tab B</title>"
            "<script>var completedSentinel=43;</script>"
            "</head><body>loaded B</body></html>";
    static const char disabled_response[] =
            "<html><head><title>No author scripts</title>"
            "<script src='https://example.com/must-not-fetch.js'></script>"
            "<script>document.getElementById('policy-text').textContent='executed';</script>"
            "</head><body><p id='policy-text'>not executed</p></body></html>";
    AppTab *original;
    AppHostContext *shell;
    AppTab *a;
    AppNavigationRequest *request;
    AppScriptHostCallbacks callbacks;
    HANDLE document;
    HANDLE history;
    AppScriptContext *script;
    HWND edit;
    HWND child;
    WCHAR class_name[32];
    WCHAR actual[80];
    HMENU menu;
    MENUITEMINFOW menu_info;
    MSG message;
    DWORD started;
    UINT paused_timer;
    int scroll;
    int slot;
    int phase;
    int result;
    int initialized;
    int was_visible;
    int text_length;
    char log[96];
    char policy_text[64];

    shell = (AppHostContext *) malloc(sizeof(*shell));
    if (shell == NULL) return 1;
    memcpy(shell, &g_app, sizeof(*shell));
    original = g_tab;
    was_visible = IsWindowVisible(g_window);
    request = NULL;
    result = 1;
    phase = 1;
    if (!app_tabs_new() || g_tab_count != 2 || g_tab == original) goto done;
    a = g_tab;
    slot = (int) (a - g_tabs);
    if (!app_load_page_from(g_window, APP_URL_CONTROLS, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_MENU) || PBrowser_HistoryCount(g_history) != 2)
        goto done;
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.size = sizeof(callbacks);
    callbacks.pw = &g_app;
    callbacks.navigate = app_script_navigate;
    callbacks.scroll = app_script_scroll;
    phase = 11;
    g_script = AppScript_CreatePending(g_document, g_current_url, 2, 1, 1,
            "null", g_page_width, g_page_height, g_dpi, &callbacks, 1);
    if (g_script == NULL) goto done;
    phase = 12;
    started = GetTickCount();
    do {
        initialized = AppScript_InitializeStep(g_script, 1);
        if (initialized < 0 || (DWORD) (GetTickCount() - started) > 30000UL)
            goto done;
    } while (initialized == 0);
    phase = 13;
    if (app_history_debug_eval("var tabSentinel=42;") != PSCRIPT_OK) goto done;
    phase = 14;
    if (AppControls_Rebuild(g_controls, g_document, g_script, 0, 0) != 0)
        goto done;
    document = g_document;
    history = g_history;
    script = g_script;
    edit = NULL;
    for (child = GetWindow(g_page_window, GW_CHILD); child != NULL;
            child = GetWindow(child, GW_HWNDNEXT)) {
        if (GetClassNameW(child, class_name, 32) &&
                lstrcmpiW(class_name, L"EDIT") == 0) { edit = child; break; }
    }
    phase = 15;
    if (edit == NULL) goto done;
    SetWindowTextW(edit, L"retained input");
    (void) app_scroll_to_position(g_page_window, 0, 20);
    scroll = g_scroll_y;
    AppAddressBar_BeginEdit(g_address_bar);
    SetWindowTextW(g_address, L"https://example.com/unsent");
    SendMessage(g_address, EM_SETSEL, 4, 9);
    phase = 2;
    if (!app_tabs_select((int) (original - g_tabs)) || g_document != NULL ||
            PBrowser_HistoryCount(g_history) != 0 || !app_tabs_select(slot) ||
            g_document != document || g_history != history || g_script != script ||
            g_scroll_y != scroll || !IsWindow(edit) ||
            app_history_debug_eval("if(tabSentinel!==42)throw 1;") != PSCRIPT_OK)
        goto done;
    GetWindowTextW(edit, actual, 80);
    if (wcscmp(actual, L"retained input")) goto done;
    GetWindowTextW(g_address, actual, 80);
    if (!AppAddressBar_IsEditing(g_address_bar) ||
            wcscmp(actual, L"https://example.com/unsent") ||
            SendMessage(g_address, EM_GETSEL, 0, 0) != MAKELONG(4, 9)) goto done;
    AppAddressBar_EndEdit(g_address_bar);
    /* Late messages from another tab are rejected before borrowed pointers
     * are examined, even when stable slots/allocator addresses are reused. */
    SendMessage(g_window, APP_WM_ADDRESS_GO, original->host.tab_id, 1);
    SendMessage(g_window, APP_WM_SCRIPT_NAVIGATE, original->host.tab_id, 1);
    SendMessage(g_window, APP_WM_CONTROLS_REFRESH,
            original->host.tab_id << 1, 1);
    SendMessage(g_window, APP_WM_FILE_PICKER, original->host.tab_id, 0);
    if (g_document != document || g_script != script || g_tab_count != 2 ||
            PBrowser_HistoryCount(g_history) != 2) goto done;
    if (app_history_debug_eval("window.tabPreventClose=true;"
            "window.addEventListener('beforeunload',function(e){"
            "if(window.tabPreventClose)e.preventDefault();});") != PSCRIPT_OK)
        goto done;
    app_tabs_close();
    if (g_tab != a || g_tab_count != 2 || g_document != document ||
            app_history_debug_eval("window.tabPreventClose=false;") !=
            PSCRIPT_OK) goto done;
    phase = 3;
    if (!app_tabs_new() ||
            !app_load_page_from(g_window, APP_URL_CONTROLS, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_MENU)) goto done;
    /* A second control-bearing owner must not steal the first page's native
     * procedures. Exercise actual paint and EDIT/SELECT/BUTTON messages. */
    phase = 16;
    ShowWindow(g_window, SW_SHOW);
    if (app_tabs_debug_native_controls() != 0) goto done;
    phase = 161;
    if (!app_tabs_select(slot)) goto done;
    phase = 162;
    if (app_tabs_debug_native_controls() != 0) goto done;
    phase = 163;
    text_length = GetWindowTextLengthW(edit);
    SendMessage(edit, EM_SETSEL, text_length, text_length);
    SendMessage(edit, EM_REPLACESEL, FALSE, (LPARAM) L"!");
    GetWindowTextW(edit, actual, 80);
    if (wcscmp(actual, L"retained input!")) goto done;
    SendMessage(edit, EM_SETSEL, 0, -1);
    SendMessage(edit, EM_REPLACESEL, FALSE, (LPARAM) L"retained input");
    if (!app_tabs_select(g_tab_order[g_tab_count - 1]) ||
            !app_tabs_new() || g_tab_count != APP_TAB_MAX ||
            app_tabs_new() || g_tab_count != APP_TAB_MAX) goto done;
    menu = app_menu_bar_get_submenu(g_menu_bar, APP_CMD_TABS);
    app_tabs_update_menu();
    memset(&menu_info, 0, sizeof(menu_info));
    menu_info.cbSize = sizeof(menu_info);
    menu_info.fMask = MIIM_STATE;
    if (menu == NULL || GetMenuItemInfoW(menu, APP_CMD_NEW_TAB, FALSE,
            &menu_info) || !GetMenuItemInfoW(menu,
            APP_CMD_TAB_FIRST + (int) (g_tab - g_tabs), FALSE, &menu_info) ||
            !(menu_info.fState & MFS_CHECKED)) goto done;
    if (app_tabs_debug_menu(0) != 0) goto done;
    app_tabs_close();
    app_tabs_close();
    if (g_tab_count != 2 || !app_tabs_select(slot) || g_document != document)
        goto done;
    phase = 17;
    if (app_tabs_debug_native_controls() != 0) goto done;
    text_length = GetWindowTextLengthW(edit);
    SendMessage(edit, EM_SETSEL, text_length, text_length);
    SendMessage(edit, EM_REPLACESEL, FALSE, (LPARAM) L"!");
    GetWindowTextW(edit, actual, 80);
    if (wcscmp(actual, L"retained input!")) goto done;
    phase = 4;
    g_navigation_debug_worker_gate = CreateEvent(NULL, TRUE, TRUE, NULL);
    if (g_navigation_debug_worker_gate == NULL ||
            !app_navigation_start(g_window, "https://example.com/tab-b",
            "https://example.com/tab-b",
            PCORE_FORM_METHOD_GET, NULL, 0, NULL, APP_HISTORY_NEW, -1)) goto done;
    request = g_navigation_request;
    if (!request->javascript_enabled) goto done;
    g_settings_values.javascript_enabled = 0;
    if (PBrowser_NavigationResourceSetData(request->resource_transaction,
            request->resource_index, response, sizeof(response) - 1) != PBROWSER_OK)
        goto done;
    request->worker_succeeded = 1;
    if (!app_tabs_select((int) (original - g_tabs))) goto done;
    app_tabs_handle_done(g_window, request, original->host.tab_id);
    if (request->completion_pending || a->host.document != document) goto done;
    app_tabs_handle_done(g_window, request, a->host.tab_id);
    if (!request->completion_pending || a->host.document != document ||
            g_document != NULL || PBrowser_HistoryCount(g_history) != 0)
        goto done;
    if (!app_tabs_select(slot)) goto done;
    if (g_navigation_request != request || request->script_candidate == NULL ||
            request->script_timer_id == 0) goto done;
    paused_timer = request->script_timer_id;
    if (!app_tabs_select((int) (original - g_tabs)) ||
            request->script_timer_id != 0 || g_navigation_request != NULL)
        goto done;
    SendMessage(g_window, WM_TIMER, paused_timer, 0);
    if (!app_tabs_select(slot) || request->script_timer_id == 0 ||
            request->script_timer_id == paused_timer) goto done;
    SendMessage(g_window, WM_TIMER, paused_timer, 0);
    started = GetTickCount();
    while (g_navigation_request != NULL) {
        if ((DWORD) (GetTickCount() - started) > 30000UL) goto done;
        if (PeekMessage(&message, NULL, 0, 0, PM_REMOVE))
            app_dispatch_ui_message(&message);
        else Sleep(1);
    }
    request = NULL;
    if (strcmp(g_current_url, "https://example.com/tab-b") ||
            PBrowser_HistoryCount(g_history) != 3 || g_script == NULL ||
            app_history_debug_eval("if(completedSentinel!==43)throw 1;") !=
            PSCRIPT_OK) goto done;
    phase = 5;
    document = g_document;
    if (!app_navigation_start(g_window, "https://example.com/failed-tab",
            "https://example.com/failed-tab",
            PCORE_FORM_METHOD_GET, NULL, 0, NULL, APP_HISTORY_NEW, -1)) goto done;
    request = g_navigation_request;
    if (!app_tabs_select((int) (original - g_tabs))) goto done;
    app_tabs_handle_done(g_window, request, a->host.tab_id);
    if (!request->completion_pending || a->host.document != document ||
            !app_tabs_select(slot) || g_navigation_request != NULL ||
            g_document != document ||
            strcmp(g_current_url, "https://example.com/tab-b") ||
            PBrowser_HistoryCount(g_history) != 3) goto done;
    request = NULL;
    phase = 6;
    ResetEvent(g_navigation_debug_worker_gate);
    if (!app_navigation_start(g_window, "https://example.com/tab-c",
            "https://example.com/tab-c",
            PCORE_FORM_METHOD_GET, NULL, 0, NULL, APP_HISTORY_NEW, -1)) goto done;
    request = g_navigation_request;
    app_tabs_close();
    if (!a->used || !a->closing || a->host.retired_navigation != request ||
            g_tab != original || g_tab_count != 1) goto done;
    SetEvent(g_navigation_debug_worker_gate);
    app_tabs_handle_done(g_window, request, a->host.tab_id);
    request = NULL;
    if (a->used || g_tab != original || g_tab_count != 1 ||
            PBrowser_HistoryCount(g_history) != 0) goto done;
    phase = 7;
    /* Closing the last tab creates a fresh newtab/history, not app quit. */
    app_tabs_close();
    if (g_tab_count != 1 || g_tab == original ||
            strcmp(g_current_url, APP_URL_NEWTAB) ||
            PBrowser_HistoryCount(g_history) != 1 || !IsWindow(g_window)) goto done;
    phase = 8;
    if (app_tabs_debug_menu(0) != 0) goto done;
    SendMessage(g_window, WM_COMMAND, APP_CMD_ABOUT, 0);
    if (strcmp(g_current_url, "positron://about") ||
            app_tabs_debug_menu(0) != 0) goto done;
    SendMessage(g_window, WM_COMMAND, APP_CMD_BACK, 0);
    if (strcmp(g_current_url, APP_URL_NEWTAB) ||
            app_tabs_debug_menu(1) != 0) goto done;
    slot = (int) (g_tab - g_tabs);
    if (!app_tabs_new() || app_tabs_debug_menu(0) != 0 ||
            !app_tabs_select(slot) || app_tabs_debug_menu(1) != 0) goto done;
    SendMessage(g_window, WM_COMMAND, APP_CMD_FORWARD, 0);
    if (strcmp(g_current_url, "positron://about") ||
            app_tabs_debug_menu(0) != 0) goto done;
    SendMessage(g_window, WM_COMMAND, APP_CMD_BACK, 0);
    SendMessage(g_window, WM_COMMAND, APP_CMD_REFRESH, 0);
    if (strcmp(g_current_url, APP_URL_NEWTAB) ||
            PBrowser_HistoryCount(g_history) != 2 ||
            app_tabs_debug_menu(1) != 0) goto done;
    SendMessage(g_window, WM_COMMAND, APP_CMD_SETTINGS, 0);
    if (strcmp(g_current_url, "positron://settings") ||
            app_tabs_debug_menu(0) != 0) goto done;
    SendMessage(g_window, WM_COMMAND, APP_CMD_HISTORY, 0);
    if (strcmp(g_current_url, "positron://history") ||
            app_tabs_debug_menu(0) != 0) goto done;
    /* The isolated tabs have storage disabled: page actions are consumed,
     * not fragment navigations, and never add a history entry. */
    slot = PBrowser_HistoryCount(g_history);
    if (!app_load_page_from(g_window, "#app-visits-latest",
            APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT) ||
            PBrowser_HistoryCount(g_history) != slot ||
            strcmp(g_current_url, "positron://history") ||
            app_tabs_debug_menu(0) != 0) goto done;
    AppDebug_Log("positron tab-menu selftest OK\r\n");
    if (!app_navigation_start(g_window, "https://example.com/policy-disabled",
            "https://example.com/policy-disabled",
            PCORE_FORM_METHOD_GET, NULL, 0, NULL, APP_HISTORY_NEW, -1)) goto done;
    request = g_navigation_request;
    if (request->javascript_enabled) goto done;
    g_settings_values.javascript_enabled = 1;
    if (PBrowser_NavigationResourceSetData(request->resource_transaction,
            request->resource_index, disabled_response, sizeof(disabled_response) - 1) !=
            PBROWSER_OK) goto done;
    request->worker_succeeded = 1;
    app_tabs_handle_done(g_window, request, g_app.tab_id);
    request = NULL;
    if (g_navigation_request != NULL || g_script != NULL ||
            PCore_GetScriptCount(g_document) != 2 ||
            PCore_NodeTextContentById(g_document, "policy-text", policy_text,
            sizeof(policy_text), NULL) != 0 || strcmp(policy_text, "not executed")) goto done;
    AppDebug_Log("positron preferences-policy selftest OK candidate=fixed "
            "enabled=executed disabled=no_session_or_fetch\r\n");
    result = 0;
done:
    if (g_navigation_debug_worker_gate != NULL)
        SetEvent(g_navigation_debug_worker_gate);
    /* Release only these isolated test tabs; leave the real startup history
     * fresh so existing startup/navigation gates retain their contracts. */
    for (slot = 0; slot < APP_TAB_MAX; slot++) {
        if (!g_tabs[slot].used) continue;
        g_tab = &g_tabs[slot];
        app_navigation_cancel_all();
        while (g_retired_navigation != NULL) {
            request = g_retired_navigation;
            app_navigation_remove_retired(request);
            app_navigation_request_destroy(request);
        }
        app_tab_release(g_tab);
        memset(g_tab, 0, sizeof(*g_tab));
    }
    if (g_navigation_debug_worker_gate != NULL)
        CloseHandle(g_navigation_debug_worker_gate);
    g_navigation_debug_worker_gate = NULL;
    g_tab = &g_tabs[0];
    memcpy(&g_app, shell, sizeof(g_app));
    g_app.tab_id = ++g_tab_sequence;
    free(shell);
    g_app.document = NULL;
    g_app.stylesheet = NULL;
    g_app.script = NULL;
    g_app.page_window = NULL;
    g_app.history = PBrowser_HistoryCreate();
    g_tab->used = 1;
    g_tab_order[0] = 0;
    g_tab_count = 1;
    if (g_history == NULL || app_create_page_window(g_window) != 0) result = 1;
    if (g_page_window != NULL) {
        g_controls = AppControls_Create(g_page_window, g_instance, &g_app,
                app_controls_changed, app_handle_form_submit, app_handle_form_enter);
        if (g_controls == NULL) result = 1;
        else app_bind_controls(g_controls);
        app_reposition_page(g_window);
    }
    AppAddressBar_EndEdit(g_address_bar);
    app_set_address("");
    app_restore_page_status();
    if (!was_visible) ShowWindow(g_window, SW_HIDE);
    _snprintf(log, sizeof(log) - 1, "positron tabs selftest %s phase=%d\r\n",
            result == 0 ? "OK" : "FAILED", phase);
    log[sizeof(log) - 1] = '\0';
    AppDebug_Log(log);
    return result;
}
#endif

static int app_register_page_class(void)
{
    WNDCLASSW page_class;

    memset(&page_class, 0, sizeof(page_class));
    page_class.style = CS_HREDRAW | CS_VREDRAW;
    page_class.lpfnWndProc = app_page_window_proc;
    page_class.hInstance = g_instance;
    page_class.hbrBackground = (HBRUSH) GetStockObject(WHITE_BRUSH);
    page_class.lpszClassName = APP_PAGE_CLASS_NAME;
    return (RegisterClassW(&page_class) == 0) ? 1 : 0;
}

static void app_show_error(AppTextId text_id)
{
    WCHAR text[APP_WIDE_TEXT_MAX];

    if (g_headless_mode) {
        return;
    }
    if (AppI18n_LoadString(text_id, text,
            sizeof(text) / sizeof(text[0])) <= 0) {
        lstrcpyW(text, L"Positron");
    }
    MessageBoxW(NULL, text, L"Positron", MB_OK | MB_ICONERROR);
}

static void app_show_startup_usage(void)
{
    if (g_headless_mode) {
        return;
    }
    MessageBoxW(NULL,
            L"Usage: positron.exe [URL]\n"
            L"       positron.exe --url URL --click \"CSS selector\"\n"
            L"       positron.exe --app-dir \"directory\"\n"
            L"       positron.exe --install-dir \"verified directory\"\n"
            L"       positron.exe --install \"file.pxi\" [--approve-pxi]\n"
            L"       positron.exe --app application.id\n"
            L"       positron.exe --url URL --eval \"JavaScript\"\n"
            L"       positron.exe --headless [--window-size=W,H] [--screenshot=FILE] [--dump-metrics=FILE] [--timeout-ms=MS] URL",
            L"Positron", MB_OK | MB_ICONERROR);
}

/* Single-instance lock scoped to the executable directory (matching the
 * per-directory positron.db owner lease). Disabled multi-instance activates
 * the primary window and forwards --url; enabled multi-instance sets a live
 * named event so secondary launches proceed (without DB ownership). */
static int app_instance_names(WCHAR inst_name[64], WCHAR multi_name[64],
        WCHAR map_name[64])
{
    WCHAR path[512];
    WCHAR *slash;
    WCHAR *cursor;
    DWORD count;
    DWORD hash;
    DWORD second;
    unsigned int ch;

    count = GetModuleFileNameW(NULL, path, 512);
    if (count == 0 || count >= 512) return 0;
    slash = wcsrchr(path, L'\\');
    if (slash == NULL) return 0;
    slash[1] = L'\0';
    hash = 2166136261UL;
    second = 5381UL;
    for (cursor = path; *cursor != L'\0'; ++cursor) {
        ch = (unsigned int) *cursor;
        if (ch >= L'A' && ch <= L'Z') ch += (unsigned int) (L'a' - L'A');
        hash = (hash ^ (DWORD) (ch & 0xffU)) * 16777619UL;
        hash = (hash ^ (DWORD) ((ch >> 8) & 0xffU)) * 16777619UL;
        second = second * 33UL + (DWORD) ch;
    }
    wsprintfW(inst_name, L"PositronInst-%08lx-%08lx", hash, second);
    wsprintfW(multi_name, L"PositronMulti-%08lx-%08lx", hash, second);
    wsprintfW(map_name, L"PositronHwnd-%08lx-%08lx", hash, second);
    if(g_standalone_mode && g_standalone_id[0]) {
        const unsigned char *id;
        DWORD idhash;
        idhash=2166136261UL;
        for(id=(const unsigned char *)g_standalone_id;*id;++id) idhash=(idhash ^ *id)*16777619UL;
        wsprintfW(inst_name,L"PositronAppInst-%08lx-%08lx-%08lx",hash,second,idhash);
        wsprintfW(map_name,L"PositronAppHwnd-%08lx-%08lx-%08lx",hash,second,idhash);
    }
    return 1;
}

static unsigned int app_probe_read_at(void *user,unsigned int offset,void *buffer,unsigned int bytes)
{
    HANDLE file;
    DWORD got;
    file=(HANDLE)user; got=0;
    if(SetFilePointer(file,(LONG)offset,NULL,FILE_BEGIN)==INVALID_SET_FILE_POINTER ||
            !ReadFile(file,buffer,bytes,&got,NULL)) return 0;
    return (unsigned int)got;
}

/* Untrusted, read-only launch hint. Only the mutex namespace uses this;
 * Runtime still verifies the complete immutable package and approval. */
static int app_probe_startup_pxi_mode(int kind,const char *target,unsigned int *mode,char id[64])
{
    WCHAR path[1024];
    char directory[1024];
    char expected_id[64];
    char *json;
    HANDLE file;
    PArchiveReader reader;
    PArchiveSource source;
    PArchiveEntry entry;
    PRuntimeManifestHandle manifest;
    PRuntimeManifestInfo info;
    DWORD length,high,got;
    unsigned int count,index,bytes,n;
    int rc,result;
    *mode=PRUNTIME_LAUNCH_BROWSER; id[0]=0;
    expected_id[0]=0;
    if(!target || !target[0]) return 1;
    if(kind==APP_RUNTIME_INSTALLED) {
        if(PRuntime_NormalizeId(target,(unsigned int)strlen(target),expected_id,sizeof(expected_id))!=PRUNTIME_OK ||
                AppSettingsStore_ProbeInstalledDirectory(expected_id,directory,sizeof(directory))) return 1;
        target=directory;
    }
    if(!MultiByteToWideChar(CP_UTF8,0,target,-1,path,1008)) return 1;
    if(kind!=APP_RUNTIME_INSTALL_PXI) wcscat(path,L"\\manifest.json");
    file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(file==INVALID_HANDLE_VALUE) return 1;
    reader=NULL; manifest=NULL; bytes=0; result=1; json=(char *)malloc(8192);
    if(!json) { CloseHandle(file); return 1; }
    high=0; length=GetFileSize(file,&high);
    if(high || length==INVALID_FILE_SIZE) goto done;
    if(kind==APP_RUNTIME_INSTALL_PXI) {
        memset(&source,0,sizeof(source)); source.size=sizeof(source); source.version=PARCHIVE_VERSION;
        source.archive_bytes=length; source.read_at=app_probe_read_at; source.user_data=file;
        if(PArchive_Open(&source,NULL,&reader)!=PARCHIVE_OK || PArchive_Count(reader,&count)!=PARCHIVE_OK) goto done;
        for(index=0;index<count;++index) {
            entry.size=sizeof(entry); entry.version=PARCHIVE_VERSION;
            if(PArchive_Entry(reader,index,&entry)!=PARCHIVE_OK) goto done;
            if(!strcmp(entry.path,"manifest.json")) break;
        }
        if(index==count || entry.is_directory || !entry.uncompressed_bytes || entry.uncompressed_bytes>8192 ||
                PArchive_Begin(reader,index)!=PARCHIVE_OK) goto done;
        do {
            n=0;
            if(bytes>=8192) goto done;
            rc=PArchive_Read(reader,json+bytes,8192-bytes,&n); bytes+=n;
        } while(rc==PARCHIVE_OK);
        if(rc!=PARCHIVE_DONE || bytes!=entry.uncompressed_bytes) goto done;
    } else {
        if(!length || length>8192) goto done;
        got=0;
        if(!ReadFile(file,json,length,&got,NULL) || got!=length) goto done;
        bytes=(unsigned int)got;
    }
    if(PRuntime_ManifestCreate(json,bytes,&manifest)!=PRUNTIME_OK) goto done;
    info.size=sizeof(info); info.version=PRUNTIME_VERSION;
    if(PRuntime_ManifestGetInfo(manifest,&info)!=PRUNTIME_OK) goto done;
    /* An installed lookup must agree with the requested canonical identity. */
    if(kind==APP_RUNTIME_INSTALLED && strcmp(expected_id,info.id)) goto done;
    *mode=PRuntime_ManifestGetLaunchMode(manifest); strcpy(id,info.id); result=0;
done:
    (void)PRuntime_ManifestClose(&manifest); PArchive_Close(reader);
    free(json); CloseHandle(file); return result;
}

static int app_spawn_installed_app(const char *id)
{
    WCHAR exe[MAX_PATH],wide_id[64],command[640];
    char canonical[64];
    PROCESS_INFORMATION process;
    DWORD count;
    int ok;
#ifndef _WIN32_WCE
    STARTUPINFOW startup;
#endif
    if(!id || PRuntime_NormalizeId(id,(unsigned int)strlen(id),canonical,sizeof(canonical))!=PRUNTIME_OK ||
            !MultiByteToWideChar(CP_UTF8,0,canonical,-1,wide_id,64)) return 0;
    count=GetModuleFileNameW(NULL,exe,MAX_PATH);
    if(!count || count>=MAX_PATH) return 0;
    /* CE passes lpCommandLine verbatim to WinMain; desktop includes argv[0]. */
#ifdef _WIN32_WCE
    _snwprintf(command,639,L"--app %s",wide_id);
#else
    _snwprintf(command,639,L"\"%s\" --app %s",exe,wide_id);
#endif
    command[639]=0;
    memset(&process,0,sizeof(process));
#ifdef _WIN32_WCE
    ok=CreateProcessW(exe,command,NULL,NULL,FALSE,0,NULL,NULL,NULL,&process);
#else
    memset(&startup,0,sizeof(startup)); startup.cb=sizeof(startup);
    ok=CreateProcessW(exe,command,NULL,NULL,FALSE,0,NULL,NULL,&startup,&process);
#endif
    if(ok) { CloseHandle(process.hThread); CloseHandle(process.hProcess); }
    else app_set_status(APP_TEXT_INSTALL_FAILED);
    return ok!=0;
}

static void app_instance_activate_window(HWND target, const char *startup_url)
{
    if (target == NULL || !IsWindow(target)) return;
#ifdef _WIN32_WCE
    /* On WinCE/WM, bitwise OR 0x01 restores the window and activates its
     * active owned popup if one is open. */
    (void) SetForegroundWindow((HWND) (((ULONG_PTR) target) | (ULONG_PTR) 1));
#else
    if (IsIconic(target)) ShowWindow(target, SW_RESTORE);
    (void) SetForegroundWindow(target);
#endif
    if (startup_url != NULL && startup_url[0] != '\0') {
        COPYDATASTRUCT cds;
        DWORD_PTR copy_result;
        size_t len;

        len = strlen(startup_url);
        if (len > 0 && len < APP_URL_MAX) {
            cds.dwData = APP_INSTANCE_COPYDATA_URL;
            cds.cbData = (DWORD) len;
            cds.lpData = (PVOID) startup_url;
            copy_result = 0;
            (void) SendMessageTimeout(target, WM_COPYDATA, (WPARAM) NULL,
                    (LPARAM) &cds,
#ifdef SMTO_ABORTIFHUNG
                    SMTO_ABORTIFHUNG | SMTO_NORMAL,
#else
                    SMTO_NORMAL,
#endif
                    2000, &copy_result);
        }
    }
}

static void app_instance_release(AppInstanceGuard *guard)
{
    if (guard == NULL) return;
    if (guard->shared != NULL) {
        if (guard->owns_mutex) {
            guard->shared->magic = 0;
            guard->shared->pid = 0;
            guard->shared->hwnd_low = 0;
            guard->shared->settings_ready = 0;
        }
        UnmapViewOfFile(guard->shared);
        guard->shared = NULL;
    }
    if (guard->hwnd_map != NULL) {
        CloseHandle(guard->hwnd_map);
        guard->hwnd_map = NULL;
    }
    if (guard->multi_event != NULL) {
        CloseHandle(guard->multi_event);
        guard->multi_event = NULL;
    }
    if (guard->mutex != NULL) {
        if (guard->owns_mutex) ReleaseMutex(guard->mutex);
        CloseHandle(guard->mutex);
        guard->mutex = NULL;
    }
    guard->owns_mutex = 0;
}

static void app_instance_publish_window(AppInstanceGuard *guard, HWND hwnd)
{
    if (guard == NULL || !guard->owns_mutex || guard->shared == NULL ||
            hwnd == NULL)
        return;
    guard->shared->pid = GetCurrentProcessId();
    guard->shared->hwnd_low = (DWORD) (ULONG_PTR) hwnd;
    guard->shared->magic = APP_INSTANCE_SHARED_MAGIC;
}

static void app_instance_apply_policy(AppInstanceGuard *guard,
        int allow_multi, int settings_ready)
{
    if (guard == NULL || !guard->owns_mutex) return;
    if(g_standalone_mode) allow_multi=0;
    if (guard->multi_event != NULL) {
        if (allow_multi) (void) SetEvent(guard->multi_event);
        else (void) ResetEvent(guard->multi_event);
    }
    if (guard->shared != NULL && settings_ready) {
        guard->shared->settings_ready = 1;
    }
}

/* Returns 0 to continue startup, 1 to exit because an existing primary
 * instance is active and multi-instance is disabled. */
static int app_instance_try_acquire(AppInstanceGuard *guard,
        const char *startup_url)
{
    WCHAR inst_name[64];
    WCHAR multi_name[64];
    WCHAR map_name[64];
    HANDLE mutex;
    HANDLE multi_event;
    HANDLE map;
    AppInstanceSharedState *shared;
    DWORD wait;
    int attempt;

    memset(guard, 0, sizeof(*guard));
    if (!app_instance_names(inst_name, multi_name, map_name)) return 0;
    mutex = CreateMutexW(NULL, FALSE, inst_name);
    if (mutex == NULL) return 0;
    wait = WaitForSingleObject(mutex, 0);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
        guard->mutex = mutex;
        guard->owns_mutex = 1;
        guard->multi_event = g_standalone_mode ? NULL : CreateEventW(NULL, TRUE, FALSE, multi_name);
        if (guard->multi_event != NULL) (void) ResetEvent(guard->multi_event);
        guard->hwnd_map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL,
                PAGE_READWRITE, 0, sizeof(AppInstanceSharedState), map_name);
        if (guard->hwnd_map != NULL) {
            guard->shared = (AppInstanceSharedState *) MapViewOfFile(
                    guard->hwnd_map, FILE_MAP_WRITE, 0, 0,
                    sizeof(AppInstanceSharedState));
            if (guard->shared != NULL) {
                memset(guard->shared, 0, sizeof(*guard->shared));
            }
        }
        return 0;
    }
    /* Another primary instance holds the mutex. Check live multi-instance
     * policy event (and wait briefly if the primary is still bootstrapping
     * positron.db so a saved allow_multi_instance=1 is respected). */
    multi_event = g_standalone_mode ? NULL : CreateEventW(NULL, TRUE, FALSE, multi_name);
    if (multi_event != NULL && WaitForSingleObject(multi_event, 0) == WAIT_OBJECT_0) {
        CloseHandle(multi_event);
        CloseHandle(mutex);
        return 0;
    }
    map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
            sizeof(AppInstanceSharedState), map_name);
    shared = (map != NULL) ? (AppInstanceSharedState *) MapViewOfFile(map,
            FILE_MAP_READ, 0, 0, sizeof(AppInstanceSharedState)) : NULL;
    for (attempt = 0; attempt < 88; ++attempt) {
        if (multi_event != NULL &&
                WaitForSingleObject(multi_event, 0) == WAIT_OBJECT_0) {
            if (shared != NULL) UnmapViewOfFile(shared);
            if (map != NULL) CloseHandle(map);
            CloseHandle(multi_event);
            CloseHandle(mutex);
            return 0;
        }
        if (shared != NULL && shared->magic == APP_INSTANCE_SHARED_MAGIC &&
                shared->settings_ready != 0 && shared->hwnd_low != 0) {
            break;
        }
        wait = WaitForSingleObject(mutex, 25);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
            /* Previous primary exited during bootstrap; take ownership. */
            if (shared != NULL) UnmapViewOfFile(shared);
            if (map != NULL) CloseHandle(map);
            guard->mutex = mutex;
            guard->owns_mutex = 1;
            guard->multi_event = multi_event;
            if (guard->multi_event != NULL) (void) ResetEvent(guard->multi_event);
            guard->hwnd_map = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL,
                    PAGE_READWRITE, 0, sizeof(AppInstanceSharedState), map_name);
            if (guard->hwnd_map != NULL) {
                guard->shared = (AppInstanceSharedState *) MapViewOfFile(
                        guard->hwnd_map, FILE_MAP_WRITE, 0, 0,
                        sizeof(AppInstanceSharedState));
                if (guard->shared != NULL) {
                    memset(guard->shared, 0, sizeof(*guard->shared));
                }
            }
            return 0;
        }
    }
    if (multi_event != NULL &&
            WaitForSingleObject(multi_event, 0) == WAIT_OBJECT_0) {
        if (shared != NULL) UnmapViewOfFile(shared);
        if (map != NULL) CloseHandle(map);
        CloseHandle(multi_event);
        CloseHandle(mutex);
        return 0;
    }
    {
        HWND target;
        DWORD win_pid;

        target = NULL;
        if (shared != NULL && shared->magic == APP_INSTANCE_SHARED_MAGIC &&
                shared->hwnd_low != 0) {
            HWND candidate;

            candidate = (HWND) (ULONG_PTR) shared->hwnd_low;
            win_pid = 0;
            if (IsWindow(candidate) &&
                    GetWindowThreadProcessId(candidate, &win_pid) != 0 &&
                    win_pid == shared->pid) {
                target = candidate;
            }
        }
        if (target == NULL && !g_standalone_mode) {
            target = FindWindowW(L"PositronBrowserWindow", NULL);
        }
        app_instance_activate_window(target, startup_url);
        if(!g_standalone_mode && g_startup_runtime_kind==APP_RUNTIME_INSTALLED &&
                g_startup_app_directory[0] && target) {
            COPYDATASTRUCT cds;
            char id[64];
            DWORD_PTR sent;
            if(PRuntime_NormalizeId(g_startup_app_directory,(unsigned int)strlen(g_startup_app_directory),
                    id,sizeof(id))==PRUNTIME_OK) {
                cds.dwData=APP_INSTANCE_COPYDATA_APP; cds.cbData=(DWORD)strlen(id); cds.lpData=id; sent=0;
                (void)SendMessageTimeout(target,WM_COPYDATA,0,(LPARAM)&cds,SMTO_NORMAL,2000,&sent);
            }
        }
    }
    if (shared != NULL) UnmapViewOfFile(shared);
    if (map != NULL) CloseHandle(map);
    if (multi_event != NULL) CloseHandle(multi_event);
    CloseHandle(mutex);
    return 1;
}

static int app_handle_instance_app(HWND hwnd,const COPYDATASTRUCT *cds)
{
    char raw[64],id[64];
    if(!cds || cds->dwData!=APP_INSTANCE_COPYDATA_APP || !cds->lpData || !cds->cbData ||
            cds->cbData>=sizeof(raw) || memchr(cds->lpData,0,cds->cbData) || g_standalone_mode ||
            g_tabs_closing || g_settings_bootstrapping || !g_settings_store) return 0;
    memcpy(raw,cds->lpData,cds->cbData); raw[cds->cbData]=0;
    if(PRuntime_NormalizeId(raw,cds->cbData,id,sizeof(id))!=PRUNTIME_OK) return 0;
    if(g_runtime_app) { app_set_status(APP_TEXT_STATUS_APP_BUSY); return 1; }
    if(strcmp(g_current_url,APP_URL_NEWTAB)) {
        if(g_tab_count>=APP_TAB_MAX) { app_set_status(APP_TEXT_STATUS_TAB_LIMIT); return 1; }
        if(!app_tabs_new()) return 0;
    }
    if(!SetTimer(hwnd,APP_RUNTIME_TIMER_ID,100,NULL)) return 0;
    g_runtime_app=AppRuntimeApp_StartKind(APP_RUNTIME_INSTALLED,id,g_settings_store);
    if(!g_runtime_app) { KillTimer(hwnd,APP_RUNTIME_TIMER_ID); return 0; }
    AppRuntimeApp_SetNotify(g_runtime_app, hwnd, APP_WM_RUNTIME_WAKE);
    g_apps_open_tab=g_app.tab_id; g_apps_open_document=g_document;
    return 1;
}

static int app_handle_instance_url(HWND hwnd, const COPYDATASTRUCT *cds)
{
    char raw_url[APP_URL_MAX];
    char target_url[APP_URL_MAX];

    if (cds == NULL || cds->dwData != APP_INSTANCE_COPYDATA_URL ||
            cds->lpData == NULL || cds->cbData == 0 ||
            cds->cbData >= sizeof(raw_url)) {
        return 0;
    }
    if (memchr(cds->lpData, '\0', (size_t) cds->cbData) != NULL) {
        return 0;
    }
    if (g_standalone_mode || g_tabs_closing || g_settings_bootstrapping || g_page_window == NULL) {
        return 0;
    }
    memcpy(raw_url, cds->lpData, (size_t) cds->cbData);
    raw_url[cds->cbData] = '\0';
    if (app_normalize_address(raw_url, target_url, sizeof(target_url), 0) != 0) {
        return 0;
    }
    if (AppUrlRouter_ClassifyScheme(target_url) == APP_URL_SCHEME_POSITRON) {
        AppInternalRoute route;

        if (AppInternalPages_Resolve(target_url, APP_NAV_SOURCE_STARTUP,
                &route) != 0) {
            return 0;
        }
    }
    if (g_tab_count < APP_TAB_MAX && strcmp(g_current_url, APP_URL_NEWTAB) != 0) {
        (void) app_tabs_new();
    }
    (void) app_load_page_from(hwnd, target_url, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_STARTUP);
    return 1;
}

static void app_bootstrap_cache_init_path(void)
{
    WCHAR exe[MAX_PATH];
    WCHAR *slash;
    DWORD count;
    size_t dir_len;

    if (g_bootstrap_cache_path[0] != '\0') return;
    count = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (!count || count >= MAX_PATH) return;
    slash = wcsrchr(exe, L'\\');
    if (slash == NULL) return;
    dir_len = (size_t) (slash - exe) + 1U;
    if (dir_len + 24U >= MAX_PATH) return;
    wcscpy(exe + dir_len, L"positron_bootstrap.pbc");
    if (!WideCharToMultiByte(CP_UTF8, 0, exe, -1, g_bootstrap_cache_path,
            sizeof(g_bootstrap_cache_path), NULL, NULL)) {
        g_bootstrap_cache_path[0] = '\0';
    }
}

static void app_bootstrap_cache_try_load(void)
{
    app_bootstrap_cache_init_path();
    if (g_bootstrap_cache_path[0] == '\0') return;
    if (PBrowser_LoadBootstrapCache(g_bootstrap_cache_path) == PBROWSER_OK) {
        InterlockedExchange(&g_bootstrap_cache_loaded, 1);
    }
}

static void app_bootstrap_cache_try_save(void)
{
    if (InterlockedCompareExchange(&g_bootstrap_cache_loaded, 0, 0) != 0) return;
    if (InterlockedCompareExchange(&g_bootstrap_cache_saved, 1, 0) != 0) return;
    app_bootstrap_cache_init_path();
    if (g_bootstrap_cache_path[0] == '\0') {
        InterlockedExchange(&g_bootstrap_cache_saved, 0);
        return;
    }
    if (PBrowser_SaveBootstrapCache(g_bootstrap_cache_path) == PBROWSER_OK) {
        InterlockedExchange(&g_bootstrap_cache_loaded, 1);
    } else {
        InterlockedExchange(&g_bootstrap_cache_saved, 0);
    }
}

static int app_script_warmup_should_cancel(void *pw)
{
    (void) pw;
    return InterlockedCompareExchange(&g_script_warmup_cancel, 0, 0) != 0;
}

static DWORD WINAPI app_script_warmup_proc(LPVOID parameter)
{
    (void) parameter;
    app_worker_probe_stack_step(12);
    if (PBrowser_WarmupScriptBootstrap(app_script_warmup_should_cancel,
            NULL) == PBROWSER_OK) {
        app_bootstrap_cache_try_save();
    }
    return 0;
}

static void app_script_warmup_start(void)
{
    HANDLE thread;

    if (g_script_warmup_thread != NULL) return;
#ifdef _DEBUG
    if (g_settings_live_mode || g_downloads_ui_mode || g_ui_selftest_active) {
        return;
    }
#endif
    InterlockedExchange(&g_script_warmup_cancel, 0);
    thread = CreateThread(NULL, 0, app_script_warmup_proc, NULL, 0, NULL);
    if (thread != NULL) {
        (void) SetThreadPriority(thread, THREAD_PRIORITY_IDLE);
        g_script_warmup_thread = thread;
    }
}

static void app_script_warmup_stop(void)
{
    if (g_script_warmup_thread == NULL) return;
    InterlockedExchange(&g_script_warmup_cancel, 1);
    (void) WaitForSingleObject(g_script_warmup_thread, 8000);
    CloseHandle(g_script_warmup_thread);
    g_script_warmup_thread = NULL;
}

/* Even partial startup owns a DB worker now. Use ordinary close/drain, not
 * direct DestroyWindow or process return while it still owns the database. */
static void app_abort_startup(HWND hwnd)
{
    MSG message;

    app_script_warmup_stop();
    SendMessage(hwnd, WM_CLOSE, 0, 0);
    while (GetMessage(&message, NULL, 0, 0) > 0)
        app_dispatch_ui_message(&message);
    app_instance_release(&g_instance_guard);
}

#ifdef _DEBUG
static int app_runtime_debug_arguments(void)
{
    static const WCHAR *invalid[] = {
        L"--app-dir", L"--app-dir \"\"", L"--app-dir a --app-dir b",
        L"--app-dir a --url https://example.com/",
        L"--url https://example.com/ --app-dir a",
        L"--app-dir a --eval \"1+1\"", L"--app-dir \"unterminated"
    };
    struct Probe { char url[1024]; char script[8193]; char selector[513]; } *probe;
    char saved[1024];
    char expected[1024];
    int a;
    int b;
    int c;
    unsigned int i;
    int result;

    strcpy(saved, g_startup_app_directory);
    probe = (struct Probe *) malloc(sizeof(*probe));
    if (probe == NULL) return 1;
    result = 1;
    for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        if (!app_parse_startup_arguments((LPWSTR) invalid[i], probe->url,
                sizeof(probe->url), &a, probe->script, sizeof(probe->script), &b,
                probe->selector, sizeof(probe->selector), &c)) goto done;
    }
    if (app_parse_startup_arguments(L"--app-dir \"\\Storage Card\\\x76ee\x5f55 test\"",
            probe->url, sizeof(probe->url), &a, probe->script, sizeof(probe->script), &b,
            probe->selector, sizeof(probe->selector), &c) || a || b || c ||
            !WideCharToMultiByte(CP_UTF8, 0, L"\\Storage Card\\\x76ee\x5f55 test", -1,
            expected, sizeof(expected), NULL, NULL) || strcmp(expected, g_startup_app_directory))
        goto done;
    result = 0;
done:
    strcpy(g_startup_app_directory, saved);
    free(probe);
    AppDebug_Log(result ? "runtime-arguments FAIL\r\n" : "runtime-arguments PASS checks=8\r\n");
    return result;
}

static int app_pxi_debug_arguments(void)
{
    static const WCHAR *invalid[] = {
        L"--install", L"--install=", L"--install \"\"",
        L"--install a --install b", L"--install a --app-dir b",
        L"--app-dir b --install a", L"--install a --app org.example.app",
        L"--app org.example.app --install a", L"--install a --url https://example.com/",
        L"--url https://example.com/ --install a", L"--install a --eval 1",
        L"--install a --click button", L"--install \"unterminated",
        L"--approve-pxi", L"--app org.example.app --approve-pxi",
        L"--install-dir a --approve-pxi", L"--app-dir a --approve-pxi",
        L"--install a --approve-pxi=1", L"--install a --approve-pxi --approve-pxi"
    };
    struct Probe { char url[1024],script[8193],selector[513]; } *probe;
    char saved[1024],expected[1024];
    int kind,approval,a,b,c,rc;
    unsigned int n;
    strcpy(saved,g_startup_app_directory); kind=g_startup_runtime_kind;
    approval=g_startup_approve_pxi;
    probe=(struct Probe *)malloc(sizeof(*probe)); if(!probe) return 1;
    rc=1;
    for(n=0;n<sizeof(invalid)/sizeof(invalid[0]);++n)
        if(!app_parse_startup_arguments((LPWSTR)invalid[n],probe->url,sizeof(probe->url),&a,
            probe->script,sizeof(probe->script),&b,probe->selector,sizeof(probe->selector),&c)) goto done;
    if(app_parse_startup_arguments(L"--install \"\\Storage Card\\\x5305 test.pxi\"",probe->url,sizeof(probe->url),&a,
        probe->script,sizeof(probe->script),&b,probe->selector,sizeof(probe->selector),&c) || a || b || c ||
        g_startup_runtime_kind!=APP_RUNTIME_INSTALL_PXI || g_startup_approve_pxi ||
        !WideCharToMultiByte(CP_UTF8,0,L"\\Storage Card\\\x5305 test.pxi",-1,expected,sizeof(expected),NULL,NULL) ||
        strcmp(expected,g_startup_app_directory)) goto done;
    if(app_parse_startup_arguments(L"--approve-pxi --install \"a b.pxi\"",probe->url,sizeof(probe->url),&a,
        probe->script,sizeof(probe->script),&b,probe->selector,sizeof(probe->selector),&c) || a || b || c ||
        g_startup_runtime_kind!=APP_RUNTIME_INSTALL_PXI || !g_startup_approve_pxi ||
        strcmp(g_startup_app_directory,"a b.pxi")) goto done;
    rc=0;
done:
    strcpy(g_startup_app_directory,saved); g_startup_runtime_kind=kind; free(probe);
    g_startup_approve_pxi=approval;
    AppDebug_Log(rc ? "pxi-arguments FAIL\r\n" : "pxi-arguments PASS checks=21\r\n");
    return rc;
}
#endif

/* Ordinary UI pump while a dedicated owner opens the retained directory.
 * This is outside all DLL/callback stacks, like settings bootstrap above. */
static int app_runtime_append_capability(WCHAR *message, unsigned int capacity,
        AppTextId text_id)
{
    WCHAR capability[256];
    unsigned int bytes;
    unsigned int used;
    if (!AppI18n_LoadString(text_id,capability,256)) return 1;
    bytes=(unsigned int)wcslen(capability); used=(unsigned int)wcslen(message);
    if (used>=capacity || bytes>=capacity-used) return 1;
    memcpy(message+used,capability,(bytes+1)*sizeof(WCHAR));
    return 0;
}

typedef struct {
    const WCHAR *title;
    const WCHAR *message;
    int is_zh;
} AppConfirmDlgParams;

typedef struct {
    DLGTEMPLATE header;
    WORD menu;
    WORD wnd_class;
    WORD title;
} AppConfirmDlgTemplate;

#define APP_CONFIRM_EDIT_ID 1001

static void app_confirm_dialog_layout(HWND hdlg)
{
    RECT client;
    HWND edit;
    HWND yes_btn;
    HWND no_btn;
    int cw;
    int ch;
    int pad;
    int btn_h;
    int btn_w;
    int btn_gap;
    int edit_h;
    int btn_y;
    int btn_x;

    if (hdlg == NULL || !GetClientRect(hdlg, &client)) {
        return;
    }
    cw = client.right - client.left;
    ch = client.bottom - client.top;
    if (cw <= 0 || ch <= 0) {
        return;
    }
    pad = app_scale_dpi(6);
    if (ch < app_scale_dpi(140)) {
        pad = app_scale_dpi(4);
    }
    if (pad < 3) {
        pad = 3;
    }
    btn_h = app_scale_dpi(26);
    if (btn_h > ch / 4) {
        btn_h = ch / 4;
    }
    if (btn_h < 20) {
        btn_h = 20;
    }
    btn_gap = pad * 2;
    btn_w = app_scale_dpi(78);
    if (btn_w * 2 + btn_gap + pad * 2 > cw) {
        btn_w = (cw - btn_gap - pad * 2) / 2;
    }
    if (btn_w < 44) {
        btn_w = 44;
    }
    edit_h = ch - pad * 3 - btn_h;
    if (edit_h < 24) {
        edit_h = 24;
    }
    btn_y = pad * 2 + edit_h;
    btn_x = (cw - (btn_w * 2 + btn_gap)) / 2;
    if (btn_x < pad) {
        btn_x = pad;
    }
    edit = GetDlgItem(hdlg, APP_CONFIRM_EDIT_ID);
    yes_btn = GetDlgItem(hdlg, IDYES);
    no_btn = GetDlgItem(hdlg, IDNO);
    if (edit != NULL) {
        MoveWindow(edit, pad, pad, cw - pad * 2, edit_h, TRUE);
    }
    if (yes_btn != NULL) {
        MoveWindow(yes_btn, btn_x, btn_y, btn_w, btn_h, TRUE);
    }
    if (no_btn != NULL) {
        MoveWindow(no_btn, btn_x + btn_w + btn_gap, btn_y, btn_w, btn_h, TRUE);
    }
}

static WCHAR *app_confirm_to_crlf(const WCHAR *source)
{
    size_t len;
    size_t cap;
    size_t i;
    size_t out;
    WCHAR *buf;

    if (source == NULL) {
        return NULL;
    }
    len = wcslen(source);
    cap = len * 2U + 1U;
    if (cap > 4096U) {
        cap = 4096U;
    }
    buf = (WCHAR *) malloc(cap * sizeof(WCHAR));
    if (buf == NULL) {
        return NULL;
    }
    out = 0;
    for (i = 0; i < len && out + 2U < cap; ++i) {
        if (source[i] == L'\n' && (i == 0 || source[i - 1] != L'\r')) {
            buf[out++] = L'\r';
            buf[out++] = L'\n';
        } else {
            buf[out++] = source[i];
        }
    }
    buf[out] = L'\0';
    return buf;
}

#ifdef _WIN32_WCE
static BOOL CALLBACK app_confirm_dialog_proc(HWND hdlg, UINT message,
        WPARAM wparam, LPARAM lparam)
#else
static INT_PTR CALLBACK app_confirm_dialog_proc(HWND hdlg, UINT message,
        WPARAM wparam, LPARAM lparam)
#endif
{
    switch (message) {
    case WM_INITDIALOG:
        {
            const AppConfirmDlgParams *params;
            RECT work;
            int work_w;
            int work_h;
            int margin;
            int max_w;
            int max_h;
            int pref_w;
            int pref_h;
            int dlg_w;
            int dlg_h;
            int x;
            int y;
            WCHAR *crlf;
            const WCHAR *body;
            HWND edit;
            HWND yes_btn;
            HWND no_btn;
            HFONT font;

            params = (const AppConfirmDlgParams *) lparam;
            if (params != NULL && params->title != NULL &&
                    params->title[0] != L'\0') {
                SetWindowTextW(hdlg, params->title);
            } else {
                SetWindowTextW(hdlg, L"Positron");
            }
            if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
                work.left = 0;
                work.top = 0;
                work.right = GetSystemMetrics(SM_CXSCREEN);
                work.bottom = GetSystemMetrics(SM_CYSCREEN);
            }
            work_w = work.right - work.left;
            work_h = work.bottom - work.top;
            if (work_w < 160) work_w = 320;
            if (work_h < 120) work_h = 240;
            margin = (work_w < app_scale_dpi(260) ||
                    work_h < app_scale_dpi(220)) ?
                    app_scale_dpi(3) : app_scale_dpi(6);
            max_w = work_w - margin * 2;
            max_h = work_h - margin * 2;
            pref_w = app_scale_dpi(340);
            pref_h = app_scale_dpi(236);
            dlg_w = max_w < pref_w ? max_w : pref_w;
            dlg_h = max_h < pref_h ? max_h : pref_h;
            if (dlg_w < 160) dlg_w = work_w;
            if (dlg_h < 120) dlg_h = work_h;
            x = work.left + (work_w - dlg_w) / 2;
            y = work.top + (work_h - dlg_h) / 2;
            SetWindowPos(hdlg, NULL, x, y, dlg_w, dlg_h,
                    SWP_NOZORDER | SWP_NOACTIVATE);

            crlf = app_confirm_to_crlf(params != NULL ? params->message : L"");
            body = crlf != NULL ? crlf :
                    (params != NULL && params->message != NULL ?
                    params->message : L"");
            edit = CreateWindowExW(0, L"EDIT", body,
                    WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL |
                    WS_TABSTOP | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL |
                    ES_READONLY,
                    0, 0, 100, 60, hdlg, (HMENU) (INT_PTR) APP_CONFIRM_EDIT_ID,
                    g_instance, NULL);
            if (crlf != NULL) {
                free(crlf);
            }
            yes_btn = CreateWindowExW(0, L"BUTTON",
                    (params != NULL && params->is_zh) ? L"\x662f(&Y)" : L"&Yes",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                    0, 0, 60, 24, hdlg, (HMENU) (INT_PTR) IDYES,
                    g_instance, NULL);
            no_btn = CreateWindowExW(0, L"BUTTON",
                    (params != NULL && params->is_zh) ? L"\x5426(&N)" : L"&No",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                    0, 0, 60, 24, hdlg, (HMENU) (INT_PTR) IDNO,
                    g_instance, NULL);
#ifdef _WIN32_WCE
            font = (HFONT) GetStockObject(SYSTEM_FONT);
#else
            font = (HFONT) GetStockObject(DEFAULT_GUI_FONT);
            if (font == NULL) font = (HFONT) GetStockObject(SYSTEM_FONT);
#endif
            if (font != NULL) {
                if (edit != NULL) SendMessageW(edit, WM_SETFONT, (WPARAM) font, FALSE);
                if (yes_btn != NULL) SendMessageW(yes_btn, WM_SETFONT, (WPARAM) font, FALSE);
                if (no_btn != NULL) SendMessageW(no_btn, WM_SETFONT, (WPARAM) font, FALSE);
            }
            app_confirm_dialog_layout(hdlg);
            if (no_btn != NULL) {
                SetFocus(no_btn);
                return FALSE;
            }
            return TRUE;
        }
    case WM_SIZE:
        app_confirm_dialog_layout(hdlg);
        return TRUE;
    case WM_CTLCOLORSTATIC:
        if ((HWND) lparam == GetDlgItem(hdlg, APP_CONFIRM_EDIT_ID)) {
            HDC hdc = (HDC) wparam;
            SetBkColor(hdc, GetSysColor(COLOR_WINDOW));
            SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
#ifdef _WIN32_WCE
            return (BOOL) GetSysColorBrush(COLOR_WINDOW);
#else
            return (INT_PTR) GetSysColorBrush(COLOR_WINDOW);
#endif
        }
        return FALSE;
    case WM_COMMAND:
        if (LOWORD(wparam) == IDYES) {
            EndDialog(hdlg, IDYES);
            return TRUE;
        }
        if (LOWORD(wparam) == IDNO || LOWORD(wparam) == IDCANCEL) {
            EndDialog(hdlg, IDNO);
            return TRUE;
        }
        break;
    case WM_CLOSE:
        EndDialog(hdlg, IDNO);
        return TRUE;
    default:
        break;
    }
    return FALSE;
}

static int app_show_scrollable_confirm_dialog(HWND owner, const WCHAR *title,
        const WCHAR *message)
{
    AppConfirmDlgTemplate tmpl;
    AppConfirmDlgParams params;
    INT_PTR result;

    if (AppShell_IsSmartphone()) {
        return MessageBoxW(owner, message,
                title != NULL ? title : L"Positron",
                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
    }
    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.header.style = DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION |
            WS_SYSMENU;
    tmpl.header.dwExtendedStyle = 0;
    tmpl.header.cdit = 0;
    tmpl.header.x = 0;
    tmpl.header.y = 0;
    tmpl.header.cx = 160;
    tmpl.header.cy = 100;
    params.title = title;
    params.message = message;
    params.is_zh = AppI18n_CurrentLanguage() == APP_LANGUAGE_ZH_CN ? 1 : 0;
    result = DialogBoxIndirectParamW(g_instance, &tmpl.header, owner,
            app_confirm_dialog_proc, (LPARAM) &params);
    if (result == -1) {
        return MessageBoxW(owner, message,
                title != NULL ? title : L"Positron",
                MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
    }
    return (result == IDYES) ? IDYES : IDNO;
}

static int app_start_runtime(HWND hwnd, char *url, int capacity)
{
    PRuntimeManifestInfo info;
    WCHAR name[128];
    WCHAR id[64];
    WCHAR format[512];
    WCHAR message[1024];
    MSG event;
    int rc;
    int decision;
    int action;
    AppTextId confirmation;
    unsigned long tab_id;

    tab_id = g_app.tab_id;
    if (!SetTimer(hwnd, APP_RUNTIME_TIMER_ID, 100, NULL)) return 0;
    g_runtime_app = AppRuntimeApp_StartKind(g_startup_runtime_kind,g_startup_app_directory,g_settings_store);
    AppRuntimeApp_SetNotify(g_runtime_app, hwnd, APP_WM_RUNTIME_WAKE);
    app_set_status(APP_TEXT_STATUS_LOADING);
    while (AppRuntimeApp_State(g_runtime_app) == APP_RUNTIME_OPENING) {
        rc = GetMessage(&event, NULL, 0, 0);
        if (rc <= 0) return -1;
        app_dispatch_ui_message(&event);
    }
    if (g_tabs_closing) {
        while (GetMessage(&event, NULL, 0, 0) > 0) app_dispatch_ui_message(&event);
        return -1;
    }
    /* Opening a menu/URL during startup must not be overwritten later. */
    if (g_app.tab_id != tab_id || g_document != NULL || g_navigation_request != NULL) {
        AppRuntimeApp_RequestClose(g_runtime_app);
        return 2;
    }
    rc = AppRuntimeApp_Accept(g_runtime_app, &info, url, (unsigned int) capacity);
    if (rc != PRUNTIME_OK) {
        app_show_error(g_startup_runtime_kind!=APP_RUNTIME_DEVELOPMENT ? APP_TEXT_INSTALL_FAILED :
                (AppRuntimeApp_Result(g_runtime_app) == PRUNTIME_DENIED ?
                APP_TEXT_RUNTIME_SQL_UNAVAILABLE : APP_TEXT_RUNTIME_FAILED));
        AppRuntimeApp_RequestClose(g_runtime_app);
        return 0;
    }
    action=AppRuntimeApp_InstallationAction(g_runtime_app);
    confirmation=info.requested_permissions ? APP_TEXT_RUNTIME_SQL_CONFIRM : APP_TEXT_RUNTIME_CONFIRM;
    if(g_startup_runtime_kind!=APP_RUNTIME_DEVELOPMENT) {
        if(action==APP_RUNTIME_UPDATE_CONFIRM) confirmation=info.requested_permissions ? APP_TEXT_UPDATE_SQL_CONFIRM : APP_TEXT_UPDATE_CONFIRM;
        else if(action==APP_RUNTIME_RESTORE_CONFIRM) confirmation=APP_TEXT_RESTORE_CONFIRM;
        else if(action==PRUNTIME_INTENT_NEW) confirmation=info.requested_permissions ? APP_TEXT_INSTALL_SQL_CONFIRM : APP_TEXT_INSTALL_CONFIRM;
        else confirmation=info.requested_permissions ? APP_TEXT_INSTALL_SQL_RECOVER : APP_TEXT_INSTALL_RECOVER;
    }
    if (AppRuntimeApp_ApiVersion(g_runtime_app)>=PRUNTIME_API_VERSION_2) {
        if (g_startup_runtime_kind==APP_RUNTIME_DEVELOPMENT) confirmation=APP_TEXT_RUNTIME_V2_CONFIRM;
        else if (action==APP_RUNTIME_UPDATE_CONFIRM) confirmation=APP_TEXT_UPDATE_V2_CONFIRM;
        else if (action==APP_RUNTIME_RESTORE_CONFIRM) confirmation=APP_TEXT_RESTORE_CONFIRM;
        else if (action==PRUNTIME_INTENT_NEW) confirmation=APP_TEXT_INSTALL_V2_CONFIRM;
        else confirmation=APP_TEXT_INSTALL_V2_RECOVER;
    }
#ifdef _DEBUG
    if(g_runtime_debug_mode==4) {
        WCHAR executable[MAX_PATH];
        const WCHAR *prefix;
        prefix=L"\\Temp\\Positron-device-gate\\app-runtime-install-";
        if(!GetModuleFileNameW(NULL,executable,MAX_PATH) ||
                (wcsncmp(executable,prefix,wcslen(prefix)) &&
                 wcsncmp(executable,L"\\Temp\\Positron-device-gate\\app-pxi-",wcslen(L"\\Temp\\Positron-device-gate\\app-pxi-"))) ||
                g_startup_runtime_kind!=APP_RUNTIME_INSTALLED || action ||
                strcmp(info.id,"org.positron.sql_demo")) return -2;
        g_runtime_sql_seed="one"; g_runtime_debug_started=GetTickCount();
    }
#endif
    if (!MultiByteToWideChar(CP_UTF8, 0, info.name, -1, name, 128) ||
            !MultiByteToWideChar(CP_UTF8, 0, info.id, -1, id, 64) ||
            !AppI18n_LoadString(confirmation, format, 512)) {
        AppRuntimeApp_RequestClose(g_runtime_app);
        return 0;
    }
    _snwprintf(message, 1023, format, name, id, info.app_version,
            AppRuntimeApp_CurrentVersion(g_runtime_app));
    message[1023] = L'\0';
    if (AppRuntimeApp_ApiVersion(g_runtime_app)>=PRUNTIME_API_VERSION_2) {
        if (((info.requested_permissions & PRUNTIME_PERMISSION_SQL) &&
                app_runtime_append_capability(message,1024,APP_TEXT_CAPABILITY_SQL)) ||
                ((info.requested_permissions & PRUNTIME_PERMISSION_HTTP) &&
                app_runtime_append_capability(message,1024,APP_TEXT_CAPABILITY_HTTP)) ||
                ((info.requested_permissions & PRUNTIME_PERMISSION_CLIPBOARD) &&
                app_runtime_append_capability(message,1024,APP_TEXT_CAPABILITY_CLIPBOARD)) ||
                ((info.requested_permissions & PRUNTIME_PERMISSION_SOFTKEYS) &&
                app_runtime_append_capability(message,1024,APP_TEXT_CAPABILITY_SOFTKEYS)) ||
                ((info.requested_permissions & PRUNTIME_PERMISSION_MEDIA) &&
                app_runtime_append_capability(message,1024,APP_TEXT_CAPABILITY_MEDIA))) {
            AppRuntimeApp_RequestClose(g_runtime_app);
            return 0;
        }
    }
    if(AppRuntimeApp_LaunchMode(g_runtime_app)==PRUNTIME_LAUNCH_STANDALONE &&
            app_runtime_append_capability(message,1024,APP_TEXT_LAUNCH_STANDALONE)) {
        AppRuntimeApp_RequestClose(g_runtime_app); return 0;
    }
    if(g_startup_runtime_kind!=APP_RUNTIME_DEVELOPMENT && !action) decision=IDYES;
    else if(g_startup_runtime_kind==APP_RUNTIME_INSTALL_PXI && g_startup_approve_pxi) decision=IDYES;
    else
#ifdef _DEBUG
    if (g_runtime_debug_mode) {
        WCHAR executable[MAX_PATH];
        WCHAR *slash;
        char expected[1024];
        DWORD length;
        const WCHAR *prefix;

        prefix = g_runtime_debug_mode >= 2 ?
                L"\\Storage Card\\Temp\\Positron-device-gate\\app-runtime-sql-" :
                L"\\Storage Card\\Temp\\Positron-device-gate\\app-runtime-page-";
        length = GetModuleFileNameW(NULL, executable, MAX_PATH);
        if (!length || length >= MAX_PATH ||
                wcsncmp(executable, prefix, wcslen(prefix))) return -2;
        slash = wcsrchr(executable, L'\\');
        if (slash == NULL) return -2;
        *slash = 0;
        if (wcslen(executable) + 16 >= MAX_PATH) return -2;
        wcscat(executable, g_runtime_debug_mode == 3 ? L"\\notes-one" :
                (g_runtime_debug_mode == 2 ? L"\\fixture-one" : L"\\fixture"));
        if (!WideCharToMultiByte(CP_UTF8, 0, executable, -1, expected,
                sizeof(expected), NULL, NULL)) return -2;
        g_runtime_sql_seed = "one";
        if (strcmp(expected, g_startup_app_directory)) {
            if (g_runtime_debug_mode < 2) return -2;
            strcpy(expected + strlen(expected) - 3, "two");
            if (strcmp(expected, g_startup_app_directory)) return -2;
            g_runtime_sql_seed = "two";
        }
        if (app_runtime_debug_arguments()) return -2;
        decision = IDYES;
        g_runtime_debug_started = GetTickCount();
    } else
#endif
    decision = app_show_scrollable_confirm_dialog(hwnd, L"Positron", message);
    if (decision != IDYES) {
        AppRuntimeApp_RequestClose(g_runtime_app);
        return 0;
    }
    if ((g_startup_runtime_kind!=APP_RUNTIME_DEVELOPMENT && action) ||
            (g_startup_runtime_kind==APP_RUNTIME_DEVELOPMENT && info.requested_permissions)) {
        if(g_startup_runtime_kind==APP_RUNTIME_DEVELOPMENT) {
            if (AppRuntimeApp_GrantPermissions(g_runtime_app)) return -2;
        } else if(AppRuntimeApp_ApproveInstallation(g_runtime_app)) return -2;
        while (AppRuntimeApp_State(g_runtime_app) == APP_RUNTIME_STORAGE_OPENING) {
            rc = GetMessage(&event, NULL, 0, 0);
            if (rc <= 0) return -1;
            app_dispatch_ui_message(&event);
        }
        if (g_tabs_closing) {
            while (GetMessage(&event, NULL, 0, 0) > 0) app_dispatch_ui_message(&event);
            return -1;
        }
        if (g_app.tab_id != tab_id || g_document != NULL || g_navigation_request != NULL) {
            AppRuntimeApp_RequestClose(g_runtime_app);
            return 2;
        }
        if (AppRuntimeApp_State(g_runtime_app)!=APP_RUNTIME_READY) {
#ifdef _DEBUG
            if (g_runtime_debug_mode >= 2) {
                /* Preserve the worker's error snapshot, then use normal
                 * teardown instead of leaving automation in a modal box. */
                if (g_runtime_debug_mode == 3)
                    app_runtime_notes_debug_result("runtime-notes FAIL stage=storage-open\r\n");
                else AppDebug_Log("runtime-sql FAIL stage=storage-open\r\n");
                AppRuntimeApp_RequestClose(g_runtime_app);
                PostMessage(hwnd, WM_CLOSE, 0, 0);
                return 0;
            }
#endif
            app_show_error(g_startup_runtime_kind==APP_RUNTIME_DEVELOPMENT ? APP_TEXT_RUNTIME_FAILED : APP_TEXT_INSTALL_FAILED);
            AppRuntimeApp_RequestClose(g_runtime_app);
            return 0;
        }
    }
    g_runtime_tab_id = g_app.tab_id;
    if(g_standalone_mode) {
        void *icon_bytes;
        unsigned int icon_length;
        char icon_path[256];
        WCHAR icon_dll_path[MAX_PATH];
        int icon_dll_ready;
        if(AppRuntimeApp_LaunchMode(g_runtime_app)!=PRUNTIME_LAUNCH_STANDALONE ||
                strcmp(info.id,g_standalone_id)) {
            g_runtime_tab_id=0; AppRuntimeApp_RequestClose(g_runtime_app); return 0;
        }
        wcscpy(g_standalone_title,name);
        app_address_refresh(); app_tabs_update_menu();
        icon_bytes=NULL; icon_length=0;
        icon_dll_path[0]=0; icon_dll_ready=0;
        if(!AppRuntimeApp_CopyIconPath(g_runtime_app,icon_path,sizeof(icon_path)) &&
                AppRuntimeApp_ReadIconAlloc(g_runtime_app,&icon_bytes,&icon_length)==PRUNTIME_OK) {
            if(!AppRuntimeIcon_CreateFromMemory((const unsigned char *)icon_bytes,icon_length,icon_path,
                    &g_standalone_small_icon,&g_standalone_big_icon)) {
                SendMessageW(hwnd,WM_SETICON,ICON_SMALL,(LPARAM)g_standalone_small_icon);
                SendMessageW(hwnd,WM_SETICON,ICON_BIG,(LPARAM)g_standalone_big_icon);
                app_set_class_icon(hwnd,g_standalone_big_icon,g_standalone_small_icon);
            }
            if(g_startup_runtime_kind!=APP_RUNTIME_DEVELOPMENT &&
                    !AppRuntimeShortcut_IconDllPath(info.id,1,icon_dll_path)) {
                if(action || GetFileAttributesW(icon_dll_path)==INVALID_FILE_ATTRIBUTES) {
                    icon_dll_ready=!AppRuntimeIcon_WriteResourceDll(
                            (const unsigned char *)icon_bytes,icon_length,icon_path,icon_dll_path);
                } else {
                    icon_dll_ready=1;
                }
            }
            free(icon_bytes);
        } else if(action && g_startup_runtime_kind!=APP_RUNTIME_DEVELOPMENT) {
            AppRuntimeShortcut_RemoveIconDll(info.id);
        }
        if(action && (g_startup_runtime_kind==APP_RUNTIME_INSTALL_PXI ||
                g_startup_runtime_kind==APP_RUNTIME_INSTALL_DIRECTORY)) {
            (void)AppRuntimeShortcut_Write(name,info.id,NULL,
                    icon_dll_ready ? icon_dll_path : NULL,
                    icon_dll_ready ? APP_RUNTIME_ICON_RES_ID : IDI_PXI_ICON);
        } else if(!action && g_startup_runtime_kind==APP_RUNTIME_INSTALLED) {
            (void)AppRuntimeShortcut_RefreshIfOwned(name,info.id,NULL,
                    icon_dll_ready ? icon_dll_path : NULL,
                    icon_dll_ready ? APP_RUNTIME_ICON_RES_ID : IDI_PXI_ICON);
        }
    } else if(!g_headless_mode && AppRuntimeApp_LaunchMode(g_runtime_app)==PRUNTIME_LAUNCH_STANDALONE) {
        g_runtime_tab_id=0; AppRuntimeApp_RequestClose(g_runtime_app); return 0;
    }
    app_script_timer_sync(hwnd);
#ifdef _DEBUG
    if (g_runtime_debug_mode) {
        SetTimer(hwnd, APP_RUNTIME_TIMER_ID, 1000, NULL);
    } else {
        KillTimer(hwnd, APP_RUNTIME_TIMER_ID);
    }
#else
    KillTimer(hwnd, APP_RUNTIME_TIMER_ID);
#endif
    return 1;
}

#ifdef _DEBUG
static int app_runtime_debug_evaluate(const char *source)
{
    return AppScript_Evaluate(g_script, source, (int) strlen(source));
}

/* The general Debug log is bounded and a CRUD fixture can fill it before
 * finishing. Keep one small native terminal proof without raising its cap. */
static void app_runtime_notes_debug_result(const char *message)
{
    HANDLE file;
    char line[448];
    DWORD written;
    DWORD bytes;

    AppDebug_Log(message);
    _snprintf(line, sizeof(line) - 1, "positron pid=%lu tick=%lu %s",
            (unsigned long) GetCurrentProcessId(),
            (unsigned long) GetTickCount(), message);
    line[sizeof(line) - 1] = 0;
    bytes = (DWORD) strlen(line);
    file = CreateFileW(L"\\Temp\\positron-notes-result.log", GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        written = 0;
        if (!WriteFile(file, line, bytes, &written, NULL) || written != bytes) {
            CloseHandle(file);
            DeleteFileW(L"\\Temp\\positron-notes-result.log");
            return;
        }
        CloseHandle(file);
    }
}

/* Test-only driver of the unmodified Notes UI. Business operations and SQL
 * assertions live in isolated author fixtures, never in this dispatcher. */
static void app_runtime_notes_debug_tick(HWND hwnd)
{
    char text[192];
    char expected[96];
    char log[320];

    text[0] = 0;
    if (!g_runtime_tab_id || g_tabs_closing || g_runtime_debug_phase == 99) return;
    if (GetTickCount() - g_runtime_debug_started > 120000UL) {
        if (g_document != NULL) (void) PCore_NodeTextContentById(g_document,
                "acceptance-status", text, sizeof(text), NULL);
        goto failed;
    }
    if (g_navigation_request != NULL) return;
    if (g_script == NULL || strcmp(g_current_url, "app://org.positron.notes/index.html") ||
            app_runtime_debug_evaluate("window.notesAcceptanceTick();") ||
            PCore_NodeTextContentById(g_document, "acceptance-status", text,
                    sizeof(text), NULL)) goto failed;
    if (!strncmp(text, "notes-failed", 12)) goto failed;
    _snprintf(expected, sizeof(expected) - 1,
            "notes-ready seed=%s rows=26", g_runtime_sql_seed);
    expected[sizeof(expected) - 1] = 0;
    if (strcmp(text, expected)) return;
    _snprintf(log, sizeof(log) - 1,
            "runtime-notes PASS seed=%s rows=26 ui=notes\r\n",
            g_runtime_sql_seed);
    log[sizeof(log) - 1] = 0;
    app_runtime_notes_debug_result(log);
    g_runtime_debug_phase = 99;
    PostMessage(hwnd, WM_CLOSE, 0, 0);
    return;
failed:
    _snprintf(log, sizeof(log) - 1, "runtime-notes FAIL detail=%.191s\r\n", text);
    log[sizeof(log) - 1] = 0;
    app_runtime_notes_debug_result(log);
    g_runtime_debug_phase = 99;
    PostMessage(hwnd, WM_CLOSE, 0, 0);
}

static void app_runtime_sql_debug_tick(HWND hwnd)
{
    char text[192];
    char expected[96];
    char log[256];
    int i;

    if (g_runtime_debug_phase == 5) {
        if (g_runtime_app != NULL) return;
        _snprintf(log, sizeof(log) - 1, "runtime-sql PASS seed=%s rows=32 typed=exact "
                "queue=bounded rollback=old-page revoke=isolated owner=closed\r\n", g_runtime_sql_seed);
        log[sizeof(log) - 1] = 0;
        AppDebug_Log(log);
        g_runtime_debug_phase = 6;
        PostMessage(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (!g_runtime_tab_id || g_tabs_closing || g_runtime_debug_phase == 99) return;
    if (GetTickCount() - g_runtime_debug_started > 120000UL) goto failed;
    if (g_navigation_request != NULL) return;
    _snprintf(expected, sizeof(expected) - 1, "runtime-sql-ready seed=%s rows=32", g_runtime_sql_seed);
    expected[sizeof(expected) - 1] = 0;
    if (g_runtime_debug_phase == 0 || g_runtime_debug_phase == 4) {
        if (g_script == NULL || PCore_NodeTextContentById(g_document,
                "status", text, sizeof(text), NULL)) goto failed;
        if (!strncmp(text, "runtime-sql-failed", 18)) goto failed;
        if (strcmp(text, expected)) return;
        if (g_runtime_debug_phase == 4) {
            if (PBrowser_HistoryCount(g_history) != g_runtime_debug_history + 2 ||
                    app_runtime_debug_evaluate("Positron.db.query('SELECT count(*) FROM notes',[],function(){});"))
                goto failed;
            app_tabs_close();
            if (g_runtime_tab_id || AppRuntimeApp_SqlReady(g_runtime_app)) goto failed;
            g_runtime_debug_phase = 5;
            return;
        }
        g_runtime_debug_document = g_document;
        g_runtime_debug_script = g_script;
        g_runtime_debug_history = PBrowser_HistoryCount(g_history);
        g_runtime_debug_phase = 1;
        if (!app_load_page_from(hwnd, "app://org.positron.sql_demo/broken.html",
                APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT)) goto failed;
        return;
    }
    if (g_runtime_debug_phase == 1) {
        if (g_document != g_runtime_debug_document || g_script != g_runtime_debug_script ||
                PBrowser_HistoryCount(g_history) != g_runtime_debug_history ||
                app_runtime_debug_evaluate("Positron.db.query('SELECT count(*) FROM notes',[],function(ok,v){"
                "document.getElementById('probe').textContent=ok&&v.rows[0].values[0].value==='32'?'old-page-alive':'failed';});"))
            goto failed;
        g_runtime_debug_phase = 2;
        return;
    }
    if (g_runtime_debug_phase == 2) {
        if (PCore_NodeTextContentById(g_document, "probe", text, sizeof(text), NULL)) goto failed;
        if (!strcmp(text, "failed")) goto failed;
        if (strcmp(text, "old-page-alive")) return;
        for (i = 0; i < 8; ++i)
            if (app_runtime_debug_evaluate("Positron.db.query('SELECT count(*) FROM notes',[],function(){"
                    "document.getElementById('probe').textContent='late';});")) goto failed;
        if (!app_load_page_from(hwnd, APP_URL_NEWTAB, APP_HISTORY_NEW, -1, APP_NAV_SOURCE_ADDRESS)) goto failed;
        g_runtime_debug_phase = 3;
        return;
    }
    if (g_runtime_debug_phase == 3) {
        if (strcmp(g_current_url, APP_URL_NEWTAB) || g_script != NULL) goto failed;
        if (!app_load_page_from(hwnd, "app://org.positron.sql_demo/index.html",
                APP_HISTORY_NEW, -1, APP_NAV_SOURCE_ADDRESS)) goto failed;
        g_runtime_debug_phase = 4;
        return;
    }
    return;
failed:
    _snprintf(log, sizeof(log) - 1, "runtime-sql FAIL phase=%d url=%s\r\n",
            g_runtime_debug_phase, g_current_url);
    log[sizeof(log) - 1] = 0;
    AppDebug_Log(log);
    g_runtime_debug_phase = 99;
    PostMessage(hwnd, WM_CLOSE, 0, 0);
}

/* Explicit isolated fixture only. Uses production dispatch, not copied DLL
 * logic; author bytes live in the directory and no native services are granted. */
static void app_runtime_debug_tick(HWND hwnd)
{
    char text[128];
    char resolved[1024];
    unsigned long color;
    PCoreImageDecodeStats images;
    PCoreImageDecodeStats again;

    if (g_runtime_debug_mode == 2 || g_runtime_debug_mode == 4) { app_runtime_sql_debug_tick(hwnd); return; }
    if (g_runtime_debug_mode == 3) { app_runtime_notes_debug_tick(hwnd); return; }
    if (!g_runtime_tab_id || g_tabs_closing) return;
    if (GetTickCount() - g_runtime_debug_started > 120000UL) goto failed;
    if (g_navigation_request != NULL) return;
    if (g_runtime_debug_phase == 0) {
        if (strcmp(g_current_url, "app://org.positron.dir_demo/pages/index.html") ||
                g_runtime_debug_fallbacks < 2 ||
                g_runtime_debug_empty_resources != 3 ||
                g_script == NULL || PCore_NodeTextContentById(g_document,
                "status", text, sizeof(text), NULL) ||
                strcmp(text, "directory-script-ready")) goto failed;
        if (PCore_NodeComputedColor(g_document, "p", &color) || color != 0xff008000UL ||
                PCore_GetImageDecodeStats(g_document, &images) || !images.svg_creates ||
                app_relayout() || PCore_GetImageDecodeStats(g_document, &again) ||
                images.svg_creates != again.svg_creates) goto failed;
        if (!AppRuntimeApp_Resolve(g_runtime_app, g_current_url,
                "https://127.0.0.1:1/asset.js", resolved, sizeof(resolved)) ||
                !AppRuntimeApp_Resolve(g_runtime_app, g_current_url,
                "app://org.other.app/index.html", resolved, sizeof(resolved)) ||
                !AppRuntimeApp_Resolve(g_runtime_app, g_current_url,
                "../../escape", resolved, sizeof(resolved))) goto failed;
        g_runtime_debug_document = g_document;
        g_runtime_debug_script = g_script;
        g_runtime_debug_history = PBrowser_HistoryCount(g_history);
        g_runtime_debug_phase = 1;
        if (!app_load_page_from(hwnd, "app://org.positron.dir_demo/broken.html",
                APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT)) goto failed;
        return;
    }
    if (g_runtime_debug_phase == 1) {
        if (g_document != g_runtime_debug_document || g_script != g_runtime_debug_script ||
                PBrowser_HistoryCount(g_history) != g_runtime_debug_history ||
                strcmp(g_current_url, "app://org.positron.dir_demo/pages/index.html")) goto failed;
        g_runtime_debug_phase = 2;
        if (!app_load_page_from(hwnd, "../next.html?mode=demo#section",
                APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT)) goto failed;
        return;
    }
    if (g_runtime_debug_phase == 2) {
        if (strcmp(g_current_url, "app://org.positron.dir_demo/next.html?mode=demo#section") ||
                PBrowser_HistoryCount(g_history) != g_runtime_debug_history + 1 ||
                PCore_NodeTextContentById(g_document, "status", text, sizeof(text), NULL) ||
                strcmp(text, "next-script-ready")) goto failed;
        g_runtime_debug_document = g_document;
        if (!app_tabs_new() || app_load_page_from(hwnd,
                "app://org.positron.dir_demo/pages/index.html", APP_HISTORY_NEW, -1,
                APP_NAV_SOURCE_ADDRESS) || !app_tabs_select(0) ||
                g_document != g_runtime_debug_document) goto failed;
        g_runtime_debug_history = PBrowser_HistoryCount(g_history);
        g_runtime_debug_phase = 3;
        if (!app_load_page_from(hwnd, "app://org.positron.dir_demo/broken.html",
                APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT) ||
                !app_load_page_from(hwnd, "app://org.positron.dir_demo/pages/index.html",
                APP_HISTORY_NEW, -1, APP_NAV_SOURCE_DOCUMENT)) goto failed;
        return;
    }
    if (g_runtime_debug_phase == 3) {
        if (g_retired_navigation != NULL) return;
        if (strcmp(g_current_url, "app://org.positron.dir_demo/pages/index.html") ||
                g_document == g_runtime_debug_document || g_script == NULL ||
                PBrowser_HistoryCount(g_history) != g_runtime_debug_history + 1 ||
                PCore_NodeTextContentById(g_document, "status", text, sizeof(text), NULL) ||
                strcmp(text, "directory-script-ready")) goto failed;
        app_tabs_close();
        if (g_runtime_tab_id || !AppRuntimeApp_Resolve(g_runtime_app, NULL,
                "app://org.positron.dir_demo/pages/index.html", resolved, sizeof(resolved)))
            goto failed;
        AppDebug_Log("runtime-page PASS owner=worker assets=local scripts=ordered "
                "css=import svg=retained rollback=old-page newtab=denied services=none "
                "optional=fallback stale=isolated owner_close=released empty=3\r\n");
        g_runtime_debug_phase = 4;
        PostMessage(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    return;
failed:
    {
        char log[192];
        _snprintf(log, sizeof(log) - 1,
                "runtime-page FAIL phase=%d url=%s\r\n", g_runtime_debug_phase, g_current_url);
        log[sizeof(log) - 1] = 0;
        AppDebug_Log(log);
    }
    g_runtime_debug_phase = 99;
    PostMessage(hwnd, WM_CLOSE, 0, 0);
}
static int app_cookie_debug_pump_nav(unsigned long timeout_ms)
{
    MSG message;
    DWORD started;

    started = GetTickCount();
    while (g_navigation_request != NULL) {
        if ((DWORD) (GetTickCount() - started) > timeout_ms) return 1;
        if (PeekMessage(&message, NULL, 0, 0, PM_REMOVE)) {
            app_dispatch_ui_message(&message);
        } else {
            Sleep(5);
        }
    }
    return 0;
}

static int app_cookie_session_debug_check(HWND hwnd)
{
    AppCookieDebugServer *server;
    AppCookieDebugStats stats;
    char base[96];
    char url[160];
    char url_login[160];
    char url_account[160];
    char text[128];
    char msg[160];
    int phase;
    int result;

    server = NULL;
    phase = 0;
    result = 1;
    if (g_cookie_jar == NULL || !g_http_initialized) goto done;
    server = AppCookieDebug_Start(base, (int) sizeof(base));
    if (server == NULL) goto done;
    _snprintf(url_login, sizeof(url_login) - 1, "%s/login", base);
    url_login[sizeof(url_login) - 1] = '\0';
    _snprintf(url_account, sizeof(url_account) - 1, "%s/account", base);
    url_account[sizeof(url_account) - 1] = '\0';

    phase = 1;
    if (!app_load_page_from(hwnd, APP_URL_NEWTAB, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_STARTUP)) goto done;
    if (!app_load_page_from(hwnd, url_account, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_ADDRESS) || app_cookie_debug_pump_nav(15000UL) != 0)
        goto done;
    AppCookieDebug_GetStats(server, &stats);
    if (strcmp(g_current_url, APP_URL_NEWTAB) != 0 || stats.account_unauth != 1)
        goto done;

    phase = 2;
    if (!app_load_page_from(hwnd, url_login, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_ADDRESS) || app_cookie_debug_pump_nav(15000UL) != 0 ||
            strcmp(g_current_url, url_login) != 0) goto done;
    if (!app_navigation_start(hwnd, url_login, g_current_url,
            PCORE_FORM_METHOD_POST, "u=wm6", 5,
            "application/x-www-form-urlencoded", APP_HISTORY_NEW, -1) ||
            app_cookie_debug_pump_nav(20000UL) != 0) goto done;
    AppCookieDebug_GetStats(server, &stats);
    text[0] = '\0';
    if (strcmp(g_current_url, url_account) != 0 || stats.login_posts != 1 ||
            stats.account_auth != 1 || stats.css_auth != 1 ||
            stats.js_auth != 1 || g_document == NULL ||
            PCore_NodeTextContentById(g_document, "status", text,
            sizeof(text), NULL) != 0 || strcmp(text, "cookie-js-ok") != 0)
        goto done;

    phase = 3;
    _snprintf(url, sizeof(url) - 1, "%s/verify", base);
    url[sizeof(url) - 1] = '\0';
    if (!app_load_page_from(hwnd, url, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_DOCUMENT) || app_cookie_debug_pump_nav(15000UL) != 0)
        goto done;
    AppCookieDebug_GetStats(server, &stats);
    text[0] = '\0';
    if (strcmp(g_current_url, url) != 0 || stats.verify_ok != 1 ||
            PCore_NodeTextContentById(g_document, "v", text,
            sizeof(text), NULL) != 0 || strcmp(text, "verified-ok") != 0)
        goto done;

    phase = 4;
    if (!app_tabs_new() || !app_load_page_from(hwnd, url, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_ADDRESS) || app_cookie_debug_pump_nav(15000UL) != 0)
        goto done;
    AppCookieDebug_GetStats(server, &stats);
    if (stats.verify_ok != 2) goto done;
    app_tabs_close();

    phase = 5;
    _snprintf(url, sizeof(url) - 1, "%s/logout", base);
    url[sizeof(url) - 1] = '\0';
    if (!app_load_page_from(hwnd, url, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_DOCUMENT) || app_cookie_debug_pump_nav(15000UL) != 0)
        goto done;
    _snprintf(url, sizeof(url) - 1, "%s/bye", base);
    url[sizeof(url) - 1] = '\0';
    AppCookieDebug_GetStats(server, &stats);
    if (strcmp(g_current_url, url) != 0 || stats.logout_hits != 1) goto done;
    if (!app_load_page_from(hwnd, url_account, APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_ADDRESS) || app_cookie_debug_pump_nav(15000UL) != 0)
        goto done;
    AppCookieDebug_GetStats(server, &stats);
    if (strcmp(g_current_url, url) != 0 || stats.account_unauth != 2) goto done;

    phase = 6;
    if (!app_load_page_from(hwnd, "positron://settings", APP_HISTORY_NEW, -1,
            APP_NAV_SOURCE_MENU) ||
            strcmp(g_current_url, "positron://settings") != 0) goto done;
    result = 0;

done:
    if (server != NULL) AppCookieDebug_Stop(server);
    _snprintf(msg, sizeof(msg) - 1,
            result == 0 ? "positron cookie-session selftest OK\r\n" :
            "positron cookie-session selftest FAILED phase=%d url=%s\r\n",
            phase, g_current_url);
    msg[sizeof(msg) - 1] = '\0';
    AppDebug_Log(msg);
    return result;
}
#endif

#ifdef _WIN32_WCE
int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous,
        LPWSTR command_line, int show_command)
#else
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous,
        LPWSTR command_line, int show_command)
#endif
{
    WNDCLASSW window_class;
    HWND hwnd;
    MSG message;
    char initial_url[APP_URL_MAX];
    int startup_has_reference;
    int startup_has_script;
    int startup_has_click;
    int startup_invalid;
    int result;
#ifdef _DEBUG
    int startup_ui_selftest;
    int startup_cookie_selftest;
#endif

    (void) previous;
#ifdef _DEBUG
    startup_ui_selftest = 0;
    startup_cookie_selftest = 0;
    if(command_line && !wcscmp(command_line,L"--selftest-pxi-native")) {
        AppDebug_BeginSession(); result=app_pxi_debug_arguments();
        if(!result) result=AppPxi_DebugRun(0); AppDebug_EndSession(); return result;
    }
    if(command_line && (!wcscmp(command_line,L"--selftest-pxi-update-prepare") ||
            !wcscmp(command_line,L"--selftest-pxi-update-resume") ||
            !wcscmp(command_line,L"--selftest-pxi-update-revoke") ||
            !wcscmp(command_line,L"--selftest-pxi-update-restore") ||
            !wcscmp(command_line,L"--selftest-pxi-update-reclaim") ||
            !wcscmp(command_line,L"--selftest-pxi-update-reclaim-resume"))) {
        AppDebug_BeginSession();
        result=AppPxi_DebugRun(!wcscmp(command_line,L"--selftest-pxi-update-prepare") ? 1 :
                !wcscmp(command_line,L"--selftest-pxi-update-resume") ? 2 :
                !wcscmp(command_line,L"--selftest-pxi-update-revoke") ? 3 :
                !wcscmp(command_line,L"--selftest-pxi-update-restore") ? 4 :
                !wcscmp(command_line,L"--selftest-pxi-update-reclaim") ? 5 : 6);
        AppDebug_EndSession(); return result;
    }
    if(command_line && !wcscmp(command_line,L"--selftest-installation-native")) {
        AppDebug_BeginSession(); result=AppRuntimeInstall_DebugRun(); AppDebug_EndSession(); return result;
    }
    if (command_line != NULL &&
            wcsncmp(command_line, L"--selftest-runtime-platform \"", 29) == 0) {
        WCHAR directory[MAX_PATH];
        unsigned int length;

        command_line += 29;
        length = (unsigned int) wcslen(command_line);
        if (length < 2 || length >= MAX_PATH || command_line[length - 1] != L'\"')
            return 2;
        memcpy(directory, command_line, (length - 1) * sizeof(WCHAR));
        directory[length - 1] = L'\0';
        AppDebug_BeginSession();
        result = AppRuntimePlatform_DebugCheck(directory);
        AppDebug_EndSession();
        return result;
    }
    if (command_line != NULL &&
            wcscmp(command_line, L"--selftest-cookies") == 0) {
        startup_cookie_selftest = 1;
        command_line = L"";
    }
    if (command_line != NULL &&
            wcscmp(command_line, L"--selftest-scroll-paint") == 0) {
        startup_ui_selftest = 2;
        command_line = L"";
    }
    if (command_line != NULL && !wcscmp(command_line, L"--selftest-downloads-ui")) {
        g_downloads_ui_mode = 1;
        g_downloads_ui_started = GetTickCount();
        command_line = L"--url positron://downloads";
    }
    /* Product startup never navigates through fixture pages. The complete
     * UI suite is opt-in and consumes only a leading, exact Debug switch. */
    if (command_line != NULL &&
            (wcscmp(command_line, L"--selftest-ui") == 0 ||
            wcsncmp(command_line, L"--selftest-ui ", 14) == 0)) {
        startup_ui_selftest = 1;
        command_line += 13;
    }
    /* Explicit isolated adapter fixture; bypass production startup. */
    if (command_line != NULL && (!wcscmp(command_line, L"--selftest-downloads-create") ||
            !wcscmp(command_line, L"--selftest-downloads-reopen"))) {
        AppDebug_BeginSession();
        result = AppDownloads_DebugRun(!wcscmp(command_line, L"--selftest-downloads-reopen"));
        AppDebug_EndSession();
        return result;
    }
    if (command_line != NULL &&
            (wcscmp(command_line, L"--selftest-settings-storage") == 0 ||
            wcscmp(command_line, L"--selftest-settings-services") == 0 ||
            wcscmp(command_line, L"--selftest-settings-visits-create") == 0 ||
            wcscmp(command_line, L"--selftest-settings-visits-reopen") == 0 ||
            wcscmp(command_line, L"--selftest-settings-visits-clear") == 0)) {
        AppDebug_BeginSession();
        if (wcscmp(command_line, L"--selftest-settings-storage") == 0)
            result = AppSettingsStore_DebugCheck();
        else if (wcscmp(command_line, L"--selftest-settings-services") == 0)
            result = AppSettingsServices_DebugCheck();
        else result = AppVisitStore_DebugLiveCheck(
                wcscmp(command_line, L"--selftest-settings-visits-create") == 0 ? 1 :
                wcscmp(command_line, L"--selftest-settings-visits-reopen") == 0 ? 2 : 3);
        AppDebug_Log(result == 0 ? "settings-fixture PASS exit=0\r\n" :
                "settings-fixture FAIL exit=1\r\n");
        AppDebug_EndSession();
        return result;
    }
    if (command_line != NULL) {
        if (!wcscmp(command_line, L"--selftest-settings-live-create"))
            g_settings_live_mode = 1;
        else if (!wcscmp(command_line, L"--selftest-settings-live-reopen"))
            g_settings_live_mode = 2;
        else if (!wcscmp(command_line, L"--selftest-settings-live-drain"))
            g_settings_live_mode = 3;
        else if (!wcscmp(command_line, L"--selftest-settings-live-default"))
            g_settings_live_mode = 4;
        if (g_settings_live_mode) {
            command_line = (g_settings_live_mode == 1 || g_settings_live_mode == 3) ?
                    L"--url positron://settings" : L"";
            g_settings_live_started = GetTickCount();
        }
    }
#endif
    startup_has_reference = 0;
    startup_has_script = 0;
    startup_has_click = 0;
    if (app_parse_startup_arguments(command_line, g_startup_reference,
            sizeof(g_startup_reference), &startup_has_reference,
            g_startup_script, sizeof(g_startup_script),
            &startup_has_script, g_startup_click_selector,
            sizeof(g_startup_click_selector), &startup_has_click) != 0 ||
            (startup_has_script &&
            !startup_has_reference)) {
        app_show_startup_usage();
        return 2;
    }
    g_startup_script_armed = 0;
    g_startup_click_armed = 0;
    g_startup_script_generation = 0;
    if(!g_headless_mode && g_startup_app_directory[0]
#ifdef _DEBUG
            && !startup_ui_selftest && !startup_cookie_selftest && !g_runtime_debug_mode &&
            !g_settings_live_mode && !g_downloads_ui_mode
#endif
            ) {
        unsigned int mode;
        char id[64];
        (void)app_probe_startup_pxi_mode(g_startup_runtime_kind,g_startup_app_directory,&mode,id);
        if(mode==PRUNTIME_LAUNCH_STANDALONE && id[0]) {
            g_standalone_mode=1; strcpy(g_standalone_id,id); g_visits_enabled=0;
        }
    }
    if (!g_headless_mode && g_startup_play_target[0] != '\0'
#ifdef _DEBUG
            && !startup_ui_selftest && !startup_cookie_selftest && !g_runtime_debug_mode &&
            !g_settings_live_mode && !g_downloads_ui_mode
#endif
            ) {
        int http_ok;

        PositronAccel_SelectMode(g_startup_accel_mode);
        (void) AppI18n_Init(instance);
        http_ok = PHttp_Init();
        result = AppMediaPlayer_RunStandalone(instance, g_startup_play_target,
                show_command);
        if (http_ok) {
            PHttp_Cleanup();
        }
        return result;
    }
    if (!g_headless_mode &&
            app_instance_try_acquire(&g_instance_guard,
                    startup_has_reference ? g_startup_reference : NULL) != 0) {
        return 0;
    }
    PositronAccel_SelectMode(g_startup_accel_mode);
    AppHostContext_Init(&g_app);
    AppDebug_BeginSession();
    AppHostContext_SetInstance(&g_app, instance);
    AppSettingsValues_Default(&g_settings_values);
    /* Defaults support the isolated startup checks. The bootstrap below
     * disables author scripts until the stored policy is known. */
    if (AppI18n_Init(g_instance) != 0) {
        app_instance_release(&g_instance_guard);
        MessageBoxW(NULL, L"Positron", L"Positron",
                MB_OK | MB_ICONERROR);
        return 1;
    }
    g_dpi = app_device_dpi();
    if (PCore_Init() != 0) {
        app_instance_release(&g_instance_guard);
        app_show_error(APP_TEXT_ERROR_CORE_INIT);
        return 1;
    }
    AppHostContext_SetCoreInitialized(&g_app, 1);
    app_bootstrap_cache_try_load();
#ifdef _DEBUG
    if (startup_ui_selftest == 2) {
        result = app_history_debug_check(1);
        AppHostContext_Shutdown(&g_app);
        AppDebug_EndSession();
        app_instance_release(&g_instance_guard);
        return result;
    }
    if (g_downloads_ui_mode && AppInternalPages_DebugCheck(g_app_css) != 0) {
        AppHostContext_Shutdown(&g_app);
        app_instance_release(&g_instance_guard);
        return 1;
    }
    /* The 20-second interaction deadline excludes independent startup corpus
     * checks. The outer device gate still bounds the entire process startup. */
    if (g_downloads_ui_mode) g_downloads_ui_started = GetTickCount();
    if (startup_ui_selftest && (AppAddressBar_DebugCheck(g_instance) != 0 ||
            AppLoading_DebugCheck() != 0 ||
            AppInternalPages_DebugCheck(g_app_css) != 0)) {
        AppHostContext_Shutdown(&g_app);
        app_instance_release(&g_instance_guard);
        return 1;
    }
#endif
    AppHostContext_SetHistory(&g_app, PBrowser_HistoryCreate());
    if (g_history == NULL) {
        AppHostContext_Shutdown(&g_app);
        app_instance_release(&g_instance_guard);
        app_show_error(APP_TEXT_ERROR_HISTORY_INIT);
        return 1;
    }
#ifdef _DEBUG
    if (startup_ui_selftest) {
        int history_check;

        g_ui_selftest_active = 1;
        history_check = app_history_debug_check(0);
        g_ui_selftest_active = 0;
        if (history_check != 0) {
            AppHostContext_Shutdown(&g_app);
            app_instance_release(&g_instance_guard);
            return 1;
        }
    }
#endif
    if (PHttp_Init()) {
        if (app_cookie_jar_init() == 0) {
            AppHostContext_SetHttpInitialized(&g_app, 1);
        } else {
            PHttp_Cleanup();
            AppHostContext_SetHttpInitialized(&g_app, 0);
        }
    } else {
        AppHostContext_SetHttpInitialized(&g_app, 0);
    }
    memset(&window_class, 0, sizeof(window_class));
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = app_window_proc;
    window_class.hInstance = g_instance;
    window_class.hIcon = LoadIconW(g_instance,
            MAKEINTRESOURCEW(g_standalone_mode ? IDI_PXI_ICON : IDI_APP_ICON));
    window_class.hbrBackground = (HBRUSH) GetStockObject(WHITE_BRUSH);
    window_class.lpszClassName = L"PositronBrowserWindow";
    if (app_register_page_class() != 0) {
        app_cookie_jar_shutdown();
        AppHostContext_Shutdown(&g_app);
        app_instance_release(&g_instance_guard);
        app_show_error(APP_TEXT_ERROR_CLASS_REGISTER);
        return 1;
    }
    if (RegisterClassW(&window_class) == 0) {
        app_cookie_jar_shutdown();
        AppHostContext_Shutdown(&g_app);
        app_instance_release(&g_instance_guard);
        app_show_error(APP_TEXT_ERROR_CLASS_REGISTER);
        return 1;
    }
#ifdef _WIN32_WCE
    hwnd = CreateWindowExW(WS_EX_CONTROLPARENT,
            L"PositronBrowserWindow", L"Positron",
            WS_OVERLAPPED | WS_SYSMENU | WS_CLIPCHILDREN |
            WS_CLIPSIBLINGS,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            NULL, NULL,
            g_instance, NULL);
#else
    hwnd = CreateWindowExW(WS_EX_CONTROLPARENT,
            L"PositronBrowserWindow", L"Positron",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
            CW_USEDEFAULT, CW_USEDEFAULT, 480, 720,
            NULL, NULL,
            g_instance, NULL);
#endif
    if (hwnd == NULL) {
        app_cookie_jar_shutdown();
        AppHostContext_Shutdown(&g_app);
        app_instance_release(&g_instance_guard);
        app_show_error(APP_TEXT_ERROR_WINDOW_CREATE);
        return 1;
    }
    app_instance_publish_window(&g_instance_guard, hwnd);
    {
        HICON small_icon;
        UINT default_icon_id;

        default_icon_id = g_standalone_mode ? IDI_PXI_ICON : IDI_APP_ICON;
        small_icon = (HICON) LoadImageW(g_instance,
                MAKEINTRESOURCEW(default_icon_id), IMAGE_ICON,
                GetSystemMetrics(SM_CXSMICON),
                GetSystemMetrics(SM_CYSMICON), 0);
        if (small_icon != NULL) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL,
                    (LPARAM) small_icon);
        }
        if (window_class.hIcon != NULL) {
            SendMessageW(hwnd, WM_SETICON, ICON_BIG,
                    (LPARAM) window_class.hIcon);
        }
    }
    AppHostContext_SetWindow(&g_app, hwnd);
    g_app.tab_id = ++g_tab_sequence;
    g_tab->used = 1;
    g_tab_order[0] = 0;
    g_tab_count = 1;
    g_tabs_enabled = 1;
    /* Activate the empty shell once. DB bootstrap pumps normal UI messages,
     * then creates every menu/control/page in the selected startup locale. */
    if (!g_headless_mode || g_startup_app_directory[0]) {
        if (!g_headless_mode) {
            ShowWindow(hwnd, show_command == 0 ? SW_SHOW : show_command);
            (void) SetForegroundWindow(hwnd);
            UpdateWindow(hwnd);
        }
        g_settings_bootstrapping = 1;
        AppSettingsValues_Default(&g_settings_values);
        g_settings_values.javascript_enabled = 0;
        g_settings_bootstrap_started = GetTickCount();
        if (app_settings_start(hwnd) != APP_SETTINGS_OK)
            g_settings_bootstrapping = 0;
        while (g_settings_bootstrapping) {
            result = GetMessage(&message, NULL, 0, 0);
            if (result <= 0) {
                app_instance_release(&g_instance_guard);
                return result == 0 ? (int) message.wParam : 1;
            }
            app_dispatch_ui_message(&message);
        }
        app_instance_apply_policy(&g_instance_guard,
                g_settings_ready ? g_settings_values.allow_multi_instance : 0, 1);
    } else {
        AppSettingsValues_Default(&g_settings_values);
        g_settings_ready = 1;
        g_visits_enabled = 0;
    }
    if (g_tabs_closing) {
        while (GetMessage(&message, NULL, 0, 0) > 0)
            app_dispatch_ui_message(&message);
        app_instance_release(&g_instance_guard);
        return (int) message.wParam;
    }
    if (g_settings_ready && g_settings_values.language != APP_SETTINGS_LANGUAGE_SYSTEM)
        (void) AppI18n_SelectLanguage(g_settings_values.language == APP_SETTINGS_LANGUAGE_CHINESE ?
                APP_LANGUAGE_ZH_CN : APP_LANGUAGE_EN_US);
#ifdef _DEBUG
    g_settings_live_initial_language = AppI18n_CurrentLanguage();
#endif
    if (app_create_menu_bar(hwnd) != 0) {
        app_abort_startup(hwnd);
        return 1;
    }
    if (app_create_controls(hwnd) != 0) {
        app_abort_startup(hwnd);
        return 1;
    }
    if (app_create_page_window(hwnd) != 0) {
        app_abort_startup(hwnd);
        return 1;
    }
    g_controls = AppControls_Create(g_page_window, g_instance, &g_app,
            app_controls_changed, app_handle_form_submit,
            app_handle_form_enter);
    if (g_controls == NULL) {
        app_abort_startup(hwnd);
        return 1;
    }
    g_page_media = AppPageMedia_Create(g_page_window, g_instance,
            app_page_media_launch_video, hwnd);
    app_bind_controls(g_controls);
    app_apply_sip_preferences();
    app_reposition_controls(hwnd);
    app_reposition_page(hwnd);
    if (g_headless_mode) {
        g_page_width = g_headless_width;
        g_page_height = g_headless_height;
    }
    /* Showing a CE window is not a foreground activation. In particular,
     * RAPI launches and the Debug native-control fixtures can leave the
     * previous application active. Activate once, before lengthy startup
     * work; later page/DB completion must never steal the foreground. */
    UpdateWindow(hwnd);
#ifdef _DEBUG
    if (startup_cookie_selftest) {
        int saved_javascript;
        int saved_visits;
        int check;

        saved_javascript = g_settings_values.javascript_enabled;
        saved_visits = g_visits_enabled;
        g_settings_values.javascript_enabled = 1;
        g_visits_enabled = 0;
        g_ui_selftest_active = 1;
        check = app_cookie_session_debug_check(hwnd);
        g_ui_selftest_active = 0;
        g_settings_values.javascript_enabled = saved_javascript;
        g_visits_enabled = saved_visits;
        app_abort_startup(hwnd);
        return check;
    }
    if (startup_ui_selftest) {
        int saved_javascript;
        int saved_visits;
        int check;

        saved_javascript = g_settings_values.javascript_enabled;
        saved_visits = g_visits_enabled;
        g_settings_values.javascript_enabled = 1;
        g_visits_enabled = 0;
        g_ui_selftest_active = 1;
        check = app_tabs_debug_check();
        g_ui_selftest_active = 0;
        g_settings_values.javascript_enabled = saved_javascript;
        g_visits_enabled = saved_visits;
        if (check != 0) {
            app_abort_startup(hwnd);
            return 1;
        }
    }
#endif
    app_copy_text(initial_url, sizeof(initial_url),
            (startup_has_reference || g_startup_app_directory[0]) ? APP_URL_NEWTAB :
            g_settings_values.startup_url);
    startup_invalid = !startup_has_reference && !g_startup_app_directory[0] &&
            strlen(g_settings_values.startup_url) >= sizeof(initial_url);
    if (startup_has_reference &&
            app_normalize_address(g_startup_reference, initial_url,
            sizeof(initial_url), 0) != 0) {
        startup_invalid = 1;
    }
    if (!startup_invalid && AppUrlRouter_ClassifyScheme(initial_url) ==
            APP_URL_SCHEME_POSITRON) {
        AppInternalRoute route;

        if (AppInternalPages_Resolve(initial_url, APP_NAV_SOURCE_STARTUP,
                &route) != 0) startup_invalid = 1;
    }
    if (startup_invalid) {
        app_copy_text(initial_url, sizeof(initial_url), APP_URL_NEWTAB);
    }
    if (!startup_invalid && startup_has_script &&
            app_page_kind(initial_url) != 0) {
        startup_invalid = 1;
    }
    if (g_startup_app_directory[0]) {
        result = app_start_runtime(hwnd, initial_url, sizeof(initial_url));
        if (g_standalone_mode && result == 0) {
            app_abort_startup(hwnd);
            return 0;
        }
        if (result == -2) {
            app_abort_startup(hwnd);
            return 1;
        }
        if (result < 0) return 0;
        if (result == 2) goto startup_ready;
        if (result == 0) app_copy_text(initial_url, sizeof(initial_url), APP_URL_NEWTAB);
    }
    if (g_headless_mode) {
        if (startup_invalid) {
            app_headless_complete(hwnd, 0, 0);
            goto startup_ready;
        }
        SetTimer(hwnd, APP_HEADLESS_TIMER_ID, (UINT) g_headless_timeout_ms,
                NULL);
    }
    if (!g_headless_mode && g_settings_values.javascript_enabled &&
            !InterlockedCompareExchange(&g_bootstrap_cache_loaded, 0, 0) &&
            !g_standalone_mode && !g_startup_app_directory[0]) {
        app_script_warmup_start();
    }
    result = app_load_page_from(hwnd, initial_url,
            APP_HISTORY_NEW, -1, APP_NAV_SOURCE_STARTUP) ? 0 : 1;
    if (result != 0) {
        if (g_headless_mode) {
            app_headless_complete(hwnd, 0, 0);
            goto startup_ready;
        }
        app_abort_startup(hwnd);
        return result;
    }
    if (g_headless_mode && !g_headless_done && g_navigation_request == NULL) {
        app_headless_complete(hwnd, 1, 0);
    }
    if (!g_settings_ready) {
        app_set_status(APP_TEXT_STATUS_STORAGE_UNAVAILABLE);
#ifdef _DEBUG
        if (g_settings_live_mode) app_settings_live_finish(hwnd, 0);
#endif
    }
    if (!startup_invalid && startup_has_script) {
        g_startup_script_armed = 1;
        g_startup_click_armed = startup_has_click ? 1 : 0;
        g_startup_script_generation = (unsigned long) g_navigation_generation;
        g_startup_script_tab_id = g_app.tab_id;
    }
startup_ready:
    UpdateWindow(hwnd);
    if (GetForegroundWindow() == hwnd)
        SetFocus(g_page_window != NULL ? g_page_window : hwnd);
#ifdef _DEBUG
    {
        char startup_window_log[128];

        _snprintf(startup_window_log, sizeof(startup_window_log) - 1,
                "positron startup-window visible=%d foreground=%d page_visible=%d\r\n",
                IsWindowVisible(hwnd) ? 1 : 0,
                GetForegroundWindow() == hwnd ? 1 : 0,
                g_page_window != NULL && IsWindowVisible(g_page_window) ? 1 : 0);
        startup_window_log[sizeof(startup_window_log) - 1] = '\0';
        AppDebug_Log(startup_window_log);
    }
#endif
    if (startup_invalid) {
        app_set_status(APP_TEXT_STATUS_ADDRESS_INVALID);
    }
    if (g_startup_play_target[0] != '\0') {
        int play_is_local;
        play_is_local = (AppUrlRouter_ClassifyScheme(g_startup_play_target) != APP_URL_SCHEME_HTTP &&
                AppUrlRouter_ClassifyScheme(g_startup_play_target) != APP_URL_SCHEME_HTTPS) ? 1 : 0;
        (void)app_media_open_target(hwnd, g_startup_play_target, play_is_local);
    }
    while (GetMessage(&message, NULL, 0, 0) > 0) {
        app_dispatch_ui_message(&message);
    }
    app_media_close_active();
    AppMediaLoader_Shutdown();
    app_script_warmup_stop();
    app_instance_release(&g_instance_guard);
    AppShell_Shutdown();
    PositronAccel_Shutdown();
    return (int) message.wParam;
}
