/* Positron Block Blast - Runtime v3 standalone PXI game consuming:
 * - Pointer drag & drop + live drop/clear-line preview (pointerdown/move/up/cancel + preventDefault)
 * - Page-level keyboard override (Arrow/WASD cursor, 1/2/3/Tab cycle, Enter/Space place, Z undo, R restart)
 * - Right-click / contextmenu undo on board
 * - Native left/right softkeys (Positron.ui.setSoftkeys / onCommand) + collapsible header drawer fallback
 * - Runtime SQLite persistence (Positron.db)
 */
(function () {
    'use strict';

    var api = window.Positron || null;
    var db = api && api.db;
    var ui = api && api.ui;

    var SIZE = 8;
    var CELLS = 64;

    /* 24 classic Block Blast / 1010! polyomino shapes: [w, h, weight, [[r, c], ...]] */
    var SHAPES = [
        {w: 1, h: 1, wt: 4, cells: [[0,0]]},
        {w: 2, h: 1, wt: 6, cells: [[0,0],[0,1]]},
        {w: 1, h: 2, wt: 6, cells: [[0,0],[1,0]]},
        {w: 3, h: 1, wt: 7, cells: [[0,0],[0,1],[0,2]]},
        {w: 1, h: 3, wt: 7, cells: [[0,0],[1,0],[2,0]]},
        {w: 4, h: 1, wt: 5, cells: [[0,0],[0,1],[0,2],[0,3]]},
        {w: 1, h: 4, wt: 5, cells: [[0,0],[1,0],[2,0],[3,0]]},
        {w: 5, h: 1, wt: 3, cells: [[0,0],[0,1],[0,2],[0,3],[0,4]]},
        {w: 1, h: 5, wt: 3, cells: [[0,0],[1,0],[2,0],[3,0],[4,0]]},
        {w: 2, h: 2, wt: 8, cells: [[0,0],[0,1],[1,0],[1,1]]},
        {w: 3, h: 3, wt: 4, cells: [[0,0],[0,1],[0,2],[1,0],[1,1],[1,2],[2,0],[2,1],[2,2]]},
        {w: 3, h: 2, wt: 4, cells: [[0,0],[0,1],[0,2],[1,0],[1,1],[1,2]]},
        {w: 2, h: 3, wt: 4, cells: [[0,0],[0,1],[1,0],[1,1],[2,0],[2,1]]},
        /* Small 3-cell L corners */
        {w: 2, h: 2, wt: 6, cells: [[0,0],[1,0],[1,1]]},
        {w: 2, h: 2, wt: 6, cells: [[0,1],[1,0],[1,1]]},
        {w: 2, h: 2, wt: 6, cells: [[0,0],[0,1],[1,0]]},
        {w: 2, h: 2, wt: 6, cells: [[0,0],[0,1],[1,1]]},
        /* Big 5-cell L corners */
        {w: 3, h: 3, wt: 3, cells: [[0,0],[1,0],[2,0],[2,1],[2,2]]},
        {w: 3, h: 3, wt: 3, cells: [[0,2],[1,2],[2,0],[2,1],[2,2]]},
        {w: 3, h: 3, wt: 3, cells: [[0,0],[0,1],[0,2],[1,0],[2,0]]},
        {w: 3, h: 3, wt: 3, cells: [[0,0],[0,1],[0,2],[1,2],[2,2]]},
        /* T-shapes (4 cells) */
        {w: 3, h: 2, wt: 5, cells: [[0,0],[0,1],[0,2],[1,1]]},
        {w: 3, h: 2, wt: 5, cells: [[0,1],[1,0],[1,1],[1,2]]},
        {w: 2, h: 3, wt: 4, cells: [[0,0],[1,0],[2,0],[1,1]]},
        {w: 2, h: 3, wt: 4, cells: [[0,1],[1,1],[2,1],[1,0]]},
        /* Z/S shapes (4 cells) */
        {w: 3, h: 2, wt: 4, cells: [[0,0],[0,1],[1,1],[1,2]]},
        {w: 3, h: 2, wt: 4, cells: [[0,1],[0,2],[1,0],[1,1]]}
    ];

    var board = [];
    var prevBoard = [];
    var renderedBoard = [];
    var tray = [null, null, null];
    var prevTray = [null, null, null];
    var score = 0;
    var bestScore = 0;
    var combo = 0;
    var streakLeft = 0;
    var prevScore = 0;
    var prevCombo = 0;
    var prevStreak = 0;
    var canUndo = false;
    var gameOver = false;

    var selectedSlot = -1;
    var showDpad = false;
    var menuOpen = false;
    var softkeyState = '';
    var saveInFlight = false;
    var saveDirty = false;

    /* Live drop preview / keyboard cursor state */
    var previewActive = false;
    var previewRow = 0;
    var previewCol = 0;
    var previewValid = false;
    var cursorMode = false;

    /* Clear flash cells */
    var flashCells = {};
    var flashTimer = null;

    /* Pointer drag tracking */
    var dragActive = false;
    var dragFromTray = false;
    var dragSlot = -1;
    var dragStartX = 0;
    var dragStartY = 0;
    var dragMoved = false;
    var dragPointerType = 'mouse';
    var cachedBoardRect = null;

    var i;
    for (i = 0; i < CELLS; i++) {
        board.push(0);
        prevBoard.push(0);
        renderedBoard.push('');
    }

    function el(id) {
        return document.getElementById(id);
    }

    function intParam(n) {
        return {type: 'int64', value: String(Math.floor(n))};
    }

    function textParam(s) {
        return {type: 'text', value: String(s)};
    }

    function copyBoard(src) {
        var out = [];
        var idx;
        for (idx = 0; idx < CELLS; idx++) {
            out.push(src[idx]);
        }
        return out;
    }

    function copyTray(src) {
        var out = [];
        var idx;
        var p;
        for (idx = 0; idx < 3; idx++) {
            p = src[idx];
            out.push(p ? {shape: p.shape, color: p.color, used: !!p.used} : null);
        }
        return out;
    }

    function serializeBoard(arr) {
        return arr.join(',');
    }

    function parseBoard(text) {
        var parts;
        var out = [];
        var idx;
        var v;
        if (typeof text !== 'string' || !text.length) {
            return null;
        }
        parts = text.split(',');
        if (parts.length !== CELLS) {
            return null;
        }
        for (idx = 0; idx < CELLS; idx++) {
            v = parseInt(parts[idx], 10);
            if (!isFinite(v) || v < 0 || v > 7) {
                return null;
            }
            out.push(v);
        }
        return out;
    }

    function serializeTray(arr) {
        var parts = [];
        var idx;
        var p;
        for (idx = 0; idx < 3; idx++) {
            p = arr[idx];
            if (!p) {
                parts.push('-1:0:1');
            } else {
                parts.push(p.shape + ':' + p.color + ':' + (p.used ? '1' : '0'));
            }
        }
        return parts.join(';');
    }

    function parseTray(text) {
        var parts;
        var out = [];
        var idx;
        var sub;
        var sh;
        var col;
        var used;
        if (typeof text !== 'string' || !text.length) {
            return null;
        }
        parts = text.split(';');
        if (parts.length !== 3) {
            return null;
        }
        for (idx = 0; idx < 3; idx++) {
            sub = parts[idx].split(':');
            if (sub.length !== 3) {
                return null;
            }
            sh = parseInt(sub[0], 10);
            col = parseInt(sub[1], 10);
            used = parseInt(sub[2], 10) !== 0;
            if (sh < 0 || sh >= SHAPES.length || col < 1 || col > 7) {
                if (used) {
                    out.push({shape: 0, color: 1, used: true});
                } else {
                    return null;
                }
            } else {
                out.push({shape: sh, color: col, used: used});
            }
        }
        return out;
    }

    function pieceActive(slotIdx) {
        return slotIdx >= 0 && slotIdx < 3 && tray[slotIdx] && !tray[slotIdx].used;
    }

    function canPlaceOn(gridArr, shapeIdx, row, col) {
        var sh = SHAPES[shapeIdx];
        var cells = sh.cells;
        var k;
        var r;
        var c;
        if (row < 0 || col < 0 || row + sh.h > SIZE || col + sh.w > SIZE) {
            return false;
        }
        for (k = 0; k < cells.length; k++) {
            r = row + cells[k][0];
            c = col + cells[k][1];
            if (gridArr[r * SIZE + c] !== 0) {
                return false;
            }
        }
        return true;
    }

    function findFirstFit(gridArr, shapeIdx) {
        var sh = SHAPES[shapeIdx];
        var r;
        var c;
        for (r = 0; r <= SIZE - sh.h; r++) {
            for (c = 0; c <= SIZE - sh.w; c++) {
                if (canPlaceOn(gridArr, shapeIdx, r, c)) {
                    return {row: r, col: c};
                }
            }
        }
        return null;
    }

    function canFitAnywhere(gridArr, shapeIdx) {
        return findFirstFit(gridArr, shapeIdx) !== null;
    }

    function simulatePlace(gridArr, shapeIdx, color, row, col) {
        var next = copyBoard(gridArr);
        var sh = SHAPES[shapeIdx];
        var k;
        var r;
        var c;
        var fullRows = [];
        var fullCols = [];
        var full;
        for (k = 0; k < sh.cells.length; k++) {
            next[(row + sh.cells[k][0]) * SIZE + (col + sh.cells[k][1])] = color;
        }
        for (r = 0; r < SIZE; r++) {
            full = true;
            for (c = 0; c < SIZE; c++) {
                if (next[r * SIZE + c] === 0) { full = false; break; }
            }
            if (full) { fullRows.push(r); }
        }
        for (c = 0; c < SIZE; c++) {
            full = true;
            for (r = 0; r < SIZE; r++) {
                if (next[r * SIZE + c] === 0) { full = false; break; }
            }
            if (full) { fullCols.push(c); }
        }
        for (k = 0; k < fullRows.length; k++) {
            r = fullRows[k];
            for (c = 0; c < SIZE; c++) { next[r * SIZE + c] = 0; }
        }
        for (k = 0; k < fullCols.length; k++) {
            c = fullCols[k];
            for (r = 0; r < SIZE; r++) { next[r * SIZE + c] = 0; }
        }
        return {board: next, rows: fullRows, cols: fullCols};
    }

    function countEmpty(gridArr) {
        var n = 0;
        var idx;
        for (idx = 0; idx < CELLS; idx++) {
            if (gridArr[idx] === 0) { n++; }
        }
        return n;
    }

    function pickWeightedShape(tightBoard) {
        var total = 0;
        var idx;
        var w;
        var roll;
        for (idx = 0; idx < SHAPES.length; idx++) {
            w = SHAPES[idx].wt;
            if (tightBoard && SHAPES[idx].cells.length <= 3) {
                w = w * 2;
            } else if (tightBoard && SHAPES[idx].cells.length >= 6) {
                w = Math.max(1, Math.floor(w / 2));
            }
            total += w;
        }
        roll = Math.floor(Math.random() * total);
        for (idx = 0; idx < SHAPES.length; idx++) {
            w = SHAPES[idx].wt;
            if (tightBoard && SHAPES[idx].cells.length <= 3) {
                w = w * 2;
            } else if (tightBoard && SHAPES[idx].cells.length >= 6) {
                w = Math.max(1, Math.floor(w / 2));
            }
            roll -= w;
            if (roll < 0) {
                return idx;
            }
        }
        return 0;
    }

    /* Check whether all 3 candidate pieces have at least one valid sequential placement. */
    function isSolvableSet(gridArr, shapes) {
        var perms = [[0,1,2],[0,2,1],[1,0,2],[1,2,0],[2,0,1],[2,1,0]];
        var p;
        var order;
        var g0;
        var g1;
        var fit0;
        var fit1;
        for (p = 0; p < perms.length; p++) {
            order = perms[p];
            fit0 = findFirstFit(gridArr, shapes[order[0]]);
            if (!fit0) { continue; }
            g0 = simulatePlace(gridArr, shapes[order[0]], 1, fit0.row, fit0.col).board;
            fit1 = findFirstFit(g0, shapes[order[1]]);
            if (!fit1) { continue; }
            g1 = simulatePlace(g0, shapes[order[1]], 1, fit1.row, fit1.col).board;
            if (canFitAnywhere(g1, shapes[order[2]])) {
                return true;
            }
        }
        return false;
    }

    function pickDistinctColors() {
        var pool = [1, 2, 3, 4, 5, 6, 7];
        var out = [];
        var k;
        var j;
        for (k = 0; k < 3; k++) {
            j = Math.floor(Math.random() * pool.length);
            out.push(pool[j]);
            pool.splice(j, 1);
        }
        return out;
    }

    function dealTray() {
        var tight = countEmpty(board) <= 22;
        var attempt;
        var s0;
        var s1;
        var s2;
        var chosen = null;
        var colors = pickDistinctColors();
        var k;
        var fitAny = [];

        for (attempt = 0; attempt < 20; attempt++) {
            s0 = pickWeightedShape(tight);
            s1 = pickWeightedShape(tight);
            s2 = pickWeightedShape(tight);
            if (s0 === s1 && s1 === s2) {
                s2 = (s2 + 1) % SHAPES.length;
            }
            if (isSolvableSet(board, [s0, s1, s2])) {
                chosen = [s0, s1, s2];
                break;
            }
        }
        if (!chosen) {
            /* Fallback: guarantee at least one currently placeable piece if any shape fits */
            for (k = 0; k < SHAPES.length; k++) {
                if (canFitAnywhere(board, k)) {
                    fitAny.push(k);
                }
            }
            if (fitAny.length > 0) {
                s0 = fitAny[Math.floor(Math.random() * fitAny.length)];
                s1 = fitAny[Math.floor(Math.random() * fitAny.length)];
                s2 = pickWeightedShape(true);
                chosen = [s0, s1, s2];
            } else {
                chosen = [0, 1, 2];
            }
        }
        tray = [
            {shape: chosen[0], color: colors[0], used: false},
            {shape: chosen[1], color: colors[1], used: false},
            {shape: chosen[2], color: colors[2], used: false}
        ];
    }

    function trayAllUsed() {
        var idx;
        for (idx = 0; idx < 3; idx++) {
            if (tray[idx] && !tray[idx].used) {
                return false;
            }
        }
        return true;
    }

    function hasAnyPlayableMove() {
        var idx;
        for (idx = 0; idx < 3; idx++) {
            if (pieceActive(idx) && canFitAnywhere(board, tray[idx].shape)) {
                return true;
            }
        }
        return false;
    }

    function firstActiveSlot() {
        var idx;
        for (idx = 0; idx < 3; idx++) {
            if (pieceActive(idx)) {
                return idx;
            }
        }
        return -1;
    }

    function firstPlayableSlot() {
        var idx;
        for (idx = 0; idx < 3; idx++) {
            if (pieceActive(idx) && canFitAnywhere(board, tray[idx].shape)) {
                return idx;
            }
        }
        return firstActiveSlot();
    }

    function clearFlashNow() {
        var had = false;
        var key;
        if (flashTimer !== null) {
            clearTimeout(flashTimer);
            flashTimer = null;
        }
        for (key in flashCells) {
            if (flashCells.hasOwnProperty(key)) {
                had = true;
                break;
            }
        }
        if (had) {
            flashCells = {};
            renderBoard();
        }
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
        var appEl = el('app');
        var toggleBtn = el('btn-menu');
        var drawerUndo = el('drawer-undo');
        var drawerDpad = el('drawer-dpad');
        if (appEl) {
            appEl.className = showDpad ? 'app dpad-open' : 'app';
        }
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

    /* Diff-based board renderer: updates only cells whose class actually changed. */
    function renderBoard() {
        var previewMap = null;
        var clearRowMap = null;
        var clearColMap = null;
        var piece = pieceActive(selectedSlot) ? tray[selectedSlot] : null;
        var sh;
        var k;
        var r;
        var c;
        var idx;
        var sim;
        var cls;
        var cellNode;

        if (previewActive && piece) {
            sh = SHAPES[piece.shape];
            previewMap = {};
            for (k = 0; k < sh.cells.length; k++) {
                r = previewRow + sh.cells[k][0];
                c = previewCol + sh.cells[k][1];
                if (r >= 0 && r < SIZE && c >= 0 && c < SIZE) {
                    previewMap[r * SIZE + c] = true;
                }
            }
            if (previewValid) {
                sim = simulatePlace(board, piece.shape, piece.color, previewRow, previewCol);
                if (sim.rows.length > 0 || sim.cols.length > 0) {
                    clearRowMap = {};
                    clearColMap = {};
                    for (k = 0; k < sim.rows.length; k++) { clearRowMap[sim.rows[k]] = true; }
                    for (k = 0; k < sim.cols.length; k++) { clearColMap[sim.cols[k]] = true; }
                }
            }
        }

        for (idx = 0; idx < CELLS; idx++) {
            r = Math.floor(idx / SIZE);
            c = idx % SIZE;
            if (flashCells[idx]) {
                cls = 'cell flash';
            } else if (previewMap && previewMap[idx]) {
                if (previewValid) {
                    cls = 'cell p' + piece.color;
                } else {
                    cls = 'cell pbad';
                }
            } else if ((clearRowMap && clearRowMap[r]) || (clearColMap && clearColMap[c])) {
                cls = 'cell clear-hint';
            } else {
                cls = 'cell c' + board[idx];
            }

            if (renderedBoard[idx] !== cls) {
                cellNode = el('b' + idx);
                if (cellNode) {
                    cellNode.className = cls;
                }
                renderedBoard[idx] = cls;
            }
        }
    }

    function renderTray() {
        var s;
        var slotEl;
        var piece;
        var sh;
        var offR;
        var offC;
        var map;
        var k;
        var m;
        var mc;
        var cls;
        var fits;

        for (s = 0; s < 3; s++) {
            slotEl = el('slot' + s);
            piece = tray[s];
            if (!piece || piece.used) {
                if (slotEl) { slotEl.className = 'slot used'; }
                for (m = 0; m < 25; m++) {
                    mc = el('m' + s + '_' + m);
                    if (mc && mc.className !== 'mc') {
                        mc.className = 'mc';
                    }
                }
                continue;
            }
            fits = canFitAnywhere(board, piece.shape);
            cls = 'slot';
            if (!fits) {
                cls += ' blocked';
            } else if (dragActive && dragSlot === s) {
                cls += ' dragging';
            } else if (selectedSlot === s) {
                cls += ' selected';
            }
            if (slotEl) {
                slotEl.className = cls;
            }

            sh = SHAPES[piece.shape];
            offR = Math.floor((5 - sh.h) / 2);
            offC = Math.floor((5 - sh.w) / 2);
            map = {};
            for (k = 0; k < sh.cells.length; k++) {
                map[(offR + sh.cells[k][0]) * 5 + (offC + sh.cells[k][1])] = true;
            }
            for (m = 0; m < 25; m++) {
                mc = el('m' + s + '_' + m);
                if (mc) {
                    cls = map[m] ? ('mc m' + piece.color) : 'mc';
                    if (mc.className !== cls) {
                        mc.className = cls;
                    }
                }
            }
        }
    }

    function renderAll(customStatus, statusKind) {
        el('score').textContent = String(score);
        el('best').textContent = String(bestScore);
        renderBoard();
        renderTray();

        if (customStatus) {
            setStatus(customStatus, statusKind || '');
        } else if (gameOver) {
            setStatus('无处可放！点菜单或左软键开始新局', 'over');
        } else if (combo > 1) {
            setStatus('连击 ×' + combo + '！继续消除保持连击', 'combo');
        } else {
            setStatus('拖动或点选方块放入棋盘', '');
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
        sql = 'UPDATE game_state SET best_score=?,score=?,combo=?,streak_left=?,board=?,tray=?,prev_score=?,prev_combo=?,prev_streak=?,prev_board=?,prev_tray=?,can_undo=? WHERE id=1';
        params = [
            intParam(bestScore),
            intParam(score),
            intParam(combo),
            intParam(streakLeft),
            textParam(serializeBoard(board)),
            textParam(serializeTray(tray)),
            intParam(prevScore),
            intParam(prevCombo),
            intParam(prevStreak),
            textParam(serializeBoard(prevBoard)),
            textParam(serializeTray(prevTray)),
            intParam(canUndo ? 1 : 0)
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

    function selectSlot(idx, enableCursor) {
        var fit;
        var sh;
        if (!pieceActive(idx)) {
            return false;
        }
        selectedSlot = idx;
        if (enableCursor) {
            cursorMode = true;
            sh = SHAPES[tray[idx].shape];
            fit = findFirstFit(board, tray[idx].shape);
            if (fit) {
                previewRow = fit.row;
                previewCol = fit.col;
                previewValid = true;
            } else {
                previewRow = Math.min(Math.max(0, previewRow), SIZE - sh.h);
                previewCol = Math.min(Math.max(0, previewCol), SIZE - sh.w);
                previewValid = false;
            }
            previewActive = true;
        } else {
            cursorMode = false;
            previewActive = false;
        }
        renderBoard();
        renderTray();
        return true;
    }

    function cycleSlot(step) {
        var s;
        var next;
        var start = selectedSlot >= 0 ? selectedSlot : 0;
        for (s = 1; s <= 3; s++) {
            next = (start + step * s + 3) % 3;
            if (pieceActive(next)) {
                selectSlot(next, true);
                setStatus('已切至方块 ' + (next + 1) + ' · 方向键移动，确认放置', '');
                return true;
            }
        }
        return false;
    }

    function moveCursor(dr, dc) {
        var sh;
        var nr;
        var nc;
        if (gameOver) {
            return;
        }
        clearFlashNow();
        if (!pieceActive(selectedSlot)) {
            selectedSlot = firstPlayableSlot();
        }
        if (!pieceActive(selectedSlot)) {
            return;
        }
        sh = SHAPES[tray[selectedSlot].shape];
        if (!cursorMode || !previewActive) {
            selectSlot(selectedSlot, true);
            return;
        }
        nr = previewRow + dr;
        nc = previewCol + dc;
        if (nr < 0) { nr = 0; }
        if (nc < 0) { nc = 0; }
        if (nr > SIZE - sh.h) { nr = SIZE - sh.h; }
        if (nc > SIZE - sh.w) { nc = SIZE - sh.w; }
        previewRow = nr;
        previewCol = nc;
        previewValid = canPlaceOn(board, tray[selectedSlot].shape, nr, nc);
        previewActive = true;
        renderBoard();
    }

    function placePiece(slotIdx, row, col) {
        var piece;
        var sh;
        var sim;
        var linesCleared;
        var gained;
        var allClear;
        var k;
        var r;
        var c;
        var nextSlot;
        var msg = '';
        var msgKind = '';

        if (gameOver || !pieceActive(slotIdx)) {
            return false;
        }
        piece = tray[slotIdx];
        sh = SHAPES[piece.shape];
        if (!canPlaceOn(board, piece.shape, row, col)) {
            return false;
        }

        clearFlashNow();

        /* Save undo snapshot before mutating */
        prevBoard = copyBoard(board);
        prevTray = copyTray(tray);
        prevScore = score;
        prevCombo = combo;
        prevStreak = streakLeft;
        canUndo = true;

        sim = simulatePlace(board, piece.shape, piece.color, row, col);
        linesCleared = sim.rows.length + sim.cols.length;
        gained = sh.cells.length;

        /* Apply new board & mark piece used */
        board = sim.board;
        tray[slotIdx].used = true;

        if (linesCleared > 0) {
            combo = streakLeft > 0 ? (combo + 1) : 1;
            streakLeft = 3;
            gained += 10 * linesCleared * linesCleared;
            if (combo > 1) {
                gained += combo * 10 * linesCleared;
            }
            allClear = (countEmpty(board) === CELLS);
            if (allClear) {
                gained += 300;
            }

            /* Record flash cells for crisp clear feedback */
            flashCells = {};
            for (k = 0; k < sim.rows.length; k++) {
                r = sim.rows[k];
                for (c = 0; c < SIZE; c++) { flashCells[r * SIZE + c] = true; }
            }
            for (k = 0; k < sim.cols.length; k++) {
                c = sim.cols[k];
                for (r = 0; r < SIZE; r++) { flashCells[r * SIZE + c] = true; }
            }
            flashTimer = setTimeout(function () {
                flashTimer = null;
                flashCells = {};
                renderBoard();
            }, 170);

            if (allClear) {
                msg = '完美清盘！+' + gained + ' 分';
                msgKind = 'clear';
            } else if (combo > 1) {
                msg = '消除 ' + linesCleared + ' 线 · 连击 ×' + combo + ' +' + gained;
                msgKind = 'combo';
            } else if (linesCleared >= 2) {
                msg = '多重消除 ' + linesCleared + ' 线！+' + gained;
                msgKind = 'clear';
            } else {
                msg = '消除 1 线 +' + gained;
                msgKind = 'clear';
            }
        } else {
            if (streakLeft > 0) {
                streakLeft--;
                if (streakLeft === 0) {
                    combo = 0;
                }
            }
        }

        score += gained;
        if (score > bestScore) {
            bestScore = score;
        }

        if (trayAllUsed()) {
            dealTray();
        }

        previewActive = false;
        previewValid = false;
        gameOver = !hasAnyPlayableMove();

        nextSlot = firstPlayableSlot();
        if (gameOver) {
            selectedSlot = -1;
            cursorMode = false;
        } else if (cursorMode && nextSlot >= 0) {
            selectSlot(nextSlot, true);
        } else {
            selectedSlot = nextSlot;
        }

        renderAll(msg, msgKind);
        scheduleSave();
        return true;
    }

    function undo() {
        menuOpen = false;
        clearFlashNow();
        if (!canUndo) {
            syncPanels();
            setStatus('当前无可撤回步骤', '');
            return;
        }
        board = copyBoard(prevBoard);
        tray = copyTray(prevTray);
        score = prevScore;
        combo = prevCombo;
        streakLeft = prevStreak;
        canUndo = false;
        gameOver = !hasAnyPlayableMove();
        previewActive = false;
        cursorMode = false;
        selectedSlot = firstPlayableSlot();
        renderAll('已撤回上一步', '');
        scheduleSave();
    }

    function newGame() {
        var idx;
        menuOpen = false;
        clearFlashNow();
        for (idx = 0; idx < CELLS; idx++) {
            board[idx] = 0;
            prevBoard[idx] = 0;
        }
        score = 0;
        combo = 0;
        streakLeft = 0;
        prevScore = 0;
        prevCombo = 0;
        prevStreak = 0;
        canUndo = false;
        gameOver = false;
        previewActive = false;
        cursorMode = false;
        dealTray();
        prevTray = copyTray(tray);
        selectedSlot = firstPlayableSlot();
        renderAll('拖动或点选方块放入棋盘', '');
        scheduleSave();
    }

    function toggleDpad() {
        showDpad = !showDpad;
        menuOpen = false;
        if (showDpad && !gameOver) {
            if (!pieceActive(selectedSlot)) {
                selectedSlot = firstPlayableSlot();
            }
            if (pieceActive(selectedSlot)) {
                selectSlot(selectedSlot, true);
            }
        }
        syncPanels();
        setStatus(showDpad ? '已开启虚拟方向键' : '已隐藏虚拟方向键', '');
        syncSoftkeys();
    }

    function toggleMenuDrawer() {
        menuOpen = !menuOpen;
        syncPanels();
    }

    /* Map pointer CSS client coords to board (row, col) with smart edge snap */
    function computeDropTarget(clientX, clientY, shapeIdx, liftY) {
        var rect = cachedBoardRect || el('board').getBoundingClientRect();
        var pad = 4;
        var innerW;
        var innerH;
        var margin = 16;
        var sh = SHAPES[shapeIdx];
        var adjY = clientY - liftY;
        var fx;
        var fy;
        var row;
        var col;
        var bestR;
        var bestC;
        var bestDist;
        var dr;
        var dc;
        var tr;
        var tc;
        var dist;

        if (!rect || rect.width <= 0 || rect.height <= 0) {
            return null;
        }
        if (clientX < rect.left - margin || clientX > rect.right + margin ||
                adjY < rect.top - margin || adjY > rect.bottom + margin) {
            return null;
        }
        innerW = rect.width - pad * 2;
        innerH = rect.height - pad * 2;
        if (innerW <= 0 || innerH <= 0) {
            return null;
        }
        fx = (clientX - rect.left - pad) / (innerW / SIZE);
        fy = (adjY - rect.top - pad) / (innerH / SIZE);

        col = Math.round(fx - sh.w / 2);
        row = Math.round(fy - sh.h / 2);
        if (col < 0) { col = 0; }
        if (row < 0) { row = 0; }
        if (col > SIZE - sh.w) { col = SIZE - sh.w; }
        if (row > SIZE - sh.h) { row = SIZE - sh.h; }

        if (canPlaceOn(board, shapeIdx, row, col)) {
            return {row: row, col: col, valid: true};
        }

        /* Magnetic 1-cell forgiveness for finger/stylus touch near occupied cells */
        bestR = row;
        bestC = col;
        bestDist = 999;
        for (dr = -1; dr <= 1; dr++) {
            for (dc = -1; dc <= 1; dc++) {
                if (dr === 0 && dc === 0) { continue; }
                tr = row + dr;
                tc = col + dc;
                if (!canPlaceOn(board, shapeIdx, tr, tc)) { continue; }
                dist = Math.abs((tc + sh.w / 2) - fx) + Math.abs((tr + sh.h / 2) - fy);
                if (dist <= 1.25 && dist < bestDist) {
                    bestDist = dist;
                    bestR = tr;
                    bestC = tc;
                }
            }
        }
        if (bestDist < 999) {
            return {row: bestR, col: bestC, valid: true};
        }
        return {row: row, col: col, valid: false};
    }

    function updateDragPreview(clientX, clientY) {
        var liftY;
        var target;
        var nextActive = false;
        var nextRow = previewRow;
        var nextCol = previewCol;
        var nextValid = false;

        if (!dragActive || !pieceActive(dragSlot)) {
            return;
        }
        /* Lift touch drop target above fingertip only in portrait layout (tray below board) */
        liftY = (dragPointerType === 'touch' && dragFromTray &&
                window.innerHeight >= window.innerWidth) ? 26 : 0;
        target = computeDropTarget(clientX, clientY, tray[dragSlot].shape, liftY);
        if (target) {
            nextActive = true;
            nextRow = target.row;
            nextCol = target.col;
            nextValid = target.valid;
        }
        if (nextActive !== previewActive || nextRow !== previewRow ||
                nextCol !== previewCol || nextValid !== previewValid) {
            previewActive = nextActive;
            previewRow = nextRow;
            previewCol = nextCol;
            previewValid = nextValid;
            renderBoard();
        }
    }

    function resolveTraySlot(target, clientX) {
        var id = target && target.id ? String(target.id) : '';
        var rect;
        var s;
        if (id.indexOf('slot') === 0 || id.indexOf('mini') === 0) {
            s = parseInt(id.charAt(4), 10);
            if (s >= 0 && s <= 2) { return s; }
        }
        if (id.charAt(0) === 'm' && id.charAt(2) === '_') {
            s = parseInt(id.charAt(1), 10);
            if (s >= 0 && s <= 2) { return s; }
        }
        for (s = 0; s < 3; s++) {
            rect = el('slot' + s).getBoundingClientRect();
            if (rect && clientX >= rect.left && clientX <= rect.right) {
                return s;
            }
        }
        return -1;
    }

    function cancelDrag() {
        if (!dragActive) {
            return;
        }
        dragActive = false;
        dragFromTray = false;
        dragSlot = -1;
        cachedBoardRect = null;
        if (!cursorMode) {
            previewActive = false;
            previewValid = false;
        }
        renderBoard();
        renderTray();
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

    /* 2. Page-level keyboard override */
    document.addEventListener('keydown', function (e) {
        var k = e.key || '';
        if (k === 'ArrowUp' || k === 'w' || k === 'W') {
            e.preventDefault();
            moveCursor(-1, 0);
        } else if (k === 'ArrowDown' || k === 's' || k === 'S') {
            e.preventDefault();
            moveCursor(1, 0);
        } else if (k === 'ArrowLeft' || k === 'a' || k === 'A') {
            e.preventDefault();
            moveCursor(0, -1);
        } else if (k === 'ArrowRight' || k === 'd' || k === 'D') {
            e.preventDefault();
            moveCursor(0, 1);
        } else if (k === 'Enter' || k === ' ') {
            e.preventDefault();
            if (gameOver) {
                newGame();
            } else if (previewActive && previewValid && pieceActive(selectedSlot)) {
                placePiece(selectedSlot, previewRow, previewCol);
            } else {
                moveCursor(0, 0);
            }
        } else if (k === 'Tab' || k === 'q' || k === 'Q' || k === 'e' || k === 'E') {
            e.preventDefault();
            cycleSlot(k === 'q' || k === 'Q' ? -1 : 1);
        } else if (k === '1' || k === '2' || k === '3') {
            e.preventDefault();
            if (selectSlot(parseInt(k, 10) - 1, true)) {
                setStatus('已选中方块 ' + k + ' · 方向键定位，确认放置', '');
            }
        } else if (k === 'z' || k === 'Z' || k === 'Backspace') {
            e.preventDefault();
            undo();
        } else if (k === 'r' || k === 'R') {
            e.preventDefault();
            newGame();
        }
    });

    /* 3. Tray drag-and-drop & tap-to-select override */
    el('tray').addEventListener('pointerdown', function (e) {
        var slotIdx;
        if (gameOver) {
            return;
        }
        e.preventDefault();
        clearFlashNow();
        slotIdx = resolveTraySlot(e.target, e.clientX || 0);
        if (!pieceActive(slotIdx)) {
            return;
        }
        menuOpen = false;
        cursorMode = false;
        selectedSlot = slotIdx;
        dragActive = true;
        dragFromTray = true;
        dragSlot = slotIdx;
        dragStartX = e.clientX || 0;
        dragStartY = e.clientY || 0;
        dragMoved = false;
        dragPointerType = e.pointerType || 'mouse';
        cachedBoardRect = el('board').getBoundingClientRect();
        previewActive = false;
        previewValid = false;
        syncPanels();
        renderBoard();
        renderTray();
    });

    /* 4. Board tap/drag placement & contextmenu undo */
    el('board').addEventListener('pointerdown', function (e) {
        if (gameOver) {
            return;
        }
        e.preventDefault();
        clearFlashNow();
        menuOpen = false;
        if (!pieceActive(selectedSlot)) {
            selectedSlot = firstPlayableSlot();
        }
        if (!pieceActive(selectedSlot)) {
            return;
        }
        cursorMode = false;
        dragActive = true;
        dragFromTray = false;
        dragSlot = selectedSlot;
        dragStartX = e.clientX || 0;
        dragStartY = e.clientY || 0;
        dragMoved = false;
        dragPointerType = e.pointerType || 'mouse';
        cachedBoardRect = el('board').getBoundingClientRect();
        syncPanels();
        renderTray();
        updateDragPreview(e.clientX || 0, e.clientY || 0);
    });

    el('board').addEventListener('contextmenu', function (e) {
        e.preventDefault();
        undo();
    });

    document.addEventListener('pointermove', function (e) {
        var x;
        var y;
        if (!dragActive) {
            return;
        }
        x = e.clientX || 0;
        y = e.clientY || 0;
        if (!dragMoved && (Math.abs(x - dragStartX) >= 6 || Math.abs(y - dragStartY) >= 6)) {
            dragMoved = true;
        }
        updateDragPreview(x, y);
    });

    document.addEventListener('pointerup', function (e) {
        var slot;
        var fromTray;
        var moved;
        var shouldPlace;
        var dropRow;
        var dropCol;
        if (!dragActive) {
            return;
        }
        updateDragPreview(e.clientX || 0, e.clientY || 0);
        slot = dragSlot;
        fromTray = dragFromTray;
        moved = dragMoved;
        shouldPlace = previewActive && previewValid;
        dropRow = previewRow;
        dropCol = previewCol;

        dragActive = false;
        dragFromTray = false;
        dragSlot = -1;
        cachedBoardRect = null;

        if (shouldPlace) {
            placePiece(slot, dropRow, dropCol);
            return;
        }
        previewActive = false;
        previewValid = false;
        renderBoard();
        renderTray();
        if (fromTray && !moved && pieceActive(slot)) {
            setStatus('已选方块 ' + (slot + 1) + ' — 点棋盘或拖入放置', '');
        }
    });

    document.addEventListener('pointercancel', function () {
        cancelDrag();
    });

    /* 5. Header hamburger button & roll-down drawer */
    el('btn-menu').addEventListener('click', function () {
        toggleMenuDrawer();
    });

    el('menu-drawer').addEventListener('click', function (e) {
        var id = e.target && e.target.id;
        if (id === 'drawer-new') { newGame(); }
        else if (id === 'drawer-undo') { undo(); }
        else if (id === 'drawer-dpad') { toggleDpad(); }
    });

    /* 6. Virtual D-pad controls (hidden by default) */
    el('controls').addEventListener('click', function (e) {
        var id = e.target && e.target.id;
        if (id === 'btn-up') { moveCursor(-1, 0); }
        else if (id === 'btn-down') { moveCursor(1, 0); }
        else if (id === 'btn-left') { moveCursor(0, -1); }
        else if (id === 'btn-right') { moveCursor(0, 1); }
        else if (id === 'btn-cycle') { cycleSlot(1); }
        else if (id === 'btn-drop') {
            if (previewActive && previewValid && pieceActive(selectedSlot)) {
                placePiece(selectedSlot, previewRow, previewCol);
            } else {
                moveCursor(0, 0);
            }
        }
    });

    /* Load persisted state from Runtime SQLite if granted */
    function initFromStorage() {
        syncPanels();
        syncSoftkeys();
        if (!db) {
            newGame();
            return;
        }
        try {
            db.query(
                'SELECT best_score,score,combo,streak_left,board,tray,prev_score,prev_combo,prev_streak,prev_board,prev_tray,can_undo FROM game_state WHERE id=1',
                [],
                function (ok, result) {
                    var row;
                    var loadedBoard;
                    var loadedTray;
                    var loadedPrevBoard;
                    var loadedPrevTray;
                    if (ok && result && result.rowCount === 1) {
                        row = result.rows[0].values;
                        bestScore = parseInt(row[0].value, 10) || 0;
                        score = parseInt(row[1].value, 10) || 0;
                        combo = parseInt(row[2].value, 10) || 0;
                        streakLeft = parseInt(row[3].value, 10) || 0;
                        loadedBoard = parseBoard(row[4].value);
                        loadedTray = parseTray(row[5].value);
                        prevScore = parseInt(row[6].value, 10) || 0;
                        prevCombo = parseInt(row[7].value, 10) || 0;
                        prevStreak = parseInt(row[8].value, 10) || 0;
                        loadedPrevBoard = parseBoard(row[9].value);
                        loadedPrevTray = parseTray(row[10].value);
                        canUndo = (parseInt(row[11].value, 10) || 0) !== 0 &&
                            loadedPrevBoard !== null && loadedPrevTray !== null;
                        if (loadedBoard && loadedTray) {
                            board = loadedBoard;
                            tray = loadedTray;
                            prevBoard = loadedPrevBoard || copyBoard(board);
                            prevTray = loadedPrevTray || copyTray(tray);
                            if (trayAllUsed()) {
                                dealTray();
                            }
                            gameOver = !hasAnyPlayableMove();
                            selectedSlot = firstPlayableSlot();
                            renderAll('已恢复上次残局', '');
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