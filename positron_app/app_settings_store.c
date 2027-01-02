#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "app_settings_store.h"
#include "app_debug.h"
#include "app_url_router.h"
#include "app_runtime_db_retry.h"

/* No import library dependency until the DB production device gates pass. */
typedef struct AppSettingsDbApi {
    int (*open)(const char *, int, PDbHandle *, PDbErrorInfo *);
    void (*close)(PDbHandle);
    int (*prepare)(PDbHandle, const char *, PDbStmtHandle *);
    int (*bind_text)(PDbStmtHandle, int, const char *, int);
    int (*bind_int)(PDbStmtHandle, int, __int64);
    int (*step)(PDbStmtHandle);
    int (*finalize)(PDbStmtHandle);
    int (*column_type)(PDbStmtHandle, int);
    __int64 (*column_int)(PDbStmtHandle, int);
    const char *(*column_text)(PDbStmtHandle, int);
    int (*column_bytes)(PDbStmtHandle, int);
    int (*begin)(PDbHandle);
    int (*commit)(PDbHandle);
    int (*rollback)(PDbHandle);
    int (*migration)(PDbHandle, int, const char *);
    int (*error)(PDbHandle, PDbErrorInfo *);
    int (*state)(PDbHandle, PDbConnectionState *);
} AppSettingsDbApi;

typedef struct AppSettingsJob {
    unsigned long request_id;
    unsigned long tab_id;
    unsigned long generation;
    int operation;
    AppSettingsStartPage start_page;
    int full_values;
    AppSettingsValues values;
    __int64 before_id;
    __int64 visited_utc;
    char url[APP_VISITS_URL_MAX];
    char title[APP_VISITS_TITLE_MAX];
    AppDownloadRecord download;
} AppSettingsJob;

struct AppSettingsStore {
    DWORD owner_thread;
    HANDLE worker;
    HANDLE wake;
    CRITICAL_SECTION lock;
    HWND notify_hwnd;
    UINT notify_message;
    int closing;
    int shared_access;
    unsigned long sequence;
    int outstanding;
    int job_head;
    int job_count;
    int result_head;
    int result_count;
    HANDLE install_done;
    int install_state; /* 0 idle, 1 admitted, 2 settled awaiting caller copy */
    AppInstallCall install_job;
    AppSettingsJob jobs[APP_SETTINGS_QUEUE_MAX];
    /* Worker scratch stays on the heap alongside the bounded queue. */
    AppSettingsJob active_job;
    AppSettingsResult results[APP_SETTINGS_QUEUE_MAX];
    WCHAR dll_path[APP_SETTINGS_PATH_MAX];
    char database_path[APP_SETTINGS_PATH_MAX];
};

static const char g_settings_schema[] =
    "CREATE TABLE app_settings ("
    "id INTEGER PRIMARY KEY CHECK(id=1),"
    "schema_version INTEGER NOT NULL CHECK(schema_version=1),"
    "startup_page TEXT NOT NULL CHECK(startup_page IN ("
    "'positron://newtab','positron://welcome','positron://controls')));"
    "INSERT INTO app_settings VALUES(1,1,'positron://newtab');";

static const char g_settings_read_sql[] =
    "SELECT schema_version,startup_page FROM app_settings WHERE id=1";
static const char g_settings_write_sql[] =
    "UPDATE app_settings SET startup_page=?1 WHERE id=1 AND schema_version=1";
static const char g_settings_exists_sql[] =
    "SELECT count(*) FROM sqlite_master WHERE type='table' "
    "AND name='app_settings'";

/* Keep the v1 row for the existing fixed-page UI adapter. Full preferences
 * have one owner and one versioned table; migration copies the old choice. */
static const char g_preferences_schema[] =
    "CREATE TABLE app_preferences (id INTEGER PRIMARY KEY CHECK(id=1),"
    "startup_url TEXT NOT NULL CHECK(length(startup_url)>0 AND length(startup_url)<2048),"
    "language INTEGER NOT NULL CHECK(language BETWEEN 0 AND 2),"
    "javascript_enabled INTEGER NOT NULL CHECK(javascript_enabled IN (0,1)));"
    "INSERT INTO app_preferences SELECT id,startup_page,0,1 FROM app_settings;";
static const char g_preferences_exists_sql[] =
    "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='app_preferences'";
static const char g_preferences_read_sql[] =
    "SELECT startup_url,language,javascript_enabled FROM app_preferences WHERE id=1";
static const char g_preferences_write_sql[] =
    "UPDATE app_preferences SET startup_url=?1,language=?2,javascript_enabled=?3 WHERE id=1";
static const char g_preferences_legacy_write_sql[] =
    "UPDATE app_preferences SET startup_url=?1 WHERE id=1";

static const char g_preferences_ui_schema[] =
    "CREATE TABLE app_preferences_ui (id INTEGER PRIMARY KEY CHECK(id=1),"
    "sip_auto_enabled INTEGER NOT NULL CHECK(sip_auto_enabled IN (0,1)),"
    "sip_avoid_enabled INTEGER NOT NULL CHECK(sip_avoid_enabled IN (0,1)));"
    "INSERT INTO app_preferences_ui VALUES(1,1,1);";
static const char g_preferences_ui_read_sql[] =
    "SELECT sip_auto_enabled,sip_avoid_enabled FROM app_preferences_ui WHERE id=1";
static const char g_preferences_ui_write_sql[] =
    "UPDATE app_preferences_ui SET sip_auto_enabled=?1,sip_avoid_enabled=?2 WHERE id=1";

static const char g_preferences_viewport_schema[] =
    "CREATE TABLE app_preferences_viewport (id INTEGER PRIMARY KEY CHECK(id=1),"
    "viewport_scale_pct INTEGER NOT NULL CHECK(viewport_scale_pct IN (0,100,125,150,200)));"
    "INSERT INTO app_preferences_viewport VALUES(1,0);";
static const char g_preferences_viewport_read_sql[] =
    "SELECT viewport_scale_pct FROM app_preferences_viewport WHERE id=1";
static const char g_preferences_viewport_write_sql[] =
    "UPDATE app_preferences_viewport SET viewport_scale_pct=?1 WHERE id=1";

static const char g_preferences_instance_schema[] =
    "CREATE TABLE app_preferences_instance (id INTEGER PRIMARY KEY CHECK(id=1),"
    "allow_multi_instance INTEGER NOT NULL CHECK(allow_multi_instance IN (0,1)));"
    "INSERT INTO app_preferences_instance VALUES(1,0);";
static const char g_preferences_instance_read_sql[] =
    "SELECT allow_multi_instance FROM app_preferences_instance WHERE id=1";
static const char g_preferences_instance_write_sql[] =
    "UPDATE app_preferences_instance SET allow_multi_instance=?1 WHERE id=1";

static const char g_visits_exists_sql[] =
    "SELECT count(*) FROM sqlite_master WHERE type='table' "
    "AND name='app_visits'";
static const char g_visits_schema[] =
    "CREATE TABLE app_visits (id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "url TEXT,title TEXT,visited_utc INTEGER);";
static const char g_visits_add_sql[] =
    "INSERT INTO app_visits(url,title,visited_utc) VALUES(?1,?2,?3)";
static const char g_visits_prune_sql[] =
    "DELETE FROM app_visits WHERE id IN "
    "(SELECT id FROM app_visits ORDER BY id DESC LIMIT -1 OFFSET 500)";
static const char g_visits_read_sql[] =
    "SELECT id,visited_utc,url,title FROM app_visits "
    "WHERE (?1=0 OR id<?1) ORDER BY id DESC LIMIT 17";
static const char g_visits_clear_sql[] = "DELETE FROM app_visits";
static const char g_visits_delete_sql[] = "DELETE FROM app_visits WHERE id=?1";
static const char g_visits_search_sql[] =
    "SELECT id,visited_utc,url,title FROM app_visits "
    "WHERE (?1=0 OR id<?1) AND "
    "(instr(lower(url),lower(?2))>0 OR instr(lower(title),lower(?2))>0) "
    "ORDER BY id DESC LIMIT 17";

static const char g_downloads_schema[] =
    "CREATE TABLE app_downloads(id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "created_utc INTEGER NOT NULL,url TEXT NOT NULL,final_url TEXT NOT NULL,"
    "path TEXT NOT NULL,temporary TEXT NOT NULL,state INTEGER NOT NULL,"
    "received INTEGER NOT NULL,total INTEGER NOT NULL,http_status INTEGER NOT NULL,"
    "error INTEGER NOT NULL);";
static const char g_downloads_exists_sql[] =
    "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='app_downloads'";
static const char g_downloads_select[] =
    "SELECT id,created_utc,received,total,state,http_status,error,url,final_url,path,temporary "
    "FROM app_downloads WHERE (?1=0 OR id<?1) ORDER BY id DESC LIMIT 17";
static const char g_downloads_insert[] =
    "INSERT INTO app_downloads(created_utc,url,final_url,path,temporary,state,received,"
    "total,http_status,error) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10)";
static const char g_downloads_update[] =
    "UPDATE app_downloads SET final_url=?3,temporary=?5,state=?6,received=?7,"
    "total=?8,http_status=?9,error=?10 WHERE id=?11 AND created_utc=?1 AND url=?2 "
    "AND path=?4 AND state<3";

void AppSettingsResult_Release(AppSettingsResult *result)
{
    if (result == NULL) return;
    free(result->visits);
    result->visits = NULL;
    free(result->download);
    free(result->downloads);
    result->download = NULL;
    result->downloads = NULL;
}

/* Reject embedded NULs, overlong encodings, surrogates and non-Unicode
 * scalar values. bytes excludes the terminator and is already bounded. */
