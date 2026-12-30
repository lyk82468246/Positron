/* Positron 2048 - Runtime v3 standalone PXI game consuming:
 * - Page-level keyboard override (keydown + preventDefault)
 * - Board pointer swipe & contextmenu override (pointerdown/up + preventDefault)
 * - Native left/right softkeys (Positron.ui.setSoftkeys / onCommand)
 * - In-page collapsible hamburger drawer fallback
 * - Runtime SQLite persistence (Positron.db)
 */
(function () {
    'use strict';

    var api = window.Positron || null;
    var db = api && api.db;
    var ui = api && api.ui;

    var grid = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    var prevGrid = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
    var rendered = [-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1];
    var score = 0;
    var bestScore = 0;
    var prevScore = 0;
    var canUndo = false;
    var won = false;
    var keepPlaying = false;
    var gameOver = false;
    var showDpad = false;
    var menuOpen = false;
    var softkeyState = '';
    var saveInFlight = false;
    var saveDirty = false;

    /* Pointer swipe tracking state */
    var swiping = false;
    var swipeStartX = 0;
    var swipeStartY = 0;
    var SWIPE_MIN_CSS_PX = 18;

    function el(id) {
        return document.getElementById(id);
    }

    function intParam(n) {
        return {type: 'int64', value: String(Math.floor(n))};
    }

    function textParam(s) {
        return {type: 'text', value: String(s)};
    }

    function copyGrid(src) {
        var out = [];
        var i;
        for (i = 0; i < 16; i++) {
            out.push(src[i]);
        }
        return out;
    }

    function serializeGrid(arr) {
        return arr.join(',');
    }

    function parseGrid(text) {
        var parts;
        var out = [];
        var i;
        var v;
        if (typeof text !== 'string' || !text.length) {
            return null;
        }
        parts = text.split(',');
        if (parts.length !== 16) {
            return null;
        }
        for (i = 0; i < 16; i++) {
            v = parseInt(parts[i], 10);
            if (!isFinite(v) || v < 0) {
                return null;
            }
            out.push(v);
        }
        return out;
    }

    function hasAnyTile(arr) {
        var i;
        for (i = 0; i < 16; i++) {
            if (arr[i] > 0) {
                return true;
            }
        }
        return false;
    }

    function tileClass(val) {
        if (val <= 0) { return 'tile t0'; }
        if (val <= 2048) { return 'tile t' + val; }
        return 'tile thigh';
    }

    function setStatus(text, kind) {
        var node = el('status');
        if (!node) { return; }
        node.textContent = text;
        node.className = kind ? ('status ' + kind) : 'status';
    }

    function setFlexVisible(node, visible, baseClass) {
        if (!node) { return; }
        if (node.style && typeof node.style.setProperty === 'function') {
            node.style.setProperty('display', visible ? 'flex' : 'none');
        }
        node.className = visible ? baseClass : (baseClass + ' hidden');
    }

    function syncPanels() {
        var toggleBtn = el('btn-menu');
        var drawerUndo = el('drawer-undo');
        var drawerDpad = el('drawer-dpad');
        setFlexVisible(el('dpad-wrap'), showDpad, 'dpad');
        setFlexVisible(el('menu-drawer'), menuOpen, 'menu-drawer');
        if (toggleBtn) {
            toggleBtn.className = menuOpen ? 'menu-toggle open' : 'menu-toggle';
        }
        if (drawerUndo) {
            drawerUndo.disabled = !canUndo;
        }
        if (drawerDpad) {
            drawerDpad.textContent = showDpad ? '方向键:开' : '方向键:关';
            drawerDpad.className = showDpad ? 'drawer-btn active' : 'drawer-btn';
        }
    }

    function toggleDpad() {
        showDpad = !showDpad;
        menuOpen = false;
        syncPanels();
        setStatus(showDpad ? '已开启虚拟方向键' : '已隐藏虚拟方向键', '');
        syncSoftkeys();
    }

    function toggleMenuDrawer() {
        menuOpen = !menuOpen;
        syncPanels();
    }

    function syncSoftkeys() {
        var config;
        var serialized;
        if (!ui) {
            return;
        }
        config = {
            left: gameOver
                ? {label: '新局', action: 'left-new'}
                : {label: '撤回', action: 'left-undo'},
            right: {
                label: '菜单',
                items: [
                    {id: 'menu-new', label: '新局'},
                    {id: 'menu-undo', label: '撤回', disabled: !canUndo},
                    {id: 'menu-dpad', label: '虚拟方向键', checked: showDpad}
                ]
            }
        };
        serialized = JSON.stringify(config);
        if (serialized === softkeyState) {
            return;
        }
        softkeyState = serialized;
        try {
            ui.setSoftkeys(config, function (ok) {
                if (!ok) {
                    softkeyState = '';
                }
            });
        } catch (err) {
            softkeyState = '';
        }
    }

    function spawnTile() {
        var empty = [];
        var i;
        var pick;
        for (i = 0; i < 16; i++) {
            if (grid[i] === 0) {
                empty.push(i);
            }
        }
        if (!empty.length) {
            return false;
        }
        pick = empty[Math.floor(Math.random() * empty.length)];
        grid[pick] = Math.random() < 0.9 ? 2 : 4;
        return true;
    }

    function hasMoves() {
        var r;
        var c;
        var v;
        for (r = 0; r < 4; r++) {
            for (c = 0; c < 4; c++) {
                v = grid[r * 4 + c];
                if (v === 0) { return true; }
                if (c < 3 && v === grid[r * 4 + c + 1]) { return true; }
                if (r < 3 && v === grid[(r + 1) * 4 + c]) { return true; }
            }
        }
        return false;
    }

    function slideLine(line) {
        var compact = [];
        var merged = [];
        var gained = 0;
        var i;
        for (i = 0; i < 4; i++) {
            if (line[i] !== 0) {
                compact.push(line[i]);
            }
        }
        for (i = 0; i < compact.length; i++) {
            if (i + 1 < compact.length && compact[i] === compact[i + 1]) {
                merged.push(compact[i] * 2);
                gained += compact[i] * 2;
                i++;
            } else {
                merged.push(compact[i]);
            }
        }
        while (merged.length < 4) {
            merged.push(0);
        }
        return {line: merged, gained: gained};
    }

    function render(customStatus, statusKind) {
        var i;
        var cell;
        var v;
        for (i = 0; i < 16; i++) {
            v = grid[i];
            if (rendered[i] !== v) {
                cell = el('c' + i);
                if (cell) {
                    cell.textContent = v > 0 ? String(v) : '';
                    cell.className = tileClass(v);
                }
                rendered[i] = v;
            }
        }
        el('score').textContent = String(score);
        el('best').textContent = String(bestScore);

        if (customStatus) {
            setStatus(customStatus, statusKind || '');
        } else if (gameOver) {
            setStatus('无可移动方块 — 点菜单开始新局', 'over');
        } else if (won && !keepPlaying) {
            setStatus('达成 2048！可继续挑战', 'win');
        } else {
            setStatus('方向键或棋盘划屏移动', '');
        }
        syncPanels();
        syncSoftkeys();
    }

    function flushSave() {
        var sql;
        var params;
        if (!db || saveInFlight || !saveDirty) {
            return;
        }
        saveInFlight = true;
        saveDirty = false;
        sql = 'UPDATE game_state SET best_score=?,score=?,board=?,prev_score=?,prev_board=?,can_undo=?,won=?,keep_playing=? WHERE id=1';
        params = [
            intParam(bestScore),
            intParam(score),
            textParam(serializeGrid(grid)),
            intParam(prevScore),
            textParam(serializeGrid(prevGrid)),
            intParam(canUndo ? 1 : 0),
            intParam(won ? 1 : 0),
            intParam(keepPlaying ? 1 : 0)
        ];
        try {
            db.execute(sql, params, function () {
                saveInFlight = false;
                if (saveDirty) {
                    flushSave();
                }
            });
        } catch (err) {
            saveInFlight = false;
        }
    }

    function scheduleSave() {
        if (!db) {
            return;
        }
        saveDirty = true;
        flushSave();
    }

    function move(dir) {
        var next = copyGrid(grid);
        var moved = false;
        var gained = 0;
        var r;
        var c;
        var line;
        var res;
        var i;

        for (r = 0; r < 4; r++) {
            line = [];
            for (c = 0; c < 4; c++) {
                if (dir === 'left') { line.push(grid[r * 4 + c]); }
                else if (dir === 'right') { line.push(grid[r * 4 + (3 - c)]); }
                else if (dir === 'up') { line.push(grid[c * 4 + r]); }
                else { line.push(grid[(3 - c) * 4 + r]); }
            }
            res = slideLine(line);
            gained += res.gained;
            for (c = 0; c < 4; c++) {
                if (dir === 'left') { next[r * 4 + c] = res.line[c]; }
                else if (dir === 'right') { next[r * 4 + (3 - c)] = res.line[c]; }
                else if (dir === 'up') { next[c * 4 + r] = res.line[c]; }
                else { next[(3 - c) * 4 + r] = res.line[c]; }
            }
        }
        for (i = 0; i < 16; i++) {
            if (next[i] !== grid[i]) {
                moved = true;
                break;
            }
        }
        if (!moved) {
            return false;
        }

        prevGrid = copyGrid(grid);
        prevScore = score;
        canUndo = true;
        grid = next;
        score += gained;
        if (score > bestScore) {
            bestScore = score;
        }
        if (won && !keepPlaying) {
            keepPlaying = true;
        }
        for (i = 0; i < 16; i++) {
            if (grid[i] >= 2048) {
                won = true;
                break;
            }
        }
        spawnTile();
        gameOver = !hasMoves();
        render();
        scheduleSave();
        return true;
    }

    function undo() {
        menuOpen = false;
        if (!canUndo) {
            syncPanels();
            setStatus('当前无可撤回步骤', '');
            return;
        }
        grid = copyGrid(prevGrid);
        score = prevScore;
        canUndo = false;
        gameOver = !hasMoves();
        render('已撤回上一步', '');
        scheduleSave();
    }

    function newGame() {
        var i;
        menuOpen = false;
        for (i = 0; i < 16; i++) {
            grid[i] = 0;
            prevGrid[i] = 0;
        }
        score = 0;
        prevScore = 0;
        canUndo = false;
        won = false;
        keepPlaying = false;
        gameOver = false;
        spawnTile();
        spawnTile();
        render('新局开始 — 方向键或划屏移动', '');
        scheduleSave();
    }

    /* 1. Native standalone softkey command listener */
    if (ui) {
        try {
            ui.onCommand(function (cmd) {
                var id = cmd && cmd.id;
                if (id === 'left-undo' || id === 'menu-undo') {
                    undo();
                } else if (id === 'left-new' || id === 'menu-new') {
                    newGame();
                } else if (id === 'menu-dpad') {
                    toggleDpad();
                }
            });
        } catch (ignore) {}
    }

    /* 2. Page-level keyboard override (Arrow keys / WASD / Z undo / R restart) */
    document.addEventListener('keydown', function (e) {
        var k = e.key || '';
        if (k === 'ArrowUp' || k === 'w' || k === 'W') {
            e.preventDefault();
            move('up');
        } else if (k === 'ArrowDown' || k === 's' || k === 'S') {
            e.preventDefault();
            move('down');
        } else if (k === 'ArrowLeft' || k === 'a' || k === 'A') {
            e.preventDefault();
            move('left');
        } else if (k === 'ArrowRight' || k === 'd' || k === 'D') {
            e.preventDefault();
            move('right');
        } else if (k === 'z' || k === 'Z' || k === 'Backspace') {
            e.preventDefault();
            undo();
        } else if (k === 'r' || k === 'R') {
            e.preventDefault();
            newGame();
        }
    });

    /* 3. Pointer swipe override on board (suppresses default page panning) */
    el('board').addEventListener('pointerdown', function (e) {
        e.preventDefault();
        swiping = true;
        swipeStartX = e.clientX || 0;
        swipeStartY = e.clientY || 0;
    });

    el('board').addEventListener('contextmenu', function (e) {
        e.preventDefault();
        undo();
    });

    document.addEventListener('pointerup', function (e) {
        var dx;
        var dy;
        if (!swiping) {
            return;
        }
        swiping = false;
        dx = (e.clientX || 0) - swipeStartX;
        dy = (e.clientY || 0) - swipeStartY;
        if (Math.abs(dx) < SWIPE_MIN_CSS_PX && Math.abs(dy) < SWIPE_MIN_CSS_PX) {
            return;
        }
        if (Math.abs(dx) >= Math.abs(dy)) {
            move(dx > 0 ? 'right' : 'left');
        } else {
            move(dy > 0 ? 'down' : 'up');
        }
    });

    document.addEventListener('pointercancel', function () {
        swiping = false;
    });

    /* 4. Header hamburger button & roll-down menu drawer */
    el('btn-menu').addEventListener('click', function () {
        toggleMenuDrawer();
    });

    el('menu-drawer').addEventListener('click', function (e) {
        var id = e.target && e.target.id;
        if (id === 'drawer-new') { newGame(); }
        else if (id === 'drawer-undo') { undo(); }
        else if (id === 'drawer-dpad') { toggleDpad(); }
    });

    /* 5. Delegated virtual D-pad button controls (hidden by default) */
    el('controls').addEventListener('click', function (e) {
        var id = e.target && e.target.id;
        if (id === 'btn-up') { move('up'); }
        else if (id === 'btn-down') { move('down'); }
        else if (id === 'btn-left') { move('left'); }
        else if (id === 'btn-right') { move('right'); }
    });

    /* Load persisted state from Runtime SQLite if granted */
    function initFromStorage() {
        syncPanels();
        syncSoftkeys();
        if (!db) {
            newGame();
            setStatus('方向键或划屏移动', '');
            return;
        }
        try {
            db.query(
                'SELECT best_score,score,board,prev_score,prev_board,can_undo,won,keep_playing FROM game_state WHERE id=1',
                [],
                function (ok, result) {
                    var row;
                    var loaded;
                    var loadedPrev;
                    if (ok && result && result.rowCount === 1) {
                        row = result.rows[0].values;
                        bestScore = parseInt(row[0].value, 10) || 0;
                        score = parseInt(row[1].value, 10) || 0;
                        loaded = parseGrid(row[2].value);
                        prevScore = parseInt(row[3].value, 10) || 0;
                        loadedPrev = parseGrid(row[4].value);
                        canUndo = (parseInt(row[5].value, 10) || 0) !== 0 && loadedPrev !== null;
                        won = (parseInt(row[6].value, 10) || 0) !== 0;
                        keepPlaying = (parseInt(row[7].value, 10) || 0) !== 0;
                        if (loaded && hasAnyTile(loaded)) {
                            grid = loaded;
                            prevGrid = loadedPrev || copyGrid(loaded);
                            gameOver = !hasMoves();
                            render('已恢复上次残局', '');
                            return;
                        }
                    }
                    newGame();
                }
            );
        } catch (err) {
            newGame();
        }
    }

    initFromStorage();
}());
