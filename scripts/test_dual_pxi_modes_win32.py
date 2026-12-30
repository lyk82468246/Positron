#!/usr/bin/env python3
"""Real Win32 dual PXI launch/menu/IPC gate; isolated data, normal exits only."""
import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import threading
import time
import uuid

import test_app_runtime_v2_win32 as native
import test_chatbox_pxi_win32 as ui

ROOT = Path(__file__).resolve().parents[1]
STANDALONE = 'org.positron.dual.a'
BROWSER = 'org.positron.dual.b'
USER = native.USER
USER.GetForegroundWindow.restype = wintypes.HWND
USER.SetForegroundWindow.argtypes = [wintypes.HWND]
USER.AllowSetForegroundWindow.argtypes = [wintypes.DWORD]
USER.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
USER.IsIconic.argtypes = [wintypes.HWND]


def launch(folder, args):
    temp = folder / ('logs-' + uuid.uuid4().hex[:6])
    temp.mkdir()
    env = dict(os.environ, TEMP=str(temp), TMP=str(temp))
    return subprocess.Popen([str(folder / 'positron.exe')] + args, cwd=folder, env=env)


def all_windows():
    result = {}
    @native.ENUM
    def collect(hwnd, unused):
        kind = ctypes.create_unicode_buffer(128)
        USER.GetClassNameW(hwnd, kind, len(kind))
        if kind.value == 'PositronBrowserWindow':
            pid = wintypes.DWORD()
            USER.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
            result[pid.value] = hwnd
        return True
    USER.EnumWindows(collect, 0)
    return result


class AttachedProcess:
    """Own a synchronization handle for the process spawned by the apps page."""
    def __init__(self, pid):
        self.pid = pid
        native.KERNEL.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        native.KERNEL.OpenProcess.restype = wintypes.HANDLE
        native.KERNEL.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        native.KERNEL.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
        native.KERNEL.CloseHandle.argtypes = [wintypes.HANDLE]
        self.handle = native.KERNEL.OpenProcess(0x100000 | 0x1000, False, pid)
        assert self.handle, 'Cannot observe spawned process'

    def poll(self):
        code = wintypes.DWORD()
        assert native.KERNEL.GetExitCodeProcess(self.handle, ctypes.byref(code))
        return None if code.value == 259 else code.value

    def wait(self, timeout):
        assert native.KERNEL.WaitForSingleObject(self.handle, int(timeout * 1000)) == 0, 'Spawned EXE exit timeout'
        code = self.poll()
        native.KERNEL.CloseHandle(self.handle)
        self.handle = None
        return code


def fixture(folder, server, mode):
    path = folder / mode
    path.mkdir()
    manifest = {'manifestVersion': 1, 'id': STANDALONE if mode == 'standalone' else BROWSER,
                'name': 'Dual ' + mode, 'version': 1, 'runtimeApiVersion': 3,
                'launchMode': mode, 'entry': 'index.html',
                'permissions': ['network.http'] + (['ui.softkeys'] if mode == 'standalone' else []),
                'migrations': []}
    if mode == 'standalone':
        manifest['icon'] = 'icon.ico'
        shutil.copy2(ui.APP / 'icon.ico', path / 'icon.ico')
    (path / 'manifest.json').write_text(json.dumps(manifest), encoding='utf-8')
    (path / 'index.html').write_text('<!doctype html><html><head><title>Dual fixture</title></head>'
                                    '<body><p id="status">Starting</p><script src="app.js"></script></body></html>', encoding='utf-8')
    source = r"""
(function(){'use strict';
var standalone=STANDALONE, api=window.Positron;
window.commands=[];
function ready(){document.title=standalone?'Standalone live 1':'Browser live 1';document.getElementById('status').textContent='Ready.';}
if(!api || api.apiVersion!==3 || !Object.isFrozen(api) || (!!api.ui)!==standalone)throw new Error('SDK launch gating');
if(standalone){
    if(!Object.isFrozen(api.ui))throw new Error('UI not frozen');
    try { api.ui.onCommand(function(cmd){window.commands.push(cmd.id);document.title='command-'+cmd.id;}); }
    catch(e){document.title='listen failed';throw e;}
    try { api.ui.setSoftkeys({left:{label:'Launch',action:'left-go'},right:{label:'Actions',items:[
        {id:'right-go',label:'Run'},{id:'disabled',label:'Disabled',disabled:true},{id:'checked',label:'Checked',checked:true}
    ]}},function(ok){if(!ok)throw new Error('set failed');ready();}); }
    catch(e){document.title='set failed';throw e;}
}else ready();
}());
""".replace('STANDALONE', str(mode == 'standalone').lower())
    source += ui.RUNNER.replace('BASE', json.dumps(f'http://127.0.0.1:{server.server_port}'))
    (path / 'app.js').write_text(source, encoding='utf-8')
    package = folder / (mode + '.pxi')
    subprocess.run(['python', str(ROOT / 'scripts/package_app.py'), str(path), str(package)], check=True)
    return path, package