static int app_visits_utf8(const char *text, int bytes)
{
    int index;
    int more;
    unsigned int code;
    unsigned int minimum;
    unsigned char ch;

    index = 0;
    while (index < bytes) {
        ch = (unsigned char) text[index++];
        if (ch == 0) return 0;
        if (ch < 0x80) continue;
        if (ch >= 0xc2 && ch <= 0xdf) {
            more = 1; code = ch & 0x1f; minimum = 0x80;
        } else if (ch >= 0xe0 && ch <= 0xef) {
            more = 2; code = ch & 0x0f; minimum = 0x800;
        } else if (ch >= 0xf0 && ch <= 0xf4) {
            more = 3; code = ch & 7; minimum = 0x10000;
        } else return 0;
        if (more > bytes - index) return 0;
        while (more-- != 0) {
            ch = (unsigned char) text[index++];
            if ((ch & 0xc0) != 0x80) return 0;
            code = (code << 6) | (ch & 0x3f);
        }
        if (code < minimum || code > 0x10ffff ||
                (code >= 0xd800 && code <= 0xdfff)) return 0;
    }
    return 1;
}

static int app_visits_input(const char *text, int capacity, int nonempty)
{
    int bytes;

    if (text == NULL) return 0;
    for (bytes = 0; bytes < capacity && text[bytes] != '\0'; ++bytes) { }
    return bytes < capacity && (!nonempty || bytes != 0) &&
            app_visits_utf8(text, bytes);
}

const char *AppSettingsStore_StartPageUrl(AppSettingsStartPage page)
{
    switch (page) {
    case APP_SETTINGS_START_NEWTAB: return "positron://newtab";
    case APP_SETTINGS_START_WELCOME: return "positron://welcome";
    case APP_SETTINGS_START_CONTROLS: return "positron://controls";
    default: return NULL;
    }
}

void AppSettingsValues_Default(AppSettingsValues *values)
{
    if (values == NULL) return;
    memset(values, 0, sizeof(*values));
    strcpy(values->startup_url, "positron://newtab");
    values->language = APP_SETTINGS_LANGUAGE_SYSTEM;
    values->javascript_enabled = 1;
    values->sip_auto_enabled = 1;
    values->sip_avoid_enabled = 1;
    values->viewport_scale_pct = 0;
    values->allow_multi_instance = 0;
}

static int app_settings_viewport_scale_valid(int pct)
{
    return pct == 0 || pct == 100 || pct == 125 || pct == 150 || pct == 200;
}

int AppSettingsValues_Normalize(const AppSettingsValues *input,
        AppSettingsValues *output)
{
    AppSettingsValues normalized;
    AppUrlSchemeKind scheme;
    const char *url;
    int page;
    int valid;

    if (input == NULL || output == NULL ||
            input->language < APP_SETTINGS_LANGUAGE_SYSTEM ||
            input->language > APP_SETTINGS_LANGUAGE_CHINESE ||
            (input->javascript_enabled != 0 && input->javascript_enabled != 1) ||
            (input->sip_auto_enabled != 0 && input->sip_auto_enabled != 1) ||
            (input->sip_avoid_enabled != 0 && input->sip_avoid_enabled != 1) ||
            !app_settings_viewport_scale_valid(input->viewport_scale_pct) ||
            (input->allow_multi_instance != 0 && input->allow_multi_instance != 1) ||
            !app_visits_input(input->startup_url, APP_VISITS_URL_MAX, 1))
        return APP_SETTINGS_INVALID;
    normalized = *input;
    valid = 0;
    for (page = APP_SETTINGS_START_NEWTAB; page <= APP_SETTINGS_START_CONTROLS;
            ++page) {
        url = AppSettingsStore_StartPageUrl((AppSettingsStartPage) page);
        if (!strcmp(input->startup_url, url)) valid = 1;
    }
    scheme = AppUrlRouter_ClassifyScheme(input->startup_url);
    if (!valid && (scheme == APP_URL_SCHEME_HTTP || scheme == APP_URL_SCHEME_HTTPS))
        valid = AppUrlRouter_ResolveNetworkReference(NULL, input->startup_url,
                normalized.startup_url, sizeof(normalized.startup_url)) == 0;
    if (!valid) return APP_SETTINGS_INVALID;
    *output = normalized;
    return APP_SETTINGS_OK;
}

static void app_settings_result_init(AppSettingsResult *result,
        const AppSettingsJob *job)
{
    memset(result, 0, sizeof(*result));
    result->request_id = job->request_id;
    result->tab_id = job->tab_id;
    result->generation = job->generation;
    result->operation = job->operation;
    result->start_page = APP_SETTINGS_START_NEWTAB;
    AppSettingsValues_Default(&result->values);
    result->error.size = sizeof(result->error);
    result->error.version = PDB_ERROR_INFO_VERSION;
    result->state.size = sizeof(result->state);
    result->state.version = PDB_CONNECTION_STATE_VERSION;
}

static int app_settings_db_load(HMODULE module, AppSettingsDbApi *api)
{
    /* Preserve the public cdecl calling convention (not WINAPI). */
    api->open = (int (*)(const char *, int, PDbHandle *, PDbErrorInfo *))
            GetProcAddress(module, TEXT("PDb_OpenUtf8Ex"));
    api->close = (void (*)(PDbHandle))
            GetProcAddress(module, TEXT("PDb_Close"));
    api->prepare = (int (*)(PDbHandle, const char *, PDbStmtHandle *))
            GetProcAddress(module, TEXT("PDb_Prepare"));
    api->bind_text = (int (*)(PDbStmtHandle, int, const char *, int))
            GetProcAddress(module, TEXT("PDb_BindText"));
    api->bind_int = (int (*)(PDbStmtHandle, int, __int64))
            GetProcAddress(module, TEXT("PDb_BindInt64"));
    api->step = (int (*)(PDbStmtHandle))
            GetProcAddress(module, TEXT("PDb_Step"));
    api->finalize = (int (*)(PDbStmtHandle))
            GetProcAddress(module, TEXT("PDb_Finalize"));
    api->column_type = (int (*)(PDbStmtHandle, int))
            GetProcAddress(module, TEXT("PDb_ColumnType"));
    api->column_int = (__int64 (*)(PDbStmtHandle, int))
            GetProcAddress(module, TEXT("PDb_ColumnInt64"));
    api->column_text = (const char *(*)(PDbStmtHandle, int))
            GetProcAddress(module, TEXT("PDb_ColumnText"));
    api->column_bytes = (int (*)(PDbStmtHandle, int))
            GetProcAddress(module, TEXT("PDb_ColumnBytes"));
    api->begin = (int (*)(PDbHandle))
            GetProcAddress(module, TEXT("PDb_Begin"));
    api->commit = (int (*)(PDbHandle))
            GetProcAddress(module, TEXT("PDb_Commit"));
    api->rollback = (int (*)(PDbHandle))
            GetProcAddress(module, TEXT("PDb_Rollback"));
    api->migration = (int (*)(PDbHandle, int, const char *))
            GetProcAddress(module, TEXT("PDb_ApplyMigration"));
    api->error = (int (*)(PDbHandle, PDbErrorInfo *))
            GetProcAddress(module, TEXT("PDb_GetErrorInfo"));
    api->state = (int (*)(PDbHandle, PDbConnectionState *))
            GetProcAddress(module, TEXT("PDb_GetConnectionState"));
    app_db_native_step=api->step;
    app_db_native_prepare=api->prepare;
    app_db_native_begin=api->begin;
    app_db_native_commit=api->commit;
    if(api->step) api->step=app_db_retry_step;
    if(api->prepare) api->prepare=app_db_retry_prepare;
    if(api->begin) api->begin=app_db_retry_begin;
    if(api->commit) api->commit=app_db_retry_commit;
    return api->open != NULL && api->close != NULL &&
            api->prepare != NULL && api->bind_text != NULL && api->bind_int != NULL &&
            api->step != NULL && api->finalize != NULL &&
            api->column_type != NULL && api->column_int != NULL &&
            api->column_text != NULL && api->column_bytes != NULL &&
            api->begin != NULL && api->commit != NULL &&
            api->rollback != NULL && api->migration != NULL &&
            api->error != NULL && api->state != NULL;
}

static void app_settings_db_failure(AppSettingsDbApi *api, PDbHandle db,
        int rc, AppSettingsResult *result)
{
    result->result = APP_SETTINGS_DB_FAILED;
    result->db_result = rc;
    (void) api->error(db, &result->error);
}

static int app_settings_open_retry(AppSettingsDbApi *api,const char *path,
        PDbHandle *db,PDbErrorInfo *error)
{
    int rc,attempt;
    for(attempt=0;;++attempt) {
        rc=api->open(path,PDB_OPEN_LOCAL_FULL_SQL,db,error);
        if(rc==PDB_OK || (rc!=PDB_BUSY && error->category!=PDB_ERROR_CATEGORY_BUSY) || attempt==2) return rc;
        Sleep(25);
    }
}

static void app_settings_finish_statement(AppSettingsDbApi *api,
        PDbHandle db, PDbStmtHandle statement, AppSettingsResult *result)
{
    int rc;

    if (statement == NULL) return;
    rc = api->finalize(statement);
    if (rc != PDB_OK && result->result == APP_SETTINGS_OK)
        app_settings_db_failure(api, db, rc, result);
}

