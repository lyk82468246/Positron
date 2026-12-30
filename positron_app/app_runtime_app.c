#include <stdlib.h>
#include <string.h>
#include "app_runtime_app.h"
#ifdef _DEBUG
#include <stdio.h>
#include "app_debug.h"

#define APP_RUNTIME_STORAGE_ERROR_UNSET (-32767)

static void app_runtime_storage_debug(int result,
        const PRuntimeStorageError *error)
{
    char message[768];

    _snprintf(message, sizeof(message) - 1,
            "runtime-storage phase=open-end worker=%lu rc=%d error_result=%d "
            "db_result=%d db_category=%d sqlite_code=%d sqlite_extended_code=%d "
            "failed_schema_version=%lu cleanup_result=%d message=%.255s\r\n",
            (unsigned long) GetCurrentThreadId(), result, error->result,
            error->db_result, error->db_category, error->sqlite_code,
            error->sqlite_extended_code, error->failed_schema_version,
            error->cleanup_result, error->message);
    message[sizeof(message) - 1] = '\0';
    AppDebug_Log(message);
}
#endif

struct AppRuntimePage {
    AppRuntimeApp *app;
    PRuntimeServiceQueueOptions options;
    PRuntimeServiceQueueOptionsEx options_ex;
    PRuntimeServiceQueueHandle queue;
    LONG state; /* 0 free, 1 creating, 2 ready, -1 failed */
    LONG released;
};

struct AppRuntimeApp {
    DWORD ui_thread;
    HANDLE thread;
    HANDLE wake;
    HANDLE complete;
    CRITICAL_SECTION serial;
    HWND notify_hwnd;
    UINT notify_message;
    LONG stopping;
    LONG reading;
    LONG grant_requested;
    LONG state;
    int result;
    int kind;
    int installation_action;
    unsigned long current_version;
    unsigned int api_version;
    unsigned int launch_mode;
    char icon_path[256];
    unsigned long granted_permissions;
    AppSettingsStore *store;
    char directory[1024];
    /* Published once before state OPEN, immutable thereafter. */
    char manifest[PRUNTIME_MANIFEST_BYTES];
    unsigned int manifest_bytes;
    PRuntimeManifestInfo info;
    /* UI-owned lexical snapshot, never used by worker. */
    PRuntimeManifestHandle resolver;
    int accepted;
    /* Single copied command, protected by serial + event hand-off. */
    char base[1024];
    char reference[1024];
    void *buffer;
    void *alloc_buffer;
    int read_alloc;
    unsigned int capacity;
    unsigned int bytes;
    PRuntimeResourceReference resolved;
    int read_result;
    /* Four host bindings; Runtime owns all request/result queue semantics. */
    AppRuntimePage pages[PRUNTIME_SERVICE_MAX_QUEUES];
};

static void app_runtime_app_notify(AppRuntimeApp *app)
{
    HWND hwnd;
    UINT msg;

    if (app == NULL) return;
    EnterCriticalSection(&app->serial);
    hwnd = app->notify_hwnd;
    msg = app->notify_message;
    LeaveCriticalSection(&app->serial);
    if (hwnd != NULL && msg != 0) {
        (void) PostMessageW(hwnd, msg, 0, 0);
    }
}

static int app_runtime_app_cancelled(void *parameter)
{
    AppRuntimeApp *app;

    app = (AppRuntimeApp *) parameter;
    return (int) InterlockedCompareExchange(&app->stopping, 0, 0);
}

/* No host lock is held across DB work, queue calls or provider I/O. Slots are
 * published with Interlocked; UI releases its final alias before worker close. */
