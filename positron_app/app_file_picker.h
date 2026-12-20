/*
 * app_file_picker.h - Self-contained commdlg-free modal file open/save dialog
 *
 * Required on Windows Mobile 5/6 Standard (Smartphone) and stripped Windows CE
 * 5.0 ROMs where \Windows\commdlg.dll is absent and GetOpenFileNameW /
 * GetSaveFileNameW fail silently.
 *
 * Strictly C89 compatible. Zero large stack arrays.
 */
#ifndef POSITRON_APP_FILE_PICKER_H
#define POSITRON_APP_FILE_PICKER_H

#include <windows.h>

/* Returns 1 if native commdlg.dll dialogs should be used on this system. */
int AppFilePicker_HasNativeCommDlg(void);

/* Modal file open dialog (zero commdlg/aygshell dependency).
 * Returns 1 if a file was chosen, 0 if cancelled or failed. */
int AppFilePicker_OpenFile(HWND owner, HINSTANCE instance,
        const WCHAR *title, int chinese,
        WCHAR *out_path, size_t out_path_cap,
        WCHAR *out_title, size_t out_title_cap);

/* Modal file save dialog (zero commdlg/aygshell dependency).
 * in_out_path initially carries the suggested basename (or empty) and receives
 * the full chosen path on acceptance. Returns 1 if accepted, 0 if cancelled. */
int AppFilePicker_SaveFile(HWND owner, HINSTANCE instance,
        const WCHAR *title, int chinese,
        WCHAR *in_out_path, size_t path_cap);

#endif /* POSITRON_APP_FILE_PICKER_H */