static void app_settings_read_legacy(AppSettingsDbApi *api, PDbHandle db,
        AppSettingsResult *result)
{
    PDbStmtHandle statement;
    const char *text;
    const char *url;
    int bytes;
    int page;
    int matched;
    int rc;

    statement = NULL;
    rc = api->prepare(db, g_settings_read_sql, &statement);
    if (rc == PDB_OK) rc = api->step(statement);
    if (rc != PDB_STEP_ROW) {
        if (rc == PDB_STEP_DONE) result->result = APP_SETTINGS_BAD_DATA;
        else app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        return;
    }
    if (api->column_type(statement, 0) != PDB_VALUE_INTEGER ||
            api->column_int(statement, 0) != 1 ||
            api->column_type(statement, 1) != PDB_VALUE_TEXT) {
        result->result = APP_SETTINGS_BAD_DATA;
    } else {
        text = api->column_text(statement, 1);
        bytes = api->column_bytes(statement, 1);
        matched = 0;
        for (page = APP_SETTINGS_START_NEWTAB;
                page <= APP_SETTINGS_START_CONTROLS; ++page) {
            url = AppSettingsStore_StartPageUrl((AppSettingsStartPage) page);
            if (text != NULL && bytes == (int) strlen(url) &&
                    memcmp(text, url, (size_t) bytes) == 0) {
                result->start_page = (AppSettingsStartPage) page;
                matched = 1;
                break;
            }
        }
        if (!matched) result->result = APP_SETTINGS_BAD_DATA;
    }
    if (result->result == APP_SETTINGS_OK) {
        rc = api->step(statement);
        if (rc == PDB_STEP_ROW) result->result = APP_SETTINGS_BAD_DATA;
        else if (rc != PDB_STEP_DONE)
            app_settings_db_failure(api, db, rc, result);
    }
    app_settings_finish_statement(api, db, statement, result);
}

static void app_settings_read(AppSettingsDbApi *api, PDbHandle db,
        AppSettingsResult *result)
{
    PDbStmtHandle statement;
    AppSettingsValues values;
    AppSettingsValues normalized;
    const char *text;
    __int64 language;
    __int64 javascript;
    __int64 sip_auto;
    __int64 sip_avoid;
    __int64 viewport_scale;
    __int64 allow_multi;
    int bytes;
    int rc;

    app_settings_read_legacy(api, db, result);
    if (result->result != APP_SETTINGS_OK) return;
    statement = NULL;
    rc = api->prepare(db, g_preferences_read_sql, &statement);
    if (rc == PDB_OK) rc = api->step(statement);
    if (rc != PDB_STEP_ROW) {
        if (rc == PDB_STEP_DONE) result->result = APP_SETTINGS_BAD_DATA;
        else app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        return;
    }
    AppSettingsValues_Default(&values);
    text = api->column_text(statement, 0);
    bytes = api->column_bytes(statement, 0);
    language = api->column_int(statement, 1);
    javascript = api->column_int(statement, 2);
    if (api->column_type(statement, 0) != PDB_VALUE_TEXT || text == NULL ||
            bytes <= 0 || bytes >= APP_VISITS_URL_MAX ||
            memchr(text, '\0', (size_t) bytes) != NULL ||
            api->column_type(statement, 1) != PDB_VALUE_INTEGER ||
            language < 0 || language > 2 ||
            api->column_type(statement, 2) != PDB_VALUE_INTEGER ||
            (javascript != 0 && javascript != 1)) {
        result->result = APP_SETTINGS_BAD_DATA;
    } else {
        memcpy(values.startup_url, text, (size_t) bytes);
        values.startup_url[bytes] = '\0';
        values.language = (AppSettingsLanguage) language;
        values.javascript_enabled = (int) javascript;
    }
    if (result->result == APP_SETTINGS_OK) {
        rc = api->step(statement);
        if (rc == PDB_STEP_ROW) result->result = APP_SETTINGS_BAD_DATA;
        else if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
    }
    app_settings_finish_statement(api, db, statement, result);
    if (result->result != APP_SETTINGS_OK) return;
    statement = NULL;
    rc = api->prepare(db, g_preferences_ui_read_sql, &statement);
    if (rc == PDB_OK) rc = api->step(statement);
    if (rc != PDB_STEP_ROW) {
        if (rc == PDB_STEP_DONE) result->result = APP_SETTINGS_BAD_DATA;
        else app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        return;
    }
    sip_auto = api->column_int(statement, 0);
    sip_avoid = api->column_int(statement, 1);
    if (api->column_type(statement, 0) != PDB_VALUE_INTEGER ||
            (sip_auto != 0 && sip_auto != 1) ||
            api->column_type(statement, 1) != PDB_VALUE_INTEGER ||
            (sip_avoid != 0 && sip_avoid != 1)) {
        result->result = APP_SETTINGS_BAD_DATA;
    } else {
        values.sip_auto_enabled = (int) sip_auto;
        values.sip_avoid_enabled = (int) sip_avoid;
    }
    if (result->result == APP_SETTINGS_OK) {
        rc = api->step(statement);
        if (rc == PDB_STEP_ROW) result->result = APP_SETTINGS_BAD_DATA;
        else if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
    }
    app_settings_finish_statement(api, db, statement, result);
    if (result->result != APP_SETTINGS_OK) return;
    statement = NULL;
    rc = api->prepare(db, g_preferences_viewport_read_sql, &statement);
    if (rc == PDB_OK) rc = api->step(statement);
    if (rc != PDB_STEP_ROW) {
        if (rc == PDB_STEP_DONE) result->result = APP_SETTINGS_BAD_DATA;
        else app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        return;
    }
    viewport_scale = api->column_int(statement, 0);
    if (api->column_type(statement, 0) != PDB_VALUE_INTEGER ||
            !app_settings_viewport_scale_valid((int) viewport_scale)) {
        result->result = APP_SETTINGS_BAD_DATA;
    } else {
        values.viewport_scale_pct = (int) viewport_scale;
    }
    if (result->result == APP_SETTINGS_OK) {
        rc = api->step(statement);
        if (rc == PDB_STEP_ROW) result->result = APP_SETTINGS_BAD_DATA;
        else if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
    }
    app_settings_finish_statement(api, db, statement, result);
    if (result->result != APP_SETTINGS_OK) return;
    statement = NULL;
    rc = api->prepare(db, g_preferences_instance_read_sql, &statement);
    if (rc == PDB_OK) rc = api->step(statement);
    if (rc != PDB_STEP_ROW) {
        if (rc == PDB_STEP_DONE) result->result = APP_SETTINGS_BAD_DATA;
        else app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        return;
    }
    allow_multi = api->column_int(statement, 0);
    if (api->column_type(statement, 0) != PDB_VALUE_INTEGER ||
            (allow_multi != 0 && allow_multi != 1)) {
        result->result = APP_SETTINGS_BAD_DATA;
    } else {
        values.allow_multi_instance = (int) allow_multi;
        if (AppSettingsValues_Normalize(&values, &normalized) != APP_SETTINGS_OK ||
                strcmp(values.startup_url, normalized.startup_url))
            result->result = APP_SETTINGS_BAD_DATA;
        else result->values = values;
    }
    if (result->result == APP_SETTINGS_OK) {
        rc = api->step(statement);
        if (rc == PDB_STEP_ROW) result->result = APP_SETTINGS_BAD_DATA;
        else if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
    }
    app_settings_finish_statement(api, db, statement, result);
}

static unsigned int app_settings_probe_tables(AppSettingsDbApi *api, PDbHandle db,
        AppSettingsResult *result)
{
    static const char sql[] =
        "SELECT name FROM sqlite_master WHERE type='table' AND name IN ("
        "'app_settings','app_visits','app_preferences','app_downloads',"
        "'app_installs','app_update_attempts','app_update_revisions',"
        "'app_preferences_ui','app_preferences_viewport',"
        "'app_preferences_instance')";
    PDbStmtHandle statement;
    unsigned int mask;
    int rc;

    statement = NULL;
    mask = 0;
    rc = api->prepare(db, sql, &statement);
    if (rc == PDB_OK) {
        for (;;) {
            const char *name;
            int bytes;

            rc = api->step(statement);
            if (rc == PDB_STEP_DONE) break;
            if (rc != PDB_STEP_ROW) {
                app_settings_db_failure(api, db, rc, result);
                break;
            }
            if (api->column_type(statement, 0) != PDB_VALUE_TEXT) {
                result->result = APP_SETTINGS_BAD_DATA;
                break;
            }
            name = api->column_text(statement, 0);
            bytes = api->column_bytes(statement, 0);
            if (name == NULL || bytes < 1) {
                result->result = APP_SETTINGS_BAD_DATA;
                break;
            }
            if (bytes == 12 && !memcmp(name, "app_settings", 12)) mask |= 1U;
            else if (bytes == 10 && !memcmp(name, "app_visits", 10)) mask |= 2U;
            else if (bytes == 15 && !memcmp(name, "app_preferences", 15)) mask |= 4U;
            else if (bytes == 13 && !memcmp(name, "app_downloads", 13)) mask |= 8U;
            else if (bytes == 12 && !memcmp(name, "app_installs", 12)) mask |= 16U;
            else if (bytes == 19 && !memcmp(name, "app_update_attempts", 19)) mask |= 32U;
            else if (bytes == 20 && !memcmp(name, "app_update_revisions", 20)) mask |= 64U;
            else if (bytes == 18 && !memcmp(name, "app_preferences_ui", 18)) mask |= 128U;
            else if (bytes == 24 && !memcmp(name, "app_preferences_viewport", 24)) mask |= 256U;
            else if (bytes == 24 && !memcmp(name, "app_preferences_instance", 24)) mask |= 512U;
        }
    } else {
        app_settings_db_failure(api, db, rc, result);
    }
    app_settings_finish_statement(api, db, statement, result);
    return mask;
}