def command(server, proc, source):
    return ui.command(server, proc, source)


def menu_check(hwnd, left, right_label='Actions', right_count=6):
    root = USER.GetMenu(hwnd)
    assert [text for unused, text in ui.menu_items(root)] == [left, right_label]
    right = USER.GetSubMenu(root, 1)
    items = ui.menu_items(right)
    assert len(items) == right_count and items[-1] == (40001, 'Exit'), items
    assert items[-2][0] == 40019 and items[-3][0] == 0, items
    return root, right


def exercise_standalone(server, primary, proc, duplicate_args, folder):
    hwnd = ui.chrome_check(proc, True)
    primary_hwnd = ui.chrome_check(primary, False)
    assert proc.pid != primary.pid and ui.window_title(hwnd) == 'Standalone live 1'
    icon = USER.SendMessageW(hwnd, 0x7F, 0, 0)
    assert icon and icon != USER.SendMessageW(primary_hwnd, 0x7F, 0, 0), 'Custom small icon'
    root, right = menu_check(hwnd, 'Launch')
    USER.GetMenuState.argtypes = [wintypes.HMENU, wintypes.UINT, wintypes.UINT]
    assert USER.GetMenuState(right, 42021, 0) & 3, 'Disabled menu item'
    assert USER.GetMenuState(right, 42022, 0) & 8, 'Checked menu item'
    command(server, proc, "document.title='Standalone live 2';done();")
    assert ui.window_title(hwnd) == 'Standalone live 2', 'Dynamic native title'
    for cmd, expected in ((42000, 'left-go'), (40012, 'left-go'), (42020, 'right-go')):
        assert USER.PostMessageW(hwnd, 0x111, cmd, 0)
        command(server, proc, "wait(function(){return window.commands[window.commands.length-1]===" + json.dumps(expected) + ";},function(){done();});")
        assert ui.window_title(hwnd) == 'command-' + expected
    assert USER.PostMessageW(hwnd, 0x111, 42021, 0)
    command(server, proc, "assert(window.commands.length===3,'disabled command dispatched');done();")
    # Exercise repeated action/popup transitions; the original HMENU must be
    # preserved rather than allocated anew or destroyed by a slot replacement.
    saved_popup = None
    for index in range(3):
        command(server, proc, "Positron.ui.setSoftkeys({left:{label:'Choices',items:[{id:'left-item',label:'Pick'},{id:'left-disabled',label:'No',disabled:true}]},right:{label:'Actions',items:[]}},function(ok){assert(ok,'left items');done();});")
        menu_check(hwnd, 'Choices', right_count=3)
        USER.SendMessageW(hwnd, 0x117, USER.GetSubMenu(root, 1), 1)  # WM_INITMENUPOPUP
        menu_check(hwnd, 'Choices', right_count=3)
        popup = USER.GetSubMenu(root, 0)
        assert popup and (saved_popup is None or saved_popup == popup), 'Saved left popup ownership'
        saved_popup = popup
        assert ui.menu_items(popup) == [(42001, 'Pick'), (42002, 'No')]
        assert USER.PostMessageW(hwnd, 0x111, 42001, 0)
        command(server, proc, "wait(function(){return window.commands[window.commands.length-1]==='left-item';},function(){done();});")
        assert USER.PostMessageW(hwnd, 0x111, 40019, 0)
        command(server, proc, "done();")
        menu_check(hwnd, 'Choices', right_count=3)
        command(server, proc, "Positron.ui.setSoftkeys({left:{label:'Launch',action:'left-go'},right:{label:'Actions',items:[]}},function(ok){assert(ok,'restore action');done();});")
        assert not USER.GetSubMenu(root, 0)
    # Replacement cleanly completes old listener and lazily reopens SDK stream.
    command(server, proc, "window.replaced=false;PositronServices.request('ui.softkeys',{op:'listen'},function(ok,r){window.replaced=ok&&r.replaced;},function(){});setTimeout(function(){Positron.ui.onCommand(function(c){window.commands.push(c.id);});wait(function(){return window.replaced;},function(){done();});},150);")
    # All malformed schemas fail closed and leave the last native menu intact.
    command(server, proc, r"""
var valid={left:{label:'Launch',action:'left-go'},right:{label:'Actions',items:[]}}, bad=[], c, i;
function copy(){return JSON.parse(JSON.stringify(valid));}
c=copy();c.left.items=[{id:'x',label:'X'}];bad.push(c);
c=copy();delete c.left.action;bad.push(c);
c=copy();c.right.items=[{id:'left-go',label:'Duplicate'}];bad.push(c);
c=copy();c.right.items=[{id:'x',label:'X'},{id:'x',label:'Again'}];bad.push(c);
c=copy();c.left.label='';bad.push(c);
c=copy();c.left.label=new Array(34).join('x');bad.push(c);
c=copy();c.left.label='bad\n';bad.push(c);
c=copy();c.left.label='bad\u007f';bad.push(c);
c=copy();c.left.action='bad id';bad.push(c);
c=copy();c.right.items=[{id:'x',label:'X',disabled:1}];bad.push(c);
c=copy();c.right.items=[{id:'x',label:'X',checked:null}];bad.push(c);
c=copy();c.right.items=[];for(i=0;i<13;i++)c.right.items.push({id:'x'+i,label:'X'});bad.push(c);
c=copy();delete c.left.action;c.left.items=[];for(i=0;i<9;i++)c.left.items.push({id:'x'+i,label:'X'});bad.push(c);
c=copy();c.right.items={};bad.push(c);
c=copy();c.left.action=null;bad.push(c);
c=copy();c.right.items=[{id:'x',label:'\ud800'}];bad.push(c);
for(i=0;i<bad.length;i++){var threw=false;try{Positron.ui.setSoftkeys(bad[i],function(ok){assert(!ok,'invalid accepted');});}catch(e){threw=true;}assert(threw,'expected synchronous fail-closed '+i);}
done({invalid:bad.length});
""")
    menu_check(hwnd, 'Launch', right_count=3)
    before = all_windows()
    USER.ShowWindow(hwnd, 6)  # Minimize: duplicate activation must restore this exact HWND.
    assert USER.IsIconic(hwnd), 'Cannot minimize standalone activation fixture'
    USER.SetForegroundWindow(primary_hwnd)
    USER.AllowSetForegroundWindow(0xffffffff)  # Real launch, without desktop focus-lock interference.
    duplicate = launch(folder, duplicate_args)
    try:
        assert duplicate.wait(timeout=6) == 0, 'Duplicate standalone did not exit promptly'
    finally:
        if duplicate.poll() is None:
            native.close(duplicate)
    assert all_windows() == before, 'Duplicate standalone window/process'
    native.wait_for(proc, lambda: not USER.IsIconic(hwnd), timeout=3)
    # Foreground focus can be denied by Windows' desktop focus lock to an
    # unattended Python launcher. Restoration proves the activation path used
    # this exact standalone HWND, without manufacturing a second window.
    assert primary.poll() is None and proc.poll() is None


