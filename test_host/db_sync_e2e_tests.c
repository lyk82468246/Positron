/* test_host DB + HTTP(S) REST sync end-to-end contract test (TEST 1391).
 * Product semantics remain in positron_db.dll and positron_http.dll; this
 * file provides only an in-process loopback REST fixture, thin sync loop,
 * and assertions. */

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "positron_db.h"
#include "positron_http.h"
#include "positron_json.h"
#include "positron_tls.h"

#define SYNC_E2E_MAX_ROWS    48
#define SYNC_E2E_MAX_CHANGES 96
#define SYNC_E2E_MAX_OPS     96
#define SYNC_E2E_BUF_BYTES   65536

static char g_sync_e2e_error[256];

static void sync_e2e_set_error(const char *msg, int line)
{
    _snprintf(g_sync_e2e_error, sizeof(g_sync_e2e_error) - 1,
            "%s (line %d)", msg ? msg : "unknown error", line);
    g_sync_e2e_error[sizeof(g_sync_e2e_error) - 1] = '\0';
}

#define SYNC_CHECK(cond, msg) do { \
    if (!(cond)) { sync_e2e_set_error((msg), __LINE__); goto done; } \
} while (0)

static char *sync_e2e_dup_str(const char *s)
{
    size_t len;
    char *copy;
    if (s == NULL) {
        return NULL;
    }
    len = strlen(s);
    copy = (char *)malloc(len + 1);
    if (copy != NULL) {
        memcpy(copy, s, len + 1);
    }
    return copy;
}

typedef struct SyncE2eBuf {
    char *data;
    int len;
    int cap;
    int overflow;
} SyncE2eBuf;

static void sync_e2e_buf_init(SyncE2eBuf *b, char *storage, int cap)
{
    b->data = storage;
    b->len = 0;
    b->cap = cap;
    b->overflow = 0;
    if (cap > 0) {
        b->data[0] = '\0';
    }
}

static void sync_e2e_buf_put(SyncE2eBuf *b, const char *s, int n)
{
    if (b->overflow || s == NULL || n < 0) {
        return;
    }
    if (b->len + n >= b->cap) {
        b->overflow = 1;
        return;
    }
    if (n > 0) {
        memcpy(b->data + b->len, s, (size_t)n);
        b->len += n;
    }
    b->data[b->len] = '\0';
}

static void sync_e2e_buf_str(SyncE2eBuf *b, const char *s)
{
    if (s != NULL) {
        sync_e2e_buf_put(b, s, (int)strlen(s));
    }
}

static void sync_e2e_buf_json_str(SyncE2eBuf *b, const char *s)
{
    const unsigned char *p;
    char esc[8];
    sync_e2e_buf_put(b, "\"", 1);
    if (s != NULL) {
        for (p = (const unsigned char *)s; *p != '\0'; ++p) {
            if (*p == '\"' || *p == '\\') {
                esc[0] = '\\';
                esc[1] = (char)*p;
                sync_e2e_buf_put(b, esc, 2);
            } else if (*p < 0x20) {
                _snprintf(esc, sizeof(esc) - 1, "\\u%04x", (unsigned int)*p);
                esc[sizeof(esc) - 1] = '\0';
                sync_e2e_buf_str(b, esc);
            } else {
                sync_e2e_buf_put(b, (const char *)p, 1);
            }
        }
    }
    sync_e2e_buf_put(b, "\"", 1);
}

typedef struct SyncE2eRow {
    int used;
    char entity[32];
    char key[64];
    char version[32];
    int deleted;
    char *values_json;
} SyncE2eRow;

typedef struct SyncE2eChange {
    char entity[32];
    char key[64];
    char version[32];
    int deleted;
    char *values_json;
} SyncE2eChange;

typedef struct SyncE2eOp {
    char op_id[128];
    char *fingerprint;
    int is_conflict;
    char *result_json;
} SyncE2eOp;

typedef struct SyncE2eServer {
    CRITICAL_SECTION lock;
    int lock_init;
    int schema_version;
    char schema_hash[64];
    char auth_token[64];
    int pull_page_limit;
    int fault_mode;
    long next_version;
    SyncE2eRow rows[SYNC_E2E_MAX_ROWS];
    int change_count;
    SyncE2eChange changes[SYNC_E2E_MAX_CHANGES];
    int op_count;
    SyncE2eOp ops[SYNC_E2E_MAX_OPS];
    int request_count;
    int accept_count;
    int replay_hit_count;
    int last_status;
    SOCKET http_listen;
    unsigned short http_port;
    HANDLE http_thread;
    volatile LONG http_stopping;
    HANDLE tls_id;
    HANDLE tls_listener;
    int tls_port;
    HANDLE tls_thread;
    volatile LONG tls_stopping;
    char *http_req_buf;
    char *http_resp_buf;
    char *tls_req_buf;
    char *tls_resp_buf;
} SyncE2eServer;

static char *sync_e2e_make_note_values(const char *id, const char *title,
        int has_weight, const char *weight_text,
        const char *blob_b64, long rev)
{
    char storage[1024];
    char rev_text[32];
    SyncE2eBuf b;
    _snprintf(rev_text, sizeof(rev_text) - 1, "%ld", rev);
    rev_text[sizeof(rev_text) - 1] = '\0';
    sync_e2e_buf_init(&b, storage, (int)sizeof(storage));
    sync_e2e_buf_str(&b, "{\"id\":{\"t\":\"s\",\"v\":");
    sync_e2e_buf_json_str(&b, id);
    sync_e2e_buf_str(&b, "},\"title\":{\"t\":\"s\",\"v\":");
    sync_e2e_buf_json_str(&b, title);
    sync_e2e_buf_str(&b, "},\"weight\":");
    if (has_weight && weight_text != NULL) {
        sync_e2e_buf_str(&b, "{\"t\":\"r\",\"v\":");
        sync_e2e_buf_json_str(&b, weight_text);
        sync_e2e_buf_str(&b, "}");
    } else {
        sync_e2e_buf_str(&b, "{\"t\":\"n\",\"v\":null}");
    }
    sync_e2e_buf_str(&b, ",\"payload\":");
    if (blob_b64 != NULL) {
        sync_e2e_buf_str(&b, "{\"t\":\"b\",\"v\":");
        sync_e2e_buf_json_str(&b, blob_b64);
        sync_e2e_buf_str(&b, "}");
    } else {
        sync_e2e_buf_str(&b, "{\"t\":\"n\",\"v\":null}");
    }
    sync_e2e_buf_str(&b, ",\"rev\":{\"t\":\"i\",\"v\":");
    sync_e2e_buf_json_str(&b, rev_text);
    sync_e2e_buf_str(&b, "}}");
    if (b.overflow) {
        return NULL;
    }
    return sync_e2e_dup_str(b.data);
}

static SyncE2eRow *sync_e2e_find_row(SyncE2eServer *srv,
        const char *entity, const char *key, int create)
{
    int i;
    int free_idx;
    free_idx = -1;
    for (i = 0; i < SYNC_E2E_MAX_ROWS; ++i) {
        if (srv->rows[i].used) {
            if (strcmp(srv->rows[i].entity, entity) == 0 &&
                    strcmp(srv->rows[i].key, key) == 0) {
                return &srv->rows[i];
            }
        } else if (free_idx < 0) {
            free_idx = i;
        }
    }
    if (!create || free_idx < 0) {
        return NULL;
    }
    memset(&srv->rows[free_idx], 0, sizeof(SyncE2eRow));
    srv->rows[free_idx].used = 1;
    strncpy(srv->rows[free_idx].entity, entity, sizeof(srv->rows[free_idx].entity) - 1);
    strncpy(srv->rows[free_idx].key, key, sizeof(srv->rows[free_idx].key) - 1);
    strcpy(srv->rows[free_idx].version, "0");
    srv->rows[free_idx].deleted = 1;
    return &srv->rows[free_idx];
}

