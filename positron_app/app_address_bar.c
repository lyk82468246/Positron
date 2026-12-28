#include <windows.h>
#ifdef _WIN32_WCE
#include "positron_ce5_compat.h"
#endif
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "app_shell_compat.h"
#include "app_address_bar.h"
#include "app_debug.h"

#define APP_ADDRESS_VIEW_CLASS L"PositronAddressView"
#define APP_ADDRESS_TEXT_MAX 4097
#define APP_ADDRESS_BADGE_MAX 32
#define APP_ADDRESS_ANIMATION_TIMER 1
#define APP_ADDRESS_ANIMATION_MS 160

struct AppAddressBar {
    HWND edit;
    HWND view;
    HFONT font; /* borrowed stock/EDIT font */
    WCHAR url[APP_ADDRESS_TEXT_MAX];
    WCHAR title[APP_ADDRESS_TEXT_MAX];
    WCHAR badge[APP_ADDRESS_BADGE_MAX];
    int loading;
    int editing;
    int hidden;
    int sip_auto;
    int dpi;
    int text_width;
    int text_height;
    int badge_width;
    int badge_highlighted;
    int badge_command_id;
    DWORD started;
    HDC buffer_dc;
    HBITMAP buffer_bitmap;
    HBITMAP buffer_original;
    int buffer_width;
    int buffer_height;
    int last_drawn_valid;
    int last_drawn_loading;
    int last_drawn_offset;
    int last_drawn_fill;
};

static int app_address_fill(int width, DWORD elapsed)
{
    DWORD position;

    if (width <= 0) return 0;
    position = elapsed % 4000U;
    if (position >= 3600U) return 0;
    if (position >= 3200U) return width;
    return MulDiv(width, (int) position, 3200);
}

static int app_address_offset(int overflow, int dpi, DWORD elapsed)
{
    int speed;
    DWORD duration;
    DWORD position;

    if (overflow <= 0) return 0;
    speed = MulDiv(26, dpi, 96);
    if (speed < 1) speed = 1;
    duration = (DWORD) MulDiv(overflow, 1000, speed);
    if (duration < 1U) duration = 1U;
    position = elapsed % (duration * 2U + 2000U);
    if (position < 1000U) return 0;
    position -= 1000U;
    if (position < duration) return MulDiv(overflow, (int) position, (int) duration);
    position -= duration;
    if (position < 1000U) return overflow;
    position -= 1000U;
    return overflow - MulDiv(overflow, (int) position, (int) duration);
}

static void app_address_release_buffer(AppAddressBar *bar)
{
    if (bar->buffer_dc != NULL) {
        if (bar->buffer_original != NULL)
            SelectObject(bar->buffer_dc, bar->buffer_original);
        DeleteDC(bar->buffer_dc);
    }
    if (bar->buffer_bitmap != NULL) DeleteObject(bar->buffer_bitmap);
    bar->buffer_dc = NULL;
    bar->buffer_bitmap = NULL;
    bar->buffer_original = NULL;
    bar->buffer_width = 0;
    bar->buffer_height = 0;
}

static const WCHAR *app_address_text(AppAddressBar *bar)
{
    return !bar->loading && bar->title[0] ? bar->title : bar->url;
}

static void app_address_measure(AppAddressBar *bar)
{
    HDC dc;
    HFONT old_font;
    SIZE size;
    TEXTMETRIC metrics;
    const WCHAR *text;

    bar->text_width = 0;
    bar->text_height = 0;
    bar->badge_width = 0;
    dc = GetDC(bar->view);
    if (dc == NULL) return;
    old_font = (HFONT) SelectObject(dc, bar->font);
    text = app_address_text(bar);
    if (GetTextExtentPoint32W(dc, text, (int) wcslen(text), &size)) {
        bar->text_width = size.cx > 65535 ? 65535 : size.cx;
    }
    if (bar->badge[0] != L'\0' && GetTextExtentPoint32W(dc, bar->badge,
            (int) wcslen(bar->badge), &size)) {
        bar->badge_width = size.cx > 4096 ? 4096 : size.cx;
    }
    if (GetTextMetrics(dc, &metrics)) bar->text_height = metrics.tmHeight;
    SelectObject(dc, old_font);
    ReleaseDC(bar->view, dc);
}

