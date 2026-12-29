#!/usr/bin/env python3
"""ChatBox pure-resource real-EXE Win32 Debug/Release end-to-end gate.

Uses native confirmations and an appended driver in an isolated resource copy,
like the Notes integration gate. Never modifies author resources or kills the
EXE. Loopback commands exercise the original delegated UI listeners.
"""
import argparse
import ctypes
from ctypes import wintypes
import http.server
from html.parser import HTMLParser
import json
from pathlib import Path
import queue
import re
import shutil
import sqlite3
import subprocess
import threading
import time
import zipfile

import test_app_runtime_v2_win32 as native

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / 'positron_app/examples/chatbox'
REPLY = '你好，中文流式 😀\n**安全回复** 与 `inline`\n```js\nvar x = "<safe>";\n```\n完成 🚀'
PARTIAL = '部分回复 中文😀'

# Pointer-sized signatures are essential when a 64-bit Python inspects the
# 32-bit EXE's native HWND/HMENU/HICON values.
native.USER.GetMenu.argtypes = [wintypes.HWND]
native.USER.GetMenu.restype = wintypes.HMENU
native.USER.GetSubMenu.argtypes = [wintypes.HMENU, ctypes.c_int]
native.USER.GetSubMenu.restype = wintypes.HMENU
native.USER.GetMenuItemCount.argtypes = [wintypes.HMENU]
native.USER.GetMenuItemID.argtypes = [wintypes.HMENU, ctypes.c_int]
native.USER.GetMenuItemID.restype = wintypes.UINT
native.USER.GetMenuStringW.argtypes = [wintypes.HMENU, wintypes.UINT, wintypes.LPWSTR, ctypes.c_int, wintypes.UINT]
native.USER.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
native.USER.ScreenToClient.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.POINT)]
native.USER.IsWindowVisible.argtypes = [wintypes.HWND]
native.USER.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
native.USER.SendMessageW.restype = wintypes.LPARAM


def main_window(proc):
    return next((hwnd for hwnd, kind, unused in native.windows(proc.pid)
                 if kind == 'PositronBrowserWindow'), None)


def window_title(hwnd):
    text = ctypes.create_unicode_buffer(2048)
    native.USER.GetWindowTextW(hwnd, text, len(text))
    return text.value


def children(hwnd):
    result = []
    @native.ENUM
    def collect(child, unused):
        kind = ctypes.create_unicode_buffer(128)
        native.USER.GetClassNameW(child, kind, len(kind))
        result.append((child, kind.value))
        return True
    native.USER.EnumChildWindows(hwnd, collect, 0)
    return result


def chrome_check(proc, standalone):
    hwnd = main_window(proc)
    assert hwnd, 'Native main window absent'
    entries = children(hwnd)
    addresses = [child for child, kind in entries if kind == 'PositronAddressView']
    assert addresses, entries
    assert any(native.USER.IsWindowVisible(child) for child in addresses) == (not standalone), entries
    pages = [child for child, kind in entries if kind == 'PositronBrowserPage' and native.USER.IsWindowVisible(child)]
    assert len(pages) == 1, entries
    rect = wintypes.RECT()
    assert native.USER.GetWindowRect(pages[0], ctypes.byref(rect))
    point = wintypes.POINT(rect.left, rect.top)
    assert native.USER.ScreenToClient(hwnd, ctypes.byref(point))
    assert point.y == 0 if standalone else point.y > 0, point.y
    return hwnd


def menu_items(menu):
    result = []
    for index in range(native.USER.GetMenuItemCount(menu)):
        text = ctypes.create_unicode_buffer(160)
        native.USER.GetMenuStringW(menu, index, text, len(text), 0x400)
        result.append((native.USER.GetMenuItemID(menu, index), text.value))
    return result