static int app_runtime_app_pages(AppRuntimeApp *app, PRuntimeStorageHandle storage)
{
    unsigned int i;
    unsigned int processed;
    AppRuntimePage *page;
    LONG state;
    int busy;
    int rc;

    busy = 0;
    for (i = 0; i < PRUNTIME_SERVICE_MAX_QUEUES; ++i) {
        page = &app->pages[i];
        state = InterlockedCompareExchange(&page->state, 0, 0);
        if (!state) continue;
        if (InterlockedCompareExchange(&page->released, 0, 0)) {
            if (page->queue != NULL) {
                (void) PRuntime_ServiceQueueRevoke(page->queue);
                if (PRuntime_ServiceQueueClose(&page->queue) != PRUNTIME_OK) {
                    busy = 1;
                    continue;
                }
            }
            InterlockedExchange(&page->state, 0);
            continue;
        }
        busy = 1;
        if (state == 1) {
            rc = app->api_version >= PRUNTIME_API_VERSION_2 ?
                    PRuntime_ServiceQueueCreateEx(storage, &page->options_ex, &page->queue) :
                    PRuntime_ServiceQueueCreate(storage, &page->options, &page->queue);
            if (rc == PRUNTIME_OK)
                InterlockedExchange(&page->state, 2);
            else InterlockedExchange(&page->state, -1);
        } else if (state == 2 && !app_runtime_app_cancelled(app)) {
            processed = 0;
            rc = PRuntime_ServiceQueueProcessOne(page->queue, &processed);
            if (rc == PRUNTIME_OK && processed) SetEvent(app->wake);
            else if (rc != PRUNTIME_NOT_FOUND && rc != PRUNTIME_OK) {
                app->result = rc;
                InterlockedExchange(&page->state, -1);
                InterlockedExchange(&app->state, APP_RUNTIME_FAILED);
            }
        }
    }
    return busy;
}

