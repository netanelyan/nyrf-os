/* The browser's objects for a page's scripts, run in each page's realm
 * before the page's own (kernel/web/dom.c reads it from here).
 *
 * dom.c gives the tree - Node, Element, document, their properties and
 * queries, style and dataset - and a few natives on __nyrf: timers by
 * number, requests by number, navigation, storage files, the window's
 * size and scroll. This builds what pages expect on top: events and their
 * dispatch (capture, target, bubble; on... attributes and properties), the
 * browser's own actions for a click or a key (follow a link, submit a
 * form, toggle a box) once the page's handlers have had their say, timers
 * and animation frames, fetch and XMLHttpRequest, location and history,
 * localStorage, cookies, URL, and the smaller things scripts look for.
 *
 * dom.c calls back through __nyrf.onInput (the desktop's input and the
 * page's life: DOMContentLoaded, load), onTimer, onHttp and onTurn (after
 * every turn: storage saved). Everything here runs on the page's script
 * task, one turn at a time, so none of it needs a lock. */

(function (N) {
    'use strict';
    const G = globalThis;
    const doc = document;
    const NodeP = Node.prototype, ElP = Element.prototype, DocP = Document.prototype, TextP = CharacterData.prototype;
    const hasOwn = (o, k) => Object.prototype.hasOwnProperty.call(o, k);
    const hide = (o, k, v) => Object.defineProperty(o, k, { value: v, writable: true, configurable: true, enumerable: false });
    const getter = (o, k, get, set) => Object.defineProperty(o, k, { get, set, configurable: true, enumerable: false });
    const ctor = (name, proto) => {
        const f = { [name]: function () { throw new TypeError('Illegal constructor'); } }[name];
        f.prototype = proto;
        hide(G, name, f);
        return f;
    };
    const isNode = (v) => v instanceof Node;
    const lower = (s) => String(s).toLowerCase();

    /* -- errors -------------------------------------------------------------------------------------------- */

    class DOMException extends Error {
        constructor(message, name) {
            super(message === undefined ? '' : String(message));
            hide(this, 'name', name === undefined ? 'Error' : String(name));
        }
        get code() {
            const codes = { IndexSizeError: 1, HierarchyRequestError: 3, WrongDocumentError: 4, InvalidCharacterError: 5,
                            NotFoundError: 8, NotSupportedError: 9, InvalidStateError: 11, SyntaxError: 12,
                            InvalidModificationError: 13, NamespaceError: 14, InvalidAccessError: 15,
                            SecurityError: 18, NetworkError: 19, AbortError: 20, QuotaExceededError: 22, TimeoutError: 23,
                            DataCloneError: 25 };
            return codes[this.name] || 0;
        }
    }
    hide(G, 'DOMException', DOMException);

    function reportError(e) {
        const h = G.onerror;
        if (typeof h === 'function') {
            try {
                const msg = 'Uncaught ' + (e && e.name ? e.name + ': ' + e.message : String(e));
                if (h.call(G, msg, '', 0, 0, e) === true) {
                    return;
                }
            } catch (x) { /* onerror's own error: the first is the one reported */ }
        }
        console.error('Uncaught', e);
    }
    hide(G, 'reportError', reportError);

    /* -- events ------------------------------------------------------------------------------------------- */

    const LISTENERS = Symbol('listeners'), HANDLERS = Symbol('handlers'), ATTR_FN = Symbol('attribute handlers');

    function listenerOptions(opts) {
        if (typeof opts === 'boolean') {
            return { capture: opts, once: false, passive: false, signal: null };
        }
        opts = opts || {};
        return { capture: !!opts.capture, once: !!opts.once, passive: !!opts.passive, signal: opts.signal || null };
    }

    /* Called bare - addEventListener('load', f) in strict code - they are the window's, as in a browser. */
    function addEventListener(type, fn, opts) {
        if (this == null) {
            return addEventListener.call(G, type, fn, opts);
        }
        if (fn == null) {
            return;
        }
        const o = listenerOptions(opts);
        if (o.signal && o.signal.aborted) {
            return;
        }
        type = String(type);
        let all = this[LISTENERS];
        if (!all) {
            all = Object.create(null);
            hide(this, LISTENERS, all);
        }
        const list = all[type] || (all[type] = []);
        if (list.some((l) => l.fn === fn && l.capture === o.capture)) {
            return;
        }
        const l = { fn, capture: o.capture, once: o.once, passive: o.passive, removed: false };
        list.push(l);
        if (o.signal) {
            o.signal.addEventListener('abort', () => this.removeEventListener(type, fn, o));
        }
    }

    function removeEventListener(type, fn, opts) {
        if (this == null) {
            return removeEventListener.call(G, type, fn, opts);
        }
        const all = this[LISTENERS];
        const list = all && all[String(type)];
        if (!list) {
            return;
        }
        const capture = listenerOptions(opts).capture;
        const i = list.findIndex((l) => l.fn === fn && l.capture === capture);
        if (i >= 0) {
            list[i].removed = true;
            list.splice(i, 1);
        }
    }

    /* The page's own on...="" text, made a function the first time it is wanted. */
    function attrHandler(el, type) {
        if (typeof el.getAttribute !== 'function') {
            return null;
        }
        const src = el.getAttribute('on' + type);
        if (src == null) {
            return null;
        }
        let cache = el[ATTR_FN];
        if (!cache) {
            cache = Object.create(null);
            hide(el, ATTR_FN, cache);
        }
        const had = cache[type];
        if (had && had.src === src) {
            return had.fn;
        }
        let fn = null;
        try {
            fn = new Function('event', src);
        } catch (e) {
            reportError(e);
        }
        cache[type] = { src, fn };
        return fn;
    }

    /* What the window answers for on<type> on the body, as browsers do. */
    const BODY_TO_WINDOW = new Set(['load', 'unload', 'beforeunload', 'hashchange', 'popstate', 'resize', 'message',
                                    'storage', 'online', 'offline', 'pageshow', 'pagehide', 'error', 'focus', 'blur']);

    function handlerOf(t, type) {
        if (t === G) {
            let h = G['on' + type];
            if (typeof h !== 'function' && BODY_TO_WINDOW.has(type) && doc.body) {
                h = attrHandler(doc.body, type);
            }
            return typeof h === 'function' ? h : null;
        }
        if (isNode(t)) {
            const hs = t[HANDLERS];
            if (hs && type in hs) {
                return hs[type];
            }
            if (t === doc.body && BODY_TO_WINDOW.has(type)) {
                return null; /* the window's */
            }
            return attrHandler(t, type);
        }
        const h = t['on' + type];
        return typeof h === 'function' ? h : null;
    }

    function invoke(t, ev, fn) {
        try {
            if (typeof fn === 'function') {
                return fn.call(t, ev);
            }
            if (fn && typeof fn.handleEvent === 'function') {
                return fn.handleEvent(ev);
            }
        } catch (e) {
            reportError(e);
        }
        return undefined;
    }

    function fire(t, ev, phase) {
        ev.currentTarget = t;
        ev.eventPhase = phase;
        if (phase !== 1) {
            const h = handlerOf(t, ev.type);
            if (h) {
                const r = invoke(t, ev, h);
                if (r === false && ev.type !== 'mouseover' && ev.type !== 'error') {
                    ev.preventDefault();
                }
                if (ev._stop === 2) {
                    return;
                }
            }
        }
        const all = t[LISTENERS];
        const list = all && all[ev.type];
        if (!list || list.length === 0) {
            return;
        }
        for (const l of list.slice()) {
            if (l.removed || (phase === 1 && !l.capture) || (phase === 3 && l.capture)) {
                continue;
            }
            if (l.once) {
                removeEventListener.call(t, ev.type, l.fn, { capture: l.capture });
            }
            ev._passive = l.passive;
            invoke(t, ev, l.fn);
            ev._passive = false;
            if (ev._stop === 2) {
                return;
            }
        }
    }

    function eventPath(target) {
        const p = [target];
        if (!isNode(target)) {
            return p;
        }
        for (let n = target.parentNode; n; n = n.parentNode) {
            p.push(n);
            if (n === doc) {
                p.push(G);
                break;
            }
        }
        return p;
    }

    function dispatch(target, ev) {
        if (!(ev instanceof Event)) {
            throw new TypeError("Failed to execute 'dispatchEvent': parameter 1 is not of type 'Event'.");
        }
        ev.target = target;
        const path = eventPath(target);
        hide(ev, '_path', path);
        ev._stop = 0;
        for (let i = path.length - 1; i > 0 && !ev._stop; i--) {
            fire(path[i], ev, 1);
        }
        if (!ev._stop) {
            fire(target, ev, 2);
        }
        if (ev.bubbles) {
            for (let i = 1; i < path.length && !ev._stop; i++) {
                fire(path[i], ev, 3);
            }
        }
        ev.currentTarget = null;
        ev.eventPhase = 0;
        return !ev.defaultPrevented;
    }

    function dispatchEvent(ev) {
        return dispatch(this == null ? G : this, ev);
    }

    class EventTarget {
    }
    for (const [k, f] of [['addEventListener', addEventListener], ['removeEventListener', removeEventListener],
                          ['dispatchEvent', dispatchEvent]]) {
        hide(EventTarget.prototype, k, f);
        hide(G, k, f);
    }
    hide(G, 'EventTarget', EventTarget);
    Object.setPrototypeOf(NodeP, EventTarget.prototype);

    class Event {
        constructor(type, init) {
            if (arguments.length === 0) {
                throw new TypeError("Failed to construct 'Event': 1 argument required, but only 0 present.");
            }
            init = init || {};
            this.type = String(type);
            this.bubbles = !!init.bubbles;
            this.cancelable = !!init.cancelable;
            this.composed = !!init.composed;
            this.defaultPrevented = false;
            this.target = null;
            this.currentTarget = null;
            this.eventPhase = 0;
            this.timeStamp = performance.now();
            this.isTrusted = false;
            hide(this, '_stop', 0);
            hide(this, '_passive', false);
        }
        preventDefault() {
            if (this.cancelable && !this._passive) {
                this.defaultPrevented = true;
            }
        }
        stopPropagation() {
            if (this._stop < 1) {
                this._stop = 1;
            }
        }
        stopImmediatePropagation() {
            this._stop = 2;
        }
        composedPath() {
            return this._path ? this._path.slice() : [];
        }
        get srcElement() {
            return this.target;
        }
        get returnValue() {
            return !this.defaultPrevented;
        }
        set returnValue(v) {
            if (!v) {
                this.preventDefault();
            }
        }
        get cancelBubble() {
            return this._stop > 0;
        }
        set cancelBubble(v) {
            if (v) {
                this.stopPropagation();
            }
        }
        initEvent(type, bubbles, cancelable) {
            this.type = String(type);
            this.bubbles = !!bubbles;
            this.cancelable = !!cancelable;
        }
    }
    Object.assign(Event, { NONE: 0, CAPTURING_PHASE: 1, AT_TARGET: 2, BUBBLING_PHASE: 3 });

    const fields = (names) => function (init) {
        for (const k in names) {
            this[k] = init && init[k] !== undefined ? init[k] : names[k];
        }
    };
    function eventClass(name, parent, defaults) {
        const set = fields(defaults);
        const C = { [name]: class extends parent {
            constructor(type, init) {
                super(type, init);
                set.call(this, init);
            }
        } }[name];
        hide(G, name, C);
        return C;
    }
    hide(G, 'Event', Event);
    const UIEvent = eventClass('UIEvent', Event, { view: null, detail: 0, which: 0 });
    const mouse = { screenX: 0, screenY: 0, clientX: 0, clientY: 0, pageX: 0, pageY: 0, offsetX: 0, offsetY: 0,
                    ctrlKey: false, shiftKey: false, altKey: false, metaKey: false, button: 0, buttons: 0,
                    relatedTarget: null, movementX: 0, movementY: 0 };
    const MouseEvent = eventClass('MouseEvent', UIEvent, mouse);
    MouseEvent.prototype.getModifierState = function (k) {
        return { Control: this.ctrlKey, Shift: this.shiftKey, Alt: this.altKey, Meta: this.metaKey }[k] || false;
    };
    Object.defineProperty(MouseEvent.prototype, 'x', { get() { return this.clientX; } });
    Object.defineProperty(MouseEvent.prototype, 'y', { get() { return this.clientY; } });
    const PointerEvent = eventClass('PointerEvent', MouseEvent, { pointerId: 1, pointerType: 'mouse', isPrimary: true,
                                                                   width: 1, height: 1, pressure: 0 });
    eventClass('WheelEvent', MouseEvent, { deltaX: 0, deltaY: 0, deltaZ: 0, deltaMode: 0 });
    const KeyboardEvent = eventClass('KeyboardEvent', UIEvent, { key: '', code: '', location: 0, ctrlKey: false,
                                                                 shiftKey: false, altKey: false, metaKey: false,
                                                                 repeat: false, isComposing: false, charCode: 0,
                                                                 keyCode: 0 });
    KeyboardEvent.prototype.getModifierState = MouseEvent.prototype.getModifierState;
    const FocusEvent = eventClass('FocusEvent', UIEvent, { relatedTarget: null });
    const InputEvent = eventClass('InputEvent', UIEvent, { data: null, inputType: '', isComposing: false });
    const CustomEvent = eventClass('CustomEvent', Event, { detail: null });
    CustomEvent.prototype.initCustomEvent = function (type, bubbles, cancelable, detail) {
        this.initEvent(type, bubbles, cancelable);
        this.detail = detail;
    };
    const SubmitEvent = eventClass('SubmitEvent', Event, { submitter: null });
    const HashChangeEvent = eventClass('HashChangeEvent', Event, { oldURL: '', newURL: '' });
    const PopStateEvent = eventClass('PopStateEvent', Event, { state: null });
    const ProgressEvent = eventClass('ProgressEvent', Event, { lengthComputable: false, loaded: 0, total: 0 });
    eventClass('ErrorEvent', Event, { message: '', filename: '', lineno: 0, colno: 0, error: null });
    const MessageEvent = eventClass('MessageEvent', Event, { data: null, origin: '', lastEventId: '', source: null,
                                                             ports: [] });
    eventClass('PageTransitionEvent', Event, { persisted: false });
    eventClass('AnimationEvent', Event, { animationName: '', elapsedTime: 0, pseudoElement: '' });
    eventClass('TransitionEvent', Event, { propertyName: '', elapsedTime: 0, pseudoElement: '' });
    eventClass('StorageEvent', Event, { key: null, oldValue: null, newValue: null, url: '', storageArea: null });

    /* A trusted event: as the browser sends it, not as a script made it. */
    function send(target, ev) {
        ev.isTrusted = true;
        return dispatch(target, ev);
    }

    /* on... properties: for elements, the document and (by plain properties of the global) the window. */
    const ON = ['abort', 'animationend', 'animationstart', 'beforeinput', 'beforeunload', 'blur', 'cancel', 'canplay',
                'change', 'click', 'close', 'contextmenu', 'copy', 'cut', 'dblclick', 'drag', 'dragend', 'dragenter',
                'dragleave', 'dragover', 'dragstart', 'drop', 'ended', 'error', 'focus', 'focusin', 'focusout',
                'hashchange', 'input', 'invalid', 'keydown', 'keypress', 'keyup', 'load', 'loadeddata', 'loadend',
                'loadstart', 'message', 'mousedown', 'mouseenter', 'mouseleave', 'mousemove', 'mouseout', 'mouseover',
                'mouseup', 'offline', 'online', 'pagehide', 'pageshow', 'paste', 'pause', 'play', 'playing',
                'pointercancel', 'pointerdown', 'pointerenter', 'pointerleave', 'pointermove', 'pointerout',
                'pointerover', 'pointerup', 'popstate', 'progress', 'readystatechange', 'reset', 'resize', 'scroll',
                'select', 'selectionchange', 'storage', 'submit', 'timeupdate', 'toggle', 'touchcancel', 'touchend',
                'touchmove', 'touchstart', 'transitionend', 'unload', 'visibilitychange', 'wheel'];
    for (const type of ON) {
        getter(NodeP, 'on' + type, function () {
            const hs = this[HANDLERS];
            if (hs && type in hs) {
                return hs[type];
            }
            return attrHandler(this, type);
        }, function (fn) {
            let hs = this[HANDLERS];
            if (!hs) {
                hs = Object.create(null);
                hide(this, HANDLERS, hs);
            }
            hs[type] = typeof fn === 'function' || (fn && typeof fn === 'object') ? fn : null;
        });
        if (!hasOwn(G, 'on' + type)) {
            G['on' + type] = null;
        }
    }

    /* -- time ---------------------------------------------------------------------------------------------- */

    const t0 = N.now(), wall0 = Date.now();
    const performance = {
        now: () => N.now() - t0,
        timeOrigin: wall0,
        timing: { navigationStart: wall0, domContentLoadedEventEnd: 0, loadEventEnd: 0 },
        navigation: { type: 0, redirectCount: 0 },
        mark() {},
        measure() {},
        clearMarks() {},
        clearMeasures() {},
        getEntries: () => [],
        getEntriesByType: () => [],
        getEntriesByName: () => [],
        toJSON() {
            return { timeOrigin: wall0 };
        },
    };
    hide(G, 'performance', performance);

    const timers = new Map(), byNative = new Map();
    let nextTimer = 1;

    function arm(id, t) {
        const nid = N.timer(t.ms);
        t.native = nid;
        byNative.set(nid, id);
    }

    function addTimer(fn, ms, args, repeat) {
        const id = nextTimer++;
        ms = Number(ms) || 0;
        const t = { fn, args, ms: Math.max(repeat ? 4 : 0, ms), repeat, native: 0 };
        timers.set(id, t);
        arm(id, t);
        return id;
    }

    function clearTimer(id) {
        const t = timers.get(id);
        if (t) {
            N.clearTimer(t.native);
            byNative.delete(t.native);
            timers.delete(id);
        }
    }

    hide(G, 'setTimeout', function setTimeout(fn, ms, ...args) {
        return addTimer(fn, ms, args, false);
    });
    hide(G, 'setInterval', function setInterval(fn, ms, ...args) {
        return addTimer(fn, ms, args, true);
    });
    hide(G, 'clearTimeout', function clearTimeout(id) {
        clearTimer(id);
    });
    hide(G, 'clearInterval', function clearInterval(id) {
        clearTimer(id);
    });

    N.onTimer = function (nid) {
        const id = byNative.get(nid);
        if (id === undefined) {
            return;
        }
        byNative.delete(nid);
        const t = timers.get(id);
        if (!t) {
            return;
        }
        if (t.repeat) {
            arm(id, t);
        } else {
            timers.delete(id);
        }
        try {
            if (typeof t.fn === 'function') {
                t.fn.apply(G, t.args);
            } else {
                (0, eval)(String(t.fn));
            }
        } catch (e) {
            reportError(e);
        }
    };

    /* Animation frames: every 16 ms while anyone wants one, all at once. */
    let frameQueue = new Map(), nextFrame = 1, frameTimer = 0;
    function runFrame() {
        frameTimer = 0;
        const q = frameQueue;
        frameQueue = new Map();
        const ts = performance.now();
        for (const cb of q.values()) {
            try {
                cb(ts);
            } catch (e) {
                reportError(e);
            }
        }
    }
    hide(G, 'requestAnimationFrame', function requestAnimationFrame(cb) {
        const id = nextFrame++;
        frameQueue.set(id, cb);
        if (!frameTimer) {
            frameTimer = G.setTimeout(runFrame, 16);
        }
        return id;
    });
    hide(G, 'cancelAnimationFrame', function cancelAnimationFrame(id) {
        frameQueue.delete(id);
    });
    hide(G, 'requestIdleCallback', function requestIdleCallback(cb, opts) {
        const start = performance.now();
        return G.setTimeout(() => cb({ didTimeout: false, timeRemaining: () => Math.max(0, 15 - (performance.now() - start)) }),
                            opts && opts.timeout ? Math.min(opts.timeout, 30) : 30);
    });
    hide(G, 'cancelIdleCallback', function cancelIdleCallback(id) {
        clearTimer(id);
    });

    /* -- URLs ----------------------------------------------------------------------------------------------- */

    const SPECIAL = { 'http:': '80', 'https:': '443', 'ws:': '80', 'wss:': '443', 'ftp:': '21', 'file:': '' };

    /* Percent-encoded as a URL keeps it: spaces, quotes, angle brackets, what is not ASCII, and keep's own. */
    function encodeSet(s, keep) {
        let out = '';
        for (const ch of s) {
            const c = ch.codePointAt(0);
            if (c > 0x20 && c < 0x7F) {
                out += keep.includes(ch) || ch === '"' || ch === '<' || ch === '>' || ch === '`' ?
                    '%' + c.toString(16).toUpperCase().padStart(2, '0') : ch;
            } else {
                try {
                    out += encodeURIComponent(ch);
                } catch (e) {
                    out += '%EF%BF%BD';
                }
            }
        }
        return out;
    }

    function removeDots(path) {
        const out = [];
        const parts = path.split('/');
        for (let i = 0; i < parts.length; i++) {
            const p = parts[i];
            if (p === '..' || lower(p) === '%2e%2e') {
                if (out.length > 1) {
                    out.pop();
                }
                if (i === parts.length - 1) {
                    out.push('');
                }
            } else if (p === '.' || lower(p) === '%2e') {
                if (i === parts.length - 1) {
                    out.push('');
                }
            } else {
                out.push(p);
            }
        }
        const r = out.join('/');
        return r.startsWith('/') ? r : '/' + r;
    }

    function parseAbsolute(s) {
        const m = /^([a-zA-Z][a-zA-Z0-9+.-]*):([\s\S]*)$/.exec(s);
        if (!m) {
            return null;
        }
        const u = { protocol: lower(m[1]) + ':', username: '', password: '', hostname: '', port: '', pathname: '',
                    search: '', hash: '' };
        let rest = m[2];
        const special = u.protocol in SPECIAL;
        if (special) {
            rest = rest.replace(/\\/g, '/');
        }
        const h = rest.indexOf('#');
        if (h >= 0) {
            u.hash = rest.slice(h);
            rest = rest.slice(0, h);
        }
        const q = rest.indexOf('?');
        if (q >= 0) {
            u.search = rest.slice(q);
            rest = rest.slice(0, q);
        }
        if (special || rest.startsWith('//')) {
            if (!rest.startsWith('//')) {
                if (!special) {
                    return null;
                }
                rest = '//' + rest.replace(/^\/*/, '');
            }
            rest = rest.replace(/^\/+/, '');
            const slash = rest.indexOf('/');
            let auth = slash >= 0 ? rest.slice(0, slash) : rest;
            rest = slash >= 0 ? rest.slice(slash) : '';
            const at = auth.lastIndexOf('@');
            if (at >= 0) {
                const cred = auth.slice(0, at);
                auth = auth.slice(at + 1);
                const colon = cred.indexOf(':');
                u.username = colon >= 0 ? cred.slice(0, colon) : cred;
                u.password = colon >= 0 ? cred.slice(colon + 1) : '';
            }
            const pm = /^(\[[^\]]*\]|[^:]*)(?::(\d*))?$/.exec(auth);
            if (!pm) {
                return null;
            }
            u.hostname = lower(pm[1]);
            u.port = pm[2] || '';
            if (special && u.hostname === '' && u.protocol !== 'file:') {
                return null;
            }
            if (/[\s<>^|%]/.test(u.hostname)) {
                return null;
            }
            if (SPECIAL[u.protocol] === u.port) {
                u.port = '';
            }
            u.pathname = removeDots(rest || '/');
        } else {
            u.pathname = rest; /* mailto:, javascript:, data:, about: */
            u.opaque = true;
        }
        return u;
    }

    function resolve(base, ref) {
        const abs = parseAbsolute(ref);
        if (abs) {
            return abs;
        }
        if (!base || base.opaque) {
            return null;
        }
        const u = Object.assign({}, base);
        ref = ref.replace(/\\/g, '/');
        if (ref.startsWith('//')) {
            return parseAbsolute(base.protocol + ref);
        }
        let hashAt = ref.indexOf('#'), hash = '';
        if (hashAt >= 0) {
            hash = ref.slice(hashAt);
            ref = ref.slice(0, hashAt);
        }
        let qAt = ref.indexOf('?'), search = null;
        if (qAt >= 0) {
            search = ref.slice(qAt);
            ref = ref.slice(0, qAt);
        }
        if (ref === '') {
            if (search !== null) {
                u.search = search;
            }
        } else if (ref.startsWith('/')) {
            u.pathname = removeDots(ref);
            u.search = search || '';
        } else {
            const dir = base.pathname.slice(0, base.pathname.lastIndexOf('/') + 1);
            u.pathname = removeDots(dir + ref);
            u.search = search || '';
        }
        u.hash = hash;
        return u;
    }

    const URLPARTS = Symbol('url');
    class URL {
        constructor(url, base) {
            url = String(url).trim();
            let u = parseAbsolute(url);
            if (!u) {
                if (base === undefined) {
                    throw new TypeError("Failed to construct 'URL': Invalid URL");
                }
                const b = base instanceof URL ? base[URLPARTS] : (new URL(String(base)))[URLPARTS];
                u = resolve(b, url);
                if (!u) {
                    throw new TypeError("Failed to construct 'URL': Invalid URL");
                }
            }
            if (!u.opaque) {
                u.pathname = encodeSet(u.pathname, '');
                u.search = encodeSet(u.search, "'");
            }
            u.hash = encodeSet(u.hash, '');
            hide(this, URLPARTS, u);
        }
        static canParse(url, base) {
            try {
                new URL(url, base);
                return true;
            } catch (e) {
                return false;
            }
        }
        static createObjectURL() {
            return 'blob:' + origin + '/' + Math.random().toString(36).slice(2);
        }
        static revokeObjectURL() {}
        get href() {
            const u = this[URLPARTS];
            if (u.opaque) {
                return u.protocol + u.pathname + u.search + u.hash;
            }
            const cred = u.username ? u.username + (u.password ? ':' + u.password : '') + '@' : '';
            return u.protocol + '//' + cred + this.host + u.pathname + u.search + u.hash;
        }
        set href(v) {
            const n = new URL(v);
            hide(this, URLPARTS, n[URLPARTS]);
            if (this._params) {
                this._params._load(n.search);
            }
        }
        get origin() {
            const u = this[URLPARTS];
            return u.opaque || u.protocol === 'file:' ? 'null' : u.protocol + '//' + this.host;
        }
        get protocol() { return this[URLPARTS].protocol; }
        set protocol(v) { v = lower(String(v).replace(/:.*$/, '')) + ':'; if (/^[a-z][a-z0-9+.-]*:$/.test(v)) this[URLPARTS].protocol = v; }
        get username() { return this[URLPARTS].username; }
        set username(v) { this[URLPARTS].username = encodeURIComponent(String(v)); }
        get password() { return this[URLPARTS].password; }
        set password(v) { this[URLPARTS].password = encodeURIComponent(String(v)); }
        get host() { const u = this[URLPARTS]; return u.hostname + (u.port ? ':' + u.port : ''); }
        set host(v) { const m = /^([^:/]*)(?::(\d*))?/.exec(String(v)); this[URLPARTS].hostname = lower(m[1]); this[URLPARTS].port = m[2] || ''; }
        get hostname() { return this[URLPARTS].hostname; }
        set hostname(v) { this[URLPARTS].hostname = lower(String(v)); }
        get port() { return this[URLPARTS].port; }
        set port(v) { v = String(v).replace(/\D.*$/, ''); this[URLPARTS].port = SPECIAL[this.protocol] === v ? '' : v; }
        get pathname() { return this[URLPARTS].pathname; }
        set pathname(v) { v = String(v); this[URLPARTS].pathname = this[URLPARTS].opaque ? v : encodeSet(removeDots(v.startsWith('/') ? v : '/' + v), ''); }
        get search() { const s = this[URLPARTS].search; return s === '?' ? '' : s; }
        set search(v) {
            v = String(v);
            this[URLPARTS].search = v === '' ? '' : encodeSet(v.startsWith('?') ? v : '?' + v, "'");
            if (this._params) {
                this._params._load(this[URLPARTS].search);
            }
        }
        get searchParams() {
            if (!this._params) {
                const p = new URLSearchParams(this.search);
                hide(p, '_url', this);
                hide(this, '_params', p);
            }
            return this._params;
        }
        get hash() { const h = this[URLPARTS].hash; return h === '#' ? '' : h; }
        set hash(v) { v = String(v); this[URLPARTS].hash = v === '' ? '' : encodeSet(v.startsWith('#') ? v : '#' + v, ''); }
        toString() { return this.href; }
        toJSON() { return this.href; }
    }
    hide(G, 'URL', URL);
    hide(G, 'webkitURL', URL);

    function formEncode(s) {
        return encodeURIComponent(s).replace(/%20/g, '+').replace(/[!'()~]/g, (c) => '%' + c.charCodeAt(0).toString(16).toUpperCase());
    }
    function formDecode(s) {
        s = s.replace(/\+/g, ' ');
        try {
            return decodeURIComponent(s);
        } catch (e) {
            return s;
        }
    }

    class URLSearchParams {
        constructor(init) {
            hide(this, '_list', []);
            if (init == null) {
                return;
            }
            if (init instanceof URLSearchParams) {
                for (const [k, v] of init._list) {
                    this._list.push([k, v]);
                }
            } else if (typeof init === 'object' && typeof init[Symbol.iterator] === 'function') {
                for (const pair of init) {
                    const a = Array.from(pair);
                    if (a.length !== 2) {
                        throw new TypeError("Failed to construct 'URLSearchParams': Sequence initializer must only contain pair elements");
                    }
                    this._list.push([String(a[0]), String(a[1])]);
                }
            } else if (typeof init === 'object') {
                for (const k of Object.keys(init)) {
                    this._list.push([k, String(init[k])]);
                }
            } else {
                this._load(String(init));
            }
        }
        _load(s) {
            this._list.length = 0;
            s = s.startsWith('?') ? s.slice(1) : s;
            for (const part of s.split('&')) {
                if (part === '') {
                    continue;
                }
                const eq = part.indexOf('=');
                this._list.push(eq >= 0 ? [formDecode(part.slice(0, eq)), formDecode(part.slice(eq + 1))] : [formDecode(part), '']);
            }
        }
        _changed() {
            if (this._url) {
                const s = this.toString();
                this._url[URLPARTS].search = s === '' ? '' : '?' + s;
            }
        }
        get size() { return this._list.length; }
        append(k, v) { this._list.push([String(k), String(v)]); this._changed(); }
        delete(k, v) {
            k = String(k);
            const keep = this._list.filter(([a, b]) => a !== k || (v !== undefined && b !== String(v)));
            this._list.length = 0;
            this._list.push(...keep);
            this._changed();
        }
        get(k) { k = String(k); const e = this._list.find(([a]) => a === k); return e ? e[1] : null; }
        getAll(k) { k = String(k); return this._list.filter(([a]) => a === k).map(([, b]) => b); }
        has(k, v) { k = String(k); return this._list.some(([a, b]) => a === k && (v === undefined || b === String(v))); }
        set(k, v) {
            k = String(k);
            v = String(v);
            const i = this._list.findIndex(([a]) => a === k);
            if (i < 0) {
                this._list.push([k, v]);
            } else {
                this._list[i][1] = v;
                const keep = this._list.filter(([a], j) => a !== k || j === i);
                this._list.length = 0;
                this._list.push(...keep);
            }
            this._changed();
        }
        sort() { this._list.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0)); this._changed(); }
        forEach(fn, self) { for (const [k, v] of this._list.slice()) fn.call(self, v, k, this); }
        keys() { return this._list.map(([k]) => k)[Symbol.iterator](); }
        values() { return this._list.map(([, v]) => v)[Symbol.iterator](); }
        entries() { return this._list.map(([k, v]) => [k, v])[Symbol.iterator](); }
        [Symbol.iterator]() { return this.entries(); }
        toString() { return this._list.map(([k, v]) => formEncode(k) + '=' + formEncode(v)).join('&'); }
    }
    hide(G, 'URLSearchParams', URLSearchParams);

    /* -- the page's address: location and history ------------------------------------------------------- */

    let here = N.url();
    const origin = N.origin() || 'null';
    const hereURL = () => new URL(here);

    function sameDocument(a, b) {
        return a.split('#')[0] === b.split('#')[0];
    }

    /* A place in this page: scrolled to, and hashchange sent. */
    function goToHash(abs) {
        const old = here;
        here = abs;
        const id = decodeURIComponent(new URL(abs).hash.slice(1));
        const el = id === '' ? null : doc.getElementById(id) || doc.querySelector('a[name="' + id.replace(/["\\]/g, '\\$&') + '"]');
        if (el) {
            el.scrollIntoView();
        } else if (id === '' || id === 'top') {
            N.scroll(0, 0, false);
        }
        if (old !== abs) {
            G.setTimeout(() => send(G, new HashChangeEvent('hashchange', { oldURL: old, newURL: abs })), 0);
        }
    }

    function navigateTo(u, how) {
        let abs;
        try {
            abs = new URL(String(u), here).href;
        } catch (e) {
            throw new DOMException("Failed to set the 'href' property on 'Location': '" + u + "' is not a valid URL.", 'SyntaxError');
        }
        if (/^javascript:/i.test(abs)) {
            runJavascriptURL(abs);
            return;
        }
        if (sameDocument(abs, here) && abs.includes('#') && how !== 1) {
            goToHash(abs);
            return;
        }
        N.navigate(abs, how || 0);
    }

    function runJavascriptURL(u) {
        let code = u.replace(/^javascript:/i, '');
        try {
            code = decodeURIComponent(code);
        } catch (e) { /* as it is */ }
        try {
            (0, eval)(code);
        } catch (e) {
            reportError(e);
        }
    }

    const location = {};
    for (const part of ['protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash']) {
        getter(location, part, () => hereURL()[part], (v) => {
            const u = hereURL();
            u[part] = v;
            navigateTo(u.href, 0);
        });
    }
    getter(location, 'href', () => here, (v) => navigateTo(v, 0));
    getter(location, 'origin', () => hereURL().origin);
    hide(location, 'assign', (u) => navigateTo(u, 0));
    hide(location, 'replace', (u) => navigateTo(u, 0));
    hide(location, 'reload', () => N.navigate('', 1));
    hide(location, 'toString', () => here);
    hide(location, 'valueOf', () => location);
    hide(location, 'ancestorOrigins', []);
    getter(G, 'location', () => location, (v) => navigateTo(v, 0));
    getter(DocP, 'location', () => location, (v) => navigateTo(v, 0));
    getter(DocP, 'URL', () => here);
    getter(DocP, 'documentURI', () => here);
    getter(DocP, 'baseURI', () => here);
    getter(ElP, 'baseURI', () => here);

    let histState = null, histLength = 1;
    const history = {
        get length() { return histLength; },
        get state() { return histState; },
        scrollRestoration: 'auto',
        pushState(state, title, url) {
            this._move(state, url);
            histLength++;
        },
        replaceState(state, title, url) {
            this._move(state, url);
        },
        _move(state, url) {
            if (url != null) {
                const u = new URL(String(url), here);
                if (u.origin !== hereURL().origin) {
                    throw new DOMException("Failed to execute 'pushState' on 'History': A history state object with URL '" + u.href + "' cannot be created in a document with origin '" + origin + "'.", 'SecurityError');
                }
                here = u.href;
            }
            histState = state === undefined ? null : structuredClone(state);
        },
        back() { N.navigate('', 2); },
        forward() { N.navigate('', 3); },
        go(n) {
            n = Number(n) || 0;
            if (n === 0) {
                N.navigate('', 1);
            } else {
                N.navigate('', n < 0 ? 2 : 3);
            }
        },
    };
    hide(history, '_move', history._move);
    hide(G, 'history', history);

    /* -- the window ---------------------------------------------------------------------------------------- */

    const view = () => N.view();
    const navigator = {
        userAgent: 'Mozilla/5.0 (nyrf; x86_64) AppleWebKit/537.36 (KHTML, like Gecko) nyrfWeb/1.0 Safari/537.36',
        appName: 'Netscape',
        appCodeName: 'Mozilla',
        appVersion: '5.0 (nyrf; x86_64)',
        product: 'Gecko',
        productSub: '20030107',
        vendor: '',
        vendorSub: '',
        platform: 'nyrf x86_64',
        language: 'en-US',
        languages: ['en-US', 'en'],
        onLine: true,
        cookieEnabled: true,
        doNotTrack: '1',
        hardwareConcurrency: 1,
        maxTouchPoints: 0,
        pdfViewerEnabled: false,
        webdriver: false,
        plugins: [],
        mimeTypes: [],
        javaEnabled: () => false,
        sendBeacon(url, data) {
            http('POST', String(url), new Headers(), data == null ? '' : String(data), 'text/plain;charset=UTF-8', () => {});
            return true;
        },
        clipboard: {
            writeText: () => Promise.resolve(),
            readText: () => Promise.resolve(''),
        },
        userAgentData: { brands: [], mobile: false, platform: 'nyrf' },
    };
    hide(G, 'navigator', navigator);
    hide(G, 'clientInformation', navigator);
    const screen = {};
    getter(screen, 'width', () => view()[0]);
    getter(screen, 'height', () => view()[1]);
    getter(screen, 'availWidth', () => view()[0]);
    getter(screen, 'availHeight', () => view()[1]);
    Object.assign(screen, { colorDepth: 24, pixelDepth: 24, availLeft: 0, availTop: 0,
                            orientation: { type: 'landscape-primary', angle: 0, addEventListener() {}, removeEventListener() {} } });
    hide(G, 'screen', screen);

    getter(G, 'innerWidth', () => view()[0]);
    getter(G, 'innerHeight', () => view()[1]);
    getter(G, 'outerWidth', () => view()[0]);
    getter(G, 'outerHeight', () => view()[1]);
    for (const k of ['scrollY', 'pageYOffset']) {
        getter(G, k, () => view()[2]);
    }
    for (const k of ['scrollX', 'pageXOffset', 'screenX', 'screenY', 'screenLeft', 'screenTop']) {
        getter(G, k, () => 0);
    }
    Object.assign(G, { devicePixelRatio: 1, name: '', status: '', closed: false, opener: null, frameElement: null,
                       length: 0, isSecureContext: here.startsWith('https:'), origin });
    for (const k of ['top', 'parent', 'frames']) {
        hide(G, k, G);
    }

    function scrollArgs(a, b) {
        if (a && typeof a === 'object') {
            return [Number(a.left) || 0, a.top === undefined ? null : Number(a.top) || 0];
        }
        return [Number(a) || 0, b === undefined ? null : Number(b) || 0];
    }
    hide(G, 'scrollTo', function scrollTo(a, b) {
        const [x, y] = scrollArgs(a, b);
        N.scroll(x, y === null ? view()[2] : y, false);
    });
    hide(G, 'scroll', G.scrollTo);
    hide(G, 'scrollBy', function scrollBy(a, b) {
        const [x, y] = scrollArgs(a, b);
        N.scroll(x, y || 0, true);
    });
    hide(G, 'alert', function alert(msg) {
        console.info('alert: ' + (msg === undefined ? '' : String(msg)));
    });
    hide(G, 'confirm', function confirm(msg) {
        console.info('confirm (answered OK): ' + (msg === undefined ? '' : String(msg)));
        return true;
    });
    hide(G, 'prompt', function prompt(msg, def) {
        console.info('prompt (answered with its default): ' + (msg === undefined ? '' : String(msg)));
        return def === undefined ? null : String(def);
    });
    hide(G, 'print', function print() {});
    hide(G, 'stop', function stop() {});
    hide(G, 'focus', function focus() {});
    hide(G, 'blur', function blur() {});
    hide(G, 'close', function close() {});
    hide(G, 'open', function open(url) {
        if (url !== undefined && String(url) !== '') {
            try {
                N.navigate(new URL(String(url), here).href, 4);
            } catch (e) { /* not an address: nothing opened */ }
        }
        return null;
    });
    hide(G, 'postMessage', function postMessage(data, targetOrigin) {
        const copy = structuredClone(data);
        G.setTimeout(() => send(G, new MessageEvent('message', { data: copy, origin, source: G })), 0);
    });
    hide(G, 'getSelection', function getSelection() {
        return { rangeCount: 0, isCollapsed: true, type: 'None', anchorNode: null, focusNode: null,
                 removeAllRanges() {}, addRange() {}, collapse() {}, selectAllChildren() {}, toString: () => '',
                 getRangeAt() { throw new DOMException('The index is not in the allowed range.', 'IndexSizeError'); } };
    });
    hide(DocP, 'getSelection', G.getSelection);

    /* Media queries, against the window as it is now. */
    function mediaMatches(q) {
        const w = view()[0], h = view()[1];
        return String(q).split(',').some((one) => {
            let s = lower(one).trim(), neg = false;
            if (s.startsWith('not ')) {
                neg = true;
                s = s.slice(4);
            }
            s = s.replace(/^only\s+/, '');
            const parts = s.split(/\s+and\s+/);
            const ok = parts.every((p) => {
                p = p.trim();
                if (p === 'all' || p === 'screen' || p === '') {
                    return true;
                }
                if (p === 'print' || p === 'speech') {
                    return false;
                }
                const m = /^\(\s*([a-z-]+)\s*(?::\s*([^)]+))?\)$/.exec(p);
                if (!m) {
                    return false;
                }
                const v = (m[2] || '').trim();
                const px = (x) => parseFloat(x) * (/em$/.test(x) ? 16 : 1);
                switch (m[1]) {
                case 'min-width': return w >= px(v);
                case 'max-width': return w <= px(v);
                case 'min-height': return h >= px(v);
                case 'max-height': return h <= px(v);
                case 'width': return w === px(v);
                case 'orientation': return v === (w >= h ? 'landscape' : 'portrait');
                case 'prefers-color-scheme': return v === 'light';
                case 'prefers-reduced-motion': return v === 'no-preference';
                case 'prefers-contrast': return v === 'no-preference';
                case 'hover': case 'any-hover': return v === '' || v === 'hover';
                case 'pointer': case 'any-pointer': return v === '' || v === 'fine';
                case 'color': return true;
                case 'min-resolution': case 'max-resolution': case '-webkit-min-device-pixel-ratio':
                case 'min-device-pixel-ratio':
                    return parseFloat(v) <= 1;
                case 'display-mode': return v === 'browser';
                default: return false;
                }
            });
            return neg ? !ok : ok;
        });
    }
    const mediaLists = [];
    hide(G, 'matchMedia', function matchMedia(q) {
        const mql = Object.create(EventTarget.prototype);
        mql.media = String(q);
        mql.matches = mediaMatches(q);
        mql.onchange = null;
        mql.addListener = (fn) => mql.addEventListener('change', fn);
        mql.removeListener = (fn) => mql.removeEventListener('change', fn);
        mediaLists.push(mql);
        return mql;
    });
    function mediaChanged() {
        for (const mql of mediaLists) {
            const now = mediaMatches(mql.media);
            if (now !== mql.matches) {
                mql.matches = now;
                const ev = new Event('change');
                ev.matches = now;
                ev.media = mql.media;
                send(mql, ev);
            }
        }
    }

    hide(G, 'atob', function atob(s) {
        s = String(s).replace(/[\t\n\f\r ]/g, '');
        if (s.length % 4 === 0) {
            s = s.replace(/==?$/, '');
        }
        if (s.length % 4 === 1 || /[^A-Za-z0-9+/]/.test(s)) {
            throw new DOMException("Failed to execute 'atob' on 'Window': The string to be decoded is not correctly encoded.", 'InvalidCharacterError');
        }
        const A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
        let out = '', bits = 0, n = 0;
        for (const c of s) {
            bits = (bits << 6) | A.indexOf(c);
            n += 6;
            if (n >= 8) {
                n -= 8;
                out += String.fromCharCode((bits >> n) & 255);
            }
        }
        return out;
    });
    hide(G, 'btoa', function btoa(s) {
        s = String(s);
        const A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
        let out = '';
        for (let i = 0; i < s.length; i += 3) {
            const a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2);
            if (a > 255 || b > 255 || c > 255) {
                throw new DOMException("Failed to execute 'btoa' on 'Window': The string to be encoded contains characters outside of the Latin1 range.", 'InvalidCharacterError');
            }
            const v = (a << 16) | ((b || 0) << 8) | (c || 0);
            out += A[v >> 18] + A[(v >> 12) & 63] + (i + 1 < s.length ? A[(v >> 6) & 63] : '=') + (i + 2 < s.length ? A[v & 63] : '=');
        }
        return out;
    });

    function structuredClone(v, seen) {
        if (v === null || typeof v !== 'object') {
            if (typeof v === 'function' || typeof v === 'symbol') {
                throw new DOMException(String(v) + ' could not be cloned.', 'DataCloneError');
            }
            return v;
        }
        seen = seen || new Map();
        if (seen.has(v)) {
            return seen.get(v);
        }
        let out;
        if (v instanceof Date) {
            out = new Date(v.getTime());
        } else if (v instanceof RegExp) {
            out = new RegExp(v.source, v.flags);
        } else if (v instanceof Map) {
            out = new Map();
            seen.set(v, out);
            for (const [k, x] of v) {
                out.set(structuredClone(k, seen), structuredClone(x, seen));
            }
            return out;
        } else if (v instanceof Set) {
            out = new Set();
            seen.set(v, out);
            for (const x of v) {
                out.add(structuredClone(x, seen));
            }
            return out;
        } else if (Array.isArray(v)) {
            out = [];
            seen.set(v, out);
            for (let i = 0; i < v.length; i++) {
                out[i] = structuredClone(v[i], seen);
            }
            return out;
        } else if (v instanceof Error) {
            out = new Error(v.message);
            out.name = v.name;
        } else if (isNode(v)) {
            throw new DOMException('A node could not be cloned.', 'DataCloneError');
        } else {
            out = {};
        }
        seen.set(v, out);
        for (const k of Object.keys(v)) {
            out[k] = structuredClone(v[k], seen);
        }
        return out;
    }
    hide(G, 'structuredClone', (v) => structuredClone(v));

    /* Typed arrays, approximately, while the engine has none: Arrays underneath, whose elements are
     * made the type's on the way in - the constructor, from, set, fill - though not on every plain
     * assignment. Enough for the lookup tables and byte strings libraries build (Vue's compiler,
     * TextEncoder); not for code that counts on a Uint8Array wrapping 256 to 0 as it is written. */
    if (typeof G.Uint8Array === 'undefined') {
        class ArrayBuffer {
            constructor(n) {
                hide(this, '_bytes', new Array(Math.max(0, Math.floor(Number(n) || 0))).fill(0));
            }
            get byteLength() { return this._bytes.length; }
            slice(a, b) {
                const r = new ArrayBuffer(0);
                r._bytes = this._bytes.slice(a, b);
                return r;
            }
            static isView(v) { return !!(v && v._typed); }
        }
        hide(G, 'ArrayBuffer', ArrayBuffer);
        const fround = (v) => v; /* no float32 rounding: the value as a double */
        const kinds = [['Int8Array', 1, (v) => (v << 24) >> 24], ['Uint8Array', 1, (v) => v & 255],
                       ['Uint8ClampedArray', 1, (v) => (v < 0 ? 0 : v > 255 ? 255 : Math.round(v))],
                       ['Int16Array', 2, (v) => (v << 16) >> 16], ['Uint16Array', 2, (v) => v & 65535],
                       ['Int32Array', 4, (v) => v | 0], ['Uint32Array', 4, (v) => v >>> 0],
                       ['Float32Array', 4, (v) => fround(Number(v))], ['Float64Array', 8, (v) => Number(v)]];
        for (const [name, size, conv] of kinds) {
            const cv = (x) => conv(name.startsWith('Float') ? Number(x) : Number(x) || 0);
            const C = { [name]: class extends Array {
                constructor(a, offset, length) {
                    super();
                    let src = null, n = 0;
                    if (a === undefined || typeof a === 'number') {
                        n = Math.max(0, Math.floor(Number(a) || 0));
                    } else if (a instanceof ArrayBuffer) {
                        const off = Math.floor(Number(offset) || 0);
                        n = length !== undefined ? length : Math.floor((a.byteLength - off) / size);
                        src = size === 1 ? a._bytes.slice(off, off + n) : null;
                    } else {
                        src = Array.from(a);
                        n = src.length;
                    }
                    for (let i = 0; i < n; i++) {
                        this[i] = src ? cv(src[i]) : 0;
                    }
                    hide(this, '_typed', true);
                    hide(this, '_buffer', a instanceof ArrayBuffer ? a : null);
                }
                get buffer() {
                    if (!this._buffer) {
                        const b = new ArrayBuffer(0);
                        b._bytes = size === 1 ? Array.from(this) : new Array(this.length * size).fill(0);
                        this._buffer = b;
                    }
                    return this._buffer;
                }
                get byteLength() { return this.length * size; }
                get byteOffset() { return 0; }
                set(src, offset) {
                    const off = Math.floor(Number(offset) || 0);
                    const a = Array.from(src);
                    if (off + a.length > this.length) {
                        throw new RangeError('offset is out of bounds');
                    }
                    for (let i = 0; i < a.length; i++) {
                        this[off + i] = cv(a[i]);
                    }
                }
                fill(v, a, b) { return super.fill(cv(v), a, b); }
                subarray(a, b) { return this.slice(a, b); }
                toString() { return Array.prototype.join.call(this, ','); }
                static get [Symbol.species]() { return C; }
            } }[name];
            C.BYTES_PER_ELEMENT = size;
            hide(C.prototype, 'BYTES_PER_ELEMENT', size);
            hide(G, name, C);
        }
        class DataView {
            constructor(buffer, offset, length) {
                this.buffer = buffer;
                this.byteOffset = Math.floor(Number(offset) || 0);
                this.byteLength = length !== undefined ? length : buffer.byteLength - this.byteOffset;
            }
            _get(at, n, little, signed) {
                const b = this.buffer._bytes;
                let v = 0;
                for (let i = 0; i < n; i++) {
                    v = v * 256 + b[this.byteOffset + at + (little ? n - 1 - i : i)];
                }
                return signed && v >= 2 ** (8 * n - 1) ? v - 2 ** (8 * n) : v;
            }
            _set(at, n, v, little) {
                const b = this.buffer._bytes;
                v = Number(v) < 0 ? Number(v) + 2 ** (8 * n) : Number(v);
                for (let i = 0; i < n; i++) {
                    b[this.byteOffset + at + (little ? i : n - 1 - i)] = Math.floor(v / 2 ** (8 * i)) & 255;
                }
            }
            getUint8(i) { return this._get(i, 1, false, false); }
            getInt8(i) { return this._get(i, 1, false, true); }
            getUint16(i, l) { return this._get(i, 2, l, false); }
            getInt16(i, l) { return this._get(i, 2, l, true); }
            getUint32(i, l) { return this._get(i, 4, l, false); }
            getInt32(i, l) { return this._get(i, 4, l, true); }
            setUint8(i, v) { this._set(i, 1, v, false); }
            setInt8(i, v) { this._set(i, 1, v, false); }
            setUint16(i, v, l) { this._set(i, 2, v, l); }
            setInt16(i, v, l) { this._set(i, 2, v, l); }
            setUint32(i, v, l) { this._set(i, 4, v, l); }
            setInt32(i, v, l) { this._set(i, 4, v, l); }
        }
        hide(G, 'DataView', DataView);
    }

    class TextEncoder {
        get encoding() { return 'utf-8'; }
        encode(s) {
            const out = [];
            for (const ch of String(s === undefined ? '' : s)) {
                let c = ch.codePointAt(0);
                if (c >= 0xD800 && c < 0xE000) {
                    c = 0xFFFD;
                }
                if (c < 0x80) {
                    out.push(c);
                } else if (c < 0x800) {
                    out.push(0xC0 | (c >> 6), 0x80 | (c & 63));
                } else if (c < 0x10000) {
                    out.push(0xE0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
                } else {
                    out.push(0xF0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
                }
            }
            return new G.Uint8Array(out);
        }
    }
    class TextDecoder {
        constructor(label) { this.encoding = lower(label || 'utf-8'); this.fatal = false; this.ignoreBOM = false; }
        decode(b) {
            if (b == null) {
                return '';
            }
            const a = b instanceof G.ArrayBuffer ? b._bytes : Array.from(b);
            if (this.encoding !== 'utf-8' && this.encoding !== 'utf8') {
                return String.fromCharCode(...a);
            }
            let s = '';
            for (let i = 0; i < a.length;) {
                const c = a[i];
                let cp = 0xFFFD, n = 1;
                if (c < 0x80) {
                    cp = c;
                } else if (c >= 0xC2 && c < 0xE0 && (a[i + 1] & 0xC0) === 0x80) {
                    cp = ((c & 31) << 6) | (a[i + 1] & 63), n = 2;
                } else if (c >= 0xE0 && c < 0xF0 && (a[i + 1] & 0xC0) === 0x80 && (a[i + 2] & 0xC0) === 0x80) {
                    cp = ((c & 15) << 12) | ((a[i + 1] & 63) << 6) | (a[i + 2] & 63), n = 3;
                } else if (c >= 0xF0 && c < 0xF5 && (a[i + 1] & 0xC0) === 0x80 && (a[i + 2] & 0xC0) === 0x80 && (a[i + 3] & 0xC0) === 0x80) {
                    cp = ((c & 7) << 18) | ((a[i + 1] & 63) << 12) | ((a[i + 2] & 63) << 6) | (a[i + 3] & 63), n = 4;
                }
                s += String.fromCodePoint(cp);
                i += n;
            }
            return s;
        }
    }
    hide(G, 'TextEncoder', TextEncoder);
    hide(G, 'TextDecoder', TextDecoder);

    const crypto = {
        getRandomValues(a) {
            for (let i = 0; i < a.length; i++) {
                a[i] = Math.floor(Math.random() * 256);
            }
            return a;
        },
        randomUUID() {
            const h = () => Math.floor(Math.random() * 16).toString(16);
            let s = '';
            for (let i = 0; i < 36; i++) {
                s += i === 8 || i === 13 || i === 18 || i === 23 ? '-' : i === 14 ? '4' : i === 19 ? '89ab'[Math.floor(Math.random() * 4)] : h();
            }
            return s;
        },
    };
    hide(G, 'crypto', crypto);
    hide(G, 'CSS', { escape: (s) => String(s).replace(/[^a-zA-Z0-9_\u00A0-\uFFFF-]/g, (c) => '\\' + c).replace(/^(\d)/, '\\3$1 '),
                     supports: () => false });

    /* -- storage and cookies ----------------------------------------------------------------------------- */

    class Storage {
        getItem(k) {
            k = String(k);
            return hasOwn(this, k) ? this[k] : null;
        }
        setItem(k, v) {
            this[String(k)] = String(v);
        }
        removeItem(k) {
            delete this[String(k)];
        }
        clear() {
            for (const k of Object.keys(this)) {
                delete this[k];
            }
        }
        key(i) {
            const ks = Object.keys(this);
            return i >= 0 && i < ks.length ? ks[i] : null;
        }
        get length() {
            return Object.keys(this).length;
        }
    }
    hide(G, 'Storage', Storage);
    const localStorage = new Storage(), sessionStorage = new Storage();
    try {
        const saved = N.storeLoad(false);
        if (saved) {
            const o = JSON.parse(saved);
            for (const k of Object.keys(o)) {
                localStorage[k] = String(o[k]);
            }
        }
    } catch (e) { /* a file that is not JSON: an empty store */ }
    const web = here.startsWith('http:') || here.startsWith('https:');
    getter(G, 'localStorage', () => {
        if (!web) {
            throw new DOMException("Failed to read the 'localStorage' property from 'Window': Access is denied for this document.", 'SecurityError');
        }
        return localStorage;
    });
    getter(G, 'sessionStorage', () => sessionStorage);

    const cookies = new Map();
    getter(DocP, 'cookie', () => {
        const now = Date.now(), out = [];
        for (const [k, c] of cookies) {
            if (c.expires && c.expires <= now) {
                cookies.delete(k);
            } else {
                out.push(k === '' ? c.value : k + '=' + c.value);
            }
        }
        return out.join('; ');
    }, (v) => {
        const parts = String(v).split(';');
        const first = parts.shift();
        const eq = first.indexOf('=');
        const name = (eq >= 0 ? first.slice(0, eq) : '').trim(), value = (eq >= 0 ? first.slice(eq + 1) : first).trim();
        let expires = 0;
        for (const p of parts) {
            const [a, b] = p.split('=');
            const k = lower(a.trim());
            if (k === 'max-age') {
                expires = Date.now() + Number(b) * 1000;
                if (Number(b) <= 0) {
                    expires = 1;
                }
            } else if (k === 'expires' && !expires) {
                const t = Date.parse(b);
                if (!isNaN(t)) {
                    expires = t || 1;
                }
            }
        }
        if (expires && expires <= Date.now()) {
            cookies.delete(name);
        } else {
            cookies.set(name, { value, expires });
        }
    });

    /* -- requests: fetch and XMLHttpRequest ---------------------------------------------------------------- */

    class Headers {
        constructor(init) {
            hide(this, '_map', new Map());
            if (init == null) {
                return;
            }
            if (init instanceof Headers) {
                for (const [k, v] of init._map) {
                    this._map.set(k, v);
                }
            } else if (typeof init[Symbol.iterator] === 'function') {
                for (const [k, v] of init) {
                    this.append(k, v);
                }
            } else {
                for (const k of Object.keys(init)) {
                    this.append(k, init[k]);
                }
            }
        }
        append(k, v) {
            k = lower(k).trim();
            v = String(v).trim();
            this._map.set(k, this._map.has(k) ? this._map.get(k) + ', ' + v : v);
        }
        set(k, v) { this._map.set(lower(k).trim(), String(v).trim()); }
        get(k) { const v = this._map.get(lower(k)); return v === undefined ? null : v; }
        has(k) { return this._map.has(lower(k)); }
        delete(k) { this._map.delete(lower(k)); }
        getSetCookie() { return []; }
        forEach(fn, self) { for (const [k, v] of this.entries()) fn.call(self, v, k, this); }
        keys() { return [...this._map.keys()].sort()[Symbol.iterator](); }
        values() { return [...this.entries()].map(([, v]) => v)[Symbol.iterator](); }
        entries() { return [...this._map.entries()].sort((a, b) => (a[0] < b[0] ? -1 : 1))[Symbol.iterator](); }
        [Symbol.iterator]() { return this.entries(); }
        _wire() {
            let s = '';
            for (const [k, v] of this._map) {
                if (!/[\r\n]/.test(k + v) && k !== 'host' && k !== 'content-length' && k !== 'connection') {
                    s += k + ': ' + v + '\r\n';
                }
            }
            return s;
        }
    }
    hide(G, 'Headers', Headers);

    function parseHead(head) {
        const lines = String(head || '').split(/\r?\n/);
        const first = lines.shift() || '';
        const m = /^HTTP\/[\d.]+\s+(\d+)\s*(.*)$/.exec(first);
        const h = new Headers();
        for (const line of lines) {
            const c = line.indexOf(':');
            if (c > 0) {
                h.append(line.slice(0, c), line.slice(c + 1));
            }
        }
        return { statusText: m ? m[2] : '', headers: h };
    }

    class Blob {
        constructor(parts, opts) {
            hide(this, '_text', (parts || []).map((p) => (p instanceof Blob ? p._text : String(p))).join(''));
            this.type = opts && opts.type ? lower(opts.type) : '';
        }
        get size() { return this._text.length; }
        text() { return Promise.resolve(this._text); }
        slice(a, b, type) { return new Blob([this._text.slice(a, b)], { type }); }
    }
    hide(G, 'Blob', Blob);
    class File extends Blob {
        constructor(parts, name, opts) {
            super(parts, opts);
            this.name = String(name);
            this.lastModified = opts && opts.lastModified || Date.now();
        }
    }
    hide(G, 'File', File);

    class FormData {
        constructor(form) {
            hide(this, '_list', []);
            if (form && isNode(form)) {
                for (const el of form.querySelectorAll('input,select,textarea,button')) {
                    const name = el.getAttribute('name');
                    const type = lower(el.getAttribute('type') || '');
                    if (!name || el.disabled || el.tagName === 'BUTTON' || ['submit', 'image', 'reset', 'button', 'file'].includes(type)) {
                        continue;
                    }
                    if ((type === 'checkbox' || type === 'radio') && !el.checked) {
                        continue;
                    }
                    this._list.push([name, String(el.value)]);
                }
            }
        }
        append(k, v) { this._list.push([String(k), v instanceof Blob ? v : String(v)]); }
        delete(k) { k = String(k); const keep = this._list.filter(([a]) => a !== k); this._list.length = 0; this._list.push(...keep); }
        get(k) { k = String(k); const e = this._list.find(([a]) => a === k); return e ? e[1] : null; }
        getAll(k) { k = String(k); return this._list.filter(([a]) => a === k).map(([, b]) => b); }
        has(k) { k = String(k); return this._list.some(([a]) => a === k); }
        set(k, v) { this.delete(k); this.append(k, v); }
        forEach(fn, self) { for (const [k, v] of this._list.slice()) fn.call(self, v, k, this); }
        keys() { return this._list.map(([k]) => k)[Symbol.iterator](); }
        values() { return this._list.map(([, v]) => v)[Symbol.iterator](); }
        entries() { return this._list.map(([k, v]) => [k, v])[Symbol.iterator](); }
        [Symbol.iterator]() { return this.entries(); }
        _encode() { return this._list.map(([k, v]) => formEncode(k) + '=' + formEncode(v instanceof Blob ? v._text : v)).join('&'); }
    }
    hide(G, 'FormData', FormData);

    class AbortSignal extends EventTarget {
        constructor() {
            super();
            this.aborted = false;
            this.reason = undefined;
            this.onabort = null;
        }
        throwIfAborted() {
            if (this.aborted) {
                throw this.reason;
            }
        }
        static abort(reason) {
            const c = new AbortController();
            c.abort(reason);
            return c.signal;
        }
        static timeout(ms) {
            const c = new AbortController();
            G.setTimeout(() => c.abort(new DOMException('signal timed out', 'TimeoutError')), ms);
            return c.signal;
        }
        static any(signals) {
            const c = new AbortController();
            for (const s of signals) {
                if (s.aborted) {
                    c.abort(s.reason);
                    break;
                }
                s.addEventListener('abort', () => c.abort(s.reason));
            }
            return c.signal;
        }
    }
    class AbortController {
        constructor() {
            this.signal = new AbortSignal();
        }
        abort(reason) {
            const s = this.signal;
            if (s.aborted) {
                return;
            }
            s.aborted = true;
            s.reason = reason === undefined ? new DOMException('signal is aborted without reason', 'AbortError') : reason;
            send(s, new Event('abort'));
        }
    }
    hide(G, 'AbortSignal', AbortSignal);
    hide(G, 'AbortController', AbortController);

    /* Requests out by number, each answered once through onHttp. */
    const requests = new Map();
    function http(method, url, headers, body, ctype, done) {
        const id = N.http(method, url, headers._wire(), body == null ? null : String(body), ctype || null);
        if (id < 0) {
            G.setTimeout(() => done(null, 'the address could not be fetched'), 0);
            return -1;
        }
        requests.set(id, done);
        return id;
    }
    N.onHttp = function (id, status, url, head, body, error, type) {
        const done = requests.get(id);
        if (!done) {
            return;
        }
        requests.delete(id);
        done(status ? { status, url, head, body, type } : null, error);
    };

    function bodyOf(body, headers) {
        let ctype = headers.get('content-type');
        if (body == null) {
            return [null, ctype];
        }
        if (body instanceof URLSearchParams) {
            return [body.toString(), ctype || 'application/x-www-form-urlencoded;charset=UTF-8'];
        }
        if (body instanceof FormData) {
            return [body._encode(), ctype || 'application/x-www-form-urlencoded'];
        }
        if (body instanceof Blob) {
            return [body._text, ctype || body.type || null];
        }
        return [String(body), ctype || 'text/plain;charset=UTF-8'];
    }

    class Response {
        constructor(body, init) {
            init = init || {};
            hide(this, '_body', body == null ? '' : body instanceof Blob ? body._text : String(body));
            this.status = init.status === undefined ? 200 : init.status;
            this.statusText = init.statusText || '';
            this.headers = new Headers(init.headers);
            this.url = '';
            this.redirected = false;
            this.type = 'default';
            this.bodyUsed = false;
            this.body = null;
        }
        get ok() { return this.status >= 200 && this.status < 300; }
        _take() {
            if (this.bodyUsed) {
                return Promise.reject(new TypeError("Failed to execute 'text' on 'Response': body stream already read"));
            }
            this.bodyUsed = true;
            return Promise.resolve(this._body);
        }
        text() { return this._take(); }
        json() { return this._take().then((t) => JSON.parse(t)); }
        blob() { return this._take().then((t) => new Blob([t], { type: this.headers.get('content-type') || '' })); }
        formData() { return this._take().then((t) => { const f = new FormData(); for (const [k, v] of new URLSearchParams(t)) f.append(k, v); return f; }); }
        arrayBuffer() { return Promise.reject(new TypeError('ArrayBuffer is not supported here')); }
        clone() {
            const r = new Response(this._body, { status: this.status, statusText: this.statusText, headers: this.headers });
            r.url = this.url;
            r.redirected = this.redirected;
            r.type = this.type;
            return r;
        }
        static json(v, init) {
            const r = new Response(JSON.stringify(v), init);
            r.headers.set('content-type', 'application/json');
            return r;
        }
        static error() {
            const r = new Response(null, { status: 0 });
            r.type = 'error';
            return r;
        }
        static redirect(url, status) {
            const r = new Response(null, { status: status || 302 });
            r.headers.set('location', String(url));
            return r;
        }
    }
    hide(G, 'Response', Response);

    class Request {
        constructor(input, init) {
            init = init || {};
            const from = input instanceof Request ? input : null;
            this.url = from ? from.url : new URL(String(input), here).href;
            this.method = String(init.method || (from ? from.method : 'GET')).toUpperCase();
            this.headers = new Headers(init.headers || (from ? from.headers : undefined));
            hide(this, '_body', init.body !== undefined ? init.body : from ? from._body : null);
            this.signal = init.signal || (from ? from.signal : new AbortController().signal);
            this.credentials = init.credentials || 'same-origin';
            this.mode = init.mode || 'cors';
            this.cache = init.cache || 'default';
            this.redirect = init.redirect || 'follow';
            this.referrer = 'about:client';
        }
        clone() { return new Request(this); }
        text() { return Promise.resolve(this._body == null ? '' : String(this._body)); }
        json() { return this.text().then(JSON.parse); }
    }
    hide(G, 'Request', Request);

    hide(G, 'fetch', function fetch(input, init) {
        return new Promise((resolve, reject) => {
            const req = new Request(input, init);
            const signal = init && init.signal ? init.signal : input instanceof Request ? input.signal : null;
            if (signal && signal.aborted) {
                reject(signal.reason);
                return;
            }
            if (/^data:/i.test(req.url)) {
                const m = /^data:([^,]*?)(;base64)?,([\s\S]*)$/i.exec(req.url);
                if (!m) {
                    reject(new TypeError('Failed to fetch'));
                    return;
                }
                const text = m[2] ? G.atob(m[3]) : decodeURIComponent(m[3]);
                resolve(new Response(text, { headers: { 'content-type': m[1] || 'text/plain' } }));
                return;
            }
            const [body, ctype] = bodyOf(req.method === 'GET' || req.method === 'HEAD' ? null : req._body, req.headers);
            const headers = new Headers(req.headers);
            headers.delete('content-type');
            const id = http(req.method, req.url, headers, body, ctype, (r, err) => {
                if (signal && signal.aborted) {
                    return;
                }
                if (!r) {
                    console.debug('fetch ' + req.url + ': ' + (err || 'no answer'));
                    reject(new TypeError('Failed to fetch'));
                    return;
                }
                const h = parseHead(r.head);
                const res = new Response(r.body, { status: r.status, statusText: h.statusText, headers: h.headers });
                res.url = r.url || req.url;
                res.redirected = res.url !== req.url;
                res.type = new URL(res.url).origin === origin ? 'basic' : 'cors';
                resolve(res);
            });
            if (signal) {
                signal.addEventListener('abort', () => {
                    requests.delete(id);
                    reject(signal.reason);
                });
            }
        });
    });

    class XMLHttpRequestEventTarget extends EventTarget {
    }
    class XMLHttpRequestUpload extends XMLHttpRequestEventTarget {
    }
    class XMLHttpRequest extends XMLHttpRequestEventTarget {
        constructor() {
            super();
            Object.assign(this, { readyState: 0, status: 0, statusText: '', responseText: '', responseURL: '',
                                  responseType: '', response: '', responseXML: null, timeout: 0,
                                  withCredentials: false, upload: new XMLHttpRequestUpload(),
                                  onreadystatechange: null, onload: null, onerror: null, onloadend: null,
                                  onloadstart: null, onprogress: null, onabort: null, ontimeout: null });
            hide(this, '_id', -1);
            hide(this, '_headers', new Headers());
            hide(this, '_resp', null);
        }
        open(method, url, async) {
            this._method = String(method).toUpperCase();
            this._url = new URL(String(url), here).href;
            this._headers = new Headers();
            this._resp = null;
            this.status = 0;
            this.responseText = '';
            this.response = '';
            this.readyState = 1;
            if (async === false) {
                console.warn('A synchronous XMLHttpRequest is answered later, as an asynchronous one.');
            }
            send(this, new Event('readystatechange'));
        }
        setRequestHeader(k, v) {
            if (this.readyState !== 1) {
                throw new DOMException("Failed to execute 'setRequestHeader' on 'XMLHttpRequest': The object's state must be OPENED.", 'InvalidStateError');
            }
            this._headers.append(k, v);
        }
        overrideMimeType() {}
        send(body) {
            if (this.readyState !== 1) {
                throw new DOMException("Failed to execute 'send' on 'XMLHttpRequest': The object's state must be OPENED.", 'InvalidStateError');
            }
            const [b, ctype] = bodyOf(this._method === 'GET' || this._method === 'HEAD' ? null : body, this._headers);
            const headers = new Headers(this._headers);
            headers.delete('content-type');
            send(this, new ProgressEvent('loadstart'));
            if (this.timeout > 0) {
                hide(this, '_timer', G.setTimeout(() => {
                    requests.delete(this._id);
                    this.readyState = 4;
                    send(this, new Event('readystatechange'));
                    send(this, new ProgressEvent('timeout'));
                    send(this, new ProgressEvent('loadend'));
                }, this.timeout));
            }
            this._id = http(this._method, this._url, headers, b, ctype, (r, err) => {
                if (this._timer) {
                    G.clearTimeout(this._timer);
                }
                if (!r) {
                    console.debug('XMLHttpRequest ' + this._url + ': ' + (err || 'no answer'));
                    this.readyState = 4;
                    send(this, new Event('readystatechange'));
                    send(this, new ProgressEvent('error'));
                    send(this, new ProgressEvent('loadend'));
                    return;
                }
                const h = parseHead(r.head);
                this._resp = h.headers;
                this.status = r.status;
                this.statusText = h.statusText;
                this.responseURL = r.url;
                this.readyState = 2;
                send(this, new Event('readystatechange'));
                this.readyState = 3;
                this.responseText = r.body;
                send(this, new Event('readystatechange'));
                if (this.responseType === 'json') {
                    try {
                        this.response = JSON.parse(r.body);
                    } catch (e) {
                        this.response = null;
                    }
                } else if (this.responseType === 'document') {
                    this.response = new DOMParser().parseFromString(r.body, 'text/html');
                    this.responseXML = this.response;
                } else {
                    this.response = r.body;
                }
                this.readyState = 4;
                const n = r.body.length;
                send(this, new Event('readystatechange'));
                send(this, new ProgressEvent('progress', { lengthComputable: true, loaded: n, total: n }));
                send(this, new ProgressEvent('load', { lengthComputable: true, loaded: n, total: n }));
                send(this, new ProgressEvent('loadend', { lengthComputable: true, loaded: n, total: n }));
            });
        }
        abort() {
            requests.delete(this._id);
            if (this.readyState > 0 && this.readyState < 4) {
                this.readyState = 4;
                send(this, new Event('readystatechange'));
                send(this, new ProgressEvent('abort'));
                send(this, new ProgressEvent('loadend'));
            }
            this.readyState = 0;
        }
        getResponseHeader(k) {
            return this._resp ? this._resp.get(k) : null;
        }
        getAllResponseHeaders() {
            if (!this._resp) {
                return '';
            }
            let s = '';
            for (const [k, v] of this._resp) {
                s += k + ': ' + v + '\r\n';
            }
            return s;
        }
    }
    Object.assign(XMLHttpRequest, { UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2, LOADING: 3, DONE: 4 });
    hide(G, 'XMLHttpRequest', XMLHttpRequest);
    hide(G, 'XMLHttpRequestEventTarget', XMLHttpRequestEventTarget);

    /* -- the document --------------------------------------------------------------------------------------- */

    let readyState = 'loading';
    getter(DocP, 'readyState', () => readyState);
    getter(DocP, 'nodeType', () => 9);
    getter(DocP, 'nodeName', () => '#document');
    getter(DocP, 'nodeValue', () => null);
    getter(DocP, 'textContent', () => null, () => {});
    getter(DocP, 'parentNode', () => null);
    getter(DocP, 'parentElement', () => null);
    getter(DocP, 'ownerDocument', () => null);
    getter(DocP, 'isConnected', () => true);
    getter(DocP, 'nextSibling', () => null);
    getter(DocP, 'previousSibling', () => null);
    getter(DocP, 'childNodes', function () { return [this.documentElement]; });
    getter(DocP, 'children', function () { return [this.documentElement]; });
    getter(DocP, 'firstChild', function () { return this.documentElement; });
    getter(DocP, 'lastChild', function () { return this.documentElement; });
    getter(DocP, 'firstElementChild', function () { return this.documentElement; });
    getter(DocP, 'lastElementChild', function () { return this.documentElement; });
    getter(DocP, 'childElementCount', () => 1);
    getter(DocP, 'referrer', () => '');
    getter(DocP, 'domain', () => hereURL().hostname, () => {});
    getter(DocP, 'defaultView', () => G);
    getter(DocP, 'hidden', () => false);
    getter(DocP, 'visibilityState', () => 'visible');
    getter(DocP, 'characterSet', () => 'UTF-8');
    getter(DocP, 'charset', () => 'UTF-8');
    getter(DocP, 'inputEncoding', () => 'UTF-8');
    getter(DocP, 'contentType', () => 'text/html');
    getter(DocP, 'compatMode', () => 'CSS1Compat');
    getter(DocP, 'designMode', () => 'off', () => {});
    getter(DocP, 'dir', () => '', () => {});
    getter(DocP, 'lastModified', () => new Date().toLocaleString());
    getter(DocP, 'doctype', () => ({ nodeType: 10, name: 'html', publicId: '', systemId: '' }));
    getter(DocP, 'scrollingElement', function () { return this.documentElement; });
    getter(DocP, 'fullscreenElement', () => null);
    getter(DocP, 'fullscreenEnabled', () => false);
    getter(DocP, 'pointerLockElement', () => null);
    getter(DocP, 'currentScript', () => N.currentScript());
    getter(DocP, 'timeline', () => ({ currentTime: performance.now() }));
    for (const [k, sel] of [['forms', 'form'], ['images', 'img'], ['links', 'a[href],area[href]'], ['scripts', 'script'],
                            ['anchors', 'a[name]'], ['embeds', 'embed'], ['plugins', 'embed']]) {
        getter(DocP, k, function () { return this.querySelectorAll(sel); });
    }
    hide(DocP, 'hasFocus', () => true);
    hide(DocP, 'contains', function (n) { return n === this || this.documentElement.contains(n); });
    hide(DocP, 'importNode', (n, deep) => n.cloneNode(!!deep));
    hide(DocP, 'adoptNode', (n) => { if (n.parentNode) n.parentNode.removeChild(n); return n; });
    hide(DocP, 'elementFromPoint', () => null);
    hide(DocP, 'elementsFromPoint', () => []);
    hide(DocP, 'execCommand', () => false);
    hide(DocP, 'queryCommandSupported', () => false);
    hide(DocP, 'queryCommandEnabled', () => false);
    hide(DocP, 'open', function () { return this; });
    hide(DocP, 'close', () => {});
    hide(DocP, 'getRootNode', function () { return this; });
    hide(DocP, 'appendChild', function (n) { return this.documentElement.appendChild(n); });
    hide(DocP, 'exitFullscreen', () => Promise.resolve());
    hide(DocP, 'createElementNS', function (ns, name) { return this.createElement(String(name).replace(/^.*:/, '')); });
    hide(DocP, 'createAttribute', (name) => ({ name: lower(name), value: '', nodeType: 2 }));
    hide(DocP, 'createRange', () => ({ setStart() {}, setEnd() {}, selectNode() {}, selectNodeContents() {},
                                       collapse() {}, getBoundingClientRect: () => ({ x: 0, y: 0, top: 0, left: 0, right: 0, bottom: 0, width: 0, height: 0 }),
                                       getClientRects: () => [], createContextualFragment: (html) => {
                                           const f = doc.createDocumentFragment();
                                           const t = doc.createElement('div');
                                           t.innerHTML = html;
                                           while (t.firstChild) f.appendChild(t.firstChild);
                                           return f;
                                       } }));
    hide(DocP, 'createTreeWalker', function (root, show, filter) {
        const all = [root, ...root.querySelectorAll('*')];
        let i = 0;
        return { root, currentNode: root, nextNode() { i++; this.currentNode = all[i] || null; return this.currentNode; } };
    });
    const EVENT_TYPES = { Event, Events: Event, HTMLEvents: Event, UIEvent, UIEvents: UIEvent, MouseEvent,
                          MouseEvents: MouseEvent, KeyboardEvent, CustomEvent, FocusEvent, InputEvent,
                          MessageEvent, PopStateEvent, HashChangeEvent };
    hide(DocP, 'createEvent', (type) => {
        const C = EVENT_TYPES[String(type)];
        if (!C) {
            throw new DOMException("Failed to execute 'createEvent' on 'Document': The provided event type ('" + type + "') is invalid.", 'NotSupportedError');
        }
        return new C('');
    });
    hide(DocP, 'implementation', { hasFeature: () => true, createHTMLDocument: (title) => new DOMParser().parseFromString('<title>' + (title || '') + '</title>', 'text/html') });

    /* A document of its own, as DOMParser makes one: a tree apart from the page's. */
    class DOMParser {
        parseFromString(html, type) {
            const root = doc.createElement('html');
            root.innerHTML = String(html);
            const find = (tag) => root.querySelector(tag);
            const d = Object.create(EventTarget.prototype);
            Object.assign(d, {
                nodeType: 9, documentElement: root, head: find('head') || root, body: find('body') || root,
                title: (find('title') || { textContent: '' }).textContent,
                querySelector: (s) => root.querySelector(s), querySelectorAll: (s) => root.querySelectorAll(s),
                getElementsByTagName: (s) => root.getElementsByTagName(s),
                getElementsByClassName: (s) => root.getElementsByClassName(s),
                getElementById: (id) => root.querySelector('#' + G.CSS.escape(id)),
                createElement: (t) => doc.createElement(t), createTextNode: (t) => doc.createTextNode(t),
                contentType: String(type || 'text/html'),
            });
            return d;
        }
    }
    hide(G, 'DOMParser', DOMParser);
    hide(G, 'XMLSerializer', class XMLSerializer { serializeToString(n) { return n.outerHTML || n.textContent || ''; } });

    /* -- nodes and elements ----------------------------------------------------------------------------------- */

    const NODE_TYPES = { ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, CDATA_SECTION_NODE: 4,
                         PROCESSING_INSTRUCTION_NODE: 7, COMMENT_NODE: 8, DOCUMENT_NODE: 9, DOCUMENT_TYPE_NODE: 10,
                         DOCUMENT_FRAGMENT_NODE: 11, DOCUMENT_POSITION_DISCONNECTED: 1, DOCUMENT_POSITION_PRECEDING: 2,
                         DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8,
                         DOCUMENT_POSITION_CONTAINED_BY: 16, DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC: 32 };
    Object.assign(Node, NODE_TYPES);
    for (const k of Object.keys(NODE_TYPES)) {
        hide(NodeP, k, NODE_TYPES[k]);
    }

    const toNode = (v) => (isNode(v) ? v : doc.createTextNode(String(v)));
    function nodesOf(args) {
        if (args.length === 1) {
            return toNode(args[0]);
        }
        const f = doc.createDocumentFragment();
        for (const a of args) {
            f.appendChild(toNode(a));
        }
        return f;
    }
    hide(NodeP, 'getRootNode', function () {
        let n = this;
        while (n.parentNode) {
            n = n.parentNode;
        }
        return n;
    });
    hide(NodeP, 'isSameNode', function (o) { return this === o; });
    hide(NodeP, 'isEqualNode', function (o) {
        return !!o && o.nodeType === this.nodeType && (this.nodeType === 1 ? this.outerHTML === o.outerHTML : this.textContent === o.textContent);
    });
    hide(NodeP, 'normalize', function () {});
    hide(NodeP, 'compareDocumentPosition', function (o) {
        if (o === this) {
            return 0;
        }
        const chain = (n) => { const c = []; for (; n; n = n.parentNode) c.unshift(n); return c; };
        const a = chain(this), b = chain(o);
        if (a[0] !== b[0]) {
            return 1 | 32;
        }
        let i = 0;
        while (i < a.length && i < b.length && a[i] === b[i]) {
            i++;
        }
        if (i === a.length) {
            return 16 | 4; /* o is inside this */
        }
        if (i === b.length) {
            return 8 | 2;
        }
        for (let n = a[i]; n; n = n.nextSibling) {
            if (n === b[i]) {
                return 4;
            }
        }
        return 2;
    });
    for (const P of [ElP, TextP]) {
        hide(P, 'remove', function () {
            if (this.parentNode) {
                this.parentNode.removeChild(this);
            }
        });
        hide(P, 'before', function (...a) { if (this.parentNode) this.parentNode.insertBefore(nodesOf(a), this); });
        hide(P, 'after', function (...a) { if (this.parentNode) this.parentNode.insertBefore(nodesOf(a), this.nextSibling); });
        hide(P, 'replaceWith', function (...a) { if (this.parentNode) this.parentNode.replaceChild(nodesOf(a), this); });
    }
    hide(ElP, 'append', function (...a) { if (a.length) this.appendChild(nodesOf(a)); });
    hide(ElP, 'prepend', function (...a) { if (a.length) this.insertBefore(nodesOf(a), this.firstChild); });
    hide(ElP, 'replaceChildren', function (...a) {
        while (this.firstChild) {
            this.removeChild(this.firstChild);
        }
        if (a.length) {
            this.appendChild(nodesOf(a));
        }
    });
    hide(DocP, 'append', function (...a) { this.documentElement.append(...a); });
    hide(DocP, 'prepend', function (...a) { this.documentElement.prepend(...a); });
    hide(ElP, 'hasAttributes', function () { return this.attributes.length > 0; });
    hide(ElP, 'getAttributeNS', function (ns, n) { return this.getAttribute(n); });
    hide(ElP, 'setAttributeNS', function (ns, n, v) { this.setAttribute(String(n).replace(/^.*:/, ''), v); });
    hide(ElP, 'removeAttributeNS', function (ns, n) { this.removeAttribute(n); });
    hide(ElP, 'hasAttributeNS', function (ns, n) { return this.hasAttribute(n); });
    hide(ElP, 'getAttributeNode', function (n) { const v = this.getAttribute(n); return v === null ? null : { name: lower(n), value: v, nodeType: 2 }; });
    hide(ElP, 'getClientRects', function () { return [this.getBoundingClientRect()]; });
    hide(ElP, 'scrollTo', function () {});
    hide(ElP, 'scrollBy', function () {});
    hide(ElP, 'scroll', function () {});
    hide(ElP, 'getAnimations', () => []);
    hide(ElP, 'animate', function () {
        return { finished: Promise.resolve(), ready: Promise.resolve(), cancel() {}, finish() {}, play() {}, pause() {},
                 reverse() {}, onfinish: null, playState: 'finished' };
    });
    hide(ElP, 'getContext', () => null);
    hide(ElP, 'toDataURL', () => 'data:,');
    hide(ElP, 'play', () => Promise.reject(new DOMException('Media is not supported here.', 'NotSupportedError')));
    hide(ElP, 'pause', () => {});
    hide(ElP, 'load', () => {});
    hide(ElP, 'canPlayType', () => '');
    hide(ElP, 'setPointerCapture', () => {});
    hide(ElP, 'releasePointerCapture', () => {});
    hide(ElP, 'requestFullscreen', () => Promise.reject(new TypeError('Fullscreen is not supported here.')));
    getter(ElP, 'offsetParent', function () { return this.parentNode ? doc.body : null; });
    getter(ElP, 'clientTop', () => 0);
    getter(ElP, 'clientLeft', () => 0);
    getter(ElP, 'isContentEditable', () => false);
    getter(ElP, 'contentEditable', () => 'inherit', () => {});
    getter(ElP, 'namespaceURI', () => 'http://www.w3.org/1999/xhtml');
    getter(ElP, 'prefix', () => null);
    getter(ElP, 'shadowRoot', () => null);
    getter(ElP, 'assignedSlot', () => null);
    getter(ElP, 'outerText', function () { return this.innerText; });
    getter(ElP, 'text', function () { return this.textContent; }, function (v) { this.textContent = v; });
    getter(ElP, 'content', function () {
        if (this.tagName !== 'TEMPLATE') {
            return undefined;
        }
        if (!this._content) {
            const f = doc.createDocumentFragment();
            for (const c of this.childNodes) {
                f.appendChild(c.cloneNode(true));
            }
            hide(this, '_content', f);
        }
        return this._content;
    });
    getter(TextP, 'length', function () { return this.data.length; });
    getter(TextP, 'wholeText', function () { return this.data; });
    hide(TextP, 'appendData', function (s) { this.data += String(s); });
    hide(TextP, 'insertData', function (i, s) { this.data = this.data.slice(0, i) + s + this.data.slice(i); });
    hide(TextP, 'deleteData', function (i, n) { this.data = this.data.slice(0, i) + this.data.slice(i + n); });
    hide(TextP, 'replaceData', function (i, n, s) { this.data = this.data.slice(0, i) + s + this.data.slice(i + n); });
    hide(TextP, 'substringData', function (i, n) { return this.data.substr(i, n); });
    hide(TextP, 'splitText', function (i) {
        const rest = doc.createTextNode(this.data.slice(i));
        this.data = this.data.slice(0, i);
        if (this.parentNode) {
            this.parentNode.insertBefore(rest, this.nextSibling);
        }
        return rest;
    });

    /* Attributes reflected as properties: strings, true/false by presence, numbers, and addresses made whole. */
    const reflect = (k, attr, kind, dflt) => getter(ElP, k, function () {
        const v = this.getAttribute(attr);
        switch (kind) {
        case 'bool': return v !== null;
        case 'num': { const n = parseInt(v, 10); return isNaN(n) ? dflt : n; }
        case 'url': {
            if (v === null) {
                return '';
            }
            try {
                return new URL(v, here).href;
            } catch (e) {
                return v;
            }
        }
        default: return v === null ? (dflt === undefined ? '' : dflt) : v;
        }
    }, function (v) {
        if (kind === 'bool') {
            if (v) {
                this.setAttribute(attr, '');
            } else {
                this.removeAttribute(attr);
            }
        } else {
            this.setAttribute(attr, String(v));
        }
    });
    for (const k of ['title', 'lang', 'dir', 'name', 'placeholder', 'alt', 'rel', 'target', 'accept', 'autocomplete',
                     'min', 'max', 'step', 'pattern', 'enctype', 'slot', 'role', 'download', 'media', 'charset',
                     'hreflang', 'referrerPolicy', 'loading', 'decoding', 'crossOrigin', 'integrity', 'nonce',
                     'inputMode', 'enterKeyHint', 'autocapitalize', 'accessKey', 'srcset', 'sizes', 'label', 'scope',
                     'headers', 'abbr', 'wrap', 'kind', 'srclang', 'useMap', 'shape', 'coords', 'poster', 'preload']) {
        reflect(k, lower(k), 'str');
    }
    for (const k of ['hidden', 'disabled', 'required', 'readOnly', 'multiple', 'autofocus', 'noValidate', 'defer',
                     'async', 'open', 'formNoValidate', 'noModule', 'reversed', 'controls', 'autoplay', 'loop',
                     'muted', 'playsInline', 'isMap', 'inert', 'draggable', 'spellcheck', 'translate']) {
        reflect(k, lower(k), 'bool');
    }
    for (const [k, d] of [['tabIndex', -1], ['maxLength', -1], ['minLength', -1], ['size', 20], ['cols', 20],
                          ['rows', 2], ['colSpan', 1], ['rowSpan', 1], ['start', 1], ['span', 1]]) {
        reflect(k, lower(k), 'num', d);
    }
    for (const k of ['href', 'src', 'action', 'cite', 'data', 'formAction', 'longDesc']) {
        reflect(k, lower(k), 'url');
    }
    reflect('htmlFor', 'for', 'str');
    reflect('httpEquiv', 'http-equiv', 'str');
    reflect('defaultChecked', 'checked', 'bool');
    getter(ElP, 'type', function () {
        const t = this.getAttribute('type');
        const tag = this.tagName;
        if (tag === 'INPUT') {
            return t ? lower(t) : 'text';
        }
        if (tag === 'BUTTON') {
            return t && ['submit', 'reset', 'button'].includes(lower(t)) ? lower(t) : 'submit';
        }
        if (tag === 'SELECT') {
            return this.multiple ? 'select-multiple' : 'select-one';
        }
        if (tag === 'TEXTAREA') {
            return 'textarea';
        }
        return t || '';
    }, function (v) { this.setAttribute('type', String(v)); });
    getter(ElP, 'method', function () { const m = lower(this.getAttribute('method') || 'get'); return m === 'post' || m === 'dialog' ? m : 'get'; },
           function (v) { this.setAttribute('method', String(v)); });
    for (const k of ['width', 'height']) {
        getter(ElP, k, function () {
            const v = parseInt(this.getAttribute(k), 10);
            if (!isNaN(v)) {
                return v;
            }
            return this.tagName === 'IMG' || this.tagName === 'CANVAS' || this.tagName === 'VIDEO' ? (k === 'width' ? this.offsetWidth : this.offsetHeight) : 0;
        }, function (v) { this.setAttribute(k, String(v)); });
    }
    for (const k of ['protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin']) {
        getter(ElP, k, function () {
            if (this.tagName !== 'A' && this.tagName !== 'AREA') {
                return undefined;
            }
            try {
                return new URL(this.getAttribute('href') || '', here)[k];
            } catch (e) {
                return '';
            }
        }, function (v) {
            const u = new URL(this.getAttribute('href') || '', here);
            u[k] = v;
            this.setAttribute('href', u.href);
        });
    }
    getter(ElP, 'complete', () => true);
    getter(ElP, 'naturalWidth', function () { return this.offsetWidth; });
    getter(ElP, 'naturalHeight', function () { return this.offsetHeight; });
    getter(ElP, 'currentSrc', function () { return this.src; });
    getter(ElP, 'form', function () {
        const id = this.getAttribute('form');
        return id ? doc.getElementById(id) : this.closest('form');
    });
    getter(ElP, 'elements', function () { return this.querySelectorAll('input,select,textarea,button,fieldset,output,object'); });
    getter(ElP, 'options', function () { return this.querySelectorAll('option'); });
    getter(ElP, 'selectedOptions', function () { return this.querySelectorAll('option').filter((o) => o.selected); });
    getter(ElP, 'labels', function () {
        const id = this.id;
        const out = id ? [...doc.querySelectorAll('label[for="' + id.replace(/["\\]/g, '\\$&') + '"]')] : [];
        const l = this.closest('label');
        if (l && !out.includes(l)) {
            out.push(l);
        }
        return out;
    });
    getter(ElP, 'control', function () {
        if (this.tagName !== 'LABEL') {
            return undefined;
        }
        const f = this.getAttribute('for');
        return f ? doc.getElementById(f) : this.querySelector('input,select,textarea,button');
    });
    getter(ElP, 'index', function () { return this.tagName === 'OPTION' && this.parentNode ? [...this.parentNode.querySelectorAll('option')].indexOf(this) : undefined; });
    getter(ElP, 'length', function () {
        return this.tagName === 'SELECT' ? this.querySelectorAll('option').length :
            this.tagName === 'FORM' ? this.elements.length : undefined;
    });
    hide(ElP, 'item', function (i) { return this.options[i] || null; });
    hide(ElP, 'add', function (opt, before) { this.insertBefore(opt, typeof before === 'number' ? this.options[before] || null : before || null); });
    getter(ElP, 'selectionStart', function () { return String(this.value || '').length; }, () => {});
    getter(ElP, 'selectionEnd', function () { return String(this.value || '').length; }, () => {});
    getter(ElP, 'selectionDirection', () => 'none', () => {});
    hide(ElP, 'select', function () { this.focus(); });
    hide(ElP, 'setSelectionRange', () => {});
    hide(ElP, 'setRangeText', function (s) { this.value = String(s); });
    hide(ElP, 'showModal', function () { this.setAttribute('open', ''); });
    hide(ElP, 'show', function () { this.setAttribute('open', ''); });
    hide(ElP, 'close', function (v) {
        if (this.tagName === 'DIALOG' && this.hasAttribute('open')) {
            this.removeAttribute('open');
            this.returnValue = v === undefined ? '' : String(v);
            send(this, new Event('close'));
        }
    });

    /* classList: the class attribute, as words. */
    const TOKENS = new WeakMap();
    class DOMTokenList {
        constructor(el, attr) {
            hide(this, '_el', el);
            hide(this, '_attr', attr);
        }
        _get() { return (this._el.getAttribute(this._attr) || '').split(/[\t\n\f\r ]+/).filter((w) => w !== ''); }
        _set(words) { this._el.setAttribute(this._attr, [...new Set(words)].join(' ')); }
        get length() { return this._get().length; }
        get value() { return this._el.getAttribute(this._attr) || ''; }
        set value(v) { this._el.setAttribute(this._attr, String(v)); }
        item(i) { const w = this._get(); return i >= 0 && i < w.length ? w[i] : null; }
        contains(t) { return this._get().includes(String(t)); }
        add(...ts) {
            const w = this._get();
            for (const t of ts.map(String)) {
                if (t === '' || /\s/.test(t)) {
                    throw new DOMException("Failed to execute 'add' on 'DOMTokenList': The token provided ('" + t + "') contains HTML space characters, which are not valid in tokens.", 'InvalidCharacterError');
                }
                if (!w.includes(t)) {
                    w.push(t);
                }
            }
            this._set(w);
        }
        remove(...ts) {
            const out = ts.map(String);
            const w = this._get().filter((x) => !out.includes(x));
            if (this._el.hasAttribute(this._attr)) {
                this._set(w);
            }
        }
        toggle(t, force) {
            t = String(t);
            const has = this.contains(t);
            const want = force === undefined ? !has : !!force;
            if (want && !has) {
                this.add(t);
            } else if (!want && has) {
                this.remove(t);
            }
            return want;
        }
        replace(a, b) {
            const w = this._get();
            const i = w.indexOf(String(a));
            if (i < 0) {
                return false;
            }
            w[i] = String(b);
            this._set(w);
            return true;
        }
        supports() { return true; }
        forEach(fn, self) { this._get().forEach((w, i) => fn.call(self, w, i, this)); }
        keys() { return this._get().keys(); }
        values() { return this._get().values(); }
        entries() { return this._get().entries(); }
        [Symbol.iterator]() { return this._get()[Symbol.iterator](); }
        toString() { return this.value; }
    }
    hide(G, 'DOMTokenList', DOMTokenList);
    for (const [k, attr] of [['classList', 'class'], ['relList', 'rel']]) {
        getter(ElP, k, function () {
            let byAttr = TOKENS.get(this);
            if (!byAttr) {
                byAttr = {};
                TOKENS.set(this, byAttr);
            }
            return byAttr[attr] || (byAttr[attr] = new DOMTokenList(this, attr));
        }, function (v) { this.setAttribute(attr, String(v)); });
    }

    /* Validation: required, pattern, lengths, numbers, e-mail addresses. */
    const VALIDITY = new WeakMap();
    function validity(el) {
        const v = String(el.value === undefined ? '' : el.value);
        const type = el.type;
        const custom = VALIDITY.get(el) || '';
        const r = { valueMissing: false, typeMismatch: false, patternMismatch: false, tooLong: false, tooShort: false,
                    rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false,
                    customError: custom !== '' };
        const field = el.tagName === 'INPUT' || el.tagName === 'TEXTAREA' || el.tagName === 'SELECT';
        if (field && !el.disabled && !['hidden', 'submit', 'reset', 'button', 'image'].includes(type)) {
            if (el.required) {
                r.valueMissing = type === 'checkbox' || type === 'radio' ?
                    (type === 'checkbox' ? !el.checked : !(el.form || doc).querySelectorAll('input[type=radio][name="' + el.name + '"]').some((x) => x.checked)) :
                    v === '';
            }
            if (v !== '') {
                if (type === 'email') {
                    r.typeMismatch = !/^[^\s@]+@[^\s@]+$/.test(v);
                } else if (type === 'url') {
                    r.typeMismatch = !URL.canParse(v);
                } else if (type === 'number' || type === 'range') {
                    const n = Number(v);
                    r.badInput = isNaN(n);
                    if (!isNaN(n)) {
                        const min = el.getAttribute('min'), max = el.getAttribute('max');
                        r.rangeUnderflow = min !== null && n < Number(min);
                        r.rangeOverflow = max !== null && n > Number(max);
                    }
                }
                const pattern = el.getAttribute('pattern');
                if (pattern !== null) {
                    try {
                        r.patternMismatch = !new RegExp('^(?:' + pattern + ')$').test(v);
                    } catch (e) { /* a pattern that is not one: no constraint */ }
                }
                if (el.maxLength >= 0 && v.length > el.maxLength) {
                    r.tooLong = true;
                }
                if (el.minLength >= 0 && v.length < el.minLength) {
                    r.tooShort = true;
                }
            }
        }
        r.valid = !Object.keys(r).some((k) => r[k]);
        return r;
    }
    getter(ElP, 'validity', function () { return validity(this); });
    getter(ElP, 'willValidate', function () { return /^(INPUT|SELECT|TEXTAREA|BUTTON)$/.test(this.tagName) && !this.disabled; });
    getter(ElP, 'validationMessage', function () {
        const r = validity(this);
        if (r.valid) return '';
        if (r.customError) return VALIDITY.get(this);
        if (r.valueMissing) return 'Please fill in this field.';
        if (r.typeMismatch) return this.type === 'email' ? 'Please enter an email address.' : 'Please enter a URL.';
        if (r.patternMismatch) return 'Please match the requested format.';
        if (r.tooShort) return 'Please lengthen this text to ' + this.minLength + ' characters or more.';
        if (r.tooLong) return 'Please shorten this text to ' + this.maxLength + ' characters or less.';
        if (r.rangeUnderflow) return 'Value must be greater than or equal to ' + this.min + '.';
        if (r.rangeOverflow) return 'Value must be less than or equal to ' + this.max + '.';
        return 'Please enter a valid value.';
    });
    hide(ElP, 'setCustomValidity', function (m) { VALIDITY.set(this, String(m)); });
    hide(ElP, 'checkValidity', function () {
        const els = this.tagName === 'FORM' ? [...this.elements] : [this];
        let ok = true;
        for (const el of els) {
            if (!validity(el).valid) {
                ok = false;
                send(el, new Event('invalid', { cancelable: true }));
            }
        }
        return ok;
    });
    hide(ElP, 'reportValidity', function () {
        const ok = this.checkValidity();
        if (!ok) {
            const bad = this.tagName === 'FORM' ? [...this.elements].find((el) => !validity(el).valid) : this;
            if (bad) {
                console.info('form: ' + (bad.name || bad.id || bad.tagName.toLowerCase()) + ': ' + bad.validationMessage);
                bad.focus();
            }
        }
        return ok;
    });

    /* Forms: submitting and resetting. */
    function submitForm(form, submitter) {
        if (!form) {
            return;
        }
        const validate = !form.noValidate && !(submitter && submitter.hasAttribute('formnovalidate'));
        if (validate && !form.reportValidity()) {
            return;
        }
        if (!send(form, new SubmitEvent('submit', { bubbles: true, cancelable: true, submitter: submitter || null }))) {
            return;
        }
        if (lower(form.getAttribute('method') || '') === 'dialog') {
            const d = form.closest('dialog');
            if (d) {
                d.close(submitter ? submitter.value : '');
            }
            return;
        }
        N.submit(submitter || form);
    }
    hide(ElP, 'submit', function () {
        if (this.tagName === 'FORM') {
            N.submit(this);
        }
    });
    hide(ElP, 'requestSubmit', function (submitter) {
        if (this.tagName === 'FORM') {
            submitForm(this, submitter || null);
        }
    });
    hide(ElP, 'reset', function () {
        if (this.tagName !== 'FORM' || !send(this, new Event('reset', { bubbles: true, cancelable: true }))) {
            return;
        }
        for (const el of this.elements) {
            if (el.tagName === 'INPUT' && (el.type === 'checkbox' || el.type === 'radio')) {
                el.checked = el.defaultChecked;
            } else if (el.tagName === 'INPUT' || el.tagName === 'TEXTAREA') {
                el.value = el.tagName === 'TEXTAREA' ? el.textContent : el.defaultValue;
            }
        }
    });

    /* -- the browser's own actions ------------------------------------------------------------------------ */

    let focused = null;
    const FOCUS_VALUE = new WeakMap();
    const isField = (el) => !!el && /^(INPUT|TEXTAREA|SELECT|BUTTON)$/.test(el.tagName);
    const isTextField = (el) => !!el && (el.tagName === 'TEXTAREA' ||
        (el.tagName === 'INPUT' && !['checkbox', 'radio', 'submit', 'reset', 'button', 'image', 'hidden', 'file', 'range', 'color'].includes(el.type)));

    function focusTo(el) {
        if (el === focused) {
            return;
        }
        const old = focused;
        focused = el;
        if (old) {
            if (isTextField(old) && FOCUS_VALUE.has(old) && FOCUS_VALUE.get(old) !== old.value) {
                send(old, new Event('change', { bubbles: true }));
            }
            send(old, new FocusEvent('blur', { relatedTarget: el, view: G }));
            send(old, new FocusEvent('focusout', { bubbles: true, relatedTarget: el, view: G }));
        }
        if (el) {
            FOCUS_VALUE.set(el, el.value);
            send(el, new FocusEvent('focus', { relatedTarget: old, view: G }));
            send(el, new FocusEvent('focusin', { bubbles: true, relatedTarget: old, view: G }));
        }
    }
    const cFocus = ElP.focus, cBlur = ElP.blur;
    hide(ElP, 'focus', function () {
        if (isField(this) || this.hasAttribute('tabindex') || (this.tagName === 'A' && this.hasAttribute('href'))) {
            cFocus.call(this);
            focusTo(this);
        }
    });
    hide(ElP, 'blur', function () {
        cBlur.call(this);
        if (focused === this) {
            focusTo(null);
        }
    });
    getter(DocP, 'activeElement', () => focused || doc.body);

    /* What a click does once the page's handlers have let it: user says the desktop already toggled a box. */
    function activate(t, ok, mods, user) {
        const type = t.tagName === 'INPUT' ? t.type : '';
        if (type === 'checkbox' || type === 'radio') {
            if (!ok) {
                if (user && type === 'checkbox') {
                    t.checked = !t.checked;
                }
                return;
            }
            send(t, new InputEvent('input', { bubbles: true }));
            send(t, new Event('change', { bubbles: true }));
            return;
        }
        if (t.tagName === 'SELECT' && user) {
            send(t, new InputEvent('input', { bubbles: true }));
            send(t, new Event('change', { bubbles: true }));
        }
        if (!ok) {
            return;
        }
        const a = t.closest('a[href],area[href]');
        if (a) {
            follow(a, mods);
            return;
        }
        const btn = t.closest('button,input[type=submit],input[type=image],input[type=reset]');
        if (btn && !btn.disabled) {
            const bt = btn.type;
            if (bt === 'submit' || bt === 'image') {
                submitForm(btn.form, btn);
            } else if (bt === 'reset' && btn.form) {
                btn.form.reset();
            }
            return;
        }
        const label = t.closest('label');
        if (label) {
            const c = label.control;
            if (c && c !== t && !label.contains(t.closest('input,select,textarea,button'))) {
                if (c.tagName === 'INPUT' && (c.type === 'checkbox' || c.type === 'radio')) {
                    c.click();
                } else {
                    c.focus();
                }
            }
        }
        const sum = t.closest('summary');
        if (sum && sum.parentNode && sum.parentNode.tagName === 'DETAILS') {
            sum.parentNode.open = !sum.parentNode.open;
            send(sum.parentNode, new Event('toggle'));
        }
    }

    function follow(a, mods) {
        const href = a.getAttribute('href');
        if (/^\s*javascript:/i.test(href)) {
            runJavascriptURL(href.trim());
            return;
        }
        let abs;
        try {
            abs = new URL(href, here).href;
        } catch (e) {
            return;
        }
        const target = lower(a.getAttribute('target') || '');
        if ((mods & 2) || target === '_blank') {
            N.navigate(abs, 4);
            return;
        }
        navigateTo(abs, 0);
    }

    function mouseInit(info, extra) {
        const mods = info ? info.mods : 0;
        return Object.assign({ bubbles: true, cancelable: true, view: G, detail: 1,
                               clientX: info ? info.x : 0, clientY: info ? info.y : 0, pageX: info ? info.x : 0,
                               pageY: info ? info.pageY : 0, screenX: info ? info.x : 0, screenY: info ? info.y : 0,
                               ctrlKey: !!(mods & 2), shiftKey: !!(mods & 1), altKey: !!(mods & 4),
                               metaKey: !!(mods & 8), button: 0 }, extra);
    }

    function userClick(t, info) {
        t = t || doc.body;
        if (!t) {
            return;
        }
        if (t.nodeType === 3) {
            t = t.parentNode;
        }
        focusTo(isField(t) ? t : null);
        const down = mouseInit(info, { buttons: 1 }), up = mouseInit(info, { buttons: 0 });
        send(t, new PointerEvent('pointerdown', down));
        send(t, new MouseEvent('mousedown', down));
        send(t, new PointerEvent('pointerup', up));
        send(t, new MouseEvent('mouseup', up));
        const ok = send(t, new PointerEvent('click', up));
        activate(t, ok, info ? info.mods : 0, true);
    }

    hide(ElP, 'click', function () {
        if (this.disabled) {
            return;
        }
        const type = this.tagName === 'INPUT' ? this.type : '';
        const box = type === 'checkbox' || type === 'radio';
        const was = this.checked;
        if (box) {
            this.checked = type === 'radio' ? true : !was;
        }
        const ok = dispatch(this, new PointerEvent('click', mouseInit(null, { detail: 0 })));
        if (box && !ok) {
            this.checked = was;
            return;
        }
        activate(this, ok, 0, false);
    });

    const KEY_CODES = { Enter: 13, Backspace: 8, Tab: 9, Escape: 27, ' ': 32, ArrowLeft: 37, ArrowUp: 38,
                        ArrowRight: 39, ArrowDown: 40, Delete: 46, Home: 36, End: 35, PageUp: 33, PageDown: 34,
                        Insert: 45, ';': 186, '=': 187, ',': 188, '-': 189, '.': 190, '/': 191, '`': 192, '[': 219,
                        '\\': 220, ']': 221, "'": 222 };
    function keyCode(key) {
        if (key in KEY_CODES) {
            return KEY_CODES[key];
        }
        if (/^F\d+$/.test(key)) {
            return 111 + Number(key.slice(1));
        }
        if (key.length === 1) {
            return key.toUpperCase().charCodeAt(0);
        }
        return 0;
    }
    function keyCodeName(key) {
        if (/^[a-z]$/i.test(key)) {
            return 'Key' + key.toUpperCase();
        }
        if (/^\d$/.test(key)) {
            return 'Digit' + key;
        }
        return { ' ': 'Space', '-': 'Minus', '=': 'Equal', ',': 'Comma', '.': 'Period', '/': 'Slash', ';': 'Semicolon',
                 "'": 'Quote', '[': 'BracketLeft', ']': 'BracketRight', '\\': 'Backslash', '`': 'Backquote' }[key] || key;
    }

    function userKey(t, info) {
        const key = info.text;
        const target = t || focused || doc.body;
        if (!target) {
            return;
        }
        const kc = keyCode(key), mods = info.mods;
        const init = { key, code: keyCodeName(key), keyCode: kc, which: kc, bubbles: true, cancelable: true, view: G,
                       ctrlKey: !!(mods & 2), shiftKey: !!(mods & 1) || (key.length === 1 && key !== key.toLowerCase()),
                       altKey: !!(mods & 4), metaKey: !!(mods & 8) };
        const ok = send(target, new KeyboardEvent('keydown', init));
        const printable = key.length === 1 || /^[\u0080-\uFFFF]$/.test(key);
        if (printable && ok) {
            send(target, new KeyboardEvent('keypress', Object.assign({}, init, { charCode: key.charCodeAt(0), keyCode: key.charCodeAt(0), which: key.charCodeAt(0) })));
        }
        if (t && isTextField(t) && (printable || key === 'Backspace' || key === 'Delete' || (key === 'Enter' && t.tagName === 'TEXTAREA'))) {
            send(t, new InputEvent('input', { bubbles: true, data: printable ? key : null,
                                              inputType: printable ? 'insertText' : key === 'Enter' ? 'insertLineBreak' : 'deleteContentBackward' }));
        }
        if (key === 'Enter' && ok && t && t.tagName === 'INPUT' && isTextField(t)) {
            /* Implicit submission: as if its form's first submit button were pressed. */
            const form = t.form;
            if (form) {
                const btn = form.querySelector('button:not([type]),button[type=submit],input[type=submit],input[type=image]');
                if (btn && !btn.disabled) {
                    btn.click();
                } else if (!btn) {
                    submitForm(form, null);
                }
            }
        }
        send(target, new KeyboardEvent('keyup', init));
    }

    /* -- observers and the rest ---------------------------------------------------------------------------- */

    class MutationObserver {
        constructor(cb) { hide(this, '_cb', cb); }
        observe() {}
        disconnect() {}
        takeRecords() { return []; }
    }
    hide(G, 'MutationObserver', MutationObserver);
    hide(G, 'WebKitMutationObserver', MutationObserver);
    /* Told once, soon after it is asked: everything is in view, at the size it was laid out. */
    function onceObserver(name, entry) {
        const C = { [name]: class {
            constructor(cb, opts) {
                hide(this, '_cb', cb);
                hide(this, '_on', new Set());
                this.root = opts && opts.root || null;
                this.rootMargin = opts && opts.rootMargin || '0px';
                this.thresholds = [0];
            }
            observe(el) {
                if (this._on.has(el)) {
                    return;
                }
                this._on.add(el);
                G.setTimeout(() => {
                    if (this._on.has(el)) {
                        try {
                            this._cb.call(this, [entry(el)], this);
                        } catch (e) {
                            reportError(e);
                        }
                    }
                }, 0);
            }
            unobserve(el) { this._on.delete(el); }
            disconnect() { this._on.clear(); }
            takeRecords() { return []; }
        } }[name];
        hide(G, name, C);
    }
    onceObserver('IntersectionObserver', (el) => {
        const r = el.getBoundingClientRect();
        return { target: el, isIntersecting: true, intersectionRatio: 1, boundingClientRect: r, intersectionRect: r,
                 rootBounds: null, time: performance.now() };
    });
    onceObserver('ResizeObserver', (el) => {
        const r = el.getBoundingClientRect();
        const size = [{ inlineSize: r.width, blockSize: r.height }];
        return { target: el, contentRect: r, borderBoxSize: size, contentBoxSize: size, devicePixelContentBoxSize: size };
    });
    hide(G, 'PerformanceObserver', class PerformanceObserver { observe() {} disconnect() {} static get supportedEntryTypes() { return []; } });

    const registry = new Map();
    hide(G, 'customElements', {
        define(name, cls) { registry.set(String(name), cls); },
        get(name) { return registry.get(String(name)); },
        whenDefined(name) { return Promise.resolve(registry.get(String(name))); },
        upgrade() {},
    });

    class MessagePort extends EventTarget {
        constructor() {
            super();
            this.onmessage = null;
            hide(this, '_other', null);
        }
        postMessage(data) {
            const to = this._other;
            const copy = structuredClone(data);
            if (to) {
                G.setTimeout(() => send(to, new MessageEvent('message', { data: copy })), 0);
            }
        }
        start() {}
        close() { this._other = null; }
    }
    class MessageChannel {
        constructor() {
            this.port1 = new MessagePort();
            this.port2 = new MessagePort();
            this.port1._other = this.port2;
            this.port2._other = this.port1;
        }
    }
    hide(G, 'MessagePort', MessagePort);
    hide(G, 'MessageChannel', MessageChannel);

    hide(G, 'Image', function Image(w, h) {
        const img = doc.createElement('img');
        if (w !== undefined) img.width = w;
        if (h !== undefined) img.height = h;
        return img;
    });
    G.Image.prototype = ElP;
    hide(G, 'Option', function Option(text, value, defaultSelected, selected) {
        const o = doc.createElement('option');
        if (text !== undefined) o.textContent = String(text);
        if (value !== undefined) o.setAttribute('value', String(value));
        if (defaultSelected) o.setAttribute('selected', '');
        if (selected) o.selected = true;
        return o;
    });
    G.Option.prototype = ElP;
    /* A picture made by a script is never fetched: it says it has loaded, so what waits for it goes on. */
    const imgSrc = Object.getOwnPropertyDescriptor(ElP, 'src');
    getter(ElP, 'src', imgSrc.get, function (v) {
        imgSrc.set.call(this, v);
        if (this.tagName === 'IMG' && !this.isConnected) {
            G.setTimeout(() => send(this, new Event('load')), 0);
        }
    });

    const listProto = Object.getPrototypeOf(doc.querySelectorAll('nyrf-none'));
    ctor('NodeList', listProto);
    ctor('HTMLCollection', listProto);
    ctor('NamedNodeMap', listProto);
    ctor('CharacterData', TextP);
    ctor('ShadowRoot', ElP);
    ctor('HTMLMediaElement', ElP);
    ctor('HTMLAudioElement', ElP);
    ctor('HTMLDialogElement', ElP);
    ctor('HTMLDetailsElement', ElP);
    {
        /* window instanceof Window, and EventTarget's methods from where they are on a browser's window. */
        const WindowP = Object.create(EventTarget.prototype);
        try {
            Object.setPrototypeOf(G, WindowP);
        } catch (e) { /* a global that will not change its prototype keeps Object's */ }
        ctor('Window', WindowP);
    }
    hide(G, 'getComputedStyle', ((c) => function getComputedStyle(el, pseudo) {
        const s = c(el);
        hide(s, 'getPropertyValue', function (p) {
            const k = String(p).replace(/-([a-z])/g, (m, ch) => ch.toUpperCase());
            return this[k] === undefined ? '' : String(this[k]);
        });
        return s;
    })(G.getComputedStyle));

    /* -- the browser's calls ---------------------------------------------------------------------------- */

    function setReady(state) {
        readyState = state;
        send(doc, new Event('readystatechange'));
    }

    N.onInput = function (type, target, info) {
        switch (type) {
        case 'DOMContentLoaded':
            setReady('interactive');
            performance.timing.domContentLoadedEventEnd = Date.now();
            send(doc, new Event('DOMContentLoaded', { bubbles: true }));
            break;
        case 'load': {
            setReady('complete');
            for (const img of doc.querySelectorAll('img')) {
                send(img, new Event('load'));
            }
            const ev = new Event('load');
            ev.target = doc;
            ev.isTrusted = true;
            fire(G, ev, 2);
            ev.target = doc;
            performance.timing.loadEventEnd = Date.now();
            send(G, new Event('pageshow'));
            break;
        }
        case 'element':
            send(target, new Event(info));
            break;
        case 'click':
            userClick(target, info);
            break;
        case 'keydown':
            userKey(target, info);
            break;
        case 'scroll':
            send(doc, new Event('scroll', { bubbles: true }));
            break;
        case 'resize':
            send(G, new UIEvent('resize', { view: G }));
            mediaChanged();
            break;
        default:
            break;
        }
    };

    N.onTurn = function () {
        if (web) {
            N.storeSave(false, JSON.stringify(localStorage));
        }
    };
})(__nyrf);
