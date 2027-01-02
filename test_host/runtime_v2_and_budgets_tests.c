/* Offline fixtures, native wiring and assertions only; product semantics
 * remain in the public DB, Runtime and Core DLLs. */
#include <windows.h>
#include <wincrypt.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "positron_db.h"
#include "positron_runtime.h"
#include "positron_core.h"

static char budget_error[256];
#define BUDGET_V2_PERMISSIONS (PRUNTIME_PERMISSION_SQL | PRUNTIME_PERMISSION_HTTP | PRUNTIME_PERMISSION_CLIPBOARD)
const char* test1400_runtime_v2_and_budgets_last_error(void) { return budget_error; }
#define CHECK1400(x) do { if (!(x)) { _snprintf(budget_error, sizeof(budget_error)-1, "TEST 1400 line %d: %s", __LINE__, #x); budget_error[sizeof(budget_error)-1] = 0; goto done; } } while (0)
static const char migration1400[] = "CREATE TABLE messages(v TEXT);";
static const char html1400[] = "<html><body><div id='target'><b id='old'>old</b></div><div id='adj'></div></body></html>";
typedef struct BudgetFixture {
    char manifest[1024];
    char path[1024];
    WCHAR wide_path[MAX_PATH];
    PRuntimeRegistrationRecord record;
    PRuntimeUpdateRegistration pair;
    unsigned int roots, locks, locations, hashes, registry;
    int exists;
} BudgetFixture;
typedef struct BudgetHash { HCRYPTPROV provider; HCRYPTHASH hash; } BudgetHash;
static void manifest1400(char* buffer, unsigned int api, unsigned int app,
        const char* permissions, const char* migrations)
{
    sprintf(buffer, "{\"manifestVersion\":1,\"id\":\"com.positron.budgets\",\"name\":\"Budgets\",\"version\":%u,"
        "\"runtimeApiVersion\":%u,\"entry\":\"index.html\",\"permissions\":%s,\"migrations\":%s}",
        app, api, permissions, migrations);
    if (api == PRUNTIME_API_VERSION_3)
        strcpy(buffer + strlen(buffer) - 1, ",\"launchMode\":\"standalone\",\"icon\":\"assets/app.ico\"}");
}
static int root1400(void* user, const char* path, unsigned int bytes, PRuntimeDirectoryRoot* out)
{
    BudgetFixture* f;
    f = (BudgetFixture*)user; out->root = f; f->roots++;
    memcpy(out->canonical, path, bytes); out->canonical[bytes] = 0; out->canonical_bytes = bytes;
    return PRUNTIME_OK;
}
static void root_close1400(void* user, void* token)
{ BudgetFixture* f; f = (BudgetFixture*)user; if (token == f) f->roots--; }
static int lock1400(void* user, const char* name, void** token)
{ BudgetFixture* f; f = (BudgetFixture*)user; (void)name; *token = f; f->locks++; return PRUNTIME_OK; }
static void unlock1400(void* user, void* token)
{ BudgetFixture* f; f = (BudgetFixture*)user; if (token == f) f->locks--; }
static const char* source1400(BudgetFixture* f, const char* key)
{
    if (!strcmp(key, "manifest.json")) return f->manifest;
    if (!strcmp(key, "index.html")) return html1400;
    if (!strcmp(key, "one.sql")) return migration1400;
    if (!strcmp(key, "assets/app.ico")) return "icon fixture";
    return NULL;
}
static int read1400(void* user, void* token, const char* key, unsigned int limit, PRuntimeBorrowedBytes* out)
{
    const char* text;
    (void)token; text = source1400((BudgetFixture*)user, key);
    if (!text) return PRUNTIME_IO;
    out->bytes = (unsigned int)strlen(text); if (out->bytes > limit) return PRUNTIME_LIMIT;
    out->data = text; out->token = (void*)text; return PRUNTIME_OK;
}
static void release1400(void* user, void* token, PRuntimeBorrowedBytes* bytes)
{ (void)user; (void)token; (void)bytes; }
static int location1400(void* user, const char* key, PRuntimeStorageLocation* out)
{
    BudgetFixture* f;
    f = (BudgetFixture*)user; (void)key; out->token = f; f->locations++;
    strcpy(out->path, f->path); out->path_bytes = (unsigned int)strlen(f->path); return PRUNTIME_OK;
}
static void location_close1400(void* user, void* token)
{ BudgetFixture* f; f = (BudgetFixture*)user; if (token == f) f->locations--; }
static int enum1400(void* user, void* token, unsigned int index, PRuntimeRevisionFile* out)
{
    static const char* keys[] = { "manifest.json", "index.html", "one.sql" };
    static const char* v3_keys[] = { "manifest.json", "index.html", "assets/app.ico", "one.sql" };
    const char* key;
    BudgetFixture* f;
    f = (BudgetFixture*)user; (void)token;
    if (strstr(f->manifest, "\"runtimeApiVersion\":3")) {
        if (index >= (strstr(f->manifest, "one.sql") ? 4U : 3U)) return PRUNTIME_NOT_FOUND;
        key = v3_keys[index];
    } else {
        if (index >= (strstr(f->manifest, "one.sql") ? 3U : 2U)) return PRUNTIME_NOT_FOUND;
        key = keys[index];
    }
    strcpy(out->path, key); out->file_bytes = (unsigned int)strlen(source1400(f, key)); return PRUNTIME_OK;
}
static int read_at1400(void* user, void* token, const char* key, unsigned int offset,
        void* out, unsigned int capacity, unsigned int* written)
{
    const char* text;
    unsigned int bytes;
    (void)token; text = source1400((BudgetFixture*)user, key); if (!text) return PRUNTIME_IO;
    bytes = (unsigned int)strlen(text); if (offset > bytes) return PRUNTIME_IO;
    bytes -= offset; if (bytes > capacity) bytes = capacity;
    memcpy(out, text + offset, bytes); *written = bytes; return PRUNTIME_OK;
}
static int hash_begin1400(void* user, void** out)
{
    BudgetHash* h;
    BudgetFixture* f;
    unsigned int type;
    f = (BudgetFixture*)user; h = (BudgetHash*)calloc(1, sizeof(*h)); if (!h) return PRUNTIME_MEMORY;
    /* Same SHA-256 capability probe as the existing revision fixtures, not a
     * weaker digest fallback; some WM6 ROMs expose it through RSA_FULL. */
    for (type = 0; type < 2; type++) {
        if (CryptAcquireContext(&h->provider, NULL, NULL, type ? PROV_RSA_AES : PROV_RSA_FULL, CRYPT_VERIFYCONTEXT) &&
                CryptCreateHash(h->provider, CALG_SHA_256, 0, 0, &h->hash)) break;
        if (h->provider) CryptReleaseContext(h->provider, 0); h->provider = 0;
    }
    if (!h->hash) { free(h); return PRUNTIME_UNSUPPORTED; }
    *out = h; f->hashes++; return PRUNTIME_OK;
}
static int hash_update1400(void* user, void* token, const void* bytes, unsigned int count)
{ (void)user; return CryptHashData(((BudgetHash*)token)->hash, (const BYTE*)bytes, count, 0) ? PRUNTIME_OK : PRUNTIME_IO; }
static int hash_finish1400(void* user, void* token, unsigned char out[32])
{ DWORD count; (void)user; count = 32; return CryptGetHashParam(((BudgetHash*)token)->hash, HP_HASHVAL, out, &count, 0) && count == 32 ? PRUNTIME_OK : PRUNTIME_IO; }
static void hash_close1400(void* user, void* token)
{
    BudgetHash* h;
    h = (BudgetHash*)token; CryptDestroyHash(h->hash); CryptReleaseContext(h->provider, 0); free(h);
    ((BudgetFixture*)user)->hashes--;
}
static int acquire1400(void* user, const char* id, const char* installation, void** token)
{ (void)id; (void)installation; *token = user; ((BudgetFixture*)user)->registry++; return PRUNTIME_OK; }
static void registry_close1400(void* user, void* token)
{ if (user == token) ((BudgetFixture*)user)->registry--; }
static int record_read1400(void* user, void* token, PRuntimeRegistrationRecord* out)
{ BudgetFixture* f; f = (BudgetFixture*)user; (void)token; if (!f->exists) return PRUNTIME_NOT_FOUND; *out = f->record; return PRUNTIME_OK; }
static int cas1400(void* user, void* token, const PRuntimeRegistrationRecord* expected,
        const PRuntimeRegistrationRecord* proposed, unsigned int* outcome)
{
    BudgetFixture* f;
    f = (BudgetFixture*)user; (void)token;
    if ((expected && (!f->exists || memcmp(expected, &f->record, sizeof(*expected)))) || (!expected && f->exists)) return PRUNTIME_STATE;
    f->record = *proposed; f->exists = 1; *outcome = PRUNTIME_COMMIT_CONFIRMED; return PRUNTIME_OK;
}
static int installed_refresh1400(void* user, void* token, PRuntimeInstalledRecord* out)
{
    BudgetFixture* f;
    f = (BudgetFixture*)user; (void)token; memset(out, 0, sizeof(*out)); out->size = sizeof(*out); out->version = 1;
    out->active = f->record.state == PRUNTIME_REG_READY; out->generation = f->record.generation;
    strcpy(out->directory, f->record.directory); out->approval = f->record.approval; return PRUNTIME_OK;
}
static int installed_open1400(void* user, const char* id, PRuntimeInstalledRecord* out, void** token)
{ (void)id; *token = user; ((BudgetFixture*)user)->registry++; return installed_refresh1400(user, user, out); }
static int pair_read1400(void* user, void* token, PRuntimeUpdateRegistration* out)
{ (void)token; *out = ((BudgetFixture*)user)->pair; return PRUNTIME_OK; }
static int pair_cas1400(void* user, void* token, const PRuntimeUpdateRegistration* expected,
        const PRuntimeUpdateRegistration* proposed, unsigned int* outcome)
{
    BudgetFixture* f;
    f = (BudgetFixture*)user; (void)token;
    if (memcmp(expected, &f->pair, sizeof(*expected))) return PRUNTIME_STATE;
    f->pair = *proposed; f->record = proposed->current; *outcome = PRUNTIME_COMMIT_CONFIRMED; return PRUNTIME_OK;
}
static int revision_run1400(PRuntimeRevisionHandle r)
{ unsigned int i; int rc; for (i = 0; i < 1000; i++) { rc = PRuntime_RevisionStep(r); if (rc) return rc; } return PRUNTIME_LIMIT; }
static void resources1400(BudgetFixture* f, PRuntimeRevisionProvider* p)
{
    memset(p, 0, sizeof(*p)); p->size = sizeof(*p); p->version = 1; p->user_data = f; p->digest_algorithm = PRUNTIME_DIGEST_SHA256;
    p->open_root = root1400; p->close_root = root_close1400; p->enumerate_file = enum1400; p->read_at = read_at1400;
    p->hash_begin = hash_begin1400; p->hash_update = hash_update1400; p->hash_finish = hash_finish1400; p->hash_close = hash_close1400;
}
static int db_row1400(void* user, int index, const PDbRestrictedValue* values, int count)
{ (void)index; return count == 1 && values[0].type == PDB_VALUE_TEXT && values[0].text_bytes == 32768 && !memcmp(values[0].text, user, 32768) ? PDB_OK : PDB_LIMIT; }
static int manifests1400(void)
{
    static const char* permissions[] = { "[\"network.http\"]", "[\"clipboard.write\"]",
        "[\"storage.sql\",\"network.http\",\"clipboard.write\"]", "[\"network.http\"]",
        "[\"network.http\",\"network.http\"]", "[\"unknown\"]", "[\"network.http\"]", "[]", "[]" };
    static const int expected[] = { PRUNTIME_UNSUPPORTED, PRUNTIME_UNSUPPORTED, PRUNTIME_OK, PRUNTIME_OK,
        PRUNTIME_INVALID, PRUNTIME_UNSUPPORTED, PRUNTIME_INVALID, PRUNTIME_UNSUPPORTED, PRUNTIME_OK };
    PRuntimeManifestHandle m;
    PRuntimeManifestInfo info;
    char json[1024];
    unsigned int i, api, version;
    int ok;
    ok = 0; m = NULL;
    for (i = 0; i < 9; i++) {
        api = i < 2 || i == 8 ? 1U : i == 7 ? 5U : 2U;
        manifest1400(json, api, 1, permissions[i], i == 6 ? "[{\"version\":1,\"file\":\"one.sql\"}]" : "[]");
        CHECK1400(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == expected[i]);
        if (m) {
            CHECK1400(PRuntime_ManifestGetApiVersion(m, &version) == PRUNTIME_OK && version == api);
            info.size = sizeof(info); info.version = 1;
            CHECK1400(PRuntime_ManifestGetInfo(m, &info) == PRUNTIME_OK);
            if (i == 2) CHECK1400(info.requested_permissions == BUDGET_V2_PERMISSIONS);
            CHECK1400(PRuntime_ManifestClose(&m) == PRUNTIME_OK);
        }
    }
    version = 99; CHECK1400(PRuntime_ManifestGetApiVersion(NULL, &version) == PRUNTIME_ARGUMENT && version == 99);
    ok = 1;
done:
    if (m) PRuntime_ManifestClose(&m); return ok;
}
static int db1400(void)
{
    PDbHandle db;
    PDbRestrictedOptionsEx ex;
    PDbRestrictedOptions legacy;
    PDbRestrictedStatement s[2];
    PDbRestrictedValue value;
    PDbRestrictedReport report, before;
    char* text;
    unsigned int i;
    int ok;
    db = NULL; text = NULL; ok = 0;
    text = (char*)malloc(65538); CHECK1400(text);
    /* UTF-8 Chinese plus JSON punctuation, exact 32 KiB without split codepoints. */
    for (i = 0; i < 32766; i += 3) memcpy(text + i, "\xe4\xb8\xad", 3);
    text[32766] = '{'; text[32767] = '}'; text[32768] = 0;
    CHECK1400(PDb_OpenUtf8(":memory:", PDB_OPEN_LOCAL_FULL_SQL, &db) == PDB_OK);
    CHECK1400(PDb_Exec(db, "CREATE TABLE messages(v TEXT)") == PDB_OK);
    memset(&ex, 0, sizeof(ex)); ex.size = sizeof(ex); ex.version = PDB_RESTRICTED_EX_VERSION;
    ex.vm_budget = 100000; ex.max_text_bytes = 65536; ex.row = db_row1400; ex.user_data = text;
    memset(s, 0, sizeof(s)); memset(&value, 0, sizeof(value)); value.type = PDB_VALUE_TEXT; value.text = text; value.text_bytes = 32768;
    s[0].sql = "INSERT INTO messages VALUES(?)"; s[0].sql_bytes = (int)strlen(s[0].sql); s[0].kind = PDB_RESTRICTED_EXECUTE; s[0].params = &value; s[0].param_count = 1;
    s[1].sql = "SELECT v FROM messages"; s[1].sql_bytes = (int)strlen(s[1].sql); s[1].kind = PDB_RESTRICTED_QUERY;
    report.size = sizeof(report); report.version = 1;
    CHECK1400(PDb_ExecuteRestrictedEx(db, s, 2, &ex, &report) == PDB_OK && report.row_count == 1 && report.changes == 1);
    before = report; ex.max_text_bytes = 32767;
    CHECK1400(PDb_ExecuteRestrictedEx(db, s, 1, &ex, &report) == PDB_LIMIT && !memcmp(&before, &report, sizeof(report)));
    CHECK1400(PDb_ExecuteRestrictedEx(db, s + 1, 1, &ex, &report) == PDB_LIMIT);
    memset(&legacy, 0, sizeof(legacy)); legacy.size = sizeof(legacy); legacy.version = 1; legacy.vm_budget = 100000; legacy.row = db_row1400; legacy.user_data = text;
    CHECK1400(PDb_ExecuteRestricted(db, s, 1, &legacy, &report) == PDB_LIMIT);
    CHECK1400(PDb_ExecuteRestricted(db, s + 1, 1, &legacy, &report) == PDB_LIMIT);
    ex.max_text_bytes = 0; CHECK1400(PDb_ExecuteRestrictedEx(db, s, 1, &ex, &report) == PDB_INVALID_ARGUMENT);
    ex.max_text_bytes = 65537; CHECK1400(PDb_ExecuteRestrictedEx(db, s, 1, &ex, &report) == PDB_INVALID_ARGUMENT);
    memset(text, 'x', 65537); value.text_bytes = 65537; ex.max_text_bytes = 65536;
    CHECK1400(PDb_ExecuteRestrictedEx(db, s, 1, &ex, &report) == PDB_LIMIT);
    ok = 1;
done:
    if (db) PDb_Close(db); free(text); return ok;
}
static int core1400(void)
{
    HANDLE doc;
    char* fragment;
    char* text;
    char* p;
    unsigned int i;
    int bytes, ok;
    doc = NULL; fragment = NULL; text = NULL; ok = 0;
    fragment = (char*)malloc(65538); text = (char*)malloc(65538); CHECK1400(fragment && text);
    p = fragment;
    for (i = 0; i < 100; i++) { memcpy(p, "<div>", 5); p += 5; memset(p, 'x', 320); p += 320; memcpy(p, "</div>", 6); p += 6; }
    *p = 0;
    doc = PCore_ParseHTML(html1400, sizeof(html1400)-1); CHECK1400(doc);
    CHECK1400(PCore_NodeSetInnerHTMLById(doc, "target", fragment) == 0);
    CHECK1400(PCore_NodeTextContentById(doc, "target", text, 65538, &bytes) == 0 && bytes == 32000);
    CHECK1400(PCore_NodeInsertAdjacentHTMLById(doc, "adj", PCORE_NODE_ADJACENT_HTML_BEFORE_END, fragment) == 0);
    CHECK1400(PCore_NodeTextContentById(doc, "adj", text, 65538, &bytes) == 0 && bytes == 32000);
    memset(fragment, 'y', 65537); fragment[65537] = 0;
    CHECK1400(PCore_NodeSetInnerHTMLById(doc, "target", fragment) == 3);
    CHECK1400(PCore_NodeInsertAdjacentHTMLById(doc, "adj", PCORE_NODE_ADJACENT_HTML_BEFORE_END, fragment) == 3);
    p = fragment; for (i = 0; i < 257; i++) { memcpy(p, "<div></div>", 11); p += 11; } *p = 0;
    CHECK1400(PCore_NodeSetInnerHTMLById(doc, "target", fragment) == 3);
    CHECK1400(PCore_NodeInsertAdjacentHTMLById(doc, "adj", PCORE_NODE_ADJACENT_HTML_BEFORE_END, fragment) == 3);
    CHECK1400(PCore_NodeTextContentById(doc, "target", text, 65538, &bytes) == 0 && bytes == 32000 && text[0] == 'x');
    CHECK1400(PCore_NodeTextContentById(doc, "adj", text, 65538, &bytes) == 0 && bytes == 32000 && text[0] == 'x');
    p = fragment; for (i = 0; i < 256; i++) { memcpy(p, "<div></div>", 11); p += 11; } *p = 0;
    CHECK1400(PCore_NodeSetInnerHTMLById(doc, "target", fragment) == 0);
    p = fragment; for (i = 0; i < 256; i++) { memcpy(p, "<div><i></i></div>", 18); p += 18; } *p = 0;
    CHECK1400(PCore_NodeSetInnerHTMLById(doc, "target", fragment) == 0);
    /* One extra descendant exceeds 512 nodes without exceeding direct children. */
    memcpy(fragment, "<div><i><b></b></i></div>", 25);
    p = fragment + 25; for (i = 1; i < 256; i++) { memcpy(p, "<div><i></i></div>", 18); p += 18; } *p = 0;
    CHECK1400(PCore_NodeSetInnerHTMLById(doc, "target", fragment) == 3);
    p = fragment; memcpy(p, "<section id='replaced'>", 23); p += 23;
    for (i = 0; i < 100; i++) { memcpy(p, "<div>", 5); p += 5; memset(p, 'x', 320); p += 320; memcpy(p, "</div>", 6); p += 6; }
    memcpy(p, "</section>", 11);
    CHECK1400(PCore_NodeSetOuterHTMLById(doc, "target", fragment) == 0 && PCore_NodeExistsById(doc, "replaced"));
    CHECK1400(PCore_NodeTextContentById(doc, "replaced", text, 65538, &bytes) == 0 && bytes == 32000);
    memset(fragment, 'y', 65537); fragment[65537] = 0;
    CHECK1400(PCore_NodeSetOuterHTMLById(doc, "replaced", fragment) == 3 && PCore_NodeExistsById(doc, "replaced"));
    ok = 1;
done:
    if (doc) PCore_FreeDocument(doc); free(fragment); free(text); return ok;
}
static int queue1400(PRuntimeStorageHandle storage)
{
    static const char query[] = "{\"version\":1,\"method\":\"query\",\"sql\":\"SELECT v FROM messages\",\"params\":[]}";
    static const char prefix[] = "{\"version\":1,\"method\":\"execute\",\"sql\":\"INSERT INTO messages VALUES(?)\",\"params\":[{\"type\":\"text\",\"value\":\"";
    PRuntimeServiceQueueHandle queue, v1;
    PRuntimeServiceQueueOptionsEx options;
    PRuntimeServiceQueueOptions old_options;
    PRuntimeServiceRequest request;
    PRuntimeServiceResult legacy, sentinel;
    PRuntimeServiceResultHeader header, before;
    PRuntimeServiceQueueInfo info;
    char* input;
    char* output;
    unsigned int i, at, written, processed;
    int ok;
    queue = NULL; v1 = NULL; input = NULL; output = NULL; ok = 0;
    input = (char*)malloc(65538); output = (char*)malloc(65538); CHECK1400(input && output);
    strcpy(input, prefix); at = (unsigned int)strlen(input);
    for (i = 0; i < 30720; i += 3) memcpy(input + at + i, "\xe4\xb8\xad", 3);
    strcpy(input + at + 30720, "\"}]}");
    memset(&options, 0, sizeof(options)); options.size = sizeof(options); options.version = PRUNTIME_SERVICE_QUEUE_EX_VERSION;
    options.tab_id = 1; options.page_generation = 2; options.delivery_thread_id = GetCurrentThreadId(); options.max_json_bytes = 65536;
    options.max_json_bytes = 4095; CHECK1400(PRuntime_ServiceQueueCreateEx(storage, &options, &queue) == PRUNTIME_ARGUMENT && !queue);
    options.max_json_bytes = 65537; CHECK1400(PRuntime_ServiceQueueCreateEx(storage, &options, &queue) == PRUNTIME_ARGUMENT && !queue);
    options.max_json_bytes = 65536;
    strcpy(output, "unchanged"); written = 77;
    CHECK1400(PRuntime_StorageExecuteJson(storage, input, (unsigned int)strlen(input), output, 65537, &written) == PRUNTIME_LIMIT && written == 77 && !strcmp(output, "unchanged"));
    CHECK1400(PRuntime_StorageExecuteJsonEx(storage, input, (unsigned int)strlen(input), output, 65536, &written, 65536) == PRUNTIME_LIMIT && written == 77);
    CHECK1400(PRuntime_ServiceQueueCreateEx(storage, &options, &queue) == PRUNTIME_OK);
    memset(&request, 0, sizeof(request)); request.size = sizeof(request); request.version = 1;
    request.tab_id = 1; request.page_generation = 2; request.bridge_id = 3; request.request_id = 1; request.method = "storage.sql";
    request.json = input; request.json_bytes = (unsigned int)strlen(input);
    CHECK1400(PRuntime_ServiceQueueSubmit(queue, &request) == PRUNTIME_OK);
    memset(input, 'z', request.json_bytes); /* submit owns its copy */
    CHECK1400(PRuntime_ServiceQueueProcessOne(queue, &processed) == PRUNTIME_OK && processed == 1);
    header.size = sizeof(header); header.version = 2;
    CHECK1400(PRuntime_ServiceQueueTakeResultEx(queue, &header, output, 65537) == PRUNTIME_OK && header.result == PRUNTIME_OK);
    request.request_id++; request.json = query; request.json_bytes = sizeof(query)-1;
    CHECK1400(PRuntime_ServiceQueueSubmit(queue, &request) == PRUNTIME_OK);
    CHECK1400(PRuntime_ServiceQueueProcessOne(queue, &processed) == PRUNTIME_OK);
    memset(&legacy, 0xa5, sizeof(legacy)); legacy.size = sizeof(legacy); legacy.version = 1; sentinel = legacy;
    CHECK1400(PRuntime_ServiceQueueTakeResult(queue, &legacy) == PRUNTIME_LIMIT && !memcmp(&legacy, &sentinel, sizeof(legacy)));
    before = header; strcpy(output, "unchanged");
    CHECK1400(PRuntime_ServiceQueueTakeResultEx(queue, &header, output, 4097) == PRUNTIME_LIMIT && !memcmp(&header, &before, sizeof(header)) && !strcmp(output, "unchanged"));
    CHECK1400(PRuntime_ServiceQueueTakeResultEx(queue, &header, output, 65537) == PRUNTIME_OK && header.result == PRUNTIME_OK && header.json_bytes > 30720);
    CHECK1400(strstr(output, "\xe4\xb8\xad") && !memcmp(strstr(output, "\xe4\xb8\xad") + 30717, "\xe4\xb8\xad\"", 4));
    for (i = 0; i < 30720; i += 3) CHECK1400(!memcmp(strstr(output, "\xe4\xb8\xad") + i, "\xe4\xb8\xad", 3));
    memset(input, 'x', 65537); request.request_id++; request.json = input; request.json_bytes = 65537;
    CHECK1400(PRuntime_ServiceQueueSubmit(queue, &request) == PRUNTIME_LIMIT);
    written = 77; strcpy(output, "unchanged");
    CHECK1400(PRuntime_StorageExecuteJsonEx(storage, input, 65537, output, 65537, &written, 65536) == PRUNTIME_STATE);
    request.json = query; request.json_bytes = sizeof(query)-1;
    CHECK1400(PRuntime_ServiceQueueSubmit(queue, &request) == PRUNTIME_OK);
    CHECK1400(PRuntime_ServiceQueueCancel(queue, 3, request.request_id) == PRUNTIME_OK);
    request.request_id++; CHECK1400(PRuntime_ServiceQueueSubmit(queue, &request) == PRUNTIME_OK);
    CHECK1400(PRuntime_ServiceQueueProcessOne(queue, &processed) == PRUNTIME_OK);
    CHECK1400(PRuntime_ServiceQueueCancel(queue, 3, request.request_id) == PRUNTIME_OK);
    request.request_id++; CHECK1400(PRuntime_ServiceQueueSubmit(queue, &request) == PRUNTIME_OK);
    CHECK1400(PRuntime_ServiceQueueRevoke(queue) == PRUNTIME_OK);
    info.size = sizeof(info); info.version = 1;
    CHECK1400(PRuntime_ServiceQueueGetInfo(queue, &info) == PRUNTIME_OK && info.revoked && !info.waiting && !info.running && !info.completed);
    CHECK1400(PRuntime_ServiceQueueClose(&queue) == PRUNTIME_OK);
    CHECK1400(PRuntime_StorageExecuteJsonEx(storage, query, sizeof(query)-1, output, 65537, &written, 4095) == PRUNTIME_ARGUMENT);
    CHECK1400(PRuntime_StorageExecuteJsonEx(storage, query, sizeof(query)-1, output, 65537, &written, 65537) == PRUNTIME_ARGUMENT);
    /* Overflow is checked before any SQL; output and count stay untouched. */
    CHECK1400(PRuntime_StorageExecuteJsonEx(storage, input, 65537, output, 65537, &written, 65536) == PRUNTIME_LIMIT && written == 77 && !strcmp(output, "unchanged"));
    CHECK1400(PRuntime_StorageExecuteJsonEx(storage, query, sizeof(query)-1, output, 65537, &written, 65536) == PRUNTIME_OK);
    CHECK1400(strstr(output, "\"rowCount\":1"));
    /* Result expansion must roll back an earlier DML in the same batch. */
    strcpy(input, "{\"version\":1,\"method\":\"transaction\",\"statements\":[{\"kind\":\"execute\",\"sql\":\"INSERT INTO messages VALUES('rollback')\",\"params\":[]},{\"kind\":\"query\",\"sql\":\"SELECT v FROM messages UNION ALL SELECT v FROM messages UNION ALL SELECT v FROM messages\",\"params\":[]}]}");
    written = 77; strcpy(output, "unchanged");
    CHECK1400(PRuntime_StorageExecuteJsonEx(storage, input, (unsigned int)strlen(input), output, 65537, &written, 65536) == PRUNTIME_LIMIT && written == 77 && !strcmp(output, "unchanged"));
    CHECK1400(PRuntime_StorageExecuteJsonEx(storage, query, sizeof(query)-1, output, 65537, &written, 65536) == PRUNTIME_OK && strstr(output, "\"rowCount\":1"));
    memset(&old_options, 0, sizeof(old_options)); old_options.size = sizeof(old_options); old_options.version = 1;
    old_options.tab_id = 1; old_options.page_generation = 2; old_options.delivery_thread_id = GetCurrentThreadId();
    CHECK1400(PRuntime_ServiceQueueCreate(storage, &old_options, &v1) == PRUNTIME_OK);
    request.request_id = 1; request.json = "{\"version\":1,\"method\":\"query\",\"sql\":\"SELECT count(*) FROM messages\",\"params\":[]}"; request.json_bytes = (unsigned int)strlen(request.json);
    CHECK1400(PRuntime_ServiceQueueSubmit(v1, &request) == PRUNTIME_OK && PRuntime_ServiceQueueProcessOne(v1, &processed) == PRUNTIME_OK);
    CHECK1400(PRuntime_ServiceQueueTakeResultEx(v1, &header, output, 4097) == PRUNTIME_OK && header.result == PRUNTIME_OK);
    ok = 1;
done:
    if (queue) { PRuntime_ServiceQueueRevoke(queue); PRuntime_ServiceQueueClose(&queue); }
    if (v1) { PRuntime_ServiceQueueRevoke(v1); PRuntime_ServiceQueueClose(&v1); }
    free(input); free(output); return ok;
}
static int path1400(BudgetFixture* f, const WCHAR* kind, unsigned int mode)
{
    WCHAR module[MAX_PATH];
    WCHAR* slash;
    if (!GetModuleFileNameW(NULL, module, MAX_PATH)) return 0;
    slash = wcsrchr(module, L'\\'); if (!slash) return 0; *slash = 0;
#ifndef _WIN32_WCE
    /* Runtime's native path contract is CE-style rooted. Win32 executes this
     * fixture on the module's current drive, so keep that same rooted path. */
    if (module[1] == L':') memmove(module, module + 2, (wcslen(module + 2) + 1) * sizeof(WCHAR));
#endif
    if (wcslen(module) > MAX_PATH - 64) return 0;
    wsprintfW(f->wide_path, L"%s\\budget-%s-%lu-%u.db", module, kind, GetCurrentProcessId(), mode);
    if (GetFileAttributesW(f->wide_path) != INVALID_FILE_ATTRIBUTES) return 0;
    return WideCharToMultiByte(CP_UTF8, 0, f->wide_path, -1, f->path, sizeof(f->path), NULL, NULL) > 0;
}
static int directory1400(unsigned int v3)
{
    BudgetFixture f;
    PRuntimeDirectoryProvider provider;
    PRuntimeDirectoryHandle directory;
    PRuntimeStorageHandle storage;
    PRuntimeStorageProvider location;
    PRuntimeStorageOptions options;
    PRuntimeMigrationPlanOptions migration;
    PRuntimeMigrationPlanHandle plan;
    unsigned int mode, api;
    int ok, owned;
    memset(&f, 0, sizeof(f)); directory = NULL; storage = NULL; plan = NULL; ok = 0; owned = 0;
    memset(&provider, 0, sizeof(provider)); provider.size = sizeof(provider); provider.version = 1; provider.user_data = &f;
    provider.open_root = root1400; provider.close_root = root_close1400; provider.acquire_lock = lock1400; provider.release_lock = unlock1400;
    provider.read = read1400; provider.release_bytes = release1400;
    memset(&location, 0, sizeof(location)); location.size = sizeof(location); location.version = 1; location.user_data = &f;
    location.open_location = location1400; location.close_location = location_close1400;
    memset(&options, 0, sizeof(options)); options.size = sizeof(options); options.version = 1; options.vm_budget = 100000;
    memset(&migration, 0, sizeof(migration)); migration.size = sizeof(migration); migration.version = 1;
    for (mode = 0; mode < 3; mode++) {
        manifest1400(f.manifest, mode ? (v3 ? 3U : 2U) : 1U, 1,
            v3 && mode ? (mode == 2 ? "[\"ui.softkeys\"]" : "[\"storage.sql\",\"network.http\",\"clipboard.write\",\"ui.softkeys\"]") :
            mode == 2 ? "[\"network.http\"]" : mode ? "[\"storage.sql\",\"network.http\",\"clipboard.write\"]" : "[\"storage.sql\"]",
            mode == 2 ? "[]" : "[{\"version\":1,\"file\":\"one.sql\"}]");
        CHECK1400(PRuntime_DevelopmentDirectoryOpen("\\budget-root", 12, &provider, &directory) == PRUNTIME_OK);
        CHECK1400(PRuntime_DirectoryGetApiVersion(directory, &api) == PRUNTIME_OK && api == (mode ? (v3 ? 3U : 2U) : 1U));
        if (v3 && mode) CHECK1400(PRuntime_DirectoryGetLaunchMode(directory) == PRUNTIME_LAUNCH_STANDALONE);
        options.granted_permissions = migration.granted_permissions = v3 && mode ? PRUNTIME_PERMISSION_V3_ALL : BUDGET_V2_PERMISSIONS;
        if (mode) {
            options.granted_permissions |= v3 ? 16UL : 8UL; migration.granted_permissions |= v3 ? 16UL : 8UL;
            CHECK1400(PRuntime_DevelopmentStorageOpen(directory, &options, &location, &storage, NULL) == PRUNTIME_UNSUPPORTED && !storage);
            CHECK1400(PRuntime_DirectoryPrepareMigrations(directory, &migration, &plan) == PRUNTIME_UNSUPPORTED && !plan);
            options.granted_permissions = migration.granted_permissions = v3 ? PRUNTIME_PERMISSION_V3_ALL : BUDGET_V2_PERMISSIONS;
        }
        if (!mode) {
            CHECK1400(PRuntime_DevelopmentStorageOpen(directory, &options, &location, &storage, NULL) == PRUNTIME_UNSUPPORTED && !storage);
            CHECK1400(PRuntime_DirectoryPrepareMigrations(directory, &migration, &plan) == PRUNTIME_UNSUPPORTED && !plan);
            options.granted_permissions = migration.granted_permissions = PRUNTIME_PERMISSION_SQL;
        }
        if (mode == 2) {
            CHECK1400(PRuntime_DevelopmentStorageOpen(directory, &options, &location, &storage, NULL) == PRUNTIME_DENIED && !f.locations);
            CHECK1400(PRuntime_DirectoryPrepareMigrations(directory, &migration, &plan) == PRUNTIME_DENIED && !plan);
        } else {
            CHECK1400(PRuntime_DirectoryPrepareMigrations(directory, &migration, &plan) == PRUNTIME_OK);
            CHECK1400(PRuntime_MigrationPlanClose(&plan) == PRUNTIME_OK);
            CHECK1400(path1400(&f, L"dev", mode)); owned = 1;
            CHECK1400(PRuntime_DevelopmentStorageOpen(directory, &options, &location, &storage, NULL) == PRUNTIME_OK);
            if (mode == 1 && !queue1400(storage)) goto done;
            CHECK1400(PRuntime_StorageClose(&storage) == PRUNTIME_OK && !f.locations);
            CHECK1400(DeleteFileW(f.wide_path)); owned = 0;
        }
        CHECK1400(PRuntime_DirectoryClose(&directory) == PRUNTIME_OK && !f.roots && !f.locks);
    }
    ok = 1;
done:
    if (plan) PRuntime_MigrationPlanClose(&plan);
    if (storage) PRuntime_StorageClose(&storage);
    if (directory) PRuntime_DirectoryClose(&directory);
    if (owned) DeleteFileW(f.wide_path); return ok;
}
static int lifecycle1400(unsigned int api)
{
    BudgetFixture f, candidate;
    PRuntimeRevisionProvider resources, next_resources;
    PRuntimeRevisionOptions revision_options;
    PRuntimeRevisionHandle revision, next;
    PRuntimeInstallIntentOptions options;
    PRuntimeInstallIntentProvider intent_provider;
    PRuntimeInstallIntentHandle intent;
    PRuntimeInstallDataOptions data_options;
    PRuntimeInstallDataHandle data;
    PRuntimeInstallCommitHandle commit;
    PRuntimeInstallCommitInfo committed;
    PRuntimeStorageProvider location;
    PRuntimeInstalledStorageProvider existing;
    PRuntimeInstalledProvider installed;
    PRuntimeStorageOptions storage_options;
    PRuntimeStorageError storage_error;
    PRuntimeStorageHandle storage;
    PRuntimeResourceUpdateOptions update_options;
    PRuntimeResourceUpdateHandle update;
    PRuntimeUpdateProvider publication;
    PRuntimeUpdatePublishOptions publish_options;
    PRuntimeUpdatePublishHandle publish;
    PRuntimeRegistrationProvider coordination;
    PRuntimeRevokeOptions revoke;
    PRuntimeRegistrationRecord expected;
    unsigned int mode, step;
    int rc, ok, owned;
    memset(&f, 0, sizeof(f)); memset(&candidate, 0, sizeof(candidate));
    revision = NULL; next = NULL; intent = NULL; data = NULL; commit = NULL; storage = NULL; update = NULL; publish = NULL; ok = 0; owned = 0;
    memset(&revision_options, 0, sizeof(revision_options)); revision_options.size = sizeof(revision_options); revision_options.version = 1;
    memset(&options, 0, sizeof(options)); options.size = sizeof(options); options.version = 1; options.mode = PRUNTIME_INTENT_NEW;
    options.approval.size = sizeof(options.approval); options.approval.version = 1; options.approval.revision = options.approval.confirmed = 1;
    strcpy(options.approval.installation_id, "00112233445566778899aabbccddeeff");
    memset(&intent_provider, 0, sizeof(intent_provider)); intent_provider.size = sizeof(intent_provider); intent_provider.version = 1; intent_provider.user_data = &f;
    intent_provider.acquire = acquire1400; intent_provider.read = record_read1400; intent_provider.compare_exchange = cas1400; intent_provider.close = registry_close1400;
    memset(&location, 0, sizeof(location)); location.size = sizeof(location); location.version = 1; location.user_data = &f;
    location.open_location = location1400; location.close_location = location_close1400;
    memset(&existing, 0, sizeof(existing)); existing.size = sizeof(existing); existing.version = 1; existing.user_data = &f;
    existing.open_existing_location = location1400; existing.close_location = location_close1400;
    memset(&installed, 0, sizeof(installed)); installed.size = sizeof(installed); installed.version = 1; installed.user_data = &f;
    installed.open = installed_open1400; installed.refresh = installed_refresh1400; installed.close = registry_close1400;
    memset(&data_options, 0, sizeof(data_options)); data_options.size = sizeof(data_options); data_options.version = 1; data_options.vm_budget = 100000;
    memset(&storage_options, 0, sizeof(storage_options)); storage_options.size = sizeof(storage_options); storage_options.version = 1;
    storage_options.granted_permissions = api == 3 ? PRUNTIME_PERMISSION_V3_ALL : BUDGET_V2_PERMISSIONS; storage_options.vm_budget = 100000;
    memset(&update_options, 0, sizeof(update_options)); update_options.size = sizeof(update_options); update_options.version = 1; update_options.confirmed = 1;
    memset(&publication, 0, sizeof(publication)); publication.size = sizeof(publication); publication.version = 1; publication.user_data = &f;
    publication.read = pair_read1400; publication.compare_exchange = pair_cas1400;
    memset(&publish_options, 0, sizeof(publish_options)); publish_options.size = sizeof(publish_options); publish_options.version = 1;
    strcpy(publish_options.attempt_id, "ffeeddccbbaa99887766554433221100");
    memset(&coordination, 0, sizeof(coordination)); coordination.size = sizeof(coordination); coordination.version = 1; coordination.user_data = &f;
    coordination.acquire = acquire1400; coordination.read = record_read1400; coordination.close = registry_close1400;
    memset(&revoke, 0, sizeof(revoke)); revoke.size = sizeof(revoke); revoke.version = 1; revoke.confirmed = 1;
    for (mode = 0; mode < (api == 3 ? 3U : 2U); mode++) {
        f.exists = 0;
        manifest1400(f.manifest, api, 1, api == 3 ? (mode == 2 ? "[]" : mode ? "[\"ui.softkeys\"]" :
            "[\"storage.sql\",\"network.http\",\"clipboard.write\",\"ui.softkeys\"]") :
            mode ? "[\"network.http\"]" : "[\"storage.sql\",\"network.http\",\"clipboard.write\"]",
            mode ? "[]" : "[{\"version\":1,\"file\":\"one.sql\"}]");
        resources1400(&f, &resources);
        CHECK1400(PRuntime_PrepareRevision("\\budget-root", 12, &resources, &revision_options, &revision) == PRUNTIME_OK);
        CHECK1400(revision_run1400(revision) == PRUNTIME_REVISION_DONE);
        CHECK1400(PRuntime_InstallIntentBegin(revision, &options, &intent_provider, &intent) == PRUNTIME_OK);
        for (step = 0, rc = 0; step < 32 && !rc; step++) rc = PRuntime_InstallIntentStep(intent);
        CHECK1400(rc == PRUNTIME_INTENT_DONE && f.record.approval.runtime_api_version == api &&
            f.record.approval.approved_permissions == (api == 3 ? (mode == 2 ? 0UL : mode ?
            PRUNTIME_PERMISSION_SOFTKEYS : PRUNTIME_PERMISSION_V3_ALL) : mode ? PRUNTIME_PERMISSION_HTTP : BUDGET_V2_PERMISSIONS));
        if (!mode) {
            CHECK1400(path1400(&f, L"installed", mode)); owned = 1;
            CHECK1400(PRuntime_InstallDataBegin(intent, &data_options, &location, &data) == PRUNTIME_OK);
            for (step = 0, rc = 0; step < 32 && !rc; step++) rc = PRuntime_InstallDataStep(data);
            CHECK1400(rc == PRUNTIME_INSTALL_DATA_DONE);
        } else CHECK1400(PRuntime_InstallDataBegin(intent, &data_options, &location, &data) == PRUNTIME_DENIED && !data);
        CHECK1400(PRuntime_InstallCommitBegin(intent, data, &commit) == PRUNTIME_OK);
        for (step = 0, rc = 0; step < 32 && !rc; step++) rc = PRuntime_InstallCommitStep(commit);
        CHECK1400(rc == PRUNTIME_INSTALL_COMMIT_DONE);
        committed.size = sizeof(committed); committed.version = 1;
        CHECK1400(PRuntime_InstallCommitGetInfo(commit, &committed) == PRUNTIME_OK && committed.record.state == PRUNTIME_REG_READY);
        CHECK1400(PRuntime_InstallCommitClose(&commit) == PRUNTIME_OK);
        if (data) CHECK1400(PRuntime_InstallDataClose(&data) == PRUNTIME_OK);
        CHECK1400(PRuntime_InstallIntentClose(&intent) == PRUNTIME_OK);
        CHECK1400(PRuntime_RevisionClose(&revision) == PRUNTIME_OK && !f.registry && !f.locations && !f.roots);
        CHECK1400(PRuntime_OpenInstalled(options.approval.installation_id, 32, f.record.generation, &installed, &resources, &revision_options, &revision) == PRUNTIME_OK);
        CHECK1400(revision_run1400(revision) == PRUNTIME_REVISION_DONE);
        if (!mode) {
            storage_error.size = sizeof(storage_error); storage_error.version = 1;
            rc = PRuntime_InstalledStorageOpen(revision, &storage_options, &existing, &storage, &storage_error);
            if (rc != PRUNTIME_OK) {
                _snprintf(budget_error, sizeof(budget_error)-1, "InstalledStorageOpen rc=%d db=%d category=%d sqlite=%d: %.140s",
                    rc, storage_error.db_result, storage_error.db_category, storage_error.sqlite_code, storage_error.message);
                budget_error[sizeof(budget_error)-1] = 0; goto done;
            }
            if (!queue1400(storage)) goto done;
        } else CHECK1400(PRuntime_InstalledStorageOpen(revision, &storage_options, &existing, &storage, NULL) == PRUNTIME_DENIED && !storage);
        manifest1400(candidate.manifest, api, 2, api == 3 ? (mode == 2 ? "[]" : mode ? "[\"ui.softkeys\"]" :
            "[\"storage.sql\",\"network.http\",\"clipboard.write\",\"ui.softkeys\"]") :
            mode ? "[\"network.http\"]" : "[\"storage.sql\",\"network.http\",\"clipboard.write\"]",
            mode ? "[]" : "[{\"version\":1,\"file\":\"one.sql\"}]");
        resources1400(&candidate, &next_resources);
        CHECK1400(PRuntime_PrepareRevision("\\budget-next", 12, &next_resources, &revision_options, &next) == PRUNTIME_OK && revision_run1400(next) == PRUNTIME_REVISION_DONE);
        CHECK1400(PRuntime_ResourceUpdatePrepare(revision, next, storage, &update_options, &update) == PRUNTIME_OK);
        for (step = 0, rc = 0; step < 16 && !rc; step++) rc = PRuntime_ResourceUpdateStep(update);
        CHECK1400(rc == PRUNTIME_UPDATE_DONE);
        memset(&f.pair, 0, sizeof(f.pair)); f.pair.size = sizeof(f.pair); f.pair.version = 1; f.pair.current = f.record;
        CHECK1400(PRuntime_UpdatePublishBegin(update, &publish_options, &publication, &publish) == PRUNTIME_OK);
        for (step = 0, rc = 0; step < 32 && !rc; step++) rc = PRuntime_UpdatePublishStep(publish);
        CHECK1400(rc == PRUNTIME_UPDATE_DONE && f.record.approval.runtime_api_version == api && f.record.approval.revision == 2);
        CHECK1400(PRuntime_UpdatePublishClose(&publish) == PRUNTIME_OK && PRuntime_ResourceUpdateClose(&update) == PRUNTIME_OK);
        if (storage) CHECK1400(PRuntime_StorageClose(&storage) == PRUNTIME_OK);
        CHECK1400(PRuntime_RevisionClose(&revision) == PRUNTIME_OK);
        /* Reopen the published v2 revision before native revoke/restore. */
        next_resources.user_data = &f; strcpy(f.manifest, candidate.manifest);
        CHECK1400(PRuntime_OpenInstalledEx(options.approval.installation_id, 32, f.record.generation, 2, &installed, &next_resources, &revision_options, &revision) == PRUNTIME_OK && revision_run1400(revision) == PRUNTIME_REVISION_DONE);
        CHECK1400(PRuntime_RevisionClose(&revision) == PRUNTIME_OK);
        expected = f.record;
        CHECK1400(PRuntime_InstalledRevoke(&expected, &revoke, &coordination, &publication) == PRUNTIME_OK);
        CHECK1400(PRuntime_InstalledObserveRevocation(&expected, &coordination, &publication) == PRUNTIME_OK);
        expected = f.record;
        CHECK1400(PRuntime_InstalledRestore(next, &expected, &revoke, &coordination, &publication, &existing) == PRUNTIME_OK);
        CHECK1400(f.record.state == PRUNTIME_REG_READY && f.record.approval.runtime_api_version == api);
        CHECK1400(PRuntime_RevisionClose(&next) == PRUNTIME_OK && !f.roots && !f.registry && !f.locations && !f.hashes && !candidate.roots && !candidate.hashes);
        if (owned) { CHECK1400(DeleteFileW(f.wide_path)); owned = 0; }
    }
    ok = 1;
done:
    if (publish) PRuntime_UpdatePublishClose(&publish);
    if (update) PRuntime_ResourceUpdateClose(&update);
    if (storage) PRuntime_StorageClose(&storage);
    if (commit) PRuntime_InstallCommitClose(&commit);
    if (data) PRuntime_InstallDataClose(&data);
    if (intent) PRuntime_InstallIntentClose(&intent);
    if (revision) PRuntime_RevisionClose(&revision);
    if (next) PRuntime_RevisionClose(&next);
    if (owned) DeleteFileW(f.wide_path); return ok;
}
BOOL test1400_runtime_v2_and_budgets_contract(void)
{
    budget_error[0] = 0;
    return manifests1400() && db1400() && core1400() && directory1400(0) && lifecycle1400(2);
}
/* Shared native lifecycle fixture: v3 SQL+softkeys, softkeys-only and
 * permission-free installations all exercise the same public DLL APIs. */
BOOL test1401_runtime_v3_lifecycle_fixture(void)
{ budget_error[0] = 0; return directory1400(1) && lifecycle1400(3); }
