#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "app_runtime_http.h"
#include "positron_http.h"
#include "../positron_json/positron_json.h"

#define APP_HTTP_JSON_BYTES 262144U
#define APP_HTTP_BODY_BYTES (200U * 1024U)
#define APP_HTTP_PENDING_EVENTS 24U

typedef struct AppHttpSlot {
    AppRuntimeHttp *owner;
    HANDLE thread, cancel, http_handle;
    unsigned long bridge_id, request_id;
    unsigned int events;
    int streaming;
    DWORD started, timeout;
    unsigned char pending_utf8[4];
    unsigned int pending_bytes;
    char *body;
    unsigned int body_bytes;
    int sink_error;
} AppHttpSlot;

struct AppRuntimeHttp {
    CRITICAL_SECTION lock;
    int shutting_down;
    AppHttpSlot slots[APP_RUNTIME_HTTP_MAX_SLOTS];
    AppRuntimeHttpMessage *head, *tail;
};

/* Returns a complete valid codepoint length, 0 for an incomplete suffix,
 * -1 for invalid UTF-8. No protocol or JSON parser is implemented here. */
static int app_http_utf8(const unsigned char *p, unsigned int n)
{
    unsigned int c, code, minimum, count, i;
    if (!n) return 0;
    c=p[0];
    if (c<128) return 1;
    if (c>=194 && c<=223) { count=2; code=c&31; minimum=128; }
    else if (c>=224 && c<=239) { count=3; code=c&15; minimum=2048; }
    else if (c>=240 && c<=244) { count=4; code=c&7; minimum=65536; }
    else return -1;
    for (i=1;i<count && i<n;++i) {
        if ((p[i]&192)!=128) return -1;
        code=(code<<6)|(p[i]&63);
    }
    if (n<count) return 0;
    if (code<minimum || code>1114111 || (code>=55296 && code<=57343)) return -1;
    return (int)count;
}

/* Text-to-JSON adapter: preserves UTF-8 and escapes controls, never truncates.
 * The bridge owns JSON admission; HTTP owns all wire decoding. */
static char *app_http_quote(const char *text, unsigned int bytes)
{
    unsigned int i, n, size, used, c, code, high, low, j;
    int count;
    char *out;
    const char *hex;
    size=2; i=0; hex="0123456789abcdef";
    while (i<bytes) {
        count=app_http_utf8((const unsigned char *)text+i,bytes-i);
        if (count<=0) return NULL;
        c=(unsigned char)text[i];
        n=c<32 ? 6 : (count==4 ? 12 : (c=='"' || c=='\\' ? 2 : (unsigned int)count));
        if (size>APP_HTTP_JSON_BYTES-n) return NULL;
        size+=n; i+=(unsigned int)count;
    }
    out=(char *)malloc(size+1);
    if (!out) return NULL;
    used=0; out[used++]='"';
    for (i=0;i<bytes;) {
        c=(unsigned char)text[i];
        if (c<32) {
            out[used++]='\\'; out[used++]='u'; out[used++]='0'; out[used++]='0';
            out[used++]=hex[c>>4]; out[used++]=hex[c&15];
            ++i;
        } else if (c>=240) {
            /* Duktape uses CESU-8 internally. JSON surrogate escapes preserve
             * normal JS UTF-16 indexing/equality for non-BMP characters. */
            code=((c&7)<<18)|(((unsigned char)text[i+1]&63)<<12)|
                    (((unsigned char)text[i+2]&63)<<6)|((unsigned char)text[i+3]&63);
            code-=65536; high=55296+(code>>10); low=56320+(code&1023);
            out[used++]='\\'; out[used++]='u';
            for (j=0;j<4;++j) out[used++]=hex[(high>>(12-4*j))&15];
            out[used++]='\\'; out[used++]='u';
            for (j=0;j<4;++j) out[used++]=hex[(low>>(12-4*j))&15];
            i+=4;
        } else {
            if (c=='"' || c=='\\') out[used++]='\\';
            out[used++]=(char)c; ++i;
        }
    }
    out[used++]='"'; out[used]=0;
    return out;
}

static char *app_http_error(int rc, const PHttpStreamResult *result)
{
    char *json;
    json=(char *)malloc(256);
    if (json) {
        _snprintf(json,255,"{\"version\":1,\"error\":{\"code\":%d,\"transport\":%d,\"status\":%d,\"message\":\"HTTP request failed\"}}",
                rc,result->transport_error,result->status_code);
        json[255]=0;
    }
    return json;
}