static int app_address_badge_rect(const AppAddressBar *bar, const RECT *rect,
        RECT *out_rect)
{
    int pad_x;
    int margin;
    int pill_w;
    int min_text_w;

    if (bar == NULL || rect == NULL || out_rect == NULL ||
            bar->badge[0] == L'\0' || bar->badge_width <= 0) {
        return 0;
    }
    pad_x = MulDiv(4, bar->dpi, 96);
    if (pad_x < 2) pad_x = 2;
    margin = MulDiv(1, bar->dpi, 96);
    if (margin < 1) margin = 1;
    pill_w = bar->badge_width + pad_x * 2;
    min_text_w = MulDiv(48, bar->dpi, 96);
    if ((rect->right - rect->left) < pill_w + min_text_w) {
        return 0;
    }
    out_rect->right = rect->right - margin;
    out_rect->left = out_rect->right - pill_w;
    out_rect->top = rect->top + margin;
    out_rect->bottom = rect->bottom - margin;
    return out_rect->left < out_rect->right && out_rect->top < out_rect->bottom;
}

static void app_address_timer(AppAddressBar *bar)
{
    RECT rect;
    RECT badge_rect;
    int padding;
    int text_area;

    GetClientRect(bar->view, &rect);
    padding = MulDiv(2, bar->dpi, 96);
    if (padding < 1) padding = 1;
    text_area = rect.right - padding * 2;
    if (app_address_badge_rect(bar, &rect, &badge_rect)) {
        text_area = badge_rect.left - padding * 2;
    }
    if (!bar->hidden && !bar->editing && (bar->loading || bar->text_width > text_area)) {
        SetTimer(bar->view, APP_ADDRESS_ANIMATION_TIMER,
                APP_ADDRESS_ANIMATION_MS, NULL);
    } else {
        KillTimer(bar->view, APP_ADDRESS_ANIMATION_TIMER);
    }
}

static void app_address_changed(AppAddressBar *bar)
{
    bar->started = GetTickCount();
    bar->last_drawn_valid = 0;
    app_address_measure(bar);
    app_address_timer(bar);
    InvalidateRect(bar->view, NULL, FALSE);
}

static int app_address_luma(COLORREF color)
{
    return (299 * (int) GetRValue(color) +
            587 * (int) GetGValue(color) +
            114 * (int) GetBValue(color)) / 1000;
}

static int app_address_luma_diff(COLORREF a, COLORREF b)
{
    int diff;

    diff = app_address_luma(a) - app_address_luma(b);
    return diff < 0 ? -diff : diff;
}

/* Resolve readable system theme colors with contrast-checked fallbacks for
 * unusual or misconfigured WM6 OEM themes. */
static void app_address_resolve_colors(COLORREF sys_win_bg, COLORREF sys_win_fg,
        COLORREF sys_hl_bg, COLORREF sys_hl_fg,
        COLORREF *out_win_bg, COLORREF *out_win_fg, int *out_win_sys,
        COLORREF *out_hl_bg, COLORREF *out_hl_fg, int *out_hl_sys)
{
    COLORREF win_bg;
    COLORREF win_fg;
    COLORREF hl_bg;
    COLORREF hl_fg;
    int win_sys;
    int hl_sys;

    if (app_address_luma_diff(sys_win_bg, sys_win_fg) >= 80) {
        win_bg = sys_win_bg;
        win_fg = sys_win_fg;
        win_sys = 1;
    } else {
        win_bg = RGB(255, 255, 255);
        win_fg = RGB(0, 0, 0);
        win_sys = 0;
    }
    if (app_address_luma_diff(sys_hl_bg, sys_hl_fg) >= 80 &&
            app_address_luma_diff(sys_hl_bg, win_bg) >= 40) {
        hl_bg = sys_hl_bg;
        hl_fg = sys_hl_fg;
        hl_sys = 1;
    } else if (app_address_luma(win_bg) >= 128) {
        hl_bg = RGB(0, 64, 128);
        hl_fg = RGB(255, 255, 255);
        hl_sys = 0;
    } else {
        hl_bg = RGB(70, 130, 210);
        hl_fg = RGB(255, 255, 255);
        hl_sys = 0;
    }
    *out_win_bg = win_bg;
    *out_win_fg = win_fg;
    *out_win_sys = win_sys;
    *out_hl_bg = hl_bg;
    *out_hl_fg = hl_fg;
    *out_hl_sys = hl_sys;
}

