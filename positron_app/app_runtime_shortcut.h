#ifndef APP_RUNTIME_SHORTCUT_H
#define APP_RUNTIME_SHORTCUT_H
#include <windows.h>
/* Build <exe_dir>\icons\<id>.dll (creating icons\ when create_dir != 0). */
int AppRuntimeShortcut_IconDllPath(const char *id,int create_dir,WCHAR out_path[MAX_PATH]);
void AppRuntimeShortcut_RemoveIconDll(const char *id);
/* NULL directory selects CE Programs; desktop NULL is a harmless no-op.
 * When icon_resource_id > 0, appends ?<icon_file_or_exe>,-<icon_resource_id>. */
int AppRuntimeShortcut_Write(const WCHAR *name,const char *id,const WCHAR *directory,
        const WCHAR *icon_file,int icon_resource_id);
int AppRuntimeShortcut_RefreshIfOwned(const WCHAR *name,const char *id,const WCHAR *directory,
        const WCHAR *icon_file,int icon_resource_id);
int AppRuntimeShortcut_Remove(const WCHAR *name,const char *id,const WCHAR *directory);
#endif