static void app_settings_initialize(AppSettingsDbApi *api, PDbHandle db,
        AppSettingsResult *result)
{
    char script[4096];
    unsigned int tables;
    int exists;
    int visits_exist;
    int preferences_exist;
    int downloads_exist;
    int installs_exist;
    int attempts_exist;
    int revisions_exist;
    int preferences_ui_exist;
    int preferences_viewport_exist;
    int preferences_instance_exist;
    int rc;

    (void) g_settings_exists_sql;
    (void) g_preferences_exists_sql;
    (void) g_visits_exists_sql;
    (void) g_downloads_exists_sql;
    tables = app_settings_probe_tables(api, db, result);
    if (result->result != APP_SETTINGS_OK) return;
    exists = (tables & 1U) != 0;
    visits_exist = (tables & 2U) != 0;
    preferences_exist = (tables & 4U) != 0;
    downloads_exist = (tables & 8U) != 0;
    installs_exist = (tables & 16U) != 0;
    attempts_exist = (tables & 32U) != 0;
    revisions_exist = (tables & 64U) != 0;
    preferences_ui_exist = (tables & 128U) != 0;
    preferences_viewport_exist = (tables & 256U) != 0;
    preferences_instance_exist = (tables & 512U) != 0;
    if (attempts_exist != revisions_exist || (attempts_exist && !installs_exist)) {
        result->result=APP_SETTINGS_BAD_DATA; return;
    }
    if ((visits_exist && !exists) || (preferences_exist && (!exists || !visits_exist)) ||
            (downloads_exist && (!exists || !visits_exist || !preferences_exist)) ||
            (installs_exist && (!exists || !visits_exist || !preferences_exist || !downloads_exist)) ||
            (preferences_ui_exist && (!exists || !visits_exist || !preferences_exist ||
             !downloads_exist || !installs_exist || !attempts_exist)) ||
            (preferences_viewport_exist && !preferences_ui_exist) ||
            (preferences_instance_exist && !preferences_viewport_exist)) {
        result->result = APP_SETTINGS_BAD_DATA;
        return;
    }
    /* One migration sequence, no private DB metadata access. Legacy row and
     * visits remain intact; v3 adds the atomic preference snapshot; v7 adds UI SIP prefs;
     * v8 adds web viewport resolution scale; v9 adds multi-instance opt-in policy. */
    if (exists) {
        app_settings_read_legacy(api, db, result);
        if (result->result != APP_SETTINGS_OK) return;
    }
    script[0] = '\0';
    if (!exists) strcpy(script, g_settings_schema);
    if (!visits_exist) strcat(script, g_visits_schema);
    if (!preferences_exist) strcat(script, g_preferences_schema);
    if (!downloads_exist) strcat(script, g_downloads_schema);
    if (!installs_exist) {
        if (strlen(script)+strlen(AppInstallStore_Schema())>=sizeof(script)) {
            result->result=APP_SETTINGS_BAD_DATA; return;
        }
        strcat(script,AppInstallStore_Schema());
    }
    if (!attempts_exist) {
        if (strlen(script)+strlen(AppInstallStore_UpdateSchema())>=sizeof(script)) {
            result->result=APP_SETTINGS_BAD_DATA; return;
        }
        strcat(script,AppInstallStore_UpdateSchema());
    }
    if (!preferences_ui_exist) {
        if (strlen(script)+strlen(g_preferences_ui_schema)>=sizeof(script)) {
            result->result=APP_SETTINGS_BAD_DATA; return;
        }
        strcat(script,g_preferences_ui_schema);
    }
    if (!preferences_viewport_exist) {
        if (strlen(script)+strlen(g_preferences_viewport_schema)>=sizeof(script)) {
            result->result=APP_SETTINGS_BAD_DATA; return;
        }
        strcat(script,g_preferences_viewport_schema);
    }
    if (!preferences_instance_exist) {
        if (strlen(script)+strlen(g_preferences_instance_schema)>=sizeof(script)) {
            result->result=APP_SETTINGS_BAD_DATA; return;
        }
        strcat(script,g_preferences_instance_schema);
    }
    rc = api->migration(db, 9, script);
    if (rc != PDB_OK) {
        app_settings_db_failure(api, db, rc, result);
        return;
    }
    tables = app_settings_probe_tables(api, db, result);
    if (result->result != APP_SETTINGS_OK) return;
    if ((tables & (16U | 32U | 64U | 128U | 256U | 512U)) !=
            (16U | 32U | 64U | 128U | 256U | 512U)) {
        result->result = APP_SETTINGS_BAD_DATA;
        return;
    }
    app_settings_read(api, db, result);
    if (result->result == APP_SETTINGS_OK) {
        PDbStmtHandle recovery;

        recovery = NULL;
        rc = api->prepare(db, "UPDATE app_downloads SET state=6 WHERE state BETWEEN 0 AND 2", &recovery);
        if (rc == PDB_OK) rc = api->step(recovery);
        if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, recovery, result);
    }
}

static int app_visits_column_text(AppSettingsDbApi *api,
        PDbStmtHandle statement, int column, char *out, int capacity,
        int nonempty)
{
    const char *text;
    int bytes;

    if (api->column_type(statement, column) != PDB_VALUE_TEXT) return 0;
    text = api->column_text(statement, column);
    bytes = api->column_bytes(statement, column);
    if (text == NULL || bytes < 0 || bytes >= capacity ||
            (nonempty && bytes == 0) || !app_visits_utf8(text, bytes)) return 0;
    if (out != NULL) {
        memcpy(out, text, (size_t) bytes);
        out[bytes] = '\0';
    }
    return 1;
}

static void app_visits_read(AppSettingsDbApi *api, PDbHandle db,
        const AppSettingsJob *job, AppSettingsResult *result)
{
    PDbStmtHandle statement;
    AppVisitSnapshot *snapshot;
    AppVisitRecord *entry;
    __int64 id;
    __int64 previous;
    int rc;

    snapshot = (AppVisitSnapshot *) calloc(1, sizeof(*snapshot));
    if (snapshot == NULL) {
        result->result = APP_SETTINGS_PLATFORM_FAILED;
        return;
    }
    statement = NULL;
    previous = job->before_id;
    rc = api->prepare(db, job->operation == APP_VISITS_SEARCH ?
            g_visits_search_sql : g_visits_read_sql, &statement);
    if (rc == PDB_OK) rc = api->bind_int(statement, 1, job->before_id);
    if (rc == PDB_OK && job->operation == APP_VISITS_SEARCH)
        rc = api->bind_text(statement, 2, job->title, (int) strlen(job->title));
    if (rc == PDB_OK) rc = api->step(statement);
    while (rc == PDB_STEP_ROW) {
        id = api->column_int(statement, 0);
        entry = snapshot->count < APP_VISITS_PAGE_MAX ?
                &snapshot->entries[snapshot->count] : NULL;
        if (api->column_type(statement, 0) != PDB_VALUE_INTEGER || id <= 0 ||
                (previous != 0 && id >= previous) ||
                api->column_type(statement, 1) != PDB_VALUE_INTEGER ||
                api->column_int(statement, 1) < 0 ||
                !app_visits_column_text(api, statement, 2,
                    entry != NULL ? entry->url : NULL, APP_VISITS_URL_MAX, 1) ||
                !app_visits_column_text(api, statement, 3,
                    entry != NULL ? entry->title : NULL, APP_VISITS_TITLE_MAX, 0)) {
            result->result = APP_SETTINGS_BAD_DATA;
            break;
        }
        previous = id;
        if (entry == NULL) snapshot->has_more = 1;
        else {
            entry->id = id;
            entry->visited_utc = api->column_int(statement, 1);
            snapshot->count++;
        }
        rc = api->step(statement);
    }
    if (result->result == APP_SETTINGS_OK && rc != PDB_STEP_DONE)
        app_settings_db_failure(api, db, rc, result);
    app_settings_finish_statement(api, db, statement, result);
    if (result->result == APP_SETTINGS_OK) result->visits = snapshot;
    else free(snapshot);
}

static void app_visits_execute(AppSettingsDbApi *api, PDbHandle db,
        const char *sql, AppSettingsResult *result)
{
    PDbStmtHandle statement;
    int rc;

    statement = NULL;
    rc = api->prepare(db, sql, &statement);
    if (rc == PDB_OK) rc = api->step(statement);
    if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
    app_settings_finish_statement(api, db, statement, result);
}

static void app_visits_write(AppSettingsDbApi *api, PDbHandle db,
        const AppSettingsJob *job, AppSettingsResult *result)
{
    PDbStmtHandle statement;
    int rc;

    statement = NULL;
    rc = api->begin(db);
    if (rc != PDB_OK) {
        app_settings_db_failure(api, db, rc, result);
        return;
    }
    if (job->operation == APP_VISITS_ADD) {
        rc = api->prepare(db, g_visits_add_sql, &statement);
        if (rc == PDB_OK)
            rc = api->bind_text(statement, 1, job->url, (int) strlen(job->url));
        if (rc == PDB_OK)
            rc = api->bind_text(statement, 2, job->title, (int) strlen(job->title));
        if (rc == PDB_OK) rc = api->bind_int(statement, 3, job->visited_utc);
        if (rc == PDB_OK) rc = api->step(statement);
        if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        if (result->result == APP_SETTINGS_OK)
            app_visits_execute(api, db, g_visits_prune_sql, result);
    } else if (job->operation == APP_VISITS_DELETE) {
        rc = api->prepare(db, g_visits_delete_sql, &statement);
        if (rc == PDB_OK) rc = api->bind_int(statement, 1, job->before_id);
        if (rc == PDB_OK) rc = api->step(statement);
        if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
    } else app_visits_execute(api, db, g_visits_clear_sql, result);
    if (result->result == APP_SETTINGS_OK) {
        rc = api->commit(db);
        if (rc != PDB_OK) app_settings_db_failure(api, db, rc, result);
    }
}

