/* Bounded EXE-owned declarative native menu projection. */
#ifndef APP_RUNTIME_SOFTKEYS_H
#define APP_RUNTIME_SOFTKEYS_H
#include <windows.h>
typedef struct AppRuntimeSoftkeyItem {
    char id[33], label[33];
    int disabled, checked;
} AppRuntimeSoftkeyItem;
typedef struct AppRuntimeSoftkeys {
    int configured;
    struct {
        char label[33], action[33];
        int has_action, count;
        AppRuntimeSoftkeyItem items[8];
    } left;
    struct {
        char label[33];
        int count;
        AppRuntimeSoftkeyItem items[12];
    } right;
} AppRuntimeSoftkeys;
/* 1 success, 0 rejected; parse failure preserves output. Host calls Apply only
 * for an authorized standalone page. Passing NULL softkeys resets that page. */
typedef int (*AppRuntimeSoftkeysHostFn)(void *pw, const AppRuntimeSoftkeys *softkeys);
int AppRuntimeSoftkeys_ParseJson(const char *json, unsigned int bytes, AppRuntimeSoftkeys *out);
int AppRuntimeSoftkeys_Apply(const AppRuntimeSoftkeys *softkeys, HWND hwnd,
        HWND menu_bar, int is_ce5_cmdbar, int dpad_scroll_mode, HMENU *saved_left_popup);
int AppRuntimeSoftkeys_FindCommand(const AppRuntimeSoftkeys *softkeys, UINT cmd_id, char out_id[33]);
#endif
