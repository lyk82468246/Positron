#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "app_i18n.h"
#include "resource.h"

#define APP_I18N_PAGE_MAX 32768UL

typedef LANGID (WINAPI *AppGetLangProc)(void);

typedef struct AppTextResourcePair {
    UINT english_id;
    UINT chinese_id;
} AppTextResourcePair;

static HINSTANCE g_i18n_instance = NULL;
static AppLanguage g_i18n_language = APP_LANGUAGE_EN_US;

static const AppTextResourcePair g_text_resources[APP_TEXT_COUNT] = {
    { IDS_APP_BACK_EN, IDS_APP_BACK_ZH },
    { IDS_APP_MENU_EN, IDS_APP_MENU_ZH },
    { IDS_APP_FORWARD_EN, IDS_APP_FORWARD_ZH },
    { IDS_APP_HOME_EN, IDS_APP_HOME_ZH },
    { IDS_APP_ADDRESS_EN, IDS_APP_ADDRESS_ZH },
    { IDS_APP_REFRESH_EN, IDS_APP_REFRESH_ZH },
    { IDS_APP_EXIT_EN, IDS_APP_EXIT_ZH },
    { IDS_STATUS_OFFLINE_EN, IDS_STATUS_OFFLINE_ZH },
    { IDS_STATUS_HISTORY_EN, IDS_STATUS_HISTORY_ZH },
    { IDS_STATUS_READY_WELCOME_EN, IDS_STATUS_READY_WELCOME_ZH },
    { IDS_STATUS_READY_CONTROLS_EN, IDS_STATUS_READY_CONTROLS_ZH },
    { IDS_STATUS_ADDRESS_INVALID_EN, IDS_STATUS_ADDRESS_INVALID_ZH },
    { IDS_STATUS_NO_BACK_EN, IDS_STATUS_NO_BACK_ZH },
    { IDS_STATUS_NO_FORWARD_EN, IDS_STATUS_NO_FORWARD_ZH },
    { IDS_STATUS_LAYOUT_EN, IDS_STATUS_LAYOUT_ZH },
    { IDS_STATUS_ADDRESS_CANCELLED_EN, IDS_STATUS_ADDRESS_CANCELLED_ZH },
    { IDS_STATUS_LOADING_EN, IDS_STATUS_LOADING_ZH },
    { IDS_STATUS_READY_REMOTE_EN, IDS_STATUS_READY_REMOTE_ZH },
    { IDS_STATUS_NETWORK_EN, IDS_STATUS_NETWORK_ZH },
    { IDS_STATUS_FORM_INVALID_EN, IDS_STATUS_FORM_INVALID_ZH },
    { IDS_STATUS_FORM_UNSUPPORTED_EN, IDS_STATUS_FORM_UNSUPPORTED_ZH },
    { IDS_STATUS_FORM_FAILED_EN, IDS_STATUS_FORM_FAILED_ZH },
    { IDS_STATUS_FILE_FAILED_EN, IDS_STATUS_FILE_FAILED_ZH },
    { IDS_FILE_PICKER_TITLE_EN, IDS_FILE_PICKER_TITLE_ZH },
    { IDS_ERROR_CORE_INIT_EN, IDS_ERROR_CORE_INIT_ZH },
    { IDS_ERROR_HISTORY_INIT_EN, IDS_ERROR_HISTORY_INIT_ZH },
    { IDS_ERROR_CLASS_REGISTER_EN, IDS_ERROR_CLASS_REGISTER_ZH },
    { IDS_ERROR_WINDOW_CREATE_EN, IDS_ERROR_WINDOW_CREATE_ZH },
    { IDS_STATUS_READY_INTERNAL_EN, IDS_STATUS_READY_INTERNAL_ZH },
    { IDS_LOADING_REQUEST_EN, IDS_LOADING_REQUEST_ZH },
    { IDS_LOADING_RECEIVE_EN, IDS_LOADING_RECEIVE_ZH },
    { IDS_LOADING_PARSE_EN, IDS_LOADING_PARSE_ZH },
    { IDS_LOADING_SCRIPT_FETCH_EN, IDS_LOADING_SCRIPT_FETCH_ZH },
    { IDS_LOADING_SCRIPT_EXECUTE_EN, IDS_LOADING_SCRIPT_EXECUTE_ZH },
    { IDS_LOADING_STYLE_EN, IDS_LOADING_STYLE_ZH },
    { IDS_LOADING_IMAGES_EN, IDS_LOADING_IMAGES_ZH },
    { IDS_LOADING_LAYOUT_EN, IDS_LOADING_LAYOUT_ZH },
    { IDS_LOADING_PAINT_EN, IDS_LOADING_PAINT_ZH },
    { IDS_LOADING_DNS_EN, IDS_LOADING_DNS_ZH },
    { IDS_LOADING_CONNECT_EN, IDS_LOADING_CONNECT_ZH },
    { IDS_LOADING_TLS_EN, IDS_LOADING_TLS_ZH },
    { IDS_LOADING_SEND_EN, IDS_LOADING_SEND_ZH },
    { IDS_LOADING_WAIT_EN, IDS_LOADING_WAIT_ZH },
    { IDS_LOADING_HEADERS_EN, IDS_LOADING_HEADERS_ZH },
    { IDS_LOADING_REDIRECT_EN, IDS_LOADING_REDIRECT_ZH },
    { IDS_APP_TITLE_EN, IDS_APP_TITLE_ZH },
    { IDS_APP_TABS_EN, IDS_APP_TABS_ZH },
    { IDS_APP_NEW_TAB_EN, IDS_APP_NEW_TAB_ZH },
    { IDS_APP_CLOSE_TAB_EN, IDS_APP_CLOSE_TAB_ZH },
    { IDS_STATUS_TAB_LIMIT_EN, IDS_STATUS_TAB_LIMIT_ZH },
    { IDS_STATUS_TAB_FAILED_EN, IDS_STATUS_TAB_FAILED_ZH },
    { IDS_STATUS_STORAGE_UNAVAILABLE_EN, IDS_STATUS_STORAGE_UNAVAILABLE_ZH },
    { IDS_APP_VISITS_LATEST_EN, IDS_APP_VISITS_LATEST_ZH },
    { IDS_APP_VISITS_OLDER_EN, IDS_APP_VISITS_OLDER_ZH },
    { IDS_APP_VISITS_CLEAR_EN, IDS_APP_VISITS_CLEAR_ZH },
    { IDS_ERROR_VISITS_CLEAR_CONFIRM_EN, IDS_ERROR_VISITS_CLEAR_CONFIRM_ZH },
    { IDS_RUNTIME_CONFIRM_EN, IDS_RUNTIME_CONFIRM_ZH },
    { IDS_RUNTIME_FAILED_EN, IDS_RUNTIME_FAILED_ZH },
    { IDS_RUNTIME_SQL_UNAVAILABLE_EN, IDS_RUNTIME_SQL_UNAVAILABLE_ZH },
    { IDS_RUNTIME_SQL_CONFIRM_EN, IDS_RUNTIME_SQL_CONFIRM_ZH },
    { IDS_INSTALL_CONFIRM_EN, IDS_INSTALL_CONFIRM_ZH },
    { IDS_INSTALL_SQL_CONFIRM_EN, IDS_INSTALL_SQL_CONFIRM_ZH },
    { IDS_INSTALL_RECOVER_EN, IDS_INSTALL_RECOVER_ZH },
    { IDS_INSTALL_SQL_RECOVER_EN, IDS_INSTALL_SQL_RECOVER_ZH },
    { IDS_UPDATE_CONFIRM_EN, IDS_UPDATE_CONFIRM_ZH },
    { IDS_UPDATE_SQL_CONFIRM_EN, IDS_UPDATE_SQL_CONFIRM_ZH },
    { IDS_INSTALL_FAILED_EN, IDS_INSTALL_FAILED_ZH },
    { IDS_UNINSTALL_CONFIRM_EN, IDS_UNINSTALL_CONFIRM_ZH },
    { IDS_UNINSTALL_BUSY_EN, IDS_UNINSTALL_BUSY_ZH },
    { IDS_UNINSTALL_UNKNOWN_EN, IDS_UNINSTALL_UNKNOWN_ZH },
    { IDS_UNINSTALL_FAILED_EN, IDS_UNINSTALL_FAILED_ZH },
    { IDS_RESTORE_CONFIRM_EN, IDS_RESTORE_CONFIRM_ZH },
    { IDS_RECLAIM_CONFIRM_EN, IDS_RECLAIM_CONFIRM_ZH },
    { IDS_RECLAIM_DONE_EN, IDS_RECLAIM_DONE_ZH },
    { IDS_RECLAIM_NONE_EN, IDS_RECLAIM_NONE_ZH },
    { IDS_RECLAIM_PARTIAL_EN, IDS_RECLAIM_PARTIAL_ZH },
    { IDS_RECLAIM_BUSY_EN, IDS_RECLAIM_BUSY_ZH },
    { IDS_RECLAIM_FAILED_EN, IDS_RECLAIM_FAILED_ZH },
    { IDS_APP_STOP_EN, IDS_APP_STOP_ZH },
    { IDS_STATUS_APP_BUSY_EN, IDS_STATUS_APP_BUSY_ZH },
    { IDS_FILE_FILTER_ALL_EN, IDS_FILE_FILTER_ALL_ZH },
    { IDS_NOTICE_HTTP_ERROR_EN, IDS_NOTICE_HTTP_ERROR_ZH },
    { IDS_NOTICE_NETWORK_ERROR_EN, IDS_NOTICE_NETWORK_ERROR_ZH },
    { IDS_DPAD_BADGE_FOCUS_EN, IDS_DPAD_BADGE_FOCUS_ZH },
    { IDS_DPAD_BADGE_SCROLL_EN, IDS_DPAD_BADGE_SCROLL_ZH },
    { IDS_DPAD_MENU_FOCUS_EN, IDS_DPAD_MENU_FOCUS_ZH },
    { IDS_DPAD_MENU_SCROLL_EN, IDS_DPAD_MENU_SCROLL_ZH },
    { IDS_STATUS_DPAD_FOCUS_EN, IDS_STATUS_DPAD_FOCUS_ZH },
    { IDS_STATUS_DPAD_SCROLL_EN, IDS_STATUS_DPAD_SCROLL_ZH },
    { IDS_STATUS_BACK_EXIT_EN, IDS_STATUS_BACK_EXIT_ZH },
    { IDS_RUNTIME_V2_CONFIRM_EN, IDS_RUNTIME_V2_CONFIRM_ZH },
    { IDS_INSTALL_V2_CONFIRM_EN, IDS_INSTALL_V2_CONFIRM_ZH },
    { IDS_INSTALL_V2_RECOVER_EN, IDS_INSTALL_V2_RECOVER_ZH },
    { IDS_UPDATE_V2_CONFIRM_EN, IDS_UPDATE_V2_CONFIRM_ZH },
    { IDS_CAPABILITY_SQL_EN, IDS_CAPABILITY_SQL_ZH },
    { IDS_CAPABILITY_HTTP_EN, IDS_CAPABILITY_HTTP_ZH },
    { IDS_CAPABILITY_CLIPBOARD_EN, IDS_CAPABILITY_CLIPBOARD_ZH },
    { IDS_CAPABILITY_SOFTKEYS_EN, IDS_CAPABILITY_SOFTKEYS_ZH },
    { IDS_LAUNCH_STANDALONE_EN, IDS_LAUNCH_STANDALONE_ZH },
    { IDS_CAPABILITY_MEDIA_EN, IDS_CAPABILITY_MEDIA_ZH }
};