static void app_address_fill_solid(HDC dc, const RECT *rect, COLORREF color,
        int sys_index, int use_sys_brush)
{
    HBRUSH brush;

    if (use_sys_brush) {
        brush = GetSysColorBrush(sys_index);
        if (brush != NULL) {
            FillRect(dc, rect, brush);
            return;
        }
    }
    brush = CreateSolidBrush(color);
    if (brush != NULL) {
        FillRect(dc, rect, brush);
        DeleteObject(brush);
        return;
    }
    FillRect(dc, rect, (HBRUSH) GetStockObject(
            app_address_luma(color) >= 128 ? WHITE_BRUSH : BLACK_BRUSH));
}

static void app_address_draw(AppAddressBar *bar, HDC dc, const RECT *rect)
{
    RECT clip;
    RECT filled;
    RECT badge_rect;
    int has_badge;
    HFONT old_font;
    const WCHAR *text;
    COLORREF win_bg;
    COLORREF win_fg;
    COLORREF hl_bg;
    COLORREF hl_fg;
    int win_sys;
    int hl_sys;
    int padding;
    int y;
    int offset;
    int fill_px;
    int saved;
    int text_right;
    DWORD elapsed;

    text = app_address_text(bar);
    padding = MulDiv(2, bar->dpi, 96);
    if (padding < 1) padding = 1;
    has_badge = app_address_badge_rect(bar, rect, &badge_rect);
    text_right = has_badge ? badge_rect.left : rect->right;
    clip = *rect;
    clip.left += padding;
    clip.right = text_right - padding;
    if (clip.right < clip.left) clip.right = clip.left;
    elapsed = GetTickCount() - bar->started;
    offset = bar->loading ? 0 : app_address_offset(
            bar->text_width - (clip.right - clip.left), bar->dpi, elapsed);
    fill_px = bar->loading ? app_address_fill(
            text_right - rect->left, elapsed) : 0;
    bar->last_drawn_valid = 1;
    bar->last_drawn_loading = bar->loading;
    bar->last_drawn_offset = offset;
    bar->last_drawn_fill = fill_px;
    app_address_resolve_colors(GetSysColor(COLOR_WINDOW),
            GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_HIGHLIGHTTEXT), &win_bg, &win_fg, &win_sys,
            &hl_bg, &hl_fg, &hl_sys);
    y = (rect->bottom - rect->top - bar->text_height) / 2 + rect->top;
    app_address_fill_solid(dc, rect, win_bg, COLOR_WINDOW, win_sys);
    old_font = (HFONT) SelectObject(dc, bar->font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, win_fg);
    ExtTextOutW(dc, padding - offset, y, ETO_CLIPPED, &clip,
            text, (UINT) wcslen(text), NULL);
    if (bar->loading) {
        filled = *rect;
        filled.right = rect->left + fill_px;
        if (filled.right > text_right) filled.right = text_right;
        if (filled.right > filled.left) {
            saved = SaveDC(dc);
            if (saved != 0) {
                app_address_fill_solid(dc, &filled, hl_bg, COLOR_HIGHLIGHT,
                        hl_sys);
                IntersectClipRect(dc, filled.left, filled.top,
                        filled.right, filled.bottom);
                SetTextColor(dc, hl_fg);
                ExtTextOutW(dc, padding, y, ETO_CLIPPED, &clip,
                        text, (UINT) wcslen(text), NULL);
                RestoreDC(dc, saved);
            }
        }
    }
    if (has_badge) {
        COLORREF badge_bg;
        COLORREF badge_fg;
        int badge_sys;
        int badge_sys_idx;
        int badge_x;
        RECT divider;

        if (bar->badge_highlighted) {
            badge_bg = hl_bg;
            badge_fg = hl_fg;
            badge_sys = hl_sys;
            badge_sys_idx = COLOR_HIGHLIGHT;
        } else {
            badge_bg = GetSysColor(COLOR_BTNFACE);
            badge_fg = GetSysColor(COLOR_BTNTEXT);
            if (app_address_luma_diff(badge_bg, badge_fg) >= 80) {
                badge_sys = 1;
                badge_sys_idx = COLOR_BTNFACE;
            } else {
                badge_bg = RGB(232, 232, 232);
                badge_fg = RGB(32, 32, 32);
                badge_sys = 0;
                badge_sys_idx = COLOR_BTNFACE;
            }
        }
        app_address_fill_solid(dc, &badge_rect, badge_bg, badge_sys_idx,
                badge_sys);
        divider = badge_rect;
        divider.right = divider.left + 1;
        app_address_fill_solid(dc, &divider, GetSysColor(COLOR_BTNSHADOW),
                COLOR_BTNSHADOW, 1);
        badge_x = badge_rect.left +
                ((badge_rect.right - badge_rect.left) - bar->badge_width) / 2;
        if (badge_x < badge_rect.left + 1) badge_x = badge_rect.left + 1;
        SetTextColor(dc, badge_fg);
        ExtTextOutW(dc, badge_x, y, ETO_CLIPPED, &badge_rect,
                bar->badge, (UINT) wcslen(bar->badge), NULL);
    }
    SelectObject(dc, old_font);
}

