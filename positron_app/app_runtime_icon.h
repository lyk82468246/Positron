#ifndef APP_RUNTIME_ICON_H
#define APP_RUNTIME_ICON_H
#include <windows.h>
#define APP_RUNTIME_ICON_RES_ID 101
int AppRuntimeIcon_CreateFromMemory(const unsigned char *data,unsigned int len,
        const char *path,HICON *out_small,HICON *out_big);
int AppRuntimeIcon_WriteResourceDll(const unsigned char *data,unsigned int len,
        const char *path,const WCHAR *dll_path);
void AppRuntimeIcon_Destroy(HICON *small_icon,HICON *big_icon);
#endif
