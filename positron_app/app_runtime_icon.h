#ifndef APP_RUNTIME_ICON_H
#define APP_RUNTIME_ICON_H
#include <windows.h>
int AppRuntimeIcon_CreateFromMemory(const unsigned char *data,unsigned int len,
        const char *path,HICON *out_small,HICON *out_big);
void AppRuntimeIcon_Destroy(HICON *small_icon,HICON *big_icon);
#endif