static int sync_e2e_apply_server_write_locked(SyncE2eServer *srv,
        const char *entity, const char *key, int deleted,
        const char *values_json, char *out_version, int out_cap)
{
    SyncE2eRow *row;
    SyncE2eChange *chg;
    char *copy_row;
    char *copy_chg;
    char ver[32];

    if (srv->change_count >= SYNC_E2E_MAX_CHANGES) {
        return 0;
    }
    row = sync_e2e_find_row(srv, entity, key, 1);
    if (row == NULL) {
        return 0;
    }
    copy_row = deleted ? NULL : sync_e2e_dup_str(values_json);
    copy_chg = deleted ? NULL : sync_e2e_dup_str(values_json);
    if (!deleted && (copy_row == NULL || copy_chg == NULL)) {
        free(copy_row);
        free(copy_chg);
        return 0;
    }
    srv->next_version += 1;
    _snprintf(ver, sizeof(ver) - 1, "%ld", srv->next_version);
    ver[sizeof(ver) - 1] = '\0';

    if (row->values_json != NULL) {
        free(row->values_json);
    }
    strncpy(row->version, ver, sizeof(row->version) - 1);
    row->version[sizeof(row->version) - 1] = '\0';
    row->deleted = deleted ? 1 : 0;
    row->values_json = copy_row;

    chg = &srv->changes[srv->change_count];
    memset(chg, 0, sizeof(*chg));
    strncpy(chg->entity, entity, sizeof(chg->entity) - 1);
    strncpy(chg->key, key, sizeof(chg->key) - 1);
    strncpy(chg->version, ver, sizeof(chg->version) - 1);
    chg->deleted = deleted ? 1 : 0;
    chg->values_json = copy_chg;
    srv->change_count += 1;

    if (out_version != NULL && out_cap > 0) {
        strncpy(out_version, ver, (size_t)out_cap - 1);
        out_version[out_cap - 1] = '\0';
    }
    return 1;
}

static SyncE2eOp *sync_e2e_find_op(SyncE2eServer *srv, const char *op_id)
{
    int i;
    for (i = 0; i < srv->op_count; ++i) {
        if (strcmp(srv->ops[i].op_id, op_id) == 0) {
            return &srv->ops[i];
        }
    }
    return NULL;
}

static int sync_e2e_record_op(SyncE2eServer *srv, const char *op_id,
        const char *fingerprint, int is_conflict, const char *result_json)
{
    SyncE2eOp *op;
    if (srv->op_count >= SYNC_E2E_MAX_OPS) {
        return 0;
    }
    op = &srv->ops[srv->op_count];
    memset(op, 0, sizeof(*op));
    strncpy(op->op_id, op_id, sizeof(op->op_id) - 1);
    op->fingerprint = sync_e2e_dup_str(fingerprint);
    op->is_conflict = is_conflict;
    op->result_json = sync_e2e_dup_str(result_json);
    if (op->fingerprint == NULL || op->result_json == NULL) {
        free(op->fingerprint);
        free(op->result_json);
        return 0;
    }
    srv->op_count += 1;
    return 1;
}

static int sync_e2e_ascii_lower(int c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A' + 'a';
    }
    return c;
}

static int sync_e2e_ci_prefix(const char *s, const char *prefix)
{
    while (*prefix != '\0') {
        if (*s == '\0' || sync_e2e_ascii_lower((unsigned char)*s) !=
                sync_e2e_ascii_lower((unsigned char)*prefix)) {
            return 0;
        }
        ++s;
        ++prefix;
    }
    return 1;
}

static int sync_e2e_find_header(const char *headers, int hdr_len,
        const char *name, char *out, int out_cap)
{
    int pos;
    int line_end;
    int nlen;
    int vstart;
    int vend;
    nlen = (int)strlen(name);
    pos = 0;
    while (pos < hdr_len) {
        line_end = pos;
        while (line_end < hdr_len && headers[line_end] != '\r' &&
                headers[line_end] != '\n') {
            ++line_end;
        }
        if (line_end - pos > nlen &&
                sync_e2e_ci_prefix(headers + pos, name) &&
                headers[pos + nlen] == ':') {
            vstart = pos + nlen + 1;
            while (vstart < line_end &&
                    (headers[vstart] == ' ' || headers[vstart] == '\t')) {
                ++vstart;
            }
            vend = line_end;
            while (vend > vstart &&
                    (headers[vend - 1] == ' ' || headers[vend - 1] == '\t')) {
                --vend;
            }
            if (vend - vstart >= out_cap) {
                vend = vstart + out_cap - 1;
            }
            if (vend > vstart) {
                memcpy(out, headers + vstart, (size_t)(vend - vstart));
            }
            out[vend - vstart] = '\0';
            return 1;
        }
        pos = line_end;
        while (pos < hdr_len && (headers[pos] == '\r' || headers[pos] == '\n')) {
            ++pos;
        }
    }
    out[0] = '\0';
    return 0;
}

static int sync_e2e_process_push_item(SyncE2eServer *srv, HANDLE op,
        SyncE2eBuf *acc_buf, int *acc_cnt,
        SyncE2eBuf *conf_buf, int *conf_cnt)
{
    const char *op_id;
    const char *entity;
    const char *key;
    const char *action;
    const char *base_ver;
    HANDLE vals;
    char *fp;
    char *vals_json;
    SyncE2eOp *prev;
    SyncE2eRow *cur;
    long base_num;
    long cur_num;
    char new_ver[32];
    char item_storage[2048];
    SyncE2eBuf ib;
    int deleted;

    op_id = PJson_GetString(op, "op_id");
    entity = PJson_GetString(op, "entity");
    key = PJson_GetString(op, "key");
    action = PJson_GetString(op, "action");
    base_ver = PJson_GetString(op, "base_version");
    if (!op_id || !entity || !key || !action || !base_ver) {
        return 400;
    }
    fp = PJson_Serialize(op);
    if (fp == NULL) {
        return 500;
    }
    prev = sync_e2e_find_op(srv, op_id);
    if (prev != NULL) {
        int same = (strcmp(prev->fingerprint, fp) == 0);
        PJson_FreeString(fp);
        if (!same) {
            return 409;
        }
        srv->replay_hit_count += 1;
        if (prev->is_conflict) {
            if (*conf_cnt > 0) sync_e2e_buf_put(conf_buf, ",", 1);
            sync_e2e_buf_str(conf_buf, prev->result_json);
            *conf_cnt += 1;
        } else {
            if (*acc_cnt > 0) sync_e2e_buf_put(acc_buf, ",", 1);
            sync_e2e_buf_str(acc_buf, prev->result_json);
            *acc_cnt += 1;
        }
        return 200;
    }

    cur = sync_e2e_find_row(srv, entity, key, 0);
    base_num = atol(base_ver);
    cur_num = (cur != NULL) ? atol(cur->version) : 0L;
    sync_e2e_buf_init(&ib, item_storage, (int)sizeof(item_storage));
    if (base_num != cur_num) {
        sync_e2e_buf_str(&ib, "{\"op_id\":");
        sync_e2e_buf_json_str(&ib, op_id);
        sync_e2e_buf_str(&ib, ",\"entity\":");
        sync_e2e_buf_json_str(&ib, entity);
        sync_e2e_buf_str(&ib, ",\"key\":");
        sync_e2e_buf_json_str(&ib, key);
        sync_e2e_buf_str(&ib, ",\"server_version\":");
        sync_e2e_buf_json_str(&ib, cur ? cur->version : "0");
        sync_e2e_buf_str(&ib, ",\"deleted\":");
        sync_e2e_buf_str(&ib, (!cur || cur->deleted) ? "true" : "false");
        sync_e2e_buf_str(&ib, ",\"values\":");
        sync_e2e_buf_str(&ib, (!cur || cur->deleted || !cur->values_json) ?
                "null" : cur->values_json);
        sync_e2e_buf_str(&ib, "}");
        if (!ib.overflow && sync_e2e_record_op(srv, op_id, fp, 1, ib.data)) {
            if (*conf_cnt > 0) sync_e2e_buf_put(conf_buf, ",", 1);
            sync_e2e_buf_str(conf_buf, ib.data);
            *conf_cnt += 1;
            PJson_FreeString(fp);
            return 200;
        }
        PJson_FreeString(fp);
        return 500;
    }

    deleted = (strcmp(action, "delete") == 0);
    vals_json = NULL;
    if (!deleted) {
        vals = PJson_GetObject(op, "values");
        if (vals == NULL || PJson_GetType(vals) != PJSON_TYPE_OBJECT) {
            PJson_FreeString(fp);
            return 400;
        }
        vals_json = PJson_Serialize(vals);
        if (vals_json == NULL) {
            PJson_FreeString(fp);
            return 500;
        }
    }
    if (!sync_e2e_apply_server_write_locked(srv, entity, key, deleted,
            vals_json, new_ver, (int)sizeof(new_ver))) {
        if (vals_json != NULL) PJson_FreeString(vals_json);
        PJson_FreeString(fp);
        return 500;
    }
    if (vals_json != NULL) {
        PJson_FreeString(vals_json);
    }
    sync_e2e_buf_str(&ib, "{\"op_id\":");
    sync_e2e_buf_json_str(&ib, op_id);
    sync_e2e_buf_str(&ib, ",\"version\":");
    sync_e2e_buf_json_str(&ib, new_ver);
    sync_e2e_buf_str(&ib, "}");
    if (!ib.overflow && sync_e2e_record_op(srv, op_id, fp, 0, ib.data)) {
        if (*acc_cnt > 0) sync_e2e_buf_put(acc_buf, ",", 1);
        sync_e2e_buf_str(acc_buf, ib.data);
        *acc_cnt += 1;
        srv->accept_count += 1;
        PJson_FreeString(fp);
        return 200;
    }
    PJson_FreeString(fp);
    return 500;
}