static int app_http_stopped(AppHttpSlot *slot)
{
    return WaitForSingleObject(slot->cancel,0)==WAIT_OBJECT_0;
}

/* At most 24 pending events plus one terminal per slot. Waiting is interruptible
 * and shares the request deadline; no worker calls Browser or window APIs. */
static int app_http_push(AppHttpSlot *slot, int event, int succeeded, char *json)
{
    AppRuntimeHttp *http;
    AppRuntimeHttpMessage *message;
    DWORD elapsed;
    if (!json) { slot->sink_error=PHTTP_STREAM_MEMORY; return 1; }
    if (strlen(json)>APP_HTTP_JSON_BYTES) {
        free(json); slot->sink_error=PHTTP_STREAM_LIMIT; return 1;
    }
    message=(AppRuntimeHttpMessage *)calloc(1,sizeof(*message));
    if (!message) { free(json); slot->sink_error=PHTTP_STREAM_MEMORY; return 1; }
    message->bridge_id=slot->bridge_id; message->request_id=slot->request_id;
    message->is_event=event; message->succeeded=succeeded;
    message->json_ptr=json; message->json_bytes=(unsigned int)strlen(json);
    http=slot->owner;
    for (;;) {
        EnterCriticalSection(&http->lock);
        if (http->shutting_down || app_http_stopped(slot)) {
            LeaveCriticalSection(&http->lock); break;
        }
        if (!event || slot->events<APP_HTTP_PENDING_EVENTS) {
            if (http->tail) http->tail->next=message;
            else http->head=message;
            http->tail=message;
            if (event) ++slot->events;
            LeaveCriticalSection(&http->lock); return 0;
        }
        LeaveCriticalSection(&http->lock);
        elapsed=GetTickCount()-slot->started;
        if (elapsed>=slot->timeout) { slot->sink_error=PHTTP_STREAM_TIMEOUT; break; }
        WaitForSingleObject(slot->cancel,slot->timeout-elapsed<20 ? slot->timeout-elapsed : 20);
    }
    free(json); free(message); return 1;
}

static char *app_http_metadata(const PHttpStreamResult *result, const char *body,
        unsigned int bytes, int kind)
{
    char *url, *type, *quoted, *json;
    unsigned int capacity;
    url=app_http_quote(result->final_url,(unsigned int)strlen(result->final_url));
    type=app_http_quote(result->content_type,(unsigned int)strlen(result->content_type));
    quoted=kind==0 ? app_http_quote(body,bytes) : NULL;
    json=NULL;
    if (url && type && (kind!=0 || quoted)) {
        capacity=(unsigned int)(strlen(url)+strlen(type)+(quoted ? strlen(quoted) : 0))+256;
        if (capacity<=APP_HTTP_JSON_BYTES+1) {
            json=(char *)malloc(capacity);
            if (json) {
                if (kind==0) _snprintf(json,capacity-1,
                    "{\"version\":1,\"status\":%d,\"finalUrl\":%s,\"contentType\":%s,\"body\":%s}",result->status_code,url,type,quoted);
                else if (kind==1) _snprintf(json,capacity-1,
                    "{\"type\":\"headers\",\"status\":%d,\"finalUrl\":%s,\"contentType\":%s}",result->status_code,url,type);
                else _snprintf(json,capacity-1,
                    "{\"version\":1,\"status\":%d,\"received\":%I64d,\"finalUrl\":%s,\"contentType\":%s}",result->status_code,result->received,url,type);
                json[capacity-1]=0;
            }
        }
    }
    free(url); free(type); free(quoted);
    return json;
}

static int app_http_headers(void *user, const PHttpStreamResult *result,
        const char *headers, unsigned long bytes)
{
    AppHttpSlot *slot;
    (void)headers; (void)bytes;
    slot=(AppHttpSlot *)user;
    return slot->streaming ? app_http_push(slot,1,1,app_http_metadata(result,NULL,0,1)) : 0;
}

static int app_http_chunk(AppHttpSlot *slot, const char *text, unsigned int bytes)
{
    char *quoted, *json;
    unsigned int capacity;
    if (!bytes) return 0;
    quoted=app_http_quote(text,bytes);
    if (!quoted) { slot->sink_error=PHTTP_STREAM_MEMORY; return 1; }
    capacity=(unsigned int)strlen(quoted)+32;
    json=(char *)malloc(capacity);
    if (json) _snprintf(json,capacity,"{\"type\":\"chunk\",\"text\":%s}",quoted);
    free(quoted);
    return app_http_push(slot,1,1,json);
}