def chatbox_native_check(server, proc):
    hwnd = chrome_check(proc, True)
    assert native.USER.SendMessageW(hwnd, 0x7F, 0, 0), 'Custom ICON_SMALL absent'
    root = native.USER.GetMenu(hwnd)
    assert [text for unused, text in menu_items(root)] == ['New Chat', 'Menu']
    right = native.USER.GetSubMenu(root, 1)
    items = menu_items(right)
    assert (42023, 'Settings') in items and items[-1] == (40001, 'Exit'), items
    assert native.USER.PostMessageW(hwnd, 0x111, 42023, 0)
    command(server, proc, "wait(function(){return document.getElementById('view-settings').className==='view active';},function(){done();});")
    assert menu_items(root)[0][1] == 'Chats'
    assert native.USER.PostMessageW(hwnd, 0x111, 42022, 0)
    command(server, proc, "wait(function(){return document.getElementById('view-chat').className==='view active';},function(){assert(Positron.apiVersion===3 && Object.isFrozen(Positron.ui),'SDK v3 UI');done();});")


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(('127.0.0.1', 0), Handler)
        self.commands = queue.Queue()
        self.reports = queue.Queue()
        self.requests = []
        self.errors = []
        self.stall_started = threading.Event()
        self.stall_closed = threading.Event()
        self.mode = 'normal'


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *unused):
        pass

    def reply(self, code, value):
        body = json.dumps(value, ensure_ascii=False).encode('utf-8')
        self.send_response(code)
        self.send_header('Content-Type', 'application/json; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Connection', 'close')
        self.end_headers()
        self.wfile.write(body)

    def chunk(self, body):
        self.wfile.write(('%x\r\n' % len(body)).encode('ascii') + body + b'\r\n')
        self.wfile.flush()

    def do_GET(self):
        try:
            if self.path == '/command':
                try:
                    command = self.server.commands.get(timeout=0.1)
                except queue.Empty:
                    command = ''
                self.reply(200, {'source': command})
            else:
                self.reply(404, {})
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass  # Normal process exit cancels its pending command request.

    def do_POST(self):
        try:
            raw_request = self.rfile.read(int(self.headers.get('Content-Length', 0)))
            body = json.loads(raw_request)
            if self.path == '/report':
                self.server.reports.put(body)
                self.reply(200, {})
                return
            self.server.requests.append((self.path, body, dict(self.headers)))
            assert len(raw_request) <= 160 * 1024, 'Request context budget'
            anthropic = self.path == '/anthropic/messages'
            gemini = self.path.startswith('/gemini/models/mock:')
            responses = self.path == '/v1/responses'
            assert anthropic or gemini or responses or self.path == '/v1/chat/completions', self.path
            assert self.headers.get('Content-Type') == 'application/json'
            if anthropic:
                assert self.headers.get('anthropic-version') == '2023-06-01'
                assert self.headers.get('x-api-key') == 'anthropic-key'
                assert body['max_tokens'] == 2048 and body['model'] == 'mock'
            elif gemini:
                assert self.headers.get('x-goog-api-key') == 'gemini-key'
                assert body['contents'][-1]['role'] == 'user'
            elif responses:
                assert self.headers.get('Authorization') == 'Bearer openai-responses-key'
                assert body['model'] == 'mock' and body['input'][-1]['role'] == 'user'
                assert body['input'][-1]['content'][0]['type'] == 'input_text'
                assert body.get('instructions') == 'Helpful 中文'
            else:
                assert not self.headers.get('Authorization'), 'Empty key must omit Authorization'
                assert body['model'] == 'mock'
            if self.server.mode in ('401', '403', '429', '500'):
                self.reply(int(self.server.mode), {'error': {'message': 'Rate limit 测试'}})
                return
            stream = ':streamGenerateContent' in self.path if gemini else body['stream']
            if not stream:
                if anthropic:
                    value = {'content': [{'text': 'Anthropic 中文 OK'}]}
                elif gemini:
                    value = {'candidates': [{'content': {'parts': [{'text': 'Gemini 中文 OK'}]}}]}
                elif responses:
                    value = {'id': 'resp_1', 'output': [{'type': 'message', 'role': 'assistant', 'content': [{'type': 'output_text', 'text': 'Responses 中文 OK'}]}]}
                else:
                    text = 'L' * (51201 if self.server.mode == 'oversize' else 51200) if self.server.mode in ('large', 'oversize') else 'Non-stream 中文 OK'
                    value = {'choices': [{'message': {'content': text}}]}
                self.reply(200, value)
                return
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream; charset=utf-8')
            self.send_header('Transfer-Encoding', 'chunked')
            self.send_header('Connection', 'close')
            self.end_headers()
            text = PARTIAL if self.server.mode == 'stall' else REPLY
            for piece in (text[:6], text[6:17], text[17:]):
                if not piece:
                    continue
                if anthropic:
                    event = {'type': 'content_block_delta', 'delta': {'text': piece}}
                elif gemini:
                    event = {'candidates': [{'content': {'parts': [{'text': piece}]}}]}
                elif responses:
                    event = {'type': 'response.output_text.delta', 'delta': piece}
                else:
                    event = {'choices': [{'delta': {'content': piece}}]}
                raw = ('data: ' + json.dumps(event, ensure_ascii=False) + '\r\n\r\n').encode('utf-8')
                # Force split UTF-8 Chinese and emoji, JSON lines and CRLF.
                for byte in raw:
                    self.chunk(bytes([byte]))
                    time.sleep(0.001)
                time.sleep(0.16)
            if self.server.mode == 'stall':
                self.server.stall_started.set()
                self.connection.settimeout(8)
                try:
                    assert self.connection.recv(1) == b'', 'Cancel did not close socket'
                    self.server.stall_closed.set()
                except TimeoutError:
                    self.server.errors.append('Stalled request did not close promptly')
                return
            self.chunk(b'data: [DONE]\n\n') if not anthropic and not gemini else None
            self.wfile.write(b'0\r\n\r\n')
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        except Exception as error:
            self.server.errors.append(repr(error))