static int sync_e2e_handle_sync_json(SyncE2eServer *srv, const char *req_body,
        char *out_json, int out_cap)
{
    HANDLE root;
    HANDLE push_arr;
    double proto_d;
    double sver_d;
    double plim_d;
    const char *shash;
    const char *cursor_s;
    long req_cursor;
    int eff_limit;
    int push_n;
    int i;
    int status;
    char *acc_mem;
    char *conf_mem;
    SyncE2eBuf acc_buf;
    SyncE2eBuf conf_buf;
    SyncE2eBuf out_buf;
    int acc_cnt;
    int conf_cnt;
    int emitted;
    int avail;
    char next_cur[32];
    char num_s[32];

    root = PJson_Parse(req_body);
    if (root == NULL || PJson_GetType(root) != PJSON_TYPE_OBJECT) {
        if (root != NULL) PJson_Free(root);
        strncpy(out_json, "{\"error\":\"invalid_json\"}", (size_t)out_cap - 1);
        return 400;
    }
    if (!PJson_GetDouble(root, "protocol", &proto_d) || proto_d != 1.0 ||
            !PJson_GetDouble(root, "schema_version", &sver_d) ||
            (shash = PJson_GetString(root, "schema_hash")) == NULL ||
            (cursor_s = PJson_GetString(root, "cursor")) == NULL) {
        PJson_Free(root);
        strncpy(out_json, "{\"error\":\"invalid_request\"}", (size_t)out_cap - 1);
        return 400;
    }
    if ((int)sver_d != srv->schema_version ||
            strcmp(shash, srv->schema_hash) != 0) {
        PJson_Free(root);
        strncpy(out_json, "{\"error\":\"schema_mismatch\"}", (size_t)out_cap - 1);
        return 409;
    }
    eff_limit = 64;
    if (PJson_GetDouble(root, "pull_limit", &plim_d) &&
            plim_d >= 1.0 && plim_d <= 64.0) {
        eff_limit = (int)plim_d;
    }
    if (srv->pull_page_limit > 0 && srv->pull_page_limit < eff_limit) {
        eff_limit = srv->pull_page_limit;
    }
    acc_mem = (char *)malloc(16384);
    conf_mem = (char *)malloc(16384);
    if (acc_mem == NULL || conf_mem == NULL) {
        free(acc_mem);
        free(conf_mem);
        PJson_Free(root);
        strncpy(out_json, "{\"error\":\"oom\"}", (size_t)out_cap - 1);
        return 500;
    }
    sync_e2e_buf_init(&acc_buf, acc_mem, 16384);
    sync_e2e_buf_init(&conf_buf, conf_mem, 16384);
    acc_cnt = 0;
    conf_cnt = 0;
    status = 200;
    push_arr = PJson_GetObject(root, "push");
    if (push_arr != NULL && PJson_GetType(push_arr) == PJSON_TYPE_ARRAY) {
        push_n = PJson_GetArraySize(push_arr);
        for (i = 0; i < push_n; ++i) {
            status = sync_e2e_process_push_item(srv,
                    PJson_GetArrayItem(push_arr, i),
                    &acc_buf, &acc_cnt, &conf_buf, &conf_cnt);
            if (status != 200) {
                break;
            }
        }
    }
    req_cursor = atol(cursor_s);
    strncpy(next_cur, cursor_s, sizeof(next_cur) - 1);
    next_cur[sizeof(next_cur) - 1] = '\0';
    if (status == 200) {
        sync_e2e_buf_init(&out_buf, out_json, out_cap);
        _snprintf(num_s, sizeof(num_s) - 1, "%d", srv->schema_version);
        num_s[sizeof(num_s) - 1] = '\0';
        sync_e2e_buf_str(&out_buf, "{\"schema_version\":");
        sync_e2e_buf_str(&out_buf, num_s);
        sync_e2e_buf_str(&out_buf, ",\"schema_hash\":");
        sync_e2e_buf_json_str(&out_buf,
                srv->fault_mode == 6 ? "wrong-schema-hash" : srv->schema_hash);
        sync_e2e_buf_str(&out_buf, ",\"accepted\":[");
        sync_e2e_buf_str(&out_buf, acc_buf.data);
        sync_e2e_buf_str(&out_buf, "],\"conflicts\":[");
        sync_e2e_buf_str(&out_buf, conf_buf.data);
        sync_e2e_buf_str(&out_buf, "],\"changes\":[");
        avail = 0;
        emitted = 0;
        for (i = 0; i < srv->change_count; ++i) {
            if (atol(srv->changes[i].version) > req_cursor) {
                avail += 1;
                if (emitted < eff_limit) {
                    if (emitted > 0) sync_e2e_buf_put(&out_buf, ",", 1);
                    sync_e2e_buf_str(&out_buf, "{\"entity\":");
                    sync_e2e_buf_json_str(&out_buf, srv->changes[i].entity);
                    sync_e2e_buf_str(&out_buf, ",\"key\":");
                    sync_e2e_buf_json_str(&out_buf, srv->changes[i].key);
                    sync_e2e_buf_str(&out_buf, ",\"version\":");
                    sync_e2e_buf_json_str(&out_buf, srv->changes[i].version);
                    sync_e2e_buf_str(&out_buf, ",\"deleted\":");
                    sync_e2e_buf_str(&out_buf, srv->changes[i].deleted ? "true" : "false");
                    sync_e2e_buf_str(&out_buf, ",\"values\":");
                    sync_e2e_buf_str(&out_buf,
                            (srv->changes[i].deleted || !srv->changes[i].values_json) ?
                            "null" : srv->changes[i].values_json);
                    sync_e2e_buf_str(&out_buf, "}");
                    strncpy(next_cur, srv->changes[i].version, sizeof(next_cur) - 1);
                    next_cur[sizeof(next_cur) - 1] = '\0';
                    emitted += 1;
                }
            }
        }
        sync_e2e_buf_str(&out_buf, "],\"next_cursor\":");
        sync_e2e_buf_json_str(&out_buf, next_cur);
        sync_e2e_buf_str(&out_buf, ",\"has_more\":");
        sync_e2e_buf_str(&out_buf, (avail > emitted) ? "true}" : "false}");
        if (out_buf.overflow) {
            status = 500;
            strncpy(out_json, "{\"error\":\"overflow\"}", (size_t)out_cap - 1);
        }
    } else {
        strncpy(out_json, "{\"error\":\"push_rejected\"}", (size_t)out_cap - 1);
    }
    free(acc_mem);
    free(conf_mem);
    PJson_Free(root);
    return status;
}

static int sync_e2e_sock_recv(SOCKET sock, char *buf, int cap)
{
    fd_set rset;
    struct timeval tv;
    int n;
    FD_ZERO(&rset);
    FD_SET(sock, &rset);
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    n = select(0, &rset, NULL, NULL, &tv);
    if (n <= 0) {
        return n;
    }
    return recv(sock, buf, cap, 0);
}

static int sync_e2e_conn_write_all(int is_tls, SOCKET sock, HANDLE tls_conn,
        const char *buf, int len)
{
    int sent;
    int n;
    sent = 0;
    while (sent < len) {
        if (is_tls) {
            n = PTls_Write(tls_conn, buf + sent, len - sent);
        } else {
            n = send(sock, buf + sent, len - sent, 0);
        }
        if (n <= 0) {
            return 0;
        }
        sent += n;
    }
    return 1;
}

