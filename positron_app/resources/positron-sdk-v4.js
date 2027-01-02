/* Installed only by the native, capability-authorized page binding. */
(function (global) {
    'use strict';
    var grants = global.__positronGranted;
    delete global.__positronGranted;
    var services = global.PositronServices;
    if (!grants || global.Positron) { throw new Error('Positron SDK unavailable'); }
    function callback(cb) {
        if (typeof cb !== 'function') { throw new TypeError('A callback(ok, result) is required'); }
        return cb;
    }
    function statement(method, sql, params, cb) {
        if (typeof sql !== 'string' || !Array.isArray(params)) {
            throw new TypeError('SQL string and typed parameter array required');
        }
        return services.request('storage.sql', {version: 1, method: method, sql: sql, params: params}, callback(cb));
    }
    function httpOptions(options) {
        if (!options || typeof options !== 'object') { throw new TypeError('HTTP options required'); }
        var request = {version: 1, method: options.method || 'GET', url: options.url};
        if (options.headers !== undefined) { request.headers = options.headers; }
        if (options.body !== undefined) { request.body = options.body; }
        if (options.timeoutMs !== undefined) { request.timeoutMs = options.timeoutMs; }
        return request;
    }
    var api = {apiVersion: 4};
    if (grants.sql) {
        api.db = Object.freeze({
            query: function (sql, params, cb) { return statement('query', sql, params, cb); },
            execute: function (sql, params, cb) { return statement('execute', sql, params, cb); },
            transaction: function (statements, cb) {
                if (!Array.isArray(statements)) { throw new TypeError('A typed statement array is required'); }
                return services.request('storage.sql', {version: 1, method: 'transaction', statements: statements}, callback(cb));
            }
        });
    }
    if (grants.http) {
        api.http = Object.freeze({
            request: function (options, cb) { return services.request('http.request', httpOptions(options), callback(cb)); },
            stream: function (options, onEvent, onDone) {
                callback(onEvent);
                return services.request('http.stream', httpOptions(options), callback(onDone), onEvent);
            },
            cancel: function (token) { return services.cancel(token); }
        });
    }
    if (grants.clipboard) {
        api.clipboard = Object.freeze({writeText: function (text, cb) {
            if (typeof text !== 'string') { throw new TypeError('Clipboard text required'); }
            return services.request('clipboard.write', {version: 1, text: text}, callback(cb));
        }});
    }
    if (grants.softkeys) {
        var commandHandler = null, listening = false;
        api.ui = Object.freeze({
            setSoftkeys: function (config, cb) {
                if (!config || typeof config !== 'object') { throw new TypeError('Softkey config required'); }
                return services.request('ui.softkeys', {op: 'set', left: config.left, right: config.right}, callback(cb));
            },
            onCommand: function (fn) {
                commandHandler = callback(fn);
                if (!listening) {
                    listening = true;
                    try {
                        services.request('ui.softkeys', {op: 'listen'}, function () { listening = false; }, function (event) {
                            if (event.type === 'command' && commandHandler) { commandHandler({id: event.id}); }
                        });
                    } catch (error) { listening = false; throw error; }
                }
            }
        });
    }
    if (grants.media) {
        var mediaHandler = null, mediaListening = false;
        api.media = Object.freeze({
            open: function (source, opts, cb) {
                if (typeof opts === 'function') { cb = opts; opts = {}; }
                if (typeof source !== 'string') { throw new TypeError('Media source string required'); }
                var req = {op: 'open', source: source};
                if (opts && typeof opts === 'object') {
                    if (opts.loop !== undefined) { req.loop = !!opts.loop; }
                    if (opts.volume !== undefined) { req.volume = Number(opts.volume); }
                }
                return services.request('media.playback', req, callback(cb));
            },
            play: function (handle, cb) { return services.request('media.playback', {op: 'play', handle: handle}, callback(cb)); },
            pause: function (handle, cb) { return services.request('media.playback', {op: 'pause', handle: handle}, callback(cb)); },
            stop: function (handle, cb) { return services.request('media.playback', {op: 'stop', handle: handle}, callback(cb)); },
            seek: function (handle, positionMs, cb) {
                return services.request('media.playback', {op: 'seek', handle: handle, positionMs: Number(positionMs)}, callback(cb));
            },
            setVolume: function (handle, opts, cb) {
                var req = {op: 'setVolume', handle: handle};
                if (typeof opts === 'number') { req.volume = opts; }
                else if (opts && typeof opts === 'object') {
                    if (opts.volume !== undefined) { req.volume = Number(opts.volume); }
                    if (opts.muted !== undefined) { req.muted = !!opts.muted; }
                }
                return services.request('media.playback', req, callback(cb));
            },
            close: function (handle, cb) { return services.request('media.playback', {op: 'close', handle: handle}, callback(cb)); },
            onEvent: function (fn) {
                mediaHandler = callback(fn);
                if (!mediaListening) {
                    mediaListening = true;
                    try {
                        services.request('media.playback', {op: 'listen'}, function () { mediaListening = false; }, function (ev) {
                            if (mediaHandler) { mediaHandler(ev); }
                        });
                    } catch (error) { mediaListening = false; throw error; }
                }
            }
        });
    }
    Object.defineProperty(global, 'Positron', {value: Object.freeze(api), writable: false, configurable: false});
}(window));
