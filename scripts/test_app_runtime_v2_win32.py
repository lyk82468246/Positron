#!/usr/bin/env python3
"""Real positron.exe Runtime/SDK integration, isolated under tmp (no test flags).

Drives native confirmations, loopback HTTP/SSE, SDK callbacks, the Notes UI,
persisted installation records and CF_UNICODETEXT. Never kills the process.
"""
import argparse
import ctypes
from ctypes import wintypes
import http.server
import json
from pathlib import Path
import shutil
import sqlite3
import subprocess
import threading
import time
import uuid
from urllib.parse import quote
import zipfile

ROOT = Path(__file__).resolve().parents[1]
USER = ctypes.WinDLL("user32", use_last_error=True)
KERNEL = ctypes.WinDLL("kernel32", use_last_error=True)
ENUM = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
USER.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
USER.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
USER.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
USER.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
USER.GetClipboardData.argtypes = [wintypes.UINT]
USER.GetClipboardData.restype = wintypes.HANDLE
KERNEL.GlobalLock.argtypes = [wintypes.HANDLE]
KERNEL.GlobalLock.restype = ctypes.c_void_p
KERNEL.GlobalUnlock.argtypes = [wintypes.HANDLE]
USER.OpenClipboard.argtypes = [wintypes.HWND]
USER.CloseClipboard.argtypes = []
USER.EnumWindows.argtypes = [ENUM, wintypes.LPARAM]
USER.EnumChildWindows.argtypes = [wintypes.HWND, ENUM, wintypes.LPARAM]
CLIPBOARD = "Positron SDK v2 中文剪贴板 😀"
SSE_TEXT = "data: 中文😀流式\n\ndata: 第二段🚀\n\n"


def windows(pid):
    result = []

    @ENUM
    def collect(hwnd, unused):
        owner = wintypes.DWORD()
        USER.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            kind, text = ctypes.create_unicode_buffer(128), ctypes.create_unicode_buffer(2048)
            USER.GetClassNameW(hwnd, kind, len(kind))
            USER.GetWindowTextW(hwnd, text, len(text))
            result.append((hwnd, kind.value, text.value))
        return True

    USER.EnumWindows(collect, 0)
    return result


def dialogs(pid, approve=True):
    seen = []
    for hwnd, kind, title in windows(pid):
        if kind != "#32770":
            continue

        @ENUM
        def child(child_hwnd, unused):
            text = ctypes.create_unicode_buffer(2048)
            USER.GetWindowTextW(child_hwnd, text, len(text))
            seen.append(text.value)
            return True

        USER.EnumChildWindows(hwnd, child, 0)
        if approve and any("Publisher not verified" in text or "发布者未验证" in text for text in seen):
            USER.PostMessageW(hwnd, 0x111, 6, 0)  # WM_COMMAND / IDYES
    return seen


def close(proc):
    for hwnd, kind, unused in windows(proc.pid):
        if kind == "PositronBrowserWindow":
            USER.PostMessageW(hwnd, 0x10, 0, 0)  # normal WM_CLOSE / worker joins
    code = proc.wait(timeout=20)
    assert code == 0, f"EXE exit {code}"


