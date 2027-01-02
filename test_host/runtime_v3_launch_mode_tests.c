/* Offline fixtures/wiring/assertions only. Runtime owns admission semantics. */
#include <windows.h>
#include <wincrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "positron_runtime.h"

extern BOOL test1401_runtime_v3_lifecycle_fixture(void);
extern const char* test1400_runtime_v2_and_budgets_last_error(void);
static char launch_error[512];
const char* test1401_runtime_v3_last_error(void) { return launch_error; }
#define CHECK1401(x) do { if (!(x)) { _snprintf(launch_error, sizeof(launch_error)-1, "TEST 1401 line %d: %s", __LINE__, #x); launch_error[sizeof(launch_error)-1] = 0; goto done; } } while (0)
static void manifest1401(char* out, unsigned int api, const char* fields, const char* permissions)
{
    sprintf(out, "{\"manifestVersion\":1,\"id\":\"com.positron.launch\",\"name\":\"Launch\",\"version\":1,"
        "\"runtimeApiVersion\":%u,\"entry\":\"index.html\",\"permissions\":%s,\"migrations\":[]%s}",
        api, permissions, fields);
}
static int manifests1401(void)
{
    static const char* icons[] = { "\"assets/app.ico\"", "\"a.PNG\"", "\"a.BmP\"", "\"a.ICO\"",
        "\"a.svg\"", "\"a.exe\"", "\"../escape.ico\"", "\"\"", "123", "null", "true",
        "\"a\\\\b.ico\"", "\"a%20.ico\"", "\"a\\u0001.ico\"" };
    static const char* modes[] = { "\"fullscreen\"", "123", "\"\"", "null", "true", "{}" };
    PRuntimeManifestHandle m;
    PRuntimeManifestInfo info;
    char json[2048], field[1024], out[256], before[256];
    unsigned int api, i, n;
    int ok, rc;
    m = NULL; ok = 0;
    CHECK1401(PRuntime_ManifestGetLaunchMode(NULL) == PRUNTIME_LAUNCH_BROWSER);
    CHECK1401(PRuntime_DirectoryGetLaunchMode(NULL) == PRUNTIME_LAUNCH_BROWSER);
    n = 77;
    CHECK1401(PRuntime_ManifestGetIconPath(NULL, NULL, 0, &n) == PRUNTIME_ARGUMENT && n == 77);
    CHECK1401(PRuntime_DirectoryGetIconPath(NULL, NULL, 0, &n) == PRUNTIME_ARGUMENT && n == 77);
    for (api = 1; api <= 2; api++) {
        for (i = 0; i < 3; i++) {
            manifest1401(json, api, i == 0 ? ",\"launchMode\":\"browser\"" : i == 1 ? ",\"icon\":\"a.ico\"" : "",
                i == 2 ? "[\"ui.softkeys\"]" : "[]");
            CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) ==
                (i == 2 ? PRUNTIME_UNSUPPORTED : PRUNTIME_INVALID) && !m);
        }
    }
    manifest1401(json, 3, "", "[]");
    CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_OK);
    CHECK1401(PRuntime_ManifestGetLaunchMode(m) == PRUNTIME_LAUNCH_BROWSER);
    strcpy(out, "unchanged"); n = 77;
    CHECK1401(PRuntime_ManifestGetIconPath(m, out, sizeof(out), &n) == PRUNTIME_NOT_FOUND && n == 77 && !strcmp(out, "unchanged"));
    CHECK1401(PRuntime_ManifestGetIconPath(m, NULL, 0, &n) == PRUNTIME_NOT_FOUND && n == 77);
    CHECK1401(PRuntime_ManifestClose(&m) == PRUNTIME_OK);
    manifest1401(json, 3, ",\"icon\":\"assets/\xe4\xb8\xad.ICO\"", "[]");
    CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_OK);
    CHECK1401(PRuntime_ManifestGetIconPath(m, out, sizeof(out), &n) == PRUNTIME_OK &&
        n == 14 && !strcmp(out, "assets/\xe4\xb8\xad.ICO"));
    CHECK1401(PRuntime_ManifestClose(&m) == PRUNTIME_OK);
    manifest1401(json, 3, ",\"launchMode\":\"standalone\",\"icon\":\"assets/app.ico\"",
        "[\"storage.sql\",\"network.http\",\"clipboard.write\",\"ui.softkeys\"]");
    CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_OK);
    memset(json, 'x', strlen(json));
    CHECK1401(PRuntime_ManifestGetApiVersion(m, &api) == PRUNTIME_OK && api == 3);
    CHECK1401(PRuntime_ManifestGetLaunchMode(m) == PRUNTIME_LAUNCH_STANDALONE);
    info.size = sizeof(info); info.version = 1;
    CHECK1401(PRuntime_ManifestGetInfo(m, &info) == PRUNTIME_OK && info.requested_permissions == PRUNTIME_PERMISSION_V3_ALL);
    CHECK1401(PRuntime_ManifestGetIconPath(m, NULL, 0, &n) == PRUNTIME_OK && n == 14);
    CHECK1401(PRuntime_ManifestGetIconPath(m, out, 15, &n) == PRUNTIME_OK && n == 14 && !strcmp(out, "assets/app.ico"));
    memset(out, 0xa5, sizeof(out)); memcpy(before, out, sizeof(out)); n = 77;
    for (i = 1; i <= 14; i++)
        CHECK1401(PRuntime_ManifestGetIconPath(m, out, i, &n) == PRUNTIME_LIMIT && n == 77 && !memcmp(out, before, sizeof(out)));
    CHECK1401(PRuntime_ManifestGetIconPath(m, NULL, 1, &n) == PRUNTIME_ARGUMENT && n == 77);
    CHECK1401(PRuntime_ManifestGetIconPath(m, out, 0, &n) == PRUNTIME_ARGUMENT && n == 77);
    CHECK1401(PRuntime_ManifestGetIconPath(m, out, sizeof(out), NULL) == PRUNTIME_ARGUMENT && !memcmp(out, before, sizeof(out)));
    CHECK1401(PRuntime_ManifestClose(&m) == PRUNTIME_OK);
    for (i = 0; i < sizeof(icons)/sizeof(icons[0]); i++) {
        sprintf(field, ",\"icon\":%s", icons[i]); manifest1401(json, 3, field, "[]");
        rc = PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m);
        CHECK1401(rc == (i < 4 ? PRUNTIME_OK : PRUNTIME_INVALID));
        if (m) CHECK1401(PRuntime_ManifestClose(&m) == PRUNTIME_OK);
    }
    /* Path budget is measured in UTF-8 bytes, including the extension. */
    memset(out, 'a', 251); strcpy(out + 251, ".png");
    sprintf(field, ",\"icon\":\"%s\"", out); manifest1401(json, 3, field, "[]");
    CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_OK);
    CHECK1401(PRuntime_ManifestGetIconPath(m, NULL, 0, &n) == PRUNTIME_OK && n == 255);
    CHECK1401(PRuntime_ManifestClose(&m) == PRUNTIME_OK);
    memset(field, 'a', 256); field[256] = 0;
    sprintf(json, ",\"icon\":\"%s.ico\"", field); strcpy(field, json); manifest1401(json, 3, field, "[]");
    CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_INVALID && !m);
    for (i = 0; i < sizeof(modes)/sizeof(modes[0]); i++) {
        sprintf(field, ",\"launchMode\":%s", modes[i]); manifest1401(json, 3, field, "[]");
        CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_INVALID && !m);
    }
    for (i = 0; i < 2; i++) {
        manifest1401(json, 3, i ? ",\"launchMode\":\"browser\"" : "", "[\"ui.softkeys\"]");
        CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_INVALID && !m);
    }
    manifest1401(json, 3, ",\"launchMode\":\"standalone\"", "[\"ui.softkeys\",\"ui.softkeys\"]");
    CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_INVALID && !m);
    manifest1401(json, 3, ",\"extra\":1", "[]");
    CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_INVALID && !m);
    manifest1401(json, 5, "", "[]");
    CHECK1401(PRuntime_ManifestCreate(json, (unsigned int)strlen(json), &m) == PRUNTIME_UNSUPPORTED && !m);
    ok = 1;