static int sync_e2e_read_http_request(int is_tls, SOCKET sock, HANDLE tls_conn,
        char *buf, int cap, int *out_hdr_len, int *out_body_len)
{
    int used;
    int hdr_len;
    int content_len;
    char *sep;
    char cl_val[32];
    DWORD started;
    int n;

    used = 0;
    hdr_len = -1;
    content_len = 0;
    started = GetTickCount();
    buf[0] = '\0';
    while ((DWORD)(GetTickCount() - started) < 6000 && used < cap - 1) {
        if (is_tls) {
            n = PTls_Read(tls_conn, buf + used, cap - 1 - used);
        } else {
            n = sync_e2e_sock_recv(sock, buf + used, cap - 1 - used);
        }
        if (n <= 0) {
            break;
        }
        used += n;
        buf[used] = '\0';
        if (hdr_len < 0) {
            sep = strstr(buf, "\r\n\r\n");
            if (sep != NULL) {
                hdr_len = (int)((sep - buf) + 4);
                if (sync_e2e_find_header(buf, hdr_len, "Content-Length",
                        cl_val, (int)sizeof(cl_val))) {
                    content_len = atoi(cl_val);
                    if (content_len < 0 || hdr_len + content_len >= cap) {
                        return 0;
                    }
                }
            }
        }
        if (hdr_len >= 0 && used >= hdr_len + content_len) {
            *out_hdr_len = hdr_len;
            *out_body_len = content_len;
            return 1;
        }
    }
    return 0;
}

static const char *sync_e2e_reason_phrase(int status)
{
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 404: return "Not Found";
        case 409: return "Conflict";
        default:  return "Internal Server Error";
    }
}

static void sync_e2e_serve_one_conn(SyncE2eServer *srv, int is_tls,
        SOCKET sock, HANDLE tls_conn, char *req_buf, char *resp_buf)
{
    int hdr_len;
    int body_len;
    char auth_val[128];
    char expect_auth[128];
    char resp_hdr[256];
    int status;
    int resp_len;
    int fmode;

    if (!sync_e2e_read_http_request(is_tls, sock, tls_conn,
            req_buf, SYNC_E2E_BUF_BYTES, &hdr_len, &body_len)) {
        return;
    }

    EnterCriticalSection(&srv->lock);
    srv->request_count += 1;
    fmode = srv->fault_mode;

    if (fmode == 4) {
        LeaveCriticalSection(&srv->lock);
        _snprintf(resp_hdr, sizeof(resp_hdr) - 1,
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                "Content-Length: 4096\r\nConnection: close\r\n\r\n"
                "{\"schema_version\":1");
        resp_hdr[sizeof(resp_hdr) - 1] = '\0';
        sync_e2e_conn_write_all(is_tls, sock, tls_conn,
                resp_hdr, (int)strlen(resp_hdr));
        return;
    }
    if (fmode == 5) {
        LeaveCriticalSection(&srv->lock);
        _snprintf(resp_hdr, sizeof(resp_hdr) - 1,
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                "Content-Length: 5242880\r\nConnection: close\r\n\r\n");
        resp_hdr[sizeof(resp_hdr) - 1] = '\0';
        sync_e2e_conn_write_all(is_tls, sock, tls_conn,
                resp_hdr, (int)strlen(resp_hdr));
        return;
    }

    _snprintf(expect_auth, sizeof(expect_auth) - 1,
            "Bearer %s", srv->auth_token);
    expect_auth[sizeof(expect_auth) - 1] = '\0';
    auth_val[0] = '\0';
    sync_e2e_find_header(req_buf, hdr_len, "Authorization",
            auth_val, (int)sizeof(auth_val));

    if (strncmp(req_buf, "POST /sync ", 11) != 0) {
        status = 404;
        strcpy(resp_buf, "{\"error\":\"not_found\"}");
    } else if (strcmp(auth_val, expect_auth) != 0) {
        status = 401;
        strcpy(resp_buf, "{\"error\":\"unauthorized\"}");
    } else if (fmode == 2) {
        status = 409;
        strcpy(resp_buf, "{\"error\":\"schema_mismatch\"}");
    } else if (fmode == 3) {
        status = 500;
        strcpy(resp_buf, "{\"error\":\"server_error\"}");
    } else if (fmode == 7) {
        status = 400;
        strcpy(resp_buf, "{\"error\":\"bad_request\"}");
    } else {
        req_buf[hdr_len + body_len] = '\0';
        status = sync_e2e_handle_sync_json(srv, req_buf + hdr_len,
                resp_buf, SYNC_E2E_BUF_BYTES);
    }
    srv->last_status = status;
    LeaveCriticalSection(&srv->lock);

    resp_len = (int)strlen(resp_buf);
    _snprintf(resp_hdr, sizeof(resp_hdr) - 1,
            "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\n"
            "Content-Length: %d\r\nConnection: close\r\n\r\n",
            status, sync_e2e_reason_phrase(status), resp_len);
    resp_hdr[sizeof(resp_hdr) - 1] = '\0';
    if (sync_e2e_conn_write_all(is_tls, sock, tls_conn,
            resp_hdr, (int)strlen(resp_hdr))) {
        sync_e2e_conn_write_all(is_tls, sock, tls_conn, resp_buf, resp_len);
    }
}

static DWORD WINAPI sync_e2e_http_thread(LPVOID arg)
{
    SyncE2eServer *srv;
    SOCKET peer;
    srv = (SyncE2eServer *)arg;
    while (!srv->http_stopping) {
        peer = accept(srv->http_listen, NULL, NULL);
        if (peer == INVALID_SOCKET) {
            break;
        }
        sync_e2e_serve_one_conn(srv, 0, peer, NULL,
                srv->http_req_buf, srv->http_resp_buf);
        shutdown(peer, SD_SEND);
        closesocket(peer);
    }
    return 0;
}

static DWORD WINAPI sync_e2e_tls_thread(LPVOID arg)
{
    SyncE2eServer *srv;
    HANDLE conn;
    srv = (SyncE2eServer *)arg;
    while (!srv->tls_stopping) {
        conn = PTls_ServerAccept(srv->tls_listener, NULL, 0, NULL);
        if (conn == NULL) {
            break;
        }
        sync_e2e_serve_one_conn(srv, 1, INVALID_SOCKET, conn,
                srv->tls_req_buf, srv->tls_resp_buf);
        PTls_Close(conn);
    }
    return 0;
}

static SyncE2eServer *sync_e2e_server_create(void)
{
    SyncE2eServer *srv;
    srv = (SyncE2eServer *)calloc(1, sizeof(SyncE2eServer));
    if (srv == NULL) {
        return NULL;
    }
    InitializeCriticalSection(&srv->lock);
    srv->lock_init = 1;
    srv->schema_version = 1;
    strcpy(srv->schema_hash, "sync-e2e-v1-hash");
    strcpy(srv->auth_token, "positron-sync-secret");
    srv->pull_page_limit = 64;
    srv->http_listen = INVALID_SOCKET;
    srv->http_req_buf = (char *)malloc(SYNC_E2E_BUF_BYTES);
    srv->http_resp_buf = (char *)malloc(SYNC_E2E_BUF_BYTES);
    srv->tls_req_buf = (char *)malloc(SYNC_E2E_BUF_BYTES);
    srv->tls_resp_buf = (char *)malloc(SYNC_E2E_BUF_BYTES);
    if (!srv->http_req_buf || !srv->http_resp_buf ||
            !srv->tls_req_buf || !srv->tls_resp_buf) {
        free(srv->http_req_buf);
        free(srv->http_resp_buf);
        free(srv->tls_req_buf);
        free(srv->tls_resp_buf);
        DeleteCriticalSection(&srv->lock);
        free(srv);
        return NULL;
    }
    return srv;
}

static int sync_e2e_server_start_http(SyncE2eServer *srv)
{
    struct sockaddr_in addr;
    int addr_len;
    srv->http_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv->http_listen == INVALID_SOCKET) {
        return 0;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    addr_len = (int)sizeof(addr);
    if (bind(srv->http_listen, (struct sockaddr *)&addr, addr_len) != 0 ||
            getsockname(srv->http_listen, (struct sockaddr *)&addr, &addr_len) != 0 ||
            listen(srv->http_listen, 4) != 0) {
        closesocket(srv->http_listen);
        srv->http_listen = INVALID_SOCKET;
        return 0;
    }
    srv->http_port = ntohs(addr.sin_port);
    srv->http_stopping = 0;
    srv->http_thread = CreateThread(NULL, 0, sync_e2e_http_thread, srv, 0, NULL);
    return srv->http_thread != NULL;
}