RUNNER = r"""
(function(){'use strict';var base=BASE;
function assert(v,m){if(!v)throw new Error(m);}
function click(id){var e=document.getElementById(id);assert(e,'missing '+id);try{e.click();}catch(error){throw new Error(id+': '+String(error));}}
function value(id,v){document.getElementById(id).value=v;}
function wait(test,next){var start=new Date().getTime();function tick(){try{if(test()){next();return;}assert(new Date().getTime()-start<18000,'UI wait timeout: '+document.getElementById('status').textContent);setTimeout(tick,80);}catch(e){report({error:String(e)});}}tick();}
function report(result){Positron.http.request({method:'POST',url:base+'/report',body:JSON.stringify(result||{})},function(ok){if(ok)setTimeout(poll,10);});}
function poll(){Positron.http.request({url:base+'/command',timeoutMs:10000},function(ok,r){if(!ok){setTimeout(poll,100);return;}try{var s=JSON.parse(r.body).source;if(!s){setTimeout(poll,20);return;}setTimeout(function(){try{new Function('done','assert','wait','click','value',s)(report,assert,wait,click,value);}catch(e){report({error:String(e)});}},30);}catch(e){report({error:String(e)});}});}
wait(function(){return document.getElementById('status').textContent.indexOf('Ready.')===0;},function(){report({ready:true});});
}());
"""


def wait_for(proc, predicate, timeout=35, approve=False):
    deadline = time.monotonic() + timeout
    prompts = set()
    while time.monotonic() < deadline:
        assert proc.poll() is None, f'EXE exited early: {proc.returncode}'
        seen = native.dialogs(proc.pid)
        prompts.update(seen)
        if any('could not be opened' in text or 'installation or startup could not' in text or 'Usage: positron.exe' in text for text in seen):
            for hwnd, kind, unused in native.windows(proc.pid):
                if kind == '#32770':
                    native.USER.PostMessageW(hwnd, 0x111, 1, 0)
            raise AssertionError('Native launch failed: ' + repr(seen))
        if predicate():
            text = '\n'.join(prompts)
            if approve:
                for permission in ('storage.sql', 'network.http', 'clipboard.write'):
                    assert permission in text, 'Missing confirmation: ' + permission
            else:
                assert not prompts, 'Unexpected dialog: ' + repr(prompts)
            return
        time.sleep(0.02)
    raise AssertionError(f'Timeout pid={proc.pid}; prompts={prompts}; windows={native.windows(proc.pid)}')


def command(server, proc, source, timeout=25):
    # Assertions in asynchronous SQL callbacks must report failures, not vanish
    # into the native callback exception boundary and look like a timeout.
    starts = [m.end() for m in re.finditer(r'function\(ok,r\)\{', source)]
    edits = []
    for start in starts:
        depth, quote, escaped = 1, None, False
        for index in range(start, len(source)):
            char = source[index]
            if quote:
                if escaped:
                    escaped = False
                elif char == '\\':
                    escaped = True
                elif char == quote:
                    quote = None
            elif char in ('"', "'"):
                quote = char
            elif char == '{':
                depth += 1
            elif char == '}':
                depth -= 1
                if depth == 0:
                    edits.extend(((start, 'setTimeout(function(){try{'),
                                  (index, '}catch(error){done({error:String(error)});}},30);')))
                    break
    for index, text in sorted(edits, reverse=True):
        source = source[:index] + text + source[index:]
    server.commands.put("'use strict';" + source)
    result = None

    def reported():
        nonlocal result
        try:
            result = server.reports.get_nowait()
            return True
        except queue.Empty:
            return False

    wait_for(proc, reported, timeout=timeout)
    assert not result.get('error'), result
    assert not server.errors, server.errors
    return result


def launch(folder, server, args, approve):
    proc = native.launch(folder, args)
    try:
        wait_for(proc, lambda: not server.reports.empty(), approve=approve)
        result = server.reports.get_nowait()
        assert result == {'ready': True}, result
        return proc
    except Exception:
        native.close(proc)
        raise