static DWORD WINAPI app_runtime_app_worker(void *parameter)
{
    AppRuntimeApp *app;
    AppRuntimePlatform platform;
    PRuntimeDirectoryProvider provider;
    PRuntimeDirectoryHandle directory;
    PRuntimeStorageHandle storage;
    PRuntimeStorageProvider storage_provider;
    PRuntimeStorageOptions storage_options;
    AppRuntimeInstall *installed;
    PRuntimeResourceReference resolved;
#ifdef _DEBUG
    PRuntimeStorageError storage_error;
#endif
    int rc;

    app = (AppRuntimeApp *) parameter;
    directory = NULL;
    storage = NULL;
    installed = NULL;
    rc = AppRuntimePlatform_Init(&platform);
    if (rc == PRUNTIME_OK && app->kind!=APP_RUNTIME_DEVELOPMENT) {
        rc=AppRuntimeInstall_Open(&platform,app->store,app->kind,app->directory,
                app_runtime_app_cancelled,app,&installed);
        if(rc==PRUNTIME_OK) {
            rc=AppRuntimeInstall_CopyMetadata(installed,&app->info,app->manifest,
                    sizeof(app->manifest),&app->manifest_bytes);
            app->installation_action=AppRuntimeInstall_Action(installed);
            app->current_version=AppRuntimeInstall_CurrentVersion(installed);
            app->api_version=AppRuntimeInstall_ApiVersion(installed);
            app->launch_mode=AppRuntimeInstall_LaunchMode(installed);
            (void)AppRuntimeInstall_CopyIconPath(installed,app->icon_path,sizeof(app->icon_path));
            app->granted_permissions=AppRuntimeInstall_GrantedPermissions(installed);
            if(!app->installation_action) storage=AppRuntimeInstall_TakeStorage(installed);
        }
    } else if (rc == PRUNTIME_OK) {
        AppRuntimePlatform_DirectoryProvider(&platform, &provider);
        rc = PRuntime_DevelopmentDirectoryOpen(app->directory,
                (unsigned int) strlen(app->directory), &provider, &directory);
        app->info.size = sizeof(app->info);
        app->info.version = PRUNTIME_VERSION;
        if (rc == PRUNTIME_OK) rc = PRuntime_DirectoryGetInfo(directory, &app->info);
        if (rc == PRUNTIME_OK) rc = PRuntime_DirectoryGetApiVersion(directory, &app->api_version);
        resolved.size = sizeof(resolved);
        resolved.version = PRUNTIME_VERSION;
        if (rc == PRUNTIME_OK) rc = PRuntime_DirectoryReadResource(directory,
                NULL, 0, "/manifest.json", 14, app->manifest,
                sizeof(app->manifest), &app->manifest_bytes, &resolved);
        if (rc == PRUNTIME_OK) {
            PRuntimeManifestHandle metadata;
            unsigned int bytes;
            metadata=NULL;
            rc=PRuntime_ManifestCreate(app->manifest,app->manifest_bytes,&metadata);
            if(rc==PRUNTIME_OK) {
                app->launch_mode=PRuntime_ManifestGetLaunchMode(metadata);
                (void)PRuntime_ManifestGetIconPath(metadata,app->icon_path,sizeof(app->icon_path),&bytes);
            }
            (void)PRuntime_ManifestClose(&metadata);
        }
    }
    app->result = rc;
    if (rc != PRUNTIME_OK) {
        if (directory != NULL) (void) PRuntime_DirectoryClose(&directory);
        (void)PRuntime_StorageClose(&storage);
        AppRuntimeInstall_Close(&installed);
        InterlockedExchange(&app->state, APP_RUNTIME_FAILED);
        app_runtime_app_notify(app);
        return 0;
    }
    InterlockedExchange(&app->state,installed && !app->installation_action ? APP_RUNTIME_READY : APP_RUNTIME_OPEN);
    app_runtime_app_notify(app);
    for (;;) {
        /* ProcessOne self-wakes after progress: coalesced submissions drain
         * without an idle timer, while each pass also services resource I/O. */
        WaitForSingleObject(app->wake, INFINITE);
        if (app_runtime_app_cancelled(app)) {
            app->read_result = PRUNTIME_CANCELLED;
            SetEvent(app->complete);
            if (app_runtime_app_pages(app, storage)) continue;
            break;
        }
        if (InterlockedExchange(&app->grant_requested, 0)) {
            if(installed) {
                rc=AppRuntimeInstall_Confirm(installed);
                if(rc==PRUNTIME_OK) {
                    storage=AppRuntimeInstall_TakeStorage(installed); app->installation_action=0;
                    app->api_version=AppRuntimeInstall_ApiVersion(installed);
                    app->granted_permissions=AppRuntimeInstall_GrantedPermissions(installed);
                }
                app->result=rc;
                InterlockedExchange(&app->state,rc==PRUNTIME_OK ? APP_RUNTIME_READY : APP_RUNTIME_FAILED);
                app_runtime_app_notify(app);
            } else {
            if (!(app->info.requested_permissions & PRUNTIME_PERMISSION_SQL)) {
                app->granted_permissions = app->info.requested_permissions;
                InterlockedExchange(&app->state, APP_RUNTIME_READY);
                app_runtime_app_notify(app);
            } else {
            memset(&storage_options, 0, sizeof(storage_options));
            storage_options.size = sizeof(storage_options);
            storage_options.version = PRUNTIME_VERSION;
            storage_options.granted_permissions = PRUNTIME_PERMISSION_SQL;
            storage_options.vm_budget = 1000000;
            storage_options.cancelled = app_runtime_app_cancelled;
            storage_options.user_data = app;
            AppRuntimePlatform_StorageProvider(&platform, &storage_provider);
#ifdef _DEBUG
            /* Optional native snapshot is copied before failure cleanup.
             * Keep an observable sentinel for early exits that leave it alone. */
            memset(&storage_error, 0, sizeof(storage_error));
            storage_error.size = sizeof(storage_error);
            storage_error.version = PRUNTIME_VERSION;
            storage_error.result = APP_RUNTIME_STORAGE_ERROR_UNSET;
            AppDebug_Log("runtime-storage phase=open-begin\r\n");
            rc = PRuntime_DevelopmentStorageOpen(directory, &storage_options,
                    &storage_provider, &storage, &storage_error);
            app_runtime_storage_debug(rc, &storage_error);
#else
            rc = PRuntime_DevelopmentStorageOpen(directory, &storage_options,
                    &storage_provider, &storage, NULL);
#endif
            app->result = rc;
            if (rc == PRUNTIME_OK) app->granted_permissions = app->info.requested_permissions;
            InterlockedExchange(&app->state, rc == PRUNTIME_OK ?
                    APP_RUNTIME_READY : APP_RUNTIME_FAILED);
            app_runtime_app_notify(app);
            }
            }
        }
        /* Producer holds serial until complete. Events publish both the
         * command copy and result; no live directory handle leaves here. */
        if (InterlockedExchange(&app->reading, 0)) {
            app->resolved.size = sizeof(app->resolved);
            app->resolved.version = PRUNTIME_VERSION;
            app->alloc_buffer = NULL;
            if (app->read_alloc) {
                if (installed) {
                    app->read_result = AppRuntimeInstall_ReadAlloc(installed,
                            app->base[0] ? app->base : NULL, app->reference,
                            app->capacity, &app->alloc_buffer, &app->bytes,
                            &app->resolved);
                } else {
                    unsigned int probe_cap;
                    void *buf;

                    probe_cap = app->capacity > 65536U ? 65536U : app->capacity;
                    buf = malloc(probe_cap ? probe_cap : 1);
                    if (buf == NULL) {
                        app->read_result = PRUNTIME_MEMORY;
                    } else {
                        app->read_result = PRuntime_DirectoryReadResource(directory,
                                app->base[0] ? app->base : NULL,
                                (unsigned int) strlen(app->base), app->reference,
                                (unsigned int) strlen(app->reference), buf,
                                probe_cap, &app->bytes, &app->resolved);
                        if (app->read_result == PRUNTIME_LIMIT &&
                                probe_cap < app->capacity) {
                            free(buf);
                            buf = malloc(app->capacity);
                            if (buf == NULL) {
                                app->read_result = PRUNTIME_MEMORY;
                            } else {
                                app->resolved.size = sizeof(app->resolved);
                                app->resolved.version = PRUNTIME_VERSION;
                                app->read_result = PRuntime_DirectoryReadResource(directory,
                                        app->base[0] ? app->base : NULL,
                                        (unsigned int) strlen(app->base), app->reference,
                                        (unsigned int) strlen(app->reference), buf,
                                        app->capacity, &app->bytes, &app->resolved);
                            }
                        }
                        if (app->read_result == PRUNTIME_OK) {
                            app->alloc_buffer = buf;
                        } else {
                            free(buf);
                        }
                    }
                }
            } else if(installed) app->read_result=AppRuntimeInstall_Read(installed,
                    app->base[0] ? app->base : NULL,app->reference,app->buffer,
                    app->capacity,&app->bytes,&app->resolved);
            else app->read_result = PRuntime_DirectoryReadResource(directory,
                    app->base[0] ? app->base : NULL,
                    (unsigned int) strlen(app->base), app->reference,
                    (unsigned int) strlen(app->reference), app->buffer,
                    app->capacity, &app->bytes, &app->resolved);
            SetEvent(app->complete);
        }
        (void) app_runtime_app_pages(app, storage);
    }
    (void) PRuntime_StorageClose(&storage);
    (void) PRuntime_DirectoryClose(&directory);
    AppRuntimeInstall_Close(&installed);
    return 0;
}

