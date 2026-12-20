/*
 * app_file_picker.c - Self-contained D-Pad & touch modal file open/save dialog
 *
 * Works identically on WM5/WM6 Standard (no commdlg.dll), pure CE 5.0, WM6 Pro,
 * and Win32 desktop. Strictly C89 compatible; all MAX_PATH buffers live on the
 * heap to stay well within ARMV4I's 64 KiB thread stack.
 */
#include <windows.h>
#ifdef _WIN32_WCE
#include "positron_ce5_compat.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "app_file_picker.h"
#include "app_shell_compat.h"

#define APP_FP_CLASS      L"PositronBuiltinFilePicker"
#define IDC_APP_FP_PATH   4501
#define IDC_APP_FP_LIST   4502
#define IDC_APP_FP_NAME   4503
#define IDC_APP_FP_UP     4504
#define IDC_APP_FP_OK     IDOK
#define IDC_APP_FP_CANCEL IDCANCEL

typedef struct AppFilePickerState {
    HWND h_path;
    HWND h_list;
    HWND h_name;
    int save_mode;
    int chinese;
    int done;
    int accepted;
    WCHAR *out_path;
    size_t out_path_cap;
    WCHAR *out_title;
    size_t out_title_cap;
    WCHAR cur_dir[MAX_PATH];
    WCHAR scratch_pat[MAX_PATH];
    WCHAR scratch_item[MAX_PATH];
    WCHAR scratch_next[MAX_PATH];
    WIN32_FIND_DATAW find_data;
} AppFilePickerState;

static int app_fp_scale(int px, int dpi)
{
    return (px * dpi + 48) / 96;
}

int AppFilePicker_HasNativeCommDlg(void)
{
#ifdef _WIN32_WCE
    if (AppShell_IsSmartphone() || AppShell_IsForceCe5()) {
        return 0;
    }
    if (GetFileAttributesW(L"\\Windows\\commdlg.dll") == 0xFFFFFFFFUL) {
        return 0;
    }
    return 1;
#else
    return 1;
#endif
}

static void app_fp_copy_w(WCHAR *dst, size_t cap, const WCHAR *src)
{
    size_t len;

    if (dst == NULL || cap == 0) return;
    if (src == NULL) {
        dst[0] = L'\0';
        return;
    }
    len = wcslen(src);
    if (len >= cap) len = cap - 1;
    memcpy(dst, src, len * sizeof(WCHAR));
    dst[len] = L'\0';
}

static void app_fp_populate(AppFilePickerState *st)
{
    HANDLE hf;
    int is_root;
    int added;

    SendMessageW(st->h_list, LB_RESETCONTENT, 0, 0);
    SetWindowTextW(st->h_path, st->cur_dir);
    is_root = (wcscmp(st->cur_dir, L"\\") == 0);
    if (!is_root) {
        SendMessageW(st->h_list, LB_ADDSTRING, 0, (LPARAM) L"[..]");
    }
    _snwprintf(st->scratch_pat, MAX_PATH - 1, L"%s%s*",
            st->cur_dir, is_root ? L"" : L"\\");
    st->scratch_pat[MAX_PATH - 1] = L'\0';

    /* Pass 1: directories (bounded to avoid OOM on huge SD directories) */
    added = 0;
    hf = FindFirstFileW(st->scratch_pat, &st->find_data);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if ((st->find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                    wcscmp(st->find_data.cFileName, L".") != 0 &&
                    wcscmp(st->find_data.cFileName, L"..") != 0) {
                _snwprintf(st->scratch_item, MAX_PATH - 1, L"[%s]",
                        st->find_data.cFileName);
                st->scratch_item[MAX_PATH - 1] = L'\0';
                SendMessageW(st->h_list, LB_ADDSTRING, 0,
                        (LPARAM) st->scratch_item);
                if (++added >= 512) break;
            }
        } while (FindNextFileW(hf, &st->find_data));
        FindClose(hf);
    }

    /* Pass 2: regular files */
    hf = FindFirstFileW(st->scratch_pat, &st->find_data);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (!(st->find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                SendMessageW(st->h_list, LB_ADDSTRING, 0,
                        (LPARAM) st->find_data.cFileName);
                if (++added >= 1024) break;
            }
        } while (FindNextFileW(hf, &st->find_data));
        FindClose(hf);
    }

    if (SendMessageW(st->h_list, LB_GETCOUNT, 0, 0) > 0) {
        SendMessageW(st->h_list, LB_SETCURSEL, 0, 0);
    }
}