static int app_http_text(AppHttpSlot *slot, const unsigned char *block,
        unsigned int bytes, int eof)
{
    unsigned char input[4100];
    char output[4096];
    unsigned int n, i, used, count;
    int length;
    n=slot->pending_bytes;
    memcpy(input,slot->pending_utf8,n);
    if (bytes) memcpy(input+n,block,bytes);
    n+=bytes; slot->pending_bytes=0; i=0; used=0;
    while (i<n) {
        length=app_http_utf8(input+i,n-i);
        if (!length && !eof) {
            slot->pending_bytes=n-i;
            memcpy(slot->pending_utf8,input+i,n-i); break;
        }
        count=length>0 ? (unsigned int)length : 3;
        if (used+count>sizeof(output)) {
            if (app_http_chunk(slot,output,used)) return 1;
            used=0;
        }
        if (length>0) { memcpy(output+used,input+i,count); i+=count; }
        else { memcpy(output+used,"\xef\xbf\xbd",3); ++i; }
        used+=count;
    }
    return app_http_chunk(slot,output,used);
}

static int app_http_sink(void *user, const unsigned char *block,
        unsigned long bytes, __int64 received, __int64 total)
{
    AppHttpSlot *slot;
    unsigned int n;
    (void)received; (void)total;
    slot=(AppHttpSlot *)user;
    if (app_http_stopped(slot)) return 1;
    if (!slot->streaming) {
        if (bytes>APP_HTTP_BODY_BYTES-slot->body_bytes) { slot->sink_error=PHTTP_STREAM_LIMIT; return 1; }
        memcpy(slot->body+slot->body_bytes,block,bytes); slot->body_bytes+=bytes;
        return 0;
    }
    while (bytes) {
        n=bytes>4096 ? 4096 : (unsigned int)bytes;
        if (app_http_text(slot,block,n,0)) return 1;
        block+=n; bytes-=n;
    }
    return 0;
}

static DWORD WINAPI app_http_worker(void *user)
{
    AppHttpSlot *slot;
    PHttpStreamResult result;
    char *json;
    int rc;
    slot=(AppHttpSlot *)user;
    rc=PHttp_StreamExecute(slot->http_handle);
    memset(&result,0,sizeof(result)); result.size=sizeof(result); result.version=1;
    (void)PHttp_StreamGetResult(slot->http_handle,&result);
    if (slot->streaming && slot->pending_bytes && !app_http_stopped(slot)) {
        if (app_http_text(slot,NULL,0,1) && rc==PHTTP_STREAM_OK) rc=PHTTP_STREAM_SINK;
    }
    if (slot->sink_error) rc=slot->sink_error;
    if (app_http_stopped(slot)) rc=PHTTP_STREAM_CANCELLED;
    json=rc==PHTTP_STREAM_OK ? app_http_metadata(&result,slot->body,slot->body_bytes,slot->streaming ? 2 : 0) : NULL;
    if (rc==PHTTP_STREAM_OK && !json) rc=PHTTP_STREAM_LIMIT;
    if (rc!=PHTTP_STREAM_OK) json=app_http_error(rc,&result);
    (void)app_http_push(slot,0,rc==PHTTP_STREAM_OK,json);
    /* Cancel and Close are serialized; no caller can cancel a freed handle. */
    EnterCriticalSection(&slot->owner->lock);
    (void)PHttp_StreamClose(slot->http_handle); slot->http_handle=NULL;
    free(slot->body); slot->body=NULL;
    LeaveCriticalSection(&slot->owner->lock);
    return 0;
}

AppRuntimeHttp *AppRuntimeHttp_Create(void)
{
    AppRuntimeHttp *http;
    http=(AppRuntimeHttp *)calloc(1,sizeof(*http));
    if (http) InitializeCriticalSection(&http->lock);
    return http;
}

/* Service envelope schema only. HTTP DLL independently validates method, URL,
 * headers, body/framing and redirects and copies all borrowed input. */