AppRuntimeApp *AppRuntimeApp_Start(const char *directory)
{
    return AppRuntimeApp_StartKind(APP_RUNTIME_DEVELOPMENT,directory,NULL);
}

AppRuntimeApp *AppRuntimeApp_StartKind(int kind,const char *directory,AppSettingsStore *store)
{
    AppRuntimeApp *app;

    if (directory == NULL || !directory[0] || strlen(directory) > PRUNTIME_ROOT_BYTES)
        return NULL;
    app = (AppRuntimeApp *) calloc(1, sizeof(*app));
    if (app == NULL) return NULL;
    app->ui_thread = GetCurrentThreadId();
    app->kind=kind; app->store=store;
    strcpy(app->directory, directory);
    InitializeCriticalSection(&app->serial);
    app->wake = CreateEvent(NULL, FALSE, FALSE, NULL);
    app->complete = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (app->wake != NULL && app->complete != NULL)
        app->thread = CreateThread(NULL, 0, app_runtime_app_worker, app, 0, NULL);
    if (app->thread == NULL) {
        if (app->wake != NULL) CloseHandle(app->wake);
        if (app->complete != NULL) CloseHandle(app->complete);
        DeleteCriticalSection(&app->serial);
        free(app);
        return NULL;
    }
    return app;
}