static void app_fp_go_up(AppFilePickerState *st)
{
    WCHAR *slash;

    if (wcscmp(st->cur_dir, L"\\") == 0) return;
    slash = wcsrchr(st->cur_dir, L'\\');
    if (slash == NULL || slash == st->cur_dir) {
        wcscpy(st->cur_dir, L"\\");
    } else {
        *slash = L'\0';
    }
    app_fp_populate(st);
}

static void app_fp_commit_save(AppFilePickerState *st)
{
    int is_root;
    size_t len;
    size_t i;

    st->scratch_item[0] = L'\0';
    if (st->h_name != NULL) {
        GetWindowTextW(st->h_name, st->scratch_item, MAX_PATH - 1);
        st->scratch_item[MAX_PATH - 1] = L'\0';
    }
    len = wcslen(st->scratch_item);
    if (len == 0) return;
    for (i = 0; i < len; i++) {
        if (st->scratch_item[i] == L'\\' || st->scratch_item[i] == L'/' ||
                st->scratch_item[i] == L':') {
            return;
        }
    }
    is_root = (wcscmp(st->cur_dir, L"\\") == 0);
    _snwprintf(st->scratch_next, MAX_PATH - 1, L"%s%s%s",
            st->cur_dir, is_root ? L"" : L"\\", st->scratch_item);
    st->scratch_next[MAX_PATH - 1] = L'\0';
    if (wcslen(st->scratch_next) >= st->out_path_cap) {
        return;
    }
    app_fp_copy_w(st->out_path, st->out_path_cap, st->scratch_next);
    if (st->out_title != NULL && st->out_title_cap > 0) {
        app_fp_copy_w(st->out_title, st->out_title_cap, st->scratch_item);
    }
    st->accepted = 1;
    st->done = 1;
}

static void app_fp_activate_selected(AppFilePickerState *st, int from_ok_button)
{
    int sel;
    size_t len;
    int is_root;

    if (st->save_mode && from_ok_button) {
        app_fp_commit_save(st);
        return;
    }
    sel = (int) SendMessageW(st->h_list, LB_GETCURSEL, 0, 0);
    if (sel < 0) {
        if (st->save_mode) app_fp_commit_save(st);
        return;
    }
    st->scratch_item[0] = L'\0';
    if (SendMessageW(st->h_list, LB_GETTEXTLEN, (WPARAM) sel, 0) >= MAX_PATH) {
        return;
    }
    SendMessageW(st->h_list, LB_GETTEXT, (WPARAM) sel,
            (LPARAM) st->scratch_item);
    len = wcslen(st->scratch_item);
    if (len == 0) return;
    if (wcscmp(st->scratch_item, L"[..]") == 0) {
        app_fp_go_up(st);
        return;
    }
    is_root = (wcscmp(st->cur_dir, L"\\") == 0);
    if (st->scratch_item[0] == L'[' && len > 2 &&
            st->scratch_item[len - 1] == L']') {
        st->scratch_item[len - 1] = L'\0';
        _snwprintf(st->scratch_next, MAX_PATH - 1, L"%s%s%s",
                st->cur_dir, is_root ? L"" : L"\\", st->scratch_item + 1);
        st->scratch_next[MAX_PATH - 1] = L'\0';
        app_fp_copy_w(st->cur_dir, MAX_PATH, st->scratch_next);
        app_fp_populate(st);
        return;
    }
    if (st->save_mode) {
        if (st->h_name != NULL) {
            SetWindowTextW(st->h_name, st->scratch_item);
        }
        return;
    }
    _snwprintf(st->scratch_next, MAX_PATH - 1, L"%s%s%s",
            st->cur_dir, is_root ? L"" : L"\\", st->scratch_item);
    st->scratch_next[MAX_PATH - 1] = L'\0';
    if (wcslen(st->scratch_next) >= st->out_path_cap) {
        return;
    }
    app_fp_copy_w(st->out_path, st->out_path_cap, st->scratch_next);
    if (st->out_title != NULL && st->out_title_cap > 0) {
        app_fp_copy_w(st->out_title, st->out_title_cap, st->scratch_item);
    }
    st->accepted = 1;
    st->done = 1;
}