def ready_status(text):
    return "wait(function(){return document.getElementById('status').textContent.indexOf(" + json.dumps(text) + ")===0;},function(){done();});"


def configure(server, proc, protocol='openai', stream=True):
    base = f'http://127.0.0.1:{server.server_port}'
    url = base + {'openai': '/v1/', 'anthropic': '/anthropic/messages', 'gemini': '/gemini', 'openai-responses': '/v1'}[protocol]
    command(server, proc, "click('nav-settings');wait(function(){var s=document.getElementById('view-settings');return s.getAttribute('style').indexOf('block')>=0&&s.getBoundingClientRect().height>0&&document.getElementById('view-chats').getAttribute('style').indexOf('none')>=0;},function(){value('provider-name','Loopback');value('provider-url'," + json.dumps(url) + ");value('provider-key'," + json.dumps('' if protocol == 'openai' else protocol + '-key') + ");value('provider-model','mock');document.getElementById('provider-protocol').selectedIndex=" + str(['openai', 'anthropic', 'gemini', 'openai-responses'].index(protocol)) + ";document.getElementById('stream-mode').checked=" + str(stream).lower() + ";value('system-prompt','Helpful 中文');value('max-context','12');click('provider-save-btn');" + ready_status('Provider saved.') + "});")


def new_chat(server, proc, title):
    command(server, proc, "click('nav-chats');wait(function(){return !document.getElementById('conv-new-btn').disabled;},function(){click('conv-new-btn');" + ready_status('Chat ready.') + "});")
    rename(server, proc, title)
    result = command(server, proc, "Positron.db.query('SELECT id FROM conversations WHERE title=?',[{type:'text',value:" + json.dumps(title) + "}],function(ok,r){assert(ok && r.rowCount===1,'new chat');done({id:r.rows[0].values[0].value});});")
    return result['id']


def rename(server, proc, title):
    command(server, proc, "value('conv-title'," + json.dumps(title) + ");click('title-save-btn');" + ready_status('Title saved.'))


def send(server, proc, prompt, expected):
    command(server, proc, "click('nav-chat');value('prompt-input'," + json.dumps(prompt, ensure_ascii=False) + ");click('send-btn');" + ready_status(expected))


def assistant(server, proc, expected, state='done'):
    result = command(server, proc, "Positron.db.query(\"SELECT id,content,status FROM messages WHERE role='assistant' ORDER BY id DESC LIMIT 1\",[],function(ok,r){assert(ok && r.rowCount===1,'assistant row');var v=r.rows[0].values;assert(v[2].value===" + json.dumps(state) + ",'assistant status');var id=v[0].value;assert(document.getElementById('msg-body-'+id),'rendered assistant');assert(!document.getElementById('msg-copy-'+id),'no copy button');assert(/[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}/.test(document.getElementById('msg-role-'+id).textContent),'timestamp rendered');done({id:id,raw:v[1].value,html:v[1].value.length<400?document.getElementById('msg-body-'+id).innerHTML:''});});")
    # Compare exact Unicode in Python: Duktape permits both extended UTF-8 and
    # CESU-8 internally, so a source literal and native JSON may differ in JS
    # code-unit representation despite producing identical Unicode on the wire.
    assert result['raw'] == expected, result
    return result


def open_chat(server, proc, chat_id):
    command(server, proc, "click('nav-chats');wait(function(){return !!document.getElementById('conv-open-" + chat_id + "') && !document.getElementById('conv-new-btn').disabled;},function(){click('conv-open-" + chat_id + "');" + ready_status('Chat ready.') + "});")


def clipboard_check(server, proc, message_id):
    result = command(server, proc, "click('msg-body-" + message_id + "');wait(function(){var s=document.getElementById('status').textContent;return s==='Copied.' || s.indexOf('Copy failed')===0;},function(){done({status:document.getElementById('status').textContent,title:document.title});});")
    if not native.USER.OpenClipboard(None):
        error = ctypes.get_last_error()
        assert error == 5, f'OpenClipboard error {error}'
        print('CAVEAT clipboard: desktop access denied (Error 5); rerun in interactive desktop')
        return False
    native.USER.CloseClipboard()
    assert result['status'] == 'Copied.', result
    assert '[Copied' in result['title'], result
    assert '[Copied' in window_title(main_window(proc)), 'Native copied title not live'
    assert native.clipboard() == REPLY, 'Clipboard raw reply mismatch'
    return True


