#include <windows.h>
#ifdef _WIN32_WCE
#include <shlobj.h>
#endif
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "app_runtime_shortcut.h"
#include "positron_runtime.h"

static int shortcut_path(const WCHAR *name,const char *id,const WCHAR *directory,WCHAR path[MAX_PATH])
{
    WCHAR safe[100],wide_id[64];
#ifdef _WIN32_WCE
    WCHAR programs[MAX_PATH];
#endif
    char normalized[64];
    unsigned int n;
    if(!id || PRuntime_NormalizeId(id,(unsigned int)strlen(id),normalized,sizeof(normalized))!=PRUNTIME_OK ||
            strcmp(normalized,id) || !MultiByteToWideChar(CP_UTF8,0,id,-1,wide_id,64)) return 1;
    if(!directory) {
#ifdef _WIN32_WCE
        programs[0]=0;
        if(SHGetSpecialFolderPath(NULL,programs,CSIDL_PROGRAMS,TRUE) && programs[0]) directory=programs;
        else directory=L"\\Windows\\Start Menu\\Programs";
#else
        return 2;
#endif
    }
    if(!name || !name[0]) name=wide_id;
    for(n=0;n<90 && name[n];++n) {
        safe[n]=name[n];
        if(safe[n]<32 || wcschr(L"\\/:*?\"<>|",safe[n])) safe[n]=L'_';
    }
    while(n && (safe[n-1]==L'.' || safe[n-1]==L' ' ||
            (safe[n-1]>=0xd800 && safe[n-1]<=0xdbff))) --n;
    safe[n]=0;
    if(!n || wcslen(directory)+n+6>=MAX_PATH) return 1;
    wcscpy(path,directory); wcscat(path,L"\\"); wcscat(path,safe); wcscat(path,L".lnk");
    return 0;
}

static int shortcut_owned(const WCHAR *path,const char *id)
{
    HANDLE file;
    char buffer[2100],suffix[80];
    DWORD length,high,got;
    int n;
    file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(file==INVALID_HANDLE_VALUE) return 0;
    high=0; got=0; length=GetFileSize(file,&high);
    n=_snprintf(suffix,sizeof(suffix)," --app %s",id);
    if(high || length>=sizeof(buffer) || n<1 || length<(DWORD)n ||
            !ReadFile(file,buffer,length,&got,NULL) || got!=length) {
        CloseHandle(file); return 0;
    }
    CloseHandle(file);
    return !memcmp(buffer+length-n,suffix,n);
}

int AppRuntimeShortcut_Write(const WCHAR *name,const char *id,const WCHAR *directory)
{
    WCHAR path[MAX_PATH],exe[MAX_PATH],wide_id[64],command[640];
    char utf8[2048],link[2100];
    DWORD count,written;
    HANDLE file;
    int rc,n,length;
    rc=shortcut_path(name,id,directory,path); if(rc) return rc==2 ? 0 : 1;
    if(GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES && !shortcut_owned(path,id)) return 1;
    count=GetModuleFileNameW(NULL,exe,MAX_PATH);
    if(!count || count>=MAX_PATH || !MultiByteToWideChar(CP_UTF8,0,id,-1,wide_id,64)) return 1;
    _snwprintf(command,639,L"\"%s\" --app %s",exe,wide_id); command[639]=0;
    length=WideCharToMultiByte(CP_ACP,0,command,-1,utf8,sizeof(utf8),NULL,NULL);
    if(!length) return 1;
    n=_snprintf(link,sizeof(link)-1,"%u#%s",(unsigned int)(length-1),utf8);
    if(n<0 || n>=(int)sizeof(link)) return 1;
    file=CreateFileW(path,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if(file==INVALID_HANDLE_VALUE) return 1;
    written=0; rc=!WriteFile(file,link,(DWORD)n,&written,NULL) || written!=(DWORD)n;
    CloseHandle(file); return rc;
}

int AppRuntimeShortcut_Remove(const WCHAR *name,const char *id,const WCHAR *directory)
{
    WCHAR path[MAX_PATH];
    int rc;
    rc=shortcut_path(name,id,directory,path); if(rc) return rc==2 ? 0 : 1;
    if(GetFileAttributesW(path)==INVALID_FILE_ATTRIBUTES) return GetLastError()==ERROR_FILE_NOT_FOUND ? 0 : 1;
    if(!shortcut_owned(path,id)) return 1;
    return DeleteFileW(path) || GetLastError()==ERROR_FILE_NOT_FOUND ? 0 : 1;
}