def clipboard():
    assert USER.OpenClipboard(None), "OpenClipboard failed"
    try:
        handle = USER.GetClipboardData(13)
        assert handle, "CF_UNICODETEXT absent"
        pointer = KERNEL.GlobalLock(handle)
        assert pointer
        try:
            return ctypes.wstring_at(pointer)
        finally:
            KERNEL.GlobalUnlock(handle)
    finally:
        USER.CloseClipboard()


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Handler)
        self.reports = []
        self.requests = []
        self.progress = threading.Event()
        self.stall = threading.Event()
        self.lock = threading.Lock()


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def reply(self, code, value):
        body = json.dumps(value, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.do_POST()

    def do_POST(self):
        try:
            self.server.requests.append(self.path)
            raw = self.rfile.read(int(self.headers.get("Content-Length", 0)))
            if self.path == "/report":
                with self.server.lock:
                    self.server.reports.append(json.loads(raw))
                self.reply(200, {"reported": True})
            elif self.path == "/echo":
                self.reply(200, {"body": json.loads(raw), "header": self.headers.get("X-PXI-Test")})
            elif self.path == "/429":
                self.reply(429, {"error": "限流", "body": json.loads(raw)})
            elif self.path == "/progress":
                self.server.progress.set()
                self.reply(200, {"incremental": True})
            elif self.path in ("/sse", "/stall"):
                assert json.loads(raw) == {"prompt": "中文"}
                assert self.headers.get("X-PXI-Test") == "v2"
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream; charset=utf-8")
                self.send_header("Transfer-Encoding", "chunked")
                self.send_header("Connection", "close")
                self.end_headers()
                if self.path == "/stall":
                    self.server.stall.set()
                    # Wait for cancellation to close the connection, not for EOF.
                    self.connection.settimeout(10)
                    try:
                        self.connection.recv(1)
                    except (OSError, TimeoutError):
                        pass
                    return
                payload = SSE_TEXT.encode("utf-8")
                # Single-byte HTTP chunks force Chinese and emoji boundaries.
                for byte in payload[:19]:
                    self.wfile.write(b"1\r\n" + bytes([byte]) + b"\r\n")
                    self.wfile.flush()
                    time.sleep(0.015)
                assert self.server.progress.wait(5), "No event before stream completion"
                for byte in payload[19:]:
                    self.wfile.write(b"1\r\n" + bytes([byte]) + b"\r\n")
                    self.wfile.flush()
                    time.sleep(0.005)
                self.wfile.write(b"0\r\n\r\n")
            elif self.path == "/large":
                self.reply(200, {"bytes": len(raw), "tail": raw[-3:].decode("utf-8")})
            elif self.path == "/invalid":
                self.send_response(200)
                self.send_header("Content-Length", "3")
                self.end_headers()
                self.wfile.write(b"\xff\xfe\xff")
            else:
                self.reply(404, {"error": "not found"})
        except (BrokenPipeError, ConnectionResetError):
            pass


SCRIPT = r"""
(function () {
    'use strict';
    var base=BASE, label=LABEL, grants=GRANTS, checks=[], finished=false, phase='starting';
    function assert(value, message) { if (!value) { throw new Error(message); } }
    function report(error) {
        if (finished) { return; } finished=true;
        Positron.http.request({method:'POST',url:base+'/report',body:JSON.stringify({label:label,error:error,checks:checks})},function(){});
    }
    function run(fn) { return function(ok,value) { try { assert(ok,JSON.stringify(value)); fn(value); } catch(e) { report(String(e)); } }; }
    function options(path) { return {method:'POST',url:base+path,headers:[{name:'X-PXI-Test',value:'v2'},{name:'Content-Type',value:'application/json'}],body:'{"prompt":"中文"}',timeoutMs:10000}; }
    function denied() {
        assert(!window.__positronGranted,'grant scratch deleted');
        assert(Positron.apiVersion===2 && Object.isFrozen(Positron),'SDK v2 frozen');
        assert(!!Positron.db===grants.sql && !!Positron.http===grants.http && !!Positron.clipboard===grants.clipboard,'capabilities');
        checks.push('sdk/grants');
    }
    function negative(next) {
        var bad=options('/echo'); bad.url='file:///secret';
        function rejected() {
            Positron.http.request({url:base+'/invalid'},function(ok,v){try { assert(!ok && v.error,'invalid UTF-8 rejection'); checks.push('fail-closed'); next(); }catch(e){report(String(e));}});
        }
        try { Positron.http.request(bad,function(ok){try { assert(!ok,'scheme rejection');rejected(); }catch(e){report(String(e));}}); }
        catch(e) { rejected(); }
    }
    function large(next) {
        var body=new Array(80001).join('中');
        Positron.http.request({method:'POST',url:base+'/large',body:body},run(function(v){
            var value=JSON.parse(v.body); assert(value.bytes===240000 && value.tail==='中','256 KiB admission'); checks.push('large-http-envelope'); next();
        }));
    }
    function request(next) {
        Positron.http.request(options('/echo'),run(function(v) {
            assert(v.status===200 && v.finalUrl===base+'/echo' && v.contentType.indexOf('application/json')===0,'HTTP metadata');
            var value=JSON.parse(v.body); assert(value.header==='v2' && value.body.prompt==='中文','POST/header');
            Positron.http.request(options('/429'),run(function(v){assert(v.status===429 && JSON.parse(v.body).error==='限流','429 normal completion'); checks.push('post/headers/429'); next();}));
        }));
    }
    function stream(next) {
        var text='',headers=false,progress=false,done=false,events=0;
        function codes(s){var out=[],i;for(i=0;i<s.length;i++){out.push(s.charCodeAt(i));}return out;}
        Positron.http.stream(options('/sse'),function(e) {try {
            assert(!done,'event before completion');
            if(e.type==='headers') { assert(e.status===200 && !text,'headers first'); headers=true; }
            else if(e.type==='chunk') {
                assert(headers && e.text.indexOf('\ufffd')===-1,'UTF-8 boundary'); text+=e.text; events++;
                if(!progress) {progress=true;Positron.http.request({url:base+'/progress'},function(){});}
            }
        }catch(e){report(String(e));}},run(function(v){done=true;assert(text===SSE_TEXT && events>2 && v.received===SSE_BYTES,'intact incremental SSE '+JSON.stringify({text:codes(text),expected:codes(SSE_TEXT),events:events,result:v}));checks.push('incremental-utf8-sse');next();}));
    }
    function cancel(next) {
        var token,seen=false;
        phase='stall-request';
        token=Positron.http.stream(options('/stall'),function(e){try {
            if(e.type==='headers') {phase='stall-headers';seen=true;setTimeout(function(){try {
                phase='cancel-timer';
                assert(Positron.http.cancel(token)===true,'cancel token');
                phase='cancel-first';
                assert(Positron.http.cancel(token)===false,'cancel twice');
                phase='cancel-second';
                setTimeout(function(){phase='cancel-finished';checks.push('cancel-stalled-sse');next();},200);
            }catch(e){report(String(e));}},100);}
        }catch(e){report(String(e));}},function(){report('cancelled callback delivered');});
    }
    function clip(next) {
        phase='clipboard';
        if(!grants.clipboard) {next();return;}
        phase='clipboard-submit';
        try { Positron.clipboard.writeText(CLIPBOARD,run(function(v){phase='clipboard-callback';assert(v.copied===true,'clipboard');checks.push('clipboard');next();}));phase='clipboard-submitted'; }
        catch(e) {phase='clipboard-throw';report(String(e));}
    }
    function sql(next) {
        if(!grants.sql) {next();return;}
        var text=new Array(10241).join('中');
        Positron.db.execute('INSERT INTO texts(value) VALUES(?)',[{type:'text',value:text}],run(function(){
            Positron.db.query('SELECT value FROM texts ORDER BY id DESC LIMIT 1',[],run(function(v){
                assert(v.rows[0].values[0].value===text,'30 KiB SQL roundtrip');checks.push('large-sql');
                Positron.db.transaction([{kind:'execute',sql:'INSERT INTO texts(value) VALUES(?)',params:[{type:'text',value:'事务'}]}],run(function(){checks.push('transaction');next();}));
            }));
        }));
    }
    setTimeout(function(){setTimeout(function(){report('watchdog '+phase+' '+JSON.stringify(checks));},15000);},0);
    try { denied();sql(function(){request(function(){large(function(){negative(function(){stream(function(){cancel(function(){clip(function(){report(null);});});});});});});}); }
    catch(e) {report(String(e));}
}());
"""


def stage(configuration):
    folder = ROOT / "tmp" / ("b4-" + configuration.lower() + "-" + uuid.uuid4().hex[:6])
    folder.mkdir(parents=True)
    shutil.copy2(ROOT / "positron_app" / "bin" / "Win32" / configuration / "positron.exe", folder)
    for module in ("tls", "json", "archive", "runtime", "media", "http", "core", "image", "script", "browser", "db"):
        name = "positron_" + module
        shutil.copy2(ROOT / name / "bin" / "Win32" / configuration / (name + ".dll"), folder)
    shutil.copytree(ROOT / "assets" / "fonts", folder / "fonts")
    return folder


def launch(stage, args):
    return subprocess.Popen([str(stage / "positron.exe")] + args, cwd=stage)


def wait_for(proc, predicate, timeout=35, expect_prompt=False, capabilities=()):
    deadline = time.monotonic() + timeout
    prompts = []
    while time.monotonic() < deadline:
        assert proc.poll() is None, f"EXE exited early {proc.returncode}"
        prompts.extend(dialogs(proc.pid))
        if predicate():
            if expect_prompt:
                assert prompts, "Confirmation missing"
                text = "\n".join(prompts)
                for capability in capabilities:
                    assert capability in text, f"Capability absent from prompt: {capability}; {text!r}"
            else:
                assert not prompts, f"Unexpected prompt: {prompts}"
            return
        time.sleep(0.02)
    raise AssertionError(f"Timeout pid={proc.pid}, windows={windows(proc.pid)}, prompts={prompts}")


def create_app(stage, name, server, permissions):
    folder = stage / name
    folder.mkdir()
    manifest = {"manifestVersion": 1, "id": "org.positron.b4." + name, "name": "PXI v2 test 中文", "version": 1,
                "runtimeApiVersion": 2, "entry": "index.html", "permissions": permissions, "migrations": []}
    grants = {"sql": "storage.sql" in permissions, "http": "network.http" in permissions,
              "clipboard": "clipboard.write" in permissions}
    if grants["sql"]:
        manifest["migrations"] = [{"version": 1, "file": "schema.sql"}]
        (folder / "schema.sql").write_text("CREATE TABLE texts(id INTEGER PRIMARY KEY,value TEXT NOT NULL);", encoding="utf-8")
    (folder / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False), encoding="utf-8")
    (folder / "index.html").write_text('<!doctype html><html><head><title>Runtime v2</title></head><body><p id="status">Testing</p><script src="test.js"></script></body></html>', encoding="utf-8")
    source = SCRIPT.replace("SSE_TEXT", json.dumps(SSE_TEXT, ensure_ascii=False)).replace("SSE_BYTES", str(len(SSE_TEXT.encode("utf-8"))))
    source = source.replace("CLIPBOARD", json.dumps(CLIPBOARD, ensure_ascii=False)).replace("BASE", json.dumps(f"http://127.0.0.1:{server.server_port}"))
    source = source.replace("LABEL", json.dumps(name)).replace("GRANTS", json.dumps(grants))
    (folder / "test.js").write_text(source, encoding="utf-8")
    return folder, manifest["id"]