def database(folder):
    for file in (folder / 'data').rglob('*.db'):
        if file.name == 'positron.db':
            continue
        with sqlite3.connect(file) as db:
            if db.execute("SELECT count(*) FROM sqlite_master WHERE name='messages'").fetchone()[0]:
                return file
    raise AssertionError('ChatBox database not found')


def exercise(folder, server, args, installed):
    request_start = len(server.requests)
    proc = launch(folder, server, args, True)
    copied = False
    try:
        chatbox_native_check(server, proc)
        configure(server, proc)
        first = new_chat(server, proc, 'Conversation 1 中文')
        send(server, proc, '你好，展示代码 😀', 'Reply saved.')
        result = assistant(server, proc, REPLY)
        assert '<pre><code>' in result['html'] and '&lt;safe&gt;' in result['html'], result
        copied = clipboard_check(server, proc, result['id'])
        second = new_chat(server, proc, 'Conversation 2')
        command(server, proc, "assert(document.getElementById('msg-list').textContent.indexOf('你好')<0,'isolated new chat');done();")
        send(server, proc, '第二个会话', 'Reply saved.')
        rename(server, proc, 'Pinned Conversation 2 中文')
        command(server, proc, "click('nav-chats');wait(function(){return !!document.getElementById('conv-pin-" + second + "') && !document.getElementById('conv-new-btn').disabled;},function(){click('conv-pin-" + second + "');wait(function(){return document.getElementById('conv-row-" + second + "').textContent.indexOf('[Pinned]')>=0 && !document.getElementById('conv-new-btn').disabled;},function(){value('conv-search','Pinned Conversation');click('conv-search-btn');wait(function(){return !document.getElementById('conv-new-btn').disabled;},function(){assert(document.getElementById('conv-open-" + second + "') && !document.getElementById('conv-open-" + first + "'),'search isolation');click('conv-reset-btn');wait(function(){return !document.getElementById('conv-new-btn').disabled;},function(){done();});});});});")
        open_chat(server, proc, first)
        command(server, proc, "var bodies=document.querySelectorAll('.message-body'),all='',i;for(i=0;i<bodies.length;i++)all+=bodies[i].textContent+'\\n';assert(all.indexOf('展示代码')>=0 && all.indexOf('第二个会话')<0,'switch isolation');done();")
        server.mode = 'stall'
        server.stall_started.clear()
        server.stall_closed.clear()
        command(server, proc, "value('prompt-input','停止测试');click('send-btn');wait(function(){var bodies=document.querySelectorAll('.message-body');return bodies.length && bodies[bodies.length-1].textContent.indexOf('部分回复 中文')>=0;},function(){assert(!document.getElementById('stop-btn').disabled,'stop enabled');assert(document.title.indexOf('[Replying] ')===0,'replying title: '+document.title);done();});")
        assert server.stall_started.wait(3), 'Real stalled SSE absent'
        assert '[Replying]' in window_title(main_window(proc)), 'Native replying title not live'
        start = time.monotonic()
        command(server, proc, "click('stop-btn');" + ready_status('Stopped.'))
        assert server.stall_closed.wait(3), 'Cancel socket did not close'
        assert time.monotonic() - start < 4, 'Cancel too slow'
        assistant(server, proc, PARTIAL, 'stopped')
        command(server, proc, "assert(!document.getElementById('send-btn').disabled && document.getElementById('stop-btn').disabled,'cancel UI recovery');done();")
        server.mode = 'normal'
        configure(server, proc, stream=False)
        send(server, proc, 'nonstream', 'Reply saved.')
        assistant(server, proc, 'Non-stream 中文 OK')
        server.mode = '429'
        send(server, proc, '保留限流提示', 'HTTP 429:')
        command(server, proc, "assert(document.getElementById('prompt-input').value==='保留限流提示','429 prompt retained');assert(document.getElementById('status').textContent.indexOf('Rate limit')>=0,'API error detail');done();")
        server.mode = 'normal'
        send(server, proc, '保留限流提示', 'Reply saved.')
        command(server, proc, "Positron.db.query(\"SELECT id FROM messages WHERE content='保留限流提示' AND role='user'\",[],function(ok,r){assert(ok && r.rowCount===1,'retry must not duplicate prompt');done();});")
        configure(server, proc, 'anthropic', False)
        send(server, proc, 'Anthropic prompt', 'Reply saved.')
        assistant(server, proc, 'Anthropic 中文 OK')
        configure(server, proc, 'gemini', False)
        send(server, proc, 'Gemini prompt', 'Reply saved.')
        assistant(server, proc, 'Gemini 中文 OK')
        configure(server, proc, 'openai-responses', False)
        send(server, proc, 'Responses prompt', 'Reply saved.')
        assistant(server, proc, 'Responses 中文 OK')
        for protocol in ('anthropic', 'gemini', 'openai-responses'):
            configure(server, proc, protocol, True)
            send(server, proc, protocol + ' stream', 'Reply saved.')
            assistant(server, proc, REPLY)
        # Cross the SQL 16-row result ceiling: context metadata must page, and
        # the UI must show at most 12 messages without exhausting DOM nodes.
        configure(server, proc, stream=False)
        send(server, proc, 'Context pagination 17', 'Reply saved.')
        command(server, proc, "assert(!document.getElementById('msg-older-btn').disabled,'message pagination');click('msg-older-btn');wait(function(){return document.getElementById('msg-page').textContent==='Recent page 2' && !document.getElementById('send-btn').disabled;},function(){assert(document.getElementById('msg-body-" + result['id'] + "').textContent.indexOf('安全回复')>=0,'older history');click('msg-newer-btn');wait(function(){return document.getElementById('msg-page').textContent==='Recent page 1' && !document.getElementById('send-btn').disabled;},function(){done();});});")
        # An exact 50 KiB reply goes through HTTP, SQL and bounded display. The
        # native composer has a separate 8 KiB text-read budget.
        server.mode = 'large'
        send(server, proc, '50 KiB reply please', 'Reply saved.')
        assistant(server, proc, 'L' * 51200)
        server.mode = 'oversize'
        send(server, proc, 'Oversize reply please', 'Reply exceeds')
        command(server, proc, "assert(!document.getElementById('send-btn').disabled,'oversize UI');assert(document.getElementById('prompt-input').value==='Oversize reply please','oversize prompt kept');done();")
        server.mode = 'normal'
        command(server, proc, "value('prompt-input',new Array(51202).join('L'));click('send-btn');assert(document.getElementById('status').textContent.indexOf('Message exceeds 50 KiB')===0,'composer warning');assert(!document.getElementById('send-btn').disabled,'composer UI');value('prompt-input','');done();")
        command(server, proc, "click('regenerate-btn');" + ready_status('Reply saved.'))
        assistant(server, proc, 'Non-stream 中文 OK')
        for unused in range(3):
            server.mode = 'large'
            send(server, proc, 'Large context ' + str(unused), 'Reply saved.')
        server.mode = 'normal'
        send(server, proc, 'Bounded context', 'Reply saved.')
        request = server.requests[-1][1]
        assert sum(len(item['content']) == 51200 for item in request['messages']) == 3, 'Drop oldest context to fit 160 KiB'
        configure(server, proc, stream=True)
        for code in ('401', '403', '500'):
            server.mode = code
            send(server, proc, 'HTTP error ' + code, 'HTTP ' + code + ':')
        server.mode = 'normal'
        # Seed only fixture rows through the public SDK, then drive real list
        # pagination. Application behavior remains entirely in chatbox.js.
        command(server, proc, "var statements=[],i;for(i=0;i<8;i++)statements.push({kind:'execute',sql:'INSERT INTO conversations(title) VALUES(?)',params:[{type:'text',value:'Page fixture '+i}]});Positron.db.transaction(statements,function(ok,r){assert(ok,'paging fixture');done();});")
        command(server, proc, "click('nav-chats');wait(function(){return !document.getElementById('conv-new-btn').disabled;},function(){assert(!document.getElementById('conv-next-btn').disabled,'next chat page');click('conv-next-btn');wait(function(){return document.getElementById('conv-page').textContent==='Page 2' && !document.getElementById('conv-new-btn').disabled;},function(){assert(document.getElementById('conv-next-btn').disabled,'last chat page');click('conv-prev-btn');wait(function(){return document.getElementById('conv-page').textContent==='Page 1' && !document.getElementById('conv-new-btn').disabled;},function(){done();});});});")
        # Search through message content, not just title.
        command(server, proc, "value('conv-search','展示代码');click('conv-search-btn');wait(function(){return !document.getElementById('conv-new-btn').disabled;},function(){assert(document.getElementById('conv-open-" + first + "') && !document.getElementById('conv-open-" + second + "'),'message search');click('conv-reset-btn');wait(function(){return !document.getElementById('conv-new-btn').disabled;},function(){done();});});")
        # Two-click deletion: first preserves BOTH tables, second atomically deletes.
        command(server, proc, "click('nav-chats');wait(function(){return !!document.getElementById('conv-delete-" + second + "') && !document.getElementById('conv-new-btn').disabled;},function(){click('conv-delete-" + second + "');Positron.db.query('SELECT id FROM messages WHERE conversation_id=?',[{type:'int64',value:'" + second + "'}],function(ok,r){assert(ok && r.rowCount===2,'first delete preserves messages');click('conv-delete-" + second + "');" + ready_status('Chat deleted.') + "});});")
        command(server, proc, "Positron.db.query('SELECT id FROM conversations WHERE id=?',[{type:'int64',value:'" + second + "'}],function(ok,r){assert(ok && !r.rowCount,'conversation deleted');Positron.db.query('SELECT id FROM messages WHERE conversation_id=?',[{type:'int64',value:'" + second + "'}],function(ok,r){assert(ok && !r.rowCount,'messages deleted');done();});});")
        third = new_chat(server, proc, 'Clear fixture')
        send(server, proc, 'Clear this history', 'Reply saved.')
        command(server, proc, "click('history-clear-btn');Positron.db.query('SELECT id FROM messages WHERE conversation_id=?',[{type:'int64',value:'" + third + "'}],function(ok,r){assert(ok && r.rowCount===2,'first clear preserves history');click('history-clear-btn');" + ready_status('History cleared.') + "});")
        command(server, proc, "assert(document.getElementById('msg-empty'),'clear renders empty history');done();")
        # Provider CRUD and reference protection use the Settings listeners.
        command(server, proc, "click('nav-settings');click('provider-new-btn');done();")
        configure(server, proc, stream=False)
        command(server, proc, "click('provider-delete-btn');click('provider-delete-btn');" + ready_status('Provider is used'))
        command(server, proc, "document.getElementById('provider-select').selectedIndex=1;document.getElementById('provider-select').dispatchEvent(new Event('change'));click('provider-save-btn');" + ready_status('Provider saved.'))
        command(server, proc, "document.getElementById('provider-select').selectedIndex=1;document.getElementById('provider-select').dispatchEvent(new Event('change'));click('provider-delete-btn');click('provider-delete-btn');" + ready_status('Provider deleted.'))
    finally:
        native.close(proc)
    file = database(folder)
    with sqlite3.connect(file) as db:
        assert db.execute('SELECT content,status FROM messages WHERE conversation_id=? AND role=\'assistant\' ORDER BY id LIMIT 1', (first,)).fetchone() == (REPLY, 'done')
        assert db.execute('SELECT count(*) FROM conversations WHERE id=?', (second,)).fetchone()[0] == 0
    # Real cold process restart, including normal installed --app identity.
    proc = launch(folder, server, ['--app', 'org.positron.chatbox'] if installed else args, not installed)
    try:
        open_chat(server, proc, first)
        result = command(server, proc, "assert(document.getElementById('chat-heading').textContent==='Conversation 1 中文','restart title');Positron.db.query(\"SELECT content FROM messages WHERE conversation_id=? AND role='assistant' ORDER BY id LIMIT 1\",[{type:'int64',value:'" + first + "'}],function(ok,r){assert(ok && r.rowCount===1,'restart persistence');done({raw:r.rows[0].values[0].value});});")
        assert result['raw'] == REPLY, result
    finally:
        native.close(proc)
    assert not server.errors, server.errors
    (folder / 'chatbox-e2e-result.json').write_text(json.dumps({
        'passed': True, 'mode': 'installed' if installed else 'development',
        'clipboard_verified': copied, 'normal_exits': 2,
        'conversation_1': first, 'deleted_conversation': second,
        'database': str(file), 'raw_stream_reply': REPLY,
        'checks': ['sse-utf8/markdown', 'isolation/rename/pin/search', 'copy',
                   'cancel/partial/recovery', 'nonstream/401/403/429/500/retry',
                   'anthropic/gemini-stream-and-request', 'message/conversation-pagination',
                   '50KiB/oversize/context-budget', 'regenerate/clear/provider-crud',
                   'atomic-delete/cold-restart'],
        'requests': [{'path': path, 'stream': body.get('stream'),
                      'message_count': len(body.get('messages', body.get('contents', [])))}
                     for path, body, headers in server.requests[request_start:]],
    }, ensure_ascii=False, indent=2), encoding='utf-8')
    return copied


