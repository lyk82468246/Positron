/*
 * positron_app/app_controls.h - private native page-control adapter.
 *
 * The Core document remains the owner of form values, options and geometry.
 * This module projects text-like controls into WM6 EDIT children, SELECT
 * controls into WM6 COMBOBOX/LISTBOX children, and checkbox/radio controls
 * into WM6 BUTTON children. Core-painted buttons use the same document/event
 * hit path; Browser owns click/submit/reset event transactions, Core owns
 * validation, successful-control and reset state, and the shell owns GET
 * navigation scheduling.
 */

#ifndef POSITRON_APP_CONTROLS_H
#define POSITRON_APP_CONTROLS_H

#include <windows.h>

#include "positron_core.h"
#include "app_script.h"

typedef struct AppControlsContext AppControlsContext;
typedef void (*AppControlsChangedFn)(void *pw);
typedef void (*AppControlsSubmitFn)(void *pw, int document_x,
        int document_y, int validation_valid);
typedef void (*AppControlsImplicitSubmitFn)(void *pw,
        unsigned int text_index);
typedef int (*AppControlsFocusMoveFn)(void *pw, int direction);
typedef void (*AppControlsFocusedPointFn)(void *pw, int document_x,
        int document_y);

AppControlsContext *AppControls_Create(HWND parent, HINSTANCE instance,
        void *pw, AppControlsChangedFn changed,
        AppControlsSubmitFn submit,
        AppControlsImplicitSubmitFn implicit_submit);
void AppControls_Destroy(AppControlsContext *context);
void AppControls_ClearPage(AppControlsContext *context);
int AppControls_Rebuild(AppControlsContext *context, HANDLE document,
        AppScriptContext *script, int scroll_x, int scroll_y);
int AppControls_Reconcile(AppControlsContext *context, HANDLE document,
        AppScriptContext *script, int scroll_x, int scroll_y);
int AppControls_ReconcileAfterFormReset(AppControlsContext *context,
        HANDLE document, AppScriptContext *script, int scroll_x,
        int scroll_y);
void AppControls_PrepareReconcile(AppControlsContext *context);
void AppControls_Reposition(AppControlsContext *context, HANDLE document,
        int scroll_x, int scroll_y);
/* Move existing native children for a viewport scroll without synchronizing
 * their Core state. State reconciliation belongs to layout/mutation paths. */
void AppControls_PrepareForScroll(AppControlsContext *context);
void AppControls_RepositionForScroll(AppControlsContext *context,
        HANDLE document, int scroll_x, int scroll_y);
void AppControls_FlushScrollPaints(AppControlsContext *context);
int AppControls_HandleCommand(AppControlsContext *context, WPARAM wparam,
        LPARAM lparam);
int AppControls_GetContentEditableSelection(AppControlsContext *context,
        AppScriptContext *script, const char *element_id, int *out_start,
        int *out_end, int *out_direction);
int AppControls_SetContentEditableSelection(AppControlsContext *context,
        AppScriptContext *script, const char *element_id, int start, int end,
        int direction);
int AppControls_HandleButtonPointer(AppControlsContext *context,
        int document_x, int document_y);
int AppControls_HandleTogglePointer(AppControlsContext *context,
        int document_x, int document_y);
int AppControls_HandleButtonKey(AppControlsContext *context, UINT message,
        WPARAM key, LPARAM flags);
void AppControls_ClearButtonFocus(AppControlsContext *context);
void AppControls_SetSipAuto(AppControlsContext *context, int enabled);
void AppControls_SetFocusCallbacks(AppControlsContext *context,
        AppControlsFocusMoveFn focus_move,
        AppControlsFocusedPointFn focused_point);
/* Returns 1 if the most recent change notification requires a page relayout. */
int AppControls_LastChangeNeedsRelayout(const AppControlsContext *context);
/* Focus the native EDIT/SELECT/toggle that owns the Core validation point. */
int AppControls_FocusFormControlAt(AppControlsContext *context,
        int control_kind, int document_x, int document_y);

#ifdef _DEBUG
/* Actual native class dispatch/paint, not just HWND or window-caption checks. */
int AppControls_DebugCheckNativeDispatch(AppControlsContext *context);
#endif

#endif /* POSITRON_APP_CONTROLS_H */