def run_v2(stage, server, name, permissions, mode):
    folder, app_id = create_app(stage, name, server, permissions)
    if mode == "pxi":
        package = stage / (name + ".pxi")
        with zipfile.ZipFile(package, "w", zipfile.ZIP_DEFLATED) as archive:
            for file in folder.iterdir():
                archive.write(file, file.name)
        args = ["--install", str(package)]
    else:
        args = ["--install-dir" if mode == "install-dir" else "--app-dir", str(folder)]
    for iteration in range(2 if mode in ("pxi", "install-dir") else 1):
        server.progress.clear()
        server.stall.clear()
        before = len(server.reports)
        proc = launch(stage, args if not iteration else ["--app", app_id])
        try:
            wait_for(proc, lambda: len(server.reports) > before, expect_prompt=not iteration, capabilities=permissions)
            result = server.reports[-1]
            assert result["label"] == name and result["error"] is None, result
            expected = {"sdk/grants", "post/headers/429", "large-http-envelope", "fail-closed", "incremental-utf8-sse", "cancel-stalled-sse"}
            if "storage.sql" in permissions:
                expected.update(("large-sql", "transaction"))
            if "clipboard.write" in permissions:
                expected.add("clipboard")
                assert clipboard() == CLIPBOARD, "UTF-16 clipboard mismatch"
            assert set(result["checks"]) == expected, result
            assert server.stall.is_set(), "Cancelled stream was not actually connected"
        finally:
            close(proc)
        print(f"PASS {name} {'installed --app' if iteration else mode}: {', '.join(result['checks'])}")