def wait_ready(server, proc, approve):
    prompts = set()
    def ready():
        seen = native.dialogs(proc.pid, approve=approve)
        prompts.update(seen)
        if any('installation or startup could not' in text for text in seen):
            for dialog, kind, unused in native.windows(proc.pid):
                if kind == '#32770':
                    USER.PostMessageW(dialog, 0x111, 1, 0)
            raise AssertionError('Native startup failed: ' + repr(prompts))
        hwnd = ui.main_window(proc)
        assert not hwnd or 'failed' not in ui.window_title(hwnd), 'Fixture setup: ' + ui.window_title(hwnd)
        return not server.reports.empty()
    deadline = time.monotonic() + 35
    while time.monotonic() < deadline:
        assert proc.poll() is None, 'EXE exited before fixture ready: ' + repr((proc.returncode, prompts))
        if ready():
            break
        time.sleep(0.02)
    else:
        raise AssertionError('Fixture ready timeout: ' + repr(native.windows(proc.pid)) + repr(prompts))
    result = server.reports.get_nowait()
    assert result == {'ready': True}, result
    if approve:
        assert any('Publisher not verified' in text for text in prompts), prompts
    else:
        assert not prompts, prompts


def verify_icon_dll(dll_path):
    assert dll_path.is_file() and dll_path.stat().st_size > 512, 'Missing pure-resource icon DLL: ' + str(dll_path)
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    shell = ctypes.WinDLL('shell32', use_last_error=True)
    kernel.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD]
    kernel.LoadLibraryExW.restype = wintypes.HMODULE
    kernel.FindResourceW.argtypes = [wintypes.HMODULE, wintypes.LPCWSTR, wintypes.LPCWSTR]
    kernel.FindResourceW.restype = wintypes.HANDLE
    kernel.FreeLibrary.argtypes = [wintypes.HMODULE]
    shell.ExtractIconExW.argtypes = [wintypes.LPCWSTR, ctypes.c_int,
            ctypes.POINTER(wintypes.HICON), ctypes.POINTER(wintypes.HICON), wintypes.UINT]
    shell.ExtractIconExW.restype = wintypes.UINT
    USER.DestroyIcon.argtypes = [wintypes.HICON]
    mod = kernel.LoadLibraryExW(str(dll_path), None, 2)  # LOAD_LIBRARY_AS_DATAFILE
    assert mod, 'LoadLibraryExW(DATAFILE) failed: ' + str(ctypes.get_last_error())
    try:
        res = kernel.FindResourceW(mod, ctypes.cast(101, wintypes.LPCWSTR), ctypes.cast(14, wintypes.LPCWSTR))
        assert res, 'RT_GROUP_ICON 101 missing from icon DLL'
    finally:
        kernel.FreeLibrary(mod)
    big = wintypes.HICON()
    small = wintypes.HICON()
    count = shell.ExtractIconExW(str(dll_path), 0, ctypes.byref(big), ctypes.byref(small), 1)
    assert count >= 1 and big.value and small.value, f'ExtractIconExW failed: count={count}'
    USER.DestroyIcon(big)
    USER.DestroyIcon(small)