static void app_downloads_write(AppSettingsDbApi *api, PDbHandle db,
        const AppSettingsJob *job, AppSettingsResult *result)
{
    const AppDownloadRecord *record;
    AppDownloadRecord *saved;
    PDbStmtHandle statement;
    int rc;

    record = &job->download;
    saved = (AppDownloadRecord *) malloc(sizeof(*saved));
    if (saved == NULL) { result->result = APP_SETTINGS_PLATFORM_FAILED; return; }
    *saved = *record;
    statement = NULL;
    rc = api->begin(db);
    if (rc == PDB_OK) rc = api->prepare(db, record->id == 0 ?
            g_downloads_insert : g_downloads_update, &statement);
    if (rc == PDB_OK) rc = api->bind_int(statement, 1, record->created_utc);
    if (rc == PDB_OK) rc = api->bind_text(statement, 2, record->url, (int) strlen(record->url));
    if (rc == PDB_OK) rc = api->bind_text(statement, 3, record->final_url, (int) strlen(record->final_url));
    if (rc == PDB_OK) rc = api->bind_text(statement, 4, record->path, (int) strlen(record->path));
    if (rc == PDB_OK) rc = api->bind_text(statement, 5, record->temporary, (int) strlen(record->temporary));
    if (rc == PDB_OK) rc = api->bind_int(statement, 6, record->state);
    if (rc == PDB_OK) rc = api->bind_int(statement, 7, record->received);
    if (rc == PDB_OK) rc = api->bind_int(statement, 8, record->total);
    if (rc == PDB_OK) rc = api->bind_int(statement, 9, record->http_status);
    if (rc == PDB_OK) rc = api->bind_int(statement, 10, record->error);
    if (record->id != 0 && rc == PDB_OK) rc = api->bind_int(statement, 11, record->id);
    if (rc == PDB_OK) rc = api->step(statement);
    if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
    app_settings_finish_statement(api, db, statement, result);
    statement = NULL;
    if (result->result == APP_SETTINGS_OK) {
        rc = api->prepare(db, record->id == 0 ? "SELECT last_insert_rowid()" :
                "SELECT changes()", &statement);
        if (rc == PDB_OK) rc = api->step(statement);
        if (rc != PDB_STEP_ROW) app_settings_db_failure(api, db, rc, result);
        else if (api->column_type(statement, 0) != PDB_VALUE_INTEGER ||
                api->column_int(statement, 0) <= 0 ||
                (record->id != 0 && api->column_int(statement, 0) != 1))
            result->result = APP_SETTINGS_BAD_DATA;
        else if (record->id == 0) saved->id = api->column_int(statement, 0);
        app_settings_finish_statement(api, db, statement, result);
    }
    if (result->result == APP_SETTINGS_OK && record->state >= APP_DOWNLOAD_COMPLETE)
        app_visits_execute(api, db, "DELETE FROM app_downloads WHERE state>=3 AND id IN "
                "(SELECT id FROM app_downloads WHERE state>=3 ORDER BY id DESC LIMIT -1 OFFSET 500)", result);
    if (result->result == APP_SETTINGS_OK) {
        rc = api->commit(db);
        if (rc != PDB_OK) app_settings_db_failure(api, db, rc, result);
    }
    if (result->result == APP_SETTINGS_OK) result->download = saved;
    else free(saved);
}

static void app_downloads_read(AppSettingsDbApi *api, PDbHandle db,
        const AppSettingsJob *job, AppSettingsResult *result)
{
    AppDownloadSnapshot *snapshot;
    AppDownloadRecord *record;
    PDbStmtHandle statement;
    __int64 previous;
    int rc;
    int column;

    snapshot = (AppDownloadSnapshot *) calloc(1, sizeof(*snapshot));
    if (snapshot == NULL) { result->result = APP_SETTINGS_PLATFORM_FAILED; return; }
    previous = job->before_id;
    statement = NULL;
    rc = api->prepare(db, g_downloads_select, &statement);
    if (rc == PDB_OK) rc = api->bind_int(statement, 1, previous);
    if (rc == PDB_OK) rc = api->step(statement);
    while (rc == PDB_STEP_ROW) {
        if (snapshot->count == APP_DOWNLOAD_PAGE_MAX) {
            snapshot->has_more = 1;
            rc = PDB_STEP_DONE;
            break;
        }
        record = &snapshot->entries[snapshot->count];
        for (column = 0; column < 7; ++column)
            if (api->column_type(statement, column) != PDB_VALUE_INTEGER) break;
        record->id = api->column_int(statement, 0);
        record->created_utc = api->column_int(statement, 1);
        record->received = api->column_int(statement, 2);
        record->total = api->column_int(statement, 3);
        record->state = (int) api->column_int(statement, 4);
        record->http_status = (int) api->column_int(statement, 5);
        record->error = (int) api->column_int(statement, 6);
        if (column != 7 || record->id <= 0 ||
                (previous != 0 && record->id >= previous) || record->created_utc < 0 ||
                record->received < 0 || record->total < -1 ||
                api->column_int(statement, 4) < 0 || api->column_int(statement, 4) > 6 ||
                api->column_int(statement, 5) < 0 || api->column_int(statement, 5) > 999 ||
                api->column_int(statement, 6) < (-(__int64) 2147483647 - 1) ||
                api->column_int(statement, 6) > 2147483647 ||
                !app_visits_column_text(api, statement, 7, record->url, sizeof(record->url), 1) ||
                !app_visits_column_text(api, statement, 8, record->final_url, sizeof(record->final_url), 0) ||
                !app_visits_column_text(api, statement, 9, record->path, sizeof(record->path), 1) ||
                !app_visits_column_text(api, statement, 10, record->temporary, sizeof(record->temporary), 0)) {
            result->result = APP_SETTINGS_BAD_DATA;
            break;
        }
        previous = record->id;
        snapshot->count++;
        rc = api->step(statement);
    }
    if (result->result == APP_SETTINGS_OK && rc != PDB_STEP_DONE)
        app_settings_db_failure(api, db, rc, result);
    app_settings_finish_statement(api, db, statement, result);
    if (result->result == APP_SETTINGS_OK) result->downloads = snapshot;
    else free(snapshot);
}

static void app_downloads_clear(AppSettingsDbApi *api, PDbHandle db,
        const AppSettingsJob *job, AppSettingsResult *result)
{
    PDbStmtHandle statement;
    int rc;

    statement = NULL;
    rc = api->begin(db);
    if (rc != PDB_OK) app_settings_db_failure(api, db, rc, result);
    if (result->result == APP_SETTINGS_OK && job->operation == APP_DOWNLOADS_DELETE) {
        rc = api->prepare(db, "DELETE FROM app_downloads WHERE id=?1 AND state>=3", &statement);
        if (rc == PDB_OK) rc = api->bind_int(statement, 1, job->before_id);
        if (rc == PDB_OK) rc = api->step(statement);
        if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
    } else if (result->result == APP_SETTINGS_OK)
        app_visits_execute(api, db, "DELETE FROM app_downloads WHERE state>=3", result);
    if (result->result == APP_SETTINGS_OK) {
        rc = api->commit(db);
        if (rc != PDB_OK) app_settings_db_failure(api, db, rc, result);
    }
}

static void app_settings_cleanup_transaction(AppSettingsDbApi *api,
        PDbHandle db, AppSettingsResult *result)
{
    result->state_valid = api->state(db, &result->state) == PDB_OK;
    if ((!result->state_valid || result->state.transaction_active) &&
            result->result == APP_SETTINGS_OK) {
        result->result = APP_SETTINGS_DB_FAILED;
        result->db_result = PDB_STATE;
    }
    if (result->result != APP_SETTINGS_OK && result->state_valid &&
            result->state.transaction_active) {
        result->rollback_result = api->rollback(db);
        result->state_valid = api->state(db, &result->state) == PDB_OK;
    }
}

static void app_settings_save(AppSettingsDbApi *api, PDbHandle db,
        const AppSettingsJob *job, AppSettingsResult *result)
{
    PDbStmtHandle statement;
    const char *url;
    int rc;

    statement = NULL;
    url = job->full_values ? job->values.startup_url :
            AppSettingsStore_StartPageUrl(job->start_page);
    rc = api->begin(db);
    if (!job->full_values) {
        if (rc == PDB_OK) rc = api->prepare(db, g_settings_write_sql, &statement);
        if (rc == PDB_OK) rc = api->bind_text(statement, 1, url, (int) strlen(url));
        if (rc == PDB_OK) rc = api->step(statement);
        if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        statement = NULL;
    } else if (rc != PDB_OK) app_settings_db_failure(api, db, rc, result);
    if (result->result == APP_SETTINGS_OK) {
        rc = api->prepare(db, job->full_values ? g_preferences_write_sql :
                g_preferences_legacy_write_sql, &statement);
        if (rc == PDB_OK) rc = api->bind_text(statement, 1, url, (int) strlen(url));
        if (job->full_values && rc == PDB_OK)
            rc = api->bind_int(statement, 2, job->values.language);
        if (job->full_values && rc == PDB_OK)
            rc = api->bind_int(statement, 3, job->values.javascript_enabled);
        if (rc == PDB_OK) rc = api->step(statement);
        if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        statement = NULL;
    }
    if (result->result == APP_SETTINGS_OK && job->full_values) {
        rc = api->prepare(db, g_preferences_ui_write_sql, &statement);
        if (rc == PDB_OK) rc = api->bind_int(statement, 1, job->values.sip_auto_enabled);
        if (rc == PDB_OK) rc = api->bind_int(statement, 2, job->values.sip_avoid_enabled);
        if (rc == PDB_OK) rc = api->step(statement);
        if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        statement = NULL;
    }
    if (result->result == APP_SETTINGS_OK && job->full_values) {
        rc = api->prepare(db, g_preferences_viewport_write_sql, &statement);
        if (rc == PDB_OK) rc = api->bind_int(statement, 1, job->values.viewport_scale_pct);
        if (rc == PDB_OK) rc = api->step(statement);
        if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        statement = NULL;
    }
    if (result->result == APP_SETTINGS_OK && job->full_values) {
        rc = api->prepare(db, g_preferences_instance_write_sql, &statement);
        if (rc == PDB_OK) rc = api->bind_int(statement, 1, job->values.allow_multi_instance);
        if (rc == PDB_OK) rc = api->step(statement);
        if (rc != PDB_STEP_DONE) app_settings_db_failure(api, db, rc, result);
        app_settings_finish_statement(api, db, statement, result);
        statement = NULL;
    }
    if (result->result == APP_SETTINGS_OK) {
        /* Detect a missing/malformed row or a no-op UPDATE before COMMIT. */
        app_settings_read(api, db, result);
        if (result->result == APP_SETTINGS_OK &&
                (strcmp(result->values.startup_url, url) ||
                (job->full_values &&
                (result->values.language != job->values.language ||
                 result->values.javascript_enabled != job->values.javascript_enabled ||
                 result->values.sip_auto_enabled != job->values.sip_auto_enabled ||
                 result->values.sip_avoid_enabled != job->values.sip_avoid_enabled ||
                 result->values.viewport_scale_pct != job->values.viewport_scale_pct ||
                 result->values.allow_multi_instance != job->values.allow_multi_instance)) ||
                (!job->full_values && result->start_page != job->start_page)))
            result->result = APP_SETTINGS_BAD_DATA;
    }
    if (result->result == APP_SETTINGS_OK) {
        rc = api->commit(db);
        if (rc != PDB_OK) app_settings_db_failure(api, db, rc, result);
    }
}

