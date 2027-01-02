/* EXE-private asynchronous settings and persistent visit storage. */
#ifndef POSITRON_APP_SETTINGS_STORE_H
#define POSITRON_APP_SETTINGS_STORE_H

#include <windows.h>
#include "../positron_db/positron_db.h"
#include "app_download_record.h"
#include "app_install_store.h"

#define APP_SETTINGS_QUEUE_MAX 8
#define APP_SETTINGS_PATH_MAX 1024
#define APP_VISITS_PAGE_MAX 16
#define APP_VISITS_URL_MAX 2048
#define APP_VISITS_TITLE_MAX 256
#define APP_VISITS_QUERY_MAX 129
#define APP_VISITS_INPUT_MAX 513

typedef enum AppSettingsLanguage {
    APP_SETTINGS_LANGUAGE_SYSTEM = 0,
    APP_SETTINGS_LANGUAGE_ENGLISH,
    APP_SETTINGS_LANGUAGE_CHINESE
} AppSettingsLanguage;

/* Application policy, copied as a single atomic preference snapshot.
 * viewport_scale_pct: 0=Auto (min 360 CSS px on small screens), 100=1x,
 * 125=1.25x, 150=1.5x, 200=2x declared CSS viewport resolution. */
typedef struct AppSettingsValues {
    char startup_url[APP_VISITS_URL_MAX];
    AppSettingsLanguage language;
    int javascript_enabled;
    int sip_auto_enabled;
    int sip_avoid_enabled;
    int viewport_scale_pct;
    int allow_multi_instance;
} AppSettingsValues;

typedef struct AppVisitRecord {
    __int64 id;
    __int64 visited_utc;
    char url[APP_VISITS_URL_MAX];
    char title[APP_VISITS_TITLE_MAX];
} AppVisitRecord;

typedef struct AppVisitSnapshot {
    int count;
    int has_more;
    AppVisitRecord entries[APP_VISITS_PAGE_MAX];
} AppVisitSnapshot;

typedef struct AppSettingsStore AppSettingsStore;

typedef enum AppSettingsStartPage {
    APP_SETTINGS_START_NEWTAB = 0,
    APP_SETTINGS_START_WELCOME,
    APP_SETTINGS_START_CONTROLS
} AppSettingsStartPage;

enum {
    APP_SETTINGS_OK = 0,
    APP_SETTINGS_PENDING = 1,
    APP_SETTINGS_QUEUE_FULL = 2,
    APP_SETTINGS_INVALID = -1,
    APP_SETTINGS_DB_FAILED = -2,
    APP_SETTINGS_BAD_DATA = -3,
    APP_SETTINGS_CLOSING = -4,
    APP_SETTINGS_PLATFORM_FAILED = -5,
    APP_SETTINGS_DLL_UNAVAILABLE = -6
};

enum {
    APP_SETTINGS_LOAD = 1,
    APP_SETTINGS_SAVE = 2,
    APP_VISITS_ADD = 3,
    APP_VISITS_LOAD = 4,
    APP_VISITS_CLEAR = 5,
    APP_DOWNLOADS_WRITE = 6,
    APP_DOWNLOADS_LOAD = 7,
    APP_DOWNLOADS_CLEAR = 8,
    APP_DOWNLOADS_DELETE = 9,
    APP_VISITS_DELETE = 10,
    APP_VISITS_SEARCH = 11,
    APP_INSTALLED_LIST = 12
};

/* Pure-data result, copied to the UI owner. No DB/statement/page handles.
 * Startup is request 1 (LOAD, tab/generation=0); later IDs never wrap/reuse.
 * A SAVE is successful only after COMMIT. Failed values must not update UI.
 * tab/generation are echoed routing metadata, not authorization; an accepted
 * SAVE still drains if its originating page closes. The UI must reject stale
 * recipients itself. error is the root DB failure, state is AFTER cleanup;
 * rollback_result is separate and never overwrites the original error. */
typedef struct AppSettingsResult {
    AppInstalledList installed;
    unsigned long request_id;
    unsigned long tab_id;
    unsigned long generation;
    int operation;
    int result;
    int db_result;
    int rollback_result;
    int state_valid;
    PDbConnectionState state;
    PDbErrorInfo error;
    /* Compatibility row for the existing fixed-page UI. New consumers must
     * use values, not this enum, to read a network startup URL or policy. */
    AppSettingsStartPage start_page;
    AppSettingsValues values;
    AppVisitSnapshot *visits;
    AppDownloadRecord *download;
    AppDownloadSnapshot *downloads;
} AppSettingsResult;

const char *AppSettingsStore_StartPageUrl(AppSettingsStartPage page);
void AppSettingsValues_Default(AppSettingsValues *values);
/* Normalize HTTP(S) through the existing public URL consumer; only the
 * three established internal startup pages are permitted. Failure leaves
 * output unchanged. No I/O, DB handle or private URL parsing. */
int AppSettingsValues_Normalize(const AppSettingsValues *input,
        AppSettingsValues *output);
/* Same admission, routing, drain and COMMIT contract as Submit. All fields
 * are copied before admission; queue-full/invalid leaves the ID unchanged.
 * The fixed-page Submit SAVE updates only the URL and preserves policies. */
int AppSettingsStore_SaveValues(AppSettingsStore *store,
        const AppSettingsValues *values, unsigned long tab_id,
        unsigned long generation, unsigned long *out_request_id);

/* All entry points belong to the creating/UI thread. The worker alone loads
 * the explicitly named absolute DLL, opens/migrates/queries/closes the DB and
 * unloads the DLL. Paths are copied; no directory creation or fallback.
 * Database path is absolute UTF-8, or :memory: for isolated Debug fixtures.
 * The production EXE resolves positron.db beside its own executable. */