static int sync_e2e_server_start_tls(SyncE2eServer *srv,
        const char *cert_path, const char *key_path)
{
    int base_port;
    int offset;
    srv->tls_id = PTls_IdentityLoadOrCreate(cert_path, key_path);
    if (srv->tls_id == NULL) {
        return 0;
    }
    base_port = 18443 + (int)(GetTickCount() % 900);
    for (offset = 0; offset < 24; ++offset) {
        srv->tls_listener = PTls_ServerListen(srv->tls_id,
                base_port + offset, 0, 12000);
        if (srv->tls_listener != NULL) {
            srv->tls_port = base_port + offset;
            break;
        }
    }
    if (srv->tls_listener == NULL) {
        PTls_IdentityClose(srv->tls_id);
        srv->tls_id = NULL;
        return 0;
    }
    srv->tls_stopping = 0;
    srv->tls_thread = CreateThread(NULL, 0, sync_e2e_tls_thread, srv, 0, NULL);
    return srv->tls_thread != NULL;
}

static void sync_e2e_server_destroy(SyncE2eServer *srv)
{
    int i;
    if (srv == NULL) {
        return;
    }
    srv->http_stopping = 1;
    if (srv->http_listen != INVALID_SOCKET) {
        closesocket(srv->http_listen);
        srv->http_listen = INVALID_SOCKET;
    }
    if (srv->http_thread != NULL) {
        WaitForSingleObject(srv->http_thread, INFINITE);
        CloseHandle(srv->http_thread);
        srv->http_thread = NULL;
    }
    srv->tls_stopping = 1;
    if (srv->tls_listener != NULL) {
        PTls_ServerClose(srv->tls_listener);
        srv->tls_listener = NULL;
    }
    if (srv->tls_thread != NULL) {
        WaitForSingleObject(srv->tls_thread, INFINITE);
        CloseHandle(srv->tls_thread);
        srv->tls_thread = NULL;
    }
    if (srv->tls_id != NULL) {
        PTls_IdentityClose(srv->tls_id);
        srv->tls_id = NULL;
    }
    for (i = 0; i < SYNC_E2E_MAX_ROWS; ++i) {
        free(srv->rows[i].values_json);
    }
    for (i = 0; i < srv->change_count; ++i) {
        free(srv->changes[i].values_json);
    }
    for (i = 0; i < srv->op_count; ++i) {
        free(srv->ops[i].fingerprint);
        free(srv->ops[i].result_json);
    }
    free(srv->http_req_buf);
    free(srv->http_resp_buf);
    free(srv->tls_req_buf);
    free(srv->tls_resp_buf);
    if (srv->lock_init) {
        DeleteCriticalSection(&srv->lock);
    }
    free(srv);
}

typedef struct SyncE2eObsTrace {
    unsigned int phase_mask;
    int complete_count;
    int failed_count;
    int last_status;
    char last_scheme[16];
} SyncE2eObsTrace;

static void sync_e2e_observer_cb(const PHttpObserverEvent *ev, void *user_data)
{
    SyncE2eObsTrace *tr;
    tr = (SyncE2eObsTrace *)user_data;
    if (ev == NULL || tr == NULL) {
        return;
    }
    if (ev->phase >= 0 && ev->phase < 31) {
        tr->phase_mask |= (1u << (unsigned int)ev->phase);
    }
    if (ev->phase == PHTTP_PHASE_COMPLETE) {
        tr->complete_count += 1;
        tr->last_status = ev->status_code;
        strncpy(tr->last_scheme, ev->scheme, sizeof(tr->last_scheme) - 1);
        tr->last_scheme[sizeof(tr->last_scheme) - 1] = '\0';
    } else if (ev->phase == PHTTP_PHASE_FAILED) {
        tr->failed_count += 1;
    }
}

static void sync_e2e_delete_utf8_file(const char *path_utf8)
{
    WCHAR wpath[260];
    if (path_utf8 == NULL || path_utf8[0] == '\0') {
        return;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, wpath, 260) > 0) {
        DeleteFileW(wpath);
    }
}

static int sync_e2e_seed_server_row(SyncE2eServer *srv, const char *id,
        const char *title, int has_weight, const char *weight_text,
        const char *blob_b64, long rev, int deleted)
{
    char *vals;
    int ok;
    vals = NULL;
    if (!deleted) {
        vals = sync_e2e_make_note_values(id, title, has_weight,
                weight_text, blob_b64, rev);
        if (vals == NULL) {
            return 0;
        }
    }
    EnterCriticalSection(&srv->lock);
    ok = sync_e2e_apply_server_write_locked(srv, "notes", id, deleted,
            vals, NULL, 0);
    LeaveCriticalSection(&srv->lock);
    free(vals);
    return ok;
}

static int sync_e2e_count_notes(PDbHandle db)
{
    PDbStmtHandle stmt;
    int cnt;
    stmt = NULL;
    cnt = -1;
    if (PDb_Prepare(db, "SELECT count(*) FROM notes", &stmt) == PDB_OK) {
        if (PDb_Step(stmt) == PDB_STEP_ROW) {
            cnt = (int)PDb_ColumnInt64(stmt, 0);
        }
        PDb_Finalize(stmt);
    }
    return cnt;
}

static int sync_e2e_query_note(PDbHandle db, const char *id,
        char *title_out, int title_cap,
        int *has_weight, double *weight_out,
        unsigned char *blob_out, int *blob_len,
        __int64 *rev_out)
{
    PDbStmtHandle stmt;
    const char *txt;
    const void *bp;
    int blen;
    int found;

    stmt = NULL;
    found = 0;
    if (PDb_Prepare(db,
            "SELECT title,weight,payload,rev FROM notes WHERE id=?1",
            &stmt) != PDB_OK) {
        return 0;
    }
    if (PDb_BindText(stmt, 1, id, (int)strlen(id)) == PDB_OK &&
            PDb_Step(stmt) == PDB_STEP_ROW) {
        found = 1;
        txt = PDb_ColumnText(stmt, 0);
        if (title_out != NULL && title_cap > 0) {
            strncpy(title_out, txt ? txt : "", (size_t)title_cap - 1);
            title_out[title_cap - 1] = '\0';
        }
        if (has_weight != NULL) {
            *has_weight = (PDb_ColumnType(stmt, 1) != PDB_VALUE_NULL);
        }
        if (weight_out != NULL) {
            *weight_out = PDb_ColumnDouble(stmt, 1);
        }
        if (blob_len != NULL) {
            if (PDb_ColumnType(stmt, 2) == PDB_VALUE_NULL) {
                *blob_len = -1;
            } else {
                blen = PDb_ColumnBytes(stmt, 2);
                bp = PDb_ColumnBlob(stmt, 2);
                if (blob_out != NULL && blen > 0 && blen <= *blob_len && bp != NULL) {
                    memcpy(blob_out, bp, (size_t)blen);
                }
                *blob_len = blen;
            }
        }
        if (rev_out != NULL) {
            *rev_out = PDb_ColumnInt64(stmt, 3);
        }
    }
    PDb_Finalize(stmt);
    return found;
}

static int sync_e2e_insert_local_note(PDbHandle db, const char *id,
        const char *title, int has_weight, double weight,
        const unsigned char *blob, int blob_len, __int64 rev)
{
    PDbStmtHandle stmt;
    int rc;
    stmt = NULL;
    rc = PDb_Prepare(db,
            "INSERT INTO notes(id,title,weight,payload,rev) "
            "VALUES(?1,?2,?3,?4,?5)", &stmt);
    if (rc != PDB_OK) {
        return 0;
    }
    rc = PDb_BindText(stmt, 1, id, (int)strlen(id));
    if (rc == PDB_OK) rc = PDb_BindText(stmt, 2, title, (int)strlen(title));
    if (rc == PDB_OK) {
        rc = has_weight ? PDb_BindDouble(stmt, 3, weight) : PDb_BindNull(stmt, 3);
    }
    if (rc == PDB_OK) {
        rc = (blob != NULL) ? PDb_BindBlob(stmt, 4, blob, blob_len) : PDb_BindNull(stmt, 4);
    }
    if (rc == PDB_OK) rc = PDb_BindInt64(stmt, 5, rev);
    if (rc == PDB_OK) rc = PDb_Step(stmt);
    PDb_Finalize(stmt);
    return rc == PDB_STEP_DONE;
}