static LANGID app_call_language_proc(HMODULE module, LPCTSTR name)
{
    AppGetLangProc proc;

    if (module == NULL || name == NULL) {
        return 0;
    }
    proc = (AppGetLangProc) GetProcAddress(module, name);
    return (proc == NULL) ? 0 : proc();
}

static LANGID app_detect_language(void)
{
    HMODULE core;
    LANGID language;

    core = GetModuleHandle(TEXT("coredll.dll"));
    language = app_call_language_proc(core,
            TEXT("GetUserDefaultUILanguage"));
    if (language != 0) {
        return language;
    }
    language = app_call_language_proc(core,
            TEXT("GetSystemDefaultUILanguage"));
    if (language != 0) {
        return language;
    }
    language = app_call_language_proc(core, TEXT("GetUserDefaultLangID"));
    if (language != 0) {
        return language;
    }
    return app_call_language_proc(core, TEXT("GetSystemDefaultLangID"));
}

static AppLanguage app_language_from_langid(LANGID language)
{
    WORD primary;
    WORD sublanguage;

    primary = PRIMARYLANGID(language);
    sublanguage = SUBLANGID(language);
    if (primary == LANG_CHINESE &&
            (sublanguage == SUBLANG_CHINESE_SIMPLIFIED ||
             sublanguage == SUBLANG_CHINESE_SINGAPORE)) {
        return APP_LANGUAGE_ZH_CN;
    }
    return APP_LANGUAGE_EN_US;
}