int AppRuntimeHttp_Submit(AppRuntimeHttp *http, const PBrowserServiceRequest *source)
{
    PJsonParseLimits limits;
    PHttpStreamRequestOptions request;
    PHttpStreamOptions options;
    HANDLE root, headers, item;
    AppHttpSlot *slot;
    AppRuntimeHttpMessage *message;
    const char *method, *url, *body, *name, *value;
    char *lines[33];
    unsigned int i, n, bytes;
    double version, timeout;
    int rc, queued;
    if (!http || !source) return 1;
    memset(lines,0,sizeof(lines)); root=NULL; slot=NULL; rc=1;
    limits.size=sizeof(limits); limits.version=1; limits.max_bytes=APP_HTTP_JSON_BYTES;
    limits.max_depth=16; limits.max_tokens=1024;
    if (PJson_ParseEx(source->params_json,source->params_bytes,&limits,&root)!=PJSON_PARSE_OK) return 1;
    if (PJson_GetType(root)!=PJSON_TYPE_OBJECT || !PJson_GetDouble(root,"version",&version) || version!=1) goto done;
    method=PJson_GetString(root,"method"); url=PJson_GetString(root,"url");
    if (!method || !url) goto done;
    body=PJson_GetString(root,"body");
    if (PJson_GetObject(root,"body") && !body) goto done;
    timeout=120000;
    if (PJson_GetObject(root,"timeoutMs") && (!PJson_GetDouble(root,"timeoutMs",&timeout) ||
            timeout<1 || timeout>300000 || timeout!=(double)(DWORD)timeout)) goto done;
    headers=PJson_GetObject(root,"headers");
    if (headers && PJson_GetType(headers)!=PJSON_TYPE_ARRAY) goto done;
    n=headers ? (unsigned int)PJson_GetArraySize(headers) : 0;
    if (n>32) goto done;
    bytes=0;
    for (i=0;i<n;++i) {
        item=PJson_GetArrayItem(headers,(int)i);
        name=PJson_GetString(item,"name"); value=PJson_GetString(item,"value");
        if (!name || !value || strlen(name)+strlen(value)+3>8192-bytes) goto done;
        bytes+=(unsigned int)(strlen(name)+strlen(value)+3);
        lines[i]=(char *)malloc(strlen(name)+strlen(value)+3);
        if (!lines[i]) goto done;
        strcpy(lines[i],name); strcat(lines[i],": "); strcat(lines[i],value);
    }
    EnterCriticalSection(&http->lock);
    if (!http->shutting_down) for (i=0;i<APP_RUNTIME_HTTP_MAX_SLOTS;++i) {
        slot=&http->slots[i];
        if (slot->thread && WaitForSingleObject(slot->thread,0)==WAIT_OBJECT_0) {
            queued=0;
            for (message=http->head;message;message=message->next)
                if (message->bridge_id==slot->bridge_id && message->request_id==slot->request_id) queued=1;
            if (!queued) { CloseHandle(slot->thread); CloseHandle(slot->cancel); memset(slot,0,sizeof(*slot)); }
        }
        if (!slot->thread) break;
        slot=NULL;
    }
    if (http->shutting_down || !slot) { LeaveCriticalSection(&http->lock); goto done; }
    slot->owner=http; slot->bridge_id=source->token.bridge_id; slot->request_id=source->token.request_id;
    slot->streaming=!strcmp(source->method,"http.stream");
    slot->started=GetTickCount(); slot->timeout=(DWORD)timeout;
    slot->cancel=CreateEvent(NULL,TRUE,FALSE,NULL);
    if (!slot->streaming) slot->body=(char *)malloc(APP_HTTP_BODY_BYTES);
    memset(&request,0,sizeof(request)); request.size=sizeof(request); request.version=1;
    request.method=method; request.url=url; request.headers=(const char **)lines;
    request.body=body; request.body_bytes=body ? (unsigned long)strlen(body) : 0;
    memset(&options,0,sizeof(options)); options.size=sizeof(options); options.version=1;
    options.timeout_ms=(DWORD)timeout; options.body_limit=slot->streaming ? 4UL*1024UL*1024UL : APP_HTTP_BODY_BYTES;
    options.headers=app_http_headers; options.sink=app_http_sink; options.user_data=slot;
    if (slot->cancel && (slot->streaming || slot->body) &&
            PHttp_StreamCreateRequest(&request,&options,&slot->http_handle)==PHTTP_STREAM_OK)
        slot->thread=CreateThread(NULL,0,app_http_worker,slot,0,NULL);
    if (slot->thread) rc=0;
    else {
        if (slot->http_handle) (void)PHttp_StreamClose(slot->http_handle);
        if (slot->cancel) CloseHandle(slot->cancel);
        free(slot->body); memset(slot,0,sizeof(*slot));
    }
    LeaveCriticalSection(&http->lock);
done:
    for (i=0;i<32;++i) free(lines[i]);
    PJson_Free(root); return rc;
}

