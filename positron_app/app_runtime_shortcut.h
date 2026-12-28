#ifndef APP_RUNTIME_SHORTCUT_H
#define APP_RUNTIME_SHORTCUT_H
#include <windows.h>
/* NULL directory selects CE Programs; desktop NULL is a harmless no-op. */
int AppRuntimeShortcut_Write(const WCHAR *name,const char *id,const WCHAR *directory);
int AppRuntimeShortcut_Remove(const WCHAR *name,const char *id,const WCHAR *directory);
#endif