static int app_resource_exists(UINT resource_id, LPCTSTR resource_type)
{
    if (g_i18n_instance == NULL || resource_id == 0) {
        return 0;
    }
    return FindResource(g_i18n_instance, MAKEINTRESOURCE(resource_id),
            resource_type) != NULL;
}

static UINT app_select_rcdata(UINT english_id, UINT chinese_id)
{
    if (g_i18n_language == APP_LANGUAGE_ZH_CN &&
            app_resource_exists(chinese_id, RT_RCDATA)) {
        return chinese_id;
    }
    if (app_resource_exists(english_id, RT_RCDATA)) {
        return english_id;
    }
    return 0;
}

int AppI18n_Init(HINSTANCE instance)
{
    LANGID language;

    if (instance == NULL) {
        return 1;
    }
    g_i18n_instance = instance;
    language = app_detect_language();
    g_i18n_language = app_language_from_langid(language);
    return 0;
}

AppLanguage AppI18n_CurrentLanguage(void)
{
    return g_i18n_language;
}

int AppI18n_SelectLanguage(AppLanguage language)
{
    if (g_i18n_instance == NULL || (language != APP_LANGUAGE_EN_US &&
            language != APP_LANGUAGE_ZH_CN)) return 1;
    g_i18n_language = language;
    return 0;
}