void AppRuntimeApp_SetNotify(AppRuntimeApp *app, HWND hwnd, UINT message)
{
    LONG state;

    if (app == NULL || app->ui_thread != GetCurrentThreadId()) return;
    EnterCriticalSection(&app->serial);
    app->notify_hwnd = hwnd;
    app->notify_message = message;
    LeaveCriticalSection(&app->serial);
    state = InterlockedCompareExchange(&app->state, 0, 0);
    if (state != APP_RUNTIME_OPENING && state != APP_RUNTIME_STORAGE_OPENING &&
            hwnd != NULL && message != 0) {
        (void) PostMessageW(hwnd, message, 0, 0);
    }
}

int AppRuntimeApp_State(AppRuntimeApp *app)
{
    return app == NULL ? APP_RUNTIME_FAILED :
            (int) InterlockedCompareExchange(&app->state, 0, 0);
}

int AppRuntimeApp_Result(AppRuntimeApp *app)
{
    if (app == NULL || AppRuntimeApp_State(app) == APP_RUNTIME_OPENING)
        return PRUNTIME_STATE;
    return app->result;
}

int AppRuntimeApp_GrantSql(AppRuntimeApp *app)
{
    return AppRuntimeApp_GrantPermissions(app);
}

int AppRuntimeApp_GrantPermissions(AppRuntimeApp *app)
{
    if (app == NULL || app->ui_thread != GetCurrentThreadId() || !app->accepted ||
            app->stopping || AppRuntimeApp_State(app) != APP_RUNTIME_OPEN ||
            !app->info.requested_permissions) return 1;
    InterlockedExchange(&app->state, APP_RUNTIME_STORAGE_OPENING);
    InterlockedExchange(&app->grant_requested, 1);
    SetEvent(app->wake);
    return 0;
}

unsigned int AppRuntimeApp_ApiVersion(AppRuntimeApp *app)
{
    return app != NULL && app->accepted ? app->api_version : 0;
}

unsigned int AppRuntimeApp_LaunchMode(AppRuntimeApp *app)
{ return app && app->accepted ? app->launch_mode : PRUNTIME_LAUNCH_BROWSER; }

int AppRuntimeApp_CopyIconPath(AppRuntimeApp *app,char *path,unsigned int capacity)
{
    if(!app || !app->accepted || !path || !app->icon_path[0] || strlen(app->icon_path)>=capacity) return 1;
    strcpy(path,app->icon_path); return 0;
}

unsigned long AppRuntimeApp_GrantedPermissions(AppRuntimeApp *app)
{
    return app != NULL && app->accepted && !app_runtime_app_cancelled(app) &&
            AppRuntimeApp_State(app) == APP_RUNTIME_READY ? app->granted_permissions : 0;
}

int AppRuntimeApp_HasServices(AppRuntimeApp *app)
{
    return AppRuntimeApp_GrantedPermissions(app) != 0;
}

int AppRuntimeApp_InstallationAction(AppRuntimeApp *app)
{
    return app ? app->installation_action : 0;
}
unsigned long AppRuntimeApp_CurrentVersion(AppRuntimeApp *app)
{
    return app ? app->current_version : 0;
}
int AppRuntimeApp_ApproveInstallation(AppRuntimeApp *app)
{
    if(!app || app->ui_thread!=GetCurrentThreadId() || !app->accepted ||
            app->stopping || app->kind==APP_RUNTIME_DEVELOPMENT ||
            AppRuntimeApp_State(app)!=APP_RUNTIME_OPEN || !app->installation_action) return 1;
    InterlockedExchange(&app->state,APP_RUNTIME_STORAGE_OPENING);
    InterlockedExchange(&app->grant_requested,1); SetEvent(app->wake); return 0;
}

int AppRuntimeApp_SqlReady(AppRuntimeApp *app)
{
    return app != NULL && app->accepted && (app->info.requested_permissions & PRUNTIME_PERMISSION_SQL) && !app_runtime_app_cancelled(app) &&
            AppRuntimeApp_State(app) == APP_RUNTIME_READY;
}