def resource_gate():
    expected = {'manifest.json', 'schema/1.sql', 'index.html', 'chatbox.css', 'chatbox.js', 'icon.ico', 'README.md'}
    assert {p.relative_to(APP).as_posix() for p in APP.rglob('*') if p.is_file()} == expected
    html = (APP / 'index.html').read_text(encoding='utf-8')
    assert len(re.findall(r'<(?:input|textarea|select)\b', html)) == 12, 'Native control budget'
    class CountNodes(HTMLParser):
        def __init__(self):
            super().__init__()
            self.count = 0

        def handle_starttag(self, tag, attributes):
            self.count += 1

        def handle_data(self, data):
            self.count += 1

    counter = CountNodes()
    counter.feed(html)
    # Include hidden views: 16 options, eight conversation cards, twelve
    # message cards with the formatter's capped six expansion elements. The
    # 21-node message allowance includes extra text-node headroom.
    assert counter.count + 16 * 2 + 8 * 11 + 12 * 21 + 2 < 512, 'Whole-document DOM budget'
    source = (APP / 'chatbox.js').read_text(encoding='utf-8')
    assert "'use strict'" in source
    # Ignore comments/string literals for lexical ES5 forbidden-token checking.
    stripped = re.sub(r'/\*.*?\*/|//[^\n]*|\'(?:\\.|[^\'\\])*\'|"(?:\\.|[^"\\])*"', '', source, flags=re.S)
    assert not re.search(r'\b(?:let|const|async|await|Promise|fetch)\b|=>|`', stripped), 'ES5 only'