UINT AppI18n_MenuBarResource(void)
{
    return app_select_rcdata(IDR_APP_MENUBAR_EN, IDR_APP_MENUBAR_ZH);
}

static int app_load_string_resource(UINT resource_id, WCHAR *buffer,
        int capacity)
{
    int length;

    if (g_i18n_instance == NULL || resource_id == 0 || buffer == NULL ||
            capacity <= 1) {
        return 0;
    }
    buffer[0] = L'\0';
    length = LoadStringW(g_i18n_instance, resource_id, buffer, capacity);
    if (length <= 0 || length >= capacity) {
        buffer[capacity - 1] = L'\0';
        return 0;
    }
    buffer[length] = L'\0';
    return length;
}

int AppI18n_LoadString(AppTextId text_id, WCHAR *buffer, int capacity)
{
    const AppTextResourcePair *resources;
    UINT resource_id;
    int length;

    if (text_id < 0 || text_id >= APP_TEXT_COUNT || buffer == NULL ||
            capacity <= 1) {
        return 0;
    }
    resources = &g_text_resources[(int) text_id];
    resource_id = (g_i18n_language == APP_LANGUAGE_ZH_CN) ?
            resources->chinese_id : resources->english_id;
    length = app_load_string_resource(resource_id, buffer, capacity);
    if (length == 0 && resource_id != resources->english_id) {
        length = app_load_string_resource(resources->english_id, buffer,
                capacity);
    }
    return length;
}

