/* Resource-only ES5 business/UI code. Native services own transport and SQL. */
(function () {
    'use strict';
    var api = window.Positron, busy = false, sending = false, active = null;
    var providers = [], providerId = null, defaults = {system: '', context: 12, stream: 1};
    var convRows = [], messages = [], convPage = 0, msgPage = 0, filter = '';
    var deleteId = null, clearArmed = false, providerDeleteArmed = false;
    var job = null, renderTimer = null, toastTimer = null, retry = null;
    var currentView = 'chats', softkeyState = '', actions = {};
    function syncSoftkeys() {
        if (!api || !api.ui) return;
        /* Distinct native IDs are required across both slots. Left aliases
         * reuse the same actions as their right-menu and in-page counterparts. */
        var config = {
            left: currentView === 'chats' ? {label: 'New Chat', action: 'left-new-chat'} : {label: 'Chats', action: 'left-view-chats'},
            right: {label: 'Menu', items: [
                {id: 'new-chat', label: 'New Chat', disabled: busy || sending},
                {id: 'view-chats', label: 'Chats', checked: currentView === 'chats'},
                {id: 'view-chat', label: 'Chat', checked: currentView === 'chat'},
                {id: 'view-settings', label: 'Settings', checked: currentView === 'settings'},
                {id: 'regenerate', label: 'Regenerate', disabled: busy || sending || !active},
                {id: 'clear', label: 'Clear Chat', disabled: busy || sending || !active}
            ]}
        }, state = JSON.stringify(config);
        if (state === softkeyState) return;
        softkeyState = state;
        try { api.ui.setSoftkeys(config, function (ok) { if (!ok) softkeyState = ''; }); }
        catch (ignore) { softkeyState = ''; }
    }
    var guarded = ['conv-new-btn', 'conv-search-btn', 'conv-reset-btn', 'title-save-btn',
        'history-clear-btn', 'regenerate-btn', 'provider-new-btn', 'provider-save-btn',
        'provider-delete-btn', 'provider-select', 'provider-name', 'provider-protocol',
        'provider-url', 'provider-key', 'provider-model', 'system-prompt', 'max-context', 'stream-mode'];
    function el(id) { return document.getElementById(id); }
    function txt(v) { return {type: 'text', value: String(v)}; }
    function num(v) { return {type: 'int64', value: String(v)}; }
    function now() { return Math.floor(new Date().getTime() / 1000); }
    function pad2(n) { return n < 10 ? '0' + n : String(n); }
    function formatTime(sec) {
        var n = Number(sec), d;
        if (!(n > 0)) return '';
        d = new Date(n * 1000);
        return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) +
            ' ' + pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds());
    }
    function baseTitle() {
        return active && active.title ? active.title + ' - Positron ChatBox' : 'Positron ChatBox';
    }
    function setDocTitle(text) {
        try { document.title = text; } catch (ignore) {}
    }
    function syncTitle() {
        if (toastTimer !== null) { clearTimeout(toastTimer); toastTimer = null; }
        if (sending) {
            setDocTitle((job && job.content ? '[Replying] ' : '[Thinking] ') + baseTitle());
        } else {
            setDocTitle(baseTitle());
        }
    }
    function toastTitle(tag, ms) {
        if (toastTimer !== null) { clearTimeout(toastTimer); toastTimer = null; }
        setDocTitle(tag + ' ' + baseTitle());
        toastTimer = setTimeout(function () { toastTimer = null; syncTitle(); }, ms || 2200);
    }
    function trim(v) { return String(v).replace(/^\s+|\s+$/g, ''); }
    function bytes(v) { return encodeURIComponent(v).replace(/%[0-9A-F]{2}/g, 'x').length; }
    function escape(v) {
        return String(v).replace(/[&<>"']/g, function (c) {
            return {'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'}[c];
        });
    }
    function preview(raw) {
        var value = raw.slice(0, 600), last = value.charCodeAt(value.length - 1);
        return last >= 55296 && last <= 56319 ? value.slice(0, -1) : value;
    }
    function status(v, error) { el('status').textContent = v; el('status').className = error ? 'error' : ''; }
    function controls() {
        var i, blocked = busy || sending;
        for (i = 0; i < guarded.length; i++) el(guarded[i]).disabled = blocked;
        el('send-btn').disabled = blocked;
        el('stop-btn').disabled = !sending;
        el('conv-prev-btn').disabled = blocked || convPage === 0;
        el('conv-next-btn').disabled = blocked || convRows.length < 8;
        el('msg-older-btn').disabled = blocked || messages.length < 12;
        el('msg-newer-btn').disabled = blocked || msgPage === 0;
        syncSoftkeys();
    }
    function view(name) {
        currentView = name;
        var names = ['chats', 'chat', 'settings'], i, activeView, panel, button;
        for (i = 0; i < names.length; i++) {
            activeView = names[i] === name;
            panel = el('view-' + names[i]);
            button = el('nav-' + names[i]);
            panel.style.setProperty('display', activeView ? 'block' : 'none');
            panel.className = activeView ? 'view active' : 'view hidden';
            button.setAttribute('aria-pressed', activeView ? 'true' : 'false');
            button.className = activeView ? 'nav-btn active' : 'nav-btn';
        }
        try { window.scrollTo(0, 0); } catch (ignore) {}
        syncSoftkeys();
    }
    function reveal() {
        var target = el('prompt-input');
        try { target.scrollIntoView({behavior: 'smooth', block: 'nearest'}); } catch (ignore) {}
        /* The CE bridge intentionally rejects smooth behavior. */
        try { target.scrollIntoView({behavior: 'auto', block: 'nearest'}); } catch (ignore2) {}
    }
    function db(method, sql, params, done, fail) {
        busy = true; controls();
        function complete(ok, result) {
            busy = false; controls();
            if (!ok) {
                status('Storage failed; no automatic retry. Existing data and prompt kept.', true);
                if (fail) fail();
                return;
            }
            done(result);
        }
        try {
            if (method === 'transaction') api.db.transaction(sql, complete);
            else api.db[method](sql, params, complete);
        } catch (error) { complete(false, null); }
    }
    function query(sql, params, names, done, fail) {
        db('query', sql, params, function (result) {
            var rows = [], i, j, row;
            for (i = 0; i < result.rowCount; i++) {
                row = {};
                for (j = 0; j < names.length; j++) row[names[j]] = result.rows[i].values[j].value;
                rows.push(row);
            }
            done(rows);
        }, fail);
    }
    function execute(sql, params, done, fail) { db('execute', sql, params, done, fail); }
    function statement(sql, params) { return {kind: 'execute', sql: sql, params: params}; }
    function transaction(list, done, fail) { db('transaction', list, [], done, fail); }
    function providerById(id) {
        var i;
        for (i = 0; i < providers.length; i++) if (providers[i].id === id) return providers[i];
        return null;
    }
    var PROTOCOLS = ['openai', 'anthropic', 'gemini', 'openai-responses'];
    function fillProvider() {
        var p = providerById(providerId), extra = {};
        providerDeleteArmed = false; el('provider-delete-btn').textContent = 'Delete Provider';
        if (p) { try { extra = JSON.parse(p.extra); } catch (ignore) {} }
        el('provider-name').value = p ? p.name : '';
        el('provider-url').value = p ? p.url : '';
        el('provider-key').value = p ? p.key : '';
        el('provider-model').value = p ? p.model : '';
        el('provider-protocol').selectedIndex = p ? Math.max(0, PROTOCOLS.indexOf(p.protocol)) : 0;
        el('system-prompt').value = active ? active.system : (extra.system || '');
        el('max-context').value = active ? active.context : (extra.context || 12);
        el('stream-mode').checked = active ? Number(active.stream) === 1 : extra.stream !== 0;
        if (p && Number(p.def) === 1) defaults = {system: extra.system || '', context: extra.context || 12, stream: extra.stream === 0 ? 0 : 1};
    }
    function loadProviders(done) {
        query('SELECT id FROM providers ORDER BY is_default DESC,id LIMIT 16', [], ['id'], function (ids) {
            providerDetails(ids, 0, [], function (rows) {
                var html = '', i, selected = 0;
                providers = rows;
                if (!providerById(providerId)) providerId = rows.length ? rows[0].id : null;
                for (i = 0; i < rows.length; i++) {
                    html += '<option id="provider-option-' + i + '" value="' + rows[i].id + '">' + escape(rows[i].name) + '</option>';
                    if (rows[i].id === providerId) selected = i;
                }
                el('provider-select').innerHTML = html; el('provider-select').selectedIndex = selected;
                if (el('provider-select-label')) {
                    el('provider-select-label').textContent = 'Provider 已保存配置档 (共 ' + rows.length + ' 个，点“新建”可添加多套)';
                }
                fillProvider(); if (done) done();
            });
        });
    }
    function providerDetails(ids, index, rows, done) {
        if (index === ids.length) { done(rows); return; }
        query('SELECT id,name,protocol,base_url,api_key,model,extra_json,is_default FROM providers WHERE id=?', [num(ids[index].id)],
            ['id', 'name', 'protocol', 'url', 'key', 'model', 'extra', 'def'], function (details) {
                providerDetails(ids, index + 1, rows.concat(details), done);
            });
    }
    function loadConversations(done) {
        var pattern = '%' + filter + '%';
        query('SELECT c.id,c.title,c.pinned,COALESCE(NULLIF(c.model_override,\'\'),p.model,\'No provider\') FROM conversations c LEFT JOIN providers p ON p.id=c.provider_id WHERE c.title LIKE ? OR EXISTS(SELECT 1 FROM messages m WHERE m.conversation_id=c.id AND m.content LIKE ?) ORDER BY c.pinned DESC,c.updated_at DESC,c.id DESC LIMIT 8 OFFSET ?',
            [txt(pattern), txt(pattern), num(convPage * 8)], ['id', 'title', 'pinned', 'model'], function (rows) {
                var html = '', i, r;
                convRows = rows;
                for (i = 0; i < rows.length; i++) {
                    r = rows[i];
                    html += '<div id="conv-row-' + r.id + '" class="conversation"><p>' + (Number(r.pinned) ? '[Pinned] ' : '') + escape(r.title) + '</p><p>' + escape(r.model) + '</p><button type="button" id="conv-open-' + r.id + '">Open</button> <button type="button" id="conv-pin-' + r.id + '">' + (Number(r.pinned) ? 'Unpin' : 'Pin') + '</button> <button type="button" id="conv-delete-' + r.id + '">' + (deleteId === r.id ? 'Confirm delete' : 'Delete') + '</button></div>';
                }
                el('conv-list').innerHTML = html || (filter ? '<p id="conv-empty">No matching chats.</p>' :
                    '<div id="conv-empty" class="guide"><p><strong>Quick Start / 使用步骤</strong></p>' +
                    '<p>1. Click <strong>Settings 设置</strong> above to enter your API Base URL, API Key and Model, then click <strong>Save Provider</strong>.</p>' +
                    '<p>2. Click <strong>New Chat 新建对话</strong> to start chatting (supports OpenAI-compatible, Anthropic, Gemini and local Ollama).</p></div>');
                el('conv-page').textContent = 'Page ' + (convPage + 1); controls(); if (done) done();
            });
    }
    /* Escape before formatting. Cap expansion and preview to stay far below
     * Core's 512-node document and bounded innerHTML budgets. Copy uses raw text. */
    function markdown(raw) {
        var source = escape(preview(raw)), parts = source.split('```'), out = '', i, count = 0;
        for (i = 0; i < parts.length; i++) {
            if (i % 2) { out += '<pre><code>' + parts[i] + '</code></pre>'; count += 2; }
            else out += parts[i].replace(/`([^`\n]+)`|\*\*([^*\n]+)\*\*/g, function (all, code, bold) {
                count++; if (count > 2) return all;
                return code ? '<code>' + code + '</code>' : '<strong>' + bold + '</strong>';
            }).replace(/\n/g, function () { count++; return count > 4 ? '\n' : '<br>'; });
            if (i >= 1) { out += parts.slice(i + 1).join('```'); break; }
        }
        return out + (raw.length > 600 ? '\n[Preview truncated; Copy keeps the full message.]' : '');
    }
    function renderMessages() {
        var html = '', i, m, meta, stamp;
        for (i = 0; i < messages.length; i++) {
            m = messages[i];
            stamp = formatTime(m.created);
            meta = escape(m.role) + (m.status && m.status !== 'done' ? ' · ' + escape(m.status) : '') + (stamp ? ' · ' + stamp : '');
            html += '<div id="msg-card-' + m.id + '" class="message ' + (m.status === 'error' ? 'error' : m.role === 'user' ? 'user' : 'assistant') + '"><p id="msg-role-' + m.id + '" class="role">' + meta + '</p><div id="msg-body-' + m.id + '" class="message-body">' + markdown(m.content) + '</div></div>';
        }
        el('msg-list').innerHTML = html || '<p id="msg-empty">No messages yet.</p>';
        el('msg-page').textContent = 'Recent page ' + (msgPage + 1); controls();
    }
    function loadMessageContents(rows, index, done, fail) {
        if (index === rows.length) { done(rows); return; }
        query('SELECT content FROM messages WHERE id=?', [num(rows[index].id)], ['content'], function (content) {
            rows[index].content = content.length ? content[0].content : '';
            loadMessageContents(rows, index + 1, done, fail);
        }, fail);
    }
    function loadMessages(done, fail) {
        if (!active) { messages = []; renderMessages(); if (done) done(); return; }
        query('SELECT id,role,status,created_at FROM messages WHERE conversation_id=? ORDER BY id DESC LIMIT 12 OFFSET ?',
            [num(active.id), num(msgPage * 12)], ['id', 'role', 'status', 'created'], function (rows) {
                loadMessageContents(rows, 0, function () {
                    messages = rows.reverse(); renderMessages(); if (done) done();
                }, fail);
            }, fail);
    }
    function openConversation(id, done) {
        if (busy || sending) return;
        status('Opening chat...');
        query('SELECT id,title,provider_id,model_override,system_prompt,max_context,stream_mode FROM conversations WHERE id=?', [num(id)],
            ['id', 'title', 'provider', 'model', 'system', 'context', 'stream'], function (rows) {
                if (!rows.length) { status('Chat no longer exists.', true); return; }
                active = rows[0]; retry = null; msgPage = 0; clearArmed = false;
                el('history-clear-btn').textContent = 'Clear'; el('conv-title').value = active.title;
                el('chat-heading').textContent = active.title; el('prompt-input').value = '';
                providerId = active.provider; fillProvider(); view('chat'); syncTitle();
                loadMessages(function () { status('Chat ready.'); if (done) done(); });
            });
    }
    function createConversation() {
        if (busy || sending) return;
        if (!providerId) { status('Save a provider first.', true); view('settings'); return; }
        status('Creating chat...');
        execute('INSERT INTO conversations(title,provider_id,system_prompt,max_context,stream_mode,updated_at) VALUES(?,?,?,?,?,?)',
            [txt('New Chat'), num(providerId), txt(defaults.system), num(defaults.context), num(defaults.stream), num(now())], function () {
                query('SELECT id FROM conversations ORDER BY id DESC LIMIT 1', [], ['id'], function (rows) { openConversation(rows[0].id); });
            });
    }
    function saveProvider() {
        if (busy || sending) return;
        var name = trim(el('provider-name').value), url = trim(el('provider-url').value), key = trim(el('provider-key').value);
        var model = trim(el('provider-model').value), protocol = PROTOCOLS[el('provider-protocol').selectedIndex];
        var context = parseInt(el('max-context').value, 10), system = el('system-prompt').value, stream = el('stream-mode').checked ? 1 : 0;
        var params, list, extra;
        if (!name || name.length > 80 || !/^https?:\/\//.test(url) || url.length > 1024 || !model || model.length > 120 || key.length > 512 || !protocol || !(context >= 1 && context <= 24) || system.length > 2048) {
            status('Check name, HTTP(S) URL, model, system prompt and context (1–24).', true); return;
        }
        if (!providerId && providers.length >= 16) { status('Provider limit: 16.', true); return; }
        extra = JSON.stringify({system: system, context: context, stream: stream});
        status('Saving provider...');
        params = [txt(name), txt(protocol), txt(url), txt(key), txt(model), txt(extra), num(now())];
        list = [statement('UPDATE providers SET is_default=0', [])];
        if (providerId) { params.push(num(providerId)); list.push(statement('UPDATE providers SET name=?,protocol=?,base_url=?,api_key=?,model=?,extra_json=?,updated_at=?,is_default=1 WHERE id=?', params)); }
        else list.push(statement('INSERT INTO providers(name,protocol,base_url,api_key,model,extra_json,updated_at,is_default) VALUES(?,?,?,?,?,?,?,1)', params));
        if (active) list.push(statement('UPDATE conversations SET provider_id=' + (providerId ? '?' : '(SELECT id FROM providers ORDER BY id DESC LIMIT 1)') + ',system_prompt=?,max_context=?,stream_mode=? WHERE id=?',
            (providerId ? [num(providerId)] : []).concat([txt(system), num(context), num(stream), num(active.id)])));
        transaction(list, function () {
            defaults = {system: system, context: context, stream: stream};
            if (active) { active.system = system; active.context = context; active.stream = stream; }
            if (!providerId) {
                query('SELECT id FROM providers ORDER BY id DESC LIMIT 1', [], ['id'], function (rows) {
                    providerId = rows[0].id; if (active) active.provider = providerId;
                    loadProviders(function () { status('Provider saved.'); });
                });
            } else { if (active) active.provider = providerId; loadProviders(function () { status('Provider saved.'); }); }
        });
    }
    function responsesOutputText(resp) {
        var out = '', i, j, item, parts;
        if (!resp) return '';
        if (typeof resp.output_text === 'string') return resp.output_text;
        if (Array.isArray(resp.output)) {
            for (i = 0; i < resp.output.length; i++) {
                item = resp.output[i];
                if (!item || !Array.isArray(item.content)) continue;
                parts = item.content;
                for (j = 0; j < parts.length; j++) {
                    if (parts[j] && (parts[j].type === 'output_text' || parts[j].type === 'text') && typeof parts[j].text === 'string') {
                        out += parts[j].text;
                    }
                }
            }
        }
        return out;
    }
    function responseText(protocol, value, streaming) {
        if (value.error) throw new Error(typeof value.error === 'string' ? value.error : value.error.message || 'API error');
        if (protocol === 'openai') {
            var choice = value.choices && value.choices[0], item = choice && (streaming ? choice.delta : choice.message);
            return item ? (item.reasoning_content || '') + (item.content || '') : '';
        }
        if (protocol === 'openai-responses') {
            if (streaming) {
                if (value.type === 'response.failed' || value.type === 'error') {
                    var err = value.error || (value.response && value.response.error);
                    throw new Error(err && err.message ? err.message : 'Responses API error');
                }
                if (value.type === 'response.output_text.delta' && typeof value.delta === 'string') return value.delta;
                if (value.type === 'response.completed' && value.response && job && !job.content) return responsesOutputText(value.response);
                return '';
            }
            return responsesOutputText(value);
        }
        if (protocol === 'anthropic') return streaming ? (value.type === 'content_block_delta' && value.delta ? value.delta.text || '' : '') : (value.content && value.content[0] ? value.content[0].text || '' : '');
        var candidate = value.candidates && value.candidates[0];
        return candidate && candidate.content && candidate.content.parts && candidate.content.parts[0] ? candidate.content.parts[0].text || '' : '';
    }
    function options(p, context, stream) {
        var base = p.url.replace(/\/+$/g, ''), model = active.model || p.model, body, url, headers = [{name: 'Content-Type', value: 'application/json'}], i, contents = [];
        if (p.protocol === 'openai') {
            url = /\/chat\/completions$/.test(base) ? base : base + '/chat/completions';
            if (p.key) headers.push({name: 'Authorization', value: 'Bearer ' + p.key});
            body = {model: model, messages: (active.system ? [{role: 'system', content: active.system}] : []).concat(context), stream: stream};
        } else if (p.protocol === 'openai-responses') {
            url = /\/responses$/.test(base) ? base : base + '/responses';
            if (p.key) headers.push({name: 'Authorization', value: 'Bearer ' + p.key});
            for (i = 0; i < context.length; i++) {
                contents.push({
                    type: 'message',
                    role: context[i].role === 'assistant' ? 'assistant' : 'user',
                    content: [{type: context[i].role === 'assistant' ? 'output_text' : 'input_text', text: context[i].content}]
                });
            }
            body = {model: model, input: contents, stream: stream};
            if (active.system) body.instructions = active.system;
        } else if (p.protocol === 'anthropic') {
            url = /\/messages$/.test(base) ? base : base + '/messages';
            headers.push({name: 'x-api-key', value: p.key}, {name: 'anthropic-version', value: '2023-06-01'});
            body = {model: model, max_tokens: 2048, system: active.system, messages: context, stream: stream};
        } else {
            url = base + '/models/' + encodeURIComponent(model) + ':' + (stream ? 'streamGenerateContent?alt=sse' : 'generateContent');
            headers.push({name: 'x-goog-api-key', value: p.key});
            for (i = 0; i < context.length; i++) contents.push({role: context[i].role === 'assistant' ? 'model' : 'user', parts: [{text: context[i].content}]});
            body = {contents: contents};
            if (active.system) body.systemInstruction = {parts: [{text: active.system}]};
        }
        return {method: 'POST', url: url, headers: headers, body: JSON.stringify(body), timeoutMs: 60000};
    }
    function apiError(body, code) {
        var value;
        try { value = JSON.parse(body); return 'HTTP ' + code + ': ' + (typeof value.error === 'string' ? value.error : value.error && value.error.message || value.message || 'Request rejected'); }
        catch (ignore) { return 'HTTP ' + code + ': Request rejected'; }
    }
    function flush() {
        renderTimer = null;
        if (!job) return;
        var body = el('msg-body-' + job.id);
        if (body) body.textContent = preview(job.content);
    }
    function append(value) {
        if (!job || !value) return;
        /* Bound both stored UTF-8 and its service JSON envelope. */
        var wasEmpty = !job.content;
        var combined = job.content + value;
        if (bytes(combined) > 50 * 1024 || bytes(JSON.stringify(combined)) > 60 * 1024) {
            api.http.cancel(job.token); finish('stopped', 'Reply exceeds the 50 KiB/service limit; partial reply saved.', true); return;
        }
        job.content = combined;
        if (wasEmpty) syncTitle();
        if (renderTimer === null) renderTimer = setTimeout(flush, 150);
    }
    function parseLines(final) {
        var line, end, value;
        while (job && ((end = job.buffer.indexOf('\n')) >= 0 || final && job.buffer.length)) {
            if (end < 0) end = job.buffer.length;
            line = job.buffer.slice(0, end).replace(/\r$/, ''); job.buffer = job.buffer.slice(end + 1);
            if (line.slice(0, 5) !== 'data:') continue;
            value = trim(line.slice(5));
            if (!value) continue;
            if (value === '[DONE]') { job.doneMarker = true; continue; }
            if (!job.doneMarker) append(responseText(job.protocol, JSON.parse(value), true));
        }
        if (job && job.buffer.length > 60 * 1024) throw new Error('SSE line exceeds budget');
    }
    function finish(state, message, error) {
        if (!job || job.finishing) return;
        var finished = job; finished.finishing = true;
        if (renderTimer !== null) { clearTimeout(renderTimer); renderTimer = null; }
        flush();
        execute('UPDATE messages SET content=?,status=? WHERE id=?', [txt(finished.content), txt(state), num(finished.id)], function () {
            execute('UPDATE conversations SET updated_at=? WHERE id=?', [num(now()), num(active.id)], function () {
                job = null; sending = false;
                if (state === 'done') { if (el('prompt-input').value === finished.prompt) el('prompt-input').value = ''; retry = null; }
                else retry = {prompt: finished.prompt, id: finished.userId};
                if (error) toastTitle('[Error]', 3000);
                else syncTitle();
                loadMessages(function () { status(message, error); reveal(); });
            }, function () { job = null; sending = false; syncTitle(); controls(); });
        }, function () { job = null; sending = false; syncTitle(); controls(); });
    }
    function network(p, request) {
        var current = job;
        function fail(message) { if (job !== current || current.finishing) return; api.http.cancel(current.token); finish('error', message, true); }
        try {
            if (Number(active.stream)) {
                current.token = api.http.stream(request, function (event) {
                    if (job !== current || current.finishing) return;
                    try {
                        if (event.type === 'headers') current.httpStatus = event.status;
                        else if (event.type === 'chunk') {
                            if (current.httpStatus < 200 || current.httpStatus >= 300) current.errorBody = (current.errorBody + event.text).slice(0, 8192);
                            else { current.buffer += event.text; parseLines(false); }
                        }
                    } catch (error) { fail('Invalid API stream: ' + String(error)); }
                }, function (ok, result) {
                    if (job !== current || current.finishing) return;
                    try {
                        if (!ok) { finish('error', 'Network failed. Prompt kept for retry.', true); return; }
                        if (current.httpStatus < 200 || current.httpStatus >= 300) { finish('error', apiError(current.errorBody, current.httpStatus), true); return; }
                        parseLines(true);
                        if (job && !current.finishing) finish(current.content ? 'done' : 'error', current.content ? 'Reply saved.' : 'API returned no text.', !current.content);
                    } catch (error) { fail('Invalid API response: ' + String(error)); }
                });
            } else {
                current.token = api.http.request(request, function (ok, result) {
                    if (job !== current || current.finishing) return;
                    try {
                        if (!ok) { finish('error', 'Network failed. Prompt kept for retry.', true); return; }
                        if (result.status < 200 || result.status >= 300) { finish('error', apiError(result.body, result.status), true); return; }
                        append(responseText(p.protocol, JSON.parse(result.body), false));
                        if (job && !current.finishing) finish(current.content ? 'done' : 'error', current.content ? 'Reply saved.' : 'API returned no text.', !current.content);
                    } catch (error) { fail('Invalid API response: ' + String(error)); }
                });
            }
        } catch (error) { fail('Request unavailable or too large. Prompt kept.'); }
    }
    function generate(prompt, userId, regenerate) {
        var p = providerById(active.provider), context = [], request;
        if (!p) { sending = false; controls(); status('This chat needs a provider.', true); return; }
        contextRows(userId, Math.min(48, Number(active.context) * 2), 0, [], function (rows) {
                loadMessageContents(rows, 0, function () {
                    var i; rows.reverse();
                    for (i = 0; i < rows.length; i++) context.push({role: rows[i].role, content: rows[i].content});
                    while (context.length > 1 && context[0].role !== 'user') context.shift();
                    request = options(p, context, Number(active.stream) === 1);
                    while (bytes(request.body) > 160 * 1024 && context.length > 1) { context.shift(); while (context.length > 1 && context[0].role !== 'user') context.shift(); request = options(p, context, Number(active.stream) === 1); }
                    if (bytes(request.body) > 160 * 1024) { sending = false; controls(); status('Context too large; shorten the system prompt/message.', true); return; }
                    var list = [];
                    if (regenerate) list.push(statement('DELETE FROM messages WHERE conversation_id=? AND id>?', [num(active.id), num(userId)]));
                    list.push(statement('INSERT INTO messages(conversation_id,role,content,status,created_at) VALUES(?,\'assistant\',\'\',\'sending\',?)', [num(active.id), num(now())]));
                    transaction(list, function () {
                        query('SELECT id FROM messages WHERE conversation_id=? ORDER BY id DESC LIMIT 1', [num(active.id)], ['id'], function (ids) {
                            job = {id: ids[0].id, userId: userId, prompt: prompt, content: '', protocol: p.protocol, buffer: '', errorBody: '', httpStatus: 0, token: null, finishing: false, doneMarker: false};
                            msgPage = 0; syncTitle();
                            loadMessages(function () { status('Sending...'); reveal(); network(p, request); }, preparationFailed);
                        }, preparationFailed);
                    }, preparationFailed);
                }, preparationFailed);
            });
    }
    /* Native SQL returns at most 16 rows per request. Fetch context metadata in
     * bounded pages, and message bodies individually (each may be 50 KiB). */
    function contextRows(userId, remaining, offset, collected, done) {
        var count = Math.min(12, remaining);
        query('SELECT id,role,status FROM messages WHERE conversation_id=? AND id<=? AND (role=\'user\' OR (role=\'assistant\' AND status=\'done\')) ORDER BY id DESC LIMIT ? OFFSET ?',
            [num(active.id), num(userId), num(count), num(offset)], ['id', 'role', 'status'], function (rows) {
                collected = collected.concat(rows);
                if (rows.length === count && remaining > count) contextRows(userId, remaining - count, offset + count, collected, done);
                else done(collected);
            }, preparationFailed);
    }
    function preparationFailed() { sending = false; job = null; syncTitle(); controls(); }
    function autoTitle(prompt) {
        var clean = trim(prompt).replace(/\s+/g, ' ');
        if (!clean) return 'New Chat';
        return clean.length > 24 ? clean.slice(0, 24) : clean;
    }
    function sendToActive(prompt) {
        if (retry && retry.prompt === prompt) { generate(prompt, retry.id, true); return; }
        execute('INSERT INTO messages(conversation_id,role,content,created_at) VALUES(?,\'user\',?,?)', [num(active.id), txt(prompt), num(now())], function () {
            query('SELECT id FROM messages WHERE conversation_id=? ORDER BY id DESC LIMIT 1', [num(active.id)], ['id'], function (ids) { generate(prompt, ids[0].id, false); }, preparationFailed);
        }, preparationFailed);
    }
    function send() {
        if (busy || sending) return;
        var prompt, title;
        try { prompt = el('prompt-input').value; }
        catch (error) { status('Composer exceeds the native text-read budget (64 KiB). Shorten the prompt; saved replies were kept.', true); return; }
        if (!trim(prompt)) { status('Enter a message.', true); return; }
        try {
            if (bytes(prompt) > 50 * 1024 || bytes(JSON.stringify(prompt)) > 60 * 1024) { status('Message exceeds 50 KiB or service envelope limit.', true); return; }
        } catch (error) { status('Message contains invalid Unicode.', true); return; }
        if (!active) {
            if (!providerId) { status('Save a provider first.', true); view('settings'); return; }
            sending = true; controls(); syncTitle(); status('Creating chat...');
            title = autoTitle(prompt);
            execute('INSERT INTO conversations(title,provider_id,system_prompt,max_context,stream_mode,updated_at) VALUES(?,?,?,?,?,?)',
                [txt(title), num(providerId), txt(defaults.system), num(defaults.context), num(defaults.stream), num(now())], function () {
                    query('SELECT id,title,provider_id,model_override,system_prompt,max_context,stream_mode FROM conversations ORDER BY id DESC LIMIT 1', [],
                        ['id', 'title', 'provider', 'model', 'system', 'context', 'stream'], function (rows) {
                            if (!rows.length) { preparationFailed(); return; }
                            active = rows[0]; retry = null; msgPage = 0; clearArmed = false;
                            el('conv-title').value = active.title; el('chat-heading').textContent = active.title;
                            syncTitle();
                            sendToActive(prompt);
                        }, preparationFailed);
                }, preparationFailed);
            return;
        }
        sending = true; controls(); syncTitle(); status('Preparing...');
        sendToActive(prompt);
    }
    function bind(id, fn) { actions[id] = fn; el(id).addEventListener('click', function () {
        try { fn(); } catch (error) { status('Action failed (' + id + '): ' + String(error), true); }
    }); }
    bind('nav-chats', function () { view('chats'); if (!busy && !sending) loadConversations(); });
    bind('nav-chat', function () { view('chat'); });
    bind('nav-settings', function () { view('settings'); if (!busy && !sending) fillProvider(); });
    bind('conv-new-btn', createConversation);
    bind('conv-search-btn', function () { if (busy || sending) return; filter = el('conv-search').value.slice(0, 80); convPage = 0; deleteId = null; loadConversations(); });
    bind('conv-reset-btn', function () { if (busy || sending) return; el('conv-search').value = ''; filter = ''; convPage = 0; deleteId = null; loadConversations(); });
    bind('conv-prev-btn', function () { if (!busy && !sending && convPage) { convPage--; deleteId = null; loadConversations(); } });
    bind('conv-next-btn', function () { if (!busy && !sending && convRows.length === 8) { convPage++; deleteId = null; loadConversations(); } });
    el('conv-list').addEventListener('click', function (event) {
        if (busy || sending) return;
        var match = /^(conv-open-|conv-pin-|conv-delete-)([0-9]+)$/.exec(event.target && event.target.id), i, row = null;
        if (!match) return;
        for (i = 0; i < convRows.length; i++) if (convRows[i].id === match[2]) row = convRows[i];
        if (!row) return;
        if (match[1] === 'conv-open-') { deleteId = null; openConversation(row.id); }
        else if (match[1] === 'conv-pin-') { deleteId = null; execute('UPDATE conversations SET pinned=? WHERE id=?', [num(Number(row.pinned) ? 0 : 1), num(row.id)], function () { convPage = 0; loadConversations(); }); }
        else if (deleteId !== row.id) { deleteId = row.id; el('conv-delete-' + row.id).textContent = 'Confirm delete'; status('Click Confirm delete again to delete this chat and all messages.'); }
        else transaction([statement('DELETE FROM messages WHERE conversation_id=?', [num(row.id)]), statement('DELETE FROM conversations WHERE id=?', [num(row.id)])], function () {
            if (active && active.id === row.id) { active = null; retry = null; messages = []; el('conv-title').value = ''; el('chat-heading').textContent = 'New Chat 新对话（直接输入消息点发送即可开始）'; syncTitle(); renderMessages(); }
            deleteId = null; convPage = 0; loadConversations(function () { status('Chat deleted.'); });
        });
    });
    bind('title-save-btn', function () {
        if (busy || sending || !active) return;
        var title = trim(el('conv-title').value);
        if (!title || title.length > 80) { status('Title must have 1–80 characters.', true); return; }
        execute('UPDATE conversations SET title=?,updated_at=? WHERE id=?', [txt(title), num(now()), num(active.id)], function () { active.title = title; el('chat-heading').textContent = title; syncTitle(); status('Title saved.'); });
    });
    bind('history-clear-btn', function () {
        if (busy || sending || !active) return;
        if (!clearArmed) { clearArmed = true; el('history-clear-btn').textContent = 'Confirm clear'; status('Click Confirm clear again to erase this history.'); return; }
        transaction([statement('DELETE FROM messages WHERE conversation_id=?', [num(active.id)]), statement('UPDATE conversations SET updated_at=? WHERE id=?', [num(now()), num(active.id)])], function () {
            clearArmed = false; retry = null; msgPage = 0; el('history-clear-btn').textContent = 'Clear'; loadMessages(function () { status('History cleared.'); });
        });
    });
    bind('msg-older-btn', function () { if (!busy && !sending && messages.length === 12) { msgPage++; loadMessages(); } });
    bind('msg-newer-btn', function () { if (!busy && !sending && msgPage) { msgPage--; loadMessages(); } });
    el('msg-list').addEventListener('click', function (event) {
        var node = event.target, match = null, i, content = null;
        while (node && node.id !== 'msg-list') {
            match = /^msg-(?:card|role|body)-([0-9]+)$/.exec(node.id || '');
            if (match) break;
            node = node.parentElement;
        }
        if (!match) return;
        for (i = 0; i < messages.length; i++) if (messages[i].id === match[1]) content = job && job.id === match[1] ? job.content : messages[i].content;
        if (content === null) return;
        try {
            api.clipboard.writeText(content, function (ok) {
                if (ok) toastTitle('[Copied 已复制]', 2200);
                else toastTitle('[Copy Failed]', 2200);
                status(ok ? 'Copied.' : 'Copy failed: clipboard unavailable.', !ok);
            });
        } catch (error) {
            toastTitle('[Copy Failed]', 2200);
            status('Copy failed: clipboard unavailable or text too large.', true);
        }
    });
    bind('send-btn', send);
    bind('stop-btn', function () { if (!sending || busy || !job || job.finishing) return; api.http.cancel(job.token); finish('stopped', 'Stopped. Partial reply saved.'); });
    bind('regenerate-btn', function () {
        if (busy || sending || !active) return;
        query('SELECT id,content FROM messages WHERE conversation_id=? AND role=\'user\' ORDER BY id DESC LIMIT 1', [num(active.id)], ['id', 'content'], function (rows) {
            if (!rows.length) { status('Send a message first.'); return; }
            sending = true; controls(); syncTitle(); status('Preparing...'); generate(rows[0].content, rows[0].id, true);
        });
    });
    el('provider-select').addEventListener('change', function () { if (busy || sending) return; var index = el('provider-select').selectedIndex; providerId = providers[index] ? providers[index].id : null; fillProvider(); });
    el('provider-protocol').addEventListener('change', function () {
        if (busy || sending) return;
        var presets = [
            {url: 'https://api.openai.com/v1', model: 'gpt-4o-mini'},
            {url: 'https://api.anthropic.com/v1', model: 'claude-3-5-sonnet-latest'},
            {url: 'https://generativelanguage.googleapis.com/v1beta', model: 'gemini-2.5-flash'},
            {url: 'https://api.openai.com/v1', model: 'gpt-4.1-mini'}
        ];
        var preset = presets[el('provider-protocol').selectedIndex];
        var curUrl = trim(el('provider-url').value), curModel = trim(el('provider-model').value);
        if (!preset) return;
        if (!curUrl || curUrl === presets[0].url || curUrl === presets[1].url || curUrl === presets[2].url || curUrl === presets[3].url) el('provider-url').value = preset.url;
        if (!curModel || curModel === presets[0].model || curModel === presets[1].model || curModel === presets[2].model || curModel === presets[3].model) el('provider-model').value = preset.model;
    });
    bind('provider-new-btn', function () { if (!busy && !sending) { providerId = null; fillProvider(); status('Enter a new provider, then Save.'); } });
    bind('provider-save-btn', saveProvider);
    bind('provider-delete-btn', function () {
        if (busy || sending || !providerId) return;
        if (!providerDeleteArmed) { providerDeleteArmed = true; el('provider-delete-btn').textContent = 'Confirm delete'; status('Click again. Providers used by chats cannot be deleted.'); return; }
        query('SELECT id FROM conversations WHERE provider_id=? LIMIT 1', [num(providerId)], ['id'], function (rows) {
            if (rows.length) { status('Provider is used by a chat. Delete or change that chat first.', true); return; }
            execute('DELETE FROM providers WHERE id=?', [num(providerId)], function () { providerId = null; loadProviders(function () { status('Provider deleted.'); }); });
        });
    });
    if (!api || api.apiVersion < 2 || !api.db || !api.http || !api.clipboard) { busy = true; controls(); status('PXI v2+ SQL, HTTP and clipboard permissions are required.', true); return; }
    if (api.ui) api.ui.onCommand(function (cmd) {
        var targets = {'new-chat': 'conv-new-btn', 'left-new-chat': 'conv-new-btn',
            'view-chats': 'nav-chats', 'left-view-chats': 'nav-chats', 'view-chat': 'nav-chat',
            'view-settings': 'nav-settings', regenerate: 'regenerate-btn', clear: 'history-clear-btn'};
        if (targets[cmd.id]) {
            try { actions[targets[cmd.id]](); }
            catch (error) { status('Menu action failed: ' + String(error), true); }
        }
    });
    /* A normal restart cannot resume an old network worker. Preserve any data. */
    execute('UPDATE messages SET status=\'stopped\' WHERE status=\'sending\'', [], function () {
        loadProviders(function () { loadConversations(function () { status('Ready. Create or open a chat.'); }); });
    });
}());