int AppRuntimeApp_RequiresSql(AppRuntimeApp *app)
{
    return app != NULL && app->accepted &&
            (app->info.requested_permissions & PRUNTIME_PERMISSION_SQL) != 0;
}

int AppRuntimeApp_Accept(AppRuntimeApp *app, PRuntimeManifestInfo *info,
        char *entry, unsigned int capacity)
{
    PRuntimeResourceReference resolved;
    int rc;

    if (app == NULL || app->ui_thread != GetCurrentThreadId() ||
            (AppRuntimeApp_State(app) != APP_RUNTIME_OPEN && AppRuntimeApp_State(app) != APP_RUNTIME_READY) ||
            info == NULL || entry == NULL || !capacity || app->stopping)
        return PRUNTIME_STATE;
    if (app->resolver == NULL) {
        rc = PRuntime_ManifestCreate(app->manifest, app->manifest_bytes, &app->resolver);
        if (rc != PRUNTIME_OK) return rc;
    }
    resolved.size = sizeof(resolved);
    resolved.version = PRUNTIME_VERSION;
    rc = PRuntime_ManifestResolveReference(app->resolver, NULL, 0, NULL, 0, &resolved);
    if (rc != PRUNTIME_OK) return rc;
    if (strlen(resolved.url) >= capacity) return PRUNTIME_LIMIT;
    *info = app->info;
    strcpy(entry, resolved.url);
    app->accepted = 1;
    return PRUNTIME_OK;
}

int AppRuntimeApp_Resolve(AppRuntimeApp *app, const char *base,
        const char *reference, char *url, int capacity)
{
    PRuntimeResourceReference resolved;
    int rc;

    if (app == NULL || app->ui_thread != GetCurrentThreadId() || !app->accepted ||
            app->stopping || reference == NULL || url == NULL || capacity <= 1)
        return 1;
    resolved.size = sizeof(resolved);
    resolved.version = PRUNTIME_VERSION;
    rc = PRuntime_ManifestResolveReference(app->resolver, base,
            base ? (unsigned int) strlen(base) : 0, reference,
            (unsigned int) strlen(reference), &resolved);
    if (rc != PRUNTIME_OK || strlen(resolved.url) >= (unsigned int) capacity) return 1;
    strcpy(url, resolved.url);
    return 0;
}

int AppRuntimeApp_Read(AppRuntimeApp *app, const char *base,
        const char *reference, void *buffer, unsigned int capacity,
        unsigned int *bytes, PRuntimeResourceReference *resolved)
{
    int rc;

    if (app == NULL || GetCurrentThreadId() == app->ui_thread || reference == NULL ||
            strlen(reference) >= sizeof(app->reference) ||
            (base != NULL && strlen(base) >= sizeof(app->base)) ||
            buffer == NULL || bytes == NULL || resolved == NULL ||
            resolved->size != sizeof(*resolved) || resolved->version != PRUNTIME_VERSION ||
            !capacity || capacity > PRUNTIME_RESOURCE_BYTES) return PRUNTIME_ARGUMENT;
    EnterCriticalSection(&app->serial);
    if (app->stopping || (AppRuntimeApp_State(app) != APP_RUNTIME_OPEN &&
            AppRuntimeApp_State(app) != APP_RUNTIME_READY)) {
        LeaveCriticalSection(&app->serial);
        return PRUNTIME_CANCELLED;
    }
    strcpy(app->base, base ? base : "");
    strcpy(app->reference, reference);
    app->buffer = buffer;
    app->alloc_buffer = NULL;
    app->read_alloc = 0;
    app->capacity = capacity;
    InterlockedExchange(&app->reading, 1);
    SetEvent(app->wake);
    WaitForSingleObject(app->complete, INFINITE);
    rc = app->read_result;
    if (rc == PRUNTIME_OK) {
        *bytes = app->bytes;
        *resolved = app->resolved;
    }
    app->buffer = NULL;
    LeaveCriticalSection(&app->serial);
    return rc;
}

