#include <windows.h>
#ifdef _WIN32_WCE
#include <shlobj.h>
#endif
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "app_runtime_shortcut.h"
#include "positron_runtime.h"

static int shortcut_valid_id(const char *id,WCHAR wide_id[64])
{
    char normalized[64];
    if(!id || PRuntime_NormalizeId(id,(unsigned int)strlen(id),normalized,sizeof(normalized))!=PRUNTIME_OK ||
            strcmp(normalized,id) || !MultiByteToWideChar(CP_UTF8,0,id,-1,wide_id,64)) return 0;
    return 1;
}

int AppRuntimeShortcut_IconDllPath(const char *id,int create_dir,WCHAR out_path[MAX_PATH])
{
    WCHAR exe[MAX_PATH],wide_id[64],*slash;
    DWORD count;
    if(!out_path || !shortcut_valid_id(id,wide_id)) return 1;
    count=GetModuleFileNameW(NULL,exe,MAX_PATH);
    if(!count || count>=MAX_PATH) return 1;
    slash=wcsrchr(exe,L'\\');
    if(!slash || (size_t)(slash-exe)+wcslen(wide_id)+13>=MAX_PATH) return 1;
    wcscpy(slash+1,L"icons");
    if(create_dir && !CreateDirectoryW(exe,NULL) && GetLastError()!=ERROR_ALREADY_EXISTS) return 1;
    wcscat(exe,L"\\");
    wcscat(exe,wide_id);
    wcscat(exe,L".dll");
    wcscpy(out_path,exe);
    return 0;
}

void AppRuntimeShortcut_RemoveIconDll(const char *id)
{
    WCHAR dll_path[MAX_PATH];
    if(!AppRuntimeShortcut_IconDllPath(id,0,dll_path)) (void)DeleteFileW(dll_path);
}

static int shortcut_path(const WCHAR *name,const char *id,const WCHAR *directory,WCHAR path[MAX_PATH])
{
    WCHAR safe[100],wide_id[64];
#ifdef _WIN32_WCE
    WCHAR programs[MAX_PATH];
#endif
    unsigned int n;
    if(!shortcut_valid_id(id,wide_id)) return 1;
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

static int shortcut_buffer_owned(const char *buffer,DWORD length,const char *id)
{
    char suffix[80];
    const char *hash,*end;
    int n;
    n=_snprintf(suffix,sizeof(suffix)," --app %s",id);
    if(n<1 || length<(DWORD)n) return 0;
    hash=strchr(buffer,'#');
    if(!hash) return 0;
    ++hash;
    end=hash;
    while(*end && *end!='?' && *end!='\r' && *end!='\n') ++end;
    return (end-hash)>=n && !memcmp(end-n,suffix,n);
}

static int shortcut_read_existing(const WCHAR *path,char buffer[2100],DWORD *out_length)
{
    HANDLE file;
    DWORD length,high,got;
    file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(file==INVALID_HANDLE_VALUE) return 0;
    high=0; got=0; length=GetFileSize(file,&high);
    if(high || length>=2100 || !ReadFile(file,buffer,length,&got,NULL) || got!=length) {
        CloseHandle(file); return 0;
    }
    CloseHandle(file);
    buffer[length]=0;
    *out_length=length;
    return 1;
}

static int shortcut_owned(const WCHAR *path,const char *id)
{
    char buffer[2100];
    DWORD length;
    return shortcut_read_existing(path,buffer,&length) &&
            shortcut_buffer_owned(buffer,length,id);
}

static int shortcut_format(const char *id,const WCHAR *icon_file,int icon_resource_id,
        char link[2100],int *out_len)
{
    WCHAR exe[MAX_PATH],wide_id[64],command[1024];
    const WCHAR *icon_target;
    char acp[2048];
    DWORD count;
    int n,length;
    count=GetModuleFileNameW(NULL,exe,MAX_PATH);
    if(!count || count>=MAX_PATH || !MultiByteToWideChar(CP_UTF8,0,id,-1,wide_id,64)) return 1;
    if(icon_resource_id>0) {
        icon_target=(icon_file && icon_file[0]) ? icon_file : exe;
        _snwprintf(command,1023,L"\"%s\" --app %s?%s,-%d",exe,wide_id,icon_target,icon_resource_id);
    } else {
        _snwprintf(command,1023,L"\"%s\" --app %s",exe,wide_id);
    }
    command[1023]=0;
    length=WideCharToMultiByte(CP_ACP,0,command,-1,acp,sizeof(acp),NULL,NULL);
    if(!length) return 1;
    n=_snprintf(link,2099,"%u#%s",(unsigned int)(length-1),acp);
    if(n<0 || n>=2100) return 1;
    link[n]=0;
    *out_len=n;
    return 0;
}

static int shortcut_write_common(const WCHAR *name,const char *id,const WCHAR *directory,
        const WCHAR *icon_file,int icon_resource_id,int only_if_exists)
{
    WCHAR path[MAX_PATH];
    char existing[2100],link[2100];
    DWORD existing_len,written;
    HANDLE file;
    int rc,link_len,exists;
    rc=shortcut_path(name,id,directory,path); if(rc) return rc==2 ? 0 : 1;
    exists=GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES;
    if(!exists) {
        if(only_if_exists) return 0;
    } else {
        if(!shortcut_read_existing(path,existing,&existing_len) ||
                !shortcut_buffer_owned(existing,existing_len,id))
            return only_if_exists ? 0 : 1;
    }
    if(shortcut_format(id,icon_file,icon_resource_id,link,&link_len)) return 1;
    /* Skip flash write completely when the existing shortcut is already identical. */
    if(exists && existing_len==(DWORD)link_len && !memcmp(existing,link,(size_t)link_len))
        return 0;
    file=CreateFileW(path,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if(file==INVALID_HANDLE_VALUE) return 1;
    written=0; rc=!WriteFile(file,link,(DWORD)link_len,&written,NULL) || written!=(DWORD)link_len;
    CloseHandle(file); return rc;
}

int AppRuntimeShortcut_Write(const WCHAR *name,const char *id,const WCHAR *directory,
        const WCHAR *icon_file,int icon_resource_id)
{
    return shortcut_write_common(name,id,directory,icon_file,icon_resource_id,0);
}

int AppRuntimeShortcut_RefreshIfOwned(const WCHAR *name,const char *id,const WCHAR *directory,
        const WCHAR *icon_file,int icon_resource_id)
{
    return shortcut_write_common(name,id,directory,icon_file,icon_resource_id,1);
}

int AppRuntimeShortcut_Remove(const WCHAR *name,const char *id,const WCHAR *directory)
{
    WCHAR path[MAX_PATH];
    int rc;
    AppRuntimeShortcut_RemoveIconDll(id);
    rc=shortcut_path(name,id,directory,path); if(rc) return rc==2 ? 0 : 1;
    if(GetFileAttributesW(path)==INVALID_FILE_ATTRIBUTES) return GetLastError()==ERROR_FILE_NOT_FOUND ? 0 : 1;
    if(!shortcut_owned(path,id)) return 1;
    return DeleteFileW(path) || GetLastError()==ERROR_FILE_NOT_FOUND ? 0 : 1;
}