static void app_settings_publish(AppSettingsStore *store,
        const AppSettingsResult *result)
{
    int tail;
    HWND notify_hwnd;
    UINT notify_message;

    EnterCriticalSection(&store->lock);
    /* outstanding includes the executing job and unread completions: room
     * is guaranteed without waiting on the UI or dropping a committed ACK. */
    tail = (store->result_head + store->result_count) % APP_SETTINGS_QUEUE_MAX;
    store->results[tail] = *result;
    store->result_count++;
    notify_hwnd = store->notify_hwnd;
    notify_message = store->notify_message;
    LeaveCriticalSection(&store->lock);
    if (notify_hwnd != NULL && notify_message != 0) {
        (void) PostMessageW(notify_hwnd, notify_message, 0, 0);
    }
}

/* App-level owner lease, distinct from SQLite's transaction locks. Recovery
 * must never mark another live Positron process's transfers INTERRUPTED. */
static HANDLE app_settings_owner_lease(const char *path)
{
    WCHAR name[64];
    HANDLE lease;
    DWORD hash;
    DWORD second;
    DWORD wait;
    unsigned char byte;

    hash = 2166136261UL;
    second = 5381UL;
    while (*path != 0) {
        byte = (unsigned char) *path++;
        if (byte >= 'A' && byte <= 'Z') byte += 'a' - 'A';
        hash = (hash ^ byte) * 16777619UL;
        second = second * 33UL + byte;
    }
    wsprintfW(name, L"PositronStore-%08lx-%08lx", hash, second);
    lease = CreateMutexW(NULL, FALSE, name);
    if (lease == NULL) return NULL;
    wait = WaitForSingleObject(lease, 500);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) return lease;
    CloseHandle(lease);
    return NULL;
}

static DWORD WINAPI app_settings_worker(LPVOID argument)
{
    AppSettingsStore *store;
    AppSettingsDbApi api;
    HMODULE module;
    HANDLE lease;
    PDbHandle db;
    AppSettingsJob *job;
    AppSettingsResult result;
    AppSettingsResult failure;
    int healthy;
    int stop;
    int found;
    int rc;

    store = (AppSettingsStore *) argument;
    job = &store->active_job;
    memset(&api, 0, sizeof(api));
    memset(job, 0, sizeof(*job));
    job->request_id = 1;
    job->operation = APP_SETTINGS_LOAD;
    app_settings_result_init(&result, job);
    db = NULL;
    lease = strcmp(store->database_path, ":memory:") != 0 ?
            app_settings_owner_lease(store->database_path) : NULL;
    module = NULL;
    if (lease == NULL && !store->shared_access && strcmp(store->database_path, ":memory:") != 0) {
        result.result = APP_SETTINGS_DB_FAILED;
        result.db_result = PDB_BUSY;
    } else module = LoadLibraryW(store->dll_path);
    if (result.result != APP_SETTINGS_OK) { /* Owner BUSY; do not open/migrate/recover. */ }
    else if (module == NULL || !app_settings_db_load(module, &api)) {
        result.result = APP_SETTINGS_DLL_UNAVAILABLE;
    } else {
        rc = app_settings_open_retry(&api,store->database_path,&db,&result.error);
        if (rc != PDB_OK) {
            result.result = APP_SETTINGS_DB_FAILED;
            result.db_result = rc;
        } else {
            if(store->shared_access && lease==NULL) app_settings_read(&api,db,&result);
            else app_settings_initialize(&api, db, &result);
            app_settings_cleanup_transaction(&api, db, &result);
        }
    }
    healthy = result.result == APP_SETTINGS_OK;
    /* Standalone owns no browser transfers, so it must not retain the browser
     * recovery lease and prevent a later primary browser from starting. */
    if(store->shared_access && lease) { ReleaseMutex(lease); CloseHandle(lease); lease=NULL; }
    failure = result;
    app_settings_publish(store, &result);
    for (;;) {
        EnterCriticalSection(&store->lock);
        if (store->install_state == 1) {
            LeaveCriticalSection(&store->lock);
            if (healthy) AppInstallStore_Process(module,db,&store->install_job);
            else { store->install_job.result=PRUNTIME_IO;
                store->install_job.outcome=PRUNTIME_COMMIT_NOT_COMMITTED; }
            if (store->install_job.unsafe) {
                healthy=0; failure.result=APP_SETTINGS_DB_FAILED;
                failure.db_result=PDB_STATE; failure.error=store->install_job.error;
                api.close(db); db=NULL;
            }
            EnterCriticalSection(&store->lock);
            store->install_state=2;
            SetEvent(store->install_done);
            LeaveCriticalSection(&store->lock);
            continue;
        }
        found = store->job_count != 0;
        if (found) {
            *job = store->jobs[store->job_head];
            store->job_head = (store->job_head + 1) % APP_SETTINGS_QUEUE_MAX;
            store->job_count--;
        }
        stop = store->closing && !found && store->install_state==0;
        if (!found && !stop) ResetEvent(store->wake);
        LeaveCriticalSection(&store->lock);
        if (stop) break;
        if (!found) {
            if (WaitForSingleObject(store->wake, INFINITE) != WAIT_OBJECT_0) {
                /* Refuse admission but settle all already accepted jobs. */
                healthy = 0;
                failure.result = APP_SETTINGS_PLATFORM_FAILED;
                EnterCriticalSection(&store->lock);
                store->closing = 1;
                LeaveCriticalSection(&store->lock);
            }
            continue;
        }
        app_settings_result_init(&result, job);
        if (!healthy) {
            result.result = failure.result;
            result.db_result = failure.db_result;
            result.error = failure.error;
            result.state = failure.state;
            result.state_valid = failure.state_valid;
            result.rollback_result = failure.rollback_result;
        } else {
            if (job->operation == APP_SETTINGS_SAVE)
                app_settings_save(&api, db, job, &result);
            else if (job->operation == APP_VISITS_ADD || job->operation == APP_VISITS_CLEAR ||
                    job->operation == APP_VISITS_DELETE)
                app_visits_write(&api, db, job, &result);
            else if (job->operation == APP_VISITS_LOAD || job->operation == APP_VISITS_SEARCH)
                app_visits_read(&api, db, job, &result);
            else if (job->operation == APP_DOWNLOADS_WRITE)
                app_downloads_write(&api, db, job, &result);
            else if (job->operation == APP_DOWNLOADS_LOAD)
                app_downloads_read(&api, db, job, &result);
            else if (job->operation == APP_DOWNLOADS_CLEAR || job->operation == APP_DOWNLOADS_DELETE)
                app_downloads_clear(&api, db, job, &result);
            else if (job->operation == APP_INSTALLED_LIST) {
                if (AppInstallStore_List(module,db,&result.installed)!=PRUNTIME_OK)
                    result.result=APP_SETTINGS_BAD_DATA;
            } else app_settings_read(&api, db, &result);
            app_settings_cleanup_transaction(&api, db, &result);
            if (result.result != APP_SETTINGS_OK) {
                AppSettingsResult_Release(&result);
                /* Conservative failure policy: close/reopen explicitly;
                 * never silently retry, reset a value or delete the file. */
                healthy = 0;
                failure = result;
            }
        }
        app_settings_publish(store, &result);
    }
    if (db != NULL) api.close(db);
    if (module != NULL) FreeLibrary(module);
    if (lease != NULL) { ReleaseMutex(lease); CloseHandle(lease); }
    return 0;
}

static int app_settings_create(const WCHAR *,const char *,AppSettingsStore **,int);
static int app_settings_owner(AppSettingsStore *store)
{
    return store != NULL && store->owner_thread == GetCurrentThreadId();
}

int AppSettingsStore_Create(const WCHAR *dll,const char *path,AppSettingsStore **out)
{ return app_settings_create(dll,path,out,0); }
int AppSettingsStore_CreateShared(const WCHAR *dll,const char *path,AppSettingsStore **out)
{ return app_settings_create(dll,path,out,1); }

void AppSettingsStore_SetNotify(AppSettingsStore *store, HWND hwnd, UINT message)
{
    int pending;

    if (!app_settings_owner(store)) return;
    EnterCriticalSection(&store->lock);
    store->notify_hwnd = hwnd;
    store->notify_message = message;
    pending = store->result_count > 0;
    LeaveCriticalSection(&store->lock);
    if (pending && hwnd != NULL && message != 0) {
        (void) PostMessageW(hwnd, message, 0, 0);
    }
}