static LRESULT CALLBACK app_fp_proc(HWND hwnd, UINT msg,
        WPARAM wparam, LPARAM lparam)
{
    AppFilePickerState *st = (AppFilePickerState *) GetWindowLong(hwnd,
            GWL_USERDATA);

    switch (msg) {
    case WM_COMMAND:
        if (st != NULL) {
            int id = LOWORD(wparam);
            int code = HIWORD(wparam);
            if (id == IDC_APP_FP_OK) {
                app_fp_activate_selected(st, 1);
                return 0;
            }
            if (id == IDC_APP_FP_LIST && code == LBN_DBLCLK) {
                app_fp_activate_selected(st, 0);
                return 0;
            }
            if (id == IDC_APP_FP_UP) {
                app_fp_go_up(st);
                return 0;
            }
            if (id == IDC_APP_FP_CANCEL) {
                st->done = 1;
                return 0;
            }
        }
        break;
    case WM_CLOSE:
        if (st != NULL) st->done = 1;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static int app_fp_run_modal(HWND owner, HINSTANCE instance,
        const WCHAR *title, int chinese, int save_mode,
        const WCHAR *initial_name,
        WCHAR *out_path, size_t out_path_cap,
        WCHAR *out_title, size_t out_title_cap)
{
    WNDCLASSW wc;
    AppFilePickerState *st;
    HWND dlg;
    HWND ctrls[6];
    int ctrl_count;
    HDC dc;
    LOGFONTW lf;
    HFONT hfont;
    RECT prc;
    RECT crc;
    int dpi;
    int sw;
    int sh;
    int w;
    int h;
    int x;
    int y;
    int i;
    int accepted;
    MSG msg;

    if (out_path == NULL || out_path_cap < 8) return 0;
    st = (AppFilePickerState *) calloc(1, sizeof(AppFilePickerState));
    if (st == NULL) return 0;
    st->save_mode = save_mode ? 1 : 0;
    st->chinese = chinese ? 1 : 0;
    st->out_path = out_path;
    st->out_path_cap = out_path_cap;
    st->out_title = out_title;
    st->out_title_cap = out_title_cap;
#ifdef _WIN32_WCE
    if (GetFileAttributesW(L"\\My Documents") != 0xFFFFFFFFUL) {
        wcscpy(st->cur_dir, L"\\My Documents");
    } else {
        wcscpy(st->cur_dir, L"\\");
    }
#else
    wcscpy(st->cur_dir, L"C:\\");
#endif

    dpi = 96;
    dc = GetDC(owner);
    if (dc != NULL) {
        dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(owner, dc);
    }
    if (dpi < 72) dpi = 96;
    sw = GetSystemMetrics(SM_CXSCREEN);
    sh = GetSystemMetrics(SM_CYSCREEN);
    w = app_fp_scale(232, dpi);
    h = app_fp_scale(236, dpi);
    if (sw > 40 && w > sw - 6) w = sw - 6;
    if (sh > 60 && h > sh - 28) h = sh - 28;
    x = 4;
    y = 16;
    if (owner != NULL && GetWindowRect(owner, &prc)) {
        x = prc.left + ((prc.right - prc.left) - w) / 2;
        y = prc.top + ((prc.bottom - prc.top) - h) / 2;
        if (x < 2) x = 2;
        if (y < 2) y = 2;
    }

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = app_fp_proc;
    wc.hInstance = instance;
    wc.hbrBackground = (HBRUSH) (COLOR_BTNFACE + 1);
    wc.lpszClassName = APP_FP_CLASS;
    RegisterClassW(&wc);

    dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, APP_FP_CLASS,
            title != NULL ? title :
            (save_mode ? (chinese ? L"\x4fdd\x5b58\x6587\x4ef6" : L"Save File") :
            (chinese ? L"\x9009\x62e9\x6587\x4ef6" : L"Select File")),
            WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
            x, y, w, h, owner, NULL, instance, NULL);
    if (dlg == NULL) {
        free(st);
        return 0;
    }
    SetWindowLong(dlg, GWL_USERDATA, (LONG) st);

    memset(&lf, 0, sizeof(lf));
    {
        int fpx = app_fp_scale(11, dpi);
        if (sw > 0 && sw <= 240 && fpx > 12) fpx = 12;
        lf.lfHeight = -fpx;
    }
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(lf.lfFaceName, L"Tahoma", LF_FACESIZE - 1);
    hfont = CreateFontIndirectW(&lf);

    GetClientRect(dlg, &crc);
    ctrl_count = 0;
    {
        int pad = 4;
        int cw = crc.right - pad * 2;
        int ch = crc.bottom - pad * 2;
        int row_h = (ch < 200) ? 20 : app_fp_scale(22, dpi);
        int extra_rows = save_mode ? 3 : 2;
        int list_h = ch - row_h * extra_rows - pad * (extra_rows);
        int bw = (cw - pad * 2) / 3;
        int btn_y;
        const WCHAR *ok_label;
        const WCHAR *cancel_label;

        if (list_h < 36) list_h = 36;
        ok_label = save_mode ?
                (chinese ? L"\x4fdd\x5b58" : L"Save") :
                (chinese ? L"\x786e\x5b9a" : L"OK");
        cancel_label = chinese ? L"\x53d6\x6d88" : L"Cancel";

        st->h_path = CreateWindowW(L"STATIC", L"",
                WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
                pad, pad, cw, row_h - 2, dlg, (HMENU) IDC_APP_FP_PATH,
                instance, NULL);
        st->h_list = CreateWindowW(L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | WS_TABSTOP |
                LBS_NOTIFY,
                pad, pad + row_h, cw, list_h, dlg, (HMENU) IDC_APP_FP_LIST,
                instance, NULL);
        ctrls[ctrl_count++] = st->h_path;
        ctrls[ctrl_count++] = st->h_list;

        btn_y = pad + row_h + list_h + pad;
        if (save_mode) {
            st->h_name = CreateWindowW(L"EDIT",
                    initial_name != NULL ? initial_name : L"",
                    WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP |
                    ES_AUTOHSCROLL,
                    pad, btn_y, cw, row_h, dlg, (HMENU) IDC_APP_FP_NAME,
                    instance, NULL);
            ctrls[ctrl_count++] = st->h_name;
            btn_y += row_h + pad;
        }
        ctrls[ctrl_count++] = CreateWindowW(L"BUTTON", L"..",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                pad, btn_y, bw, row_h, dlg, (HMENU) IDC_APP_FP_UP,
                instance, NULL);
        ctrls[ctrl_count++] = CreateWindowW(L"BUTTON", ok_label,
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                pad + bw + pad, btn_y, bw, row_h, dlg, (HMENU) IDC_APP_FP_OK,
                instance, NULL);
        ctrls[ctrl_count++] = CreateWindowW(L"BUTTON", cancel_label,
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                pad + (bw + pad) * 2, btn_y, cw - (bw + pad) * 2, row_h, dlg,
                (HMENU) IDC_APP_FP_CANCEL, instance, NULL);
    }
    if (hfont != NULL) {
        for (i = 0; i < ctrl_count; i++) {
            if (ctrls[i] != NULL) {
                SendMessageW(ctrls[i], WM_SETFONT, (WPARAM) hfont, FALSE);
            }
        }
    }
    app_fp_populate(st);
    SetFocus(save_mode && st->h_name != NULL ? st->h_name : st->h_list);

    if (owner != NULL) EnableWindow(owner, FALSE);
    while (!st->done && GetMessage(&msg, NULL, 0, 0)) {
        if (msg.message == WM_KEYDOWN) {
            if (msg.wParam == VK_RETURN) {
                if (st->save_mode && GetFocus() == st->h_name) {
                    app_fp_commit_save(st);
                } else {
                    app_fp_activate_selected(st, 0);
                }
                continue;
            }
            if (msg.wParam == VK_ESCAPE) {
                st->done = 1;
                continue;
            }
            if (msg.wParam == VK_BACK && GetFocus() != st->h_name) {
                app_fp_go_up(st);
                continue;
            }
        }
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }
    if (owner != NULL) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    accepted = st->accepted;
    DestroyWindow(dlg);
    if (hfont != NULL) DeleteObject(hfont);
    free(st);
    return accepted;
}

int AppFilePicker_OpenFile(HWND owner, HINSTANCE instance,
        const WCHAR *title, int chinese,
        WCHAR *out_path, size_t out_path_cap,
        WCHAR *out_title, size_t out_title_cap)
{
    return app_fp_run_modal(owner, instance, title, chinese, 0, NULL,
            out_path, out_path_cap, out_title, out_title_cap);
}

int AppFilePicker_SaveFile(HWND owner, HINSTANCE instance,
        const WCHAR *title, int chinese,
        WCHAR *in_out_path, size_t path_cap)
{
    WCHAR seed[MAX_PATH];

    if (in_out_path == NULL || path_cap < 8) return 0;
    app_fp_copy_w(seed, MAX_PATH, in_out_path);
    return app_fp_run_modal(owner, instance, title, chinese, 1, seed,
            in_out_path, path_cap, NULL, 0);
}
