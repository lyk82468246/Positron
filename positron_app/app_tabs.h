/* EXE-private tab ownership. All live Core/Browser handles stay on the UI
 * thread; transport workers continue to own only their request resources. */
#ifndef POSITRON_APP_TABS_H
#define POSITRON_APP_TABS_H

#include "app_host.h"
#include "app_input.h"
#include "app_settings_store.h"
#include "app_download_prepare.h"

#define APP_TAB_MAX 4

typedef struct AppControlsContext AppControlsContext;
typedef struct AppPageMedia AppPageMedia;

typedef struct AppTab {
    AppInstalledList installed;
    unsigned long installed_request;
    int installed_loaded;
    AppHostContext host;
    AppControlsContext *controls;
    AppPageMedia *page_media;
    int discarded;
    int discarded_scroll_x;
    int discarded_scroll_y;
    char discarded_url[APP_HOST_URL_MAX];
    char discarded_title[APP_HOST_TITLE_MAX];
    int used;
    int closing;
    HWND saved_focus;
    int address_editing;
    WCHAR address_text[APP_HOST_URL_MAX];
    DWORD address_start;
    DWORD address_end;
    int overflow_pointer;
    POINT overflow_pointer_point;
    int script_pointer_captured;
    POINT script_pointer_last;
    AppInputPointer page_pointer;
    HANDLE page_pointer_document;
    int page_pointer_scroll_x;
    int page_pointer_scroll_y;
    int refresh_pending;
    int refresh_form_reset;
    AppScriptContext *refresh_context;
    AppVisitSnapshot *visits;
    int visits_status;
    int visits_redraw_pending;
    int visits_reload_pending;
    unsigned long visits_generation;
    unsigned long visits_request_id;
    __int64 visits_before_id;
    char visits_query[APP_VISITS_QUERY_MAX];
    char visits_input[APP_VISITS_INPUT_MAX];
    int visits_search_error;
    AppDownloadSnapshot *downloads;
    int downloads_status;
    unsigned long downloads_request_id;
    unsigned long downloads_generation;
    __int64 downloads_before_id;
    int downloads_redraw_pending;
    char download_url[APP_HOST_URL_MAX];
    AppDownloadPrepare *download_prepare;
    int download_save_pending; /* 1: waiting for probe, 2: posted UI action. */
    unsigned long download_save_generation;
} AppTab;

#endif