int AppSettingsStore_ProbeInstalledDirectory(const char *id,char *directory,unsigned int capacity)
{
    AppSettingsDbApi api;
    HMODULE module;
    PDbHandle db;
    PDbStmtHandle statement;
    PDbErrorInfo error;
    WCHAR path[APP_SETTINGS_PATH_MAX],dll[APP_SETTINGS_PATH_MAX],*slash;
    char database[APP_SETTINGS_PATH_MAX];
    const char *text;
    DWORD count;
    int rc,bytes,result;
    result=1; db=NULL; statement=NULL; module=NULL;
    count=GetModuleFileNameW(NULL,path,APP_SETTINGS_PATH_MAX);
    if(!id || !directory || !capacity || !count || count>=APP_SETTINGS_PATH_MAX) return 1;
    slash=wcsrchr(path,L'\\');
    if(!slash || (unsigned int)(slash-path)+18>=APP_SETTINGS_PATH_MAX) return 1;
    slash[1]=0; wcscpy(dll,path); wcscat(dll,L"positron_db.dll");
    wcscat(path,L"positron.db");
    if(GetFileAttributesW(path)==INVALID_FILE_ATTRIBUTES ||
            !WideCharToMultiByte(CP_UTF8,0,path,-1,database,sizeof(database),NULL,NULL)) return 1;
    if(GetFileAttributesW(dll)==INVALID_FILE_ATTRIBUTES) wcscpy(dll,L"\\Windows\\positron_db.dll");
    module=LoadLibraryW(dll);
    if(!module || !app_settings_db_load(module,&api)) goto done;
    memset(&error,0,sizeof(error)); error.size=sizeof(error); error.version=PDB_ERROR_INFO_VERSION;
    rc=app_settings_open_retry(&api,database,&db,&error);
    if(rc!=PDB_OK) goto done;
    rc=api.prepare(db,"SELECT directory FROM app_installs WHERE app_id=?1 AND state=2",&statement);
    if(rc==PDB_OK) rc=api.bind_text(statement,1,id,(int)strlen(id));
    if(rc==PDB_OK) rc=api.step(statement);
    if(rc==PDB_STEP_ROW && api.column_type(statement,0)==PDB_VALUE_TEXT) {
        bytes=api.column_bytes(statement,0); text=api.column_text(statement,0);
        if(text && bytes>0 && (unsigned int)bytes<capacity && !memchr(text,0,bytes)) {
            memcpy(directory,text,bytes); directory[bytes]=0; result=0;
        }
    }
done:
    if(statement) api.finalize(statement);
    if(db) api.close(db);
    if(module) FreeLibrary(module);
    return result;
}

int AppSettingsStore_RecordVisitDirect(const char *url, const char *title,
        __int64 visited_utc)
{
    WCHAR path[APP_SETTINGS_PATH_MAX];
    WCHAR dll[APP_SETTINGS_PATH_MAX];
    WCHAR *slash;
    char database[APP_SETTINGS_PATH_MAX];
    HMODULE module;
    AppSettingsDbApi api;
    PDbHandle db;
    PDbStmtHandle statement;
    PDbErrorInfo error;
    DWORD count;
    int rc;
    int result;

    result = 1;
    db = NULL;
    statement = NULL;
    module = NULL;
    if (visited_utc < 0 || !app_visits_input(url, APP_VISITS_URL_MAX, 1) ||
            !app_visits_input(title, APP_VISITS_TITLE_MAX, 0)) {
        return 1;
    }
    count = GetModuleFileNameW(NULL, path, APP_SETTINGS_PATH_MAX);
    if (!count || count >= APP_SETTINGS_PATH_MAX) return 1;
    slash = wcsrchr(path, L'\\');
    if (!slash || (unsigned int) (slash - path) + 18 >= APP_SETTINGS_PATH_MAX) return 1;
    slash[1] = 0;
    wcscpy(dll, path);
    wcscat(dll, L"positron_db.dll");
    wcscat(path, L"positron.db");
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES ||
            !WideCharToMultiByte(CP_UTF8, 0, path, -1, database, sizeof(database), NULL, NULL)) {
        return 1;
    }
    if (GetFileAttributesW(dll) == INVALID_FILE_ATTRIBUTES) {
        wcscpy(dll, L"\\Windows\\positron_db.dll");
    }
    module = LoadLibraryW(dll);
    if (!module || !app_settings_db_load(module, &api)) goto done;
    memset(&error, 0, sizeof(error));
    error.size = sizeof(error);
    error.version = PDB_ERROR_INFO_VERSION;
    rc = app_settings_open_retry(&api, database, &db, &error);
    if (rc != PDB_OK) goto done;
    rc = api.begin(db);
    if (rc != PDB_OK) goto done;
    rc = api.prepare(db, g_visits_add_sql, &statement);
    if (rc == PDB_OK) rc = api.bind_text(statement, 1, url, (int) strlen(url));
    if (rc == PDB_OK) rc = api.bind_text(statement, 2, title, (int) strlen(title));
    if (rc == PDB_OK) rc = api.bind_int(statement, 3, visited_utc);
    if (rc == PDB_OK) rc = api.step(statement);
    if (statement) { api.finalize(statement); statement = NULL; }
    if (rc == PDB_STEP_DONE) {
        rc = api.prepare(db, g_visits_prune_sql, &statement);
        if (rc == PDB_OK) rc = api.step(statement);
        if (statement) { api.finalize(statement); statement = NULL; }
    }
    if (rc == PDB_STEP_DONE) {
        rc = api.commit(db);
        if (rc == PDB_OK) result = 0;
    } else {
        (void) api.rollback(db);
    }
done:
    if (statement) api.finalize(statement);
    if (db) api.close(db);
    if (module) FreeLibrary(module);
    return result;
}

static int app_settings_create(const WCHAR *dll_path, const char *database_path,
        AppSettingsStore **out_store,int shared_access)
{
    AppSettingsStore *store;
    size_t dll_length;
    size_t path_length;

    if (dll_path == NULL || database_path == NULL || out_store == NULL)
        return APP_SETTINGS_INVALID;
#ifdef _WIN32_WCE
    if (dll_path[0] != L'\\' ||
            (database_path[0] != '\\' && strcmp(database_path, ":memory:") != 0))
        return APP_SETTINGS_INVALID;
#else
    if (dll_path[0] == L'\0' || database_path[0] == '\0')
        return APP_SETTINGS_INVALID;
#endif
    for (dll_length = 0; dll_length < APP_SETTINGS_PATH_MAX &&
            dll_path[dll_length] != L'\0'; ++dll_length) { }
    for (path_length = 0; path_length < APP_SETTINGS_PATH_MAX &&
            database_path[path_length] != '\0'; ++path_length) { }
    if (dll_length >= APP_SETTINGS_PATH_MAX || path_length >= APP_SETTINGS_PATH_MAX)
        return APP_SETTINGS_INVALID;
    store = (AppSettingsStore *) calloc(1, sizeof(*store));
    if (store == NULL) return APP_SETTINGS_PLATFORM_FAILED;
    store->owner_thread = GetCurrentThreadId();
    store->shared_access=shared_access;
    store->sequence = 1;
    store->outstanding = 1;
    memcpy(store->dll_path, dll_path, (dll_length + 1U) * sizeof(WCHAR));
    memcpy(store->database_path, database_path, path_length + 1U);
    InitializeCriticalSection(&store->lock);
    store->wake = CreateEvent(NULL, TRUE, FALSE, NULL);
    store->install_done = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (store->wake == NULL || store->install_done == NULL) {
        if (store->wake) CloseHandle(store->wake);
        if (store->install_done) CloseHandle(store->install_done);
        DeleteCriticalSection(&store->lock);
        free(store);
        return APP_SETTINGS_PLATFORM_FAILED;
    }
    store->worker = CreateThread(NULL, 0, app_settings_worker, store, 0, NULL);
    if (store->worker == NULL) {
        CloseHandle(store->wake);
        CloseHandle(store->install_done);
        DeleteCriticalSection(&store->lock);
        free(store);
        return APP_SETTINGS_PLATFORM_FAILED;
    }
    *out_store = store;
    return APP_SETTINGS_OK;
}

static int app_settings_enqueue(AppSettingsStore *store, int operation,
        AppSettingsStartPage page, unsigned long tab_id,
        unsigned long generation, const char *url, const char *title,
        __int64 visited_utc, __int64 before_id, const AppSettingsValues *values,
        const AppDownloadRecord *download,
        unsigned long *out_request_id)
{
    AppSettingsJob *job;
    int tail;
    int result;

    if (!app_settings_owner(store) || out_request_id == NULL)
        return APP_SETTINGS_INVALID;
    EnterCriticalSection(&store->lock);
    result = APP_SETTINGS_OK;
    if (store->closing) result = APP_SETTINGS_CLOSING;
    else if (store->sequence == ~0UL) result = APP_SETTINGS_INVALID;
    else if (store->outstanding == APP_SETTINGS_QUEUE_MAX)
        result = APP_SETTINGS_QUEUE_FULL;
    if (result == APP_SETTINGS_OK) {
        tail = (store->job_head + store->job_count) % APP_SETTINGS_QUEUE_MAX;
        job = &store->jobs[tail];
        memset(job, 0, sizeof(*job));
        job->request_id = ++store->sequence;
        job->tab_id = tab_id;
        job->generation = generation;
        job->operation = operation;
        job->start_page = page;
        if (values != NULL) {
            job->full_values = 1;
            job->values = *values;
        }
        if (download != NULL) job->download = *download;
        job->before_id = before_id;
        job->visited_utc = visited_utc;
        if (url != NULL) strcpy(job->url, url);
        if (title != NULL) strcpy(job->title, title);
        store->job_count++;
        store->outstanding++;
        *out_request_id = job->request_id;
        SetEvent(store->wake);
    }
    LeaveCriticalSection(&store->lock);
    return result;
}