static void app_http_free_message(AppRuntimeHttpMessage *message)
{
    free(message->json_ptr); free(message);
}

void AppRuntimeHttp_Cancel(AppRuntimeHttp *http, unsigned long bridge, unsigned long request)
{
    unsigned int i;
    AppRuntimeHttpMessage **link, *message;
    if (!http) return;
    EnterCriticalSection(&http->lock);
    for (i=0;i<APP_RUNTIME_HTTP_MAX_SLOTS;++i) {
        if (http->slots[i].bridge_id!=bridge || http->slots[i].request_id!=request) continue;
        if (http->slots[i].cancel) SetEvent(http->slots[i].cancel);
        if (http->slots[i].http_handle) (void)PHttp_StreamCancel(http->slots[i].http_handle);
        http->slots[i].events=0;
    }
    link=&http->head; http->tail=NULL;
    while (*link) {
        message=*link;
        if (message->bridge_id==bridge && message->request_id==request) {
            *link=message->next; app_http_free_message(message);
        } else { http->tail=message; link=&message->next; }
    }
    LeaveCriticalSection(&http->lock);
}

const AppRuntimeHttpMessage *AppRuntimeHttp_Peek(AppRuntimeHttp *http)
{
    const AppRuntimeHttpMessage *message;
    if (!http) return NULL;
    EnterCriticalSection(&http->lock); message=http->head; LeaveCriticalSection(&http->lock);
    return message;
}

void AppRuntimeHttp_Consume(AppRuntimeHttp *http)
{
    AppRuntimeHttpMessage *message;
    unsigned int i;
    if (!http) return;
    EnterCriticalSection(&http->lock);
    message=http->head;
    if (message) {
        http->head=message->next; if (!http->head) http->tail=NULL;
        if (message->is_event) for (i=0;i<APP_RUNTIME_HTTP_MAX_SLOTS;++i)
            if (http->slots[i].bridge_id==message->bridge_id && http->slots[i].request_id==message->request_id &&
                    http->slots[i].events) --http->slots[i].events;
        app_http_free_message(message);
    }
    LeaveCriticalSection(&http->lock);
}

int AppRuntimeHttp_HasActiveWork(AppRuntimeHttp *http)
{
    unsigned int i;
    int active;
    if (!http) return 0;
    active=0;
    EnterCriticalSection(&http->lock);
    if (http->head) active=1;
    for (i=0;!active && i<APP_RUNTIME_HTTP_MAX_SLOTS;++i) {
        AppHttpSlot *slot=&http->slots[i];
        if (!slot->thread) continue;
        if (WaitForSingleObject(slot->thread,0)==WAIT_OBJECT_0) {
            CloseHandle(slot->thread);
            if (slot->cancel) CloseHandle(slot->cancel);
            memset(slot,0,sizeof(*slot));
        } else {
            active=1;
        }
    }
    LeaveCriticalSection(&http->lock);
    return active;
}

void AppRuntimeHttp_Destroy(AppRuntimeHttp *http)
{
    unsigned int i;
    if (!http) return;
    EnterCriticalSection(&http->lock); http->shutting_down=1;
    for (i=0;i<APP_RUNTIME_HTTP_MAX_SLOTS;++i) {
        if (http->slots[i].cancel) SetEvent(http->slots[i].cancel);
        if (http->slots[i].http_handle) (void)PHttp_StreamCancel(http->slots[i].http_handle);
    }
    LeaveCriticalSection(&http->lock);
    for (i=0;i<APP_RUNTIME_HTTP_MAX_SLOTS;++i) {
        if (http->slots[i].thread) {
            WaitForSingleObject(http->slots[i].thread,INFINITE); CloseHandle(http->slots[i].thread);
        }
        if (http->slots[i].cancel) CloseHandle(http->slots[i].cancel);
    }
    while (http->head) AppRuntimeHttp_Consume(http);
    DeleteCriticalSection(&http->lock); free(http);
}