static void app_address_paint(AppAddressBar *bar, HWND hwnd)
{
    PAINTSTRUCT paint;
    RECT rect;
    HDC dc;
    int width;
    int height;

    dc = BeginPaint(hwnd, &paint);
    GetClientRect(hwnd, &rect);
    width = rect.right - rect.left;
    height = rect.bottom - rect.top;
    if (width > 0 && height > 0) {
        if (width != bar->buffer_width || height != bar->buffer_height) {
            app_address_release_buffer(bar);
            /* Keep this UI bitmap bounded, independent of document extent. */
            if (width <= 2048 && height <= 256) {
                bar->buffer_dc = CreateCompatibleDC(dc);
                bar->buffer_bitmap = CreateCompatibleBitmap(dc, width, height);
                if (bar->buffer_dc != NULL && bar->buffer_bitmap != NULL) {
                    bar->buffer_original = (HBITMAP) SelectObject(
                            bar->buffer_dc, bar->buffer_bitmap);
                    bar->buffer_width = width;
                    bar->buffer_height = height;
                } else {
                    app_address_release_buffer(bar);
                }
            }
        }
        if (bar->buffer_dc != NULL) {
            app_address_draw(bar, bar->buffer_dc, &rect);
            BitBlt(dc, 0, 0, width, height, bar->buffer_dc, 0, 0, SRCCOPY);
        } else {
            app_address_draw(bar, dc, &rect);
        }
    }
    EndPaint(hwnd, &paint);
}