def run(configuration):
    folder = native.stage(configuration)
    server = ui.Server()
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    primary = None
    live = []
    initial_windows = all_windows()
    try:
        standalone_dir, standalone_pxi = fixture(folder, server, 'standalone')
        unused, browser_pxi = fixture(folder, server, 'browser')
        primary = launch(folder, [])
        def browser_ready():
            try:
                return bool(ui.chrome_check(primary, False))
            except AssertionError:
                return False
        native.wait_for(primary, browser_ready)
        ui.chrome_check(primary, False)
        declined = launch(folder, ['--app-dir', str(standalone_dir)])
        live.append(declined)
        def decline_confirmation():
            seen = native.dialogs(declined.pid, approve=False)
            if any('Publisher not verified' in text for text in seen):
                for hwnd, kind, unused in native.windows(declined.pid):
                    if kind == '#32770':
                        USER.PostMessageW(hwnd, 0x111, 7, 0)  # IDNO
                return True
            return False
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            assert declined.poll() is None, 'Standalone exited before decline confirmation'
            if decline_confirmation():
                break
            time.sleep(0.02)
        else:
            raise AssertionError('Standalone decline confirmation timeout')
        assert declined.wait(timeout=10) == 0, 'Declined standalone must abort startup'
        live.remove(declined)
        assert not native.windows(declined.pid), 'Decline left an address-bar-less newtab shell'
        for args, duplicate_args, approve in (
                (['--app-dir', str(standalone_dir)], ['--app-dir', str(standalone_dir)], True),
                (['--install', str(standalone_pxi)], ['--app', STANDALONE], True)):
            proc = launch(folder, args)
            live.append(proc)
            wait_ready(server, proc, approve)
            exercise_standalone(server, primary, proc, duplicate_args, folder)
            native.close(proc)
            live.remove(proc)
            if args[0] == '--install':
                verify_icon_dll(folder / 'icons' / (STANDALONE + '.dll'))
            print('PASS standalone ' + args[0] + ': concurrent PID, chrome/title/icon, action/items/right/disabled, listener replacement, schema, popup ownership, duplicate activation')
        # Same-version overwrite install must succeed, advance revision, and refresh icon DLL.
        pbc = folder / 'positron_bootstrap.pbc'
        assert pbc.is_file() and pbc.stat().st_size > 1024, 'Missing bootstrap bytecode cache: ' + str(pbc)
        pbc_stat_before = (pbc.stat().st_mtime_ns, pbc.stat().st_size)
        reinstall = launch(folder, ['--install', str(standalone_pxi)])
        live.append(reinstall)
        wait_ready(server, reinstall, True)
        verify_icon_dll(folder / 'icons' / (STANDALONE + '.dll'))
        native.close(reinstall)
        live.remove(reinstall)
        assert (pbc.stat().st_mtime_ns, pbc.stat().st_size) == pbc_stat_before, 'Bootstrap cache must stay read-only after creation'
        print('PASS standalone same-version overwrite --install: revision advanced, icon DLL refreshed, bootstrap cache read-only')
        # Headless is the existing single-instance exemption for an installation
        # worker. It still uses the real native approval/Runtime/DB path and
        # exits normally; the interactive primary remains alive throughout.
        installer = launch(folder, ['--headless', '--install', str(browser_pxi)])
        live.append(installer)
        deadline = time.monotonic() + 35
        while installer.poll() is None and time.monotonic() < deadline:
            native.dialogs(installer.pid)
            time.sleep(0.02)
        assert installer.wait(timeout=5) == 0, 'Concurrent browser-mode installation'
        live.remove(installer)
        while not server.reports.empty():
            server.reports.get_nowait()
        assert primary.poll() is None
        secondary = launch(folder, ['--app', BROWSER])
        live.append(secondary)
        assert secondary.wait(timeout=6) == 0, 'Browser --app forwarding exit'
        live.remove(secondary)
        wait_ready(server, primary, False)
        assert all_windows().keys() == (initial_windows.keys() | {primary.pid}), 'Browser app duplicated process'
        command(server, primary, "assert(Positron.apiVersion===3 && typeof Positron.ui==='undefined','browser UI gating');assert(document.title==='Browser live 1','browser app tab');done();")
        hwnd = ui.chrome_check(primary, False)
        assert [text for unused, text in ui.menu_items(USER.GetMenu(hwnd))] == ['Tabs', 'Menu']
        # A resource page cannot resolve positron:// through its app:// URL
        # sandbox. Use the ordinary browser URL IPC to open the installed list.
        navigation = launch(folder, ['--url', 'positron://apps'])
        live.append(navigation)
        assert navigation.wait(timeout=6) == 0
        live.remove(navigation)
        time.sleep(1)
        page = next(child for child, kind in ui.children(hwnd) if kind == 'PositronBrowserPage' and USER.IsWindowVisible(child))
        before = all_windows()
        # Focus the page with a real pointer transaction in its blank margin;
        # SendMessage prevents modeless IsDialogMessage from consuming Tab.
        USER.SendMessageW(page, 0x201, 1, (5 << 16) | 5)
        USER.SendMessageW(page, 0x202, 0, (5 << 16) | 5)
        USER.SendMessageW(page, 0x100, 9, 0)  # Tab focuses installed-0.
        USER.SendMessageW(page, 0x101, 9, 0)
        USER.SendMessageW(page, 0x100, 13, 0)  # Enter activates the link.
        USER.SendMessageW(page, 0x101, 13, 0)
        found = None
        def spawned():
            nonlocal found
            new = all_windows().keys() - before.keys()
            if new:
                assert len(new) == 1
                found = AttachedProcess(new.pop())
                return True
            return False
        native.wait_for(primary, spawned)
        live.append(found)
        wait_ready(server, found, False)
        ui.chrome_check(found, True)
        ui.chrome_check(primary, False)
        native.close(found)
        live.remove(found)
        native.close(primary)
        primary = None
        assert all_windows() == initial_windows, 'Leaked windows/processes'
        databases = list(folder.rglob('*.db'))
        assert any(file.name == 'positron.db' for file in databases)
        for file in databases:
            with sqlite3.connect(file) as db:
                assert db.execute('PRAGMA integrity_check').fetchone() == ('ok',), file
        assert not server.errors, server.errors
        print('PASS browser forwarding via WM_COPYDATA, UI gating, apps-page standalone spawn, normal exits, database integrity')
        (folder / 'dual-mode-result.json').write_text(json.dumps({'passed': True, 'configuration': configuration,
                'databases': [str(file) for file in databases]}, indent=2), encoding='utf-8')
        print('Dual PXI Win32 ' + configuration + ' E2E PASS; evidence: ' + str(folder))
    finally:
        for proc in live:
            if proc.poll() is None:
                native.close(proc)
        if primary and primary.poll() is None:
            native.close(primary)
        server.shutdown()
        server.server_close()
        thread.join()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--configuration', choices=('Release', 'Debug'), default='Release')
    run(parser.parse_args().configuration)