int AppSettingsStore_Submit(AppSettingsStore *store, int operation,
        AppSettingsStartPage page, unsigned long tab_id,
        unsigned long generation, unsigned long *out_request_id)
{
    if ((operation != APP_SETTINGS_LOAD && operation != APP_SETTINGS_SAVE) ||
            AppSettingsStore_StartPageUrl(page) == NULL)
        return APP_SETTINGS_INVALID;
    return app_settings_enqueue(store, operation, page, tab_id, generation,
            NULL, NULL, 0, 0, NULL, NULL, out_request_id);
}

int AppSettingsStore_SaveValues(AppSettingsStore *store,
        const AppSettingsValues *values, unsigned long tab_id,
        unsigned long generation, unsigned long *out_request_id)
{
    AppSettingsValues normalized;

    if (AppSettingsValues_Normalize(values, &normalized) != APP_SETTINGS_OK)
        return APP_SETTINGS_INVALID;
    return app_settings_enqueue(store, APP_SETTINGS_SAVE,
            APP_SETTINGS_START_NEWTAB, tab_id, generation, NULL, NULL, 0, 0,
            &normalized, NULL, out_request_id);
}

int AppSettingsStore_AddVisit(AppSettingsStore *store, const char *url,
        const char *title, __int64 visited_utc, unsigned long *out_request_id)
{
    if (!app_settings_owner(store) || visited_utc < 0 ||
            !app_visits_input(url, APP_VISITS_URL_MAX, 1) ||
            !app_visits_input(title, APP_VISITS_TITLE_MAX, 0))
        return APP_SETTINGS_INVALID;
    return app_settings_enqueue(store, APP_VISITS_ADD, APP_SETTINGS_START_NEWTAB,
            0, 0, url, title, visited_utc, 0, NULL, NULL, out_request_id);
}

int AppSettingsStore_ReadVisits(AppSettingsStore *store, __int64 before_id,
        unsigned long tab_id, unsigned long generation,
        unsigned long *out_request_id)
{
    if (before_id < 0) return APP_SETTINGS_INVALID;
    return app_settings_enqueue(store, APP_VISITS_LOAD, APP_SETTINGS_START_NEWTAB,
            tab_id, generation, NULL, NULL, 0, before_id, NULL, NULL, out_request_id);
}

int AppSettingsStore_SearchVisits(AppSettingsStore *store, const char *query,
        __int64 before_id, unsigned long tab_id, unsigned long generation,
        unsigned long *out_request_id)
{
    if (before_id < 0 || !app_visits_input(query, APP_VISITS_QUERY_MAX, 0))
        return APP_SETTINGS_INVALID;
    return app_settings_enqueue(store, APP_VISITS_SEARCH, APP_SETTINGS_START_NEWTAB,
            tab_id, generation, NULL, query, 0, before_id, NULL, NULL, out_request_id);
}

int AppSettingsStore_ClearVisits(AppSettingsStore *store, unsigned long tab_id,
        unsigned long generation, unsigned long *out_request_id)
{
    return app_settings_enqueue(store, APP_VISITS_CLEAR, APP_SETTINGS_START_NEWTAB,
            tab_id, generation, NULL, NULL, 0, 0, NULL, NULL, out_request_id);
}

int AppSettingsStore_DeleteVisit(AppSettingsStore *store, __int64 id,
        unsigned long tab_id, unsigned long generation, unsigned long *out_request_id)
{
    if (id <= 0) return APP_SETTINGS_INVALID;
    return app_settings_enqueue(store, APP_VISITS_DELETE, APP_SETTINGS_START_NEWTAB,
            tab_id, generation, NULL, NULL, 0, id, NULL, NULL, out_request_id);
}

int AppSettingsStore_WriteDownload(AppSettingsStore *store,
        const AppDownloadRecord *record, unsigned long *out_request_id)
{
    if (record == NULL || record->id < 0 || record->created_utc < 0 ||
            record->received < 0 || record->total < -1 || record->state < 0 ||
            record->state > 6 || record->http_status < 0 || record->http_status > 999 ||
            (record->id == 0 && record->state != APP_DOWNLOAD_QUEUED) ||
            !app_visits_input(record->url, sizeof(record->url), 1) ||
            !app_visits_input(record->final_url, sizeof(record->final_url), 0) ||
            !app_visits_input(record->path, sizeof(record->path), 1) ||
            !app_visits_input(record->temporary, sizeof(record->temporary), 0))
        return APP_SETTINGS_INVALID;
    return app_settings_enqueue(store, APP_DOWNLOADS_WRITE, APP_SETTINGS_START_NEWTAB,
            0, 0, NULL, NULL, 0, 0, NULL, record, out_request_id);
}

int AppSettingsStore_ReadDownloads(AppSettingsStore *store, __int64 before_id,
        unsigned long tab_id, unsigned long generation, unsigned long *out_request_id)
{
    if (before_id < 0) return APP_SETTINGS_INVALID;
    return app_settings_enqueue(store, APP_DOWNLOADS_LOAD, APP_SETTINGS_START_NEWTAB,
            tab_id, generation, NULL, NULL, 0, before_id, NULL, NULL, out_request_id);
}

int AppSettingsStore_ClearDownloads(AppSettingsStore *store,
        unsigned long tab_id, unsigned long generation, unsigned long *out_request_id)
{
    return app_settings_enqueue(store, APP_DOWNLOADS_CLEAR, APP_SETTINGS_START_NEWTAB,
            tab_id, generation, NULL, NULL, 0, 0, NULL, NULL, out_request_id);
}

int AppSettingsStore_DeleteDownload(AppSettingsStore *store, __int64 id,
        unsigned long tab_id, unsigned long generation, unsigned long *out_request_id)
{
    if (id <= 0) return APP_SETTINGS_INVALID;
    return app_settings_enqueue(store, APP_DOWNLOADS_DELETE, APP_SETTINGS_START_NEWTAB,
            tab_id, generation, NULL, NULL, 0, id, NULL, NULL, out_request_id);
}

int AppSettingsStore_Poll(AppSettingsStore *store, AppSettingsResult *out)
{
    int result;

    if (!app_settings_owner(store) || out == NULL) return APP_SETTINGS_INVALID;
    EnterCriticalSection(&store->lock);
    result = APP_SETTINGS_PENDING;
    if (store->result_count != 0) {
        *out = store->results[store->result_head];
        store->results[store->result_head].visits = NULL;
        store->results[store->result_head].download = NULL;
        store->results[store->result_head].downloads = NULL;
        store->result_head = (store->result_head + 1) % APP_SETTINGS_QUEUE_MAX;
        store->result_count--;
        store->outstanding--;
        result = APP_SETTINGS_OK;
    }
    LeaveCriticalSection(&store->lock);
    return result;
}

int AppSettingsStore_RequestClose(AppSettingsStore *store)
{
    if (!app_settings_owner(store)) return APP_SETTINGS_INVALID;
    EnterCriticalSection(&store->lock);
    store->closing = 1;
    SetEvent(store->wake);
    LeaveCriticalSection(&store->lock);
    return APP_SETTINGS_OK;
}

int AppSettingsStore_TryDestroy(AppSettingsStore **store_pointer)
{
    AppSettingsStore *store;
    DWORD wait;
    int index;

    if (store_pointer == NULL || !app_settings_owner(*store_pointer))
        return APP_SETTINGS_INVALID;
    store = *store_pointer;
    if (!store->closing) return APP_SETTINGS_INVALID;
    wait = WaitForSingleObject(store->worker, 0);
    if (wait == WAIT_TIMEOUT) return APP_SETTINGS_PENDING;
    if (wait != WAIT_OBJECT_0) return APP_SETTINGS_PLATFORM_FAILED;
    for (index = 0; index < APP_SETTINGS_QUEUE_MAX; ++index)
        AppSettingsResult_Release(&store->results[index]);
    CloseHandle(store->worker);
    CloseHandle(store->wake);
    CloseHandle(store->install_done);
    DeleteCriticalSection(&store->lock);
    free(store);
    *store_pointer = NULL;
    return APP_SETTINGS_OK;
}

int AppSettingsStore_ListInstalled(AppSettingsStore *store,unsigned long tab_id,
        unsigned long *request)
{
    return app_settings_enqueue(store,APP_INSTALLED_LIST,APP_SETTINGS_START_NEWTAB,
            tab_id,0,NULL,NULL,0,0,NULL,NULL,request);
}

int AppSettingsStore_InstallCall(AppSettingsStore *store, AppInstallCall *call)
{
    int result;
    if (!store || !call || GetCurrentThreadId()==store->owner_thread ||
            call->operation<APP_INSTALL_READ_ID || call->operation>APP_INSTALL_CHECK_REFERENCES ||
            (call->operation==APP_INSTALL_CHECK_REFERENCES && !call->resource_root) ||
            ((call->operation==APP_UPDATE_READ || call->operation==APP_UPDATE_CAS) && !call->update_record) ||
            (call->operation==APP_UPDATE_CAS && (!call->update_expected || !call->update_proposed)) ||
            !memchr(call->key,0,sizeof(call->key))) return PRUNTIME_ARGUMENT;
    EnterCriticalSection(&store->lock);
    if (store->closing || store->install_state) {
        LeaveCriticalSection(&store->lock); return PRUNTIME_BUSY;
    }
    store->install_job=*call;
    store->install_state=1;
    SetEvent(store->wake);
    LeaveCriticalSection(&store->lock);
    /* Valid store-owned event, retained until its owner has joined Runtime. */
    (void)WaitForSingleObject(store->install_done,INFINITE);
    EnterCriticalSection(&store->lock);
    *call=store->install_job; result=call->result;
    store->install_state=0; SetEvent(store->wake);
    LeaveCriticalSection(&store->lock);
    return result;
}