done:
    if (m) PRuntime_ManifestClose(&m);
    return ok;
}
typedef struct LaunchFixture {
    char manifest[2048];
    unsigned int icon_bytes, missing, roots, locks, hashes, bad_guard, registry;
    PRuntimeDirectoryHandle directory;
    PRuntimeInstalledRecord record;
} LaunchFixture;
typedef struct LaunchHash { HCRYPTPROV provider; HCRYPTHASH hash; } LaunchHash;
static int root1401(void* user, const char* path, unsigned int bytes, PRuntimeDirectoryRoot* out)
{
    LaunchFixture* f;
    f = (LaunchFixture*)user; out->root = f; f->roots++;
    memcpy(out->canonical, path, bytes); out->canonical[bytes] = 0; out->canonical_bytes = bytes;
    return PRUNTIME_OK;
}
static void close_root1401(void* user, void* token)
{ (void)token; ((LaunchFixture*)user)->roots--; }
static int lock1401(void* user, const char* name, void** token)
{ (void)name; *token = user; ((LaunchFixture*)user)->locks++; return PRUNTIME_OK; }
static void unlock1401(void* user, void* token)
{ (void)token; ((LaunchFixture*)user)->locks--; }
static int read1401(void* user, void* token, const char* key, unsigned int limit, PRuntimeBorrowedBytes* out)
{
    LaunchFixture* f;
    char buffer[32];
    unsigned int n;
    (void)token; f = (LaunchFixture*)user;
    if (f->directory) {
        strcpy(buffer, "unchanged"); n = 77;
        if (PRuntime_DirectoryGetLaunchMode(f->directory) != PRUNTIME_LAUNCH_BROWSER ||
            PRuntime_DirectoryGetIconPath(f->directory, buffer, sizeof(buffer), &n) != PRUNTIME_STATE ||
            n != 77 || strcmp(buffer, "unchanged")) f->bad_guard++;
    }
    if (strcmp(key, "manifest.json") && strcmp(key, "index.html")) return PRUNTIME_IO;
    out->data = !strcmp(key, "manifest.json") ? f->manifest : "fixture";
    out->bytes = (unsigned int)strlen((const char*)out->data);
    if (out->bytes > limit) return PRUNTIME_LIMIT;
    out->token = user; return PRUNTIME_OK;
}
static void release1401(void* user, void* token, PRuntimeBorrowedBytes* out)
{ (void)user; (void)token; (void)out; }
static int enum1401(void* user, void* token, unsigned int index, PRuntimeRevisionFile* out)
{
    LaunchFixture* f;
    (void)token; f = (LaunchFixture*)user;
    if (index >= (f->missing ? 2U : 3U)) return PRUNTIME_NOT_FOUND;
    strcpy(out->path, index == 0 ? "manifest.json" : index == 1 ? "index.html" : "assets/app.ico");
    out->file_bytes = index == 0 ? (unsigned int)strlen(f->manifest) : index == 1 ? 7U : f->icon_bytes;
    return PRUNTIME_OK;
}
static int read_at1401(void* user, void* token, const char* key, unsigned int offset,
        void* out, unsigned int capacity, unsigned int* written)
{
    LaunchFixture* f;
    const char* text;
    unsigned int bytes;
    (void)token; f = (LaunchFixture*)user;
    text = !strcmp(key, "manifest.json") ? f->manifest : !strcmp(key, "index.html") ? "fixture" : NULL;
    bytes = text ? (unsigned int)strlen(text) : f->icon_bytes;
    if (offset > bytes) return PRUNTIME_IO;
    bytes -= offset; if (bytes > capacity) bytes = capacity;
    if (text) memcpy(out, text + offset, bytes); else memset(out, 0x5a, bytes);
    *written = bytes; return PRUNTIME_OK;
}
static int hash_begin1401(void* user, void** out)
{
    LaunchHash* h;
    unsigned int type;
    h = (LaunchHash*)calloc(1, sizeof(*h)); if (!h) return PRUNTIME_MEMORY;
    for (type = 0; type < 2; type++) {
        if (CryptAcquireContext(&h->provider, NULL, NULL, type ? 24 : PROV_RSA_FULL, CRYPT_VERIFYCONTEXT) &&
            CryptCreateHash(h->provider, CALG_SHA_256, 0, 0, &h->hash)) break;
        if (h->provider) CryptReleaseContext(h->provider, 0);
        h->provider = 0;
    }
    if (!h->hash) { free(h); return PRUNTIME_UNSUPPORTED; }
    *out = h; ((LaunchFixture*)user)->hashes++; return PRUNTIME_OK;
}
static int hash_update1401(void* user, void* token, const void* bytes, unsigned int count)
{ (void)user; return CryptHashData(((LaunchHash*)token)->hash, (const BYTE*)bytes, count, 0) ? PRUNTIME_OK : PRUNTIME_IO; }
static int hash_finish1401(void* user, void* token, unsigned char out[32])
{ DWORD n; (void)user; n = 32; return CryptGetHashParam(((LaunchHash*)token)->hash, HP_HASHVAL, out, &n, 0) && n == 32 ? PRUNTIME_OK : PRUNTIME_IO; }
static void hash_close1401(void* user, void* token)
{ LaunchHash* h; h = (LaunchHash*)token; CryptDestroyHash(h->hash); CryptReleaseContext(h->provider, 0); free(h); ((LaunchFixture*)user)->hashes--; }
static int installed_refresh1401(void* user, void* token, PRuntimeInstalledRecord* out)
{ (void)token; *out = ((LaunchFixture*)user)->record; return PRUNTIME_OK; }
static int installed_open1401(void* user, const char* id, PRuntimeInstalledRecord* out, void** token)
{ (void)id; *token = user; ((LaunchFixture*)user)->registry++; return installed_refresh1401(user, user, out); }
static void installed_close1401(void* user, void* token)
{ (void)token; ((LaunchFixture*)user)->registry--; }
static DWORD WINAPI thread1401(void* user)
{
    LaunchFixture* f;
    char out[32];
    unsigned int n;
    f = (LaunchFixture*)user; n = 77; strcpy(out, "unchanged");
    if (PRuntime_DirectoryGetLaunchMode(f->directory) != PRUNTIME_LAUNCH_BROWSER ||
        PRuntime_DirectoryGetIconPath(f->directory, out, sizeof(out), &n) != PRUNTIME_STATE ||
        n != 77 || strcmp(out, "unchanged")) f->bad_guard++;
    return 0;
}
static int native1401(void)
{
    LaunchFixture f;
    PRuntimeDirectoryProvider dp;
    PRuntimeRevisionProvider rp;
    PRuntimeRevisionHandle revision;
    PRuntimeInstalledProvider installed;
    PRuntimeApprovalOptions approval;
    PRuntimeResourceReference reference;
    HANDLE thread;
    char out[32], before[32];
    unsigned int i, step, n, api;
    int rc, ok;
    memset(&f, 0, sizeof(f)); revision = NULL; thread = NULL; ok = 0;
    manifest1401(f.manifest, 3, ",\"launchMode\":\"standalone\",\"icon\":\"assets/app.ico\"", "[\"ui.softkeys\"]");
    memset(&dp, 0, sizeof(dp)); dp.size = sizeof(dp); dp.version = 1; dp.user_data = &f;
    dp.open_root = root1401; dp.close_root = close_root1401; dp.acquire_lock = lock1401;
    dp.release_lock = unlock1401; dp.read = read1401; dp.release_bytes = release1401;
    CHECK1401(PRuntime_DevelopmentDirectoryOpen("\\launch-root", 12, &dp, &f.directory) == PRUNTIME_OK);
    CHECK1401(PRuntime_DirectoryGetApiVersion(f.directory, &api) == PRUNTIME_OK && api == 3);
    CHECK1401(PRuntime_DirectoryGetLaunchMode(f.directory) == PRUNTIME_LAUNCH_STANDALONE);
    CHECK1401(PRuntime_DirectoryGetIconPath(f.directory, NULL, 0, &n) == PRUNTIME_OK && n == 14);
    CHECK1401(PRuntime_DirectoryGetIconPath(f.directory, out, 15, &n) == PRUNTIME_OK && !strcmp(out, "assets/app.ico"));
    memset(out, 0xa5, sizeof(out)); memcpy(before, out, sizeof(out)); n = 77;
    CHECK1401(PRuntime_DirectoryGetIconPath(f.directory, out, 14, &n) == PRUNTIME_LIMIT && n == 77 && !memcmp(out, before, sizeof(out)));
    CHECK1401(PRuntime_DirectoryGetIconPath(f.directory, NULL, 1, &n) == PRUNTIME_ARGUMENT && n == 77);
    CHECK1401(PRuntime_DirectoryGetIconPath(f.directory, out, 0, &n) == PRUNTIME_ARGUMENT && n == 77);
    CHECK1401(PRuntime_DirectoryGetIconPath(f.directory, out, sizeof(out), NULL) == PRUNTIME_ARGUMENT);
    thread = CreateThread(NULL, 0, thread1401, &f, 0, NULL); CHECK1401(thread);
    CHECK1401(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0); CloseHandle(thread); thread = NULL;
    reference.size = sizeof(reference); reference.version = 1;
    CHECK1401(PRuntime_DirectoryReadResource(f.directory, NULL, 0, "index.html", 10, out, sizeof(out), &n, &reference) == PRUNTIME_OK && !f.bad_guard);
    CHECK1401(PRuntime_DirectoryClose(&f.directory) == PRUNTIME_OK && !f.roots && !f.locks);
    memset(&rp, 0, sizeof(rp)); rp.size = sizeof(rp); rp.version = 1; rp.user_data = &f;
    rp.digest_algorithm = PRUNTIME_DIGEST_SHA256; rp.open_root = root1401; rp.close_root = close_root1401;
    rp.enumerate_file = enum1401; rp.read_at = read_at1401; rp.hash_begin = hash_begin1401;
    rp.hash_update = hash_update1401; rp.hash_finish = hash_finish1401; rp.hash_close = hash_close1401;
    for (i = 0; i < 4; i++) {
        f.missing = i == 2; f.icon_bytes = i == 0 ? 65536U : i == 1 ? 1U : 65537U;
        CHECK1401(PRuntime_PrepareRevision("\\launch-root", 12, &rp, NULL, &revision) == PRUNTIME_OK);
        rc = 0; for (step = 0; step < 100 && rc == 0; step++) rc = PRuntime_RevisionStep(revision);
        CHECK1401(rc == (i < 2 ? PRUNTIME_REVISION_DONE : i == 2 ? PRUNTIME_NOT_FOUND : PRUNTIME_LIMIT));
        if (i == 0) {
            memset(&approval, 0, sizeof(approval)); approval.size = sizeof(approval); approval.version = 1;
            approval.confirmed = 1; approval.revision = 1;
            strcpy(approval.installation_id, "00112233445566778899aabbccddeeff");
            f.record.size = sizeof(f.record); f.record.version = 1; f.record.active = 1; f.record.generation = 1;
            strcpy(f.record.directory, "\\launch-root");
            f.record.approval.size = sizeof(f.record.approval); f.record.approval.version = 1;
            CHECK1401(PRuntime_RevisionBuildApproval(revision, &approval, &f.record.approval) == PRUNTIME_OK &&
                f.record.approval.runtime_api_version == 3 && f.record.approval.approved_permissions == PRUNTIME_PERMISSION_SOFTKEYS);
        }
        CHECK1401(PRuntime_RevisionClose(&revision) == PRUNTIME_OK && !f.roots && !f.hashes);
    }
    memset(&installed, 0, sizeof(installed)); installed.size = sizeof(installed); installed.version = 1;
    installed.user_data = &f; installed.open = installed_open1401;
    installed.refresh = installed_refresh1401; installed.close = installed_close1401;
    for (i = 0; i < 4; i++) {
        f.missing = i == 2; f.icon_bytes = i == 3 ? 65537U : 65536U;
        if (i == 1)
            rc = PRuntime_OpenInstalledEx(approval.installation_id, 32, 1, 1, &installed, &rp, NULL, &revision);
        else rc = PRuntime_OpenInstalled(approval.installation_id, 32, 1, &installed, &rp, NULL, &revision);
        CHECK1401(rc == PRUNTIME_OK);
        for (step = 0; step < 100 && rc == 0; step++) rc = PRuntime_RevisionStep(revision);
        CHECK1401(rc == (i < 2 ? PRUNTIME_REVISION_DONE : i == 2 ? PRUNTIME_NOT_FOUND : PRUNTIME_LIMIT));
        CHECK1401(PRuntime_RevisionClose(&revision) == PRUNTIME_OK && !f.roots && !f.hashes && !f.registry);
    }
    ok = 1;
done:
    if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
    if (revision) PRuntime_RevisionClose(&revision);
    if (f.directory) PRuntime_DirectoryClose(&f.directory);
    return ok;
}
BOOL test_runtime_v3_launch_mode(void)
{
    launch_error[0] = 0;
    if (!manifests1401() || !native1401()) return FALSE;
    if (!test1401_runtime_v3_lifecycle_fixture()) {
        _snprintf(launch_error, sizeof(launch_error)-1, "V3 lifecycle: %s", test1400_runtime_v2_and_budgets_last_error());
        launch_error[sizeof(launch_error)-1] = 0; return FALSE;
    }
    return TRUE;
}