static int sync_e2e_first_conflict_id(PDbHandle db, char *scratch, int cap)
{
    int probe_len;
    int copy_len;
    HANDLE root;
    double id_val;
    int id;

    probe_len = 0;
    if (PDb_SyncGetConflicts(db, NULL, 0, &probe_len) != PDB_OK ||
            probe_len <= 2 || probe_len + 1 > cap) {
        return -1;
    }
    if (PDb_SyncGetConflicts(db, scratch, cap, &copy_len) != PDB_OK ||
            copy_len != probe_len) {
        return -1;
    }
    probe_len = 0;
    if (PDb_SyncCopyConflict(db, 0, NULL, 0, &probe_len) != PDB_OK ||
            probe_len <= 2 || probe_len + 1 > cap) {
        return -1;
    }
    if (PDb_SyncCopyConflict(db, 0, scratch, cap, &copy_len) != PDB_OK ||
            copy_len != probe_len) {
        return -1;
    }
    root = PJson_Parse(scratch);
    if (root == NULL) {
        return -1;
    }
    id = -1;
    if (PJson_GetDouble(root, "id", &id_val) && id_val >= 1.0) {
        id = (int)id_val;
    }
    PJson_Free(root);
    return id;
}

static int sync_e2e_worker_step(PDbHandle db, const char *url,
        const char *bearer_hdr, char *req_buf, int req_cap,
        int *out_req_len, int *out_http_status, int *out_has_more,
        SyncE2eObsTrace *obs_trace)
{
    const char *headers[3];
    PHttpObserver obs;
    PHttpResponse *resp;
    int probe_len;
    int built_len;
    int rc;
    HANDLE root;

    headers[0] = "Content-Type: application/json";
    headers[1] = bearer_hdr;
    headers[2] = NULL;
    probe_len = 0;
    rc = PDb_SyncBuildRequest(db, NULL, 0, &probe_len);
    if (rc != PDB_OK || probe_len <= 0 || probe_len + 1 > req_cap) {
        return PDB_ERROR;
    }
    built_len = 0;
    rc = PDb_SyncBuildRequest(db, req_buf, req_cap, &built_len);
    if (rc != PDB_OK || built_len != probe_len) {
        return PDB_ERROR;
    }
    if (out_req_len != NULL) {
        *out_req_len = built_len;
    }
    if (obs_trace != NULL) {
        memset(&obs, 0, sizeof(obs));
        obs.size = sizeof(obs);
        obs.version = PHTTP_OBSERVER_VERSION;
        obs.callback = sync_e2e_observer_cb;
        obs.user_data = obs_trace;
        resp = PHttp_PostUrlEx2(url, headers, req_buf, built_len, NULL, NULL, &obs);
    } else {
        resp = PHttp_PostUrlEx(url, headers, req_buf, built_len, NULL, NULL);
    }
    if (out_http_status != NULL) {
        *out_http_status = (resp != NULL) ? resp->status_code : 0;
    }
    if (out_has_more != NULL) {
        *out_has_more = 0;
    }
    if (resp == NULL || resp->status_code == 0) {
        if (resp != NULL) PHttp_FreeResponse(resp);
        return PDB_NETWORK;
    }
    if (resp->status_code >= 200 && resp->status_code < 300 &&
            out_has_more != NULL && resp->body != NULL) {
        root = PJson_Parse(resp->body);
        if (root != NULL) {
            *out_has_more = (PJson_GetBool(root, "has_more") == 1) ? 1 : 0;
            PJson_Free(root);
        }
    }
    rc = PDb_SyncApplyResponse(db, resp->status_code, resp->body, resp->body_len);
    PHttp_FreeResponse(resp);
    return rc;
}

static const PDbSyncColumn g_sync_e2e_cols[5] = {
    { "id", PDB_VALUE_TEXT },
    { "title", PDB_VALUE_TEXT },
    { "weight", PDB_VALUE_REAL },
    { "payload", PDB_VALUE_BLOB },
    { "rev", PDB_VALUE_INTEGER }
};

static const char g_sync_e2e_ddl[] =
    "CREATE TABLE notes("
    "id TEXT PRIMARY KEY NOT NULL,"
    "title TEXT NOT NULL,"
    "weight REAL,"
    "payload BLOB,"
    "rev INTEGER NOT NULL)";