static LRESULT CALLBACK app_address_view_proc(HWND hwnd, UINT message,
        WPARAM wparam, LPARAM lparam)
{
    AppAddressBar *bar;
    CREATESTRUCT *create;
    POINT point;
    RECT rect;

    bar = (AppAddressBar *) GetWindowLong(hwnd, GWL_USERDATA);
    if (message == WM_CREATE) {
        create = (CREATESTRUCT *) lparam;
        bar = (AppAddressBar *) create->lpCreateParams;
        SetWindowLong(hwnd, GWL_USERDATA, (LONG) bar);
        return 0;
    }
    if (bar == NULL) return DefWindowProc(hwnd, message, wparam, lparam);
    switch (message) {
    case WM_PAINT: app_address_paint(bar, hwnd); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:
        if (wparam == APP_ADDRESS_ANIMATION_TIMER && !bar->editing &&
                IsWindowVisible(hwnd)) {
            RECT badge_rect;
            int text_right;
            int padding;
            int offset;
            int fill_px;
            DWORD elapsed;

            GetClientRect(hwnd, &rect);
            padding = MulDiv(2, bar->dpi, 96);
            if (padding < 1) padding = 1;
            text_right = app_address_badge_rect(bar, &rect, &badge_rect) ?
                    badge_rect.left : rect.right;
            elapsed = GetTickCount() - bar->started;
            offset = bar->loading ? 0 : app_address_offset(
                    bar->text_width - ((text_right - rect.left) - padding * 2),
                    bar->dpi, elapsed);
            fill_px = bar->loading ? app_address_fill(
                    text_right - rect.left, elapsed) : 0;
            if (!bar->last_drawn_valid ||
                    bar->last_drawn_loading != bar->loading ||
                    bar->last_drawn_offset != offset ||
                    bar->last_drawn_fill != fill_px) {
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONDOWN: SetCapture(hwnd); return 0;
    case WM_LBUTTONUP:
        if (GetCapture() == hwnd) {
            RECT badge_rect;

            ReleaseCapture();
            point.x = (short) LOWORD(lparam);
            point.y = (short) HIWORD(lparam);
            GetClientRect(hwnd, &rect);
            if (bar->badge_command_id != 0 &&
                    app_address_badge_rect(bar, &rect, &badge_rect) &&
                    PtInRect(&badge_rect, point)) {
                PostMessage(GetParent(hwnd), WM_COMMAND,
                        MAKEWPARAM(bar->badge_command_id, 0), 0);
            } else if (PtInRect(&rect, point)) {
                AppAddressBar_BeginEdit(bar);
            }
        }
        return 0;
    case WM_CANCELMODE:
        if (GetCapture() == hwnd) ReleaseCapture();
        return 0;
    case WM_SYSCOLORCHANGE:
        bar->last_drawn_valid = 0;
        InvalidateRect(hwnd, NULL, TRUE);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, APP_ADDRESS_ANIMATION_TIMER);
        app_address_release_buffer(bar);
        bar->view = NULL;
        return 0;
    }
    return DefWindowProc(hwnd, message, wparam, lparam);
}

AppAddressBar *AppAddressBar_Create(HINSTANCE instance, HWND parent, int id)
{
    AppAddressBar *bar;
    WNDCLASS cls;

    memset(&cls, 0, sizeof(cls));
    cls.lpfnWndProc = app_address_view_proc;
    cls.hInstance = instance;
    cls.lpszClassName = APP_ADDRESS_VIEW_CLASS;
    if (!RegisterClass(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return NULL;
    bar = (AppAddressBar *) calloc(1, sizeof(*bar));
    if (bar == NULL) return NULL;
    bar->dpi = 96;
    bar->sip_auto = 1;
    bar->font = (HFONT) GetStockObject(SYSTEM_FONT);
    bar->edit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_BORDER |
            WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL, 0, 0, 1, 1,
            parent, (HMENU) id, instance, NULL);
    if (bar->edit != NULL) {
        SendMessage(bar->edit, WM_SETFONT, (WPARAM) bar->font, FALSE);
        bar->view = CreateWindowW(APP_ADDRESS_VIEW_CLASS, L"",
                WS_CHILD | WS_VISIBLE | WS_BORDER, 0, 0, 1, 1,
                parent, NULL, instance, bar);
    }
    if (bar->edit == NULL || bar->view == NULL) {
        AppAddressBar_Destroy(bar);
        return NULL;
    }
    app_address_changed(bar);
    return bar;
}

HWND AppAddressBar_Edit(AppAddressBar *bar)
{
    return bar == NULL ? NULL : bar->edit;
}

HWND AppAddressBar_View(AppAddressBar *bar)
{
    return bar == NULL ? NULL : bar->view;
}

void AppAddressBar_MoveAt(AppAddressBar *bar, int top, int width, int height,
        int dpi)
{
    if (bar == NULL) return;
    bar->dpi = dpi > 0 ? dpi : 96;
    bar->last_drawn_valid = 0;
    MoveWindow(bar->edit, 0, top, width, height, TRUE);
    MoveWindow(bar->view, 0, top, width, height, TRUE);
    app_address_changed(bar);
}

void AppAddressBar_Move(AppAddressBar *bar, int width, int height, int dpi)
{
    AppAddressBar_MoveAt(bar, 0, width, height, dpi);
}

static void app_address_copy(WCHAR *target, const WCHAR *text)
{
    size_t length;

    if (text == NULL) text = L"";
    length = wcslen(text);
    if (length >= APP_ADDRESS_TEXT_MAX) length = APP_ADDRESS_TEXT_MAX - 1U;
    /* Never split a UTF-16 surrogate pair at the capacity boundary. */
    if (length && text[length - 1U] >= 0xd800 && text[length - 1U] <= 0xdbff) --length;
    memcpy(target, text, length * sizeof(WCHAR));
    target[length] = L'\0';
}

void AppAddressBar_SetUrl(AppAddressBar *bar, const WCHAR *url)
{
    if (bar == NULL) return;
    if (url == NULL) url = L"";
    if (wcscmp(bar->url, url) == 0) return;
    app_address_copy(bar->url, url);
    /* Do not overwrite typing/selection/IME when a pending page commits. */
    if (!bar->editing) SetWindowTextW(bar->edit, bar->url);
    if (bar->loading || !bar->title[0]) app_address_changed(bar);
}

void AppAddressBar_SetTitle(AppAddressBar *bar, const WCHAR *title)
{
    if (bar == NULL) return;
    if (title == NULL) title = L"";
    if (wcscmp(bar->title, title) == 0) return;
    app_address_copy(bar->title, title);
    if (!bar->loading) app_address_changed(bar);
}

void AppAddressBar_SetLoading(AppAddressBar *bar, int loading)
{
    if (bar == NULL || bar->loading == (loading ? 1 : 0)) return;
    bar->loading = loading ? 1 : 0;
    app_address_changed(bar);
}

void AppAddressBar_SetBadge(AppAddressBar *bar, const WCHAR *badge,
        int highlighted, int command_id)
{
    size_t length;
    int hi;

    if (bar == NULL) return;
    if (badge == NULL) badge = L"";
    hi = highlighted ? 1 : 0;
    if (wcscmp(bar->badge, badge) == 0 && bar->badge_highlighted == hi &&
            bar->badge_command_id == command_id) {
        return;
    }
    length = wcslen(badge);
    if (length >= APP_ADDRESS_BADGE_MAX) length = APP_ADDRESS_BADGE_MAX - 1U;
    memcpy(bar->badge, badge, length * sizeof(WCHAR));
    bar->badge[length] = L'\0';
    bar->badge_highlighted = hi;
    bar->badge_command_id = command_id;
    app_address_changed(bar);
}

void AppAddressBar_BeginEdit(AppAddressBar *bar)
{
    if (bar == NULL || bar->hidden) return;
    if (!bar->editing) {
        bar->editing = 1;
        KillTimer(bar->view, APP_ADDRESS_ANIMATION_TIMER);
        SetWindowTextW(bar->edit, bar->url);
        ShowWindow(bar->edit, SW_SHOW);
        ShowWindow(bar->view, SW_HIDE);
    }
    SetFocus(bar->edit);
    SendMessage(bar->edit, EM_SETSEL, 0, -1);
    if (bar->sip_auto && IsWindowVisible(GetParent(bar->edit))) {
        AppShell_SipPreference(bar->edit, SIP_UP);
    }
}

void AppAddressBar_SetSipAuto(AppAddressBar *bar, int enabled)
{
    if (bar != NULL) {
        bar->sip_auto = enabled ? 1 : 0;
    }
}

int AppAddressBar_IsEditing(AppAddressBar *bar)
{
    return bar != NULL && bar->editing;
}

void AppAddressBar_EndEdit(AppAddressBar *bar)
{
    HWND parent;

    if (bar == NULL || !bar->editing) return;
    bar->editing = 0;
    SetWindowTextW(bar->edit, bar->url);
    ShowWindow(bar->view, bar->hidden ? SW_HIDE : SW_SHOW);
    ShowWindow(bar->edit, SW_HIDE);
    parent = GetParent(bar->edit);
    if (bar->sip_auto && parent != NULL && IsWindowVisible(parent)) {
        AppShell_SipPreference(parent, SIP_DOWN);
    }
    app_address_changed(bar);
}

void AppAddressBar_Destroy(AppAddressBar *bar)
{
    if (bar == NULL) return;
    /* A focused EDIT can synchronously send WM_KILLFOCUS during teardown. */
    bar->editing = 0;
    /* Parent teardown can already have destroyed both child HWNDs. */
    if (bar->view != NULL && IsWindow(bar->view)) DestroyWindow(bar->view);
    if (bar->edit != NULL && IsWindow(bar->edit)) DestroyWindow(bar->edit);
    app_address_release_buffer(bar);
    free(bar);
}

void AppAddressBar_SetVisible(AppAddressBar *bar,int visible)
{
    if(!bar) return;
    bar->hidden=!visible;
    if(bar->hidden) bar->editing=0;
    ShowWindow(bar->edit,visible && bar->editing ? SW_SHOW : SW_HIDE);
    ShowWindow(bar->view,visible && !bar->editing ? SW_SHOW : SW_HIDE);
    app_address_timer(bar);
}

#ifdef _DEBUG
int AppAddressBar_DebugCheck(HINSTANCE instance)
{
    AppAddressBar *bar;
    HWND parent;
    WCHAR text[128];
    int result;

    result = 1;
    parent = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 320, 100,
            NULL, NULL, instance, NULL);
    if (parent == NULL) goto done;
    bar = AppAddressBar_Create(instance, parent, 1);
    if (bar == NULL) { DestroyWindow(parent); goto done; }
    AppAddressBar_Move(bar, 240, 32, 128);
    AppAddressBar_SetUrl(bar, L"https://example.com/page");
    AppAddressBar_SetTitle(bar, L"A very long page title that must scroll without ever becoming a URL");
    GetWindowTextW(bar->edit, text, 128);
    if (wcscmp(text, L"https://example.com/page") || bar->text_width <= 236 ||
            app_address_offset(100, 96, 1000) != 0 ||
            app_address_offset(100, 96, 2500) <= 0 ||
            app_address_offset(0, 192, 2500) != 0 ||
            app_address_fill(240, 0) != 0 || app_address_fill(240, 1600) != 120 ||
            app_address_fill(240, 3200) != 240 || app_address_fill(240, 3600) != 0) goto release;
    SendMessage(bar->view, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(8, 8));
    SendMessage(bar->view, WM_LBUTTONUP, 0, MAKELPARAM(8, 8));
    if (!bar->editing) goto release;
    SetWindowTextW(bar->edit, L"https://example.com/typing");
    SendMessage(bar->edit, EM_SETSEL, 3, 7);
    AppAddressBar_SetLoading(bar, 1);
    AppAddressBar_SetUrl(bar, L"https://example.com/pending");
    GetWindowTextW(bar->edit, text, 128);
    SendMessage(bar->view, WM_TIMER, APP_ADDRESS_ANIMATION_TIMER, 0);
    if ((DWORD) SendMessage(bar->edit, EM_GETSEL, 0, 0) != MAKELONG(3, 7) ||
            wcscmp(text, L"https://example.com/typing") ||
            app_address_text(bar) != bar->url) goto release;
    AppAddressBar_EndEdit(bar);
    GetWindowTextW(bar->edit, text, 128);
    if (wcscmp(text, L"https://example.com/pending")) goto release;
    AppAddressBar_SetLoading(bar, 0);
    if (app_address_text(bar) != bar->title) goto release;
    AppAddressBar_SetTitle(bar, L"");
    if (app_address_text(bar) != bar->url) goto release;
    /* Verify system theme contrast fallback paths without altering OS colors. */
    {
        COLORREF wbg;
        COLORREF wfg;
        COLORREF hbg;
        COLORREF hfg;
        int wsys;
        int hsys;

        app_address_resolve_colors(RGB(255, 255, 255), RGB(0, 0, 0),
                RGB(0, 80, 180), RGB(255, 255, 255),
                &wbg, &wfg, &wsys, &hbg, &hfg, &hsys);
        if (!wsys || !hsys || hbg != RGB(0, 80, 180)) goto release;
        app_address_resolve_colors(RGB(240, 240, 240), RGB(230, 230, 230),
                RGB(250, 250, 250), RGB(245, 245, 245),
                &wbg, &wfg, &wsys, &hbg, &hfg, &hsys);
        if (wsys || hsys || wbg != RGB(255, 255, 255) ||
                wfg != RGB(0, 0, 0) || hbg != RGB(0, 64, 128) ||
                hfg != RGB(255, 255, 255)) goto release;
    }
    /* Real WM_PAINT exercises double-buffer ownership in the hidden fixture. */
    SendMessage(bar->view, WM_PAINT, 0, 0);
    AppAddressBar_Move(bar, 160, 30, 192);
    SendMessage(bar->view, WM_PAINT, 0, 0);
    result = 0;
release:
    AppAddressBar_Destroy(bar);
    DestroyWindow(parent);
done:
    AppDebug_Log(result == 0 ? "positron address-bar selftest OK\r\n" :
            "positron address-bar selftest FAILED\r\n");
    return result;
}
#endif