static UINT app_page_resource(int page_kind, AppLanguage language)
{
    UINT english_id;
    UINT chinese_id;

    english_id = 0;
    chinese_id = 0;
    if (page_kind == APP_I18N_PAGE_WELCOME) {
        english_id = IDR_APP_WELCOME_EN;
        chinese_id = IDR_APP_WELCOME_ZH;
    } else if (page_kind == APP_I18N_PAGE_CONTROLS) {
        english_id = IDR_APP_CONTROLS_EN;
        chinese_id = IDR_APP_CONTROLS_ZH;
    } else if (page_kind == APP_I18N_PAGE_ABOUT) {
        english_id = IDR_APP_ABOUT_EN;
        chinese_id = IDR_APP_ABOUT_ZH;
    } else if (page_kind == APP_I18N_PAGE_NEWTAB) {
        english_id = IDR_APP_NEWTAB_EN;
        chinese_id = IDR_APP_NEWTAB_ZH;
    } else if (page_kind == APP_I18N_PAGE_HISTORY) {
        english_id = IDR_APP_HISTORY_EN;
        chinese_id = IDR_APP_HISTORY_ZH;
    } else if (page_kind == APP_I18N_PAGE_DOWNLOADS) {
        english_id = IDR_APP_DOWNLOADS_EN;
        chinese_id = IDR_APP_DOWNLOADS_ZH;
    } else if (page_kind == APP_I18N_PAGE_SETTINGS) {
        english_id = IDR_APP_SETTINGS_EN;
        chinese_id = IDR_APP_SETTINGS_ZH;
    } else if (page_kind == APP_I18N_PAGE_APPS) {
        english_id = IDR_APP_APPS_EN;
        chinese_id = IDR_APP_APPS_ZH;
    }
    if (english_id == 0 || chinese_id == 0) {
        return 0;
    }
    if (language == APP_LANGUAGE_ZH_CN &&
            app_resource_exists(chinese_id, RT_RCDATA)) {
        return chinese_id;
    }
    if (app_resource_exists(english_id, RT_RCDATA)) {
        return english_id;
    }
    return 0;
}

int AppI18n_LoadPage(int page_kind, char **out_bytes,
        unsigned int *out_length)
{
    HRSRC resource;
    HGLOBAL loaded;
    const void *source;
    DWORD size;
    UINT resource_id;
    char *bytes;

    if (out_bytes == NULL || out_length == NULL ||
            g_i18n_instance == NULL) {
        return 1;
    }
    *out_bytes = NULL;
    *out_length = 0;
    resource_id = app_page_resource(page_kind, g_i18n_language);
    if (resource_id == 0) {
        return 1;
    }
    resource = FindResource(g_i18n_instance, MAKEINTRESOURCE(resource_id),
            RT_RCDATA);
    if (resource == NULL) {
        return 1;
    }
    size = SizeofResource(g_i18n_instance, resource);
    if (size == 0 || size > APP_I18N_PAGE_MAX) {
        return 1;
    }
    loaded = LoadResource(g_i18n_instance, resource);
    source = (loaded == NULL) ? NULL : LockResource(loaded);
    if (source == NULL) {
        return 1;
    }
    bytes = (char *) malloc((size_t) size + 1U);
    if (bytes == NULL) {
        return 1;
    }
    memcpy(bytes, source, (size_t) size);
    bytes[size] = '\0';
    *out_bytes = bytes;
    *out_length = (unsigned int) size;
    return 0;
}

void AppI18n_FreePage(char *bytes)
{
    if (bytes != NULL) {
        free(bytes);
    }
}