static int app_runtime_read_alloc(AppRuntimeApp *app, const char *base,
        const char *reference, unsigned int max_bytes, void **out_buffer,
        unsigned int *bytes, PRuntimeResourceReference *resolved)
{
    int rc;

    if (out_buffer != NULL) *out_buffer = NULL;
    if (app == NULL || reference == NULL ||
            strlen(reference) >= sizeof(app->reference) ||
            (base != NULL && strlen(base) >= sizeof(app->base)) ||
            out_buffer == NULL || bytes == NULL || resolved == NULL ||
            resolved->size != sizeof(*resolved) || resolved->version != PRUNTIME_VERSION ||
            !max_bytes || max_bytes > PRUNTIME_RESOURCE_BYTES) return PRUNTIME_ARGUMENT;
    EnterCriticalSection(&app->serial);
    if (app->stopping || (AppRuntimeApp_State(app) != APP_RUNTIME_OPEN &&
            AppRuntimeApp_State(app) != APP_RUNTIME_READY)) {
        LeaveCriticalSection(&app->serial);
        return PRUNTIME_CANCELLED;
    }
    strcpy(app->base, base ? base : "");
    strcpy(app->reference, reference);
    app->buffer = NULL;
    app->alloc_buffer = NULL;
    app->read_alloc = 1;
    app->capacity = max_bytes;
    InterlockedExchange(&app->reading, 1);
    SetEvent(app->wake);
    WaitForSingleObject(app->complete, INFINITE);
    rc = app->read_result;
    if (rc == PRUNTIME_OK) {
        *out_buffer = app->alloc_buffer;
        *bytes = app->bytes;
        *resolved = app->resolved;
    } else {
        free(app->alloc_buffer);
    }
    app->alloc_buffer = NULL;
    app->read_alloc = 0;
    LeaveCriticalSection(&app->serial);
    return rc;
}

int AppRuntimeApp_ReadAlloc(AppRuntimeApp *app,const char *base,const char *reference,
        unsigned int max_bytes,void **out_buffer,unsigned int *bytes,PRuntimeResourceReference *resolved)
{
    if(!app || GetCurrentThreadId()==app->ui_thread) return PRUNTIME_ARGUMENT;
    return app_runtime_read_alloc(app,base,reference,max_bytes,out_buffer,bytes,resolved);
}

int AppRuntimeApp_ReadIconAlloc(AppRuntimeApp *app,void **bytes,unsigned int *length)
{
    PRuntimeResourceReference resolved;
    char path[257];
    if(bytes) *bytes=NULL;
    if(length) *length=0;
    if(!app || !bytes || !length || !app->accepted || !app->icon_path[0]) return PRUNTIME_NOT_FOUND;
    path[0]='/'; strcpy(path+1,app->icon_path);
    resolved.size=sizeof(resolved); resolved.version=PRUNTIME_VERSION;
    return app_runtime_read_alloc(app,NULL,path,65536U,bytes,length,&resolved);
}

AppRuntimePage *AppRuntimeApp_BeginPage(AppRuntimeApp *app,
        unsigned long tab_id, unsigned long generation)
{
    unsigned int i;
    AppRuntimePage *page;

    if (!AppRuntimeApp_SqlReady(app) || GetCurrentThreadId() != app->ui_thread ||
            !tab_id || !generation) return NULL;
    /* Only UI reserves free slots. Worker publishes free only after close. */
    for (i = 0; i < PRUNTIME_SERVICE_MAX_QUEUES; ++i) {
        page = &app->pages[i];
        if (InterlockedCompareExchange(&page->state, 0, 0)) continue;
        page->app = app;
        page->options.size = sizeof(page->options);
        page->options.version = PRUNTIME_VERSION;
        page->options.tab_id = tab_id;
        page->options.page_generation = generation;
        page->options.delivery_thread_id = app->ui_thread;
        page->options_ex.size = sizeof(page->options_ex);
        page->options_ex.version = PRUNTIME_SERVICE_QUEUE_EX_VERSION;
        page->options_ex.tab_id = tab_id;
        page->options_ex.page_generation = generation;
        page->options_ex.delivery_thread_id = app->ui_thread;
        page->options_ex.max_json_bytes = PRUNTIME_SERVICE_V2_JSON_BYTES;
        page->queue = NULL;
        InterlockedExchange(&page->released, 0);
        InterlockedExchange(&page->state, 1);
        SetEvent(app->wake);
        return page;
    }
    return NULL;
}