int AppSettingsStore_Create(const WCHAR *dll_path, const char *database_path,
        AppSettingsStore **out_store);
int AppSettingsStore_CreateShared(const WCHAR *dll_path, const char *database_path,
        AppSettingsStore **out_store);
/* Optional UI wake notification posted after each worker completion so startup
 * and DB callbacks wake immediately instead of waiting for a polling timer. */
void AppSettingsStore_SetNotify(AppSettingsStore *store, HWND hwnd, UINT message);
/* Short-lived read-only metadata lookup; never installation authority. */
int AppSettingsStore_ProbeInstalledDirectory(const char *id,char *directory,unsigned int capacity);
/* Both job and completion storage count toward the eight-request budget.
 * Queue full/invalid/closing leaves out_request_id unchanged. */
int AppSettingsStore_Submit(AppSettingsStore *store, int operation,
        AppSettingsStartPage page, unsigned long tab_id,
        unsigned long generation, unsigned long *out_request_id);
/* Copied UTF-8 inputs: URL nonempty, title may be empty; both must fit with
 * their terminator. No URL interpretation or title truncation. UTC is Unix
 * seconds >= 0. Insert and oldest-ID pruning to 500 rows commit together. */
int AppSettingsStore_AddVisit(AppSettingsStore *store, const char *url,
        const char *title, __int64 visited_utc, unsigned long *out_request_id);
/* Latest first, or IDs strictly below a positive cursor; has_more reports
 * a seventeenth row. tab/generation are echoed only, as with Submit. */
int AppSettingsStore_ReadVisits(AppSettingsStore *store, __int64 before_id,
        unsigned long tab_id, unsigned long generation,
        unsigned long *out_request_id);
/* Literal substring of title/URL, ASCII case-insensitive; other UTF-8 exact.
 * At most 128 UTF-8 bytes; no SQL/LIKE wildcards. Empty query matches all.
 * Copied before admission; same cursor, queue and ownership as ReadVisits. */
int AppSettingsStore_SearchVisits(AppSettingsStore *store, const char *query,
        __int64 before_id, unsigned long tab_id, unsigned long generation,
        unsigned long *out_request_id);
int AppSettingsStore_ClearVisits(AppSettingsStore *store, unsigned long tab_id,
        unsigned long generation, unsigned long *out_request_id);
/* Delete one stable positive ID. Missing IDs are idempotent no-ops.
 * Does not affect Browser navigation stacks or other application tables. */
int AppSettingsStore_DeleteVisit(AppSettingsStore *store, __int64 id,
        unsigned long tab_id, unsigned long generation,
        unsigned long *out_request_id);
/* id=0 inserts a queued record and returns its generated ID after COMMIT.
 * Updates preserve immutable URL/path/time. All data is copied on admission.
 * Recovery marks unfinished records INTERRUPTED, never touches their files. */
int AppSettingsStore_WriteDownload(AppSettingsStore *store,
        const AppDownloadRecord *record, unsigned long *out_request_id);
int AppSettingsStore_ReadDownloads(AppSettingsStore *store, __int64 before_id,
        unsigned long tab_id, unsigned long generation,
        unsigned long *out_request_id);
/* Only terminal records. Never deletes downloaded or temporary files. */
int AppSettingsStore_ClearDownloads(AppSettingsStore *store,
        unsigned long tab_id, unsigned long generation,
        unsigned long *out_request_id);
/* Stable positive ID; terminal rows only. Missing/active IDs are no-ops.
 * COMMIT acknowledgement and routing match Clear. Never touches files. */
int AppSettingsStore_DeleteDownload(AppSettingsStore *store, __int64 id,
        unsigned long tab_id, unsigned long generation,
        unsigned long *out_request_id);
/* Poll transfers the heap snapshot (successful visits LOAD only). Release
 * every consumed/discarded result before reusing it. Idempotent on an
 * initialized result; do not shallow-copy an owned snapshot. No DLL calls. */
void AppSettingsResult_Release(AppSettingsResult *result);
/* One nonblocking FIFO result per poll. PENDING leaves output unchanged. */
int AppSettingsStore_Poll(AppSettingsStore *store, AppSettingsResult *out);
int AppSettingsStore_ListInstalled(AppSettingsStore *store,unsigned long tab_id,
        unsigned long *request);
/* Stop admission and drain accepted jobs. No UI wait, TerminateThread or
 * cross-thread PDb_Cancel. Poll can continue during drain. TryDestroy returns
 * PENDING until the worker has closed the DB/DLL, then discards unpolled
 * results, frees their snapshots, releases the service and sets *store=NULL. */
int AppSettingsStore_RequestClose(AppSettingsStore *store);
int AppSettingsStore_TryDestroy(AppSettingsStore **store);
/* Runtime worker only, synchronous copied RPC to the SAME database owner.
 * Caller waits off UI. No provider transaction/background write survives it.
 * Runtime must finish before this store is closed/destroyed. */
int AppSettingsStore_InstallCall(AppSettingsStore *store, AppInstallCall *call);
/* Standalone one-shot visit insert into existing <exe_dir>\positron.db.
 * Opens briefly, inserts into app_visits, prunes to 500, and closes.
 * Safe no-op (returns non-zero) if positron.db does not exist or is busy. */
int AppSettingsStore_RecordVisitDirect(const char *url, const char *title,
        __int64 visited_utc);

#ifdef _DEBUG
int AppSettingsStore_DebugCheck(void);
int AppVisitStore_DebugLiveCheck(int mode);
#endif
#endif