BOOL test1391_db_http_sync_e2e_contract(void)
{
    static const unsigned char local_blob[2] = { 0xAA, 0xBB };
    static const char remote_utf8[] =
            "\xE8\xBF\x9C\xE7\xAB\xAF\xE7\xAC\x94\xE8\xAE\xB0\xE2\x9C\x93";
    static const char local_utf8[] =
            "\xE6\x9C\xAC\xE5\x9C\xB0\xE6\xB5\x8B\xE8\xAF\x95\xE2\x9C\x93";
    static const char bearer_ok[] = "Authorization: Bearer positron-sync-secret";
    static const char bearer_bad[] = "Authorization: Bearer wrong-token";
    WSADATA wsa;
    int wsa_ok;
    SyncE2eServer *srv;
    PDbHandle db;
    char *req_buf;
    char *scratch;
    char db_path[128];
    char journal_path[144];
    char cert_path[128];
    char key_path[128];
    char http_url[128];
    char https_url[128];
    DWORD tick;
    int req_len;
    int http_status;
    int has_more;
    int pages;
    int rc;
    int has_w;
    double w_val;
    unsigned char blob_got[16];
    int blob_got_len;
    __int64 rev_got;
    char title_got[128];
    SyncE2eObsTrace obs_trace;
    int conflict_id;
    int reqs_before;
    const char *replay_hdrs[3];
    const char *bad_hdrs[3];
    char long_hdr[600];
    PHttpResponse *resp;
    int i;
    int ok;

    g_sync_e2e_error[0] = '\0';
    wsa_ok = 0;
    srv = NULL;
    db = NULL;
    req_buf = NULL;
    scratch = NULL;
    resp = NULL;
    ok = 0;

    tick = GetTickCount();
    _snprintf(db_path, sizeof(db_path) - 1,
            "\\Temp\\pdb-sync-e2e-%lu.db", (unsigned long)tick);
    db_path[sizeof(db_path) - 1] = '\0';
    _snprintf(journal_path, sizeof(journal_path) - 1, "%s-journal", db_path);
    journal_path[sizeof(journal_path) - 1] = '\0';
    _snprintf(cert_path, sizeof(cert_path) - 1,
            "\\Temp\\pdb-sync-e2e-cert-%lu.pem", (unsigned long)tick);
    cert_path[sizeof(cert_path) - 1] = '\0';
    _snprintf(key_path, sizeof(key_path) - 1,
            "\\Temp\\pdb-sync-e2e-key-%lu.pem", (unsigned long)tick);
    key_path[sizeof(key_path) - 1] = '\0';

    SYNC_CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0, "WSAStartup failed");
    wsa_ok = 1;
    SYNC_CHECK(PHttp_Init(), "PHttp_Init failed");
    PHttp_SetInsecure(FALSE);

    req_buf = (char *)malloc(SYNC_E2E_BUF_BYTES);
    scratch = (char *)malloc(SYNC_E2E_BUF_BYTES);
    srv = sync_e2e_server_create();
    SYNC_CHECK(req_buf != NULL && scratch != NULL && srv != NULL,
            "alloc server/buffers failed");
    SYNC_CHECK(sync_e2e_server_start_http(srv), "start HTTP server failed");
    _snprintf(http_url, sizeof(http_url) - 1,
            "http://127.0.0.1:%u/sync", (unsigned int)srv->http_port);
    http_url[sizeof(http_url) - 1] = '\0';

    /* Phase 1: Bootstrap, Push/Pull, Observer & op_id idempotency */
    SYNC_CHECK(sync_e2e_seed_server_row(srv, "remote-seed-1", remote_utf8,
            1, "2.5", "AQID", 7, 0), "seed remote row failed");
    SYNC_CHECK(PDb_OpenUtf8(db_path, PDB_OPEN_SYNC, &db) == PDB_OK,
            "PDb_OpenUtf8 failed");
    SYNC_CHECK(PDb_ApplyMigration(db, 1, g_sync_e2e_ddl) == PDB_OK,
            "PDb_ApplyMigration failed");
    SYNC_CHECK(PDb_SyncConfigure(db, "wm6-client-1", 1,
            "sync-e2e-v1-hash") == PDB_OK, "PDb_SyncConfigure failed");
    SYNC_CHECK(PDb_SyncRegisterTable(db, "notes", "id",
            g_sync_e2e_cols, 5) == PDB_OK, "PDb_SyncRegisterTable failed");

    SYNC_CHECK(PDb_Begin(db) == PDB_OK, "PDb_Begin failed");
    SYNC_CHECK(sync_e2e_insert_local_note(db, "local-1", local_utf8,
            1, 1.25, local_blob, 2, 1), "insert local-1 failed");
    SYNC_CHECK(sync_e2e_insert_local_note(db, "local-null", "null-fields",
            0, 0.0, NULL, 0, 2), "insert local-null failed");
    SYNC_CHECK(PDb_Commit(db) == PDB_OK, "PDb_Commit failed");
    SYNC_CHECK(PDb_SyncPendingCount(db) == 2, "expected 2 pending rows");

    memset(&obs_trace, 0, sizeof(obs_trace));
    req_len = 0;
    http_status = 0;
    has_more = 0;
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, &req_len, &http_status, &has_more, &obs_trace);
    SYNC_CHECK(rc == PDB_OK && http_status == 200 && has_more == 0,
            "Phase 1 sync failed");
    SYNC_CHECK(obs_trace.complete_count == 1 && obs_trace.failed_count == 0 &&
            obs_trace.last_status == 200 &&
            strcmp(obs_trace.last_scheme, "http") == 0 &&
            (obs_trace.phase_mask & (1u << PHTTP_PHASE_SENDING_REQUEST)) != 0 &&
            (obs_trace.phase_mask & (1u << PHTTP_PHASE_COMPLETE)) != 0,
            "Phase 1 observer trace mismatch");
    SYNC_CHECK(PDb_SyncPendingCount(db) == 0 && srv->accept_count == 2,
            "Phase 1 pending/accept mismatch");

    blob_got_len = (int)sizeof(blob_got);
    SYNC_CHECK(sync_e2e_query_note(db, "remote-seed-1", title_got,
            (int)sizeof(title_got), &has_w, &w_val, blob_got, &blob_got_len,
            &rev_got), "remote-seed-1 missing in SQLite");
    SYNC_CHECK(strcmp(title_got, remote_utf8) == 0 && has_w &&
            w_val > 2.49 && w_val < 2.51 && blob_got_len == 3 &&
            blob_got[0] == 0x01 && blob_got[1] == 0x02 && blob_got[2] == 0x03 &&
            rev_got == 7, "remote-seed-1 column values mismatch");

    /* Idempotent op_id replay of identical built request */
    replay_hdrs[0] = "Content-Type: application/json";
    replay_hdrs[1] = bearer_ok;
    replay_hdrs[2] = NULL;
    resp = PHttp_PostUrlEx(http_url, replay_hdrs, req_buf, req_len, NULL, NULL);
    SYNC_CHECK(resp != NULL && resp->status_code == 200 &&
            srv->replay_hit_count == 2 && srv->accept_count == 2,
            "Phase 1 idempotent op_id replay failed");
    SYNC_CHECK(PDb_SyncApplyResponse(db, resp->status_code,
            resp->body, resp->body_len) == PDB_OK,
            "Phase 1 replay apply failed");
    PHttp_FreeResponse(resp);
    resp = NULL;

    /* Phase 2: Multi-page pull pagination (has_more + next_cursor) */
    for (i = 1; i <= 5; ++i) {
        char pid[32];
        char ptitle[64];
        _snprintf(pid, sizeof(pid) - 1, "page-%d", i);
        pid[sizeof(pid) - 1] = '\0';
        _snprintf(ptitle, sizeof(ptitle) - 1, "paged-note-%d", i);
        ptitle[sizeof(ptitle) - 1] = '\0';
        SYNC_CHECK(sync_e2e_seed_server_row(srv, pid, ptitle,
                0, NULL, NULL, 10 + i, 0), "seed paged row failed");
    }
    EnterCriticalSection(&srv->lock);
    srv->pull_page_limit = 2;
    LeaveCriticalSection(&srv->lock);

    pages = 0;
    do {
        has_more = 0;
        rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
                SYNC_E2E_BUF_BYTES, NULL, &http_status, &has_more, NULL);
        SYNC_CHECK(rc == PDB_OK && http_status == 200,
                "Phase 2 paged sync step failed");
        pages += 1;
    } while (has_more && pages < 10);
    EnterCriticalSection(&srv->lock);
    srv->pull_page_limit = 64;
    LeaveCriticalSection(&srv->lock);
    SYNC_CHECK(pages >= 3 && has_more == 0 && sync_e2e_count_notes(db) == 8,
            "Phase 2 pagination count mismatch");

    /* Phase 3a: Conflict detection & PDB_CONFLICT_RETRY_LOCAL */
    SYNC_CHECK(sync_e2e_seed_server_row(srv, "local-1", "server-stale-title",
            1, "3.5", NULL, 50, 0), "Phase 3a server bump failed");
    SYNC_CHECK(PDb_Exec(db,
            "UPDATE notes SET title='local-wins-title',rev=99 WHERE id='local-1'")
            == PDB_OK, "Phase 3a local update failed");
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, &has_more, NULL);
    SYNC_CHECK(rc == PDB_OK && http_status == 200 &&
            PDb_SyncConflictCount(db) == 1 && PDb_SyncPendingCount(db) == 0,
            "Phase 3a expected 1 conflict");
    conflict_id = sync_e2e_first_conflict_id(db, scratch, SYNC_E2E_BUF_BYTES);
    SYNC_CHECK(conflict_id > 0, "Phase 3a conflict_id lookup failed");
    SYNC_CHECK(PDb_SyncResolveConflict(db, conflict_id,
            PDB_CONFLICT_RETRY_LOCAL) == PDB_OK,
            "Phase 3a resolve RETRY_LOCAL failed");
    SYNC_CHECK(PDb_SyncConflictCount(db) == 0 && PDb_SyncPendingCount(db) == 1,
            "Phase 3a post-resolve counts mismatch");
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, &has_more, NULL);
    SYNC_CHECK(rc == PDB_OK && http_status == 200 &&
            PDb_SyncConflictCount(db) == 0 && PDb_SyncPendingCount(db) == 0,
            "Phase 3a retry push failed");
    SYNC_CHECK(sync_e2e_query_note(db, "local-1", title_got,
            (int)sizeof(title_got), NULL, NULL, NULL, NULL, &rev_got) &&
            strcmp(title_got, "local-wins-title") == 0 && rev_got == 99,
            "Phase 3a local value mismatch");

    /* Phase 3b: Conflict detection & PDB_CONFLICT_ACCEPT_SERVER */
    SYNC_CHECK(sync_e2e_seed_server_row(srv, "local-1", "server-wins-title",
            1, "4.5", NULL, 123, 0), "Phase 3b server bump failed");
    SYNC_CHECK(PDb_Exec(db,
            "UPDATE notes SET title='discarded-local',rev=100 WHERE id='local-1'")
            == PDB_OK, "Phase 3b local update failed");
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, &has_more, NULL);
    SYNC_CHECK(rc == PDB_OK && http_status == 200 &&
            PDb_SyncConflictCount(db) == 1,
            "Phase 3b expected 1 conflict");
    conflict_id = sync_e2e_first_conflict_id(db, scratch, SYNC_E2E_BUF_BYTES);
    SYNC_CHECK(conflict_id > 0 &&
            PDb_SyncResolveConflict(db, conflict_id,
            PDB_CONFLICT_ACCEPT_SERVER) == PDB_OK,
            "Phase 3b resolve ACCEPT_SERVER failed");
    SYNC_CHECK(PDb_SyncConflictCount(db) == 0 && PDb_SyncPendingCount(db) == 0 &&
            sync_e2e_query_note(db, "local-1", title_got,
            (int)sizeof(title_got), NULL, NULL, NULL, NULL, &rev_got) &&
            strcmp(title_got, "server-wins-title") == 0 && rev_got == 123,
            "Phase 3b server value mismatch");

    /* Phase 4: Delete / Tombstone Sync & DB Reopen Persistence */
    SYNC_CHECK(PDb_Exec(db, "DELETE FROM notes WHERE id='local-null'") == PDB_OK,
            "Phase 4 local delete failed");
    SYNC_CHECK(sync_e2e_seed_server_row(srv, "page-1", NULL, 0, NULL, NULL, 0, 1),
            "Phase 4 server tombstone failed");
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, &has_more, NULL);
    SYNC_CHECK(rc == PDB_OK && http_status == 200 &&
            PDb_SyncPendingCount(db) == 0 && PDb_SyncConflictCount(db) == 0 &&
            !sync_e2e_query_note(db, "page-1", NULL, 0, NULL, NULL, NULL, NULL, NULL) &&
            !sync_e2e_query_note(db, "local-null", NULL, 0, NULL, NULL, NULL, NULL, NULL) &&
            sync_e2e_count_notes(db) == 6,
            "Phase 4 tombstone convergence failed");

    PDb_Close(db);
    db = NULL;
    SYNC_CHECK(PDb_OpenUtf8(db_path, PDB_OPEN_SYNC, &db) == PDB_OK,
            "Phase 4 reopen failed");
    SYNC_CHECK(PDb_SyncConfigure(db, "wm6-client-1", 1,
            "sync-e2e-v1-hash") == PDB_OK, "Phase 4 reconfigure failed");
    SYNC_CHECK(PDb_SyncRegisterTable(db, "notes", "id",
            g_sync_e2e_cols, 5) == PDB_OK, "Phase 4 reregister failed");
    SYNC_CHECK(PDb_SyncPendingCount(db) == 0 && PDb_SyncConflictCount(db) == 0 &&
            sync_e2e_count_notes(db) == 6,
            "Phase 4 persisted state mismatch");
    SYNC_CHECK(PDb_SyncBuildRequest(db, req_buf, SYNC_E2E_BUF_BYTES,
            &req_len) == PDB_OK &&
            strstr(req_buf, "\"cursor\":\"0\"") == NULL &&
            strstr(req_buf, "\"push\":[]") != NULL,
            "Phase 4 persisted cursor mismatch");

    /* Phase 5: HTTP 401 / 409 / schema mismatch / 500 / 400 + outbox preservation */
    SYNC_CHECK(sync_e2e_insert_local_note(db, "pending-err", "pending-title",
            0, 0.0, NULL, 0, 5), "Phase 5 insert failed");
    SYNC_CHECK(PDb_SyncPendingCount(db) == 1, "Phase 5 expected 1 pending");

    rc = sync_e2e_worker_step(db, http_url, bearer_bad, req_buf,
            SYNC_E2E_BUF_BYTES, &req_len, &http_status, NULL, NULL);
    SYNC_CHECK(http_status == 401 && rc == PDB_NETWORK &&
            PDb_SyncPendingCount(db) == 1, "Phase 5 HTTP 401 check failed");

    EnterCriticalSection(&srv->lock);
    srv->fault_mode = 2;
    LeaveCriticalSection(&srv->lock);
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, NULL, NULL);
    SYNC_CHECK(http_status == 409 && rc == PDB_NETWORK &&
            PDb_SyncPendingCount(db) == 1, "Phase 5 HTTP 409 check failed");

    EnterCriticalSection(&srv->lock);
    srv->fault_mode = 6;
    LeaveCriticalSection(&srv->lock);
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, NULL, NULL);
    SYNC_CHECK(http_status == 200 && rc == PDB_SCHEMA_MISMATCH &&
            PDb_SyncPendingCount(db) == 1, "Phase 5 schema mismatch check failed");

    EnterCriticalSection(&srv->lock);
    srv->fault_mode = 3;
    LeaveCriticalSection(&srv->lock);
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, NULL, NULL);
    SYNC_CHECK(http_status == 500 && rc == PDB_NETWORK &&
            PDb_SyncPendingCount(db) == 1, "Phase 5 HTTP 500 check failed");

    EnterCriticalSection(&srv->lock);
    srv->fault_mode = 7;
    LeaveCriticalSection(&srv->lock);
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, NULL, NULL);
    SYNC_CHECK(http_status == 400 && rc == PDB_NETWORK &&
            PDb_SyncPendingCount(db) == 1, "Phase 5 HTTP 400 check failed");

    /* Phase 6: Transport & Input-Safety Hardening */
    EnterCriticalSection(&srv->lock);
    srv->fault_mode = 4;
    LeaveCriticalSection(&srv->lock);
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, NULL, NULL);
    SYNC_CHECK(rc == PDB_NETWORK && http_status == 0 &&
            PDb_SyncPendingCount(db) == 1, "Phase 6 truncated body check failed");

    EnterCriticalSection(&srv->lock);
    srv->fault_mode = 5;
    LeaveCriticalSection(&srv->lock);
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, NULL, NULL);
    SYNC_CHECK(rc == PDB_NETWORK && http_status == 0 &&
            PDb_SyncPendingCount(db) == 1, "Phase 6 oversized body check failed");

    EnterCriticalSection(&srv->lock);
    srv->fault_mode = 0;
    LeaveCriticalSection(&srv->lock);
    rc = sync_e2e_worker_step(db, http_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, &req_len, &http_status, NULL, NULL);
    SYNC_CHECK(rc == PDB_OK && http_status == 200 &&
            PDb_SyncPendingCount(db) == 0, "Phase 6 recovery sync failed");

    /* Embedded NUL in sync JSON response must fail closed */
    strcpy(scratch,
            "{\"schema_version\":1,\"schema_hash\":\"sync-e2e-v1-hash\","
            "\"accepted\":[],\"conflicts\":[],\"changes\":[],\"next_cursor\":\"99\"}   ");
    i = (int)strlen(scratch);
    scratch[i - 2] = '\0';
    SYNC_CHECK(PDb_SyncApplyResponse(db, 200, scratch, i) == PDB_ERROR,
            "Phase 6 embedded NUL response must fail");

    /* Overlong header (>512 chars) on WinInet HTTP must fail before sending */
    memcpy(long_hdr, "X-Long: ", 8);
    memset(long_hdr + 8, 'a', 540);
    long_hdr[548] = '\0';
    bad_hdrs[0] = "Content-Type: application/json";
    bad_hdrs[1] = long_hdr;
    bad_hdrs[2] = NULL;
    EnterCriticalSection(&srv->lock);
    reqs_before = srv->request_count;
    LeaveCriticalSection(&srv->lock);
    resp = PHttp_PostUrlEx(http_url, bad_hdrs, req_buf, req_len, NULL, NULL);
    SYNC_CHECK((resp == NULL || (resp->status_code == 0 && resp->error_msg[0] != '\0')) &&
            srv->request_count == reqs_before,
            "Phase 6 invalid WinInet header check failed");
    PHttp_FreeResponse(resp);
    resp = NULL;

    /* Phase 7: End-to-End HTTPS Sync over positron_tls + positron_http */
    SYNC_CHECK(sync_e2e_server_start_tls(srv, cert_path, key_path),
            "Phase 7 start TLS server failed");
    _snprintf(https_url, sizeof(https_url) - 1,
            "https://127.0.0.1:%d/sync", srv->tls_port);
    https_url[sizeof(https_url) - 1] = '\0';

    SYNC_CHECK(sync_e2e_insert_local_note(db, "https-local-1", "tls-local",
            1, 9.5, NULL, 0, 77), "Phase 7 insert local failed");
    SYNC_CHECK(sync_e2e_seed_server_row(srv, "https-remote-1", "tls-remote",
            1, "8.25", "AQID", 88, 0), "Phase 7 seed remote failed");

    PHttp_SetInsecure(TRUE);
    memset(&obs_trace, 0, sizeof(obs_trace));
    rc = sync_e2e_worker_step(db, https_url, bearer_ok, req_buf,
            SYNC_E2E_BUF_BYTES, NULL, &http_status, &has_more, &obs_trace);
    PHttp_SetInsecure(FALSE);
    SYNC_CHECK(rc == PDB_OK && http_status == 200 && has_more == 0 &&
            PDb_SyncPendingCount(db) == 0, "Phase 7 HTTPS sync failed");
    SYNC_CHECK(obs_trace.complete_count == 1 && obs_trace.failed_count == 0 &&
            obs_trace.last_status == 200 &&
            strcmp(obs_trace.last_scheme, "https") == 0,
            "Phase 7 HTTPS observer mismatch");
    SYNC_CHECK(sync_e2e_query_note(db, "https-remote-1", title_got,
            (int)sizeof(title_got), NULL, NULL, NULL, NULL, &rev_got) &&
            strcmp(title_got, "tls-remote") == 0 && rev_got == 88,
            "Phase 7 pulled TLS row mismatch");

    ok = 1;

done:
    PHttp_SetInsecure(FALSE);
    if (resp != NULL) {
        PHttp_FreeResponse(resp);
    }
    if (db != NULL) {
        PDb_Close(db);
    }
    sync_e2e_server_destroy(srv);
    free(req_buf);
    free(scratch);
    if (wsa_ok) {
        WSACleanup();
    }
    sync_e2e_delete_utf8_file(db_path);
    sync_e2e_delete_utf8_file(journal_path);
    sync_e2e_delete_utf8_file(cert_path);
    sync_e2e_delete_utf8_file(key_path);
    return ok ? TRUE : FALSE;
}

const char *test1391_db_http_sync_e2e_last_error(void)
{
    return g_sync_e2e_error;
}