def pristine_smoke(configuration):
    """Also exercise exact author resources, without appended instrumentation."""
    folder = native.stage(configuration)
    package = folder / 'chatbox-original.pxi'
    subprocess.run(['python', str(ROOT / 'scripts/package_app.py'), str(APP), str(package)], check=True)
    with zipfile.ZipFile(package) as archive:
        assert archive.testzip() is None
        for name in archive.namelist():
            assert archive.read(name) == (APP / name).read_bytes(), 'Pristine resource mismatch'
    for args, approve in ((['--app-dir', str(APP)], True), (['--install', str(package)], True),
                          (['--app', 'org.positron.chatbox'], False)):
        proc = native.launch(folder, args)

        def loaded():
            if not any(kind == 'PositronBrowserWindow' and title == 'Positron ChatBox'
                       for unused, kind, title in native.windows(proc.pid)):
                return False
            try:
                file = database(folder)
                with sqlite3.connect(file) as db:
                    return db.execute("SELECT name,protocol,model FROM providers").fetchall() == [('OpenAI Compatible', 'openai', 'gpt-4o-mini')]
            except (sqlite3.Error, AssertionError):
                return False

        try:
            wait_for(proc, loaded, approve=approve)
            chrome_check(proc, True)
            assert native.USER.SendMessageW(main_window(proc), 0x7F, 0, 0), 'Pristine custom icon'
        finally:
            native.close(proc)
    print('PASS pristine author --app-dir, package --install, --app: migration, load, confirmations, clean exits')
    return str(folder)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--configuration', choices=('Debug', 'Release'), default='Debug')
    args = parser.parse_args()
    resource_gate()
    server = Server()
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    evidence = []
    clips = []
    try:
        evidence.append(pristine_smoke(args.configuration))
        for installed in (False, True):
            folder = native.stage(args.configuration)
            evidence.append(str(folder))
            fixture = folder / 'chatbox'
            shutil.copytree(APP, fixture)
            source = RUNNER.replace('BASE', json.dumps(f'http://127.0.0.1:{server.server_port}'))
            with (fixture / 'chatbox.js').open('a', encoding='utf-8') as output:
                output.write('\n' + source)
            if installed:
                package = folder / 'chatbox-e2e.pxi'
                subprocess.run(['python', str(ROOT / 'scripts/package_app.py'), str(fixture), str(package)], check=True)
                with zipfile.ZipFile(package) as archive:
                    assert archive.testzip() is None
                    assert set(archive.namelist()) == {'manifest.json', 'schema/1.sql', 'index.html', 'chatbox.css', 'chatbox.js', 'icon.ico', 'README.md'}
                launch_args = ['--install', str(package)]
            else:
                launch_args = ['--app-dir', str(fixture)]
            clips.append(exercise(folder, server, launch_args, installed))
            print('PASS ' + ('PXI --install / --app' if installed else '--app-dir') + ': SSE UTF-8, persistence/isolation, copy, cancel, three adapters, HTTP errors/retry, pagination, 50KiB/context budgets, regenerate/clear/provider CRUD, delete, clean exits')
    finally:
        server.shutdown()
        server.server_close()
        thread.join()
    print('ChatBox Win32 ' + args.configuration + ' E2E PASS' + ('' if all(clips) else ' (clipboard Error 5 caveat)'))
    print('Evidence: ' + ', '.join(evidence))


if __name__ == '__main__':
    main()