def notes(stage):
    folder = stage / "notes"
    shutil.copytree(ROOT / "positron_app" / "examples" / "notes", folder)
    # Drive original Notes UI on an isolated copy, then prove its SDK result.
    script = r"""
setTimeout(function testNotes(){
    if(document.getElementById('status').textContent.indexOf('Showing')!==0){setTimeout(testNotes,100);return;}
    if(Positron.apiVersion!==1 || !Object.isFrozen(Positron)){return;}
    document.getElementById('title').value='Batch4 Notes UI';
    document.getElementById('body').value='v1 中文';
    document.getElementById('save').click();
    setTimeout(function(){Positron.db.query('SELECT title,body FROM notes',[],function(ok,v){
        if(ok && v.rowCount===1 && v.rows[0].values[0].value==='Batch4 Notes UI' && v.rows[0].values[1].value==='v1 中文'){
            Positron.db.execute('INSERT INTO notes(title,body) VALUES(?,?)',[{type:'text',value:'v1 PASS'},{type:'text',value:'SDK/UI/query'}],function(){});
        }
    });},500);
},300);
"""
    with (folder / "notes.js").open("a", encoding="utf-8") as output:
        output.write(script)

    def persisted():
        for file in (stage / "data").rglob("*.db"):
            if file.name == "positron.db":
                continue
            try:
                with sqlite3.connect(f"file:{quote(file.as_posix(), safe='/:')}?mode=ro", uri=True) as db:
                    if db.execute("SELECT count(*) FROM notes WHERE title='v1 PASS'").fetchone()[0] == 1:
                        return True
            except sqlite3.Error:
                pass
        return False

    proc = launch(stage, ["--app-dir", str(folder)])
    try:
        wait_for(proc, persisted, expect_prompt=True)
    finally:
        close(proc)
    print("PASS Notes v1: original UI save + SDK query + persisted data + clean exit")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--configuration", choices=("Debug", "Release"), default="Debug")
    parser.add_argument("--skip-clipboard", action="store_true",
                        help="Run a partial suite without clipboard grants when Windows denies clipboard access")
    args = parser.parse_args()
    folder = stage(args.configuration)
    server = Server()
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        notes(folder)
        all_permissions = ["storage.sql", "network.http", "clipboard.write"]
        optional_permissions = ["network.http", "clipboard.write"]
        if args.skip_clipboard:
            all_permissions.remove("clipboard.write")
            optional_permissions.remove("clipboard.write")
        run_v2(folder, server, "development", all_permissions, "directory")
        run_v2(folder, server, "package", all_permissions, "pxi")
        run_v2(folder, server, "installed", optional_permissions, "install-dir")
        run_v2(folder, server, "httponly", ["network.http"], "directory")
    finally:
        server.shutdown()
        server.server_close()
        thread.join()
    status = "PARTIAL PASS (clipboard omitted)" if args.skip_clipboard else "PASS"
    print(f"Runtime v2 Win32 {args.configuration} E2E {status}; evidence: {folder}")


if __name__ == "__main__":
    main()