int AppRuntimePage_Ready(AppRuntimePage *page)
{
    LONG state;
    PRuntimeServiceQueueInfo info;

    if (page == NULL || GetCurrentThreadId() != page->app->ui_thread ||
            page->released || app_runtime_app_cancelled(page->app)) return -1;
    state = InterlockedCompareExchange(&page->state, 0, 0);
    if(state==2) {
        info.size=sizeof(info); info.version=1;
        if(PRuntime_ServiceQueueGetInfo(page->queue,&info)!=PRUNTIME_OK || info.revoked) return -1;
    }
    return state == 1 ? 0 : (state == 2 ? 1 : -1);
}

int AppRuntimePage_HasPending(AppRuntimePage *page)
{
    PRuntimeServiceQueueInfo info;

    if (page == NULL || GetCurrentThreadId() != page->app->ui_thread ||
            page->released || app_runtime_app_cancelled(page->app)) return 0;
    if (InterlockedCompareExchange(&page->state, 0, 0) != 2 || page->queue == NULL) return 0;
    info.size = sizeof(info);
    info.version = 1;
    if (PRuntime_ServiceQueueGetInfo(page->queue, &info) != PRUNTIME_OK) return 0;
    return (info.waiting || info.running || info.completed || info.revoked) ? 1 : 0;
}

int AppRuntimePage_Submit(AppRuntimePage *page, const PRuntimeServiceRequest *request)
{
    int rc;

    if (AppRuntimePage_Ready(page) != 1) return PRUNTIME_STATE;
    rc = PRuntime_ServiceQueueSubmit(page->queue, request);
    if (rc == PRUNTIME_OK) SetEvent(page->app->wake);
    return rc;
}

int AppRuntimePage_Take(AppRuntimePage *page, PRuntimeServiceResult *result)
{
    return AppRuntimePage_Ready(page) == 1 ?
            PRuntime_ServiceQueueTakeResult(page->queue, result) : PRUNTIME_STATE;
}

int AppRuntimePage_TakeEx(AppRuntimePage *page, PRuntimeServiceResultHeader *header,
        char *json_buf, unsigned int json_cap)
{
    return AppRuntimePage_Ready(page) == 1 ?
            PRuntime_ServiceQueueTakeResultEx(page->queue, header, json_buf, json_cap) : PRUNTIME_STATE;
}

void AppRuntimePage_Cancel(AppRuntimePage *page, unsigned long bridge, unsigned long request)
{
    if (AppRuntimePage_Ready(page) == 1)
        (void) PRuntime_ServiceQueueCancel(page->queue, bridge, request);
}

void AppRuntimePage_Release(AppRuntimePage **slot)
{
    AppRuntimePage *page;

    if (slot == NULL || *slot == NULL) return;
    page = *slot;
    if (GetCurrentThreadId() != page->app->ui_thread) return;
    if (InterlockedCompareExchange(&page->state, 0, 0) == 2)
        (void) PRuntime_ServiceQueueRevoke(page->queue);
    *slot = NULL;
    InterlockedExchange(&page->released, 1);
    SetEvent(page->app->wake);
}

void AppRuntimeApp_RequestClose(AppRuntimeApp *app)
{
    if (app == NULL || app->ui_thread != GetCurrentThreadId()) return;
    InterlockedExchange(&app->stopping, 1);
    SetEvent(app->wake);
}

int AppRuntimeApp_TryDestroy(AppRuntimeApp **slot)
{
    AppRuntimeApp *app;

    if (slot == NULL) return 1;
    app = *slot;
    if (app == NULL) return 0;
    if (GetCurrentThreadId() != app->ui_thread || !app->stopping ||
            WaitForSingleObject(app->thread, 0) != WAIT_OBJECT_0) return 1;
    (void) PRuntime_ManifestClose(&app->resolver);
    CloseHandle(app->thread);
    CloseHandle(app->wake);
    CloseHandle(app->complete);
    DeleteCriticalSection(&app->serial);
    free(app);
    *slot = NULL;
    return 0;
}
