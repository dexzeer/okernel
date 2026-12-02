// okai Web API prelude: the browser environment for page scripts, written in
// JS on top of the C natives in wjs.c / wjs_dom.c (the `W` object). Compiled
// once per document realm; called as (function (W, G) {...})(natives, global)
// and returns the hooks object the C side drives (event dispatch, timers,
// fetch completions, lifecycle events).
(function (W, G) {
'use strict';

const hidden = (o, name, value) =>
    Object.defineProperty(o, name, { value, writable: true, configurable: true, enumerable: false });
const accessor = (o, name, get, set) =>
    Object.defineProperty(o, name, { get, set, configurable: true, enumerable: true });
const methods = (o, table) => { for (const k of Object.keys(table)) hidden(o, k, table[k]); };
const str = v => (v === null || v === undefined) ? String(v) : String(v);
const illegal = () => { throw new TypeError('Illegal constructor'); };
function report(e, where) {
    try {
        let msg = (e && e.stack) ? (String(e) + '\n' + e.stack) : String(e);
        W.log(3, 'Uncaught ' + msg + (where ? ' [' + where + ']' : ''));
    } catch (_) { W.log(3, 'Uncaught (unprintable error)'); }
    try {
        // Chrome's ErrorEvent: message = "Uncaught " + "Name: message"; filename/lineno/colno
        // come from the error's own first stack frame (no frames: the document URL, 0/0).
        let file = '', line = 0, col = 0;
        const st = e && typeof e.stack === 'string' ? e.stack : '';
        for (const ln of st.split('\n')) {
            if (ln.indexOf(' at ') < 0) continue;
            const m = /((?:https?:\/\/|blob:|data:)[^()\s]+):(\d+):(\d+)/.exec(ln);
            if (m) { file = m[1]; line = +m[2]; col = +m[3]; break; }
        }
        if (!file) file = W.docURL();
        const msg = String(e && e.message || e);
        const name = e && e.name || 'Error';
        const ev = new ErrorEvent('error', {
            message: 'Uncaught ' + name + (msg ? ': ' + msg : ''),
            filename: file, lineno: line, colno: col, error: e,
        });
        dispatch(G, ev);
    } catch (_) {}
}

// ---------------------------------------------------------------- DOMException
class DOMException extends Error {
    constructor(message, name) { super(message === undefined ? '' : String(message)); this.name = name || 'Error'; }
    get code() { return { IndexSizeError: 1, HierarchyRequestError: 3, NotFoundError: 8, NotSupportedError: 9,
        InvalidStateError: 11, SyntaxError: 12, InvalidCharacterError: 5, NetworkError: 19, AbortError: 20,
        TimeoutError: 23, DataCloneError: 25, SecurityError: 18 }[this.name] || 0; }
}

// ---------------------------------------------------------------- events
const LISTENERS = new WeakMap();   // target -> Map(type -> [{cb, capture, once, passive}])
const HANDLERS = new WeakMap();    // target -> Map(type -> fn)  (onclick = ...)
const INLINE = new WeakMap();      // element -> Map(type -> {src, fn})
const XMLNS = new WeakMap();       // element of an XML document -> its namespace URI

class Event {
    constructor(type, init) {
        if (arguments.length < 1) throw new TypeError('Event: type required');
        init = init || {};
        hidden(this, '_type', String(type));
        hidden(this, '_flags', 0);
        this.bubbles = !!init.bubbles;
        this.cancelable = !!init.cancelable;
        this.composed = !!init.composed;
        this.defaultPrevented = false;
        this.eventPhase = 0;
        this.target = null;
        this.currentTarget = null;
        this.isTrusted = false;
        this.timeStamp = W.now();
        hidden(this, '_stop', 0);
        hidden(this, '_passive', false);
    }
    get type() { return this._type; }
    get srcElement() { return this.target; }
    get returnValue() { return !this.defaultPrevented; }
    set returnValue(v) { if (!v) this.preventDefault(); }
    get cancelBubble() { return this._stop > 0; }
    set cancelBubble(v) { if (v) this._stop = Math.max(this._stop, 1); }
    preventDefault() { if (this.cancelable && !this._passive) this.defaultPrevented = true; }
    stopPropagation() { this._stop = Math.max(this._stop, 1); }
    stopImmediatePropagation() { this._stop = 2; }
    composedPath() { return this._path ? this._path.slice() : []; }
    initEvent(type, bubbles, cancelable) {
        this._type = String(type); this.bubbles = !!bubbles; this.cancelable = !!cancelable;
    }
}
Event.NONE = 0; Event.CAPTURING_PHASE = 1; Event.AT_TARGET = 2; Event.BUBBLING_PHASE = 3;
// WebIDL members are enumerable (class syntax makes them non-enumerable): libraries copy events with for-in. video.js's
// fixEvent() builds its event that way; without 'type' every media event reached no handler and the player stayed paused.
for (const k of Object.getOwnPropertyNames(Event.prototype)) {
    if (k === 'constructor') continue;
    const d = Object.getOwnPropertyDescriptor(Event.prototype, k);
    d.enumerable = true;
    Object.defineProperty(Event.prototype, k, d);
}

class CustomEvent extends Event {
    constructor(type, init) { super(type, init); this.detail = init && init.detail !== undefined ? init.detail : null; }
    initCustomEvent(type, b, c, detail) { this.initEvent(type, b, c); this.detail = detail; }
}
class UIEvent extends Event {
    constructor(type, init) { super(type, init); init = init || {}; this.view = init.view || null; this.detail = init.detail | 0; }
}
class MouseEvent extends UIEvent {
    constructor(type, init) {
        super(type, init); init = init || {};
        for (const k of ['screenX', 'screenY', 'clientX', 'clientY', 'button', 'buttons', 'movementX', 'movementY'])
            this[k] = +init[k] || 0;
        for (const k of ['ctrlKey', 'shiftKey', 'altKey', 'metaKey']) this[k] = !!init[k];
        this.relatedTarget = init.relatedTarget || null;
    }
    get pageX() { return this.clientX + G.scrollX; }
    get pageY() { return this.clientY + G.scrollY; }
    get x() { return this.clientX; }
    get y() { return this.clientY; }
    get offsetX() { return this.clientX; }
    get offsetY() { return this.clientY; }
    get which() { return this.button + 1; }
    getModifierState() { return false; }
}
class PointerEvent extends MouseEvent {
    constructor(type, init) { super(type, init); init = init || {}; this.pointerId = init.pointerId || 1; this.pointerType = init.pointerType || 'mouse'; this.isPrimary = true; this.width = 1; this.height = 1; this.pressure = 0; }
}
class WheelEvent extends MouseEvent {
    constructor(type, init) { super(type, init); init = init || {}; this.deltaX = +init.deltaX || 0; this.deltaY = +init.deltaY || 0; this.deltaZ = 0; this.deltaMode = 0; }
}
class KeyboardEvent extends UIEvent {
    constructor(type, init) {
        super(type, init); init = init || {};
        this.key = init.key || ''; this.code = init.code || ''; this.location = 0; this.repeat = !!init.repeat;
        this.isComposing = false;
        for (const k of ['ctrlKey', 'shiftKey', 'altKey', 'metaKey']) this[k] = !!init[k];
        this.keyCode = init.keyCode | 0; this.charCode = init.charCode | 0;
    }
    get which() { return this.keyCode; }
    getModifierState() { return false; }
}
class FocusEvent extends UIEvent { constructor(t, i) { super(t, i); this.relatedTarget = (i && i.relatedTarget) || null; } }
class InputEvent extends UIEvent { constructor(t, i) { super(t, i); i = i || {}; this.data = i.data === undefined ? null : i.data; this.inputType = i.inputType || ''; this.isComposing = false; } }
class ErrorEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.message = i.message || ''; this.filename = i.filename || ''; this.lineno = i.lineno | 0; this.colno = i.colno | 0; this.error = i.error; } }
class ProgressEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.lengthComputable = !!i.lengthComputable; this.loaded = i.loaded || 0; this.total = i.total || 0; } }
class MessageEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.data = i.data; this.origin = i.origin || ''; this.lastEventId = ''; this.source = i.source || null; this.ports = i.ports ? Array.from(i.ports) : []; } }
class PopStateEvent extends Event { constructor(t, i) { super(t, i); this.state = i && i.state !== undefined ? i.state : null; } }
class HashChangeEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.oldURL = i.oldURL || ''; this.newURL = i.newURL || ''; } }
class PageTransitionEvent extends Event { constructor(t, i) { super(t, i); this.persisted = !!(i && i.persisted); } }
class SubmitEvent extends Event { constructor(t, i) { super(t, i); this.submitter = (i && i.submitter) || null; } }
class StorageEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.key = i.key || null; this.oldValue = i.oldValue || null; this.newValue = i.newValue || null; this.url = i.url || ''; this.storageArea = i.storageArea || null; } }
class AnimationEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.animationName = i.animationName || ''; this.elapsedTime = 0; } }
class TransitionEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.propertyName = i.propertyName || ''; this.elapsedTime = 0; } }
class PromiseRejectionEvent extends Event { constructor(t, i) { super(t, i); i = i || {}; this.promise = i.promise; this.reason = i.reason; } }
class TouchEvent extends UIEvent { constructor(t, i) { super(t, i); this.touches = []; this.targetTouches = []; this.changedTouches = []; } }
class CompositionEvent extends UIEvent { constructor(t, i) { super(t, i); this.data = (i && i.data) || ''; } }
class ClipboardEvent extends Event { constructor(t, i) { super(t, i); this.clipboardData = null; } }

function EventTarget() {}
function listenerOpts(opts) {
    if (typeof opts === 'boolean') return { capture: opts, once: false, passive: false, signal: null };
    opts = opts || {};
    return { capture: !!opts.capture, once: !!opts.once, passive: !!opts.passive, signal: opts.signal || null };
}
// WebIDL: a null/undefined `this` (bare `addEventListener(...)` in strict or
// module code) means the global object.
methods(EventTarget.prototype, {
    addEventListener(type, cb, opts) {
        if (this == null) return G.addEventListener(type, cb, opts);
        if (cb === null || cb === undefined) return;
        const o = listenerOpts(opts);
        if (o.signal && o.signal.aborted) return;
        type = String(type);
        let m = LISTENERS.get(this);
        if (!m) { m = new Map(); LISTENERS.set(this, m); }
        let list = m.get(type);
        if (!list) { list = []; m.set(type, list); }
        for (const l of list) if (l.cb === cb && l.capture === o.capture) return;
        const rec = { cb, capture: o.capture, once: o.once, passive: o.passive, removed: false };
        list.push(rec);
        if (o.signal) o.signal.addEventListener('abort', () => this.removeEventListener(type, cb, o.capture));
        if (this === G && (type === 'load' || type === 'DOMContentLoaded')) lateLifecycle(type, rec);
    },
    removeEventListener(type, cb, opts) {
        if (this == null) return G.removeEventListener(type, cb, opts);
        const capture = listenerOpts(opts).capture;
        const m = LISTENERS.get(this);
        const list = m && m.get(String(type));
        if (!list) return;
        for (let i = 0; i < list.length; i++)
            if (list[i].cb === cb && list[i].capture === capture) { list[i].removed = true; list.splice(i, 1); return; }
    },
    dispatchEvent(ev) {
        if (!(ev instanceof Event)) throw new TypeError('dispatchEvent: not an Event');
        return dispatch(this == null ? G : this, ev);
    }
});

function parentForEvent(t, ev) {
    if (t === G) return null;
    if (t === document) return ev._type === 'load' ? null : G;
    if (t instanceof Node) {
        const p = W.parent(t);
        if (p) return p;
        return null;
    }
    return null;
}

function inlineHandler(t, type) {
    if (!(t instanceof Element) && t !== G && t !== document) return null;
    let src;
    if (t === G || t === document) {
        // <body onload=...> handlers are window handlers
        const b = document.body;
        if (t === G && b && /^(load|unload|beforeunload|resize|scroll|hashchange|popstate|message|pageshow|pagehide|error)$/.test(type))
            src = W.getAttr(b, 'on' + type);
        if (src === null || src === undefined) return null;
    } else {
        src = W.getAttr(t, 'on' + type);
        if (src === null) return null;
    }
    let m = INLINE.get(t);
    if (!m) { m = new Map(); INLINE.set(t, m); }
    let rec = m.get(type);
    if (!rec || rec.src !== src) {
        let fn = null;
        try { fn = new Function('event', src); } catch (e) { report(e, 'on' + type + ' attribute'); }
        rec = { src, fn };
        m.set(type, rec);
    }
    return rec.fn;
}

function invoke(t, ev, phase) {
    ev.currentTarget = t;
    ev.eventPhase = phase;
    const m = LISTENERS.get(t);
    const list = m && m.get(ev._type);
    if (list && list.length) {
        for (const l of list.slice()) {
            if (l.removed) continue;
            if (phase === 1 && !l.capture) continue;
            if (phase === 3 && l.capture) continue;
            if (l.once) t.removeEventListener(ev._type, l.cb, l.capture);
            ev._passive = l.passive;
            try {
                if (typeof l.cb === 'function') l.cb.call(t, ev);
                else if (l.cb && typeof l.cb.handleEvent === 'function') l.cb.handleEvent(ev);
            } catch (e) { report(e, ev._type + ' listener'); }
            ev._passive = false;
            if (ev._stop === 2) return;
        }
    }
    if (phase !== 1) {
        const hm = HANDLERS.get(t);
        let h = hm && hm.get(ev._type);
        if (h === undefined) h = inlineHandler(t, ev._type);
        if (typeof h === 'function') {
            let r;
            try {
                r = (ev._type === 'error' && t === G && ev instanceof ErrorEvent)
                    ? h.call(t, ev.message, ev.filename, ev.lineno, ev.colno, ev.error)
                    : h.call(t, ev);
            } catch (e) { report(e, 'on' + ev._type); }
            if (r === false && ev._type !== 'mouseover' && ev._type !== 'error') ev.preventDefault();
            if (ev._type === 'beforeunload' && typeof r === 'string') ev.preventDefault();
        }
    }
}

// window.event: the event currently being dispatched in this realm (nested dispatch: the innermost).
// Turnstile reads it inside listeners; it used to be hard-coded undefined.
const CUR_EVENTS = [];
function dispatch(target, ev) {
    ev.target = target;
    const path = [target];
    for (let n = parentForEvent(target, ev); n; n = parentForEvent(n, ev)) path.push(n);
    hidden(ev, '_path', path);
    ev._stop = 0;
    CUR_EVENTS.push(ev);
    try {
        for (let i = path.length - 1; i > 0 && !ev._stop; i--) invoke(path[i], ev, 1);
        if (!ev._stop) invoke(target, ev, 2);
        if (ev.bubbles) for (let i = 1; i < path.length && !ev._stop; i++) invoke(path[i], ev, 3);
    } finally {
        CUR_EVENTS.pop();
    }
    ev.eventPhase = 0;
    ev.currentTarget = null;
    return !ev.defaultPrevented;
}

// on<event> handler properties on elements, document and window
const EVENT_NAMES = ['abort', 'animationend', 'animationiteration', 'animationstart', 'auxclick', 'beforeinput',
    'beforeunload', 'blur', 'cancel', 'change', 'click', 'close', 'contextmenu', 'copy', 'cut', 'dblclick', 'drag',
    'dragend', 'dragenter', 'dragleave', 'dragover', 'dragstart', 'drop', 'error', 'focus', 'focusin', 'focusout',
    'hashchange', 'input', 'invalid', 'keydown', 'keypress', 'keyup', 'load', 'loadeddata', 'loadedmetadata',
    'loadend', 'loadstart', 'message', 'messageerror', 'open', 'mousedown', 'mouseenter', 'mouseleave', 'mousemove', 'mouseout',
    'mouseover', 'mouseup', 'offline', 'online', 'pagehide', 'pageshow', 'paste', 'pause', 'play', 'playing',
    'pointercancel', 'pointerdown', 'pointerenter', 'pointerleave', 'pointermove', 'pointerout', 'pointerover',
    'pointerup', 'popstate', 'progress', 'readystatechange', 'reset', 'resize', 'scroll', 'scrollend', 'select',
    'selectionchange', 'storage', 'canplay', 'canplaythrough', 'durationchange', 'emptied', 'ended', 'ratechange', 'seeked',
    'seeking', 'stalled', 'suspend', 'volumechange', 'waiting', 'sourceopen', 'sourceended', 'sourceclose', 'updatestart',
    'update', 'updateend', 'addsourcebuffer', 'removesourcebuffer', 'submit', 'timeupdate', 'toggle', 'touchcancel', 'touchend', 'touchmove',
    'touchstart', 'transitionend', 'unload', 'visibilitychange', 'wheel'];
function defineHandlers(proto, names) {
    for (const name of names || EVENT_NAMES) {
        Object.defineProperty(proto, 'on' + name, {
            configurable: true, enumerable: true,
            get() { const m = HANDLERS.get(this); const h = m && m.get(name); return h === undefined ? (inlineHandler(this, name) || null) : h; },
            set(fn) {
                let m = HANDLERS.get(this);
                if (!m) { m = new Map(); HANDLERS.set(this, m); }
                m.set(name, typeof fn === 'function' ? fn : null);
                if (this === G && name === 'load' && typeof fn === 'function') lateLifecycle('load', { cb: fn, handler: true });
            }
        });
    }
}

// ---------------------------------------------------------------- DOM classes
function Node() { illegal(); }
Node.prototype = Object.create(EventTarget.prototype, { constructor: { value: Node, writable: true, configurable: true } });
Object.setPrototypeOf(Node, EventTarget);
const NODE_CONSTS = { ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, CDATA_SECTION_NODE: 4,
    PROCESSING_INSTRUCTION_NODE: 7, COMMENT_NODE: 8, DOCUMENT_NODE: 9, DOCUMENT_TYPE_NODE: 10,
    DOCUMENT_FRAGMENT_NODE: 11, DOCUMENT_POSITION_DISCONNECTED: 1, DOCUMENT_POSITION_PRECEDING: 2,
    DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8, DOCUMENT_POSITION_CONTAINED_BY: 16,
    DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC: 32 };
for (const k of Object.keys(NODE_CONSTS)) { Node[k] = NODE_CONSTS[k]; Node.prototype[k] = NODE_CONSTS[k]; }

function sub(name, parent, ctor) {
    const C = ctor || function () { illegal(); };
    Object.defineProperty(C, 'name', { value: name });
    C.prototype = Object.create(parent.prototype, { constructor: { value: C, writable: true, configurable: true } });
    Object.setPrototypeOf(C, parent);
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true });
    G[name] = C;
    return C;
}
const CharacterData = sub('CharacterData', Node);
const Text = sub('Text', CharacterData, function Text(data) {
    if (!new.target) illegal();
    return W.createText(data === undefined ? '' : String(data));
});
const Comment = sub('Comment', CharacterData, function Comment(data) {
    if (!new.target) illegal();
    return W.createComment(data === undefined ? '' : String(data));
});
const CDATASection = sub('CDATASection', Text);
sub('ProcessingInstruction', CharacterData);   // never created from HTML; feature checks read its prototype
const Element = sub('Element', Node);
const DocumentFragment = sub('DocumentFragment', Node, function DocumentFragment() {
    if (!new.target) illegal();
    return W.createFragment();
});
const ShadowRoot = sub('ShadowRoot', DocumentFragment, function ShadowRoot(host, mode) {
    // The engine keeps shadow content in the light tree (the host's own children) so
    // layout, hit testing and the iframe slots see it, but the API has to look real:
    // widget scripts feature-detect `x instanceof ShadowRoot`, read `.host` and query
    // the root for their own element. Turnstile's watchdog deletes the widget when
    // that check fails, so a bare host element is not enough.
    if (!new.target) illegal();
    const f = W.createFragment();
    Object.setPrototypeOf(f, ShadowRoot.prototype);
    hidden(f, '_host', host);
    hidden(f, '_mode', mode);
    return f;
});
{
    const P = ShadowRoot.prototype;
    accessor(P, 'host', function () { return this._host; });
    accessor(P, 'mode', function () { return this._mode; });
    accessor(P, 'innerHTML', function () { return this._host.innerHTML; }, function (v) { this._host.innerHTML = v; });
    accessor(P, 'childNodes', function () { return this._host.childNodes; });
    accessor(P, 'children', function () { return this._host.children; });
    accessor(P, 'firstChild', function () { return this._host.firstChild; });
    accessor(P, 'lastChild', function () { return this._host.lastChild; });
    accessor(P, 'firstElementChild', function () { return this._host.firstElementChild; });
    accessor(P, 'lastElementChild', function () { return this._host.lastElementChild; });
    accessor(P, 'childElementCount', function () { return this._host.childElementCount; });
    accessor(P, 'textContent', function () { return this._host.textContent; }, function (v) { this._host.textContent = v; });
    accessor(P, 'isConnected', function () { return this._host.isConnected; });
    accessor(P, 'ownerDocument', function () { return (this._host && this._host.ownerDocument) || document; });
    accessor(P, 'activeElement', function () { const d = (this._host && this._host.ownerDocument) || document; return d.activeElement; });
    hidden(P, 'getRootNode', function () { return this; });
    hidden(P, 'contains', function (n) { return n === this._host || this._host.contains(n); });
    hidden(P, 'getElementById', function (id) { return this._host.querySelector('#' + cssEscape(String(id))); });
    hidden(P, 'hasChildNodes', function () { return this._host.hasChildNodes(); });
    for (const m of ['appendChild', 'insertBefore', 'removeChild', 'replaceChild', 'append', 'prepend',
                     'querySelector', 'querySelectorAll', 'addEventListener', 'removeEventListener',
                     'dispatchEvent', 'elementFromPoint'])
        hidden(P, m, function (...a) { return this._host[m](...a); });
}
const Document = sub('Document', Node);
const HTMLDocument = sub('HTMLDocument', Document);
const DocumentType = sub('DocumentType', Node);
const Attr = sub('Attr', Node);

// custom elements state (used by the HTMLElement constructor)
const CE_BY_NAME = new Map(), CE_BY_CTOR = new Map(), CE_WAIT = new Map();
let ceUpgrading = null;

const HTMLElement = sub('HTMLElement', Element, function HTMLElement() {
    if (!new.target) illegal();
    if (ceUpgrading) {
        const el = ceUpgrading;
        ceUpgrading = null;
        Object.setPrototypeOf(el, new.target.prototype);
        return el;
    }
    const name = CE_BY_CTOR.get(new.target);
    if (!name) illegal();
    const el = W.create(name, 0);
    Object.setPrototypeOf(el, new.target.prototype);
    return el;
});
const SVGElement = sub('SVGElement', Element);
const SVGGraphicsElement = sub('SVGGraphicsElement', SVGElement);
const SVGSVGElement = sub('SVGSVGElement', SVGGraphicsElement);
const MathMLElement = sub('MathMLElement', Element);
const HTMLUnknownElement = sub('HTMLUnknownElement', HTMLElement);

const PROTO_BY_TAG = Object.create(null);
function htmlSub(name, tags) {
    const C = sub(name, HTMLElement);
    for (const t of tags) PROTO_BY_TAG[t] = C.prototype;
    return C;
}
const HTMLAnchorElement = htmlSub('HTMLAnchorElement', ['a']);
const HTMLAreaElement = htmlSub('HTMLAreaElement', ['area']);
const HTMLBodyElement = htmlSub('HTMLBodyElement', ['body']);
const HTMLBRElement = htmlSub('HTMLBRElement', ['br']);
const HTMLButtonElement = htmlSub('HTMLButtonElement', ['button']);
const HTMLCanvasElement = htmlSub('HTMLCanvasElement', ['canvas']);
const HTMLDivElement = htmlSub('HTMLDivElement', ['div']);
const HTMLDListElement = htmlSub('HTMLDListElement', ['dl']);
const HTMLDetailsElement = htmlSub('HTMLDetailsElement', ['details']);
const HTMLDialogElement = htmlSub('HTMLDialogElement', ['dialog']);
const HTMLFieldSetElement = htmlSub('HTMLFieldSetElement', ['fieldset']);
const HTMLFormElement = htmlSub('HTMLFormElement', ['form']);
const HTMLHeadElement = htmlSub('HTMLHeadElement', ['head']);
const HTMLHeadingElement = htmlSub('HTMLHeadingElement', ['h1', 'h2', 'h3', 'h4', 'h5', 'h6']);
const HTMLHRElement = htmlSub('HTMLHRElement', ['hr']);
const HTMLHtmlElement = htmlSub('HTMLHtmlElement', ['html']);
const HTMLIFrameElement = htmlSub('HTMLIFrameElement', ['iframe']);
const HTMLImageElement = htmlSub('HTMLImageElement', ['img']);
const HTMLInputElement = htmlSub('HTMLInputElement', ['input']);
const HTMLLabelElement = htmlSub('HTMLLabelElement', ['label']);
const HTMLLegendElement = htmlSub('HTMLLegendElement', ['legend']);
const HTMLLIElement = htmlSub('HTMLLIElement', ['li']);
const HTMLLinkElement = htmlSub('HTMLLinkElement', ['link']);
const HTMLMapElement = htmlSub('HTMLMapElement', ['map']);
const HTMLMetaElement = htmlSub('HTMLMetaElement', ['meta']);
const HTMLMediaElement = sub('HTMLMediaElement', HTMLElement);
const HTMLMeterElement = htmlSub('HTMLMeterElement', ['meter']);
const HTMLModElement = htmlSub('HTMLModElement', ['ins', 'del']);
const HTMLOListElement = htmlSub('HTMLOListElement', ['ol']);
const HTMLOptGroupElement = htmlSub('HTMLOptGroupElement', ['optgroup']);
const HTMLOptionElement = htmlSub('HTMLOptionElement', ['option']);
const HTMLOutputElement = htmlSub('HTMLOutputElement', ['output']);
const HTMLParagraphElement = htmlSub('HTMLParagraphElement', ['p']);
const HTMLPictureElement = htmlSub('HTMLPictureElement', ['picture']);
const HTMLPreElement = htmlSub('HTMLPreElement', ['pre', 'listing', 'xmp']);
const HTMLProgressElement = htmlSub('HTMLProgressElement', ['progress']);
const HTMLQuoteElement = htmlSub('HTMLQuoteElement', ['q', 'blockquote']);
const HTMLScriptElement = htmlSub('HTMLScriptElement', ['script']);
const HTMLSelectElement = htmlSub('HTMLSelectElement', ['select']);
const HTMLSlotElement = htmlSub('HTMLSlotElement', ['slot']);
const HTMLSourceElement = htmlSub('HTMLSourceElement', ['source']);
const HTMLSpanElement = htmlSub('HTMLSpanElement', ['span']);
const HTMLStyleElement = htmlSub('HTMLStyleElement', ['style']);
const HTMLTableElement = htmlSub('HTMLTableElement', ['table']);
const HTMLTableCaptionElement = htmlSub('HTMLTableCaptionElement', ['caption']);
const HTMLTableCellElement = htmlSub('HTMLTableCellElement', ['td', 'th']);
const HTMLTableColElement = htmlSub('HTMLTableColElement', ['col', 'colgroup']);
const HTMLTableRowElement = htmlSub('HTMLTableRowElement', ['tr']);
const HTMLTableSectionElement = htmlSub('HTMLTableSectionElement', ['tbody', 'thead', 'tfoot']);
const HTMLTemplateElement = htmlSub('HTMLTemplateElement', ['template']);
const HTMLTextAreaElement = htmlSub('HTMLTextAreaElement', ['textarea']);
const HTMLTimeElement = htmlSub('HTMLTimeElement', ['time']);
const HTMLTitleElement = htmlSub('HTMLTitleElement', ['title']);
const HTMLUListElement = htmlSub('HTMLUListElement', ['ul']);
const HTMLVideoElement = sub('HTMLVideoElement', HTMLMediaElement);
const HTMLAudioElement = sub('HTMLAudioElement', HTMLMediaElement);
PROTO_BY_TAG.video = HTMLVideoElement.prototype;
PROTO_BY_TAG.audio = HTMLAudioElement.prototype;
const HTMLEmbedElement = htmlSub('HTMLEmbedElement', ['embed']);
const HTMLObjectElement = htmlSub('HTMLObjectElement', ['object']);
const HTMLBaseElement = htmlSub('HTMLBaseElement', ['base']);
const HTMLDataElement = htmlSub('HTMLDataElement', ['data']);
const HTMLDataListElement = htmlSub('HTMLDataListElement', ['datalist']);
const HTMLMenuElement = htmlSub('HTMLMenuElement', ['menu']);
const HTMLTrackElement = htmlSub('HTMLTrackElement', ['track']);
const HTMLFrameSetElement = htmlSub('HTMLFrameSetElement', ['frameset']);
const KNOWN_HTML = new Set(('abbr address article aside b bdi bdo cite code dd dfn dt em figcaption figure footer ' +
    'header hgroup i kbd main mark nav noscript rp rt ruby s samp search section small strong sub summary sup u var ' +
    'wbr center big tt strike font nobr acronym').split(' '));

// C asks for the prototype of a fresh wrapper
function protoFor(name, ns, type) {
    if (type === 1) {
        if (ns === 1) return name === 'svg' ? SVGSVGElement.prototype : SVGGraphicsElement.prototype;
        if (ns === 2) return MathMLElement.prototype;
        if (ns === 3) return Element.prototype;          // an element of an XML document
        const p = PROTO_BY_TAG[name];
        if (p) return p;
        // custom elements start as HTMLElement: the upgrade runs the
        // constructor and switches the prototype (never skip construction)
        if (name.indexOf('-') > 0 || KNOWN_HTML.has(name)) return HTMLElement.prototype;
        return HTMLUnknownElement.prototype;
    }
    if (type === 3) return Text.prototype;
    if (type === 8) return Comment.prototype;
    if (type === 9) return HTMLDocument.prototype;
    if (type === 11) return DocumentFragment.prototype;
    return Node.prototype;
}

// ---------------------------------------------------------------- collections
function makeList(arr, Cls) {
    Object.setPrototypeOf(arr, Cls.prototype);
    return arr;
}
class NodeList extends Array {
    item(i) { return this[i] === undefined ? null : this[i]; }
    static get [Symbol.species]() { return Array; }
}
class HTMLCollection extends Array {
    item(i) { return this[i] === undefined ? null : this[i]; }
    namedItem(n) { for (const e of this) if (e.id === n || e.getAttribute('name') === n) return e; return null; }
    static get [Symbol.species]() { return Array; }
}
G.NodeList = NodeList;
G.HTMLCollection = HTMLCollection;
const nodeList = a => makeList(a, NodeList);
const htmlCollection = a => makeList(a, HTMLCollection);

// ---------------------------------------------------------------- Node
function toNode(v) {
    if (v instanceof Node) return v;
    return W.createText(String(v));
}
function nodesToNode(args) {
    if (args.length === 1) return toNode(args[0]);
    const f = W.createFragment();
    for (const a of args) W.insert(f, toNode(a), null);
    return f;
}
function isAncestor(a, b) {   // a is an inclusive ancestor of b
    for (let n = b; n; n = W.parent(n)) if (n === a) return true;
    return false;
}
function preInsert(parent, node, ref) {
    if (!(node instanceof Node)) throw new TypeError("Failed to execute 'insert': parameter is not of type 'Node'.");
    if (isAncestor(node, parent)) throw new DOMException('The new child element contains the parent.', 'HierarchyRequestError');
    if (ref && W.parent(ref) !== parent) throw new DOMException('The node before which the new node is to be inserted is not a child of this node.', 'NotFoundError');
    if (ref === node) ref = W.next(node);
    const frag = W.ntype(node) === 11;
    const moved = frag ? W.children(node) : [node];
    const wasConnected = frag ? [] : (ceActive && W.connected(node) ? [node] : []);
    if (wasConnected.length) ceDisconnect(node);
    W.insert(parent, node, ref || null);
    if (ceActive && W.connected(parent)) for (const n of moved) ceConnect(n);
    return node;
}
methods(Node.prototype, {
    appendChild(c) { return preInsert(this, c, null); },
    insertBefore(c, ref) { return preInsert(this, c, ref || null); },
    removeChild(c) {
        if (!(c instanceof Node) || W.parent(c) !== this) throw new DOMException('The node to be removed is not a child of this node.', 'NotFoundError');
        const wasConnected = ceActive && W.connected(c);
        W.remove(c);
        if (wasConnected) ceDisconnect(c);
        return c;
    },
    replaceChild(nc, old) {
        if (!(old instanceof Node) || W.parent(old) !== this) throw new DOMException('The node to be replaced is not a child of this node.', 'NotFoundError');
        if (nc === old) return old;
        const ref = W.next(old);
        this.removeChild(old);
        preInsert(this, nc, ref === nc ? W.next(nc) : ref);
        return old;
    },
    hasChildNodes() { return W.first(this) !== null; },
    contains(o) { return o instanceof Node ? isAncestor(this, o) : false; },
    cloneNode(deep) {
        const c = W.clone(this, !!deep);
        if (ceActive && c && W.ntype(c) === 1) ceUpgradeTree(c);
        return c;
    },
    isEqualNode(o) { return o instanceof Node && W.html(this, 1) === W.html(o, 1); },
    isSameNode(o) { return this === o; },
    getRootNode() { let n = this; for (let p; (p = W.parent(n)); n = p); return n; },
    normalize() {
        let c = W.first(this);
        while (c) {
            const next = W.next(c);
            if (W.ntype(c) === 3) {
                let t = W.data(c), n = next;
                while (n && W.ntype(n) === 3) { t += W.data(n); const nn = W.next(n); W.remove(n); n = nn; }
                if (t === '') W.remove(c); else W.setData(c, t);
                c = n;
                continue;
            }
            if (W.ntype(c) === 1) c.normalize();
            c = next;
        }
    },
    compareDocumentPosition(o) {
        if (o === this) return 0;
        const chain = n => { const a = []; for (; n; n = W.parent(n)) a.unshift(n); return a; };
        const a = chain(this), b = chain(o);
        if (a[0] !== b[0]) return 1 | 32 | 2;
        let i = 0;
        while (i < a.length && i < b.length && a[i] === b[i]) i++;
        if (i === a.length) return 4 | 16;           // o is a descendant
        if (i === b.length) return 2 | 8;            // o is an ancestor
        // siblings under a[i-1]: which comes first?
        for (let s = W.next(a[i]); s; s = W.next(s)) if (s === b[i]) return 4;
        return 2;
    },
    lookupNamespaceURI() { return null; },
    isDefaultNamespace() { return false; }
});
accessor(Node.prototype, 'nodeType', function () { return W.ntype(this); });
accessor(Node.prototype, 'nodeName', function () {
    const t = W.ntype(this);
    if (t === 1) { const n = W.name(this); return W.ns(this) === 0 ? n.toUpperCase() : n; }
    return t === 3 ? '#text' : t === 8 ? '#comment' : t === 9 ? '#document' : '#document-fragment';
});
accessor(Node.prototype, 'nodeValue', function () { const t = W.ntype(this); return t === 3 || t === 8 ? W.data(this) : null; },
    function (v) { const t = W.ntype(this); if (t === 3 || t === 8) setCD(this, v === null ? '' : String(v)); });
accessor(Node.prototype, 'textContent', function () {
    const t = W.ntype(this);
    if (t === 9) return null;
    return t === 3 || t === 8 ? W.data(this) : W.text(this);
}, function (v) {
    const t = W.ntype(this);
    v = v === null || v === undefined ? '' : String(v);
    if (t === 3 || t === 8) setCD(this, v);
    else if (t === 1 || t === 11) W.setText(this, v);
});
accessor(Node.prototype, 'parentNode', function () { return W.parent(this); });
accessor(Node.prototype, 'parentElement', function () { const p = W.parent(this); return p && W.ntype(p) === 1 ? p : null; });
accessor(Node.prototype, 'childNodes', function () { return nodeList(W.children(this)); });
accessor(Node.prototype, 'firstChild', function () { return W.first(this); });
accessor(Node.prototype, 'lastChild', function () { return W.last(this); });
accessor(Node.prototype, 'nextSibling', function () { return W.next(this); });
accessor(Node.prototype, 'previousSibling', function () { return W.prev(this); });
accessor(Node.prototype, 'ownerDocument', function () { return W.ntype(this) === 9 ? null : document; });
accessor(Node.prototype, 'isConnected', function () { return W.connected(this); });
accessor(Node.prototype, 'baseURI', function () { return W.baseURL(); });

// ParentNode / ChildNode mixins
const ParentNode = {
    append(...n) { if (n.length) preInsert(this, nodesToNode(n), null); },
    prepend(...n) { if (n.length) preInsert(this, nodesToNode(n), W.first(this)); },
    replaceChildren(...n) {
        for (let c; (c = W.first(this));) this.removeChild(c);
        if (n.length) preInsert(this, nodesToNode(n), null);
    },
    querySelector(sel) { return W.query(this, String(sel), false); },
    querySelectorAll(sel) { return nodeList(W.query(this, String(sel), true)); },
    getElementsByTagName(tag) {
        tag = String(tag);
        // HTML elements match the lowercased name; elements of an XML document match exactly
        if (tag === '*') return htmlCollection(W.query(this, '*', true));
        return htmlCollection(W.byTag(this, W.ns(this) === 3 ? tag : tag.toLowerCase()));
    },
    getElementsByClassName(cls) {
        const parts = String(cls).trim().split(/\s+/).filter(Boolean);
        if (!parts.length) return htmlCollection([]);
        return htmlCollection(W.query(this, parts.map(p => '.' + cssEscape(p)).join(''), true));
    },
    getElementsByTagNameNS(ns, tag) { return this.getElementsByTagName(tag); }
};
const ChildNode = {
    remove() { const p = W.parent(this); if (p) p.removeChild(this); },
    before(...n) { const p = W.parent(this); if (p && n.length) preInsert(p, nodesToNode(n), this); },
    after(...n) { const p = W.parent(this); if (p && n.length) preInsert(p, nodesToNode(n), W.next(this)); },
    replaceWith(...n) {
        const p = W.parent(this);
        if (!p) return;
        const next = W.next(this);
        p.removeChild(this);
        if (n.length) preInsert(p, nodesToNode(n), next);
    }
};
for (const P of [Element.prototype, Document.prototype, DocumentFragment.prototype]) {
    methods(P, ParentNode);
    accessor(P, 'children', function () { return htmlCollection(W.children(this).filter(c => W.ntype(c) === 1)); });
    accessor(P, 'childElementCount', function () { let n = 0; for (let c = W.first(this); c; c = W.next(c)) if (W.ntype(c) === 1) n++; return n; });
    accessor(P, 'firstElementChild', function () { for (let c = W.first(this); c; c = W.next(c)) if (W.ntype(c) === 1) return c; return null; });
    accessor(P, 'lastElementChild', function () { for (let c = W.last(this); c; c = W.prev(c)) if (W.ntype(c) === 1) return c; return null; });
}
methods(DocumentFragment.prototype, { getElementById(id) { return W.query(this, '#' + cssEscape(String(id)), false); } });
for (const P of [Element.prototype, CharacterData.prototype]) {
    methods(P, ChildNode);
    accessor(P, 'nextElementSibling', function () { for (let c = W.next(this); c; c = W.next(c)) if (W.ntype(c) === 1) return c; return null; });
    accessor(P, 'previousElementSibling', function () { for (let c = W.prev(this); c; c = W.prev(c)) if (W.ntype(c) === 1) return c; return null; });
}

// CharacterData / Text
accessor(CharacterData.prototype, 'data', function () { return W.data(this); }, function (v) { setCD(this, String(v)); });
accessor(CharacterData.prototype, 'length', function () { return W.data(this).length; });
methods(CharacterData.prototype, {
    appendData(s) { setCD(this, W.data(this) + s); },
    insertData(o, s) { const d = W.data(this); setCD(this, d.slice(0, o) + s + d.slice(o)); },
    deleteData(o, n) { const d = W.data(this); setCD(this, d.slice(0, o) + d.slice(o + n)); },
    replaceData(o, n, s) { const d = W.data(this); setCD(this, d.slice(0, o) + s + d.slice(o + n)); },
    substringData(o, n) { return W.data(this).substr(o, n); }
});
accessor(Text.prototype, 'wholeText', function () { return W.data(this); });
methods(Text.prototype, {
    splitText(off) {
        const d = W.data(this);
        W.setData(this, d.slice(0, off));
        const t = W.createText(d.slice(off));
        const p = W.parent(this);
        if (p) W.insert(p, t, W.next(this));
        return t;
    }
});

// ---------------------------------------------------------------- Element
function cssEscape(s) {
    s = String(s);
    let out = '';
    for (let i = 0; i < s.length; i++) {
        const c = s.charCodeAt(i);
        if (c === 0) { out += '�'; continue; }
        if ((c >= 1 && c <= 31) || c === 127 || (i === 0 && c >= 48 && c <= 57) ||
            (i === 1 && c >= 48 && c <= 57 && s.charCodeAt(0) === 45)) { out += '\\' + c.toString(16) + ' '; continue; }
        if (i === 0 && c === 45 && s.length === 1) { out += '\\-'; continue; }
        if (c >= 128 || c === 45 || c === 95 || (c >= 48 && c <= 57) || (c >= 65 && c <= 90) || (c >= 97 && c <= 122)) { out += s[i]; continue; }
        out += '\\' + s[i];
    }
    return out;
}
const lname = (el, n) => W.ns(el) === 0 ? String(n).toLowerCase() : String(n);
methods(Element.prototype, {
    getAttribute(n) { return W.getAttr(this, lname(this, n)); },
    getAttributeNS(ns, n) { return W.getAttr(this, lname(this, n)); },
    setAttribute(n, v) { setAttr(this, lname(this, n), String(v)); },
    setAttributeNS(ns, n, v) { const i = String(n).indexOf(':'); setAttr(this, lname(this, i >= 0 ? String(n).slice(i + 1) : n), String(v)); },
    removeAttribute(n) { setAttr(this, lname(this, n), null); },
    removeAttributeNS(ns, n) { setAttr(this, lname(this, n), null); },
    hasAttribute(n) { return W.getAttr(this, lname(this, n)) !== null; },
    hasAttributeNS(ns, n) { return W.getAttr(this, lname(this, n)) !== null; },
    hasAttributes() { return W.attrNames(this).length > 0; },
    getAttributeNames() { return W.attrNames(this); },
    toggleAttribute(n, force) {
        n = lname(this, n);
        const has = W.getAttr(this, n) !== null;
        if (force === undefined ? has : !force) { if (has) setAttr(this, n, null); return false; }
        if (!has) setAttr(this, n, '');
        return true;
    },
    getAttributeNode(n) { const v = this.getAttribute(n); return v === null ? null : makeAttr(this, lname(this, n)); },
    setAttributeNode(a) { this.setAttribute(a.name, a.value); return null; },
    matches(sel) { return W.matches(this, String(sel)); },
    webkitMatchesSelector(sel) { return W.matches(this, String(sel)); },
    closest(sel) {
        sel = String(sel);
        for (let n = this; n && W.ntype(n) === 1; n = W.parent(n)) if (W.matches(n, sel)) return n;
        return null;
    },
    insertAdjacentHTML(pos, html) {
        pos = String(pos).toLowerCase();
        const ctx = (pos === 'beforebegin' || pos === 'afterend') ? W.parent(this) : this;
        if (!ctx) throw new DOMException('no parent', 'NoModificationAllowedError');
        const f = W.parseHTML(String(html), ctx);
        insertAdjacent(this, pos, f);
    },
    insertAdjacentElement(pos, el) { return insertAdjacent(this, String(pos).toLowerCase(), el) ? el : null; },
    insertAdjacentText(pos, text) { insertAdjacent(this, String(pos).toLowerCase(), W.createText(String(text))); },
    getBoundingClientRect() { return rectOf(this); },
    getClientRects() { const r = W.rect(this); return r ? [rectOf(this)] : []; },
    scrollIntoView(arg) {
        const r = W.rect(this);
        if (!r) return;
        const v = W.view();
        let y = r[1];
        if (arg && typeof arg === 'object' && arg.block === 'center') y = r[1] - (v[1] - r[3]) / 2;
        else if (arg === false || (arg && arg.block === 'end')) y = r[1] + r[3] - v[1];
        W.scroll(Math.max(0, y | 0));
    },
    scrollIntoViewIfNeeded() { this.scrollIntoView(); },
    scrollTo() {}, scroll() {}, scrollBy() {},
    focus() { W.focus(this, 1); },
    blur() { W.focus(this, 0); },
    click() { dispatchClick(this); },
    attachShadow(init) {
        // shadow content lives in the light tree (see the ShadowRoot class): the root
        // object is real API-wise, its tree operations delegate to this host element
        const mode = init && init.mode === 'open' ? 'open' : 'closed';
        const root = new ShadowRoot(this, mode);
        hidden(this, '_shadow', root);
        return root;
    },
    animate() { return { finished: Promise.resolve(), cancel() {}, play() {}, pause() {}, finish() {}, addEventListener() {}, onfinish: null }; },
    getAnimations() { return []; },
    requestFullscreen() { return Promise.reject(new DOMException('not supported', 'NotSupportedError')); },
    setPointerCapture() {}, releasePointerCapture() {}, hasPointerCapture() { return false; },
    checkVisibility() { return !!W.rect(this); },
    computedStyleMap() { return new Map(); }
});
function insertAdjacent(el, pos, node) {
    const p = W.parent(el);
    if (pos === 'beforebegin') { if (!p) return false; preInsert(p, node, el); }
    else if (pos === 'afterbegin') preInsert(el, node, W.first(el));
    else if (pos === 'beforeend') preInsert(el, node, null);
    else if (pos === 'afterend') { if (!p) return false; preInsert(p, node, W.next(el)); }
    else throw new DOMException('bad position', 'SyntaxError');
    return true;
}
// Text/comment data changes are 'characterData' mutations (Polymer's microtask scheduler flips a text node watched by a
// MutationObserver to run its queue: without delivery every debounced render, YouTube's ps-dom-if, waits forever).
function setCD(node, v) {
    const old = moActive ? W.data(node) : null;
    W.setData(node, v);
    if (moActive) moRecord('characterData', node, null, old);
}
function setAttr(el, name, value) {
    const old = W.getAttr(el, name);
    if (value === null) { if (old === null) return; W.removeAttr(el, name); }
    else W.setAttr(el, name, value);
    if (ceActive) ceAttrChanged(el, name, old, value);
    if (moActive) moRecord('attributes', el, name, old);
}
class DOMRectReadOnly {
    constructor(x, y, w, h) { this.x = +x || 0; this.y = +y || 0; this.width = +w || 0; this.height = +h || 0; }
    get top() { return Math.min(this.y, this.y + this.height); }
    get left() { return Math.min(this.x, this.x + this.width); }
    get right() { return Math.max(this.x, this.x + this.width); }
    get bottom() { return Math.max(this.y, this.y + this.height); }
    toJSON() { return { x: this.x, y: this.y, width: this.width, height: this.height, top: this.top, left: this.left, right: this.right, bottom: this.bottom }; }
    static fromRect(r) { r = r || {}; return new this(r.x, r.y, r.width, r.height); }
}
class DOMRect extends DOMRectReadOnly {}
G.DOMRect = DOMRect; G.DOMRectReadOnly = DOMRectReadOnly;
function rectOf(el) {
    const r = W.rect(el);
    if (!r) return new DOMRect(0, 0, 0, 0);
    return new DOMRect(r[0], r[1] - W.view()[2], r[2], r[3]);
}
accessor(Element.prototype, 'tagName', function () { return this.nodeName; });
accessor(Element.prototype, 'localName', function () { const n = W.name(this), i = W.ns(this) === 3 ? n.indexOf(':') : -1; return i >= 0 ? n.slice(i + 1) : n; });
accessor(Element.prototype, 'prefix', function () { const n = W.name(this), i = W.ns(this) === 3 ? n.indexOf(':') : -1; return i >= 0 ? n.slice(0, i) : null; });
accessor(Element.prototype, 'namespaceURI', function () {
    const ns = W.ns(this);
    if (ns === 3) { const u = XMLNS.get(this); return u === undefined ? null : u; }
    return ['http://www.w3.org/1999/xhtml', 'http://www.w3.org/2000/svg', 'http://www.w3.org/1998/Math/MathML'][ns];
});
const reflect = (P, prop, attr) => accessor(P, prop,
    function () { const v = W.getAttr(this, attr); return v === null ? '' : v; },
    function (v) { setAttr(this, attr, String(v)); });
const reflectBool = (P, prop, attr) => accessor(P, prop,
    function () { return W.getAttr(this, attr) !== null; },
    function (v) { setAttr(this, attr, v ? '' : null); });
const reflectURL = (P, prop, attr) => accessor(P, prop,
    function () { const v = W.getAttr(this, attr); if (v === null) return ''; const r = W.resolve(v); return r === null ? v : r; },
    function (v) { setAttr(this, attr, String(v)); });
const reflectInt = (P, prop, attr, dflt) => accessor(P, prop,
    function () { const v = parseInt(W.getAttr(this, attr), 10); return isNaN(v) ? dflt : v; },
    function (v) { setAttr(this, attr, String(v | 0)); });
reflect(Element.prototype, 'id', 'id');
reflect(Element.prototype, 'className', 'class');
reflect(Element.prototype, 'slot', 'slot');
accessor(Element.prototype, 'attributes', function () {
    const a = W.attrNames(this).map(n => makeAttr(this, n));
    a.getNamedItem = n => { n = lname(this, n); return a.find(x => x.name === n) || null; };
    a.item = i => a[i] || null;
    for (const at of a) if (!(at.name in a)) Object.defineProperty(a, at.name, { value: at, enumerable: false });
    return a;
});
function makeAttr(el, name) {
    const a = Object.create(Attr.prototype);
    Object.defineProperties(a, {
        name: { value: name, enumerable: true }, localName: { value: name }, nodeName: { value: name },
        ownerElement: { value: el }, specified: { value: true }, namespaceURI: { value: null }, prefix: { value: null },
        value: { get() { const v = W.getAttr(el, name); return v === null ? '' : v; }, set(v) { setAttr(el, name, String(v)); }, enumerable: true },
        nodeValue: { get() { return W.getAttr(el, name); } }
    });
    return a;
}
accessor(Element.prototype, 'innerHTML', function () { return W.html(this, 0); }, function (v) {
    const s = v === null ? '' : String(v);
    if (ceActive || moActive) for (let c; (c = W.first(this));) this.removeChild(c);
    W.setHTML(this, s);
    if (ceActive) for (let c = W.first(this); c; c = W.next(c)) ceUpgradeTree(c, W.connected(this));
});
accessor(Element.prototype, 'outerHTML', function () { return W.html(this, 1); }, function (v) {
    const p = W.parent(this);
    if (!p) return;
    const f = W.parseHTML(String(v), p);
    preInsert(p, f, this);
    p.removeChild(this);
});
accessor(Element.prototype, 'classList', function () { return tokenList(this, 'class'); });
accessor(Element.prototype, 'part', function () { return tokenList(this, 'part'); });
// spec: host.shadowRoot exposes only OPEN roots; a closed root returns null (Turnstile's
// api.js builds its widget in a closed root and probes exactly this)
accessor(Element.prototype, 'shadowRoot', function () { return this._shadow && this._shadow._mode === 'open' ? this._shadow : null; });
accessor(Element.prototype, 'assignedSlot', function () { return null; });
for (const [p, i] of [['clientWidth', 2], ['clientHeight', 3], ['offsetWidth', 2], ['offsetHeight', 3], ['scrollWidth', 2], ['scrollHeight', 3]])
    accessor(Element.prototype, p, function () {
        if (this === document.documentElement && (p === 'clientWidth' || p === 'clientHeight')) return W.view()[i - 2];
        if (this === document.documentElement && (p === 'scrollHeight')) return W.view()[4];
        if (p === 'scrollWidth' || p === 'scrollHeight') { const e = W.scrollExt(this); if (e) return e[p === 'scrollWidth' ? 0 : 1]; }
        const r = W.rect(this); return r ? Math.round(r[i]) : 0;
    });
accessor(Element.prototype, 'clientTop', function () { return 0; });
accessor(Element.prototype, 'clientLeft', function () { return 0; });
// CSSOM View: offsetParent is null for <body>, <html>, a fixed box and an element without a box; otherwise the nearest positioned
// ancestor, a td/th/table ancestor of a static element, or <body>. Loops like `while (el.offsetParent) el = el.offsetParent`
// (video.js findPosition, jQuery offset) end at null - a constant <body> made them spin until the script budget killed them.
function offsetParentOf(el) {
    if (el === document.body || el === document.documentElement || !W.rect(el)) return null;
    const b = W.cbox(el);
    if (!b || b[0] === 3) return null;
    for (let p = W.parent(el); p && W.ntype(p) === 1; p = W.parent(p)) {
        if (p === document.body) return p;
        const pb = W.cbox(p);
        if (!pb) return null;
        if (pb[0] !== 0) return p;
        if (b[0] === 0 && W.ns(p) === 0) { const t = W.name(p); if (t === 'td' || t === 'th' || t === 'table') return p; }
    }
    return document.body;
}
// offsetLeft / offsetTop: the border edge relative to the offsetParent's padding edge (document coordinates under <body>)
function offsetXY(el, i) {
    if (el === document.body) return 0;
    const r = W.rect(el);
    if (!r) return 0;
    const p = offsetParentOf(el);
    if (!p || p === document.body) return Math.round(r[i]);
    const pr = W.rect(p), pb = W.cbox(p);
    return Math.round(r[i] - (pr ? pr[i] : 0) - (pb ? pb[i ? 1 : 2] : 0));
}
accessor(Element.prototype, 'offsetTop', function () { return offsetXY(this, 1); });
accessor(Element.prototype, 'offsetLeft', function () { return offsetXY(this, 0); });
accessor(Element.prototype, 'offsetParent', function () { return offsetParentOf(this); });
accessor(Element.prototype, 'scrollTop', function () {
    if (this === document.documentElement || this === document.body) return W.view()[2];
    const s = W.scrollGet(this); return s ? s[1] : 0;
}, function (v) {
    if (this === document.documentElement || this === document.body) W.scroll(Math.max(0, +v | 0));
    else W.scrollSet(this, null, Math.round(+v || 0));
});
accessor(Element.prototype, 'scrollLeft', function () { const s = W.scrollGet(this); return s ? s[0] : 0; },
         function (v) { W.scrollSet(this, Math.round(+v || 0), null); });
// scrollTo / scroll / scrollBy on an element: (x, y) or ({left, top, behavior})
function scrollArgs(a, b) {
    if (a !== null && typeof a === 'object') return [a.left === undefined ? null : +a.left, a.top === undefined ? null : +a.top];
    return [a === undefined ? null : +a, b === undefined ? null : +b];
}
Element.prototype.scrollTo = Element.prototype.scroll = function (a, b) {
    const [x, y] = scrollArgs(a, b);
    if (this === document.documentElement || this === document.body) { if (y !== null) W.scroll(Math.max(0, y | 0)); return; }
    W.scrollSet(this, x === null ? null : Math.round(x), y === null ? null : Math.round(y));
};
Element.prototype.scrollBy = function (a, b) {
    const [x, y] = scrollArgs(a, b);
    if (this === document.documentElement || this === document.body) { if (y !== null) W.scroll(Math.max(0, (W.view()[2] + y) | 0)); return; }
    const s = W.scrollGet(this) || [0, 0];
    W.scrollSet(this, x === null ? null : Math.round(s[0] + x), y === null ? null : Math.round(s[1] + y));
};
defineHandlers(HTMLElement.prototype);
defineHandlers(SVGElement.prototype);

// DOMTokenList over an attribute
function tokenList(el, attr) {
    const get = () => { const v = W.getAttr(el, attr); return v ? v.split(/[ \t\n\f\r]+/).filter(Boolean) : []; };
    const set = a => setAttr(el, attr, a.join(' '));
    const tl = {
        get length() { return get().length; },
        get value() { const v = W.getAttr(el, attr); return v === null ? '' : v; },
        set value(v) { setAttr(el, attr, String(v)); },
        item(i) { const a = get(); return i < a.length ? a[i] : null; },
        contains(t) { return get().includes(String(t)); },
        add(...t) { const a = get(); let ch = false; for (let x of t) { x = String(x); if (!x) throw new DOMException('empty token', 'SyntaxError'); if (!a.includes(x)) { a.push(x); ch = true; } } if (ch || W.getAttr(el, attr) === null) set(a); },
        remove(...t) { const a = get(); const b = a.filter(x => !t.map(String).includes(x)); if (b.length !== a.length) set(b); },
        toggle(t, force) {
            t = String(t);
            const a = get(), has = a.includes(t);
            if (has && force !== true) { set(a.filter(x => x !== t)); return false; }
            if (!has && force !== false) { a.push(t); set(a); return true; }
            return has;
        },
        replace(o, n) { const a = get(); const i = a.indexOf(String(o)); if (i < 0) return false; a[i] = String(n); set(a); return true; },
        supports() { return true; },
        forEach(cb, thisArg) { get().forEach((v, i) => cb.call(thisArg, v, i, tl)); },
        entries() { return get().entries(); }, keys() { return get().keys(); }, values() { return get().values(); },
        toString() { return this.value; },
        [Symbol.iterator]() { return get()[Symbol.iterator](); }
    };
    return new Proxy(tl, { get(t, k) { if (typeof k === 'string' && /^\d+$/.test(k)) return t.item(+k); return t[k]; } });
}
G.DOMTokenList = function DOMTokenList() { illegal(); };

// element.style: CSSStyleDeclaration over the style attribute
const camelToDash = p => p.startsWith('--') ? p : p.replace(/^(webkit|moz|ms)(?=[A-Z])/, '-$1').replace(/[A-Z]/g, m => '-' + m.toLowerCase()).replace(/^css-?float$/, 'float');
function parseDecls(text) {
    const out = [];
    if (!text) return out;
    const at = new Map();
    let depth = 0, q = 0, start = 0;
    const push = seg => {
        const i = seg.indexOf(':');
        if (i <= 0) return;
        const name = seg.slice(0, i).trim().toLowerCase();
        let value = seg.slice(i + 1).trim(), important = '';
        const m = /!\s*important\s*$/i.exec(value);
        if (m) { value = value.slice(0, m.index).trim(); important = 'important'; }
        if (!name) return;
        const key = name.startsWith('--') ? seg.slice(0, i).trim() : name;
        const d = [key, value, important];
        const k = at.get(key);
        if (k === undefined) { at.set(key, out.length); out.push(d); }
        else out[k] = d;          // a later declaration of the same name wins, in place
    };
    for (let i = 0; i < text.length; i++) {
        const c = text[i];
        if (q) { if (c === q) q = 0; else if (c === '\\') i++; continue; }
        if (c === '"' || c === "'") q = c;
        else if (c === '(') depth++;
        else if (c === ')') depth--;
        else if (c === ';' && depth <= 0) { push(text.slice(start, i)); start = i + 1; }
    }
    push(text.slice(start));
    return out;
}
const serializeDecls = a => a.map(d => d[0] + ': ' + d[1] + (d[2] ? ' !important' : '') + ';').join(' ');
// The style attribute is the storage, so every get/set used to re-parse (and re-serialise)
// the whole declaration list — O(n^2) for a page that sets hundreds of custom properties on
// :root (DDG's css-vars ponyfill), which blew the script time budget. The cache is keyed by
// the attribute text, so any write from C or from cssText invalidates it by comparison.
const STYLE_CACHE = new WeakMap();
function declCache(el) {
    const text = W.getAttr(el, 'style');
    const c = STYLE_CACHE.get(el);
    if (c && c.text === (text === null ? '' : text)) return c;
    const list = parseDecls(text || '');
    const at = new Map();
    for (let i = 0; i < list.length; i++) at.set(list[i][0], i);
    const nc = { text: text === null ? '' : text, list, at };
    STYLE_CACHE.set(el, nc);
    return nc;
}
function styleCommit(el, c) {
    c.text = serializeDecls(c.list);
    c.at = new Map();
    for (let i = 0; i < c.list.length; i++) c.at.set(c.list[i][0], i);
    setAttr(el, 'style', c.text);
}
class CSSStyleDeclaration {
    constructor(el) { hidden(this, '_el', el); }
    get cssText() { const v = W.getAttr(this._el, 'style'); return v === null ? '' : v; }
    set cssText(v) { setAttr(this._el, 'style', String(v)); }
    get length() { return declCache(this._el).list.length; }
    item(i) { const d = declCache(this._el).list[i]; return d ? d[0] : ''; }
    getPropertyValue(p) {
        p = String(p);
        const n = p.startsWith('--') ? p : p.toLowerCase();
        const c = declCache(this._el);
        const k = c.at.get(n);
        return k === undefined ? '' : c.list[k][1];
    }
    getPropertyPriority(p) {
        const c = declCache(this._el);
        const k = c.at.get(String(p).startsWith('--') ? String(p) : String(p).toLowerCase());
        return k === undefined ? '' : c.list[k][2];
    }
    setProperty(p, v, prio) {
        p = String(p);
        const name = p.startsWith('--') ? p : p.toLowerCase();
        const c = declCache(this._el);
        const idx = c.at.get(name);
        if (v === null || v === undefined || String(v) === '') {
            if (idx === undefined) return;
            c.list.splice(idx, 1);
            styleCommit(this._el, c);
            return;
        }
        const d = [name, String(v).trim(), prio === 'important' ? 'important' : ''];
        if (idx !== undefined) { c.list[idx] = d; styleCommit(this._el, c); return; }
        // append: nothing already there changes, so the old text stays valid
        const add = d[0] + ': ' + d[1] + (d[2] ? ' !important' : '') + ';';
        const text = !c.text ? add : (/;\s*$/.test(c.text) ? c.text + ' ' + add : c.text + '; ' + add);
        c.list.push(d);
        c.at.set(name, c.list.length - 1);
        c.text = text;
        setAttr(this._el, 'style', text);
    }
    removeProperty(p) { const old = this.getPropertyValue(p); this.setProperty(p, ''); return old; }
}
const styleProxyHandler = {
    get(t, k) {
        if (typeof k !== 'string' || k in t) return t[k];   // unbound, as in Chrome
        if (/^\d+$/.test(k)) return t.item(+k);
        // Chrome exposes every supported property on an inline declaration (as ''
        // when unset) and returns undefined for anything else; the CS_OWN_I
        // spellings (camel + kebab) are exactly that supported surface.
        return CS_NAMESET.has(camelToDash(k)) || CS_NAMESET.has(k) ? t.getPropertyValue(camelToDash(k)) : undefined;
    },
    set(t, k, v) {
        if (typeof k !== 'string') return true;
        if (k === 'cssText') { t.cssText = v; return true; }
        t.setProperty(camelToDash(k), v === null || v === undefined ? '' : (typeof v === 'number' && v !== 0 && !/opacity|z-index|zIndex|flex|order|line-?height|font-?weight|zoom/i.test(k) ? v + 'px' : String(v)));
        return true;
    },
    has(t, k) {
        if (k in t) return true;
        if (typeof k !== 'string') return false;
        if (/^\d+$/.test(k)) return +k >= 0 && +k < t.length;
        return CS_NAMESET.has(camelToDash(k)) || CS_NAMESET.has(k);
    },
    ownKeys(t) { return CS_OWN_I; },
    getOwnPropertyDescriptor(t, k) {
        if (typeof k !== 'string') return undefined;
        const anyGet = kk => (/^\d+$/.test(kk) ? t.item(+kk) : t.getPropertyValue(camelToDash(kk)));
        return { enumerable: true, configurable: true, get: () => anyGet(k), set: undefined };
    }
};
const STYLES = new WeakMap();
accessor(HTMLElement.prototype, 'style', function () {
    let s = STYLES.get(this);
    if (!s) { s = new Proxy(new CSSStyleDeclaration(this), styleProxyHandler); STYLES.set(this, s); }
    return s;
}, function (v) { setAttr(this, 'style', String(v)); });
Object.defineProperty(SVGElement.prototype, 'style', Object.getOwnPropertyDescriptor(HTMLElement.prototype, 'style'));
G.CSSStyleDeclaration = CSSStyleDeclaration;

// element.dataset
const dataKey = k => 'data-' + k.replace(/[A-Z]/g, m => '-' + m.toLowerCase());
accessor(HTMLElement.prototype, 'dataset', function () {
    const el = this;
    return new Proxy({}, {
        get(t, k) { if (typeof k !== 'string') return undefined; const v = W.getAttr(el, dataKey(k)); return v === null ? undefined : v; },
        set(t, k, v) { if (typeof k === 'string') setAttr(el, dataKey(k), String(v)); return true; },
        deleteProperty(t, k) { if (typeof k === 'string') setAttr(el, dataKey(k), null); return true; },
        has(t, k) { return typeof k === 'string' && W.getAttr(el, dataKey(k)) !== null; },
        ownKeys() { return W.attrNames(el).filter(n => n.startsWith('data-')).map(n => n.slice(5).replace(/-([a-z])/g, (m, c) => c.toUpperCase())); },
        getOwnPropertyDescriptor(t, k) { const v = W.getAttr(el, dataKey(String(k))); return v === null ? undefined : { value: v, enumerable: true, configurable: true, writable: true }; }
    });
});
Object.defineProperty(SVGElement.prototype, 'dataset', Object.getOwnPropertyDescriptor(HTMLElement.prototype, 'dataset'));

// HTMLElement reflected attributes and text
const HE = HTMLElement.prototype;
for (const a of ['title', 'lang', 'dir', 'accessKey', 'autocapitalize', 'enterKeyHint', 'inputMode', 'nonce', 'popover'])
    reflect(HE, a, a.toLowerCase());
reflectBool(HE, 'hidden', 'hidden');
reflectBool(HE, 'inert', 'inert');
reflectBool(HE, 'autofocus', 'autofocus');
accessor(HE, 'tabIndex', function () { const v = parseInt(W.getAttr(this, 'tabindex'), 10); return isNaN(v) ? (/^(a|button|input|select|textarea)$/.test(W.name(this)) ? 0 : -1) : v; },
    function (v) { setAttr(this, 'tabindex', String(v | 0)); });
accessor(HE, 'contentEditable', function () { const v = W.getAttr(this, 'contenteditable'); return v === null ? 'inherit' : v; }, function (v) { setAttr(this, 'contenteditable', String(v)); });
accessor(HE, 'isContentEditable', function () { return W.getAttr(this, 'contenteditable') !== null; });
accessor(HE, 'draggable', function () { return W.getAttr(this, 'draggable') === 'true'; }, function (v) { setAttr(this, 'draggable', v ? 'true' : 'false'); });
accessor(HE, 'spellcheck', function () { return W.getAttr(this, 'spellcheck') !== 'false'; }, function (v) { setAttr(this, 'spellcheck', v ? 'true' : 'false'); });
accessor(HE, 'translate', function () { return W.getAttr(this, 'translate') !== 'no'; }, function (v) { setAttr(this, 'translate', v ? 'yes' : 'no'); });
function innerTextOf(el) {
    // approximation: textContent with block boundaries as newlines
    const out = [];
    const walk = n => {
        for (let c = W.first(n); c; c = W.next(c)) {
            const t = W.ntype(c);
            if (t === 3) out.push(W.data(c).replace(/[ \t\n\r\f]+/g, ' '));
            else if (t === 1) {
                const nm = W.name(c);
                if (nm === 'script' || nm === 'style' || nm === 'template' || nm === 'noscript') continue;
                if (nm === 'br') { out.push('\n'); continue; }
                const block = /^(p|div|li|tr|h[1-6]|section|article|header|footer|ul|ol|table|form|blockquote|pre|dd|dt|nav|main|aside|figure|figcaption)$/.test(nm);
                if (block) out.push('\n');
                walk(c);
                if (block) out.push('\n');
            }
        }
    };
    walk(el);
    return out.join('').replace(/ *\n */g, '\n').replace(/\n{2,}/g, '\n').trim();
}
accessor(HE, 'innerText', function () { return innerTextOf(this); }, function (v) { W.setText(this, v === null ? '' : String(v)); });
accessor(HE, 'outerText', function () { return innerTextOf(this); });
accessor(HE, 'offsetParent', function () { return offsetParentOf(this); });
methods(HE, {
    showPopover() {}, hidePopover() {}, togglePopover() { return false; },
    attachInternals() { return { setFormValue() {}, setValidity() {}, states: new Set(), form: null, labels: [] }; }
});

// links
for (const P of [HTMLAnchorElement.prototype, HTMLAreaElement.prototype]) {
    reflectURL(P, 'href', 'href');
    for (const a of ['target', 'download', 'rel', 'hreflang', 'type', 'referrerPolicy', 'ping'])
        reflect(P, a, a.toLowerCase());
    accessor(P, 'relList', function () { return tokenList(this, 'rel'); });
    for (const part of ['protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin', 'username', 'password'])
        accessor(P, part, function () { try { return new URL(this.href)[part]; } catch (e) { return ''; } },
            function (v) { try { const u = new URL(this.href); u[part] = v; this.href = u.href; } catch (e) {} });
    methods(P, { toString() { return this.href; } });
}
accessor(HTMLAnchorElement.prototype, 'text', function () { return W.text(this); }, function (v) { W.setText(this, String(v)); });

// images
const HI = HTMLImageElement.prototype;
reflectURL(HI, 'src', 'src');
for (const a of ['alt', 'srcset', 'sizes', 'crossOrigin', 'useMap', 'loading', 'decoding', 'referrerPolicy', 'fetchPriority'])
    reflect(HI, a, a.toLowerCase());
reflectBool(HI, 'isMap', 'ismap');
accessor(HI, 'width', function () { const r = W.rect(this); if (r) return Math.round(r[2]); const v = parseInt(W.getAttr(this, 'width'), 10); return isNaN(v) ? 0 : v; }, function (v) { setAttr(this, 'width', String(v | 0)); });
accessor(HI, 'height', function () { const r = W.rect(this); if (r) return Math.round(r[3]); const v = parseInt(W.getAttr(this, 'height'), 10); return isNaN(v) ? 0 : v; }, function (v) { setAttr(this, 'height', String(v | 0)); });
accessor(HI, 'naturalWidth', function () { const s = W.imgSize(this); return s ? s[0] : 0; });
accessor(HI, 'naturalHeight', function () { const s = W.imgSize(this); return s ? s[1] : 0; });
accessor(HI, 'complete', function () { const s = W.imgSize(this); return s === null || s[2] !== 0; });
accessor(HI, 'currentSrc', function () { return this.src; });
methods(HI, { decode() { return Promise.resolve(); } });
G.Image = function Image(w, h) {
    const img = document.createElement('img');
    if (w !== undefined) img.width = w;
    if (h !== undefined) img.height = h;
    return img;
};
G.Image.prototype = HI;
G.Audio = function Audio(src) {
    if (!new.target) illegal();
    const a = document.createElement('audio');
    a.setAttribute('preload', 'auto');
    if (src !== undefined) a.src = src;
    return a;
};
G.Audio.prototype = HTMLAudioElement.prototype;

// forms
function controlValue(el) {
    const nm = W.name(el);
    if (nm === 'textarea') { const v = W.getAttr(el, 'value'); return v === null ? W.text(el) : v; }
    if (nm === 'select') { const o = selectedOption(el); return o ? o.value : ''; }
    if (nm === 'option') { const v = W.getAttr(el, 'value'); return v === null ? W.text(el).replace(/\s+/g, ' ').trim() : v; }
    const v = W.getAttr(el, 'value');
    if (v === null) { const t = (W.getAttr(el, 'type') || '').toLowerCase(); return t === 'checkbox' || t === 'radio' ? 'on' : ''; }
    return v;
}
function optionsOf(sel) { return W.query(sel, 'option', true); }
function selectedOption(sel) {
    const opts = optionsOf(sel);
    for (const o of opts) if (W.getAttr(o, 'selected') !== null) return o;
    return opts[0] || null;
}
const FORM_PROTOS = [HTMLInputElement.prototype, HTMLTextAreaElement.prototype, HTMLSelectElement.prototype,
    HTMLButtonElement.prototype, HTMLOutputElement.prototype, HTMLFieldSetElement.prototype, HTMLOptionElement.prototype];
for (const P of FORM_PROTOS) {
    accessor(P, 'value', function () { return controlValue(this); }, function (v) {
        v = v === null || v === undefined ? '' : String(v);
        if (W.name(this) === 'select') {
            for (const o of optionsOf(this)) { if (controlValue(o) === v) W.setAttr(o, 'selected', ''); else W.removeAttr(o, 'selected'); }
            return;
        }
        W.setAttr(this, 'value', v);
    });
    accessor(P, 'form', function () { return this.closest('form'); });
    reflect(P, 'name', 'name');
    reflectBool(P, 'disabled', 'disabled');
    accessor(P, 'labels', function () { const id = this.id; return nodeList(id ? W.query(document, 'label[for="' + cssEscape(id) + '"]', true) : []); });
    accessor(P, 'validity', function () { return { valid: true, valueMissing: false, typeMismatch: false, patternMismatch: false, tooLong: false, tooShort: false, rangeUnderflow: false, rangeOverflow: false, stepMismatch: false, badInput: false, customError: false }; });
    accessor(P, 'validationMessage', function () { return ''; });
    accessor(P, 'willValidate', function () { return true; });
    methods(P, { checkValidity() { return true; }, reportValidity() { return true; }, setCustomValidity() {} });
}
const HIN = HTMLInputElement.prototype;
accessor(HIN, 'type', function () { const t = (W.getAttr(this, 'type') || 'text').toLowerCase(); return t; }, function (v) { setAttr(this, 'type', String(v)); });
for (const a of ['placeholder', 'autocomplete', 'pattern', 'min', 'max', 'step', 'accept', 'alt', 'dirName', 'list'])
    reflect(HIN, a, a.toLowerCase());
reflectURL(HIN, 'src', 'src');
for (const a of ['required', 'readOnly', 'multiple', 'formNoValidate'])
    reflectBool(HIN, a, a.toLowerCase());
reflectInt(HIN, 'maxLength', 'maxlength', -1);
reflectInt(HIN, 'minLength', 'minlength', -1);
reflectInt(HIN, 'size', 'size', 20);
accessor(HIN, 'defaultValue', function () { const v = W.getAttr(this, 'value'); return v === null ? '' : v; }, function (v) { W.setAttr(this, 'value', String(v)); });
accessor(HIN, 'checked', function () { return W.getAttr(this, 'checked') !== null; }, function (v) {
    if (v) {
        if (this.type === 'radio' && this.name) for (const r of W.query(document, 'input[type=radio][name="' + cssEscape(this.name) + '"]', true)) if (r !== this) W.removeAttr(r, 'checked');
        W.setAttr(this, 'checked', '');
    } else W.removeAttr(this, 'checked');
});
accessor(HIN, 'defaultChecked', function () { return W.getAttr(this, 'checked') !== null; }, function (v) { setAttr(this, 'checked', v ? '' : null); });
accessor(HIN, 'indeterminate', function () { return false; }, function () {});
accessor(HIN, 'files', function () { return []; });
accessor(HIN, 'valueAsNumber', function () { return parseFloat(this.value); }, function (v) { this.value = String(v); });
accessor(HIN, 'selectionStart', function () { return this.value.length; }, function () {});
accessor(HIN, 'selectionEnd', function () { return this.value.length; }, function () {});
methods(HIN, { select() {}, setSelectionRange() {}, setRangeText() {}, stepUp() {}, stepDown() {}, showPicker() {} });
const HTA = HTMLTextAreaElement.prototype;
for (const a of ['placeholder', 'autocomplete', 'wrap']) reflect(HTA, a, a);
for (const a of ['required', 'readOnly']) reflectBool(HTA, a, a.toLowerCase());
reflectInt(HTA, 'rows', 'rows', 2);
reflectInt(HTA, 'cols', 'cols', 20);
reflectInt(HTA, 'maxLength', 'maxlength', -1);
accessor(HTA, 'type', function () { return 'textarea'; });
accessor(HTA, 'defaultValue', function () { return W.text(this); }, function (v) { W.setText(this, String(v)); });
accessor(HTA, 'textLength', function () { return this.value.length; });
accessor(HTA, 'selectionStart', function () { return this.value.length; }, function () {});
accessor(HTA, 'selectionEnd', function () { return this.value.length; }, function () {});
methods(HTA, { select() {}, setSelectionRange() {}, setRangeText() {} });
const HS = HTMLSelectElement.prototype;
accessor(HS, 'options', function () { const o = htmlCollection(optionsOf(this)); const sel = this; Object.defineProperty(o, 'selectedIndex', { get() { return sel.selectedIndex; }, set(v) { sel.selectedIndex = v; } }); o.add = (opt, before) => sel.add(opt, before); o.remove = i => sel.remove(i); return o; });
accessor(HS, 'length', function () { return optionsOf(this).length; });
accessor(HS, 'type', function () { return W.getAttr(this, 'multiple') !== null ? 'select-multiple' : 'select-one'; });
reflectBool(HS, 'multiple', 'multiple');
reflectBool(HS, 'required', 'required');
reflectInt(HS, 'size', 'size', 0);
accessor(HS, 'selectedIndex', function () { const o = optionsOf(this); const s = selectedOption(this); return s ? o.indexOf(s) : -1; }, function (i) {
    optionsOf(this).forEach((o, k) => { if (k === (i | 0)) W.setAttr(o, 'selected', ''); else W.removeAttr(o, 'selected'); });
});
accessor(HS, 'selectedOptions', function () { const s = selectedOption(this); return htmlCollection(s ? [s] : []); });
methods(HS, {
    item(i) { return optionsOf(this)[i] || null; },
    namedItem(n) { return optionsOf(this).find(o => o.id === n || o.getAttribute('name') === n) || null; },
    add(opt, before) { const ref = typeof before === 'number' ? optionsOf(this)[before] : before; if (ref) ref.before(opt); else this.appendChild(opt); },
    remove(i) { if (i === undefined) { ChildNode.remove.call(this); return; } const o = optionsOf(this)[i]; if (o) o.remove(); }
});
const HO = HTMLOptionElement.prototype;
accessor(HO, 'selected', function () { const s = W.parent(this) && this.closest('select'); return s ? selectedOption(s) === this : W.getAttr(this, 'selected') !== null; },
    function (v) { const s = this.closest('select'); if (v && s) for (const o of optionsOf(s)) W.removeAttr(o, 'selected'); if (v) W.setAttr(this, 'selected', ''); else W.removeAttr(this, 'selected'); });
reflectBool(HO, 'defaultSelected', 'selected');
reflect(HO, 'label', 'label');
accessor(HO, 'text', function () { return W.text(this).replace(/\s+/g, ' ').trim(); }, function (v) { W.setText(this, String(v)); });
accessor(HO, 'index', function () { const s = this.closest('select'); return s ? optionsOf(s).indexOf(this) : 0; });
G.Option = function Option(text, value, defSel, sel) {
    const o = document.createElement('option');
    if (text !== undefined) o.text = text;
    if (value !== undefined) o.value = value;
    if (defSel || sel) o.setAttribute('selected', '');
    return o;
};
G.Option.prototype = HO;
const HB = HTMLButtonElement.prototype;
accessor(HB, 'type', function () { const t = (W.getAttr(this, 'type') || 'submit').toLowerCase(); return t === 'button' || t === 'reset' ? t : 'submit'; }, function (v) { setAttr(this, 'type', String(v)); });
const HF = HTMLFormElement.prototype;
for (const a of ['name', 'target', 'enctype', 'autocomplete', 'acceptCharset']) reflect(HF, a, a === 'acceptCharset' ? 'accept-charset' : a.toLowerCase());
reflectURL(HF, 'action', 'action');
accessor(HF, 'method', function () { return (W.getAttr(this, 'method') || 'get').toLowerCase() === 'post' ? 'post' : 'get'; }, function (v) { setAttr(this, 'method', String(v)); });
reflectBool(HF, 'noValidate', 'novalidate');
accessor(HF, 'elements', function () {
    const els = htmlCollection(W.query(this, 'input,select,textarea,button,fieldset,output,object', true));
    for (const e of els) { const n = e.getAttribute('name') || e.id; if (n && !(n in els)) Object.defineProperty(els, n, { value: e, enumerable: false }); }
    return els;
});
accessor(HF, 'length', function () { return this.elements.length; });
methods(HF, {
    submit() { W.submit(this, null); },
    requestSubmit(submitter) {
        const ev = new SubmitEvent('submit', { bubbles: true, cancelable: true, submitter: submitter || null });
        if (dispatch(this, ev)) W.submit(this, submitter || null);
    },
    reset() { dispatch(this, new Event('reset', { bubbles: true, cancelable: true })); },
    checkValidity() { return true; }, reportValidity() { return true; }
});
const HL = HTMLLabelElement.prototype;
accessor(HL, 'htmlFor', function () { const v = W.getAttr(this, 'for'); return v === null ? '' : v; }, function (v) { setAttr(this, 'for', String(v)); });
accessor(HL, 'control', function () { const f = W.getAttr(this, 'for'); return f ? document.getElementById(f) : W.query(this, 'input,select,textarea,button', false); });

// other reflected bits
reflectURL(HTMLLinkElement.prototype, 'href', 'href');
for (const a of ['rel', 'media', 'type', 'as', 'crossOrigin', 'integrity', 'hreflang', 'sizes', 'referrerPolicy', 'fetchPriority'])
    reflect(HTMLLinkElement.prototype, a, a.toLowerCase());
reflectBool(HTMLLinkElement.prototype, 'disabled', 'disabled');
accessor(HTMLLinkElement.prototype, 'relList', function () { return tokenList(this, 'rel'); });
accessor(HTMLLinkElement.prototype, 'sheet', function () {
    const rel = W.getAttr(this, 'rel');
    return rel && /stylesheet/i.test(rel) ? linkSheet(this) : null;
});
const HSC = HTMLScriptElement.prototype;
reflectURL(HSC, 'src', 'src');
for (const a of ['type', 'charset', 'crossOrigin', 'integrity', 'referrerPolicy', 'fetchPriority']) reflect(HSC, a, a.toLowerCase());
reflectBool(HSC, 'defer', 'defer');
reflectBool(HSC, 'noModule', 'nomodule');
accessor(HSC, 'async', function () { return W.getAttr(this, 'async') !== null || !W.parserInserted(this); }, function (v) { setAttr(this, 'async', v ? '' : null); });
accessor(HSC, 'text', function () { return W.text(this); }, function (v) { W.setText(this, String(v)); });
HTMLScriptElement.supports = t => t === 'classic' || t === 'module';
reflect(HTMLStyleElement.prototype, 'media', 'media');
reflectBool(HTMLStyleElement.prototype, 'disabled', 'disabled');
reflect(HTMLMetaElement.prototype, 'name', 'name');
reflect(HTMLMetaElement.prototype, 'content', 'content');
reflect(HTMLMetaElement.prototype, 'httpEquiv', 'http-equiv');
reflectURL(HTMLIFrameElement.prototype, 'src', 'src');
reflect(HTMLIFrameElement.prototype, 'name', 'name');
accessor(HTMLIFrameElement.prototype, 'contentWindow', function () { return null; });
accessor(HTMLIFrameElement.prototype, 'contentDocument', function () { return null; });
reflectURL(HTMLSourceElement.prototype, 'src', 'src');
reflect(HTMLSourceElement.prototype, 'srcset', 'srcset');
reflect(HTMLSourceElement.prototype, 'type', 'type');
reflect(HTMLSourceElement.prototype, 'media', 'media');
reflectInt(HTMLTableCellElement.prototype, 'colSpan', 'colspan', 1);
reflectInt(HTMLTableCellElement.prototype, 'rowSpan', 'rowspan', 1);
accessor(HTMLTableElement.prototype, 'rows', function () { return htmlCollection(W.query(this, 'tr', true)); });
accessor(HTMLTableElement.prototype, 'tBodies', function () { return htmlCollection(W.query(this, 'tbody', true)); });
accessor(HTMLTableSectionElement.prototype, 'rows', function () { return htmlCollection(W.query(this, 'tr', true)); });
accessor(HTMLTableRowElement.prototype, 'cells', function () { return htmlCollection(W.children(this).filter(c => /^t[dh]$/.test(W.name(c)))); });
accessor(HTMLTableRowElement.prototype, 'rowIndex', function () { const t = this.closest('table'); return t ? t.rows.indexOf(this) : -1; });
reflectBool(HTMLDetailsElement.prototype, 'open', 'open');
reflectBool(HTMLDialogElement.prototype, 'open', 'open');
methods(HTMLDialogElement.prototype, {
    show() { setAttr(this, 'open', ''); }, showModal() { setAttr(this, 'open', ''); },
    close(rv) { setAttr(this, 'open', null); this.returnValue = rv === undefined ? '' : rv; dispatch(this, new Event('close')); }
});
accessor(HTMLTemplateElement.prototype, 'content', function () { return W.templateContent(this); });
accessor(HTMLTitleElement.prototype, 'text', function () { return W.text(this); }, function (v) { W.setText(this, String(v)); });
// ---------------------------------------------------------------- media (<video>, <audio>, MediaSource)
// State lives in the C media engine (one session per element, W.media*); this is the DOM-facing
// shell: element properties, the event sequence, MediaSource/SourceBuffer, and a ticker that turns
// engine state changes into events while something is playing or loading.
const HM = HTMLMediaElement.prototype;
reflectURL(HM, 'src', 'src');
let userActivated = false;   // a trusted click / key press / pointer press reached the page (autoplay policy, see HM.play)
for (const a of ['autoplay', 'loop', 'controls', 'playsInline', 'disableRemotePlayback']) reflectBool(HM, a, a.toLowerCase());
reflect(HM, 'crossOrigin', 'crossorigin');
reflect(HM, 'preload', 'preload');
reflectBool(HM, 'defaultMuted', 'muted');
reflectURL(HTMLVideoElement.prototype, 'poster', 'poster');
reflectInt(HTMLVideoElement.prototype, 'width', 'width', 0);
reflectInt(HTMLVideoElement.prototype, 'height', 'height', 0);
for (const [k, v] of [['NETWORK_EMPTY', 0], ['NETWORK_IDLE', 1], ['NETWORK_LOADING', 2], ['NETWORK_NO_SOURCE', 3],
        ['HAVE_NOTHING', 0], ['HAVE_METADATA', 1], ['HAVE_CURRENT_DATA', 2], ['HAVE_FUTURE_DATA', 3], ['HAVE_ENOUGH_DATA', 4]]) {
    Object.defineProperty(HTMLMediaElement, k, { value: v });
    Object.defineProperty(HM, k, { value: v });
}

class TimeRanges {
    constructor(flat) { hidden(this, '_f', flat || []); }
    get length() { return this._f.length >> 1; }
    start(i) { i = i >>> 0; if (i >= this.length) throw new DOMException('The index provided is greater than or equal to the maximum bound.', 'IndexSizeError'); return this._f[2 * i]; }
    end(i) { i = i >>> 0; if (i >= this.length) throw new DOMException('The index provided is greater than or equal to the maximum bound.', 'IndexSizeError'); return this._f[2 * i + 1]; }
}
class MediaError {
    constructor(code, message) { this.code = code; this.message = message || ''; }
}
for (const [k, v] of [['MEDIA_ERR_ABORTED', 1], ['MEDIA_ERR_NETWORK', 2], ['MEDIA_ERR_DECODE', 3], ['MEDIA_ERR_SRC_NOT_SUPPORTED', 4]]) {
    MediaError[k] = v;
    MediaError.prototype[k] = v;
}

// what the engine can decode: Opus and AAC-LC audio, VP9 and H.264 video, in WebM (Opus, VP9) and MP4
function parseMime(mime) {
    const m = /^\s*([a-z]+)\/([a-z0-9.+-]+)\s*(?:;\s*codecs\s*=\s*(?:"([^"]*)"|'([^']*)'|([^;\s]*)))?\s*(?:;.*)?$/i.exec(String(mime));
    if (!m) return null;
    const codecs = (m[3] !== undefined ? m[3] : m[4] !== undefined ? m[4] : m[5] !== undefined ? m[5] : null);
    return { type: m[1].toLowerCase(), sub: m[2].toLowerCase(), codecs: codecs === null ? null : codecs.split(',').map(c => c.trim().toLowerCase()).filter(Boolean) };
}
// A slow CPU cannot decode big pictures in real time: codec strings above a level cap are reported as unsupported, which makes a
// player (YouTube) pick a smaller format on its own. Level = decimal level x 10 (VP9 "vp09.00.31.08" and H.264 "avc1.64001f" are 3.1 = 720p).
function levelCap() { const s = W.slow(); return s >= 8 ? 21 : s >= 4 ? 30 : s >= 2 ? 31 : 99; }
function mimeKinds(mime) {      // bit 0 audio, bit 1 video; 0 = unsupported
    const p = parseMime(mime);
    if (!p || (p.type !== 'video' && p.type !== 'audio')) return 0;
    const webm = p.sub === 'webm', mp4 = p.sub === 'mp4' || (p.type === 'audio' && p.sub === 'x-m4a');
    if (!webm && !mp4) return 0;
    if (p.codecs === null) return p.type === 'audio' ? 1 : 3;
    let k = 0;
    for (const c of p.codecs) {
        if (c === 'opus') k |= 1;
        else if (c === 'vp9' || /^vp09(\.|$)/.test(c)) { if (p.type === 'audio') return 0; const lv = parseInt(c.split('.')[2], 10); if (lv > levelCap()) return 0; k |= 2; }
        else if (mp4 && /^mp4a\.40\.0?(2|5)$/.test(c)) k |= 1;                           // AAC-LC (HE-AAC plays without SBR)
        else if (mp4 && /^avc[13]\.[0-9a-f]{6}$/.test(c)) {                               // H.264: Baseline, Main, High (8-bit 4:2:0)
            const prof = parseInt(c.substr(5, 2), 16);
            if (prof !== 66 && prof !== 77 && prof !== 100) return 0;
            if (parseInt(c.substr(9, 2), 16) > levelCap()) return 0;
            if (p.type === 'audio') return 0;
            k |= 2;
        }
        else return 0;
    }
    return k;
}
methods(HM, {
    canPlayType(t) {
        const p = parseMime(t);
        if (!p) return '';
        const k = mimeKinds(t);
        if (!k) return '';
        return p.codecs === null ? 'maybe' : 'probably';
    }
});

const MS = new WeakMap();            // media element -> state
const MEDIA_ACTIVE = new Set();      // elements with an engine session
const OBJURLS = new Map();           // blob: URL -> MediaSource | Blob
let mediaTimer = 0, objSeq = 1;
function mst(el) {
    let s = MS.get(el);
    if (!s) {
        s = { id: 0, ms: null, mseUrl: '', gen: 0, currentSrc: '', netState: 0, rs: 0, paused: true, ended: false, seeking: false,
              seekTo: 0, error: null, vol: 1, muted: false, rate: 1, defRate: 1, dur: NaN, ct: 0, vw: 0, vh: 0, bound: false,
              fMeta: false, fData: false, fCan: false, fThrough: false, playing: false, waiting: false, lastTU: 0,
              lastProg: 0, lastBuf: 0, promises: [], frames: 0, dropped: 0, started: false, eosSent: false };
        MS.set(el, s);
    }
    return s;
}
function fire(el, type) {
    if (type !== 'timeupdate' && type !== 'progress' && el instanceof HTMLMediaElement) mlog('event ' + type + ' t=' + (+el.currentTime || 0).toFixed(2) + ' rs=' + el.readyState + ' size=' + el.videoWidth + 'x' + el.videoHeight);
    try { dispatch(el, new Event(type)); } catch (e) { report(e, type); }
}
function mediaKick() {
    if (!mediaTimer) mediaTimer = addTimer(mediaTick, 40, [], true);
}
function mediaBusy(s) { return !s.paused || s.seeking || (s.id && !s.error && !s.fCan); }
function mediaStopTimer() {
    if (!mediaTimer) return;
    for (const el of MEDIA_ACTIVE) { const s = MS.get(el); if (s && mediaBusy(s)) return; }
    TIMERS.delete(mediaTimer);
    mediaTimer = 0;
}
function mediaTeardown(el, s) {
    if (s.id) { try { W.mediaFree(s.id); } catch (e) {} }
    s.id = 0;
    s.bound = false;
    MEDIA_ACTIVE.delete(el);
    if (s.ms && s.ms._el === el) s.ms._detach();
    s.ms = null;
    s.gen++;
}
function mediaSession(el, s) {
    if (s.id) return s.id;
    s.id = W.mediaNew();
    if (!s.id) return 0;
    MEDIA_ACTIVE.add(el);
    W.mediaVolume(s.id, s.vol, (s.mutedSet ? s.muted : W.getAttr(el, 'muted') !== null) ? 1 : 0);
    W.mediaRate(s.id, s.rate);
    if (el instanceof HTMLVideoElement) { W.mediaBind(s.id, el); s.bound = true; }
    mediaKick();
    return s.id;
}
let mlogN = 0;
function mlog(m) { if (mlogN++ < 1500) W.log(4, '[media] ' + m); }
function mediaFail(el, s, code, msg) {
    mlog('ERROR ' + code + ' ' + msg);
    s.error = new MediaError(code, msg);
    s.netState = 3;
    fire(el, 'error');
}
// Decorative media on a slow CPU: a muted or autoplay element is not fetched (a whole mp4 is downloaded by fetch()) until the
// user clicks or presses a key, the same moment play() stops being refused. Controls-driven players are not affected.
function mediaDecorative(el) {
    if (/^blob:/i.test(W.getAttr(el, 'src') || '')) return false;     // MediaSource players need their events either way
    return !userActivated && W.slow() >= 3 && (W.getAttr(el, 'autoplay') !== null || W.getAttr(el, 'muted') !== null || el.muted);
}
// A plain <video src> / <audio src> is read in ranges instead of one fetch(): a long video is far bigger than the 8 MB response
// limit, and playback must not wait for the last byte. Chunks (Range requests) are appended as they arrive and the next one is
// only asked for while less than MEDIA_AHEAD_S seconds are buffered ahead of the playhead. A server that ignores Range sends
// the whole file in the first answer, which is then the one and only chunk.
const MEDIA_CHUNK = 2 * 1024 * 1024, MEDIA_AHEAD_S = 45;
// One range of the element's own load. Without a crossorigin attribute this is a no-cors request in a browser: a cross-origin
// server that sends no Access-Control-Allow-Origin (googlevideo behind an Invidious redirect) still plays.
function mediaGet(el, src, range) {
    const nocors = W.getAttr(el, 'crossorigin') === null;
    return new Promise((resolve, reject) => {
        startRequest('GET', src, new Headers({ Range: range }), null, (status, statusText, raw, body, url) => {
            if (!status) { reject(new TypeError('Failed to fetch')); return; }
            resolve(new Response(body, { status, statusText, headers: parseHeaders(raw), url: url || src }));
        }, null, nocors);
    });
}
function mediaStream(el, s, gen, src, sb) {
    const chunk = typeof G.__mediaChunk === 'number' && G.__mediaChunk > 0 ? G.__mediaChunk : MEDIA_CHUNK;   // (tests make it small)
    let pos = 0, total = -1;
    const finish = () => { W.mediaEos(s.id); s.netState = 1; fire(el, 'progress'); fire(el, 'suspend'); mediaApplyState(el, s); };
    const fail = e => { if (s.gen === gen) mediaFail(el, s, 2, 'network error: ' + (e && e.message)); };
    const step = () => {
        if (s.gen !== gen) return;
        if (pos > 0) {                                  // do not run far ahead of what is being played
            const b = W.mediaBuffered(s.id, sb), t = W.mediaState(s.id)[0];
            if ((b.length ? b[b.length - 1] : 0) - t > MEDIA_AHEAD_S) { s.netState = 1; setTimeout(step, 500); return; }
        }
        s.netState = 2;
        mediaGet(el, src, 'bytes=' + pos + '-' + (pos + chunk - 1)).then(r => {
            if (r.status === 416 && pos > 0) return { end: true };
            if (!r.ok) throw new Error('HTTP ' + r.status);
            const cr = /\/(\d+)\s*$/.exec(r.headers.get('content-range') || '');
            if (cr) total = +cr[1];
            return r.arrayBuffer().then(buf => ({ buf, partial: r.status === 206 }));
        }).then(o => {
            if (s.gen !== gen) return;
            if (o.end) { finish(); return; }
            if (W.mediaAppend(s.id, sb, o.buf) < 0) { mediaFail(el, s, 4, 'DEMUXER_ERROR_COULD_NOT_OPEN: not a playable WebM/MP4 file (Opus, AAC, VP9, H.264)'); return; }
            pos += o.buf.byteLength;
            fire(el, 'progress');
            mediaApplyState(el, s);
            if (!o.partial || o.buf.byteLength === 0 || (total >= 0 && pos >= total)) { finish(); return; }
            setTimeout(step, 0);
        }).catch(fail);
    };
    step();
}
function mediaLoad(el) {
    const s = mst(el);
    if (mediaDecorative(el)) { s.deferred = true; mlog('load deferred until user activation: ' + (W.getAttr(el, 'src') || '(sources)')); return; }
    s.deferred = false;
    mlog('load ' + (W.getAttr(el, 'src') || '(sources)'));
    const hadSession = s.id !== 0 || s.currentSrc !== '';
    mediaTeardown(el, s);
    const gen = s.gen;
    // emptied/loadstart are queued tasks (HTML "queue a media element task"), dropped if another load starts first: never
    // dispatched inside the src setter. video.js 7 sets el.src and only then clears changingSrc_; a synchronous loadstart
    // reached its parked play() while the flag was still set, so play() parked itself again and the poster stayed up.
    const queue = type => setTimeout(() => { if (s.gen === gen) fire(el, type); }, 0);
    for (const p of s.promises.splice(0)) p.reject(new DOMException('The play() request was interrupted by a new load request.', 'AbortError'));
    if (hadSession) queue('emptied');
    Object.assign(s, { rs: 0, ended: false, seeking: false, error: null, dur: NaN, ct: 0, vw: 0, vh: 0, fMeta: false, fData: false,
        fCan: false, fThrough: false, playing: false, waiting: false, lastTU: 0, lastProg: 0, lastBuf: 0, started: false, eosSent: false,
        currentSrc: '', netState: 0 });
    if (!hadSession && W.getAttr(el, 'src') === null && !W.query(el, 'source', true).length) return;
    let src = W.getAttr(el, 'src');
    if (src !== null) src = W.resolve(src) || src;
    else {
        for (const so of W.query(el, 'source', true)) {
            const t = W.getAttr(so, 'type');
            if (t && !mimeKinds(t)) continue;
            const u = W.getAttr(so, 'src');
            if (u !== null) { src = W.resolve(u) || u; break; }
        }
    }
    if (src === null || src === '') { s.netState = 3; return; }
    s.currentSrc = src;
    s.netState = 2;
    queue('loadstart');
    if (/^blob:/i.test(src) && OBJURLS.get(src) instanceof Blob) {
        // a Blob behind the URL is an ordinary progressive file: startRequest() serves blob: URLs (with Range)
        if (!mediaSession(el, s)) { mediaFail(el, s, 4, 'no media session available'); return; }
        mediaStream(el, s, gen, src, W.mediaAddSb(s.id, 3));
        if (W.getAttr(el, 'autoplay') !== null) s.autoplay = gen;
        return;
    }
    if (/^blob:/i.test(src)) {
        const ms = OBJURLS.get(src);
        if (!ms) { setTimeout(() => { if (s.gen === gen) mediaFail(el, s, 4, 'MEDIA_ELEMENT_ERROR: Media load rejected by URL safety check'); }, 0); return; }
        if (!mediaSession(el, s)) { mediaFail(el, s, 4, 'no media session available'); return; }
        s.ms = ms;
        ms._attach(el, s);
        return;
    }
    if (!mediaSession(el, s)) { mediaFail(el, s, 4, 'no media session available'); return; }
    const sb = W.mediaAddSb(s.id, 3);
    mediaStream(el, s, gen, src, sb);
    // autoplay starts when the data is there (HAVE_ENOUGH_DATA, mediaApplyState), not right after the load: a player library
    // that arrives later (video.js on Invidious) must still see play/playing, or it shows its poster over a playing video
    if (W.getAttr(el, 'autoplay') !== null) s.autoplay = gen;
}
// engine state -> events
function mediaApplyState(el, s) {
    if (!s.id) return;
    const st = W.mediaState(s.id);
    const now = W.now();
    const rs = st[2];
    if (st[6] && !s.error) { mediaFail(el, s, st[6] === 2 ? 4 : 3, 'media decode error'); }
    if (!s.fMeta && rs >= 1) {
        s.fMeta = true;
        s.dur = st[1];
        s.vw = st[7]; s.vh = st[8];
        fire(el, 'durationchange');
        fire(el, 'loadedmetadata');
        if (s.vw) fire(el, 'resize');
    } else if (s.fMeta) {
        if (st[1] !== s.dur && !(st[1] !== st[1] && s.dur !== s.dur)) { s.dur = st[1]; fire(el, 'durationchange'); }
        if (st[7] !== s.vw || st[8] !== s.vh) { s.vw = st[7]; s.vh = st[8]; fire(el, 'resize'); }
    }
    const prev = s.rs;
    s.rs = rs;
    if (rs >= 2 && !s.fData) { s.fData = true; s.netState = 1; fire(el, 'loadeddata'); }
    const hadCan = s.fCan;
    if (rs >= 3 && !s.fCan) { s.fCan = true; fire(el, 'canplay'); }
    else if (rs >= 3 && prev < 3 && hadCan && s.waiting) { s.waiting = false; fire(el, 'canplay'); }
    if (rs >= 4 && !s.fThrough) { s.fThrough = true; fire(el, 'canplaythrough'); }
    if (rs >= 4 && s.autoplay && s.autoplay === s.gen && s.paused) { s.autoplay = 0; el.play().catch(() => {}); }
    if (!s.paused && !s.ended && !st[4]) {
        if (rs >= 3 && !s.playing) {
            s.playing = true;
            s.waiting = false;
            fire(el, 'playing');
            for (const p of s.promises.splice(0)) p.resolve();
        } else if (rs < 3 && s.playing) {
            s.playing = false;
            s.waiting = true;
            fire(el, 'waiting');
        } else if (rs < 3 && !s.playing && !s.waiting && s.fMeta) {
            s.waiting = true;
            fire(el, 'waiting');
        }
    }
    if (s.seeking && !st[5]) {
        s.seeking = false;
        fire(el, 'timeupdate');
        fire(el, 'seeked');
        s.lastTU = now;
    }
    if (st[4] && !s.ended) {
        s.ended = true;
        s.playing = false;
        fire(el, 'timeupdate');
        if (el.loop) {
            s.ended = false;
            mediaSeek(el, s, 0);
            W.mediaPlay(s.id);
        } else {
            if (!s.paused) { s.paused = true; fire(el, 'pause'); }
            fire(el, 'ended');
        }
    } else if (!s.paused && !st[4] && now - s.lastTU >= 250) {
        s.lastTU = now;
        fire(el, 'timeupdate');
    }
    s.frames = st[11]; s.dropped = st[13];
    const buf = W.mediaBytes(s.id);
    if (buf !== s.lastBuf && now - s.lastProg >= 350) { s.lastBuf = buf; s.lastProg = now; fire(el, 'progress'); }
}
function mediaTick() {
    for (const el of Array.from(MEDIA_ACTIVE)) {
        const s = MS.get(el);
        if (!s || !s.id) { MEDIA_ACTIVE.delete(el); continue; }
        try { mediaApplyState(el, s); } catch (e) { report(e, 'media'); }
    }
    mediaStopTimer();
}
function mediaSeek(el, s, t) {
    mlog('seek ' + t);
    if (!s.id) { s.ct = t; return; }
    if (!(t === t)) return;
    const d = s.dur;
    if (d === d && t > d) t = d;
    if (t < 0) t = 0;
    s.seeking = true;
    s.seekTo = t;
    s.ended = false;
    fire(el, 'seeking');
    W.mediaSeek(s.id, t);
    mediaKick();
}
function playbackQuality(s) { return { creationTime: W.now(), totalVideoFrames: s.frames, droppedVideoFrames: s.dropped, corruptedVideoFrames: 0, totalFrameDelay: 0 }; }

accessor(HM, 'currentSrc', function () { return mst(this).currentSrc; });
accessor(HM, 'src', function () {
    const v = W.getAttr(this, 'src');
    if (v === null) return '';
    const r = W.resolve(v);
    return r === null ? v : r;
}, function (v) { setAttr(this, 'src', String(v)); mediaLoad(this); });
accessor(HM, 'srcObject', function () { return mst(this).srcObject || null; }, function (v) {
    const s = mst(this);
    s.srcObject = v || null;
    if (v instanceof MediaSource) { const u = v._objUrl(); setAttr(this, 'src', u); mediaLoad(this); }
});
accessor(HM, 'networkState', function () { return mst(this).netState; });
accessor(HM, 'readyState', function () { return mst(this).rs; });
accessor(HM, 'paused', function () { return mst(this).paused; });
accessor(HM, 'ended', function () { return mst(this).ended; });
accessor(HM, 'seeking', function () { return mst(this).seeking; });
accessor(HM, 'error', function () { return mst(this).error; });
accessor(HM, 'duration', function () { const s = mst(this); if (s.id) { const d = W.mediaState(s.id)[1]; return d; } return NaN; });
accessor(HM, 'currentTime', function () {
    const s = mst(this);
    if (!s.id) return s.ct;
    if (s.seeking) return s.seekTo;
    return W.mediaTime(s.id);
}, function (v) { v = +v; if (v !== v) throw new TypeError("Failed to set the 'currentTime' property: The provided double value is non-finite."); mediaSeek(this, mst(this), v); });
accessor(HM, 'volume', function () { return mst(this).vol; }, function (v) {
    v = +v;
    if (!(v >= 0 && v <= 1)) throw new DOMException('The volume provided (' + v + ') is outside the range [0, 1].', 'IndexSizeError');
    const s = mst(this);
    if (s.vol === v) return;
    s.vol = v;
    if (s.id) W.mediaVolume(s.id, s.vol, s.muted ? 1 : 0);
    fire(this, 'volumechange');
});
accessor(HM, 'muted', function () { const s = mst(this); return s.mutedSet === undefined ? W.getAttr(this, 'muted') !== null : s.muted; }, function (v) {
    const s = mst(this);
    v = !!v;
    if (s.muted === v && s.mutedSet) return;
    s.muted = v;
    s.mutedSet = true;
    if (s.id) W.mediaVolume(s.id, s.vol, v ? 1 : 0);
    fire(this, 'volumechange');
});
accessor(HM, 'playbackRate', function () { return mst(this).rate; }, function (v) {
    v = +v;
    if (!(v > 0)) return;
    const s = mst(this);
    if (s.rate === v) return;
    s.rate = v;
    if (s.id) W.mediaRate(s.id, v);
    fire(this, 'ratechange');
});
accessor(HM, 'defaultPlaybackRate', function () { return mst(this).defRate; }, function (v) { mst(this).defRate = +v || 1; });
accessor(HM, 'preservesPitch', function () { return true; }, function () {});
accessor(HM, 'buffered', function () { const s = mst(this); return new TimeRanges(s.id ? W.mediaBuffered(s.id) : []); });
accessor(HM, 'seekable', function () {
    const s = mst(this);
    if (!s.id) return new TimeRanges([]);
    const b = W.mediaBuffered(s.id), d = W.mediaState(s.id)[1];
    return new TimeRanges(d === d && d !== Infinity ? [0, d] : b);
});
accessor(HM, 'played', function () { return new TimeRanges([]); });
accessor(HM, 'textTracks', function () { const a = []; a.addEventListener = () => {}; a.removeEventListener = () => {}; a.getTrackById = () => null; return a; });
accessor(HM, 'mediaKeys', function () { return null; });
accessor(HM, 'webkitDecodedFrameCount', function () { return mst(this).frames; });
accessor(HM, 'webkitDroppedFrameCount', function () { return mst(this).dropped; });
accessor(HM, 'webkitAudioDecodedByteCount', function () { return 0; });
accessor(HM, 'webkitVideoDecodedByteCount', function () { return 0; });
accessor(HTMLVideoElement.prototype, 'videoWidth', function () { return mst(this).vw; });
accessor(HTMLVideoElement.prototype, 'videoHeight', function () { return mst(this).vh; });
methods(HTMLVideoElement.prototype, {
    getVideoPlaybackQuality() { return playbackQuality(mst(this)); },
    requestVideoFrameCallback(cb) { return setTimeout(() => cb(W.now(), { presentationTime: W.now(), width: mst(this).vw, height: mst(this).vh }), 33); },
    cancelVideoFrameCallback(id) { clearTimeout(id); },
    requestPictureInPicture() { return Promise.reject(new DOMException('not supported', 'NotSupportedError')); }
});
methods(HM, {
    load() { mediaLoad(this); },
    play() {
        const s = mst(this);
        mlog('play()');
        if (!userActivated && W.slow() >= 3 && (this.muted || W.getAttr(this, 'muted') !== null)) {
            mlog('play() blocked: slow CPU, no user activation');
            return Promise.reject(new DOMException("play() failed because the user didn't interact with the document first.", 'NotAllowedError'));
        }
        if (!s.id && !s.currentSrc) {
            const hasSrc = W.getAttr(this, 'src') !== null || W.query(this, 'source', true).length;
            if (hasSrc) mediaLoad(this);
            if (!s.id && !s.currentSrc) return Promise.reject(new DOMException('The element has no supported sources.', 'NotSupportedError'));
        }
        if (s.error) return Promise.reject(new DOMException('The media resource indicated by the src attribute was not suitable.', 'NotSupportedError'));
        // A slow CPU cannot afford decorative background video: muted autoplay waits for the first click or key press
        // (the same "autoplay blocked" path a browser in low-power mode takes).
        if (!userActivated && W.slow() >= 3 && (this.muted || W.getAttr(this, 'muted') !== null)) {
            mlog('play() blocked: slow CPU, no user activation');
            return Promise.reject(new DOMException("play() failed because the user didn't interact with the document first.", 'NotAllowedError'));
        }
        const wasPaused = s.paused;
        s.paused = false;
        s.started = true;
        s.autoplay = 0;                 // the autoplaying flag: an explicit play() (or pause()) takes over
        if (s.ended) { s.ended = false; mediaSeek(this, s, 0); }
        if (s.id) W.mediaPlay(s.id);
        mediaKick();
        if (wasPaused) {
            fire(this, 'play');
            if (s.rs >= 3) { s.playing = true; fire(this, 'playing'); return Promise.resolve(); }
            fire(this, 'waiting');
            s.waiting = true;
        } else if (s.rs >= 3) return Promise.resolve();
        return new Promise((resolve, reject) => { s.promises.push({ resolve, reject }); });
    },
    pause() {
        const s = mst(this);
        s.autoplay = 0;
        if (s.paused) return;
        s.paused = true;
        s.playing = false;
        s.waiting = false;
        if (s.id) W.mediaPause(s.id);
        for (const p of s.promises.splice(0)) p.reject(new DOMException('The play() request was interrupted by a call to pause().', 'AbortError'));
        fire(this, 'timeupdate');
        fire(this, 'pause');
    },
    fastSeek(t) { mediaSeek(this, mst(this), +t); },
    addTextTrack() { return { mode: 'disabled', cues: [], addCue() {}, removeCue() {}, addEventListener() {} }; },
    setMediaKeys() { return Promise.reject(new DOMException('encrypted media is not supported', 'NotSupportedError')); },
    setSinkId() { return Promise.resolve(); },
    captureStream() { throw new DOMException('not supported', 'NotSupportedError'); }
});
// <video src> / <audio src> / <source> children parsed from HTML start loading once the document is ready
function mediaScan() {
    for (const el of W.query(document, 'video,audio', true)) {
        const s = mst(el);
        if (!s.id && !s.currentSrc && (W.getAttr(el, 'src') !== null || W.query(el, 'source', true).length) && W.getAttr(el, 'preload') !== 'none') mediaLoad(el);
    }
}

// ---- MediaSource
// sourceBuffers[i] are real indexed properties (WebIDL indexed getter): players test membership with
// Array.prototype.indexOf.call(mediaSource.sourceBuffers, sb), and video.js skips every append when that fails
class SourceBufferList extends EventTarget {
    constructor() { super(); hidden(this, '_a', []); hidden(this, '_n', 0); }
    get length() { return this._a.length; }
    item(i) { return this._a[i] || null; }
    [Symbol.iterator]() { return this._a[Symbol.iterator](); }
    _sync() {
        for (let i = this._a.length; i < this._n; i++) delete this[i];
        for (let i = 0; i < this._a.length; i++) Object.defineProperty(this, i, { value: this._a[i], enumerable: true, configurable: true, writable: false });
        this._n = this._a.length;
    }
}
class SourceBuffer extends EventTarget {
    constructor(ms, idx, mime) {
        super();
        hidden(this, '_ms', ms);
        hidden(this, '_idx', idx);
        hidden(this, '_q', []);
        hidden(this, '_busy', false);
        hidden(this, '_removed', false);
        this.mode = 'segments';
        this.updating = false;
        this.timestampOffset = 0;
        this.appendWindowStart = 0;
        this.appendWindowEnd = Infinity;
        this.type = mime;
    }
    get buffered() {
        if (this._removed) throw new DOMException('This SourceBuffer has been removed from the parent media source.', 'InvalidStateError');
        const el = this._ms._el, s = el && MS.get(el);
        return new TimeRanges(s && s.id ? W.mediaBuffered(s.id, this._idx) : []);
    }
    _check() {
        if (this._removed) throw new DOMException('This SourceBuffer has been removed from the parent media source.', 'InvalidStateError');
        if (this.updating) throw new DOMException('The SourceBuffer is still processing an \'appendBuffer\' or \'remove\' operation.', 'InvalidStateError');
        if (this._ms.readyState === 'ended') {
            this._ms.readyState = 'open';
            const el = this._ms._el, s = el && MS.get(el);
            if (s && s.id) { W.mediaEos(s.id, 0); s.eosSent = false; }
            fire(this._ms, 'sourceopen');
        }
    }
    _op(fn) {
        this.updating = true;
        fire(this, 'updatestart');
        setTimeout(() => {
            if (this._removed) return;
            let ok = true;
            try { ok = fn() !== false; } catch (e) { report(e, 'SourceBuffer'); ok = false; }
            this.updating = false;
            if (ok) fire(this, 'update'); else { fire(this, 'error'); }
            fire(this, 'updateend');
        }, 0);
    }
    appendBuffer(data) {
        this._check();
        if (!(data instanceof ArrayBuffer || ArrayBuffer.isView(data))) throw new TypeError("Failed to execute 'appendBuffer' on 'SourceBuffer': The provided value is not of type 'ArrayBuffer'.");
        const ms = this._ms;
        mlog('appendBuffer sb ' + this._idx + ' ' + data.byteLength + ' bytes');
        this._op(() => {
            const el = ms._el, s = el && MS.get(el);
            if (!s || !s.id) return false;
            W.mediaSbOpts(s.id, this._idx, +this.timestampOffset || 0, +this.appendWindowStart || 0, this.appendWindowEnd);
            const rc = W.mediaAppend(s.id, this._idx, data);
            if (rc < 0) { mediaFail(el, s, 3, 'CHUNK_DEMUXER_ERROR_APPEND_FAILED'); return false; }
            mediaApplyState(el, s);
            return true;
        });
    }
    appendBufferAsync(d) { this.appendBuffer(d); return Promise.resolve(); }
    remove(start, end) {
        this._check();
        start = +start; end = +end;
        if (!(start >= 0) || !(end > start)) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': The start and end must be valid.");
        const ms = this._ms;
        this._op(() => {
            const el = ms._el, s = el && MS.get(el);
            if (s && s.id) W.mediaRemove(s.id, start, end, this._idx);
            return true;
        });
    }
    abort() {
        if (this._removed) throw new DOMException('This SourceBuffer has been removed from the parent media source.', 'InvalidStateError');
        const el = this._ms._el, s = el && MS.get(el);
        if (s && s.id) W.mediaAbort(s.id, this._idx);
        if (this.updating) { this.updating = false; fire(this, 'abort'); fire(this, 'updateend'); }
    }
    changeType(mime) {
        if (this._removed) throw new DOMException('This SourceBuffer has been removed from the parent media source.', 'InvalidStateError');
        if (this.updating) throw new DOMException("The SourceBuffer is still processing an 'appendBuffer' or 'remove' operation.", 'InvalidStateError');
        if (!mimeKinds(mime)) throw new DOMException('Unsupported type', 'NotSupportedError');
        this.type = String(mime);
        const el = this._ms._el, s = el && MS.get(el);
        if (s && s.id) W.mediaSbType(s.id, this._idx);     // the next bytes may be another container/codec
    }
}
class MediaSource extends EventTarget {
    constructor() {
        super();
        this.readyState = 'closed';
        hidden(this, '_dur', NaN);
        hidden(this, '_el', null);
        hidden(this, '_url', '');
        this.sourceBuffers = new SourceBufferList();
        this.activeSourceBuffers = new SourceBufferList();
    }
    static isTypeSupported(t) { return mimeKinds(t) !== 0; }
    _objUrl() {
        if (!this._url) { this._url = 'blob:' + location.origin + '/' + crypto.randomUUID(); OBJURLS.set(this._url, this); }
        return this._url;
    }
    _attach(el, s) {
        this._el = el;
        setTimeout(() => {
            if (this._el !== el || s.ms !== this) return;
            this.readyState = 'open';
            fire(this, 'sourceopen');
        }, 0);
    }
    _detach() {
        const was = this.readyState;
        this._el = null;
        this.readyState = 'closed';
        for (const sb of this.sourceBuffers._a) sb._removed = true;
        this.sourceBuffers._a.length = 0;
        this.activeSourceBuffers._a.length = 0;
        this.sourceBuffers._sync(); this.activeSourceBuffers._sync();
        if (was !== 'closed') fire(this, 'sourceclose');
    }
    get duration() { return this._dur; }
    set duration(d) {
        d = +d;
        if (this.readyState !== 'open') throw new DOMException("Failed to set the 'duration' property on 'MediaSource': The MediaSource's readyState is not 'open'.", 'InvalidStateError');
        if (d !== d || d < 0) throw new TypeError('The value provided is not a valid duration.');
        this._dur = d;
        const el = this._el, s = el && MS.get(el);
        if (s && s.id) W.mediaDuration(s.id, d);
    }
    get canConstructInDedicatedWorker() { return false; }
    addSourceBuffer(mime) {
        if (this.readyState !== 'open') throw new DOMException("Failed to execute 'addSourceBuffer' on 'MediaSource': The MediaSource's readyState is not 'open'.", 'InvalidStateError');
        const kinds = mimeKinds(mime);
        if (!kinds) throw new DOMException("Failed to execute 'addSourceBuffer' on 'MediaSource': The type provided ('" + mime + "') is unsupported.", 'NotSupportedError');
        const el = this._el, s = el && MS.get(el);
        if (!s || !s.id) throw new DOMException('The MediaSource is not attached.', 'InvalidStateError');
        const idx = W.mediaAddSb(s.id, kinds);
        if (idx < 0) throw new DOMException('Cannot add another SourceBuffer.', 'QuotaExceededError');
        mlog('addSourceBuffer ' + mime + ' -> sb ' + idx);
        const sb = new SourceBuffer(this, idx, String(mime));
        this.sourceBuffers._a.push(sb);
        this.activeSourceBuffers._a.push(sb);
        this.sourceBuffers._sync(); this.activeSourceBuffers._sync();
        fire(this.sourceBuffers, 'addsourcebuffer');
        return sb;
    }
    removeSourceBuffer(sb) {
        const i = this.sourceBuffers._a.indexOf(sb);
        if (i < 0) throw new DOMException('The SourceBuffer provided is not in this MediaSource.', 'NotFoundError');
        sb._removed = true;
        this.sourceBuffers._a.splice(i, 1);
        const j = this.activeSourceBuffers._a.indexOf(sb);
        if (j >= 0) this.activeSourceBuffers._a.splice(j, 1);
        this.sourceBuffers._sync(); this.activeSourceBuffers._sync();
        fire(this.sourceBuffers, 'removesourcebuffer');
    }
    endOfStream(err) {
        if (this.readyState !== 'open') throw new DOMException("Failed to execute 'endOfStream' on 'MediaSource': The MediaSource's readyState is not 'open'.", 'InvalidStateError');
        for (const sb of this.sourceBuffers._a) if (sb.updating) throw new DOMException('A SourceBuffer is still updating.', 'InvalidStateError');
        this.readyState = 'ended';
        const el = this._el, s = el && MS.get(el);
        if (s && s.id) {
            if (this._dur !== this._dur) { /* duration = buffered end */ const b = W.mediaBuffered(s.id); if (b.length) { this._dur = b[b.length - 1]; W.mediaDuration(s.id, this._dur); } }
            W.mediaEos(s.id);
            s.eosSent = true;
        }
        fire(this, 'sourceended');
    }
    setLiveSeekableRange() {}
    clearLiveSeekableRange() {}
}
function mediaObjURL(obj) {
    if (obj instanceof MediaSource) return obj._objUrl();
    if (!(obj instanceof Blob)) throw new TypeError("Failed to execute 'createObjectURL' on 'URL': Overload resolution failed.");
    const u = 'blob:' + location.origin + '/' + crypto.randomUUID();
    OBJURLS.set(u, obj);
    return u;
}
function mediaDecodingInfo(cfg) {
    let ok = false, smooth = false;
    const v = cfg && cfg.video, a = cfg && cfg.audio;
    if ((v || a) && (!v || mimeKinds(v.contentType) & 2) && (!a || mimeKinds(a.contentType) & 1)) {
        ok = true;
        // what plays smoothly: with the video decoded on another CPU, 1080p30 or 720p60; on one CPU 720p30 (less on a slow one)
        const px = v ? v.width * v.height : 0, fps = (v && v.framerate) || 30, wk = W.worker() && levelCap() >= 99;
        smooth = !v || (wk ? (fps <= 30 ? px <= 1920 * 1080 : fps <= 60 && px <= 1280 * 720)
                           : (px <= (levelCap() >= 31 ? 1280 * 720 : levelCap() >= 30 ? 854 * 480 : 480 * 360) && fps <= 30));
    }
    return Promise.resolve({ supported: ok, smooth, powerEfficient: false });
}
defineHandlers(MediaSource.prototype, ['sourceopen', 'sourceended', 'sourceclose']);
defineHandlers(SourceBuffer.prototype, ['updatestart', 'update', 'updateend', 'error', 'abort']);
defineHandlers(SourceBufferList.prototype, ['addsourcebuffer', 'removesourcebuffer']);
const HC = HTMLCanvasElement.prototype;
// ---------------------------------------------------------------- canvas 2D
// CanvasRenderingContext2D over the software canvas natives (wjs_canvas.c / wcanvas.c): this side keeps
// the drawing state, builds paths in device space (the CTM is applied when a segment is added) and
// passes plain number arrays to the natives.
const CV_OPS = ['source-over', 'source-in', 'source-out', 'source-atop', 'destination-over', 'destination-in', 'destination-out',
    'destination-atop', 'lighter', 'copy', 'xor', 'multiply', 'screen', 'overlay', 'darken', 'lighten', 'color-dodge', 'color-burn',
    'hard-light', 'soft-light', 'difference', 'exclusion', 'hue', 'saturation', 'color', 'luminosity'];
const CV_CLEAR = 26;
const IDENT = [1, 0, 0, 1, 0, 0];
const mmul = (m, n) => [m[0] * n[0] + m[2] * n[1], m[1] * n[0] + m[3] * n[1], m[0] * n[2] + m[2] * n[3], m[1] * n[2] + m[3] * n[3],
    m[0] * n[4] + m[2] * n[5] + m[4], m[1] * n[4] + m[3] * n[5] + m[5]];
function minv(m) {
    const det = m[0] * m[3] - m[1] * m[2];
    if (!det || !isFinite(det)) return null;
    const id = 1 / det;
    return [m[3] * id, -m[1] * id, -m[2] * id, m[0] * id, (m[2] * m[5] - m[3] * m[4]) * id, (m[1] * m[4] - m[0] * m[5]) * id];
}
const finite = (...v) => { for (const x of v) if (!isFinite(x)) return false; return true; };
const num = v => +v;

class DOMPointReadOnly {
    constructor(x = 0, y = 0, z = 0, w = 1) { this.x = +x; this.y = +y; this.z = +z; this.w = +w; }
    static fromPoint(p) { return new DOMPoint(p && p.x, p && p.y, p && p.z, p && p.w === undefined ? 1 : p.w); }
}
class DOMPoint extends DOMPointReadOnly {}
class DOMMatrixReadOnly {
    constructor(init) {
        let m = IDENT.slice();
        if (Array.isArray(init) || (init && typeof init === 'object' && init.length !== undefined && typeof init !== 'string')) {
            if (init.length === 6) m = Array.from(init, Number);
            else if (init.length === 16) m = [init[0], init[1], init[4], init[5], init[12], init[13]];
        } else if (typeof init === 'string') {
            const mm = /matrix\(([^)]*)\)/.exec(init);
            if (mm) m = mm[1].split(',').map(Number);
        }
        hidden(this, '_m', m);
    }
    get a() { return this._m[0]; } get b() { return this._m[1]; } get c() { return this._m[2]; }
    get d() { return this._m[3]; } get e() { return this._m[4]; } get f() { return this._m[5]; }
    get m11() { return this._m[0]; } get m12() { return this._m[1]; } get m21() { return this._m[2]; } get m22() { return this._m[3]; }
    get m41() { return this._m[4]; } get m42() { return this._m[5]; }
    get m13() { return 0; } get m14() { return 0; } get m23() { return 0; } get m24() { return 0; } get m31() { return 0; } get m32() { return 0; }
    get m33() { return 1; } get m34() { return 0; } get m43() { return 0; } get m44() { return 1; }
    get is2D() { return true; }
    get isIdentity() { const m = this._m; return m[0] === 1 && m[1] === 0 && m[2] === 0 && m[3] === 1 && m[4] === 0 && m[5] === 0; }
    _new(m) { const r = new DOMMatrix(); r._m = m; return r; }
    multiply(o) { return this._new(mmul(this._m, new DOMMatrix(o)._m)); }
    translate(x = 0, y = 0) { return this._new(mmul(this._m, [1, 0, 0, 1, +x, +y])); }
    scale(sx = 1, sy = sx, _sz, ox = 0, oy = 0) { return this._new(mmul(mmul(mmul(this._m, [1, 0, 0, 1, ox, oy]), [sx, 0, 0, sy, 0, 0]), [1, 0, 0, 1, -ox, -oy])); }
    rotate(deg = 0) { const a = deg * Math.PI / 180, c = Math.cos(a), s = Math.sin(a); return this._new(mmul(this._m, [c, s, -s, c, 0, 0])); }
    inverse() { const i = minv(this._m); return this._new(i || [NaN, NaN, NaN, NaN, NaN, NaN]); }
    transformPoint(p) { const m = this._m, x = p && p.x || 0, y = p && p.y || 0; return new DOMPoint(m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]); }
    toString() { return 'matrix(' + this._m.join(', ') + ')'; }
    toJSON() { const m = this._m; return { a: m[0], b: m[1], c: m[2], d: m[3], e: m[4], f: m[5] }; }
}
class DOMMatrix extends DOMMatrixReadOnly {
    set a(v) { this._m[0] = +v; } set b(v) { this._m[1] = +v; } set c(v) { this._m[2] = +v; }
    set d(v) { this._m[3] = +v; } set e(v) { this._m[4] = +v; } set f(v) { this._m[5] = +v; }
    get a() { return this._m[0]; } get b() { return this._m[1]; } get c() { return this._m[2]; }
    get d() { return this._m[3]; } get e() { return this._m[4]; } get f() { return this._m[5]; }
    multiplySelf(o) { this._m = mmul(this._m, new DOMMatrix(o)._m); return this; }
    translateSelf(x, y) { this._m = mmul(this._m, [1, 0, 0, 1, +x || 0, +y || 0]); return this; }
    scaleSelf(sx = 1, sy = sx) { this._m = mmul(this._m, [sx, 0, 0, sy, 0, 0]); return this; }
    rotateSelf(deg = 0) { const a = deg * Math.PI / 180, c = Math.cos(a), s = Math.sin(a); this._m = mmul(this._m, [c, s, -s, c, 0, 0]); return this; }
    invertSelf() { this._m = minv(this._m) || [NaN, NaN, NaN, NaN, NaN, NaN]; return this; }
    static fromMatrix(o) { return new DOMMatrix(o && o._m ? o._m : o && o.a !== undefined ? [o.a, o.b, o.c, o.d, o.e, o.f] : undefined); }
}

// ---- colours
function colorString(argb) {
    const a = (argb >>> 24) & 255, r = (argb >>> 16) & 255, g = (argb >>> 8) & 255, b = argb & 255;
    if (a === 255) return '#' + ((1 << 24) | (r << 16) | (g << 8) | b).toString(16).slice(1);
    return 'rgba(' + r + ', ' + g + ', ' + b + ', ' + (Math.round(a / 255 * 1000) / 1000) + ')';
}
function parseColor(s, el) {
    const v = W.cssColor(String(s));
    if (v === -1) return null;
    if (v === -2) {                                       // currentcolor: the element's colour
        try { const c = el && getComputedStyle(el).color; const w = c && W.cssColor(c); if (w >= 0) return w; } catch (_) {}
        return 0xFF000000;
    }
    return v;
}

class CanvasGradient {
    constructor(kind, g) { hidden(this, '_kind', kind); hidden(this, '_g', g); hidden(this, '_stops', []); }
    addColorStop(offset, color) {
        offset = +offset;
        if (!(offset >= 0 && offset <= 1)) throw new DOMException("Failed to execute 'addColorStop' on 'CanvasGradient': The provided value (" + offset + ") is outside the range (0.0, 1.0).", 'IndexSizeError');
        const c = parseColor(color);
        if (c === null) throw new DOMException("Failed to execute 'addColorStop' on 'CanvasGradient': The value provided ('" + color + "') could not be parsed as a color.", 'SyntaxError');
        let i = this._stops.length;
        while (i > 0 && this._stops[i - 1][0] > offset) i--;
        this._stops.splice(i, 0, [offset, c]);
    }
}
class CanvasPattern {
    constructor(src, rx, ry) { hidden(this, '_src', src); hidden(this, '_rx', rx); hidden(this, '_ry', ry); }
    setTransform(m) { hidden(this, '_m', m ? new DOMMatrix(m)._m : null); }
}

// ---- paths
class PathBuilder {
    constructor() { this.c = []; this.m = null; this.cx = 0; this.cy = 0; this.sx = 0; this.sy = 0; this.open = false; this.hasSub = false; }
    _x(x, y) { const m = this.m; return m ? [m[0] * x + m[2] * y + m[4], m[1] * x + m[3] * y + m[5]] : [x, y]; }
    _ensure(x, y) {                       // start a subpath for a drawing command at (x, y) when none is open
        if (this.open) return;
        if (this.hasSub) this.moveTo(this.cx, this.cy); else this.moveTo(x, y);
    }
    moveTo(x, y) {
        x = +x; y = +y;
        if (!finite(x, y)) return;
        const p = this._x(x, y);
        this.c.push(0, p[0], p[1]);
        this.cx = this.sx = x; this.cy = this.sy = y; this.open = true; this.hasSub = true;
    }
    lineTo(x, y) {
        x = +x; y = +y;
        if (!finite(x, y)) return;
        if (!this.hasSub) { this.moveTo(x, y); return; }
        this._ensure(x, y);
        const p = this._x(x, y);
        this.c.push(1, p[0], p[1]);
        this.cx = x; this.cy = y;
    }
    closePath() {
        if (!this.open) return;
        this.c.push(4);
        this.cx = this.sx; this.cy = this.sy; this.open = false;
    }
    quadraticCurveTo(cpx, cpy, x, y) {
        cpx = +cpx; cpy = +cpy; x = +x; y = +y;
        if (!finite(cpx, cpy, x, y)) return;
        if (!this.hasSub) this.moveTo(cpx, cpy); else this._ensure(cpx, cpy);
        const a = this._x(cpx, cpy), b = this._x(x, y);
        this.c.push(2, a[0], a[1], b[0], b[1]);
        this.cx = x; this.cy = y;
    }
    bezierCurveTo(x1, y1, x2, y2, x, y) {
        x1 = +x1; y1 = +y1; x2 = +x2; y2 = +y2; x = +x; y = +y;
        if (!finite(x1, y1, x2, y2, x, y)) return;
        if (!this.hasSub) this.moveTo(x1, y1); else this._ensure(x1, y1);
        const a = this._x(x1, y1), b = this._x(x2, y2), c = this._x(x, y);
        this.c.push(3, a[0], a[1], b[0], b[1], c[0], c[1]);
        this.cx = x; this.cy = y;
    }
    rect(x, y, w, h) {
        x = +x; y = +y; w = +w; h = +h;
        if (!finite(x, y, w, h)) return;
        this.moveTo(x, y); this.lineTo(x + w, y); this.lineTo(x + w, y + h); this.lineTo(x, y + h); this.closePath();
        this.moveTo(x, y);
    }
    // arc of an ellipse as cubic segments; the current point is assumed to be at the start already
    _arcSeg(cx, cy, rx, ry, rot, a0, sweep) {
        const n = Math.max(1, Math.ceil(Math.abs(sweep) / (Math.PI / 2) - 1e-9));
        const d = sweep / n, k = 4 / 3 * Math.tan(d / 4);
        const cr = Math.cos(rot), sr = Math.sin(rot);
        const P = (ux, uy) => { const px = ux * rx, py = uy * ry; return [cx + px * cr - py * sr, cy + px * sr + py * cr]; };
        let a = a0;
        for (let i = 0; i < n; i++) {
            const b = a + d, ca = Math.cos(a), sa = Math.sin(a), cb = Math.cos(b), sb = Math.sin(b);
            const p1 = P(ca - k * sa, sa + k * ca), p2 = P(cb + k * sb, sb - k * cb), p3 = P(cb, sb);
            this.bezierCurveTo(p1[0], p1[1], p2[0], p2[1], p3[0], p3[1]);
            a = b;
        }
    }
    ellipse(x, y, rx, ry, rot, a0, a1, ccw) {
        x = +x; y = +y; rx = +rx; ry = +ry; rot = +rot; a0 = +a0; a1 = +a1; ccw = !!ccw;
        if (!finite(x, y, rx, ry, rot, a0, a1)) return;
        if (rx < 0 || ry < 0) throw new DOMException("Failed to execute 'ellipse' on 'CanvasRenderingContext2D': The major-axis radius provided (" + (rx < 0 ? rx : ry) + ') is negative.', 'IndexSizeError');
        const TAU = Math.PI * 2;
        let sweep;
        if (!ccw) { sweep = a1 - a0; if (sweep >= TAU) sweep = TAU; else if (sweep < 0) { sweep = sweep % TAU; if (sweep < 0) sweep += TAU; } }
        else { sweep = a1 - a0; if (sweep <= -TAU) sweep = -TAU; else if (sweep > 0) { sweep = sweep % TAU; if (sweep > 0) sweep -= TAU; } }
        const cr = Math.cos(rot), sr = Math.sin(rot);
        const sx = x + rx * Math.cos(a0) * cr - ry * Math.sin(a0) * sr, sy = y + rx * Math.cos(a0) * sr + ry * Math.sin(a0) * cr;
        if (this.hasSub) this.lineTo(sx, sy); else this.moveTo(sx, sy);
        if (rx === 0 || ry === 0) { const ex = x + rx * Math.cos(a0 + sweep) * cr - ry * Math.sin(a0 + sweep) * sr, ey = y + rx * Math.cos(a0 + sweep) * sr + ry * Math.sin(a0 + sweep) * cr; this.lineTo(ex, ey); return; }
        this._arcSeg(x, y, rx, ry, rot, a0, sweep);
    }
    arc(x, y, r, a0, a1, ccw) {
        if (+r < 0) throw new DOMException("Failed to execute 'arc' on 'CanvasRenderingContext2D': The radius provided (" + r + ') is negative.', 'IndexSizeError');
        this.ellipse(x, y, r, r, 0, a0, a1, ccw);
    }
    arcTo(x1, y1, x2, y2, r) {
        x1 = +x1; y1 = +y1; x2 = +x2; y2 = +y2; r = +r;
        if (!finite(x1, y1, x2, y2, r)) return;
        if (r < 0) throw new DOMException("Failed to execute 'arcTo' on 'CanvasRenderingContext2D': The radius provided (" + r + ') is negative.', 'IndexSizeError');
        if (!this.hasSub) this.moveTo(x1, y1);
        this._ensure(x1, y1);
        const x0 = this.cx, y0 = this.cy;
        if ((x0 === x1 && y0 === y1) || (x1 === x2 && y1 === y2) || r === 0) { this.lineTo(x1, y1); return; }
        let ax = x0 - x1, ay = y0 - y1, bx = x2 - x1, by = y2 - y1;
        const la = Math.hypot(ax, ay), lb = Math.hypot(bx, by);
        ax /= la; ay /= la; bx /= lb; by /= lb;
        const cross = ax * by - ay * bx, dot = ax * bx + ay * by;
        if (Math.abs(cross) < 1e-9) { this.lineTo(x1, y1); return; }
        const half = Math.acos(Math.max(-1, Math.min(1, dot))) / 2;
        const dist = r / Math.tan(half);
        const t1x = x1 + ax * dist, t1y = y1 + ay * dist, t2x = x1 + bx * dist, t2y = y1 + by * dist;
        let mx = ax + bx, my = ay + by;
        const ml = Math.hypot(mx, my);
        mx /= ml; my /= ml;
        const cd = r / Math.sin(half), ccx = x1 + mx * cd, ccy = y1 + my * cd;
        const s0 = Math.atan2(t1y - ccy, t1x - ccx), s1 = Math.atan2(t2y - ccy, t2x - ccx);
        let sweep = s1 - s0;
        while (sweep > Math.PI) sweep -= 2 * Math.PI;
        while (sweep < -Math.PI) sweep += 2 * Math.PI;
        this.lineTo(t1x, t1y);
        this._arcSeg(ccx, ccy, r, r, 0, s0, sweep);
    }
    roundRect(x, y, w, h, radii) {
        x = +x; y = +y; w = +w; h = +h;
        if (!finite(x, y, w, h)) return;
        let rs = radii === undefined ? [0] : Array.isArray(radii) ? radii : [radii];
        if (rs.length < 1 || rs.length > 4) throw new RangeError("Failed to execute 'roundRect' on 'CanvasRenderingContext2D': " + rs.length + ' radii provided. Between one and four radii are necessary.');
        rs = rs.map(r => { const v = (r && typeof r === 'object') ? { x: +r.x, y: r.y === undefined ? +r.x : +r.y } : { x: +r, y: +r }; return v; });
        for (const r of rs) if (!finite(r.x, r.y)) return; else if (r.x < 0 || r.y < 0) throw new RangeError("Failed to execute 'roundRect' on 'CanvasRenderingContext2D': Radius value " + Math.min(r.x, r.y) + ' is negative.');
        const q = n => rs[rs.length === 1 ? 0 : rs.length === 2 ? n % 2 : rs.length === 3 ? (n === 3 ? 1 : n) : n];
        let tl = q(0), tr = q(1), br = q(2), bl = q(3);
        if (w < 0) { x += w; w = -w; [tl, tr, br, bl] = [tr, tl, bl, br]; }
        if (h < 0) { y += h; h = -h; [tl, tr, br, bl] = [bl, br, tr, tl]; }
        let k = 1;
        for (const [a, b, len] of [[tl.x, tr.x, w], [bl.x, br.x, w], [tl.y, bl.y, h], [tr.y, br.y, h]]) if (a + b > len) k = Math.min(k, len / (a + b));
        const sc = r => ({ x: r.x * k, y: r.y * k });
        tl = sc(tl); tr = sc(tr); br = sc(br); bl = sc(bl);
        this.moveTo(x + tl.x, y);
        this.lineTo(x + w - tr.x, y);
        this._arcSeg(x + w - tr.x, y + tr.y, tr.x, tr.y, 0, -Math.PI / 2, Math.PI / 2);
        this.lineTo(x + w, y + h - br.y);
        this._arcSeg(x + w - br.x, y + h - br.y, br.x, br.y, 0, 0, Math.PI / 2);
        this.lineTo(x + bl.x, y + h);
        this._arcSeg(x + bl.x, y + h - bl.y, bl.x, bl.y, 0, Math.PI / 2, Math.PI / 2);
        this.lineTo(x, y + tl.y);
        this._arcSeg(x + tl.x, y + tl.y, tl.x, tl.y, 0, Math.PI, Math.PI / 2);
        this.closePath();
        this.moveTo(x, y);
    }
}
function pathMethods(proto) {
    for (const k of ['moveTo', 'lineTo', 'closePath', 'quadraticCurveTo', 'bezierCurveTo', 'rect', 'arc', 'arcTo', 'ellipse', 'roundRect'])
        hidden(proto, k, function (...a) { this._p.m = this._mat ? this._mat() : null; return this._p[k](...a); });
}

// SVG path data -> builder calls
function svgPath(p, d) {
    const re = /([MmLlHhVvCcSsQqTtAaZz])|(-?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?)/g;
    const toks = [];
    let m;
    while ((m = re.exec(d))) toks.push(m[1] || +m[2]);
    let i = 0, cmd = '', x = 0, y = 0, sx = 0, sy = 0, lcx = 0, lcy = 0, last = '';
    const has = n => i + n <= toks.length && toks.slice(i, i + n).every(t => typeof t === 'number');
    const arcTo = (rx, ry, rot, large, sweep, ex, ey) => {            // endpoint arc -> centre parameterisation (SVG 1.1 F.6)
        if (rx === 0 || ry === 0) { p.lineTo(ex, ey); return; }
        rx = Math.abs(rx); ry = Math.abs(ry);
        const phi = rot * Math.PI / 180, c = Math.cos(phi), s = Math.sin(phi);
        const dx = (x - ex) / 2, dy = (y - ey) / 2, x1 = c * dx + s * dy, y1 = -s * dx + c * dy;
        const lam = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
        if (lam > 1) { const k = Math.sqrt(lam); rx *= k; ry *= k; }
        const num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
        let co = Math.sqrt(Math.max(0, num / den)) * (large === sweep ? -1 : 1);
        const cxp = co * rx * y1 / ry, cyp = -co * ry * x1 / rx;
        const cx = c * cxp - s * cyp + (x + ex) / 2, cy = s * cxp + c * cyp + (y + ey) / 2;
        const ang = (ux, uy, vx, vy) => { const a = Math.atan2(ux * vy - uy * vx, ux * vx + uy * vy); return a; };
        const th1 = ang(1, 0, (x1 - cxp) / rx, (y1 - cyp) / ry);
        let dth = ang((x1 - cxp) / rx, (y1 - cyp) / ry, (-x1 - cxp) / rx, (-y1 - cyp) / ry);
        if (!sweep && dth > 0) dth -= 2 * Math.PI; else if (sweep && dth < 0) dth += 2 * Math.PI;
        p._arcSeg(cx, cy, rx, ry, phi, th1, dth);
    };
    while (i < toks.length) {
        if (typeof toks[i] === 'string') cmd = toks[i++]; else if (!cmd) return;
        const rel = cmd === cmd.toLowerCase(), C = cmd.toUpperCase();
        const ox = rel ? x : 0, oy = rel ? y : 0;
        if (C === 'Z') { p.closePath(); x = sx; y = sy; last = 'Z'; continue; }
        const need = { M: 2, L: 2, H: 1, V: 1, C: 6, S: 4, Q: 4, T: 2, A: 7 }[C];
        if (!need || !has(need)) return;
        const a = toks.slice(i, i + need);
        i += need;
        if (C === 'M') { x = ox + a[0]; y = oy + a[1]; sx = x; sy = y; p.moveTo(x, y); cmd = rel ? 'l' : 'L'; }
        else if (C === 'L') { x = ox + a[0]; y = oy + a[1]; p.lineTo(x, y); }
        else if (C === 'H') { x = ox + a[0]; p.lineTo(x, y); }
        else if (C === 'V') { y = oy + a[0]; p.lineTo(x, y); }
        else if (C === 'C') { p.bezierCurveTo(ox + a[0], oy + a[1], ox + a[2], oy + a[3], ox + a[4], oy + a[5]); lcx = ox + a[2]; lcy = oy + a[3]; x = ox + a[4]; y = oy + a[5]; }
        else if (C === 'S') {
            const c1x = last === 'C' || last === 'S' ? 2 * x - lcx : x, c1y = last === 'C' || last === 'S' ? 2 * y - lcy : y;
            p.bezierCurveTo(c1x, c1y, ox + a[0], oy + a[1], ox + a[2], oy + a[3]); lcx = ox + a[0]; lcy = oy + a[1]; x = ox + a[2]; y = oy + a[3];
        }
        else if (C === 'Q') { p.quadraticCurveTo(ox + a[0], oy + a[1], ox + a[2], oy + a[3]); lcx = ox + a[0]; lcy = oy + a[1]; x = ox + a[2]; y = oy + a[3]; }
        else if (C === 'T') {
            const qx = last === 'Q' || last === 'T' ? 2 * x - lcx : x, qy = last === 'Q' || last === 'T' ? 2 * y - lcy : y;
            p.quadraticCurveTo(qx, qy, ox + a[0], oy + a[1]); lcx = qx; lcy = qy; x = ox + a[0]; y = oy + a[1];
        }
        else if (C === 'A') { const ex = ox + a[5], ey = oy + a[6]; arcTo(a[0], a[1], a[2], a[3] !== 0, a[4] !== 0, ex, ey); x = ex; y = ey; }
        last = C;
    }
}

class Path2D {
    constructor(arg) {
        hidden(this, '_p', new PathBuilder());
        if (arg instanceof Path2D) this.addPath(arg);
        else if (typeof arg === 'string') svgPath(this._p, arg);
    }
    addPath(path, m) {
        const mm = m ? new DOMMatrix(m)._m : null;
        const src = path._p.c;
        for (let i = 0; i < src.length;) {
            const cmd = src[i], n = cmd === 0 || cmd === 1 ? 2 : cmd === 2 ? 4 : cmd === 3 ? 6 : 0;
            this._p.c.push(cmd);
            for (let k = 0; k < n; k += 2) {
                const x = src[i + 1 + k], y = src[i + 2 + k];
                this._p.c.push(mm ? mm[0] * x + mm[2] * y + mm[4] : x, mm ? mm[1] * x + mm[3] * y + mm[5] : y);
            }
            i += 1 + n;
        }
        this._p.hasSub = this._p.hasSub || path._p.hasSub;
    }
}
pathMethods(Path2D.prototype);

// ---- fonts
const FONT_SIZES = { 'xx-small': 9, 'x-small': 10, small: 13, medium: 16, large: 18, 'x-large': 24, 'xx-large': 32, 'xxx-large': 48, smaller: 13, larger: 19 };
function parseFont(s) {
    s = String(s).trim();
    const m = /^((?:(?:italic|oblique|normal|small-caps|bold|bolder|lighter|\d{3}|\d+(?:\.\d+)?%?)\s+)*)(xx-small|x-small|small|medium|large|x-large|xx-large|xxx-large|smaller|larger|-?\d*\.?\d+(?:px|pt|em|rem|%|pc|in|cm|mm|ex|vh|vw))(?:\s*\/\s*[^\s]+)?\s+(.+)$/i.exec(s);
    if (!m) return null;
    const pre = m[1].toLowerCase().split(/\s+/).filter(Boolean);
    let bold = false, italic = false;
    for (const t of pre) {
        if (t === 'italic' || t === 'oblique') italic = true;
        else if (t === 'bold' || t === 'bolder') bold = true;
        else if (/^\d{3}$/.test(t) && +t >= 600) bold = true;
    }
    let px;
    const sz = m[2].toLowerCase();
    if (FONT_SIZES[sz] !== undefined) px = FONT_SIZES[sz];
    else {
        const v = parseFloat(sz);
        px = /pt$/.test(sz) ? v * 4 / 3 : /pc$/.test(sz) ? v * 16 : /in$/.test(sz) ? v * 96 : /cm$/.test(sz) ? v * 96 / 2.54 : /mm$/.test(sz) ? v * 96 / 25.4 :
            /rem$|em$/.test(sz) ? v * 16 : /ex$/.test(sz) ? v * 8 : /%$/.test(sz) ? v * 0.16 : v;
    }
    if (!(px > 0)) return null;
    const fam = m[3].toLowerCase();
    const family = /mono|courier|consolas|menlo|lucida console/.test(fam) ? 2 : (/serif/.test(fam) && !/sans/.test(fam)) || /times|georgia|garamond|palatino|cambria|book/.test(fam) ? 1 : 0;
    return { text: s, family, bold, italic, px };
}

class TextMetrics {
    constructor(o) { Object.assign(this, o); }
}

// ---- the context
const CTX_BY_CANVAS = new WeakMap();
const CV_IDS = new WeakMap();           // canvas / OffscreenCanvas / ImageBitmap -> native canvas id

function newState() {
    return { m: IDENT.slice(), fill: { c: 0xFF000000, s: '#000000' }, stroke: { c: 0xFF000000, s: '#000000' }, lw: 1, cap: 0, join: 0, miter: 10,
        dash: [], dashOff: 0, alpha: 1, op: 0, opName: 'source-over', sc: 0, sblur: 0, sx: 0, sy: 0, font: parseFont('10px sans-serif'),
        align: 'start', baseline: 'alphabetic', dir: 'ltr', smooth: true, quality: 'low', filter: 'none', fontKerning: 'auto', letterSpacing: '0px',
        textRendering: 'auto', wordSpacing: '0px', fontStretch: 'normal', fontVariantCaps: 'normal', textAlign2: '' };
}

class CanvasRenderingContext2D {
    constructor(canvas, id, attrs) {
        hidden(this, '_id', id);
        hidden(this, '_cv', canvas);
        hidden(this, '_s', newState());
        hidden(this, '_stack', []);
        hidden(this, '_p', new PathBuilder());
        hidden(this, '_attrs', attrs || {});
        hidden(this, '_comp', new Float64Array(6));
    }
    _mat() { return this._s.m; }
    get canvas() { return this._cv; }
    getContextAttributes() { return { alpha: true, colorSpace: 'srgb', desynchronized: false, willReadFrequently: !!this._attrs.willReadFrequently }; }
    // ---- state
    save() { this._stack.push(Object.assign({}, this._s, { m: this._s.m.slice(), dash: this._s.dash.slice() })); W.cvSave(this._id); }
    restore() { if (this._stack.length) { this._s = this._stack.pop(); W.cvRestore(this._id); } }
    reset() { this._stack.length = 0; this._s = newState(); this._p = new PathBuilder(); W.cvResize(this._id, W.cvSize(this._id, 0), W.cvSize(this._id, 1)); }
    isContextLost() { return false; }
    // ---- transform
    getTransform() { return new DOMMatrix(this._s.m); }
    setTransform(a, b, c, d, e, f) {
        let m;
        if (a !== null && typeof a === 'object') m = new DOMMatrix(a)._m;
        else { if (arguments.length < 6) throw new TypeError("Failed to execute 'setTransform' on 'CanvasRenderingContext2D': 6 arguments required, but only " + arguments.length + ' present.'); m = [+a, +b, +c, +d, +e, +f]; }
        if (finite(...m)) this._s.m = m;
    }
    resetTransform() { this._s.m = IDENT.slice(); }
    transform(a, b, c, d, e, f) {
        const m = [+a, +b, +c, +d, +e, +f];
        if (finite(...m)) this._s.m = mmul(this._s.m, m);
    }
    translate(x, y) { if (finite(+x, +y)) this._s.m = mmul(this._s.m, [1, 0, 0, 1, +x, +y]); }
    scale(x, y) { if (finite(+x, +y)) this._s.m = mmul(this._s.m, [+x, 0, 0, +y, 0, 0]); }
    rotate(a) { a = +a; if (finite(a)) { const c = Math.cos(a), s = Math.sin(a); this._s.m = mmul(this._s.m, [c, s, -s, c, 0, 0]); } }
    // ---- styles
    get fillStyle() { const f = this._s.fill; return f.obj || f.s; }
    set fillStyle(v) { this._style(this._s, 'fill', v); }
    get strokeStyle() { const f = this._s.stroke; return f.obj || f.s; }
    set strokeStyle(v) { this._style(this._s, 'stroke', v); }
    _style(s, which, v) {
        if (v instanceof CanvasGradient || v instanceof CanvasPattern) { s[which] = { obj: v }; return; }
        const c = parseColor(typeof v === 'string' ? v : String(v), this._cv);
        if (c === null) return;
        s[which] = { c, s: colorString(c) };
    }
    get lineWidth() { return this._s.lw; }
    set lineWidth(v) { v = +v; if (v > 0 && isFinite(v)) this._s.lw = v; }
    get lineCap() { return ['butt', 'round', 'square'][this._s.cap]; }
    set lineCap(v) { const i = ['butt', 'round', 'square'].indexOf(String(v)); if (i >= 0) this._s.cap = i; }
    get lineJoin() { return ['miter', 'round', 'bevel'][this._s.join]; }
    set lineJoin(v) { const i = ['miter', 'round', 'bevel'].indexOf(String(v)); if (i >= 0) this._s.join = i; }
    get miterLimit() { return this._s.miter; }
    set miterLimit(v) { v = +v; if (v > 0 && isFinite(v)) this._s.miter = v; }
    getLineDash() { return this._s.dash.slice(); }
    setLineDash(a) {
        a = Array.from(a || [], Number);
        for (const v of a) if (!(v >= 0) || !isFinite(v)) return;
        if (a.length & 1) a = a.concat(a);
        this._s.dash = a;
    }
    get lineDashOffset() { return this._s.dashOff; }
    set lineDashOffset(v) { v = +v; if (isFinite(v)) this._s.dashOff = v; }
    get globalAlpha() { return this._s.alpha; }
    set globalAlpha(v) { v = +v; if (v >= 0 && v <= 1) this._s.alpha = v; }
    get globalCompositeOperation() { return this._s.opName; }
    set globalCompositeOperation(v) { const i = CV_OPS.indexOf(String(v)); if (i >= 0) { this._s.op = i; this._s.opName = CV_OPS[i]; } }
    get shadowColor() { return this._s.sc ? colorString(this._s.sc) : 'rgba(0, 0, 0, 0)'; }
    set shadowColor(v) { const c = parseColor(String(v), this._cv); if (c !== null) this._s.sc = c; }
    get shadowBlur() { return this._s.sblur; }
    set shadowBlur(v) { v = +v; if (v >= 0 && isFinite(v)) this._s.sblur = v; }
    get shadowOffsetX() { return this._s.sx; }
    set shadowOffsetX(v) { v = +v; if (isFinite(v)) this._s.sx = v; }
    get shadowOffsetY() { return this._s.sy; }
    set shadowOffsetY(v) { v = +v; if (isFinite(v)) this._s.sy = v; }
    get imageSmoothingEnabled() { return this._s.smooth; }
    set imageSmoothingEnabled(v) { this._s.smooth = !!v; }
    get imageSmoothingQuality() { return this._s.quality; }
    set imageSmoothingQuality(v) { if (['low', 'medium', 'high'].includes(String(v))) this._s.quality = String(v); }
    get font() { return this._s.font.text; }
    set font(v) { const f = parseFont(v); if (f) this._s.font = f; }
    get textAlign() { return this._s.align; }
    set textAlign(v) { if (['start', 'end', 'left', 'right', 'center'].includes(String(v))) this._s.align = String(v); }
    get textBaseline() { return this._s.baseline; }
    set textBaseline(v) { if (['top', 'hanging', 'middle', 'alphabetic', 'ideographic', 'bottom'].includes(String(v))) this._s.baseline = String(v); }
    get direction() { return this._s.dir; }
    set direction(v) { if (['ltr', 'rtl', 'inherit'].includes(String(v))) this._s.dir = String(v); }
    get filter() { return this._s.filter; }
    set filter(v) { this._s.filter = String(v); }
    get fontKerning() { return this._s.fontKerning; } set fontKerning(v) { this._s.fontKerning = String(v); }
    get letterSpacing() { return this._s.letterSpacing; } set letterSpacing(v) { this._s.letterSpacing = String(v); }
    get wordSpacing() { return this._s.wordSpacing; } set wordSpacing(v) { this._s.wordSpacing = String(v); }
    get textRendering() { return this._s.textRendering; } set textRendering(v) { this._s.textRendering = String(v); }
    get fontStretch() { return this._s.fontStretch; } set fontStretch(v) { this._s.fontStretch = String(v); }
    get fontVariantCaps() { return this._s.fontVariantCaps; } set fontVariantCaps(v) { this._s.fontVariantCaps = String(v); }
    createLinearGradient(x0, y0, x1, y1) { const v = [+x0, +y0, +x1, +y1]; if (!finite(...v)) throw new TypeError('The provided double value is non-finite.'); return new CanvasGradient(1, v); }
    createRadialGradient(x0, y0, r0, x1, y1, r1) {
        const v = [+x0, +y0, +r0, +x1, +y1, +r1];
        if (!finite(...v)) throw new TypeError('The provided double value is non-finite.');
        if (v[2] < 0 || v[5] < 0) throw new DOMException("Failed to execute 'createRadialGradient' on 'CanvasRenderingContext2D': The radius provided is negative.", 'IndexSizeError');
        return new CanvasGradient(2, v);
    }
    createConicGradient(a, x, y) { const v = [+a, +x, +y]; if (!finite(...v)) throw new TypeError('The provided double value is non-finite.'); return new CanvasGradient(3, v); }
    createPattern(image, rep) {
        const src = canvasSource(image);
        if (!src) throw new TypeError("Failed to execute 'createPattern' on 'CanvasRenderingContext2D': The provided value is not of type '(CSSImageValue or HTMLImageElement or SVGImageElement or HTMLVideoElement or HTMLCanvasElement or ImageBitmap or OffscreenCanvas or VideoFrame)'.");
        rep = rep === null || rep === undefined || rep === '' ? 'repeat' : String(rep);
        if (!['repeat', 'repeat-x', 'repeat-y', 'no-repeat'].includes(rep)) throw new DOMException("Failed to execute 'createPattern' on 'CanvasRenderingContext2D': The provided type ('" + rep + "') is not recognized.", 'SyntaxError');
        // a canvas source is snapshotted: the pattern keeps showing what it showed now
        let snap = src;
        if (src.kind === 2) { const id = W.cvNew(src.w, src.h); if (id) { W.cvDrawImage(id, 2, src.id, 0, 0, src.w, src.h, 0, 0, src.w, src.h, new Float64Array(IDENT), new Float64Array([9, 1, 0, 0, 0, 0]), 0); snap = { kind: 2, id, w: src.w, h: src.h, own: true }; } }
        return new CanvasPattern(snap, rep === 'repeat' || rep === 'repeat-x', rep === 'repeat' || rep === 'repeat-y');
    }
    // ---- drawing helpers
    _paintArr(st, inv) {
        const o = st.obj;
        if (!o) { const a = new Float64Array(14); a[0] = 0; a[1] = st.c; a[8] = 1; a[11] = 1; return a; }
        if (o instanceof CanvasPattern) {
            const a = new Float64Array(14);
            let m = inv;
            if (o._m) { const pm = minv(o._m); if (pm) m = mmul(pm, inv); }
            a[0] = 4; a[2] = o._src.kind; a[3] = o._src.id; a[4] = o._rx ? 1 : 0; a[5] = o._ry ? 1 : 0; a[6] = this._s.smooth ? 1 : 0;
            for (let i = 0; i < 6; i++) a[8 + i] = m[i];
            return a;
        }
        const g = o._g, stops = o._stops;
        const a = new Float64Array(15 + stops.length * 2);
        a[0] = o._kind;
        for (let i = 0; i < g.length; i++) a[2 + i] = g[i];
        for (let i = 0; i < 6; i++) a[8 + i] = inv[i];
        a[14] = stops.length;
        for (let i = 0; i < stops.length; i++) { a[15 + 2 * i] = stops[i][0]; a[16 + 2 * i] = stops[i][1]; }
        return a;
    }
    _compArr(opOverride) {
        const s = this._s, c = this._comp;
        c[0] = opOverride === undefined ? s.op : opOverride; c[1] = s.alpha;
        const shadow = (s.sc >>> 24) !== 0 && (s.sx || s.sy || s.sblur);
        c[2] = shadow ? s.sc : 0; c[3] = s.sblur; c[4] = s.sx; c[5] = s.sy;
        return c;
    }
    _fillPath(pathArr, rule, styleKey) {
        const s = this._s, inv = minv(s.m);
        if (!inv || !pathArr.length) return;
        W.cvFill(this._id, new Float64Array(pathArr), rule === 'evenodd' ? 1 : 0, this._paintArr(s[styleKey], inv), this._compArr());
    }
    _strokeArr() {
        const s = this._s, m = s.m, sc = Math.sqrt(Math.abs(m[0] * m[3] - m[1] * m[2]));
        const a = [s.lw * sc, s.cap, s.join, s.miter, s.dashOff * sc];
        for (const d of s.dash) a.push(d * sc);
        return new Float64Array(a);
    }
    _strokePath(pathArr) {
        const s = this._s, inv = minv(s.m);
        if (!inv || !pathArr.length) return;
        W.cvStroke(this._id, new Float64Array(pathArr), this._strokeArr(), this._paintArr(s.stroke, inv), this._compArr());
    }
    _rectPath(x, y, w, h) {
        const m = this._s.m, P = (px, py) => [m[0] * px + m[2] * py + m[4], m[1] * px + m[3] * py + m[5]];
        const a = P(x, y), b = P(x + w, y), c = P(x + w, y + h), d = P(x, y + h);
        return [0, a[0], a[1], 1, b[0], b[1], 1, c[0], c[1], 1, d[0], d[1], 4];
    }
    _userPath(p) {               // a Path2D transformed by the current matrix
        const m = this._s.m, src = p._p.c, out = new Array(src.length);
        for (let i = 0; i < src.length;) {
            const cmd = src[i], n = cmd === 0 || cmd === 1 ? 2 : cmd === 2 ? 4 : cmd === 3 ? 6 : 0;
            out[i] = cmd;
            for (let k = 0; k < n; k += 2) { const x = src[i + 1 + k], y = src[i + 2 + k]; out[i + 1 + k] = m[0] * x + m[2] * y + m[4]; out[i + 2 + k] = m[1] * x + m[3] * y + m[5]; }
            i += 1 + n;
        }
        return out;
    }
    // ---- drawing
    fillRect(x, y, w, h) { x = +x; y = +y; w = +w; h = +h; if (!finite(x, y, w, h) || !w || !h) return; this._fillPath(this._rectPath(x, y, w, h), 'nonzero', 'fill'); }
    strokeRect(x, y, w, h) {
        x = +x; y = +y; w = +w; h = +h;
        if (!finite(x, y, w, h) || (!w && !h)) return;
        const p = this._rectPath(x, y, w, h);
        this._strokePath(p);
    }
    clearRect(x, y, w, h) {
        x = +x; y = +y; w = +w; h = +h;
        if (!finite(x, y, w, h) || !w || !h) return;
        const s = this._s, inv = minv(s.m);
        if (!inv) return;
        const c = this._comp; c[0] = CV_CLEAR; c[1] = 1; c[2] = 0; c[3] = 0; c[4] = 0; c[5] = 0;
        const a = new Float64Array(14); a[1] = 0xFF000000; a[8] = 1; a[11] = 1;
        W.cvFill(this._id, new Float64Array(this._rectPath(x, y, w, h)), 0, a, c);
    }
    beginPath() { this._p = new PathBuilder(); }
    fill(a, b) {
        if (a instanceof Path2D) this._fillPath(this._userPath(a), b === 'evenodd' ? 'evenodd' : 'nonzero', 'fill');
        else this._fillPath(this._p.c, a === 'evenodd' ? 'evenodd' : 'nonzero', 'fill');
    }
    stroke(p) { this._strokePath(p instanceof Path2D ? this._userPath(p) : this._p.c); }
    clip(a, b) {
        let path, rule;
        if (a instanceof Path2D) { path = this._userPath(a); rule = b; } else { path = this._p.c; rule = a; }
        W.cvClip(this._id, new Float64Array(path), rule === 'evenodd' ? 1 : 0);
    }
    isPointInPath(a, b, c, d) {
        let path, x, y, rule;
        if (a instanceof Path2D) { path = this._userPath(a); x = b; y = c; rule = d; } else { path = this._p.c; x = a; y = b; rule = c; }
        const m = this._s.m;
        x = +x; y = +y;
        const X = m[0] * x + m[2] * y + m[4], Y = m[1] * x + m[3] * y + m[5];
        return !!W.cvPointInPath(new Float64Array(path), X, Y, rule === 'evenodd' ? 1 : 0);
    }
    isPointInStroke(a, b, c) {
        let path, x, y;
        if (a instanceof Path2D) { path = this._userPath(a); x = b; y = c; } else { path = this._p.c; x = a; y = b; }
        const m = this._s.m;
        x = +x; y = +y;
        const X = m[0] * x + m[2] * y + m[4], Y = m[1] * x + m[3] * y + m[5];
        return !!W.cvPointInStroke(new Float64Array(path), X, Y, this._strokeArr());
    }
    drawFocusIfNeeded() {}
    scrollPathIntoView() {}
    // ---- images
    drawImage(image, a, b, c, d, e, f, g, h) {
        const src = canvasSource(image);
        if (!src) throw new TypeError("Failed to execute 'drawImage' on 'CanvasRenderingContext2D': The provided value is not of type '(CSSImageValue or HTMLImageElement or SVGImageElement or HTMLVideoElement or HTMLCanvasElement or ImageBitmap or OffscreenCanvas or VideoFrame)'.");
        if (src.w === 0 || src.h === 0) { if (src.broken) return; throw new DOMException("Failed to execute 'drawImage' on 'CanvasRenderingContext2D': The image argument is a canvas element with a width or height of 0.", 'InvalidStateError'); }
        let sx = 0, sy = 0, sw = src.w, sh = src.h, dx, dy, dw, dh;
        const n = arguments.length;
        if (n === 3) { dx = +a; dy = +b; dw = sw; dh = sh; }
        else if (n === 5) { dx = +a; dy = +b; dw = +c; dh = +d; }
        else if (n === 9) { sx = +a; sy = +b; sw = +c; sh = +d; dx = +e; dy = +f; dw = +g; dh = +h; }
        else throw new TypeError("Failed to execute 'drawImage' on 'CanvasRenderingContext2D': Valid arities are: [ 3, 5, 9 ], but " + n + ' arguments provided.');
        if (!finite(sx, sy, sw, sh, dx, dy, dw, dh)) return;
        if (!minv(this._s.m)) return;
        W.cvDrawImage(this._id, src.kind, src.id, sx, sy, sw, sh, dx, dy, dw, dh, new Float64Array(this._s.m), this._compArr(), this._s.smooth ? 1 : 0);
    }
    createImageData(a, b, c) {
        if (a instanceof ImageData) return new ImageData(a.width, a.height);
        a = Math.abs(Math.trunc(+a)); b = Math.abs(Math.trunc(+b));
        if (!a || !b) throw new DOMException("Failed to execute 'createImageData' on 'CanvasRenderingContext2D': The source width is 0.", 'IndexSizeError');
        return new ImageData(a, b);
    }
    getImageData(x, y, w, h) {
        x = Math.trunc(+x); y = Math.trunc(+y); w = Math.trunc(+w); h = Math.trunc(+h);
        if (!finite(x, y, w, h)) throw new TypeError("Failed to execute 'getImageData' on 'CanvasRenderingContext2D': The provided double value is non-finite.");
        if (!w || !h) throw new DOMException("Failed to execute 'getImageData' on 'CanvasRenderingContext2D': The source width is 0.", 'IndexSizeError');
        if (w < 0) { x += w; w = -w; }
        if (h < 0) { y += h; h = -h; }
        const img = new ImageData(w, h);
        W.cvGet(this._id, x, y, w, h, img.data);
        return img;
    }
    putImageData(img, dx, dy, ix, iy, iw, ih) {
        if (!(img instanceof ImageData)) throw new TypeError("Failed to execute 'putImageData' on 'CanvasRenderingContext2D': parameter 1 is not of type 'ImageData'.");
        dx = Math.trunc(+dx); dy = Math.trunc(+dy);
        if (!finite(dx, dy)) throw new TypeError('The provided double value is non-finite.');
        let x0 = 0, y0 = 0, w0 = img.width, h0 = img.height;
        if (arguments.length >= 7) {
            x0 = Math.trunc(+ix); y0 = Math.trunc(+iy); w0 = Math.trunc(+iw); h0 = Math.trunc(+ih);
            if (w0 < 0) { x0 += w0; w0 = -w0; }
            if (h0 < 0) { y0 += h0; h0 = -h0; }
        }
        W.cvPut(this._id, dx, dy, img.width, img.height, img.data, x0, y0, w0, h0);
    }
    // ---- text
    _fontArr() { const f = this._s.font; return new Float64Array([f.family, f.bold ? 1 : 0, f.italic ? 1 : 0, f.px]); }
    measureText(text) {
        text = String(text);
        const f = this._s.font, r = W.cvMeasure(text, this._fontArr()) || [0, f.px * 0.8, f.px * 0.2];
        const w = r[0], asc = r[1], desc = r[2];
        const al = this._s.align, off = al === 'center' ? w / 2 : al === 'right' || (al === 'end' && this._s.dir === 'ltr') || (al === 'start' && this._s.dir === 'rtl') ? w : 0;
        const bo = this._baselineOffset(asc, desc);
        return new TextMetrics({ width: w, actualBoundingBoxLeft: off, actualBoundingBoxRight: w - off, actualBoundingBoxAscent: asc * 0.9 + bo, actualBoundingBoxDescent: desc * 0.5 - bo,
            fontBoundingBoxAscent: asc + bo, fontBoundingBoxDescent: desc - bo, emHeightAscent: asc + bo, emHeightDescent: desc - bo, hangingBaseline: asc * 0.8 + bo, alphabeticBaseline: bo, ideographicBaseline: -desc + bo });
    }
    _baselineOffset(asc, desc) {
        switch (this._s.baseline) {
            case 'top': return asc;
            case 'hanging': return asc * 0.8;
            case 'middle': return (asc - desc) / 2;
            case 'bottom': case 'ideographic': return -desc;
            default: return 0;
        }
    }
    _text(text, x, y, maxWidth, styleKey) {
        text = String(text);
        x = +x; y = +y;
        if (!finite(x, y) || !text) return;
        const s = this._s, inv = minv(s.m);
        if (!inv) return;
        if (maxWidth !== undefined) { maxWidth = +maxWidth; if (!(maxWidth > 0)) return; }
        const fa = this._fontArr(), r = W.cvMeasure(text, fa);
        if (!r) return;
        let w = r[0];
        let m = s.m;
        const al = s.align, left = al === 'left' || (al === 'start' && s.dir !== 'rtl') || (al === 'end' && s.dir === 'rtl');
        const center = al === 'center';
        let sc = 1;
        if (maxWidth !== undefined && w > maxWidth) sc = maxWidth / w;
        const ox = center ? -w * sc / 2 : left ? 0 : -w * sc;
        const oy = this._baselineOffset(r[1], r[2]);
        // text lives in the plane scaled horizontally by sc and translated so (x, y) + (ox, oy) is the origin
        const t = mmul(m, [sc, 0, 0, 1, x + ox, y + oy]);
        W.cvText(this._id, text, fa, new Float64Array(t), 0, 0, this._paintArr(s[styleKey], inv), this._compArr());
    }
    fillText(text, x, y, maxWidth) { this._text(text, x, y, maxWidth, 'fill'); }
    strokeText(text, x, y, maxWidth) { this._text(text, x, y, maxWidth, 'stroke'); }
}
pathMethods(CanvasRenderingContext2D.prototype);
hidden(CanvasRenderingContext2D.prototype, 'createPath', undefined);

class ImageData {
    constructor(a, b, c, d) {
        let w, h, data;
        if (a instanceof Uint8ClampedArray) {
            data = a; w = Math.trunc(+b);
            if (!(w > 0)) throw new DOMException("Failed to construct 'ImageData': The source width is zero or not a number.", 'IndexSizeError');
            if (data.length % 4) throw new DOMException("Failed to construct 'ImageData': The input data length is not a multiple of 4.", 'InvalidStateError');
            if ((data.length / 4) % w) throw new DOMException("Failed to construct 'ImageData': The input data length is not a multiple of (4 * width).", 'IndexSizeError');
            h = c === undefined ? data.length / 4 / w : Math.trunc(+c);
            if (h * w * 4 !== data.length) throw new DOMException("Failed to construct 'ImageData': The input data byte length is not equal to (4 * width * height).", 'IndexSizeError');
        } else {
            w = Math.trunc(+a); h = Math.trunc(+b);
            if (!(w > 0)) throw new DOMException("Failed to construct 'ImageData': The source width is zero or not a number.", 'IndexSizeError');
            if (!(h > 0)) throw new DOMException("Failed to construct 'ImageData': The source height is zero or not a number.", 'IndexSizeError');
            if (w * h > 64 * 1024 * 1024) throw new RangeError("Failed to construct 'ImageData': The requested image size exceeds the supported range.");
            data = new Uint8ClampedArray(w * h * 4);
        }
        Object.defineProperty(this, 'width', { value: w, enumerable: true });
        Object.defineProperty(this, 'height', { value: h, enumerable: true });
        Object.defineProperty(this, 'data', { value: data, enumerable: true });
        Object.defineProperty(this, 'colorSpace', { value: 'srgb', enumerable: true });
    }
}

// ---- sources of drawImage / createPattern
function canvasSource(v) {
    if (v instanceof HTMLImageElement) {
        const s = W.imgSize(v);
        if (!s || !s[0] || s[2] === 2) return { kind: 1, id: -1, w: 0, h: 0, broken: true };
        return { kind: 1, id: W.nodeIndex(v), w: s[0], h: s[1] };
    }
    if (v instanceof HTMLCanvasElement) {
        let id = CV_IDS.get(v);
        if (!id) {                          // never drawn on: an empty bitmap of the element's size
            const w = parseInt(W.getAttr(v, 'width'), 10), h = parseInt(W.getAttr(v, 'height'), 10);
            id = W.cvNew(isNaN(w) ? 300 : w, isNaN(h) ? 150 : h);
            if (!id) return null;
            CV_IDS.set(v, id);
        }
        return { kind: 2, id, w: W.cvSize(id, 0), h: W.cvSize(id, 1) };
    }
    if (v instanceof OffscreenCanvas || v instanceof ImageBitmap) {
        const id = CV_IDS.get(v);
        return id ? { kind: 2, id, w: W.cvSize(id, 0), h: W.cvSize(id, 1) } : { kind: 2, id: 0, w: 0, h: 0, broken: true };
    }
    if (v instanceof HTMLVideoElement) {
        const st = MS.get(v);
        if (!st || !st.id || !st.vw) return { kind: 3, id: 0, w: 0, h: 0, broken: true };
        return { kind: 3, id: st.id, w: st.vw, h: st.vh };
    }
    return null;
}

class ImageBitmap {
    constructor() { illegal(); }
    close() { const id = CV_IDS.get(this); if (id) { W.cvFree(id); CV_IDS.delete(this); } hidden(this, 'width', 0); hidden(this, 'height', 0); }
}
function makeBitmap(w, h) {
    const b = Object.create(ImageBitmap.prototype);
    const id = W.cvNew(w, h);
    if (!id) return null;
    CV_IDS.set(b, id);
    Object.defineProperty(b, 'width', { value: w, configurable: true, enumerable: true });
    Object.defineProperty(b, 'height', { value: h, configurable: true, enumerable: true });
    return b;
}
function createImageBitmap(src, a, b, c, d) {
    return new Promise((resolve, reject) => {
        let sx = 0, sy = 0, sw, sh;
        if (src instanceof ImageData) {
            sw = src.width; sh = src.height;
            if (typeof a === 'number' && arguments.length >= 5) { sx = a; sy = b; sw = c; sh = d; }
            const bm = makeBitmap(Math.abs(sw), Math.abs(sh));
            if (!bm) return reject(new DOMException('Out of memory', 'InvalidStateError'));
            W.cvPut(CV_IDS.get(bm), -sx, -sy, src.width, src.height, src.data, 0, 0, src.width, src.height);
            return resolve(bm);
        }
        const cs = canvasSource(src);
        if (!cs || !cs.w || !cs.h) return reject(new DOMException('The source image could not be decoded.', 'InvalidStateError'));
        sw = cs.w; sh = cs.h;
        if (typeof a === 'number' && arguments.length >= 5) { sx = a; sy = b; sw = c; sh = d; }
        const bm = makeBitmap(Math.abs(sw), Math.abs(sh));
        if (!bm) return reject(new DOMException('Out of memory', 'InvalidStateError'));
        W.cvDrawImage(CV_IDS.get(bm), cs.kind, cs.id, sx, sy, sw, sh, 0, 0, Math.abs(sw), Math.abs(sh), new Float64Array(IDENT), new Float64Array([0, 1, 0, 0, 0, 0]), 1);
        resolve(bm);
    });
}

function dataUrlToBlob(url, type) {
    const bin = atob(url.slice(url.indexOf(',') + 1));
    const bytes = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    return new Blob([bytes], { type: type || 'image/png' });
}

// ---- the canvas element
function canvasId(el) { return CV_IDS.get(el) || 0; }
function attrSize(el, name, dflt) { const v = parseInt(W.getAttr(el, name), 10); return v >= 0 ? v : dflt; }
function resizeCanvas(el, w, h) {
    const id = CV_IDS.get(el);
    if (id) {
        W.cvResize(id, w, h);
        const ctx = CTX_BY_CANVAS.get(el);
        if (ctx) { ctx._s = newState(); ctx._stack.length = 0; ctx._p = new PathBuilder(); }
    }
}
accessor(HC, 'width', function () { return attrSize(this, 'width', 300); }, function (v) {
    v = Math.trunc(+v) || 0; if (v < 0) v = 0;
    setAttr(this, 'width', String(v));
    resizeCanvas(this, v, attrSize(this, 'height', 150));
});
accessor(HC, 'height', function () { return attrSize(this, 'height', 150); }, function (v) {
    v = Math.trunc(+v) || 0; if (v < 0) v = 0;
    setAttr(this, 'height', String(v));
    resizeCanvas(this, attrSize(this, 'width', 300), v);
});
methods(HC, {
    getContext(type, attrs) {
        type = String(type);
        if (type !== '2d') return glGetContext(this, type, attrs, false, 0);
        let ctx = CTX_BY_CANVAS.get(this);
        if (ctx) return ctx;
        let id = CV_IDS.get(this);
        const w = attrSize(this, 'width', 300), h = attrSize(this, 'height', 150);
        if (!id) { id = W.cvNew(w, h); if (!id) return null; CV_IDS.set(this, id); }
        else W.cvResize(id, w, h);
        W.cvBind(id, this);
        ctx = new CanvasRenderingContext2D(this, id, attrs);
        CTX_BY_CANVAS.set(this, ctx);
        return ctx;
    },
    toDataURL(type) { const id = CV_IDS.get(this); if (!id) { const w = attrSize(this, 'width', 300), h = attrSize(this, 'height', 150); if (!w || !h) return 'data:,'; const t = W.cvNew(w, h); const u = W.cvPng(t); W.cvFree(t); return u; } return W.cvSize(id, 0) && W.cvSize(id, 1) ? W.cvPng(id) : 'data:,'; },
    toBlob(cb, type) { const url = this.toDataURL(type); setTimeout(() => cb(url === 'data:,' ? null : dataUrlToBlob(url, 'image/png')), 0); },
    captureStream() { throw new DOMException('captureStream is not supported', 'NotSupportedError'); },
    transferControlToOffscreen() { throw new DOMException('Cannot transfer control', 'InvalidStateError'); }
});


// ==================== WebGL 2 / WebGL 1 (software GL engine, wjs_gl.c) ====================
// W.glOp(id, op, ...) dispatches into the C engine; opcodes here mirror GJ_* in wjs_gl.c.
const GJ = {
    SHADERSOURCE: 1, COMPILE: 2, GETSHADERLOG: 3, DELETESHADER: 4, CREATEPROGRAM: 5, ATTACH: 6, 
    LINK: 7, GETPROGLOG: 8, USEPROGRAM: 9, DELETEPROG: 10, GENBUFFER: 11, BINDBUFFER: 12, 
    BUFFERDATA: 13, BUFFERSUB: 14, DELETEBUFFER: 15, CREATEVAO: 16, BINDVAO: 17, DELETEVAO: 18, 
    ATTRIBPTR: 19, ENABLEATTRIB: 20, DISABLEATTRIB: 21, ATTRIBDIV: 22, ATTRIB4F: 23, 
    CREATETEX: 24, BINDTEX: 25, ACTIVETEX: 26, TEXIMAGE2D: 27, TEXSUB2D: 28, TEXPARAMI: 29, 
    TEXPARAMF: 30, GENMIPMAP: 31, PIXELSTORE: 32, DELETETEX: 33, CREATEFBO: 34, BINDFBO: 35, 
    FBTEX2D: 36, FBRB: 37, FBCREATE_RB: 38, RBSTORE: 39, CHECKFB: 40, DELETEFBO: 41, 
    VIEWPORT: 42, SCISSOR: 43, ENABLE: 44, DISABLE: 45, CLEARCOLOR: 46, CLEARDEPTH: 47, 
    CLEARSTENCIL: 48, CLEAR: 49, DRAWARRAYS: 50, DRAWELEMENTS: 51, DRAWARRAYSI: 52, 
    DRAWELEMENTSI: 53, U1I: 54, U2I: 55, U3I: 56, U4I: 57, U1F: 58, U2F: 59, U3F: 60, U4F: 61, 
    U1FV: 62, U2FV: 63, U3FV: 64, U4FV: 65, U1IV: 66, U2IV: 67, U3IV: 68, U4IV: 69, U1UIV: 70, 
    U2UIV: 71, U3UIV: 72, U4UIV: 73, UM2FV: 74, UM3FV: 75, UM4FV: 76, UM23FV: 77, UM32FV: 78, 
    UM24FV: 79, UM42FV: 80, UM34FV: 81, UM43FV: 82, GETUNIFORMLOC: 83, GETATTRIBLOC: 84, 
    BLENDFUNC: 85, BLENDFUNCSEP: 86, BLENDCOLOR: 87, BLENDEQ: 88, BLENDEQSEP: 89, DEPTHFUNC: 90, 
    DEPTHMASK: 91, STENCILFUNC: 92, STENCILFUNCSEP: 93, STENCILOP: 94, STENCILOPSEP: 95, 
    STENCILMASK: 96, STENCILMASKSEP: 97, CULLFACE: 98, FRONTFACE: 99, COLORMASK: 100, 
    DEPTHRANGE: 101, POLYGONOFFSET: 102, LOGICOP: 103, LINEWIDTH: 104, PRIMRESTART: 105, 
    READPIXELS: 106, GETERROR: 107, CREATEQUERY: 108, BEGINQ: 109, ENDQ: 110, DELETEQ: 111, 
    GETQUERYPARAM: 112, BINDUBO: 113, DRAWBUFFERS: 114, READBUFFER: 115, BLITFB: 116, 
    CREATESAMPLER: 117, BINDSAMPLER: 118, DELETESAMPLER: 119, TEXSTORAGE2D: 120, FENCESYNC: 121, 
    CLIENTWAITSYNC: 122, DELETESYNC: 123, GETSTRING: 124, GETPARAMETER: 125, 
    GETACTIVEUNIFORM: 126, GETACTIVEATTRIB: 127, GETSHADERSOURCE: 128, CREATESHADER: 129, 
    PROGPARAM: 130, 
};
const GL_INFO = { vendor: 'okernel', renderer: 'okernel software GL (WebGL 2.0 / GLES 3.0)' };

// GL constants (spec values; exposed on the context objects and the interface objects)
const GLC = {
    DEPTH_BUFFER_BIT: 0x100, STENCIL_BUFFER_BIT: 0x400, COLOR_BUFFER_BIT: 0x4000,
    POINTS: 0, LINES: 1, LINE_LOOP: 2, LINE_STRIP: 3, TRIANGLES: 4, TRIANGLE_STRIP: 5, TRIANGLE_FAN: 6,
    ZERO: 0, ONE: 1, SRC_COLOR: 0x300, ONE_MINUS_SRC_COLOR: 0x301, SRC_ALPHA: 0x302, ONE_MINUS_SRC_ALPHA: 0x303,
    DST_ALPHA: 0x304, ONE_MINUS_DST_ALPHA: 0x305, DST_COLOR: 0x306, ONE_MINUS_DST_COLOR: 0x307,
    SRC_ALPHA_SATURATE: 0x308, CONSTANT_COLOR: 0x8001, ONE_MINUS_CONSTANT_COLOR: 0x8002,
    CONSTANT_ALPHA: 0x8003, ONE_MINUS_CONSTANT_ALPHA: 0x8004,
    FUNC_ADD: 0x8006, FUNC_SUBTRACT: 0x8007, FUNC_REVERSE_SUBTRACT: 0x8008, MIN: 0x8009, MAX: 0x800A,
    BLEND_EQUATION: 0x8009, BLEND_EQUATION_RGB: 0x8009, BLEND_EQUATION_ALPHA: 0x883D,
    NEVER: 0x200, LESS: 0x201, EQUAL: 0x202, LEQUAL: 0x203, GREATER: 0x204, NOTEQUAL: 0x205,
    GEQUAL: 0x206, ALWAYS: 0x207,
    KEEP: 0x1E00, REPLACE: 0x1E01, INCR: 0x1E02, DECR: 0x1E03, INVERT: 0x150A, INCR_WRAP: 0x8507, DECR_WRAP: 0x8508,
    CW: 0x900, CCW: 0x901, FRONT: 0x404, BACK: 0x405, FRONT_AND_BACK: 0x408,
    CULL_FACE: 0xB44, BLEND: 0xBE2, DITHER: 0xBD0, STENCIL_TEST: 0xB90, DEPTH_TEST: 0xB71,
    SCISSOR_TEST: 0xC11, POLYGON_OFFSET_FILL: 0x8037, SAMPLE_ALPHA_TO_COVERAGE: 0x809E, SAMPLE_COVERAGE: 0x80A0,
    RASTERIZER_DISCARD: 0x88C8, PRIMITIVE_RESTART_FIXED_INDEX: 0x8D69,
    COMPILE_STATUS: 0x8B81, LINK_STATUS: 0x8B82, VALIDATE_STATUS: 0x8B83, DELETE_STATUS: 0x8B80,
    CURRENT_PROGRAM: 0x8B8D, VERTEX_SHADER: 0x8B31, FRAGMENT_SHADER: 0x8B30,
    ARRAY_BUFFER: 0x8892, ELEMENT_ARRAY_BUFFER: 0x8893, STATIC_DRAW: 0x88E4, DYNAMIC_DRAW: 0x88E8, STREAM_DRAW: 0x88E0,
    FLOAT: 0x1406, INT: 0x1404, UNSIGNED_INT: 0x1405, UNSIGNED_BYTE: 0x1401, UNSIGNED_SHORT: 0x1403,
    BYTE: 0x1400, SHORT: 0x1402, HALF_FLOAT: 0x140B,
    FLOAT_VEC2: 0x8B50, FLOAT_VEC3: 0x8B51, FLOAT_VEC4: 0x8B52, INT_VEC2: 0x8B53, INT_VEC3: 0x8B54,
    INT_VEC4: 0x8B55, BOOL: 0x8B56, BOOL_VEC2: 0x8B57, BOOL_VEC3: 0x8B58, BOOL_VEC4: 0x8B59,
    FLOAT_MAT2: 0x8B5A, FLOAT_MAT3: 0x8B5B, FLOAT_MAT4: 0x8B5C, FLOAT_MAT2x3: 0x8B65, FLOAT_MAT2x4: 0x8B66,
    FLOAT_MAT3x2: 0x8B67, FLOAT_MAT3x4: 0x8B68, FLOAT_MAT4x2: 0x8B69, FLOAT_MAT4x3: 0x8B6A,
    SAMPLER_2D: 0x8B5E, SAMPLER_CUBE: 0x8B60, SAMPLER_3D: 0x8B5F, SAMPLER_2D_ARRAY: 0x8DC1,
    SAMPLER_2D_SHADOW: 0x8B62, SAMPLER_CUBE_SHADOW: 0x8DC5, SAMPLER_2D_ARRAY_SHADOW: 0x8DC4,
    TEXTURE_2D: 0xDE1, TEXTURE_3D: 0x806F, TEXTURE_2D_ARRAY: 0x8C1A, TEXTURE_CUBE_MAP: 0x8513, TEXTURE0: 0x84C0,
    TEXTURE_MIN_FILTER: 0x2800, TEXTURE_MAG_FILTER: 0x2801, TEXTURE_WRAP_S: 0x2802, TEXTURE_WRAP_T: 0x2803,
    TEXTURE_WRAP_R: 0x8072, NEAREST: 0x2600, LINEAR: 0x2601, NEAREST_MIPMAP_NEAREST: 0x2700,
    NEAREST_MIPMAP_LINEAR: 0x2702, LINEAR_MIPMAP_NEAREST: 0x2701, LINEAR_MIPMAP_LINEAR: 0x2703,
    REPEAT: 0x2901, CLAMP_TO_EDGE: 0x812F, MIRRORED_REPEAT: 0x8370, CLAMP_TO_BORDER: 0x812D,
    RGBA8: 0x8058, RGB8: 0x8051, RGBA: 0x1908, RGB: 0x1907, RED: 0x1903, RG: 0x8223, ALPHA: 0x1906,
    LUMINANCE_ALPHA: 0x190A, LUMINANCE: 0x1909,
    RGBA4: 0x8054, RGB5_A1: 0x8057, RGB565: 0x8363, RGBA16F: 0x881A, RGBA32F: 0x8814, RGB16F: 0x881B,
    R16F: 0x822D, R32F: 0x822E, RG16F: 0x822F, RG32F: 0x8230, R8: 0x8229 - 0x8229 + 0x8229, RG8: 0x822B,
    DEPTH_COMPONENT16: 0x81A5, DEPTH_COMPONENT24: 0x81A6, DEPTH_COMPONENT32F: 0x8CAC,
    DEPTH_COMPONENT: 0x1902, STENCIL_INDEX8: 0x8D48, DEPTH24_STENCIL8: 0x88F0, DEPTH32F_STENCIL8: 0x8CAD,
    RGBA4_2: 0, SRGB8_ALPHA8: 0x8C43,
    UNPACK_ALIGNMENT: 0xCF5, PACK_ALIGNMENT: 0xCF6, UNPACK_ROW_LENGTH: 0xCF2, UNPACK_SKIP_ROWS: 0xCF3,
    UNPACK_SKIP_PIXELS: 0xCF4, UNPACK_IMAGE_HEIGHT: 0x8CA7, UNPACK_COLORSPACE_CONVERSION_WEBGL: 0x9243,
    UNPACK_FLIP_Y_WEBGL: 0x9240, UNPACK_PREMULTIPLY_ALPHA_WEBGL: 0x9241,
    FRAMEBUFFER: 0x8D40, RENDERBUFFER: 0x8D41, COLOR_ATTACHMENT0: 0x8CE0, DEPTH_ATTACHMENT: 0x8D00,
    STENCIL_ATTACHMENT: 0x8D20, DEPTH_STENCIL_ATTACHMENT: 0x821A,
    COLOR_ATTACHMENT1: 0x8CE1, COLOR_ATTACHMENT2: 0x8CE2, COLOR_ATTACHMENT3: 0x8CE3,
    FRAMEBUFFER_COMPLETE: 0x8CD5, FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT: 0x8CD9,
    FRAMEBUFFER_UNSUPPORTED: 0x8CDD, FRAMEBUFFER_BINDING: 0x8CA6, RENDERBUFFER_BINDING: 0x8CA7,
    READ_FRAMEBUFFER: 0x8CA8, DRAW_FRAMEBUFFER: 0x8CA9,
    COLOR: 0x1800, DEPTH: 0x1801, STENCIL: 0x1802,
    VERTEX_ATTRIB_ARRAY_ENABLED: 0x8622, VERTEX_ATTRIB_ARRAY_SIZE: 0x8623,
    VERTEX_ATTRIB_ARRAY_STRIDE: 0x8624, VERTEX_ATTRIB_ARRAY_TYPE: 0x8625,
    VERTEX_ATTRIB_ARRAY_NORMALIZED: 0x8626, VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: 0x889F,
    VERTEX_ATTRIB_ARRAY_DIVISOR: 0x88FE, CURRENT_VERTEX_ATTRIB: 0x8626 + 1,
    MAX_VERTEX_ATTRIBS: 0x8869, MAX_TEXTURE_SIZE: 0xD33, MAX_DRAW_BUFFERS: 0x8824,
    MAX_COMBINED_TEXTURE_IMAGE_UNITS: 0x8B4D, MAX_VERTEX_TEXTURE_IMAGE_UNITS: 0x8B4C,
    MAX_TEXTURE_IMAGE_UNITS: 0x8872, MAX_SAMPLES: 0xD32, MAX_RENDERBUFFER_SIZE: 0x84E8,
    ALIASED_LINE_WIDTH_RANGE: 0x84E0, ALIASED_POINT_SIZE_RANGE: 0x846D,
    ANY_SAMPLES_PASSED: 0x8C2F, ANY_SAMPLES_PASSED_CONSERVATIVE: 0x8D6A,
    QUERY_RESULT_AVAILABLE: 0x8867, QUERY_RESULT: 0x8866,
    TRANSFORM_FEEDBACK_BUFFER: 0x8C8E, COPY_READ_BUFFER: 0x8F36, COPY_WRITE_BUFFER: 0x8F37,
    PIXEL_UNPACK_BUFFER: 0x88EC, PIXEL_PACK_BUFFER: 0x88EB,
    VENDOR: 0x1F00, RENDERER: 0x1F01, VERSION: 0x1F02, SHADING_LANGUAGE_VERSION: 0x8B8C,
    INVALID_ENUM: 0x500, INVALID_VALUE: 0x501, INVALID_OPERATION: 0x502, OUT_OF_MEMORY: 0x505,
    INVALID_FRAMEBUFFER_OPERATION: 0x506, CONTEXT_LOST_WEBGL: 0x9242, NO_ERROR: 0,
    UNMASKED_VENDOR_WEBGL: 0x9245, UNMASKED_RENDERER_WEBGL: 0x9246,
    TEXTURE_IMMUTABLE_FORMAT: 0x912F, UNIFORM_BLOCK_BINDING: 0x8A3F,
    ACTIVE_UNIFORMS: 0x8B86, ACTIVE_ATTRIBUTES: 0x8B89, ACTIVE_UNIFORM_BLOCKS: 0x8A3D,
    BLEND_SRC_RGB: 0x80C9, BLEND_DST_RGB: 0x80C8, BLEND_SRC_ALPHA: 0x80CB, BLEND_DST_ALPHA: 0x80CA,
    BLEND_COLOR: 0x8005, COLOR_CLEAR_VALUE: 0xC22, DEPTH_CLEAR_VALUE: 0xC23, STENCIL_CLEAR_VALUE: 0xC24,
    COLOR_WRITEMASK: 0xC23 + 1, DEPTH_WRITEMASK: 0xB2, STENCIL_WRITEMASK: 0x8801 + 0, STENCIL_BACK_WRITEMASK: 0x8805,
    DEPTH_FUNC: 0xB4, STENCIL_FUNC: 0x912, STENCIL_REF: 0x917, STENCIL_VALUE_MASK: 0x913,
    STENCIL_FAIL: 0x914, STENCIL_PASS_DEPTH_FAIL: 0x915, STENCIL_PASS_DEPTH_PASS: 0x916,
    STENCIL_BACK_FUNC: 0x8800, STENCIL_BACK_REF: 0x8CA3, STENCIL_BACK_VALUE_MASK: 0x8CA4,
    STENCIL_BACK_FAIL: 0x8801, STENCIL_BACK_PASS_DEPTH_FAIL: 0x8802, STENCIL_BACK_PASS_DEPTH_PASS: 0x8803,
    VIEWPORT: 0xBA2, SCISSOR_BOX: 0xC10, CULL_FACE_MODE: 0xB45, FRONT_FACE: 0xB46,
    ACTIVE_TEXTURE: 0x84E0, TEXTURE_BINDING_2D: 0x8069, TEXTURE_BINDING_CUBE_MAP: 0x8514,
};
GLC.R8 = 0x8229;
GLC.RG = 0x8227;

// resource wrapper objects (spec-shaped, opaque)
class WebGLShader { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLProgram { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLBuffer { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLVertexArrayObject { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLTexture { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLFramebuffer { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLRenderbuffer { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLSampler { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLQuery { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLSync { constructor(id) { hidden(this, '_id', id); this._deleted = false; } }
class WebGLUniformLocation { constructor(id) { hidden(this, '_id', id); } }

function makeGLContext(kind) {   // kind 2 = WebGL2, 1 = WebGL1
    const is2 = kind === 2;
    class GLRenderingContext {
        constructor(canvas, id, attrs) {
            this.canvas = canvas;
            hidden(this, '_id', id);
            this._attrs = attrs || {};
            this.drawingBufferWidth = attrSize(canvas, 'width', 300);
            this.drawingBufferHeight = attrSize(canvas, 'height', 150);
            this._locCache = new Map();
        }
        getContextAttributes() {
            const a = this._attrs;
            return { alpha: a.alpha !== false, antialias: !!a.antialias && false, depth: a.depth !== false,
                     failIfMajorPerformanceCaveat: false, powerPreference: 'default',
                     premultipliedAlpha: a.premultipliedAlpha !== false,
                     preserveDrawingBuffer: !!a.preserveDrawingBuffer, stencil: !!a.stencil,
                     desynchronized: false, colorSpace: 'srgb' };
        }
        _sync() {
            const w = attrSize(this.canvas, 'width', 300), h = attrSize(this.canvas, 'height', 150);
            if (w !== this.drawingBufferWidth || h !== this.drawingBufferHeight) {
                W.glResize(this._id, w, h);
                this.drawingBufferWidth = w;
                this.drawingBufferHeight = h;
            }
        }
        // ---- shaders / programs
        createShader(type) { const id = W.glOp(this._id, GJ.CREATESHADER, type); return id ? new WebGLShader(id) : null; }
        shaderSource(sh, src) { if (sh && !sh._deleted) W.glOp(this._id, GJ.SHADERSOURCE, sh._id, String(src)); }
        getShaderSource(sh) { const s = W.glOp(this._id, GJ.GETSHADERSOURCE, sh._id); return s === null ? null : s; }
        compileShader(sh) { this._sync(); if (sh) sh._ok = !!W.glOp(this._id, GJ.COMPILE, sh._id); }
        getShaderParameter(sh, p) {
            if (p === GLC.COMPILE_STATUS) { return !!sh._ok; }
            if (p === GLC.DELETE_STATUS) return !!sh._deleted;
            return null;
        }
        getShaderInfoLog(sh) { return W.glOp(this._id, GJ.GETSHADERLOG, sh._id) || ''; }
        deleteShader(sh) { if (sh) { W.glOp(this._id, GJ.DELETESHADER, sh._id); sh._deleted = true; } }
        createProgram() { const id = W.glOp(this._id, GJ.CREATEPROGRAM); return id ? new WebGLProgram(id) : null; }
        attachShader(p, sh) { if (p && sh) W.glOp(this._id, GJ.ATTACH, p._id, sh._id); }
        linkProgram(p) { this._sync(); if (p) p._ok = !!W.glOp(this._id, GJ.LINK, p._id); }
        getProgramParameter(p, k) {
            if (k === GLC.LINK_STATUS) return !!p._ok;
            if (k === GLC.DELETE_STATUS) return !!p._deleted;
            if (k === GLC.VALIDATE_STATUS) return true;
            if (k === GLC.ACTIVE_UNIFORMS || k === GLC.ACTIVE_ATTRIBUTES || k === GLC.ACTIVE_UNIFORM_BLOCKS)
                return W.glOp(this._id, GJ.PROGPARAM, p._id, k);
            return null;
        }
        getProgramInfoLog(p) { return W.glOp(this._id, GJ.GETPROGLOG, p._id) || ''; }
        deleteProgram(p) { if (p) { W.glOp(this._id, GJ.DELETEPROG, p._id); p._deleted = true; } }
        useProgram(p) { W.glOp(this._id, GJ.USEPROGRAM, p ? p._id : 0); }
        validateProgram() { }
        getAttachedShaders() { return []; }
        // ---- buffers
        createBuffer() { const id = W.glOp(this._id, GJ.GENBUFFER); return id ? new WebGLBuffer(id) : null; }
        _curBuf(t) { return t === GLC.ELEMENT_ARRAY_BUFFER ? (this._curElemId || 0) : (this._curBufferId || 0); }
        _curTex() { return this._curTexId || 0; }
        _curFbo() { return this._fboId || 0; }
        bindBuffer(t, b) { W.glOp(this._id, GJ.BINDBUFFER, t, b ? b._id : 0); }
        bufferData(t, data, usage) {
            if (typeof data === 'number') { W.glOp(this._id, GJ.BUFFERDATA, this._curBuf(t), data, usage); return; }
            if (data instanceof ArrayBuffer) data = new Uint8Array(data);
            W.glOp(this._id, GJ.BUFFERDATA, this._curBuf(t), data, usage);
        }
        bufferSubData(t, off, data) {
            if (data instanceof ArrayBuffer) data = new Uint8Array(data);
            W.glOp(this._id, GJ.BUFFERSUB, this._curBuf(t), data, off);
        }
        deleteBuffer(b) { if (b) { W.glOp(this._id, GJ.DELETEBUFFER, b._id); b._deleted = true; } }
        createVertexArray() { const id = W.glOp(this._id, GJ.CREATEVAO); return id ? new WebGLVertexArrayObject(id) : null; }
        bindVertexArray(v) { W.glOp(this._id, GJ.BINDVAO, v ? v._id : 0); }
        deleteVertexArray(v) { if (v) { W.glOp(this._id, GJ.DELETEVAO, v._id); v._deleted = true; } }
        isVertexArray(v) { return v instanceof WebGLVertexArrayObject; }
        vertexAttribPointer(loc, size, type, norm, stride, off) {
            W.glOp(this._id, GJ.ATTRIBPTR, loc, size, type, norm ? 1 : 0, 0, stride, off);
        }
        vertexAttribIPointer(loc, size, type, stride, off) {
            W.glOp(this._id, GJ.ATTRIBPTR, loc, size, type, 0, 1, stride, off);
        }
        enableVertexAttribArray(l) { W.glOp(this._id, GJ.ENABLEATTRIB, l); }
        disableVertexAttribArray(l) { W.glOp(this._id, GJ.DISABLEATTRIB, l); }
        vertexAttribDivisor(l, d) { W.glOp(this._id, GJ.ATTRIBDIV, l, d); }
        vertexAttrib1f(l, x) { W.glOp(this._id, GJ.ATTRIB4F, l, x, 0, 0, 1); }
        vertexAttrib2f(l, x, y) { W.glOp(this._id, GJ.ATTRIB4F, l, x, y, 0, 1); }
        vertexAttrib3f(l, x, y, z) { W.glOp(this._id, GJ.ATTRIB4F, l, x, y, z, 1); }
        vertexAttrib4f(l, x, y, z, w) { W.glOp(this._id, GJ.ATTRIB4F, l, x, y, z, w); }
        // ---- textures
        createTexture() { const id = W.glOp(this._id, GJ.CREATETEX); return id ? new WebGLTexture(id) : null; }
        bindTexture(t, x) { if (t === undefined) t = null; W.glOp(this._id, GJ.BINDTEX, t, x ? x._id : 0); }
        activeTexture(u) { W.glOp(this._id, GJ.ACTIVETEX, u); }
        pixelStorei(p, v) { W.glOp(this._id, GJ.PIXELSTORE, p, v); }
        texParameteri(t, p, v) { W.glOp(this._id, GJ.TEXPARAMI, this._curTex(), p, v); }
        texParameterf(t, p, v) { W.glOp(this._id, GJ.TEXPARAMF, this._curTex(), p, v); }
        generateMipmap(t) { W.glOp(this._id, GJ.GENMIPMAP, this._curTex()); }
        deleteTexture(x) { if (x) { W.glOp(this._id, GJ.DELETETEX, x._id); x._deleted = true; } }
        texImage2D(target, level, ifmt, w, h, border, fmt, type, pixels) {
            this._sync();
            if (arguments.length === 6) { fmt = ifmt; type = w; pixels = h; w = level; h = ifmt; level = 0; ifmt = fmt; }  // (6-arg overload)
            let bytes = null;
            if (pixels instanceof ArrayBuffer) bytes = new Uint8Array(pixels);
            else if (pixels && pixels.buffer && pixels.BYTES_PER_ELEMENT) bytes = pixels;
            else if (pixels && pixels.data && pixels.width !== undefined) { bytes = pixels.data; }   // ImageData
            else if (pixels && pixels._is2dcanvas) { bytes = W.cvGetBytes(pixels._id); w = pixels._w2; h = pixels._h2; }
            if (bytes === null || bytes === undefined) bytes = new Uint8Array(0);
            const ok = W.glOp(this._id, GJ.TEXIMAGE2D, this._curTex(), ifmt, level, w, h, fmt, type, bytes);
            if (!ok) throw new DOMException('texImage2D failed', 'INVALID_VALUE');
        }
        texSubImage2D(target, level, xo, yo, w, h, fmt, type, pixels) {
            if (arguments.length === 9) { } else { pixels = h; type = fmt; fmt = w; h = yo; w = xo; yo = level; level = target; target = 0xDE1; }
            let bytes = pixels instanceof ArrayBuffer ? new Uint8Array(pixels) : (pixels && pixels.data ? pixels.data : pixels);
            W.glOp(this._id, GJ.TEXSUB2D, this._curTex(), level, xo, yo, w, h, bytes, fmt, type);
        }
        texStorage2D(target, levels, ifmt, w, h) {
            W.glOp(this._id, GJ.TEXSTORAGE2D, this._curTex(), ifmt, levels, w, h);
        }
        // ---- FBOs / RBs
        createFramebuffer() { const id = W.glOp(this._id, GJ.CREATEFBO); return id ? new WebGLFramebuffer(id) : null; }
        bindFramebuffer(t, f) { W.glOp(this._id, GJ.BINDFBO, t, f ? f._id : 0); }
        framebufferTexture2D(t, att, texTarget, tex, level) { W.glOp(this._id, GJ.FBTEX2D, this._curFbo(), att, tex ? tex._id : 0, level || 0); }
        framebufferRenderbuffer(t, att, rbTarget, rb) { W.glOp(this._id, GJ.FBRB, this._curFbo(), att, rb ? rb._id : 0); }
        checkFramebufferStatus(t) { return W.glOp(this._id, GJ.CHECKFB, this._curFbo()); }
        deleteFramebuffer(f) { if (f) { W.glOp(this._id, GJ.DELETEFBO, f._id); f._deleted = true; } }
        createRenderbuffer() { const id = W.glOp(this._id, GJ.FBCREATE_RB); return id ? new WebGLRenderbuffer(id) : null; }
        bindRenderbuffer(t, r) { }
        renderbufferStorage(t, ifmt, w, h) { W.glOp(this._id, GJ.RBSTORE, this._curRb(), ifmt, w, h, 1); }
        renderbufferStorageMultisample(t, samples, ifmt, w, h) { W.glOp(this._id, GJ.RBSTORE, this._curRb(), ifmt, w, h, samples); }
        deleteRenderbuffer(r) { if (r) r._deleted = true; }
        _curRb() { return this._rbId || 0; }
        // ---- state
        viewport(x, y, w, h) { W.glOp(this._id, GJ.VIEWPORT, x, y, w, h); }
        scissor(x, y, w, h) { W.glOp(this._id, GJ.SCISSOR, x, y, w, h); }
        enable(c) { W.glOp(this._id, GJ.ENABLE, c); }
        disable(c) { W.glOp(this._id, GJ.DISABLE, c); }
        clearColor(r, g, b, a) { W.glOp(this._id, GJ.CLEARCOLOR, r, g, b, a); }
        clearDepth(d) { W.glOp(this._id, GJ.CLEARDEPTH, d); }
        clearStencil(s) { W.glOp(this._id, GJ.CLEARSTENCIL, s); }
        clear(m) { this._sync(); W.glOp(this._id, GJ.CLEAR, m); }
        depthFunc(f) { W.glOp(this._id, GJ.DEPTHFUNC, f); }
        depthMask(m) { W.glOp(this._id, GJ.DEPTHMASK, m ? 1 : 0); }
        depthRange(n, f) { W.glOp(this._id, GJ.DEPTHRANGE, n, f); }
        blendFunc(s, d) { W.glOp(this._id, GJ.BLENDFUNC, s, d); }
        blendFuncSeparate(sr, dr, sa, da) { W.glOp(this._id, GJ.BLENDFUNCSEP, sr, dr, sa, da); }
        blendColor(r, g, b, a) { W.glOp(this._id, GJ.BLENDCOLOR, r, g, b, a); }
        blendEquation(e) { W.glOp(this._id, GJ.BLENDEQ, e); }
        blendEquationSeparate(rgb, a) { W.glOp(this._id, GJ.BLENDEQSEP, rgb, a); }
        stencilFunc(f, ref, mask) { W.glOp(this._id, GJ.STENCILFUNC, f, ref, mask); }
        stencilFuncSeparate(face, f, ref, mask) { W.glOp(this._id, GJ.STENCILFUNCSEP, face, f, ref, mask); }
        stencilOp(sf, dpf, pp) { W.glOp(this._id, GJ.STENCILOP, sf, dpf, pp); }
        stencilOpSeparate(face, sf, dpf, pp) { W.glOp(this._id, GJ.STENCILOPSEP, face, sf, dpf, pp); }
        stencilMask(m) { W.glOp(this._id, GJ.STENCILMASK, m); }
        stencilMaskSeparate(face, m) { W.glOp(this._id, GJ.STENCILMASKSEP, face, m); }
        cullFace(m) { W.glOp(this._id, GJ.CULLFACE, m); }
        frontFace(m) { W.glOp(this._id, GJ.FRONTFACE, m); }
        colorMask(r, g, b, a) { W.glOp(this._id, GJ.COLORMASK, r ? 1 : 0, g ? 1 : 0, b ? 1 : 0, a ? 1 : 0); }
        polygonOffset(u, s) { W.glOp(this._id, GJ.POLYGONOFFSET, u, s); }
        logicOp(op) { W.glOp(this._id, GJ.LOGICOP, op); }
        lineWidth(w) { W.glOp(this._id, GJ.LINEWIDTH, w); }
        sampleCoverage(v, invert) { }
        // ---- draws
        drawArrays(mode, first, count) { this._sync(); W.glOp(this._id, GJ.DRAWARRAYS, mode, first, count); }
        drawElements(mode, count, type, off) { this._sync(); W.glOp(this._id, GJ.DRAWELEMENTS, mode, count, type, off); }
        drawArraysInstanced(mode, first, count, ic) { this._sync(); W.glOp(this._id, GJ.DRAWARRAYSI, mode, first, count, ic); }
        drawElementsInstanced(mode, count, type, off, ic) { this._sync(); W.glOp(this._id, GJ.DRAWELEMENTSI, mode, count, type, off, ic); }
        drawBuffers(b) { W.glOp(this._id, GJ.DRAWBUFFERS, b.length || 0); }
        readBuffer(b) { W.glOp(this._id, GJ.READBUFFER, b); }
        readPixels(x, y, w, h, fmt, type, out) {
            if (out instanceof ArrayBuffer) out = new Uint8Array(out);
            W.glOp(this._id, GJ.READPIXELS, x, y, w, h, fmt, type, out);
        }
        blitFramebuffer(sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter) {
            W.glOp(this._id, GJ.BLITFB, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, mask, filter);
        }
        // ---- uniforms
        getUniformLocation(p, name) {
            const key = p._id + '/' + name;
            if (this._locCache.has(key)) return this._locCache.get(key);
            const r = W.glOp(this._id, GJ.GETUNIFORMLOC, p._id, name);
            const loc = r === null ? null : new WebGLUniformLocation(r);
            this._locCache.set(key, loc);
            return loc;
        }
        getAttribLocation(p, name) { return W.glOp(this._id, GJ.GETATTRIBLOC, p._id, name); }
        uniform1i(l, v) { if (l) W.glOp(this._id, GJ.U1I, l._id, v); }
        uniform2i(l, a, b) { if (l) W.glOp(this._id, GJ.U2I, l._id, a, b); }
        uniform3i(l, a, b, c) { if (l) W.glOp(this._id, GJ.U3I, l._id, a, b, c); }
        uniform4i(l, a, b, c, d) { if (l) W.glOp(this._id, GJ.U4I, l._id, a, b, c, d); }
        _uloc(l) { return typeof l === 'number' ? l : (l ? l._id : 0); }
        uniform1f(l, v) { if (l) W.glOp(this._id, GJ.U1F, this._uloc(l), v); }
        uniform2f(l, a, b) { if (l) W.glOp(this._id, GJ.U2F, this._uloc(l), a, b); }
        uniform3f(l, a, b, c) { if (l) W.glOp(this._id, GJ.U3F, this._uloc(l), a, b, c); }
        uniform4f(l, a, b, c, d) { if (l) W.glOp(this._id, GJ.U4F, this._uloc(l), a, b, c, d); }
        uniform1fv(l, v) { if (l) W.glOp(this._id, GJ.U1FV, this._uloc(l), v); }
        uniform2fv(l, v) { if (l) W.glOp(this._id, GJ.U2FV, this._uloc(l), v); }
        uniform3fv(l, v) { if (l) W.glOp(this._id, GJ.U3FV, this._uloc(l), v); }
        uniform4fv(l, v) { if (l) W.glOp(this._id, GJ.U4FV, this._uloc(l), v); }
        uniform1iv(l, v) { if (l) W.glOp(this._id, GJ.U1IV, l._id, v); }
        uniform2iv(l, v) { if (l) W.glOp(this._id, GJ.U2IV, l._id, v); }
        uniform3iv(l, v) { if (l) W.glOp(this._id, GJ.U3IV, l._id, v); }
        uniform4iv(l, v) { if (l) W.glOp(this._id, GJ.U4IV, l._id, v); }
        uniform1uiv(l, v) { if (l) W.glOp(this._id, GJ.U1UIV, l._id, v); }
        uniform2uiv(l, v) { if (l) W.glOp(this._id, GJ.U2UIV, l._id, v); }
        uniform3uiv(l, v) { if (l) W.glOp(this._id, GJ.U3UIV, l._id, v); }
        uniform4uiv(l, v) { if (l) W.glOp(this._id, GJ.U4UIV, l._id, v); }
        uniformMatrix2fv(l, t, v) { if (l) W.glOp(this._id, GJ.UM2FV, this._uloc(l), t ? 1 : 0, v); }
        uniformMatrix3fv(l, t, v) { if (l) W.glOp(this._id, GJ.UM3FV, this._uloc(l), t ? 1 : 0, v); }
        uniformMatrix4fv(l, t, v) { if (l) W.glOp(this._id, GJ.UM4FV, this._uloc(l), t ? 1 : 0, v); }
        uniformMatrix2x3fv(l, t, v) { if (l) W.glOp(this._id, GJ.UM23FV, this._uloc(l), t ? 1 : 0, v); }
        uniformMatrix3x2fv(l, t, v) { if (l) W.glOp(this._id, GJ.UM32FV, this._uloc(l), t ? 1 : 0, v); }
        uniformMatrix2x4fv(l, t, v) { if (l) W.glOp(this._id, GJ.UM24FV, this._uloc(l), t ? 1 : 0, v); }
        uniformMatrix4x2fv(l, t, v) { if (l) W.glOp(this._id, GJ.UM42FV, this._uloc(l), t ? 1 : 0, v); }
        uniformMatrix3x4fv(l, t, v) { if (l) W.glOp(this._id, GJ.UM34FV, this._uloc(l), t ? 1 : 0, v); }
        uniformMatrix4x3fv(l, t, v) { if (l) W.glOp(this._id, GJ.UM43FV, this._uloc(l), t ? 1 : 0, v); }
        getActiveUniform(p, i) {
            const s = W.glOp(this._id, GJ.GETACTIVEUNIFORM, p._id, i);
            if (s === null) return null;
            const parts = s.split('|');
            return { name: parts[0], type: +parts[1], size: +parts[2] };
        }
        getActiveAttrib(p, i) {
            const s = W.glOp(this._id, GJ.GETACTIVEATTRIB, p._id, i);
            if (s === null) return null;
            const parts = s.split('|');
            return { name: parts[0], type: +parts[1], size: +parts[2] };
        }
        uniformBlockBinding(p, bi, b) { W.glOp(this._id, GJ.BINDUBO, bi, 0, 0, 0); }
        // ---- queries / misc
        createQuery() { const id = W.glOp(this._id, GJ.CREATEQUERY); return id ? new WebGLQuery(id) : null; }
        beginQuery(t, q) { if (q) W.glOp(this._id, GJ.BEGINQ, q._id, t); }
        endQuery(t) { W.glOp(this._id, GJ.ENDQ, this._qId || 0); }
        deleteQuery(q) { if (q) { W.glOp(this._id, GJ.DELETEQ, q._id); q._deleted = true; } }
        getQueryParameter(q, k) {
            const r = W.glOp(this._id, GJ.GETQUERYPARAM, q._id);
            if (k === GLC.QUERY_RESULT_AVAILABLE) return r !== null;
            if (k === GLC.QUERY_RESULT) return r === null ? null : !!r;
            return null;
        }
        fenceSync() { return new WebGLSync(1); }
        clientWaitSync() { return 0x911D; }   // ALREADY_SIGNALED
        deleteSync() { }
        isContextLost() { return false; }
        getError() { return W.glOp(this._id, GJ.GETERROR); }
        flush() { }
        finish() { }
        getExtension(name) {
            if (name === 'WEBGL_debug_renderer_info') {
                return { UNMASKED_VENDOR_WEBGL: 0x9245, UNMASKED_RENDERER_WEBGL: 0x9246 };
            }
            if (name === 'OES_vertex_array_object' || name === 'ANGLE_instanced_arrays' ||
                name === 'OES_texture_float' || name === 'OES_texture_half_float' ||
                name === 'OES_element_index_uint' || name === 'EXT_blend_minmax' ||
                name === 'WEBGL_lose_context' || name === 'EXT_frag_depth' ||
                name === 'WEBGL_depth_texture' || name === 'EXT_texture_filter_anisotropic') {
                return {};
            }
            return null;
        }
        getParameter(p) {
            switch (p) {
            case GLC.VENDOR: return 'okernel';
            case GLC.RENDERER: return GL_INFO.renderer;
            case 0x9245: return GL_INFO.vendor;
            case 0x9246: return GL_INFO.renderer;
            case GLC.VERSION: return is2 ? 'WebGL 2.0 (OpenGL ES 3.0 okernel)' : 'WebGL 1.0 (OpenGL ES 2.0 okernel)';
            case GLC.SHADING_LANGUAGE_VERSION: return is2 ? 'OpenGL ES GLSL ES 3.00 (okernel)' : 'OpenGL ES GLSL ES 1.00 (okernel)';
            case GLC.MAX_TEXTURE_SIZE: return W.glOp(this._id, GJ.GETPARAMETER, p) || 4096;
            case GLC.SCISSOR_BOX: return new Int32Array([0, 0, this.drawingBufferWidth, this.drawingBufferHeight]);
            case GLC.VIEWPORT: return new Int32Array([0, 0, this.drawingBufferWidth, this.drawingBufferHeight]);
            default: {
                const v = W.glOp(this._id, GJ.GETPARAMETER, p);
                return v === 0 ? null : v;
            }
            }
        }
        getShaderPrecisionFormat() { return { rangeMin: 127, rangeMax: 127, precision: 23 }; }
        // tracking hooks the prelude needs (buffer/texture binding at call time)
        _noteBuffer(t, id) {
            if (t === GLC.ARRAY_BUFFER) this._curBufferId = id;
            else if (t === GLC.ELEMENT_ARRAY_BUFFER) this._curElemId = id;
        }
        _noteTex(id) { this._curTexId = id; }
        _noteFbo(id) { this._fboId = id; }
        _noteRb(id) { this._rbId = id; }
        _noteQuery(id) { this._qId = id; }
    }
    // GL constants on the class + prototype
    for (const k in GLC) {
        try { Object.defineProperty(GLRenderingContext, k, { value: GLC[k], writable: false, enumerable: true }); } catch (e) { }
        try { Object.defineProperty(GLRenderingContext.prototype, k, { value: GLC[k], writable: false }); } catch (e) { }
    }
    // wrap the bind calls to track current bindings (needed by pointer/texImage ops)
    const origBindBuffer = GLRenderingContext.prototype.bindBuffer;
    GLRenderingContext.prototype.bindBuffer = function (t, b) {
        this._noteBuffer(t, b ? b._id : 0);
        W.glOp(this._id, GJ.BINDBUFFER, t, b ? b._id : 0);
    };
    const origBindTex = GLRenderingContext.prototype.bindTexture;
    GLRenderingContext.prototype.bindTexture = function (t, x) {
        this._noteTex(x ? x._id : 0);
        W.glOp(this._id, GJ.BINDTEX, t, x ? x._id : 0);
    };
    const origBindFbo = GLRenderingContext.prototype.bindFramebuffer;
    GLRenderingContext.prototype.bindFramebuffer = function (t, f) {
        this._noteFbo(f ? f._id : 0);
        W.glOp(this._id, GJ.BINDFBO, t, f ? f._id : 0);
    };
    const origBindRb = GLRenderingContext.prototype.bindRenderbuffer;
    GLRenderingContext.prototype.bindRenderbuffer = function (t, r) {
        this._noteRb(r ? r._id : 0);
    };
    const origBeginQ = GLRenderingContext.prototype.beginQuery;
    GLRenderingContext.prototype.beginQuery = function (t, q) {
        this._noteQuery(q ? q._id : 0);
        W.glOp(this._id, GJ.BEGINQ, q ? q._id : 0, t);
    };
    return GLRenderingContext;
}

const WebGL2RenderingContext = makeGLContext(2);
const WebGLRenderingContext = makeGLContext(1);
const GL_CTX_BY_CANVAS = new Map();

function glGetContext(canvas, type, attrs, isOff, offId) {
    const t = String(type);
    let kind = 0;
    if (t === 'webgl2') kind = 2;
    else if (t === 'webgl' || t === 'experimental-webgl') kind = 1;
    else return null;
    let ctx = GL_CTX_BY_CANVAS.get(canvas);
    if (ctx) return ctx._kind === kind ? ctx : null;
    const w = attrSize(canvas, 'width', 300), h = attrSize(canvas, 'height', 150);
    const id = W.glNew(w, h, attrs && attrs.alpha !== false ? 1 : 0, attrs && attrs.depth !== false ? 1 : 0,
                       attrs && attrs.stencil ? 1 : 0, attrs && attrs.premultipliedAlpha !== false ? 1 : 0,
                       attrs && attrs.preserveDrawingBuffer ? 1 : 0);
    if (!id) return null;
    const node = isOff ? -1 : W.nodeIndex(canvas);
    W.glBindNode(id, node);
    ctx = new (kind === 2 ? WebGL2RenderingContext : WebGLRenderingContext)(canvas, id, attrs);
    ctx._kind = kind;
    ctx.drawingBufferWidth = w;
    ctx.drawingBufferHeight = h;
    GL_CTX_BY_CANVAS.set(canvas, ctx);
    return ctx;
}

class OffscreenCanvas extends EventTarget {
    constructor(w, h) {
        super();
        w = Math.trunc(+w) || 0; h = Math.trunc(+h) || 0;
        const id = W.cvNew(w, h);
        if (!id) throw new DOMException('Out of memory', 'InvalidStateError');
        CV_IDS.set(this, id);
        hidden(this, '_w', w); hidden(this, '_h', h);
    }
    get width() { return this._w; }
    set width(v) { this._w = Math.trunc(+v) || 0; W.cvResize(CV_IDS.get(this), this._w, this._h); const c = CTX_BY_CANVAS.get(this); if (c) { c._s = newState(); c._stack.length = 0; c._p = new PathBuilder(); } }
    get height() { return this._h; }
    set height(v) { this._h = Math.trunc(+v) || 0; W.cvResize(CV_IDS.get(this), this._w, this._h); const c = CTX_BY_CANVAS.get(this); if (c) { c._s = newState(); c._stack.length = 0; c._p = new PathBuilder(); } }
    getContext(type, attrs) {
        if (String(type) !== '2d') return glGetContext(this, type, attrs, true, 0);
        let ctx = CTX_BY_CANVAS.get(this);
        if (!ctx) { ctx = new CanvasRenderingContext2D(this, CV_IDS.get(this), attrs); CTX_BY_CANVAS.set(this, ctx); }
        return ctx;
    }
    convertToBlob(opts) { return Promise.resolve(dataUrlToBlob(W.cvPng(CV_IDS.get(this)), 'image/png')); }
    transferToImageBitmap() {
        const bm = makeBitmap(this._w, this._h);
        W.cvDrawImage(CV_IDS.get(bm), 2, CV_IDS.get(this), 0, 0, this._w, this._h, 0, 0, this._w, this._h, new Float64Array(IDENT), new Float64Array([0, 1, 0, 0, 0, 0]), 0);
        return bm;
    }
}
reflectInt(HTMLOListElement.prototype, 'start', 'start', 1);
reflectBool(HTMLOListElement.prototype, 'reversed', 'reversed');
reflectInt(HTMLLIElement.prototype, 'value', 'value', 0);
reflectURL(HTMLEmbedElement.prototype, 'src', 'src');
reflect(HTMLObjectElement.prototype, 'data', 'data');
reflectURL(HTMLBaseElement.prototype, 'href', 'href');
accessor(HTMLProgressElement.prototype, 'value', function () { return parseFloat(W.getAttr(this, 'value')) || 0; }, function (v) { setAttr(this, 'value', String(v)); });
accessor(HTMLProgressElement.prototype, 'max', function () { return parseFloat(W.getAttr(this, 'max')) || 1; }, function (v) { setAttr(this, 'max', String(v)); });
reflect(HTMLTimeElement.prototype, 'dateTime', 'datetime');
reflect(HTMLDataElement.prototype, 'value', 'value');

// ---------------------------------------------------------------- custom elements
let ceActive = false;
// document.importNode(template.content, true): the copy belongs to the document, so the custom elements in it are upgraded
// before importNode returns (cloneNode of a fragment stays in the inert template document and does not). Polymer stamps every
// template this way and then assigns properties: on an element that is not upgraded yet they became plain own properties that
// the element's accessors never saw (yt-formatted-string kept is-empty and its text never showed).
function importNodeImpl(n, deep) {
    const c = n.cloneNode(!!deep);
    if (ceActive && c && W.ntype(c) === 11) for (let k = W.first(c); k; k = W.next(k)) ceUpgradeTree(k);
    return c;
}
function ceConnect(n) {
    if (W.ntype(n) !== 1) return;
    const walk = el => {
        const def = CE_BY_NAME.get(W.name(el));
        if (def) {
            if (Object.getPrototypeOf(el) !== def.ctor.prototype) ceUpgrade(el, def);
            else if (def.ctor.prototype.connectedCallback) { try { el.connectedCallback(); } catch (e) { report(e, 'connectedCallback'); } }
        }
        for (let c = W.first(el); c; c = W.next(c)) if (W.ntype(c) === 1) walk(c);
    };
    walk(n);
}
function ceDisconnect(n) {
    if (W.ntype(n) !== 1) return;
    const walk = el => {
        const def = CE_BY_NAME.get(W.name(el));
        if (def && Object.getPrototypeOf(el) === def.ctor.prototype && def.ctor.prototype.disconnectedCallback)
            try { el.disconnectedCallback(); } catch (e) { report(e, 'disconnectedCallback'); }
        for (let c = W.first(el); c; c = W.next(c)) if (W.ntype(c) === 1) walk(c);
    };
    walk(n);
}
function ceUpgrade(el, def) {
    if (Object.getPrototypeOf(el) === def.ctor.prototype) return;
    ceUpgrading = el;
    try { Reflect.construct(def.ctor, [], def.ctor); }
    catch (e) { report(e, 'custom element constructor <' + def.name + '>'); Object.setPrototypeOf(el, def.ctor.prototype); }
    ceUpgrading = null;
    const P = def.ctor.prototype;
    if (P.attributeChangedCallback && def.observed.length)
        for (const a of def.observed) { const v = W.getAttr(el, a); if (v !== null) try { el.attributeChangedCallback(a, null, v); } catch (e) { report(e, 'attributeChangedCallback'); } }
    if (W.connected(el) && P.connectedCallback) try { el.connectedCallback(); } catch (e) { report(e, 'connectedCallback'); }
}
function ceUpgradeTree(n, connected) {
    if (W.ntype(n) !== 1) return;
    const def = CE_BY_NAME.get(W.name(n));
    if (def) ceUpgrade(n, def);
    for (let c = W.first(n); c; c = W.next(c)) ceUpgradeTree(c, connected);
}
function ceAttrChanged(el, name, old, value) {
    const def = CE_BY_NAME.get(W.name(el));
    if (!def || Object.getPrototypeOf(el) !== def.ctor.prototype || !def.ctor.prototype.attributeChangedCallback) return;
    if (!def.observed.includes(name)) return;
    try { el.attributeChangedCallback(name, old, value); } catch (e) { report(e, 'attributeChangedCallback'); }
}
class CustomElementRegistry {
    define(name, ctor, opts) {
        name = String(name);
        if (!/^[a-z][a-z0-9._·À-￿]*-[a-z0-9._\-·À-￿]*$/.test(name)) throw new DOMException('"' + name + '" is not a valid custom element name', 'SyntaxError');
        if (CE_BY_NAME.has(name)) throw new DOMException('"' + name + '" has already been defined', 'NotSupportedError');
        if (typeof ctor !== 'function') throw new TypeError('constructor required');
        let observed = [];
        try { observed = Array.from(ctor.observedAttributes || [], String); } catch (e) {}
        const def = { name, ctor, observed };
        CE_BY_NAME.set(name, def);
        CE_BY_CTOR.set(ctor, name);
        ceActive = true;
        for (const el of W.query(document, cssEscape(name), true)) ceUpgrade(el, def);
        const w = CE_WAIT.get(name);
        if (w) { CE_WAIT.delete(name); w.resolve(ctor); }
    }
    get(name) { const d = CE_BY_NAME.get(String(name)); return d ? d.ctor : undefined; }
    getName(ctor) { return CE_BY_CTOR.get(ctor) || null; }
    whenDefined(name) {
        name = String(name);
        const d = CE_BY_NAME.get(name);
        if (d) return Promise.resolve(d.ctor);
        let w = CE_WAIT.get(name);
        if (!w) { let resolve; const p = new Promise(r => { resolve = r; }); w = { p, resolve }; CE_WAIT.set(name, w); }
        return w.p;
    }
    upgrade(root) { if (root instanceof Node) ceUpgradeTree(root, W.connected(root)); }
}

// ---------------------------------------------------------------- MutationObserver
let moActive = false;
const OBSERVERS = [];
let moQueued = false;
class MutationRecord {}
function moRecord(type, target, attr, old) {
    for (const o of OBSERVERS) {
        for (const reg of o._targets) {
            const opt = reg.opts;
            if (!(reg.node === target || (opt.subtree && isAncestor(reg.node, target)))) continue;
            if (type === 'attributes' && !opt.attributes) continue;
            if (type === 'attributes' && opt.attributeFilter && !opt.attributeFilter.includes(attr)) continue;
            if (type === 'childList' && !opt.childList) continue;
            if (type === 'characterData' && !opt.characterData) continue;
            const r = Object.assign(new MutationRecord(), { type, target, attributeName: type === 'attributes' ? attr : null,
                attributeNamespace: null, oldValue: (opt.attributeOldValue || opt.characterDataOldValue) ? old : null,
                addedNodes: nodeList([]), removedNodes: nodeList([]), previousSibling: null, nextSibling: null });
            if (type === 'childList') { r.addedNodes = nodeList(attr.added || []); r.removedNodes = nodeList(attr.removed || []); }
            o._records.push(r);
            break;
        }
    }
    if (!moQueued) {
        moQueued = true;
        queueMicrotask(() => {
            moQueued = false;
            for (const o of OBSERVERS.slice()) {
                if (!o._records.length) continue;
                const recs = o._records.splice(0);
                try { o._cb.call(o, recs, o); } catch (e) { report(e, 'MutationObserver callback'); }
            }
        });
    }
}
class MutationObserver {
    constructor(cb) { if (typeof cb !== 'function') throw new TypeError('callback required'); hidden(this, '_cb', cb); hidden(this, '_targets', []); hidden(this, '_records', []); }
    observe(node, opts) {
        opts = Object.assign({}, opts || {});
        if (opts.attributeOldValue || opts.attributeFilter) opts.attributes = true;
        if (opts.characterDataOldValue) opts.characterData = true;
        const ex = this._targets.find(t => t.node === node);
        if (ex) ex.opts = opts; else this._targets.push({ node, opts });
        if (!OBSERVERS.includes(this)) OBSERVERS.push(this);
        moActive = true;
        if (opts.childList) W.setMutationHook(true);
    }
    disconnect() { this._targets.length = 0; const i = OBSERVERS.indexOf(this); if (i >= 0) OBSERVERS.splice(i, 1); }
    takeRecords() { return this._records.splice(0); }
}
// childList records come from the C mutation hook (W.setMutationHook)
function moChildList(parent, added, removed) {
    if (moActive) moRecord('childList', parent, { added, removed }, null);
}

// IntersectionObserverEntry: a real class, as in browsers (pages feature-detect it: YouTube's polyfill replaces the
// observer unless 'intersectionRatio' is on IntersectionObserverEntry.prototype)
class IntersectionObserverEntry {
    constructor(init) { hidden(this, '_e', init || {}); }
}
for (const k of ['time', 'rootBounds', 'boundingClientRect', 'intersectionRect', 'isIntersecting', 'intersectionRatio', 'target'])
    accessor(IntersectionObserverEntry.prototype, k, function () { return this._e[k]; });

// ResizeObserver / IntersectionObserver. The shell wakes observersCheck() whenever a layout finished, the page scrolled or the
// viewport changed (W.obsActive tells it there is something to measure), so targets are re-measured like a browser's
// "update the rendering" step: resize observations first, then intersections.
const RO_LIST = [];
const IO_LIST = [];
function obsSync() { W.obsActive(RO_LIST.length + IO_LIST.length > 0); }
function observersCheck() {
    let ran = false;
    for (const o of RO_LIST.slice()) if (o._check()) ran = true;
    for (const o of IO_LIST.slice()) if (o._check()) ran = true;
    return ran;
}
const pxOf = v => { const f = parseFloat(v); return f === f ? f : 0; };

class ResizeObserver {
    constructor(cb) {
        if (typeof cb !== 'function') throw new TypeError("Failed to construct 'ResizeObserver': The callback provided as parameter 1 is not a function.");
        hidden(this, '_cb', cb); hidden(this, '_t', []);
    }
    observe(el) {
        if (this._t.some(t => t.el === el)) return;
        this._t.push({ el, w: 0, h: 0 });                 // the size last reported starts at 0x0: an element that has a size is reported once
        if (RO_LIST.indexOf(this) < 0) { RO_LIST.push(this); obsSync(); }
    }
    unobserve(el) {
        const i = this._t.findIndex(t => t.el === el);
        if (i >= 0) this._t.splice(i, 1);
        if (!this._t.length) this.disconnect();
    }
    disconnect() { this._t.length = 0; const i = RO_LIST.indexOf(this); if (i >= 0) { RO_LIST.splice(i, 1); obsSync(); } }
    _check() {
        const entries = [];
        for (const t of this._t) {
            const r = rectOf(t.el);
            let cw = r.width, ch = r.height, pl = 0, pt = 0;
            if (r.width > 0 || r.height > 0) {                  // the content box: the border box minus padding and border
                const cs = getComputedStyle(t.el);
                pl = pxOf(cs.paddingLeft) + pxOf(cs.borderLeftWidth); pt = pxOf(cs.paddingTop) + pxOf(cs.borderTopWidth);
                cw = Math.max(0, r.width - pl - pxOf(cs.paddingRight) - pxOf(cs.borderRightWidth));
                ch = Math.max(0, r.height - pt - pxOf(cs.paddingBottom) - pxOf(cs.borderBottomWidth));
            }
            if (cw === t.w && ch === t.h) continue;
            t.w = cw; t.h = ch;
            const cbox = [{ inlineSize: cw, blockSize: ch }], bbox = [{ inlineSize: r.width, blockSize: r.height }];
            entries.push({ target: t.el, contentRect: new DOMRect(pl, pt, cw, ch), borderBoxSize: bbox, contentBoxSize: cbox, devicePixelContentBoxSize: cbox });
        }
        if (!entries.length) return false;
        try { this._cb(entries, this); } catch (e) { report(e, 'ResizeObserver callback'); }
        return true;
    }
}

class IntersectionObserver {
    constructor(cb, opts) {
        if (typeof cb !== 'function') throw new TypeError("Failed to construct 'IntersectionObserver': The callback provided as parameter 1 is not a function.");
        opts = opts || {};
        hidden(this, '_cb', cb); hidden(this, '_t', []); hidden(this, '_q', []);
        this.root = opts.root || null;
        this.rootMargin = opts.rootMargin === undefined ? '0px 0px 0px 0px' : String(opts.rootMargin);
        const th = opts.threshold === undefined ? [0] : Array.isArray(opts.threshold) ? opts.threshold.map(Number) : [Number(opts.threshold)];
        this.thresholds = th.length ? th.sort((a, b) => a - b) : [0];
        const m = this.rootMargin.trim().split(/\s+/).map(pxOf);       // top right bottom left (px only; % is treated as 0)
        hidden(this, '_m', m.length === 1 ? [m[0], m[0], m[0], m[0]] : m.length === 2 ? [m[0], m[1], m[0], m[1]] : m.length === 3 ? [m[0], m[1], m[2], m[1]] : m.slice(0, 4));
    }
    observe(el) {
        if (this._t.some(t => t.el === el)) return;
        this._t.push({ el, idx: -2, inter: false });      // -2: nothing reported yet (the first observation is always delivered)
        if (IO_LIST.indexOf(this) < 0) { IO_LIST.push(this); obsSync(); }
    }
    unobserve(el) {
        const i = this._t.findIndex(t => t.el === el);
        if (i >= 0) this._t.splice(i, 1);
        if (!this._t.length) this.disconnect();
    }
    disconnect() { this._t.length = 0; const i = IO_LIST.indexOf(this); if (i >= 0) { IO_LIST.splice(i, 1); obsSync(); } }
    takeRecords() { return this._q.splice(0); }
    _check() {
        const v = W.view();
        let rx = 0, ry = 0, rw = v[0], rh = v[1];
        if (this.root && this.root.getBoundingClientRect) { const rr = rectOf(this.root); rx = rr.x; ry = rr.y; rw = rr.width; rh = rr.height; }
        const m = this._m;
        const bx = rx - m[3], by = ry - m[0], bw = rw + m[1] + m[3], bh = rh + m[0] + m[2];       // the root rectangle grown by rootMargin
        const entries = [];
        for (const t of this._t) {
            const has = W.rect(t.el) !== null;               // no box (display:none, detached) = never intersecting
            const r = has ? rectOf(t.el) : new DOMRect(0, 0, 0, 0);
            const x0 = Math.max(r.x, bx), y0 = Math.max(r.y, by), x1 = Math.min(r.x + r.width, bx + bw), y1 = Math.min(r.y + r.height, by + bh);
            const inter = has && x0 <= x1 && y0 <= y1;       // touching edges counts, as in the spec
            const area = r.width * r.height;
            const ratio = !inter ? 0 : area > 0 ? Math.min(1, ((x1 - x0) * (y1 - y0)) / area) : 1;
            let idx = -1;
            if (inter) { idx = 0; for (let i = 0; i < this.thresholds.length; i++) if (ratio >= this.thresholds[i]) idx = i + 1; }
            if (idx === t.idx && inter === t.inter) continue;
            t.idx = idx; t.inter = inter;
            entries.push(new IntersectionObserverEntry({ target: t.el, isIntersecting: inter, intersectionRatio: ratio, boundingClientRect: r,
                intersectionRect: inter ? new DOMRect(x0, y0, Math.max(0, x1 - x0), Math.max(0, y1 - y0)) : new DOMRect(0, 0, 0, 0),
                rootBounds: new DOMRect(rx, ry, rw, rh), time: W.now() }));
        }
        if (!entries.length) return false;
        try { this._cb(entries, this); } catch (e) { report(e, 'IntersectionObserver callback'); }
        return true;
    }
}

// ---------------------------------------------------------------- URL
const DEFAULT_PORTS = { 'http:': '80', 'https:': '443', 'ws:': '80', 'wss:': '443', 'ftp:': '21' };
function parseURL(input, base) {
    const abs = W.resolve(String(input), base === undefined ? null : String(base));
    if (abs === null) return null;
    const m = /^([a-zA-Z][a-zA-Z0-9+.\-]*:)(\/\/(?:([^:@\/]*)(?::([^@\/]*))?@)?(\[[^\]]*\]|[^:\/?#]*)(?::(\d*))?)?([^?#]*)(\?[^#]*)?(#.*)?$/.exec(abs);
    if (!m) return null;
    const u = { protocol: m[1].toLowerCase(), username: m[3] || '', password: m[4] || '', hostname: (m[5] || '').toLowerCase(),
        port: m[6] || '', pathname: m[7] || '', search: m[8] || '', hash: m[9] || '', special: !!m[2] };
    if (u.port === DEFAULT_PORTS[u.protocol]) u.port = '';
    if (u.special && !u.pathname) u.pathname = '/';
    if (u.search === '?') u.search = '';
    if (u.hash === '#') u.hash = '';
    return u;
}
const URL_PRIV = new WeakMap();
class URLSearchParams {
    constructor(init) {
        hidden(this, '_list', []);
        hidden(this, '_url', null);
        if (init === undefined || init === null) return;
        if (typeof init === 'object') {
            if (init instanceof URLSearchParams) { for (const [k, v] of init._list) this._list.push([k, v]); return; }
            if (typeof init[Symbol.iterator] === 'function') { for (const p of init) this._list.push([String(p[0]), String(p[1])]); return; }
            for (const k of Object.keys(init)) this._list.push([k, String(init[k])]);
            return;
        }
        this._parse(String(init));
    }
    _parse(s) {
        this._list.length = 0;
        if (s[0] === '?') s = s.slice(1);
        for (const part of s.split('&')) {
            if (!part) continue;
            const i = part.indexOf('=');
            const k = i < 0 ? part : part.slice(0, i), v = i < 0 ? '' : part.slice(i + 1);
            this._list.push([formDecode(k), formDecode(v)]);
        }
    }
    _update() { if (this._url) { const s = this.toString(); URL_PRIV.get(this._url).search = s ? '?' + s : ''; } }
    append(k, v) { this._list.push([String(k), String(v)]); this._update(); }
    delete(k, v) { k = String(k); this._list = this._list.filter(p => p[0] !== k || (v !== undefined && p[1] !== String(v))); this._update(); }
    get(k) { k = String(k); const p = this._list.find(p => p[0] === k); return p ? p[1] : null; }
    getAll(k) { k = String(k); return this._list.filter(p => p[0] === k).map(p => p[1]); }
    has(k, v) { k = String(k); return this._list.some(p => p[0] === k && (v === undefined || p[1] === String(v))); }
    set(k, v) {
        k = String(k); v = String(v);
        const i = this._list.findIndex(p => p[0] === k);
        if (i < 0) this._list.push([k, v]);
        else { this._list[i][1] = v; this._list = this._list.filter((p, j) => j <= i || p[0] !== k); }
        this._update();
    }
    sort() { this._list.sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0); this._update(); }
    forEach(cb, t) { for (const [k, v] of this._list.slice()) cb.call(t, v, k, this); }
    keys() { return this._list.map(p => p[0])[Symbol.iterator](); }
    values() { return this._list.map(p => p[1])[Symbol.iterator](); }
    entries() { return this._list.map(p => [p[0], p[1]])[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
    get size() { return this._list.length; }
    toString() { return this._list.map(p => formEncode(p[0]) + '=' + formEncode(p[1])).join('&'); }
}
function formEncode(s) { return encodeURIComponent(s).replace(/%20/g, '+').replace(/[!'()~]/g, c => '%' + c.charCodeAt(0).toString(16).toUpperCase()); }
function formDecode(s) { try { return decodeURIComponent(s.replace(/\+/g, ' ')); } catch (e) { return s; } }
class URL {
    constructor(url, base) {
        if (base !== undefined && base !== null) {
            const b = parseURL(base);
            if (!b) throw new TypeError("Failed to construct 'URL': Invalid base URL");
        }
        const u = parseURL(url, base === null ? undefined : base);
        if (!u) throw new TypeError("Failed to construct 'URL': Invalid URL");
        URL_PRIV.set(this, u);
        const sp = new URLSearchParams(u.search);
        sp._url = this;
        hidden(this, '_sp', sp);
    }
    static canParse(u, b) { try { new URL(u, b); return true; } catch (e) { return false; } }
    static parse(u, b) { try { return new URL(u, b); } catch (e) { return null; } }
    static createObjectURL(obj) { return mediaObjURL(obj); }
    static revokeObjectURL(u) { OBJURLS.delete(String(u)); }
    get href() {
        const u = URL_PRIV.get(this);
        if (!u.special) return u.protocol + u.pathname + u.search + u.hash;
        const auth = u.username ? u.username + (u.password ? ':' + u.password : '') + '@' : '';
        return u.protocol + '//' + auth + this.host + u.pathname + u.search + u.hash;
    }
    set href(v) { const u = parseURL(v); if (!u) throw new TypeError('Invalid URL'); URL_PRIV.set(this, u); this._sp._parse(u.search); }
    get origin() { const u = URL_PRIV.get(this); return u.special && /^(https?|wss?|ftp):$/.test(u.protocol) ? u.protocol + '//' + this.host : 'null'; }
    get protocol() { return URL_PRIV.get(this).protocol; }
    set protocol(v) { v = String(v).replace(/:.*$/, '').toLowerCase() + ':'; URL_PRIV.get(this).protocol = v; }
    get username() { return URL_PRIV.get(this).username; }
    set username(v) { URL_PRIV.get(this).username = String(v); }
    get password() { return URL_PRIV.get(this).password; }
    set password(v) { URL_PRIV.get(this).password = String(v); }
    get host() { const u = URL_PRIV.get(this); return u.hostname + (u.port ? ':' + u.port : ''); }
    set host(v) { const m = /^([^:\/]*)(?::(\d*))?/.exec(String(v)); const u = URL_PRIV.get(this); u.hostname = m[1].toLowerCase(); u.port = m[2] && m[2] !== DEFAULT_PORTS[u.protocol] ? m[2] : ''; }
    get hostname() { return URL_PRIV.get(this).hostname; }
    set hostname(v) { URL_PRIV.get(this).hostname = String(v).toLowerCase(); }
    get port() { return URL_PRIV.get(this).port; }
    set port(v) { const u = URL_PRIV.get(this); v = String(v); u.port = v === DEFAULT_PORTS[u.protocol] ? '' : v.replace(/\D.*$/, ''); }
    get pathname() { return URL_PRIV.get(this).pathname; }
    set pathname(v) { v = String(v); URL_PRIV.get(this).pathname = (v[0] === '/' ? '' : '/') + v.replace(/[ "#<>?`{}]/g, encodeURIComponent); }
    get search() { return URL_PRIV.get(this).search; }
    set search(v) { v = String(v); if (v && v[0] !== '?') v = '?' + v; if (v === '?') v = ''; URL_PRIV.get(this).search = v; this._sp._parse(v); }
    get searchParams() { return this._sp; }
    get hash() { return URL_PRIV.get(this).hash; }
    set hash(v) { v = String(v); if (v && v[0] !== '#') v = '#' + v; if (v === '#') v = ''; URL_PRIV.get(this).hash = v; }
    toString() { return this.href; }
    toJSON() { return this.href; }
}

// ---------------------------------------------------------------- Location / History
function navigate(url, replace) {
    const abs = W.resolve(String(url));
    if (abs === null) throw new DOMException('Invalid URL', 'SyntaxError');
    const cur = W.docURL();
    const strip = s => s.replace(/#.*$/, '');
    if (strip(abs) === strip(cur) && abs.indexOf('#') >= 0) {   // fragment navigation
        W.pushURL(abs, !!replace);
        const frag = abs.slice(abs.indexOf('#') + 1);
        const target = frag && (document.getElementById(decodeURIComponent(frag)) || W.query(document, 'a[name="' + cssEscape(frag) + '"]', false));
        if (target) target.scrollIntoView();
        if (abs !== cur) dispatch(G, new HashChangeEvent('hashchange', { oldURL: cur, newURL: abs }));
        return;
    }
    if (/^javascript:/i.test(abs)) {
        try { (0, eval)(decodeURIComponent(abs.slice(11))); } catch (e) { report(e, 'javascript: URL'); }
        return;
    }
    W.navigate(abs, !!replace);
}
class Location {
    get href() { return W.docURL(); }
    set href(v) { navigate(v, false); }
    get origin() { return new URL(W.docURL()).origin; }
    get ancestorOrigins() { return []; }
    assign(u) { navigate(u, false); }
    replace(u) { navigate(u, true); }
    reload() { W.navigate(W.docURL(), true); }
    toString() { return W.docURL(); }
}
for (const part of ['protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash'])
    accessor(Location.prototype, part, function () { return new URL(W.docURL())[part]; },
        function (v) { const u = new URL(W.docURL()); u[part] = v; navigate(u.href, false); });
const location = new Location();
let historyState = null, historyLen = 1;
class History {
    get length() { return historyLen; }
    get state() { return historyState; }
    get scrollRestoration() { return 'auto'; }
    set scrollRestoration(v) {}
    pushState(state, title, url) {
        historyState = state === undefined ? null : structuredCloneLite(state);
        if (url !== undefined && url !== null) { const abs = W.resolve(String(url)); if (abs !== null) W.pushURL(abs, false); }
        historyLen++;
    }
    replaceState(state, title, url) {
        historyState = state === undefined ? null : structuredCloneLite(state);
        if (url !== undefined && url !== null) { const abs = W.resolve(String(url)); if (abs !== null) W.pushURL(abs, true); }
    }
    back() { W.historyGo(-1); }
    forward() { W.historyGo(1); }
    go(n) { n = n | 0; if (n === 0) location.reload(); else W.historyGo(n); }
}
const history = new History();
function structuredCloneLite(v) {
    if (v === null || typeof v !== 'object') return v;
    try { return JSON.parse(JSON.stringify(v)); } catch (e) { return v; }
}

// ---------------------------------------------------------------- timers
let timerSeq = 1;
const TIMERS = new Map();     // id -> {fn, args, due, interval}
let timerNest = 0;   // nesting level of the timer callback being run
function addTimer(fn, ms, args, repeat) {
    if (typeof fn !== 'function') {
        const code = String(fn);
        fn = () => (0, eval)(code);
    }
    ms = +ms || 0;
    const nest = timerNest + 1;
    if (ms < 4) ms = repeat ? 10 : (nest > 5 ? 4 : 0);      // HTML: timers nested more than 5 deep wait at least 4 ms (a setTimeout(0) chain would spin the CPU)
    const id = timerSeq++;
    TIMERS.set(id, { fn, args, due: W.now() + ms, interval: repeat ? Math.max(ms, 10) : -1, nest });
    return id;
}
function setTimeout(fn, ms, ...args) { return addTimer(fn, ms, args, false); }
function setInterval(fn, ms, ...args) { return addTimer(fn, ms, args, true); }
function clearTimeout(id) { TIMERS.delete(+id); }
let rafSeq = 1;
const RAF = new Map();
function requestAnimationFrame(cb) { const id = rafSeq++; RAF.set(id, cb); return id; }
function cancelAnimationFrame(id) { RAF.delete(+id); }
function requestIdleCallback(cb, opts) {
    return setTimeout(() => cb({ didTimeout: false, timeRemaining: () => 10 }), Math.min(50, (opts && opts.timeout) || 50));
}
// C: next due time (ms) or -1
function nextDue() {
    let due = -1;
    for (const t of TIMERS.values()) if (due < 0 || t.due < due) due = t.due;
    if (RAF.size && (due < 0 || lastFrame + 33 < due)) due = lastFrame + 33;
    return due;
}
// C: run ONE due timer (microtasks drain in between); returns true if one ran
function runDue(now) {
    let best = null, bestId = 0;
    for (const [id, t] of TIMERS) if (t.due <= now && (!best || t.due < best.due)) { best = t; bestId = id; }
    if (!best) return false;
    if (best.interval >= 0) best.due = now + best.interval; else TIMERS.delete(bestId);
    const prevNest = timerNest;
    timerNest = best.nest || 0;
    try { best.fn.apply(G, best.args); } catch (e) { report(e, 'timer'); }
    timerNest = prevNest;
    return true;
}
let lastFrame = 0;
// C: run animation frame callbacks (at most ~30/s)
function runFrame(now) {
    if (!RAF.size || now - lastFrame < 33) return false;
    lastFrame = now;
    const cbs = Array.from(RAF.values());
    RAF.clear();
    for (const cb of cbs) try { cb(now); } catch (e) { report(e, 'requestAnimationFrame'); }
    return true;
}

// ---------------------------------------------------------------- fetch / XHR
const PENDING = new Map();    // request id -> handler(status, statusText, headersRaw, body:ArrayBuffer, url)
const HEADS = new Map();      // request id -> head handler of a streaming fetch(): (status, statusText, headersRaw, stream, url, id)
const STREAMS = new Map();    // request id -> controller of the Response body stream being filled
function startRequest(method, url, headers, body, handler, headHandler, nocors) {
    let bodyStr = null, ctype = null;      // bodyStr: a string, or the bytes of an ArrayBuffer / view
    if (body !== null && body !== undefined) {
        if (typeof body === 'string') { bodyStr = body; ctype = 'text/plain;charset=UTF-8'; }
        else if (body instanceof URLSearchParams) { bodyStr = body.toString(); ctype = 'application/x-www-form-urlencoded;charset=UTF-8'; }
        else if (body instanceof FormData) { bodyStr = body._urlencoded(); ctype = 'application/x-www-form-urlencoded;charset=UTF-8'; }
        else if (body instanceof ArrayBuffer || ArrayBuffer.isView(body)) bodyStr = body;
        else if (body instanceof Blob) { bodyStr = body._b; if (body.type) ctype = body.type; }
        else { bodyStr = String(body); ctype = 'text/plain;charset=UTF-8'; }
    }
    const hs = [];
    let hasType = false;
    for (const [k, v] of headers) { hs.push(k + ': ' + v); if (k.toLowerCase() === 'content-type') hasType = true; }
    if (ctype && !hasType) hs.push('Content-Type: ' + ctype);
    if (/^blob:/i.test(String(url))) { serveBlobURL(String(url), headers, handler); return -1; }
    const id = W.fetch(String(url), String(method).toUpperCase(), hs.join('\r\n'), bodyStr, !!headHandler, !!nocors);
    if (id < 0) { setTimeout(() => handler(0, '', '', null, url), 0); return -1; }
    PENDING.set(id, handler);
    if (headHandler) HEADS.set(id, headHandler);
    if (/\/videoplayback/.test(url)) { PTIME.set(id, W.now()); mlog('request ' + id + ' ' + method + ' videoplayback' + (bodyStr && bodyStr.byteLength !== undefined ? ' body=' + bodyStr.byteLength : '') + (hs.find(h => /^range:/i.test(h)) ? ' ' + hs.find(h => /^range:/i.test(h)) : ' (no range)')); }
    return id;
}
// fetch()/XHR of a blob: URL made by URL.createObjectURL(blob): answered here, with Range support
function serveBlobURL(url, headers, handler) {
    const o = OBJURLS.get(url);
    let range = null;
    for (const [k, v] of headers) if (k.toLowerCase() === 'range') range = /^bytes=(\d*)-(\d*)$/.exec(String(v).trim());
    setTimeout(() => {
        if (!(o instanceof Blob)) { handler(0, '', '', null, url); return; }
        const all = o._b;
        let a = 0, b = all.length, status = 200, hdr = 'Content-Type: ' + (o.type || '');
        if (range && (range[1] !== '' || range[2] !== '')) {
            if (range[1] === '') { a = Math.max(0, all.length - +range[2]); }
            else { a = +range[1]; b = range[2] === '' ? all.length : Math.min(all.length, +range[2] + 1); }
            if (a >= all.length) { handler(416, 'Range Not Satisfiable', 'Content-Range: bytes */' + all.length, new ArrayBuffer(0), url); return; }
            status = 206;
            hdr += '\r\nContent-Range: bytes ' + a + '-' + (b - 1) + '/' + all.length;
        }
        hdr += '\r\nContent-Length: ' + (b - a);
        handler(status, status === 200 ? 'OK' : 'Partial Content', hdr, all.slice(a, b).buffer, url);
    }, 0);
}
const PTIME = new Map();
// C: the head of a streaming fetch() arrived (the body follows in onFetchData pieces, the end through onFetch)
function onFetchHead(id, status, statusText, headersRaw, url) {
    const hh = HEADS.get(id);
    HEADS.delete(id);
    if (!hh || !PENDING.has(id)) return;
    let ctl;
    const stream = new ReadableStream({ start(c) { ctl = c; } });
    STREAMS.set(id, ctl);
    if (PTIME.has(id)) mlog('response ' + id + ' status=' + status + ' head after ' + (W.now() - PTIME.get(id)) + 'ms (streaming)');
    hh(status, statusText, headersRaw, stream, url, id);
}
function onFetchData(id, buf) {
    const c = STREAMS.get(id);
    if (!c) return;
    try { c.enqueue(new Uint8Array(buf)); } catch (e) { STREAMS.delete(id); }
}
// C: a request finished
function onFetch(id, status, statusText, headersRaw, body, url) {
    HEADS.delete(id);
    const sc = STREAMS.get(id);
    if (sc) {                      // the end of a streamed body
        STREAMS.delete(id);
        PENDING.delete(id);
        if (PTIME.has(id)) { mlog('response ' + id + ' status=' + status + ' streamed, done in ' + (W.now() - PTIME.get(id)) + 'ms'); PTIME.delete(id); }
        try { if (status > 0) sc.close(); else sc.error(new TypeError('network error')); } catch (e) { }
        return;
    }
    const h = PENDING.get(id);
    if (PTIME.has(id)) { mlog('response ' + id + ' status=' + status + ' bytes=' + (body ? body.byteLength : -1) + ' in ' + (W.now() - PTIME.get(id)) + 'ms' + (h ? '' : ' (nobody waiting)')); PTIME.delete(id); }
    if (!h) return;
    PENDING.delete(id);
    h(status, statusText, headersRaw, body, url);
}
function parseHeaders(raw) {
    const h = new Headers();
    for (const line of String(raw || '').split(/\r?\n/)) {
        const i = line.indexOf(':');
        if (i > 0) h.append(line.slice(0, i).trim(), line.slice(i + 1).trim());
    }
    return h;
}
// Trusted Types (https://w3c.github.io/webappsec-trusted-types/dist/spec/): policies wrap
// the strings their rules return in opaque typed objects. There is no CSP enforcement
// (we serve no require-trusted-types-for directive), so DOM sinks keep taking plain
// strings and coerce these through toString.
const TT_HTML_PROTO = {
    toString() { return this._s; },
    toJSON() { return this._s; },
};
TT_HTML_PROTO.constructor = TrustedHTML;
const TT_SCRIPT_PROTO = Object.create(TT_HTML_PROTO);
TT_SCRIPT_PROTO.constructor = TrustedScript;
const TT_URL_PROTO = Object.create(TT_HTML_PROTO);
TT_URL_PROTO.constructor = TrustedScriptURL;
function ttMake(proto, s) {
    const o = Object.create(proto);
    hidden(o, '_s', String(s));
    return o;
}
// the types are not constructible from script ("Illegal constructor")
function TrustedHTML() { throw new TypeError("Failed to construct 'TrustedHTML': Illegal constructor"); }
function TrustedScript() { throw new TypeError("Failed to construct 'TrustedScript': Illegal constructor"); }
function TrustedScriptURL() { throw new TypeError("Failed to construct 'TrustedScriptURL': Illegal constructor"); }
TrustedHTML.prototype = TT_HTML_PROTO;
TrustedScript.prototype = TT_SCRIPT_PROTO;
TrustedScriptURL.prototype = TT_URL_PROTO;
const TT_POLICIES = new Map();
class TrustedTypePolicy {
    constructor(name, rules) {
        // Chromium allows recreating a policy name (BotGuard creates 'ad' several
        // times); the newest policy wins
        hidden(this, '_name', name);
        for (const [prop, proto] of [['createHTML', TT_HTML_PROTO], ['createScript', TT_SCRIPT_PROTO], ['createScriptURL', TT_URL_PROTO]]) {
            const rule = rules && rules[prop];
            this[prop] = typeof rule === 'function'
                ? function (input, ...args) {
                    const s = input === undefined || input === null ? '' : typeof input === 'string' ? input : String(input.valueOf());
                    const out = rule(s, ...args);
                    if (out === undefined || out === null) {
                        // TEMP probe: the challenge's policy callback bailed — what did it get, what did it return?
                        try { W.log(1, '[tt] ' + prop + ' cb falsy in=' + s.length + ' [' + s.slice(0, 60) + '] out=' + (out === undefined ? 'undefined' : 'null')); } catch (_) {}
                        throw new TypeError("The " + prop + " policy's callback returned a falsy value.");
                    }
                    return ttMake(proto, out);
                }
                : function () { throw new TypeError("Failed to execute '" + prop + "' on 'TrustedTypePolicy': Policy '" + name + "' does not support " + prop + "."); };
        }
        TT_POLICIES.set(name, this);
        if (name === 'default') TT_DEFAULT = this;
    }
    get name() { return this._name; }
}
let TT_DEFAULT = null;
// the spec's injection-sink tables (getAttributeType / getPropertyType)
const TT_ATTR_SINKS = {
    SCRIPT: { src: 'TrustedScriptURL' },
    IFRAME: { srcdoc: 'TrustedHTML' },
};
const TT_PROP_SINKS = {
    SCRIPT: { src: 'TrustedScriptURL', text: 'TrustedScript', innerText: 'TrustedScript', textContent: 'TrustedScript' },
    IFRAME: { srcdoc: 'TrustedHTML' },
};
const TT_GLOBAL_SINKS = {
    eval: 'TrustedScript', setTimeout: 'TrustedScript', setInterval: 'TrustedScript',
    Function: 'TrustedScript', execScript: 'TrustedScript',
    documentwrite: 'TrustedHTML', open: 'TrustedScriptURL',
};
class TrustedTypePolicyFactory {
    createPolicy(name, rules) {
        if (arguments.length === 0) throw new TypeError("Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': 1 argument required, but only 0 present.");
        ttScan();                            // the allowlist may live in a meta CSP the prelude never saw
        if (ttEnforce && ttAllow && !ttAllow.includes(String(name)) && !ttAllow.includes('*'))
            throw new TypeError("Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy names prohibited by Content Security Policy: '" + String(name) + "'.");
        return new TrustedTypePolicy(String(name), rules);
    }
    isHTML(v) { return v instanceof TrustedHTML; }
    isScript(v) { return v instanceof TrustedScript; }
    isScriptURL(v) { return v instanceof TrustedScriptURL; }
    get defaultPolicy() { return TT_DEFAULT; }
    get emptyHTML() { return ttMake(TT_HTML_PROTO, ''); }
    get emptyScript() { return ttMake(TT_SCRIPT_PROTO, ''); }
    getAttributeType(tag, attr) {
        if (tag === undefined || tag === null || attr === undefined || attr === null) return null;
        const t = String(tag).toUpperCase();
        const a = String(attr).toLowerCase();
        const tab = TT_ATTR_SINKS[t];
        return (tab && tab[a]) || null;
    }
    getPropertyType(tag, prop) {
        if (tag === undefined || tag === null || prop === undefined || prop === null) return null;
        const t = String(tag).toUpperCase();
        const a = String(prop).toLowerCase();
        if (t === '(GLOBAL)') return TT_GLOBAL_SINKS[a] || null;
        if (t === 'DOCUMENT' && a === 'write') return 'TrustedHTML';
        const tab = TT_PROP_SINKS[t];
        if (tab && tab[a]) return tab[a];
        if (a === 'innerhtml' || a === 'outerhtml') return 'TrustedHTML';
        return null;
    }
}
const trustedTypes = new TrustedTypePolicyFactory();

class Headers {
    constructor(init) {
        hidden(this, '_m', new Map());
        if (!init) return;
        if (init instanceof Headers) { for (const [k, v] of init) this.append(k, v); return; }
        if (typeof init[Symbol.iterator] === 'function') { for (const p of init) this.append(p[0], p[1]); return; }
        for (const k of Object.keys(init)) this.append(k, init[k]);
    }
    append(k, v) { k = String(k).toLowerCase(); v = String(v); const o = this._m.get(k); this._m.set(k, o === undefined ? v : o + ', ' + v); }
    set(k, v) { this._m.set(String(k).toLowerCase(), String(v)); }
    get(k) { const v = this._m.get(String(k).toLowerCase()); return v === undefined ? null : v; }
    has(k) { return this._m.has(String(k).toLowerCase()); }
    delete(k) { this._m.delete(String(k).toLowerCase()); }
    forEach(cb, t) { for (const [k, v] of this) cb.call(t, v, k, this); }
    getSetCookie() { return []; }
    keys() { return Array.from(this._m.keys()).sort()[Symbol.iterator](); }
    values() { return Array.from(this).map(p => p[1])[Symbol.iterator](); }
    entries() { return Array.from(this._m.entries()).sort((a, b) => a[0] < b[0] ? -1 : 1)[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
}
let blobEnc = null;
const blobBytes = p => p instanceof Blob ? p._b
    : p instanceof ArrayBuffer ? new Uint8Array(p)
    : ArrayBuffer.isView(p) ? new Uint8Array(p.buffer, p.byteOffset, p.byteLength)
    : (blobEnc || (blobEnc = new TextEncoder())).encode(String(p));
class Blob {
    constructor(parts, opts) {
        if (parts !== undefined && (parts === null || typeof parts !== 'object' || typeof parts[Symbol.iterator] !== 'function'))
            throw new TypeError("Failed to construct 'Blob': The provided value cannot be converted to a sequence.");
        const chunks = [];
        let n = 0;
        for (const p of parts || []) { const c = blobBytes(p); chunks.push(c); n += c.length; }
        const all = new Uint8Array(n);
        let o = 0;
        for (const c of chunks) { all.set(c, o); o += c.length; }
        hidden(this, '_b', all);
        const t = opts && opts.type !== undefined ? String(opts.type) : '';
        this.type = /^[ -~]*$/.test(t) ? t.toLowerCase() : '';
    }
    get size() { return this._b.length; }
    get _s() { return this._text(); }
    _text() { return new TextDecoder().decode(this._b); }
    text() { return Promise.resolve(this._text()); }
    arrayBuffer() { return Promise.resolve(this._b.slice().buffer); }
    bytes() { return Promise.resolve(this._b.slice()); }
    slice(a, b, t) {
        const n = this._b.length;
        a = a === undefined ? 0 : Math.trunc(+a) || 0; b = b === undefined ? n : Math.trunc(+b) || 0;
        a = a < 0 ? Math.max(n + a, 0) : Math.min(a, n); b = b < 0 ? Math.max(n + b, 0) : Math.min(b, n);
        return new Blob([this._b.subarray(a, Math.max(a, b))], { type: t === undefined ? '' : t });
    }
    stream() {
        const bytes = this._b;
        let pos = 0;
        return new ReadableStream({ pull(c) {
            if (pos >= bytes.length) { c.close(); return; }
            const n = Math.min(65536, bytes.length - pos);
            c.enqueue(bytes.slice(pos, pos + n));
            pos += n;
            if (pos >= bytes.length) c.close();
        } });
    }
}
class File extends Blob {
    constructor(parts, name, opts) {
        super(parts, opts);
        this.name = String(name);
        this.lastModified = opts && opts.lastModified !== undefined ? +opts.lastModified : Date.now();
    }
    get webkitRelativePath() { return ''; }
}
class FormData {
    constructor(form) {
        hidden(this, '_l', []);
        if (form instanceof HTMLFormElement) {
            for (const el of W.query(form, 'input,select,textarea', true)) {
                const name = el.getAttribute('name');
                if (!name || el.disabled) continue;
                const t = el.type;
                if ((t === 'checkbox' || t === 'radio') && !el.checked) continue;
                if (t === 'submit' || t === 'button' || t === 'reset' || t === 'image' || t === 'file') continue;
                this._l.push([name, el.value]);
            }
        }
    }
    append(k, v) { this._l.push([String(k), v instanceof Blob ? v : String(v)]); }
    delete(k) { this._l = this._l.filter(p => p[0] !== String(k)); }
    get(k) { const p = this._l.find(p => p[0] === String(k)); return p ? p[1] : null; }
    getAll(k) { return this._l.filter(p => p[0] === String(k)).map(p => p[1]); }
    has(k) { return this._l.some(p => p[0] === String(k)); }
    set(k, v) { this.delete(k); this.append(k, v); }
    forEach(cb, t) { for (const [k, v] of this._l) cb.call(t, v, k, this); }
    entries() { return this._l.map(p => [p[0], p[1]])[Symbol.iterator](); }
    keys() { return this._l.map(p => p[0])[Symbol.iterator](); }
    values() { return this._l.map(p => p[1])[Symbol.iterator](); }
    [Symbol.iterator]() { return this.entries(); }
    _urlencoded() { return this._l.map(p => formEncode(p[0]) + '=' + formEncode(typeof p[1] === 'string' ? p[1] : '')).join('&'); }
}
class AbortSignal extends EventTarget {
    constructor() { super(); this.aborted = false; this.reason = undefined; this.onabort = null; }
    throwIfAborted() { if (this.aborted) throw this.reason; }
    static abort(r) { const c = new AbortController(); c.abort(r); return c.signal; }
    static timeout(ms) { const c = new AbortController(); setTimeout(() => c.abort(new DOMException('signal timed out', 'TimeoutError')), ms); return c.signal; }
    static any(signals) { const c = new AbortController(); for (const s of signals) { if (s.aborted) { c.abort(s.reason); break; } s.addEventListener('abort', () => c.abort(s.reason)); } return c.signal; }
}
class AbortController {
    constructor() { this.signal = new AbortSignal(); }
    abort(reason) {
        const s = this.signal;
        if (s.aborted) return;
        s.aborted = true;
        s.reason = reason === undefined ? new DOMException('signal is aborted without reason', 'AbortError') : reason;
        const ev = new Event('abort');
        if (typeof s.onabort === 'function') try { s.onabort(ev); } catch (e) { report(e); }
        dispatch(s, ev);
    }
}
class ReadableStreamDefaultReader {
    constructor(st) {
        if (st._reader) throw new TypeError('ReadableStream is locked');
        hidden(this, '_st', st);
        st._reader = this;
        hidden(this, 'closed', new Promise((res, rej) => { this._cres = res; this._crej = rej; }));
        this.closed.catch(() => {});
        if (st._state === 'closed') this._cres(); else if (st._state === 'errored') this._crej(st._err);
    }
    read() {
        const st = this._st;
        if (!st) return Promise.reject(new TypeError('This readable stream reader has been released'));
        return st._read();
    }
    cancel(reason) { return this._st ? this._st._cancel(reason) : Promise.reject(new TypeError('released')); }
    releaseLock() { if (this._st) { this._st._reader = null; this._st = null; } }
}
class ReadableStream {
    constructor(src, strategy) {
        src = src || {};
        hidden(this, '_q', []); hidden(this, '_waiters', []); hidden(this, '_state', 'readable'); hidden(this, '_err', undefined);
        hidden(this, '_reader', null); hidden(this, '_src', src); hidden(this, '_pulling', false); hidden(this, '_again', false);
        hidden(this, '_hwm', strategy && strategy.highWaterMark !== undefined ? +strategy.highWaterMark : 1);
        const st = this;
        hidden(this, '_ctl', {
            enqueue(chunk) {
                if (st._state !== 'readable') throw new TypeError('The stream is not in a state that permits enqueue');
                const w = st._waiters.shift();
                if (w) w.res({ value: chunk, done: false }); else st._q.push(chunk);
            },
            close() {
                if (st._state !== 'readable') return;
                st._state = 'closed';
                for (const w of st._waiters.splice(0)) w.res({ value: undefined, done: true });
                if (st._reader) st._reader._cres();
            },
            error(e) { st._fail(e); },
            get desiredSize() { return st._state === 'readable' ? st._hwm - st._q.length : st._state === 'closed' ? 0 : null; },
        });
        let started;
        try { started = src.start ? src.start(this._ctl) : undefined; } catch (e) { this._fail(e); return; }
        Promise.resolve(started).then(() => this._pull(), e => this._fail(e));
    }
    _fail(e) {
        if (this._state !== 'readable') return;
        this._state = 'errored'; this._err = e; this._q.length = 0;
        for (const w of this._waiters.splice(0)) w.rej(e);
        if (this._reader) this._reader._crej(e);
    }
    _pull() {
        if (this._state !== 'readable' || !this._src.pull) return;
        if (this._pulling) { this._again = true; return; }
        if (this._q.length >= this._hwm && !this._waiters.length) return;
        this._pulling = true;
        let r;
        try { r = this._src.pull(this._ctl); } catch (e) { this._pulling = false; this._fail(e); return; }
        Promise.resolve(r).then(() => {
            this._pulling = false;
            if (this._again) { this._again = false; this._pull(); }
            else if (this._waiters.length || this._q.length < this._hwm) this._pull();
        }, e => { this._pulling = false; this._fail(e); });
    }
    _read() {
        if (this._q.length) {
            const v = this._q.shift();
            this._pull();
            return Promise.resolve({ value: v, done: false });
        }
        if (this._state === 'closed') return Promise.resolve({ value: undefined, done: true });
        if (this._state === 'errored') return Promise.reject(this._err);
        return new Promise((res, rej) => { this._waiters.push({ res, rej }); this._pull(); });
    }
    get locked() { return !!this._reader; }
    getReader() { return new ReadableStreamDefaultReader(this); }
    cancel(reason) {
        if (this._reader) return Promise.reject(new TypeError('Cannot cancel a locked stream'));
        return this._cancel(reason);
    }
    _cancel(reason) {
        if (this._state === 'closed') return Promise.resolve();
        if (this._state === 'errored') return Promise.reject(this._err);
        this._state = 'closed'; this._q.length = 0;
        for (const w of this._waiters.splice(0)) w.res({ value: undefined, done: true });
        if (this._reader) this._reader._cres();
        try { return Promise.resolve(this._src.cancel ? this._src.cancel(reason) : undefined).then(() => undefined); }
        catch (e) { return Promise.reject(e); }
    }
    tee() {
        const r = this.getReader();
        const ctls = [];
        const cancelled = [false, false];
        const mk = i => new ReadableStream({
            start(c) { ctls[i] = c; },
            pull() {
                return r.read().then(x => {
                    if (x.done) { for (let j = 0; j < 2; j++) if (!cancelled[j]) ctls[j].close(); return; }
                    for (let j = 0; j < 2; j++) if (!cancelled[j]) ctls[j].enqueue(x.value);
                });
            },
            cancel() { cancelled[i] = true; if (cancelled[0] && cancelled[1]) return r.cancel(); },
        });
        return [mk(0), mk(1)];
    }
    [Symbol.asyncIterator]() {
        const r = this.getReader();
        return { next: () => r.read(), return: () => { r.releaseLock(); return Promise.resolve({ done: true, value: undefined }); }, [Symbol.asyncIterator]() { return this; } };
    }
    static from(it) {
        const i = it[Symbol.asyncIterator] ? it[Symbol.asyncIterator]() : it[Symbol.iterator]();
        return new ReadableStream({ pull(c) { return Promise.resolve(i.next()).then(x => x.done ? c.close() : c.enqueue(x.value)); } });
    }
}
class Response {
    constructor(body, init) {
        init = init || {};
        hidden(this, '_body', body === undefined || body === null ? null : body);
        this.status = init.status === undefined ? 200 : init.status;
        this.statusText = init.statusText || '';
        this.headers = init.headers instanceof Headers ? init.headers : new Headers(init.headers);
        this.url = init.url || '';
        this.type = 'basic';
        this.redirected = !!init.redirected;
        this.bodyUsed = false;
    }
    get ok() { return this.status >= 200 && this.status < 300; }
    get body() {
        if (this._body === null) return null;
        if (this._body instanceof ReadableStream) return this._body;
        if (!this._stream) {
            const self = this;
            const b = this._body;
            const bytes = typeof b === 'string' ? new TextEncoder().encode(b)
                : b instanceof Blob ? b._b
                : b instanceof ArrayBuffer ? new Uint8Array(b)
                : ArrayBuffer.isView(b) ? new Uint8Array(b.buffer, b.byteOffset, b.byteLength)
                : new TextEncoder().encode(String(b));
            let pos = 0;
            hidden(this, '_stream', new ReadableStream({
                pull(c) {
                    self.bodyUsed = true;
                    if (pos >= bytes.length) { c.close(); return; }
                    const n = Math.min(65536, bytes.length - pos);
                    c.enqueue(bytes.slice(pos, pos + n));
                    pos += n;
                    if (pos >= bytes.length) c.close();
                },
            }, { highWaterMark: 0 }));
        }
        return this._stream;
    }
    _consume() {
        if (this.bodyUsed) return Promise.reject(new TypeError('body stream already read'));
        this.bodyUsed = true;
        const b = this._body;
        if (b instanceof ReadableStream) {
            if (b.locked) return Promise.reject(new TypeError('body stream is locked'));
            const r = b.getReader(), parts = [];
            let n = 0;
            const step = () => r.read().then(x => {
                if (x.done) {
                    const all = new Uint8Array(n);
                    let o = 0;
                    for (const p of parts) { all.set(p, o); o += p.length; }
                    return all.buffer;
                }
                const c = blobBytes(x.value);
                parts.push(c); n += c.length;
                return step();
            });
            return step();
        }
        return Promise.resolve(b);
    }
    text() { return this._consume().then(b => b === null ? '' : typeof b === 'string' ? b : b instanceof Blob ? b._text() : new TextDecoder().decode(b)); }
    json() { return this.text().then(t => JSON.parse(t)); }
    arrayBuffer() { return this._consume().then(b => b === null ? new ArrayBuffer(0) : typeof b === 'string' ? new TextEncoder().encode(b).buffer : b instanceof ArrayBuffer ? b : b instanceof Blob ? b._b.slice().buffer : ArrayBuffer.isView(b) ? new Uint8Array(b.buffer, b.byteOffset, b.byteLength).slice().buffer : new TextEncoder().encode(String(b)).buffer); }
    blob() { return this._consume().then(b => new Blob(b === null ? [] : [b], { type: this.headers.get('content-type') || '' })); }
    formData() { return this.text().then(t => { const f = new FormData(); for (const [k, v] of new URLSearchParams(t)) f.append(k, v); return f; }); }
    clone() {
        let b = this._body;
        if (b instanceof ReadableStream) { const t = b.tee(); b = t[1]; this._body = t[0]; }
        return new Response(b, { status: this.status, statusText: this.statusText, headers: new Headers(this.headers), url: this.url });
    }
    static json(data, init) { const r = new Response(JSON.stringify(data), init); r.headers.set('content-type', 'application/json'); return r; }
    static error() { const r = new Response(null, { status: 0 }); r.type = 'error'; return r; }
    static redirect(url, status) { return new Response(null, { status: status || 302, headers: { location: String(url) } }); }
}
class Request {
    constructor(input, init) {
        init = init || {};
        if (input instanceof Request) { this.url = input.url; this.method = input.method; this.headers = new Headers(input.headers); hidden(this, '_body', input._body); }
        else { const u = parseURL(input); if (!u) throw new TypeError('Invalid URL'); this.url = W.resolve(String(input)); this.method = 'GET'; this.headers = new Headers(); hidden(this, '_body', null); }
        if (init.method) this.method = String(init.method).toUpperCase();
        if (init.headers) this.headers = new Headers(init.headers);
        if (init.body !== undefined) this._body = init.body;
        this.signal = init.signal || new AbortController().signal;
        this.credentials = init.credentials || 'same-origin';
        this.mode = init.mode || 'cors';
        this.cache = init.cache || 'default';
        this.redirect = init.redirect || 'follow';
        this.referrer = 'about:client';
    }
    clone() { return new Request(this); }
    text() { return Promise.resolve(this._body === null ? '' : String(this._body)); }
    json() { return this.text().then(JSON.parse); }
}
function fetch(input, init) {
    return new Promise((resolve, reject) => {
        let req;
        try { req = new Request(input, init); } catch (e) { reject(e); return; }
        if (req.signal.aborted) { reject(req.signal.reason); return; }
        let done = false, sid;
        const sidOf = () => sid;
        req.signal.addEventListener('abort', () => { if (done && STREAMS.has(sidOf())) { const c = STREAMS.get(sidOf()); STREAMS.delete(sidOf()); try { c.error(req.signal.reason); } catch (e) { } } if (!done) { done = true; if (/videoplayback/.test(req.url)) mlog('fetch aborted'); reject(req.signal.reason); } });
        if (/^data:/i.test(req.url)) {
            const m = /^data:([^,]*?)(;base64)?,(.*)$/is.exec(req.url);
            if (!m) { reject(new TypeError('Failed to fetch')); return; }
            const body = m[2] ? atob(m[3]) : decodeURIComponent(m[3]);
            resolve(new Response(body, { status: 200, headers: { 'content-type': m[1] || 'text/plain' }, url: req.url }));
            return;
        }
        startRequest(req.method, req.url, req.headers, req._body, (status, statusText, raw, body, url) => {
            if (done) return;
            done = true;
            if (!status) { reject(new TypeError('Failed to fetch')); return; }
            resolve(new Response(body, { status, statusText, headers: parseHeaders(raw), url: url || req.url }));
        }, (status, statusText, raw, stream, url, id) => {
            if (done) return;
            done = true;
            sid = id;
            resolve(new Response(stream, { status, statusText, headers: parseHeaders(raw), url: url || req.url }));
        });
    });
}
// XMLHttpRequest over the streaming fetch path: the body arrives in pieces, so readyState goes 2 -> 3 -> 4 with a readystatechange
// and a progress event per piece, responseText grows while loading (decoded with the response charset, or the one overrideMimeType
// names - including x-user-defined, the byte-preserving decoding players use to sniff a container from the first bytes), and
// abort() / timeout cancel the network transfer itself (the host drops it) instead of letting the whole body download.
function xudDecode(u8) {            // x-user-defined: 0x00-0x7F as is, 0x80-0xFF -> U+F780-U+F7FF
    let s = '';
    for (let i = 0; i < u8.length; i += 8192) {
        const part = u8.subarray(i, i + 8192), a = new Array(part.length);
        for (let j = 0; j < part.length; j++) a[j] = part[j] < 0x80 ? part[j] : 0xF700 + part[j];
        s += String.fromCharCode.apply(null, a);
    }
    return s;
}
class XMLHttpRequest extends EventTarget {
    constructor() {
        super();
        this.readyState = 0; this.status = 0; this.statusText = ''; this.response = null; this.responseText = '';
        this.responseURL = ''; this.responseType = ''; this.timeout = 0; this.withCredentials = false; this.responseXML = null;
        this.upload = new EventTarget();
        hidden(this, '_h', new Headers()); hidden(this, '_rh', new Headers()); hidden(this, '_raw', '');
        hidden(this, '_aborted', false); hidden(this, '_gen', 0); hidden(this, '_rid', -1); hidden(this, '_mime', null);
        hidden(this, '_loaded', 0); hidden(this, '_total', 0); hidden(this, '_sent', false);
        for (const n of ['onreadystatechange', 'onload', 'onerror', 'onabort', 'onloadend', 'onloadstart', 'onprogress', 'ontimeout']) this[n] = null;
    }
    _fire(type) {
        const ev = type === 'readystatechange' ? new Event(type)
            : new ProgressEvent(type, { loaded: this._loaded, total: this._total, lengthComputable: this._total > 0 });
        const h = this['on' + type];
        if (typeof h === 'function') try { h.call(this, ev); } catch (e) { report(e, 'XHR on' + type); }
        dispatch(this, ev);
    }
    _state(s) { this.readyState = s; this._fire('readystatechange'); }
    _cancel() {                     // stop the transfer and forget the request
        const id = this._rid;
        this._rid = -1;
        this._gen++;
        if (id >= 0) { PENDING.delete(id); HEADS.delete(id); STREAMS.delete(id); W.fetchCancel(id); }
    }
    _fail(type) {                   // network error / abort / timeout while sent: DONE, the event, loadend
        this._sent = false;
        this.status = 0; this.statusText = ''; this.response = null; this.responseText = '';
        this.readyState = 4;
        this._fire('readystatechange');
        this._fire(type);
        this._fire('loadend');
    }
    open(method, url, async) {
        if (this._sent) this._cancel();
        this._method = String(method).toUpperCase();
        this._url = W.resolve(String(url));
        if (this._url === null) throw new DOMException('Invalid URL', 'SyntaxError');
        this._async = async !== false;
        this._h = new Headers();
        this._aborted = false;
        this._sent = false;
        this._gen++;
        this.status = 0; this.statusText = ''; this.responseText = ''; this.response = null; this.responseURL = '';
        this._loaded = 0; this._total = 0;
        this._state(1);
    }
    setRequestHeader(k, v) {
        if (this.readyState !== 1 || this._sent) throw new DOMException("Failed to execute 'setRequestHeader' on 'XMLHttpRequest': The object's state must be OPENED.", 'InvalidStateError');
        this._h.append(k, v);
    }
    getResponseHeader(k) { return this.readyState >= 2 ? this._rh.get(k) : null; }
    getAllResponseHeaders() { if (this.readyState < 2) return ''; let s = ''; for (const [k, v] of this._rh) s += k + ': ' + v + '\r\n'; return s; }
    overrideMimeType(m) {
        if (this.readyState >= 3) throw new DOMException("Failed to execute 'overrideMimeType' on 'XMLHttpRequest': MimeType cannot be overridden when the state is LOADING or DONE.", 'InvalidStateError');
        this._mime = String(m);
    }
    abort() {
        const active = this._sent && this.readyState > 0 && this.readyState < 4;
        this._aborted = true;
        this._cancel();
        if (active) this._fail('abort');
        if (this.readyState === 4) { this.readyState = 0; this.status = 0; this.response = null; }
    }
    send(body) {
        if (this.readyState !== 1 || this._sent) throw new DOMException("Failed to execute 'send' on 'XMLHttpRequest': The object's state must be OPENED.", 'InvalidStateError');
        if (!this._async) W.log(2, 'synchronous XMLHttpRequest is not supported (' + this._url + ')');
        const gen = this._gen;
        const live = () => gen === this._gen && !this._aborted;
        const rt = () => this.responseType;
        let chunks = [], dec = null, xud = false;
        this._sent = true;
        this._fire('loadstart');
        const head = (status, statusText, raw, url) => {
            this.status = status; this.statusText = statusText; this.responseURL = url || this._url;
            this._rh = parseHeaders(raw);
            const cl = +this._rh.get('content-length');
            this._total = cl > 0 && !this._rh.get('content-encoding') ? cl : 0;
            const ct = (this._mime !== null ? this._mime : this._rh.get('content-type') || '').toLowerCase();
            const cs = /charset\s*=\s*"?([^";\s]+)/.exec(ct);
            xud = !!cs && cs[1] === 'x-user-defined';
            if (!xud) { try { dec = new TextDecoder(cs ? cs[1] : 'utf-8'); } catch (e) { dec = new TextDecoder('utf-8'); } }
            this._state(2);
        };
        const piece = u8 => {
            if (!u8 || !u8.length) return;
            chunks.push(u8);
            this._loaded += u8.length;
            const t = rt();
            if (t === '' || t === 'text') this.responseText += xud ? xudDecode(u8) : dec.decode(u8, { stream: true });
            if (this.readyState === 2) this.readyState = 3;
            this._fire('readystatechange');
            if (live()) this._fire('progress');
        };
        const done = () => {
            this._rid = -1;
            this._sent = false;
            if (this.readyState === 2) this._state(3);
            if (!live()) return;
            const t = rt();
            if ((t === '' || t === 'text') && dec) this.responseText += dec.decode();
            let buf = null;
            if (t !== '' && t !== 'text') {
                const all = new Uint8Array(this._loaded);
                let o = 0;
                for (const c of chunks) { all.set(c, o); o += c.length; }
                buf = all.buffer;
            }
            chunks = [];
            if (t === 'json') { try { this.response = JSON.parse(new TextDecoder().decode(buf)); } catch (e) { this.response = null; } }
            else if (t === 'arraybuffer') this.response = buf;
            else if (t === 'blob') this.response = new Blob([buf], { type: this._rh.get('content-type') || '' });
            else if (t === 'document') this.response = null;
            else this.response = this.responseText;
            if (!this._total) this._total = this._loaded;
            this._state(4);
            this._fire('load');
            this._fire('loadend');
        };
        const neterr = () => { this._rid = -1; if (live()) this._fail('error'); };
        this._rid = startRequest(this._method, this._url, this._h, body === undefined ? null : body, (status, statusText, raw, buf, url) => {
            // the whole answer at once (blob:/data: URLs, a host that did not stream it, failures)
            if (!live()) return;
            if (!status) { neterr(); return; }
            head(status, statusText, raw, url);
            if (!live()) return;
            if (buf) piece(new Uint8Array(buf));
            done();
        }, (status, statusText, raw, stream, url, id) => {
            this._rid = id;
            if (!live()) return;
            head(status, statusText, raw, url);
            const rd = stream.getReader();
            const pump = () => rd.read().then(r => {
                if (!live()) return;
                if (r.done) { done(); return; }
                piece(r.value);
                pump();
            }, () => neterr());
            pump();
        });
        if (this.timeout > 0) setTimeout(() => {
            if (!live() || this.readyState === 4) return;
            this._cancel();
            this._fail('timeout');
        }, this.timeout);
    }
}
XMLHttpRequest.UNSENT = 0; XMLHttpRequest.OPENED = 1; XMLHttpRequest.HEADERS_RECEIVED = 2; XMLHttpRequest.LOADING = 3; XMLHttpRequest.DONE = 4;

// ---------------------------------------------------------------- encoding
class TextEncoder {
    get encoding() { return 'utf-8'; }
    encode(s) { return W.utf8enc(s === undefined ? '' : String(s)); }
    encodeInto(s, dest) { const b = this.encode(s); const n = Math.min(b.length, dest.length); dest.set(b.subarray(0, n)); return { read: s.length, written: n }; }
}
const TD_LABELS = { 'utf-8': 'utf-8', 'utf8': 'utf-8', 'unicode-1-1-utf-8': 'utf-8', 'utf-16le': 'utf-16le', 'utf-16': 'utf-16le', 'ucs-2': 'utf-16le', 'utf-16be': 'utf-16be',
    'iso-8859-1': 'windows-1252', 'latin1': 'windows-1252', 'windows-1252': 'windows-1252', 'ascii': 'windows-1252', 'us-ascii': 'windows-1252', 'l1': 'windows-1252' };
class TextDecoder {
    constructor(label, opts) {
        const l = TD_LABELS[String(label === undefined ? 'utf-8' : label).trim().toLowerCase()];
        if (!l) throw new RangeError("Failed to construct 'TextDecoder': The encoding label provided ('" + label + "') is invalid.");
        Object.defineProperty(this, 'encoding', { value: l, enumerable: true });
        Object.defineProperty(this, 'fatal', { value: !!(opts && opts.fatal), enumerable: true });
        Object.defineProperty(this, 'ignoreBOM', { value: !!(opts && opts.ignoreBOM), enumerable: true });
        hidden(this, '_pend', new Uint8Array(0)); hidden(this, '_bom', true);
    }
    decode(buf, opts) {
        let u8;
        if (buf === undefined || buf === null) u8 = new Uint8Array(0);
        else if (buf instanceof ArrayBuffer) u8 = new Uint8Array(buf);
        else if (ArrayBuffer.isView(buf)) u8 = new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength);
        else throw new TypeError("Failed to execute 'decode' on 'TextDecoder': The provided value is not of type '(ArrayBuffer or ArrayBufferView)'.");
        const stream = !!(opts && opts.stream);
        if (this._pend.length) { const j = new Uint8Array(this._pend.length + u8.length); j.set(this._pend); j.set(u8, this._pend.length); u8 = j; this._pend = new Uint8Array(0); }
        let out;
        if (this.encoding === 'windows-1252') { out = ''; for (let i = 0; i < u8.length; i += 8192) out += String.fromCharCode.apply(null, u8.subarray(i, i + 8192)); }
        else if (this.encoding === 'utf-8') {
            let n = u8.length;
            if (stream) {                       // keep an incomplete sequence at the end for the next call
                let i = n - 1, back = 0;
                while (i >= 0 && back < 3 && (u8[i] & 0xC0) === 0x80) { i--; back++; }
                if (i >= 0) {
                    const c = u8[i], need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
                    if (need > 1 && n - i < need) n = i;
                }
            }
            this._pend = u8.slice(n);
            out = W.utf8dec(n === u8.length ? u8 : u8.subarray(0, n));
            if (this.fatal && out.indexOf('�') >= 0 && !bytesHaveFFFD(u8.subarray(0, n))) throw new TypeError("Failed to execute 'decode' on 'TextDecoder': The encoded data was not valid for encoding utf-8");
        } else {
            const be = this.encoding === 'utf-16be';
            let n = u8.length & ~1;
            this._pend = u8.slice(n);
            out = '';
            for (let i = 0; i < n; i += 2) out += String.fromCharCode(be ? u8[i] << 8 | u8[i + 1] : u8[i + 1] << 8 | u8[i]);
        }
        if (this._bom && out.length && !this.ignoreBOM && out.charCodeAt(0) === 0xFEFF) out = out.slice(1);
        if (out.length || !stream) this._bom = stream ? this._bom && !out.length : true;
        if (!stream) { this._bom = true; this._pend = new Uint8Array(0); }
        return out;
    }
}
function bytesHaveFFFD(u8) { for (let i = 0; i + 2 < u8.length; i++) if (u8[i] === 0xEF && u8[i + 1] === 0xBF && u8[i + 2] === 0xBD) return true; return false; }
// Base64 is native (W.atob/W.btoa), the way Chrome implements it: the challenge
// script decodes megabytes of it, and a JS loop starved the widget's own watchdog.
// undefined comes back for a malformed input; the prelude throws the DOMException.
const B64_DEC_MSG = 'The string to be decoded is not correctly encoded.';
const B64_ENC_MSG = 'The string to be encoded contains characters outside of the Latin1 range.';
function btoa(s) {
    if (!arguments.length) throw new TypeError("Failed to execute 'btoa' on 'Window': 1 argument required, but only 0 present.");
    const r = W.btoa(s);
    if (r === undefined) throw new DOMException(B64_ENC_MSG, 'InvalidCharacterError');
    return r;
}
function atob(s) {
    if (!arguments.length) throw new TypeError("Failed to execute 'atob' on 'Window': 1 argument required, but only 0 present.");
    const r = W.atob(s);
    if (r === undefined) throw new DOMException(B64_DEC_MSG, 'InvalidCharacterError');
    return r;
}

// ---------------------------------------------------------------- storage, cookies
function makeStorage(area) {
    const st = Object.create(Storage.prototype);
    hidden(st, '_a', area);
    return new Proxy(st, {
        get(t, k) {
            if (typeof k !== 'string' || k in Storage.prototype || k === '_a') { const v = t[k]; return typeof v === 'function' ? v.bind(t) : v; }
            const v = W.store(area, 0, k);
            return v === null ? undefined : v;
        },
        set(t, k, v) { if (typeof k === 'string') W.store(area, 1, k, String(v)); return true; },
        deleteProperty(t, k) { if (typeof k === 'string') W.store(area, 2, k); return true; },
        has(t, k) { return typeof k === 'string' && (k in Storage.prototype || W.store(area, 0, k) !== null); },
        ownKeys() { const n = W.store(area, 5); const a = []; for (let i = 0; i < n; i++) a.push(W.store(area, 4, i)); return a; },
        getOwnPropertyDescriptor(t, k) { const v = W.store(area, 0, String(k)); return v === null ? undefined : { value: v, enumerable: true, configurable: true, writable: true }; }
    });
}
function Storage() { illegal(); }
methods(Storage.prototype, {
    getItem(k) { return W.store(this._a, 0, String(k)); },
    setItem(k, v) { W.store(this._a, 1, String(k), String(v)); },
    removeItem(k) { W.store(this._a, 2, String(k)); },
    clear() { W.store(this._a, 3); },
    key(i) { return W.store(this._a, 4, i | 0); }
});
accessor(Storage.prototype, 'length', function () { return W.store(this._a, 5); });
const localStorage = makeStorage(0), sessionStorage = makeStorage(1);

// ---------------------------------------------------------------- document
W.setProtoFor(protoFor);   // C needs it before creating the first wrapper
const document = W.doc();
const D = Document.prototype;
methods(D, {
    getElementById(id) { return W.byId(String(id)); },
    getElementsByName(n) { return nodeList(W.query(document, '[name="' + cssEscape(String(n)) + '"]', true)); },
    createElement(name, opts) {
        name = String(name);
        if (!/^[A-Za-z][^\s\/>\0]*$/.test(name)) throw new DOMException('The tag name provided (\'' + name + '\') is not a valid name.', 'InvalidCharacterError');
        name = name.toLowerCase();
        const is = opts && typeof opts === 'object' ? opts.is : null;
        const def = CE_BY_NAME.get(name);
        if (def) { try { return new def.ctor(); } catch (e) { report(e, 'custom element constructor'); } }
        const el = W.create(name, 0);
        if (is) W.setAttr(el, 'is', String(is));
        return el;
    },
    createElementNS(ns, qname) {
        qname = String(qname);
        const local = qname.indexOf(':') >= 0 ? qname.slice(qname.indexOf(':') + 1) : qname;
        if (ns === 'http://www.w3.org/2000/svg') return W.create(local, 1);
        if (ns === 'http://www.w3.org/1998/Math/MathML') return W.create(local, 2);
        return this.createElement(local);
    },
    createTextNode(s) { return W.createText(String(s)); },
    createComment(s) { return W.createComment(String(s)); },
    createCDATASection(s) { return W.createText(String(s)); },
    createDocumentFragment() { return W.createFragment(); },
    createProcessingInstruction() { return W.createComment(''); },
    createAttribute(n) { const holder = W.create('span', 0); return makeAttr(holder, String(n).toLowerCase()); },
    createEvent(kind) {
        const k = String(kind).toLowerCase();
        const C = /mouse/.test(k) ? MouseEvent : /keyboard/.test(k) ? KeyboardEvent : /custom/.test(k) ? CustomEvent : /ui/.test(k) ? UIEvent : Event;
        const ev = new C('');
        return ev;
    },
    createRange() { return new Range(); },
    createTreeWalker(root, what, filter) { return new TreeWalker(root, what === undefined ? 0xFFFFFFFF : what, filter); },
    createNodeIterator(root, what, filter) { return new TreeWalker(root, what === undefined ? 0xFFFFFFFF : what, filter); },
    importNode(n, deep) { return importNodeImpl(n, deep); },
    adoptNode(n) { if (W.parent(n)) W.parent(n).removeChild(n); return n; },
    write(...s) { W.write(s.join('')); },
    writeln(...s) { W.write(s.join('') + '\n'); },
    open() { return this; }, close() {},
    hasFocus() { return true; },
    getSelection() { return G.getSelection(); },
    elementFromPoint(x, y) { return W.hit(x | 0, y | 0); },
    elementsFromPoint(x, y) { const e = W.hit(x | 0, y | 0); const a = []; for (let n = e; n && W.ntype(n) === 1; n = W.parent(n)) a.push(n); return a; },
    execCommand() { return false; },
    queryCommandSupported() { return false; },
    exitFullscreen() { return Promise.resolve(); },
    startViewTransition(cb) { const p = Promise.resolve().then(() => cb && cb()); return { finished: p, ready: p, updateCallbackDone: p, skipTransition() {} }; }
});
accessor(D, 'documentElement', function () { return W.root(); });
// document.featurePolicy: the Permissions-Policy Policy object. We serve no Permissions-Policy
// header, so every standard feature is allowed in this document (the spec default).
const featurePolicy = {
    features() { return []; },
    allowedFeatures() { return []; },
    allowsFeature(f) { return typeof f === 'string'; },
    getAllowlistForFeature() { return '*'; }
};
accessor(D, 'featurePolicy', function () { return featurePolicy; });
accessor(D, 'head', function () { return W.query(document, 'head', false); });
accessor(D, 'body', function () { return W.query(document, 'body', false) || W.query(document, 'frameset', false); },
    function (b) { const old = this.body; const html = W.root(); if (!html || !b) return; if (old) html.replaceChild(b, old); else html.appendChild(b); });
accessor(D, 'title', function () { return W.title(); }, function (v) { W.title(String(v)); });
accessor(D, 'URL', function () { return W.docURL(); });
accessor(D, 'documentURI', function () { return W.docURL(); });
accessor(D, 'baseURI', function () { return W.baseURL(); });
accessor(D, 'location', function () { return location; }, function (v) { location.href = v; });
accessor(D, 'domain', function () { return location.hostname; }, function () {});
accessor(D, 'origin', function () { return location.origin; });
accessor(D, 'referrer', function () { return W.referrer(); });
accessor(D, 'cookie', function () { return W.cookie(); }, function (v) { W.cookie(String(v)); });
accessor(D, 'readyState', function () { return readyState; });
accessor(D, 'defaultView', function () { return G; });
accessor(D, 'activeElement', function () { return W.activeElement() || this.body; });
accessor(D, 'characterSet', function () { return 'UTF-8'; });
accessor(D, 'charset', function () { return 'UTF-8'; });
accessor(D, 'inputEncoding', function () { return 'UTF-8'; });
accessor(D, 'contentType', function () { return 'text/html'; });
accessor(D, 'compatMode', function () { return W.quirks() ? 'BackCompat' : 'CSS1Compat'; });
accessor(D, 'doctype', function () { return null; });
accessor(D, 'visibilityState', function () { return 'visible'; });
accessor(D, 'hidden', function () { return false; });
// document.all is the legacy "falsy object": `if (document.all)` is false and `undefined === document.all` is false. Pages
// (YouTube's polymer-resin sanitizer: `value || value === document.all`) compare values with it, so it must not be undefined:
// that turned every `undefined` binding into the string "zClosurez" (hidden="zClosurez": the search results stayed hidden).
// NaN is falsy and equals nothing, which is all those checks need.
accessor(D, 'all', function () { return NaN; });
accessor(D, 'currentScript', function () { return W.currentScript(); });
accessor(D, 'scripts', function () { return htmlCollection(W.query(document, 'script', true)); });
accessor(D, 'images', function () { return htmlCollection(W.query(document, 'img', true)); });
accessor(D, 'links', function () { return htmlCollection(W.query(document, 'a[href],area[href]', true)); });
accessor(D, 'forms', function () { return htmlCollection(W.query(document, 'form', true)); });
accessor(D, 'anchors', function () { return htmlCollection(W.query(document, 'a[name]', true)); });
accessor(D, 'embeds', function () { return htmlCollection(W.query(document, 'embed', true)); });
accessor(D, 'plugins', function () { return htmlCollection([]); });

accessor(D, 'fonts', function () { return FONTS; });
accessor(D, 'scrollingElement', function () { return W.root(); });
accessor(D, 'fullscreenElement', function () { return null; });
accessor(D, 'fullscreenEnabled', function () { return false; });
accessor(D, 'pointerLockElement', function () { return null; });
accessor(D, 'implementation', function () { return IMPL; });
accessor(D, 'lastModified', function () { return new Date().toUTCString(); });
accessor(D, 'designMode', function () { return 'off'; }, function () {});
accessor(D, 'dir', function () { const h = W.root(); return h ? h.dir : ''; }, function (v) { const h = W.root(); if (h) h.dir = v; });
accessor(D, 'timeline', function () { return { currentTime: W.now() }; });
defineHandlers(D);
const FONTS = Object.assign(new EventTarget(), { ready: Promise.resolve(), status: 'loaded', size: 0,
    check() { return true; }, load() { return Promise.resolve([]); }, add() {}, delete() {}, has() { return false }, forEach() {} });
FONTS.ready = Promise.resolve(FONTS);
class FontFace { constructor(family) { this.family = family; this.status = 'loaded'; this.loaded = Promise.resolve(this); } load() { return Promise.resolve(this); } }
const IMPL = { hasFeature() { return true; },
    createHTMLDocument(title) {
        const doc = new DOMParser().parseFromString('<!doctype html><html><head></head><body></body></html>', 'text/html');
        if (title !== undefined) { const t = W.create('title', 0); W.setText(t, String(title)); W.insert(doc.head, t, null); }
        return doc;
    },
    createDocument() { return this.createHTMLDocument(''); }, createDocumentType() { return null; } };
let readyState = 'loading';

class Range {
    constructor() { this.startContainer = document; this.startOffset = 0; this.endContainer = document; this.endOffset = 0; this.collapsed = true; this.commonAncestorContainer = document; }
    setStart(n, o) { this.startContainer = n; this.startOffset = o; }
    setEnd(n, o) { this.endContainer = n; this.endOffset = o; }
    setStartBefore(n) {} setStartAfter(n) {} setEndBefore(n) {} setEndAfter(n) {}
    selectNode(n) { this.startContainer = this.endContainer = n; } selectNodeContents(n) { this.startContainer = this.endContainer = n; }
    collapse() {} detach() {} cloneRange() { return new Range(); }
    getBoundingClientRect() { return new DOMRect(0, 0, 0, 0); } getClientRects() { return []; }
    createContextualFragment(html) { return W.parseHTML(String(html), document.body || W.root()); }
    deleteContents() {} extractContents() { return W.createFragment(); } insertNode() {} surroundContents() {}
    toString() { return ''; }
}
class TreeWalker {
    constructor(root, what, filter) { this.root = root; this.whatToShow = what; this.filter = filter || null; this.currentNode = root; }
    _ok(n) {
        const t = W.ntype(n);
        if (!(this.whatToShow & (1 << (t - 1)))) return false;
        if (!this.filter) return true;
        const f = typeof this.filter === 'function' ? this.filter : this.filter.acceptNode;
        return f.call(this.filter, n) === 1;
    }
    _next(n) {
        let c = W.first(n);
        if (c) return c;
        for (; n && n !== this.root; n = W.parent(n)) { const s = W.next(n); if (s) return s; }
        return null;
    }
    nextNode() { for (let n = this._next(this.currentNode); n; n = this._next(n)) if (this._ok(n)) return (this.currentNode = n); return null; }
    previousNode() { return null; }
    parentNode() { for (let n = W.parent(this.currentNode); n && n !== W.parent(this.root); n = W.parent(n)) if (this._ok(n)) return (this.currentNode = n); return null; }
    firstChild() { for (let c = W.first(this.currentNode); c; c = W.next(c)) if (this._ok(c)) return (this.currentNode = c); return null; }
    lastChild() { for (let c = W.last(this.currentNode); c; c = W.prev(c)) if (this._ok(c)) return (this.currentNode = c); return null; }
    nextSibling() { for (let c = W.next(this.currentNode); c; c = W.next(c)) if (this._ok(c)) return (this.currentNode = c); return null; }
    previousSibling() { for (let c = W.prev(this.currentNode); c; c = W.prev(c)) if (this._ok(c)) return (this.currentNode = c); return null; }
    get referenceNode() { return this.currentNode; }
    detach() {}
}
const NodeFilter = { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3, SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 1,
    SHOW_ATTRIBUTE: 2, SHOW_TEXT: 4, SHOW_CDATA_SECTION: 8, SHOW_PROCESSING_INSTRUCTION: 64, SHOW_COMMENT: 128,
    SHOW_DOCUMENT: 256, SHOW_DOCUMENT_TYPE: 512, SHOW_DOCUMENT_FRAGMENT: 1024 };

// XML documents for DOMParser (application/xml, text/xml, image/svg+xml, application/xhtml+xml): element and attribute
// names keep their case (XML is case-sensitive; a DASH manifest's indexRange must not become indexrange). Elements of the
// XHTML / SVG / MathML namespaces are made in those namespaces, everything else is an XML element (W.create ns 3). Not
// validating: no DTD, only the predefined and numeric entities. A well-formedness error gives a <parsererror> document.
const NS_URI = { 'http://www.w3.org/1999/xhtml': 0, 'http://www.w3.org/2000/svg': 1, 'http://www.w3.org/1998/Math/MathML': 2 };
function xmlDecode(s) {
    if (s.indexOf('&') < 0) return s;
    return s.replace(/&(#x[0-9a-fA-F]+|#[0-9]+|lt|gt|amp|quot|apos);/g, (m, e) =>
        e === 'lt' ? '<' : e === 'gt' ? '>' : e === 'amp' ? '&' : e === 'quot' ? '"' : e === 'apos' ? "'" :
        String.fromCodePoint(e[1] === 'x' ? parseInt(e.slice(2), 16) : parseInt(e.slice(1), 10)));
}
function parseXML(s) {
    const NAME = /[A-Za-z_:À-￿][-A-Za-z0-9_:.·À-￿]*/y;
    let i = 0, root = null;
    const stack = [], nsStack = [{ '': null }];
    const fail = msg => { throw new SyntaxError(msg); };
    const name = () => { NAME.lastIndex = i; const m = NAME.exec(s); if (!m) fail('name expected at ' + i); i += m[0].length; return m[0]; };
    const ws = () => { while (i < s.length && ' \t\r\n'.indexOf(s[i]) >= 0) i++; };
    const append = n => W.insert(stack[stack.length - 1], n, null);
    while (i < s.length) {
        const lt = s.indexOf('<', i);
        const text = s.slice(i, lt < 0 ? s.length : lt);
        if (text) {
            if (stack.length) append(W.createText(xmlDecode(text)));
            else if (text.trim()) fail('text outside the root element');
        }
        if (lt < 0) break;
        i = lt;
        if (s.startsWith('<!--', i)) {
            const e = s.indexOf('-->', i + 4);
            if (e < 0) fail('unclosed comment');
            if (stack.length) append(W.createComment(s.slice(i + 4, e)));
            i = e + 3;
            continue;
        }
        if (s.startsWith('<![CDATA[', i)) {
            const e = s.indexOf(']]>', i);
            if (e < 0 || !stack.length) fail('bad CDATA section');
            append(W.createText(s.slice(i + 9, e)));
            i = e + 3;
            continue;
        }
        if (s.startsWith('<?', i)) { const e = s.indexOf('?>', i); if (e < 0) fail('unclosed processing instruction'); i = e + 2; continue; }
        if (s.startsWith('<!DOCTYPE', i)) {
            let d = 0, j = i + 9;
            for (; j < s.length; j++) { if (s[j] === '[') d++; else if (s[j] === ']') d--; else if (s[j] === '>' && d <= 0) break; }
            i = j + 1;
            continue;
        }
        if (s[i + 1] === '/') {
            i += 2;
            const n = name();
            ws();
            if (s[i] !== '>') fail('> expected');
            i++;
            const top = stack.pop();
            nsStack.pop();
            if (!top || W.name(top) !== n && W.name(top) !== n.slice(n.indexOf(':') + 1)) fail('mismatched end tag </' + n + '>');
            continue;
        }
        i++;
        const tag = name();
        const attrs = [];
        for (;;) {
            ws();
            if (s[i] === '>' || s.startsWith('/>', i)) break;
            if (i >= s.length) fail('unclosed tag');
            const an = name();
            ws();
            if (s[i] !== '=') fail('= expected');
            i++;
            ws();
            const q = s[i];
            if (q !== '"' && q !== "'") fail('quoted value expected');
            const e = s.indexOf(q, i + 1);
            if (e < 0) fail('unclosed attribute value');
            attrs.push([an, xmlDecode(s.slice(i + 1, e).replace(/[\t\n\r]/g, ' '))]);
            i = e + 1;
        }
        const scope = Object.assign({}, nsStack[nsStack.length - 1]);
        for (const [an, av] of attrs) {
            if (an === 'xmlns') scope[''] = av || null;
            else if (an.startsWith('xmlns:')) scope[an.slice(6)] = av;
        }
        const ci = tag.indexOf(':');
        const uri = scope[ci >= 0 ? tag.slice(0, ci) : ''];
        if (ci >= 0 && uri === undefined) fail('unbound prefix ' + tag.slice(0, ci));
        const nsk = uri in NS_URI ? NS_URI[uri] : 3;
        const el = W.create(nsk === 3 ? tag : (ci >= 0 ? tag.slice(ci + 1) : tag), nsk);
        if (nsk === 3) XMLNS.set(el, uri === undefined ? null : uri);
        for (const [an, av] of attrs) W.setAttr(el, an, av);
        if (stack.length) append(el);
        else if (root) fail('more than one root element');
        else root = el;
        if (s.startsWith('/>', i)) { i += 2; continue; }
        i++;
        stack.push(el);
        nsStack.push(scope);
    }
    if (stack.length) fail('unclosed element <' + W.name(stack[stack.length - 1]) + '>');
    if (!root) fail('no root element');
    return root;
}
function xmlDocument(root) {
    const doc = Object.create(Document.prototype);
    const byTag = t => { t = String(t); return t === '*' ? [root].concat(W.query(root, '*', true)) : (W.name(root) === t ? [root] : []).concat(W.byTag(root, t)); };
    Object.defineProperties(doc, {
        nodeType: { value: 9 }, nodeName: { value: '#document' }, contentType: { value: 'application/xml' },
        documentElement: { value: root }, body: { value: null }, head: { value: null }, title: { value: '' },
        URL: { value: 'about:blank' }, location: { value: null }, readyState: { value: 'complete' },
        childNodes: { get: () => nodeList([root]) }, firstChild: { get: () => root }, lastChild: { get: () => root },
        children: { get: () => htmlCollection([root]) }, firstElementChild: { get: () => root },
        querySelector: { value: sel => W.query(root, String(sel), false) },
        querySelectorAll: { value: sel => nodeList(W.query(root, String(sel), true)) },
        getElementById: { value: id => W.query(root, '#' + cssEscape(String(id)), false) },
        getElementsByTagName: { value: t => htmlCollection(byTag(t)) },
        getElementsByTagNameNS: { value: (ns, t) => htmlCollection(byTag(t)) },
        createElement: { value: n => { const e = W.create(String(n), 3); XMLNS.set(e, null); return e; } },
        createElementNS: { value: (ns, n) => document.createElementNS(ns, n) },
        createTextNode: { value: t => document.createTextNode(t) },
        createComment: { value: t => document.createComment(t) },
        createDocumentFragment: { value: () => document.createDocumentFragment() },
        importNode: { value: (n, d) => importNodeImpl(n, d) },
        adoptNode: { value: n => n },
        implementation: { value: IMPL },
        defaultView: { value: null }
    });
    return doc;
}

class DOMParser {
    parseFromString(s, type) {
        const t = String(type).toLowerCase();
        if (t === 'application/xml' || t === 'text/xml' || t === 'image/svg+xml' || t === 'application/xhtml+xml') {
            let root;
            try { root = parseXML(String(s)); }
            catch (e) {
                root = W.create('parsererror', 3);
                XMLNS.set(root, 'http://www.mozilla.org/newlayout/xml/parsererror.xml');
                W.insert(root, W.createText('XML Parsing Error: ' + e.message), null);
            }
            return xmlDocument(root);
        }
        // A detached <html> subtree standing in for a separate document
        // (shares the page's node store; ownerDocument stays the page).
        s = String(s);
        const html = W.create('html', 0);
        const head = W.create('head', 0), body = W.create('body', 0);
        W.insert(html, head, null);
        W.insert(html, body, null);
        const hm = /<head[^>]*>([\s\S]*?)<\/head>/i.exec(s);
        const bm = /<body[^>]*>([\s\S]*?)(<\/body>|$)/i.exec(s);
        if (hm) W.insert(head, W.parseHTML(hm[1], head), null);
        const rest = bm ? bm[1] : s.replace(/<!doctype[^>]*>/i, '').replace(/<\/?(html|head|body)[^>]*>/gi, '').replace(hm ? hm[0] : '', '');
        W.insert(body, W.parseHTML(rest, body), null);
        const doc = Object.create(Document.prototype);
        const q = sel => W.query(html, sel, false);
        Object.defineProperties(doc, {
            nodeType: { value: 9 }, nodeName: { value: '#document' },
            documentElement: { value: html }, body: { get: () => body }, head: { get: () => head },
            title: { get: () => { const t = q('title'); return t ? W.text(t) : ''; } },
            URL: { value: 'about:blank' }, location: { value: null }, readyState: { value: 'complete' },
            childNodes: { get: () => nodeList([html]) }, firstChild: { get: () => html }, lastChild: { get: () => html },
            children: { get: () => htmlCollection([html]) }, firstElementChild: { get: () => html },
            querySelector: { value: sel => W.query(html, String(sel), false) },
            querySelectorAll: { value: sel => nodeList(W.query(html, String(sel), true)) },
            getElementById: { value: id => W.query(html, '#' + cssEscape(String(id)), false) },
            getElementsByTagName: { value: t => htmlCollection(W.byTag(html, String(t).toLowerCase())) },
            getElementsByClassName: { value: c => ParentNode.getElementsByClassName.call(html, c) },
            createElement: { value: n => document.createElement(n) },
            createElementNS: { value: (ns, n) => document.createElementNS(ns, n) },
            createTextNode: { value: t => document.createTextNode(t) },
            createComment: { value: t => document.createComment(t) },
            createDocumentFragment: { value: () => document.createDocumentFragment() },
            importNode: { value: (n, d) => importNodeImpl(n, d) },
            adoptNode: { value: n => n },
            implementation: { value: IMPL },
            defaultView: { value: null }
        });
        return doc;
    }
}
class XMLSerializer { serializeToString(n) { return W.html(n, 1); } }

// ---------------------------------------------------------------- CSSOM (minimal)
// Rules are kept as text; a sheet owned by a <style> element writes its
// rules back into the element (the engine restyles from <style> text), so
// CSS-in-JS insertRule() and constructable sheets actually apply.
function splitRules(text) {
    const out = [];
    let depth = 0, start = 0, q = 0;
    for (let i = 0; i < text.length; i++) {
        const c = text[i];
        if (q) { if (c === q) q = 0; else if (c === '\\') i++; continue; }
        if (c === '/' && text[i + 1] === '*') { const e = text.indexOf('*/', i + 2); i = e < 0 ? text.length : e + 1; continue; }
        if (c === '"' || c === "'") q = c;
        else if (c === '{') depth++;
        else if (c === '}') { depth--; if (depth <= 0) { const r = text.slice(start, i + 1).trim(); if (r) out.push(r); start = i + 1; depth = 0; } }
        else if (c === ';' && depth === 0) { const r = text.slice(start, i + 1).trim(); if (r) out.push(r); start = i + 1; }
    }
    const tail = text.slice(start).trim();
    if (tail) out.push(tail);
    return out;
}
class CSSRule {
    constructor(text, sheet) {
        this.cssText = text; this.parentStyleSheet = sheet || null; this.parentRule = null;
        const b = text.indexOf('{');
        this.selectorText = b > 0 ? text.slice(0, b).trim() : '';
        this.type = text[0] === '@' ? (/^@media/i.test(text) ? 4 : /^@font-face/i.test(text) ? 5 : /^@import/i.test(text) ? 3 : /^@keyframes/i.test(text) ? 7 : 0) : 1;
        const decls = b > 0 ? text.slice(b + 1, text.lastIndexOf('}')) : '';
        const list = parseDecls(decls);
        this.style = { cssText: decls.trim(), getPropertyValue: p => { const d = list.find(x => x[0] === String(p).toLowerCase()); return d ? d[1] : ''; } };
    }
}
CSSRule.STYLE_RULE = 1; CSSRule.IMPORT_RULE = 3; CSSRule.MEDIA_RULE = 4; CSSRule.FONT_FACE_RULE = 5; CSSRule.KEYFRAMES_RULE = 7;
class StyleSheet {}
// CSSRuleList is LIVE in browsers: scripts capture it once (const {cssRules} = sheet) and
// keep reading it after insertRule/deleteRule — it must reflect the sheet's current rules,
// including indexed access (cssRules[0].selectorText)
class CSSRuleList {
    constructor(sheet) { hidden(this, '_sheet', sheet); hidden(this, '_n', 0); }
    get length() { return this._sheet._rules.length; }
    item(i) { const r = this._sheet._rules[i]; return r === undefined ? null : new CSSRule(r, this._sheet); }
    [Symbol.iterator]() { const s = this._sheet; let i = 0; return { next() { return i < s._rules.length ? { value: new CSSRule(s._rules[i++], s), done: false } : { value: undefined, done: true } } } }
    _sync() {
        for (let i = this._sheet._rules.length; i < this._n; i++) delete this[i];
        for (let i = 0; i < this._sheet._rules.length; i++)
            Object.defineProperty(this, i, { value: new CSSRule(this._sheet._rules[i], this._sheet), enumerable: true, configurable: true, writable: false });
        this._n = this._sheet._rules.length;
    }
}
class CSSStyleSheet extends StyleSheet {
    constructor(opts) {
        super();
        hidden(this, '_rules', []);
        hidden(this, '_owners', new Set());
        this.disabled = false;
        this.href = null;
        this.ownerNode = null;
        this.title = null;
        this.type = 'text/css';
        const m = opts && opts.media ? String(opts.media) : '';
        this.media = Object.assign(m ? m.split(',').map(s => s.trim()) : [], { mediaText: m, appendMedium() {}, deleteMedium() {} });
    }
    get cssRules() {
        if (!this._rl) { hidden(this, '_rl', new CSSRuleList(this)); this._rl._sync(); }
        return this._rl;
    }
    get rules() { return this.cssRules; }
    get ownerRule() { return null; }
    replaceSync(text) { this._rules = splitRules(String(text)); this._sync(); }
    replace(text) { try { this.replaceSync(text); return Promise.resolve(this); } catch (e) { return Promise.reject(e); } }
    insertRule(rule, index) {
        index = index === undefined ? 0 : index | 0;
        if (index < 0 || index > this._rules.length) throw new DOMException('index out of range', 'IndexSizeError');
        this._rules.splice(index, 0, String(rule));
        if (this._rl) this._rl._sync();
        this._sync();
        return index;
    }
    deleteRule(i) { this._rules.splice(i | 0, 1); if (this._rl) this._rl._sync(); this._sync(); }
    addRule(sel, style, idx) { return this.insertRule(sel + '{' + style + '}', idx === undefined ? this._rules.length : idx); }
    removeRule(i) { this.deleteRule(i || 0); }
    _text() { return this._rules.join('\n'); }
    _sync() { for (const el of this._owners) W.setText(el, this._text()); }
}
const STYLE_SHEETS = new WeakMap();
accessor(HTMLStyleElement.prototype, 'sheet', function () {
    if (!W.connected(this)) return null;
    let s = STYLE_SHEETS.get(this);
    if (!s) {
        s = new CSSStyleSheet({ media: W.getAttr(this, 'media') || '' });
        s._rules = splitRules(W.text(this));
        s.ownerNode = this;
        s._owners.add(this);
        STYLE_SHEETS.set(this, s);
    }
    return s;
});
function linkSheet(el) {
    let s = STYLE_SHEETS.get(el);
    if (!s) { s = new CSSStyleSheet(); s.ownerNode = el; s.href = el.href; STYLE_SHEETS.set(el, s); }
    return s;
}
// document.adoptedStyleSheets -> one <style data-okai-adopted> per sheet in <head>
let adopted = [];
const ADOPT_EL = new WeakMap();
accessor(Document.prototype, 'adoptedStyleSheets', function () { return adopted.slice(); }, function (list) {
    list = Array.from(list || []);
    for (const s of adopted) if (!list.includes(s)) { const el = ADOPT_EL.get(s); if (el) { s._owners.delete(el); ChildNode.remove.call(el); ADOPT_EL.delete(s); } }
    const head = document.head || W.root();
    for (const s of list) {
        if (!(s instanceof CSSStyleSheet) || ADOPT_EL.has(s)) continue;
        const el = W.create('style', 0);
        W.setAttr(el, 'data-okai-adopted', '');
        W.setText(el, s._text());
        if (head) W.insert(head, el, null);
        s._owners.add(el);
        ADOPT_EL.set(s, el);
    }
    adopted = list;
});
accessor(D, 'styleSheets', function () {
    const a = W.query(document, 'style,link[rel~=stylesheet]', true).map(el => el.sheet).filter(Boolean);
    a.item = i => a[i] || null;
    return a;
});

// ---------------------------------------------------------------- window
// WebIDL shape of a singleton interface (navigator, screen, performance): the instance owns nothing, every attribute is a getter
// on the interface's prototype and every operation a method there (Object.getOwnPropertyNames(navigator) is [] in a browser).
function idlInstance(C, data) {
    const inst = Object.create(C.prototype);
    for (const k of Object.keys(data)) {
        const v = data[k];
        if (typeof v === 'function') Object.defineProperty(C.prototype, k, { value: v, writable: true, enumerable: true, configurable: true });
        else idlGet(C.prototype, k, () => data[k]);
    }
    return inst;
}
function idlGet(proto, k, fn) {
    const g = Object.getOwnPropertyDescriptor({ get [k]() { return fn(); } }, k).get;
    Object.defineProperty(proto, k, { get: g, set: undefined, enumerable: true, configurable: true });
}
const navData = {
    userAgent: W.userAgent(),     // the same string the HTTP User-Agent header carries (src/web/wua.h)
    appName: 'Netscape', appCodeName: 'Mozilla', appVersion: W.userAgent().replace(/^Mozilla\//, ''), product: 'Gecko', productSub: '20030107',
    vendor: 'okernel', vendorSub: '', platform: 'Linux x86_64', language: 'en-US', languages: ['en-US', 'en'],
    cookieEnabled: true, onLine: true, doNotTrack: '1', hardwareConcurrency: 1, maxTouchPoints: 0, deviceMemory: 1,
    pdfViewerEnabled: false, webdriver: false, plugins: [], mimeTypes: [],
    javaEnabled() { return false; },
    sendBeacon() { return true; },
    vibrate() { return false; },
    registerProtocolHandler() {},
    clipboard: { writeText() { return Promise.resolve(); }, readText() { return Promise.resolve(''); }, write() { return Promise.resolve(); } },
    permissions: { query() { return Promise.resolve({ state: 'denied', onchange: null, addEventListener() {} }); } },
    mediaCapabilities: { decodingInfo: mediaDecodingInfo, encodingInfo() { return Promise.resolve({ supported: false, smooth: false, powerEfficient: false }); } },
    mediaDevices: { enumerateDevices() { return Promise.resolve([]); }, getUserMedia() { return Promise.reject(new DOMException('not supported', 'NotSupportedError')); } },
    storage: { estimate() { return Promise.resolve({ quota: 0, usage: 0 }); }, persist() { return Promise.resolve(false); }, persisted() { return Promise.resolve(false); } },
    connection: { effectiveType: '3g', downlink: 1, rtt: 300, saveData: false, addEventListener() {}, removeEventListener() {} },
    userActivation: { hasBeenActive: true, isActive: false },
    locks: { request(name, opts, cb) { cb = typeof opts === 'function' ? opts : cb; return Promise.resolve().then(() => cb({ name })); } },
    getBattery() { return Promise.resolve(battery); },   // a desktop: on mains power
    getGamepads() { return []; }
};
const Navigator = sub('Navigator', Object);
const navigator = idlInstance(Navigator, navData);
const BatteryManager = sub('BatteryManager', EventTarget);
const battery = Object.create(BatteryManager.prototype);
for (const [k, v] of [['charging', true], ['chargingTime', 0], ['dischargingTime', Infinity], ['level', 1]])
    accessor(BatteryManager.prototype, k, function () { return v; });
for (const k of ['onchargingchange', 'onchargingtimechange', 'ondischargingtimechange', 'onlevelchange']) battery[k] = null;
const screenData = { width: 1920, height: 1080, availWidth: 1920, availHeight: 1040, availLeft: 0, availTop: 0,
    colorDepth: 24, pixelDepth: 24, orientation: { type: 'landscape-primary', angle: 0, addEventListener() {}, removeEventListener() {} } };
const Screen = sub('Screen', Object);
const screen = idlInstance(Screen, screenData);
const perfOrigin = Date.now() - W.now();       // epoch ms of navigationStart (performance.timing.* are absolute)
const perfData = {
    now() { return W.now(); },
    timeOrigin: perfOrigin,
    // PerformanceTiming: absolute epoch timestamps, so User Timing's "convert a
    // name to a timestamp" (timing[name] - timing.navigationStart) works
    timing: { navigationStart: perfOrigin, unloadEventStart: 0, unloadEventEnd: 0, redirectStart: 0, redirectEnd: 0,
        fetchStart: perfOrigin, domainLookupStart: perfOrigin, domainLookupEnd: perfOrigin, connectStart: perfOrigin,
        secureConnectionStart: 0, connectEnd: perfOrigin, requestStart: perfOrigin, responseStart: perfOrigin, responseEnd: perfOrigin,
        domLoading: perfOrigin, domInteractive: 0, domContentLoadedEventStart: 0, domContentLoadedEventEnd: 0,
        domComplete: 0, loadEventStart: 0, loadEventEnd: 0 },
    navigation: { type: 0, redirectCount: 0 },
    mark(n) { return { name: n, entryType: 'mark', startTime: W.now(), duration: 0 }; },
    measure(n) { return { name: n, entryType: 'measure', startTime: 0, duration: 0 }; },
    clearMarks() {}, clearMeasures() {}, clearResourceTimings() {}, setResourceTimingBufferSize() {},
    getEntries() { return []; }, getEntriesByType(t) { return t === 'navigation' ? [{ type: 'navigate', name: W.docURL(), entryType: 'navigation', startTime: 0, duration: 0 }] : []; },
    getEntriesByName() { return []; },
    toJSON() { return {}; },
    memory: { jsHeapSizeLimit: 67108864, totalJSHeapSize: 0, usedJSHeapSize: 0 }
};
const Performance = sub('Performance', EventTarget);
const performance = idlInstance(Performance, perfData);
// ---------------------------------------------------------------- messaging: MessageChannel / MessagePort / BroadcastChannel
const PORT_TOKEN = {};
class MessagePort extends EventTarget {
    constructor(tok) {
        if (tok !== PORT_TOKEN) illegal();
        super();
        hidden(this, '_peer', null); hidden(this, '_q', []); hidden(this, '_on', false); hidden(this, '_closed', false); hidden(this, '_sched', false);
    }
    postMessage(data, transfer) {
        if (arguments.length === 0) throw new TypeError("Failed to execute 'postMessage' on 'MessagePort': 1 argument required, but only 0 present.");
        const d = structuredClone(data);
        if (this._closed || this._detached) return;
        if (this._remoteId) {                     // this end was transferred to another frame: go over the channel
            this._remoteSource.postMessage({ [PORT_TAG]: this._remoteId, [PDATA_TAG]: d }, '*');
            return;
        }
        const o = this._peer;
        if (!o || o._closed) return;
        o._q.push(d);
        o._kick();
    }
    _kick() {
        if (!this._on || this._sched || !this._q.length) return;
        this._sched = true;
        setTimeout(() => {
            this._sched = false;
            while (this._on && !this._closed && this._q.length) dispatch(this, new MessageEvent('message', { data: this._q.shift(), ports: [] }));
        }, 0);
    }
    start() { this._on = true; this._kick(); }
    close() { this._closed = true; this._q.length = 0; }
}
defineHandlers(MessagePort.prototype, ['message', 'messageerror']);
{
    const d = Object.getOwnPropertyDescriptor(MessagePort.prototype, 'onmessage');
    Object.defineProperty(MessagePort.prototype, 'onmessage', { configurable: true, enumerable: true, get: d.get, set(f) { d.set.call(this, f); if (typeof f === 'function') this.start(); } });
}
class MessageChannel {
    constructor() {
        const a = new MessagePort(PORT_TOKEN), b = new MessagePort(PORT_TOKEN);
        a._peer = b; b._peer = a;
        this.port1 = a; this.port2 = b;
    }
}
const BC_ALL = new Map();      // channel name -> Set of open BroadcastChannels of this realm
class BroadcastChannel extends EventTarget {
    constructor(name) {
        if (arguments.length === 0) throw new TypeError("Failed to construct 'BroadcastChannel': 1 argument required, but only 0 present.");
        super();
        Object.defineProperty(this, 'name', { value: String(name), enumerable: true });
        hidden(this, '_closed', false);
        let s = BC_ALL.get(this.name);
        if (!s) BC_ALL.set(this.name, s = new Set());
        s.add(this);
    }
    postMessage(data) {
        if (this._closed) throw new DOMException('BroadcastChannel is closed.', 'InvalidStateError');
        const d = structuredClone(data);
        for (const o of BC_ALL.get(this.name) || []) {
            if (o === this) continue;
            setTimeout(() => { if (!o._closed) dispatch(o, new MessageEvent('message', { data: structuredClone(d), origin: location.origin })); }, 0);
        }
    }
    close() { this._closed = true; const s = BC_ALL.get(this.name); if (s) s.delete(this); }
}
defineHandlers(BroadcastChannel.prototype, ['message', 'messageerror']);

// ---------------------------------------------------------------- FileReader / FileList
function bytesToBinary(u8) {
    let s = '';
    for (let i = 0; i < u8.length; i += 8192) s += String.fromCharCode.apply(null, u8.subarray(i, i + 8192));
    return s;
}
class FileReader extends EventTarget {
    constructor() { super(); this.readyState = 0; this.result = null; this.error = null; hidden(this, '_gen', 0); }
    _emit(type, total) { dispatch(this, new ProgressEvent(type, { lengthComputable: true, loaded: total || 0, total: total || 0 })); }
    _read(blob, kind, enc) {
        if (!(blob instanceof Blob)) throw new TypeError("Failed to execute 'read' on 'FileReader': parameter 1 is not of type 'Blob'.");
        if (this.readyState === 1) throw new DOMException("Failed to execute 'read' on 'FileReader': The object is in an invalid state.", 'InvalidStateError');
        this.readyState = 1; this.result = null; this.error = null;
        const gen = ++this._gen, n = blob.size;
        setTimeout(() => {
            if (gen !== this._gen) return;
            this._emit('loadstart', 0);
            let r;
            try {
                const b = blob._b;
                if (kind === 'text') r = new TextDecoder(enc || 'utf-8').decode(b);
                else if (kind === 'url') r = 'data:' + (blob.type || 'application/octet-stream') + ';base64,' + btoa(bytesToBinary(b));
                else if (kind === 'binary') r = bytesToBinary(b);
                else r = b.slice().buffer;
            } catch (e) {
                this.readyState = 2; this.error = e instanceof DOMException ? e : new DOMException(String(e && e.message || e), 'NotReadableError');
                this._emit('error', 0); this._emit('loadend', 0);
                return;
            }
            this.readyState = 2; this.result = r;
            this._emit('progress', n); this._emit('load', n); this._emit('loadend', n);
        }, 0);
    }
    readAsText(b, enc) { this._read(b, 'text', enc); }
    readAsDataURL(b) { this._read(b, 'url'); }
    readAsArrayBuffer(b) { this._read(b, 'buffer'); }
    readAsBinaryString(b) { this._read(b, 'binary'); }
    abort() {
        if (this.readyState !== 1) return;
        this._gen++; this.readyState = 2; this.result = null;
        this._emit('abort', 0); this._emit('loadend', 0);
    }
}
FileReader.EMPTY = 0; FileReader.LOADING = 1; FileReader.DONE = 2;
defineHandlers(FileReader.prototype, ['loadstart', 'progress', 'load', 'abort', 'error', 'loadend']);
class FileList {
    constructor() { illegal(); }
    get length() { return this._a.length; }
    item(i) { return this._a[i] || null; }
    [Symbol.iterator]() { return this._a[Symbol.iterator](); }
}

// ---------------------------------------------------------------- EventSource (server-sent events)
class EventSource extends EventTarget {
    constructor(url, init) {
        super();
        if (arguments.length === 0) throw new TypeError("Failed to construct 'EventSource': 1 argument required, but only 0 present.");
        const u = parseURL(url);
        if (!u) throw new DOMException("Failed to construct 'EventSource': Cannot parse url '" + url + "'", 'SyntaxError');
        Object.defineProperty(this, 'url', { value: W.resolve(String(url)), enumerable: true });
        this.withCredentials = !!(init && init.withCredentials);
        this.readyState = 0;
        hidden(this, '_retry', 3000); hidden(this, '_last', ''); hidden(this, '_gen', 0);
        setTimeout(() => this._connect(), 0);
    }
    _connect() {
        if (this.readyState === 2) return;
        const gen = ++this._gen;
        this.readyState = 0;
        const headers = { Accept: 'text/event-stream', 'Cache-Control': 'no-cache' };
        if (this._last) headers['Last-Event-ID'] = this._last;
        fetch(this.url, { headers }).then(resp => {
            if (gen !== this._gen || this.readyState === 2) return;
            const ct = resp.headers.get('content-type') || '';
            if (resp.status !== 200 || !/^text\/event-stream/i.test(ct)) { this._fail(true); return; }
            this.readyState = 1;
            dispatch(this, new Event('open'));
            const rd = resp.body.getReader(), dec = new TextDecoder();
            let buf = '', data = [], type = '';
            const line = l => {
                if (l === '') {
                    if (data.length) { const ev = new MessageEvent(type || 'message', { data: data.join('\n'), origin: new URL(this.url).origin }); ev.lastEventId = this._last; dispatch(this, ev); }
                    data = []; type = ''; return;
                }
                if (l[0] === ':') return;
                const i = l.indexOf(':');
                const f = i < 0 ? l : l.slice(0, i);
                let v = i < 0 ? '' : l.slice(i + 1);
                if (v[0] === ' ') v = v.slice(1);
                if (f === 'data') data.push(v); else if (f === 'event') type = v; else if (f === 'id') { if (v.indexOf('\0') < 0) this._last = v; }
                else if (f === 'retry' && /^\d+$/.test(v)) this._retry = +v;
            };
            const pump = () => rd.read().then(({ done, value }) => {
                if (gen !== this._gen || this.readyState === 2) return;
                if (done) { buf += dec.decode(); if (buf) { for (const l of buf.split(/\r\n|\n|\r/)) line(l); } this._fail(false); return; }
                buf += dec.decode(value, { stream: true });
                const parts = buf.split(/\r\n|\n|\r/);
                buf = parts.pop();
                for (const l of parts) line(l);
                pump();
            }, () => { if (gen === this._gen) this._fail(false); });
            pump();
        }, () => { if (gen === this._gen) this._fail(false); });
    }
    _fail(fatal) {
        if (this.readyState === 2) return;
        if (fatal) { this.readyState = 2; dispatch(this, new Event('error')); return; }
        this.readyState = 0;
        dispatch(this, new Event('error'));
        const gen = this._gen;
        setTimeout(() => { if (gen === this._gen) this._connect(); }, this._retry);
    }
    close() { this.readyState = 2; this._gen++; }
}
EventSource.CONNECTING = 0; EventSource.OPEN = 1; EventSource.CLOSED = 2;
defineHandlers(EventSource.prototype, ['open', 'message', 'error']);
// ---------------------------------------------------------------- streams: WritableStream, TransformStream, pipes, text + compression streams
class WritableStreamDefaultWriter {
    constructor(st) {
        if (st._writer) throw new TypeError('This stream has already been locked for exclusive writing by another writer');
        hidden(this, '_st', st);
        st._writer = this;
        hidden(this, 'closed', new Promise((res, rej) => { this._cres = res; this._crej = rej; }));
        this.closed.catch(() => {});
        if (st._state === 'closed') this._cres(); else if (st._state === 'errored') this._crej(st._err);
    }
    get ready() { return this._st && this._st._state === 'errored' ? Promise.reject(this._st._err) : Promise.resolve(); }
    get desiredSize() { const s = this._st; return !s ? null : s._state === 'errored' ? null : s._state === 'closed' ? 0 : s._hwm - s._pending; }
    write(chunk) { return this._st ? this._st._write(chunk) : Promise.reject(new TypeError('This writable stream writer has been released and cannot be used to write to its underlying stream')); }
    close() { return this._st ? this._st._close() : Promise.reject(new TypeError('released')); }
    abort(reason) { return this._st ? this._st._abort(reason) : Promise.reject(new TypeError('released')); }
    releaseLock() { if (this._st) { this._st._writer = null; this._st = null; } }
}
class WritableStream {
    constructor(sink, strategy) {
        sink = sink || {};
        hidden(this, '_sink', sink); hidden(this, '_state', 'writable'); hidden(this, '_err', undefined); hidden(this, '_writer', null);
        hidden(this, '_pending', 0); hidden(this, '_chain', Promise.resolve());
        hidden(this, '_hwm', strategy && strategy.highWaterMark !== undefined ? +strategy.highWaterMark : 1);
        const ac = new AbortController();
        const st = this;
        hidden(this, '_ctl', { signal: ac.signal, error(e) { st._fail(e); } });
        hidden(this, '_ac', ac);
        let started;
        try { started = sink.start ? sink.start(this._ctl) : undefined; } catch (e) { this._fail(e); return; }
        this._chain = Promise.resolve(started).then(() => {}, e => { this._fail(e); });
    }
    get locked() { return !!this._writer; }
    _fail(e) {
        if (this._state !== 'writable') return;
        this._state = 'errored'; this._err = e;
        try { this._ac.abort(e); } catch (_) {}
        if (this._writer) this._writer._crej(e);
    }
    _write(chunk) {
        if (this._state === 'errored') return Promise.reject(this._err);
        if (this._state !== 'writable') return Promise.reject(new TypeError('The stream is closing or closed'));
        this._pending++;
        const p = this._chain.then(() => {
            if (this._state === 'errored') throw this._err;
            return this._sink.write ? this._sink.write(chunk, this._ctl) : undefined;
        });
        this._chain = p.then(() => { this._pending--; }, e => { this._pending--; this._fail(e); });
        return p.then(() => undefined, e => { this._fail(e); throw e; });
    }
    _close() {
        if (this._state === 'errored') return Promise.reject(this._err);
        if (this._state !== 'writable') return Promise.reject(new TypeError('The stream is closing or closed'));
        this._state = 'closing';
        const p = this._chain.then(() => { if (this._state === 'errored') throw this._err; return this._sink.close ? this._sink.close() : undefined; });
        this._chain = p.then(() => { this._state = 'closed'; if (this._writer) this._writer._cres(); }, e => { this._state = 'writable'; this._fail(e); });
        return p.then(() => undefined, e => { throw e; });
    }
    _abort(reason) {
        if (this._state === 'closed' || this._state === 'errored') return Promise.resolve();
        this._fail(reason);
        try { return Promise.resolve(this._sink.abort ? this._sink.abort(reason) : undefined).then(() => undefined); } catch (e) { return Promise.reject(e); }
    }
    getWriter() { return new WritableStreamDefaultWriter(this); }
    abort(reason) { if (this._writer) return Promise.reject(new TypeError('Cannot abort a stream that already has a writer')); return this._abort(reason); }
    close() { if (this._writer) return Promise.reject(new TypeError('Cannot close a stream that already has a writer')); return this._close(); }
}
class TransformStream {
    constructor(tr, wstrat, rstrat) {
        tr = tr || {};
        let rc;
        const self = this;
        const ctl = {
            enqueue(c) { rc.enqueue(c); },
            error(e) { rc.error(e); self.writable._fail(e); },
            terminate() { try { rc.close(); } catch (_) {} self.writable._fail(new TypeError('The TransformStream has been terminated')); },
            get desiredSize() { return rc.desiredSize; },
        };
        const readable = new ReadableStream({
            start(c) { rc = c; },
            cancel(r) { self.writable._fail(r); },
        }, rstrat || { highWaterMark: 0 });
        const writable = new WritableStream({
            start() { return tr.start ? tr.start(ctl) : undefined; },
            write(chunk) {
                try { return Promise.resolve(tr.transform ? tr.transform(chunk, ctl) : ctl.enqueue(chunk)).catch(e => { rc.error(e); throw e; }); }
                catch (e) { rc.error(e); throw e; }
            },
            close() {
                try { return Promise.resolve(tr.flush ? tr.flush(ctl) : undefined).then(() => { try { rc.close(); } catch (_) {} }, e => { rc.error(e); throw e; }); }
                catch (e) { rc.error(e); throw e; }
            },
            abort(r) { rc.error(r); },
        }, wstrat);
        Object.defineProperty(this, 'readable', { value: readable, enumerable: true });
        Object.defineProperty(this, 'writable', { value: writable, enumerable: true });
    }
}
ReadableStream.prototype.pipeTo = function (dest, opts) {
    opts = opts || {};
    if (this.locked) return Promise.reject(new TypeError('Cannot pipe a locked stream'));
    if (dest.locked) return Promise.reject(new TypeError('Cannot pipe to a locked stream'));
    const r = this.getReader(), w = dest.getWriter();
    let aborted = false;
    const onAbort = () => { aborted = true; const e = opts.signal.reason; if (!opts.preventAbort) w.abort(e).catch(() => {}); if (!opts.preventCancel) r.cancel(e).catch(() => {}); };
    if (opts.signal) { if (opts.signal.aborted) onAbort(); else opts.signal.addEventListener('abort', onAbort, { once: true }); }
    return (async () => {
        try {
            for (;;) {
                if (aborted) throw opts.signal.reason;
                const { done, value } = await r.read();
                if (done) break;
                await w.write(value);
            }
            if (!opts.preventClose) await w.close();
        } catch (e) {
            if (!opts.preventAbort) await w.abort(e).catch(() => {});
            if (!opts.preventCancel) await r.cancel(e).catch(() => {});
            throw e;
        } finally {
            r.releaseLock(); w.releaseLock();
        }
    })();
};
ReadableStream.prototype.pipeThrough = function (pair, opts) {
    this.pipeTo(pair.writable, opts).catch(() => {});
    return pair.readable;
};
class TextEncoderStream extends TransformStream {
    constructor() {
        let lead = '';
        super({
            transform(chunk, c) {
                let s = lead + String(chunk);
                lead = '';
                const last = s.charCodeAt(s.length - 1);
                if (last >= 0xD800 && last <= 0xDBFF) { lead = s[s.length - 1]; s = s.slice(0, -1); }
                if (s) c.enqueue(new TextEncoder().encode(s));
            },
            flush(c) { if (lead) c.enqueue(new TextEncoder().encode('�')); },
        });
    }
    get encoding() { return 'utf-8'; }
}
class TextDecoderStream extends TransformStream {
    constructor(label, opts) {
        const d = new TextDecoder(label, opts);
        super({
            transform(chunk, c) { const s = d.decode(chunk, { stream: true }); if (s) c.enqueue(s); },
            flush(c) { const s = d.decode(); if (s) c.enqueue(s); },
        });
        Object.defineProperty(this, 'encoding', { value: d.encoding, enumerable: true });
        Object.defineProperty(this, 'fatal', { value: d.fatal, enumerable: true });
    }
}
function zipFormat(f) {
    f = String(f);
    const i = ['deflate', 'deflate-raw', 'gzip'].indexOf(f);
    if (i < 0) throw new TypeError("Unsupported compression format: '" + f + "'");
    return i;
}
function zipStream(mode, fmt) {
    const chunks = [];
    let n = 0;
    return new TransformStream({
        transform(chunk) {
            if (!(chunk instanceof ArrayBuffer || ArrayBuffer.isView(chunk))) throw new TypeError('Failed to execute \'write\' on \'WritableStreamDefaultWriter\': chunk is not a BufferSource');
            const u = chunk instanceof ArrayBuffer ? new Uint8Array(chunk) : new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength);
            chunks.push(u.slice()); n += u.length;
        },
        flush(c) {
            const all = new Uint8Array(n);
            let o = 0;
            for (const x of chunks) { all.set(x, o); o += x.length; }
            const r = W.zip(mode, fmt, all);
            if (r === null) throw new TypeError(mode ? 'The compressed data is not valid' : 'Compression failed');
            if (r.byteLength) c.enqueue(new Uint8Array(r));
        },
    });
}
class CompressionStream {
    constructor(format) { const t = zipStream(0, zipFormat(format)); Object.defineProperty(this, 'readable', { value: t.readable, enumerable: true }); Object.defineProperty(this, 'writable', { value: t.writable, enumerable: true }); }
}
class DecompressionStream {
    constructor(format) { const t = zipStream(1, zipFormat(format)); Object.defineProperty(this, 'readable', { value: t.readable, enumerable: true }); Object.defineProperty(this, 'writable', { value: t.writable, enumerable: true }); }
}

// ---------------------------------------------------------------- small interfaces pages feature-test or construct
class MediaQueryListEvent extends Event {
    constructor(t, i) { super(t, i); i = i || {}; this.media = i.media === undefined ? '' : String(i.media); this.matches = !!i.matches; }
}
class DragEvent extends MouseEvent {
    constructor(t, i) { super(t, i); this.dataTransfer = (i && i.dataTransfer) || null; }
}
class Touch {
    constructor(init) {
        init = init || {};
        this.identifier = init.identifier || 0; this.target = init.target || null;
        for (const k of ['clientX', 'clientY', 'screenX', 'screenY', 'pageX', 'pageY', 'radiusX', 'radiusY', 'rotationAngle', 'force']) this[k] = +init[k] || 0;
    }
}
class TouchList {
    constructor() { illegal(); }
}
class PerformanceEntry {
    constructor() { illegal(); }
    toJSON() { return { name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration }; }
}
const PERF_ENTRIES = [];
function perfEntry(proto, o) { const e = Object.create(proto); for (const k of Object.keys(o)) Object.defineProperty(e, k, { value: o[k], enumerable: true }); return e; }
class PerfMark extends PerformanceEntry { }
class PerfMeasure extends PerformanceEntry { }
class PerformanceNavigationTiming extends PerformanceEntry { }
class PerformanceResourceTiming extends PerformanceEntry { }
class PerformancePaintTiming extends PerformanceEntry { }
Object.defineProperty(PerfMark, 'name', { value: 'PerformanceMark' });
Object.defineProperty(PerfMeasure, 'name', { value: 'PerformanceMeasure' });
const PERF_OBS = new Set();
function perfAdd(e) {
    PERF_ENTRIES.push(e);
    for (const o of PERF_OBS) if (o._types.has(e.entryType)) { o._buf.push(e); o._sched(); }
}
function perfMark(name, opts) {
    const t = opts && opts.startTime !== undefined ? +opts.startTime : W.now();
    const e = perfEntry(PerfMark.prototype, { name: String(name), entryType: 'mark', startTime: t, duration: 0, detail: opts && opts.detail !== undefined ? opts.detail : null });
    perfAdd(e);
    return e;
}
// The read-only attributes of the legacy PerformanceTiming interface (User
// Timing's "convert a mark to a timestamp" step 1): a mark name from this list
// resolves through performance.timing, not through the mark buffer.
const PERF_TIMING_NAMES = ['navigationStart', 'unloadEventStart', 'unloadEventEnd', 'redirectStart',
    'redirectEnd', 'fetchStart', 'domainLookupStart', 'domainLookupEnd', 'connectStart',
    'secureConnectionStart', 'connectEnd', 'requestStart', 'responseStart', 'responseEnd',
    'domLoading', 'domInteractive', 'domContentLoadedEventStart', 'domContentLoadedEventEnd',
    'domComplete', 'loadEventStart', 'loadEventEnd'];
function perfNameToTime(name) {
    if (name === 'navigationStart') return 0;
    const timing = performance.timing || {};
    const v = +timing[name] || 0;
    if (!v) throw new DOMException("Failed to execute 'measure' on 'Performance': the mark '" + name + "' has no time.", 'InvalidAccessError');
    return v - (+timing.navigationStart || 0);
}
function perfMeasure(name, a, b) {
    let start = 0, end = W.now(), detail = null;
    const at = x => {
        if (typeof x === 'number') return x;
        const s = String(x);
        if (PERF_TIMING_NAMES.includes(s)) return perfNameToTime(s);   // legacy name: performance.timing
        const m = PERF_ENTRIES.slice().reverse().find(e => e.entryType === 'mark' && e.name === s);
        if (!m) throw new DOMException("Failed to execute 'measure' on 'Performance': The mark '" + x + "' does not exist.", 'SyntaxError');
        return m.startTime;
    };
    if (a && typeof a === 'object') { if (a.start !== undefined) start = at(a.start); if (a.end !== undefined) end = at(a.end); else if (a.duration !== undefined) end = start + a.duration; detail = a.detail !== undefined ? a.detail : null; }
    else { if (a !== undefined) start = at(a); if (b !== undefined) end = at(b); }
    const e = perfEntry(PerfMeasure.prototype, { name: String(name), entryType: 'measure', startTime: start, duration: end - start, detail });
    perfAdd(e);
    return e;
}
// Navigation Timing level 2: relative (ms since timeOrigin) phases. The engine does not
// measure every sub-phase, so the deltas mirror performance.timing (mostly 0 — the same
// class of value a cached load reports); transfer/encoded sizes are 0 ("not exposed",
// which is what the spec says for cross-origin resources without Timing-Allow-Origin).
const navEntry = () => {
    const t = performance.timing || {}, ns = +t.navigationStart || 0, rel = k => (+t[k] || ns) - ns;
    return perfEntry(PerformanceNavigationTiming.prototype, {
        name: W.docURL(), entryType: 'navigation', startTime: 0, duration: W.now(),
        type: 'navigate', redirectCount: 0, initiatorType: 'navigation', nextHopProtocol: 'h2',
        unloadEventStart: rel('unloadEventStart'), unloadEventEnd: rel('unloadEventEnd'),
        domInteractive: rel('domInteractive'), domContentLoadedEventStart: rel('domContentLoadedEventStart'),
        domContentLoadedEventEnd: rel('domContentLoadedEventEnd'), domComplete: rel('domComplete'),
        loadEventStart: rel('loadEventStart'), loadEventEnd: rel('loadEventEnd'),
        redirectStart: 0, redirectEnd: 0, fetchStart: rel('fetchStart'), domainLookupStart: rel('domainLookupStart'),
        domainLookupEnd: rel('domainLookupEnd'), connectStart: rel('connectStart'), secureConnectionStart: 0,
        connectEnd: rel('connectEnd'), requestStart: rel('requestStart'), responseStart: rel('responseStart'),
        responseEnd: rel('responseEnd'), transferSize: 0, encodedBodySize: 0, decodedBodySize: 0,
        serverTiming: []
    });
};
Object.assign(Performance.prototype, {
    mark: perfMark, measure: perfMeasure,
    clearMarks(n) { for (let i = PERF_ENTRIES.length - 1; i >= 0; i--) if (PERF_ENTRIES[i].entryType === 'mark' && (n === undefined || PERF_ENTRIES[i].name === String(n))) PERF_ENTRIES.splice(i, 1); },
    clearMeasures(n) { for (let i = PERF_ENTRIES.length - 1; i >= 0; i--) if (PERF_ENTRIES[i].entryType === 'measure' && (n === undefined || PERF_ENTRIES[i].name === String(n))) PERF_ENTRIES.splice(i, 1); },
    getEntries() { return [navEntry()].concat(PERF_ENTRIES); },
    getEntriesByType(t) { t = String(t); return t === 'navigation' ? [navEntry()] : PERF_ENTRIES.filter(e => e.entryType === t); },
    getEntriesByName(n, t) { n = String(n); return PERF_ENTRIES.filter(e => e.name === n && (t === undefined || e.entryType === t)); },
});
class PerformanceObserver {
    constructor(cb) {
        if (typeof cb !== 'function') throw new TypeError("Failed to construct 'PerformanceObserver': The callback provided as parameter 1 is not a function.");
        hidden(this, '_cb', cb); hidden(this, '_types', new Set()); hidden(this, '_buf', []); hidden(this, '_timer', 0);
    }
    _sched() {
        if (this._timer) return;
        this._timer = setTimeout(() => {
            this._timer = 0;
            const list = this._buf.splice(0);
            if (!list.length) return;
            const pl = { getEntries: () => list.slice(), getEntriesByType: t => list.filter(e => e.entryType === t), getEntriesByName: n => list.filter(e => e.name === n) };
            try { this._cb(pl, this); } catch (e) { report(e, 'PerformanceObserver'); }
        }, 0);
    }
    observe(o) {
        o = o || {};
        const ts = o.entryTypes || (o.type ? [o.type] : []);
        for (const t of ts) if (PerformanceObserver.supportedEntryTypes.includes(t)) this._types.add(t);
        if (!this._types.size) return;
        PERF_OBS.add(this);
        if (o.buffered) for (const e of PERF_ENTRIES) if (this._types.has(e.entryType)) this._buf.push(e);
        if (this._buf.length) this._sched();
    }
    disconnect() { PERF_OBS.delete(this); this._types.clear(); this._buf.length = 0; }
    takeRecords() { return this._buf.splice(0); }
}
PerformanceObserver.supportedEntryTypes = ['mark', 'measure'];
function reportError(e) {
    report(e, 'reportError');
}
{
    const tasks = (fn, ms) => new Promise((res, rej) => setTimeout(() => { try { res(fn()); } catch (e) { rej(e); } }, ms));
    const sched = {
        postTask(fn, opts) {
            opts = opts || {};
            if (typeof fn !== 'function') return Promise.reject(new TypeError('callback is not a function'));
            const p = tasks(fn, Math.max(0, +opts.delay || 0));
            if (opts.signal) return new Promise((res, rej) => { if (opts.signal.aborted) return rej(opts.signal.reason); opts.signal.addEventListener('abort', () => rej(opts.signal.reason), { once: true }); p.then(res, rej); });
            return p;
        },
        yield() { return tasks(() => undefined, 0); },
    };
    Object.defineProperty(G, 'scheduler', { value: sched, writable: true, configurable: true });
}
const INTERNALS = new WeakMap();
class ElementInternals {
    constructor(el) { illegal(); }
}
function makeInternals(el) {
    let i = INTERNALS.get(el);
    if (i) return i;
    i = Object.create(ElementInternals.prototype);
    hidden(i, '_el', el); hidden(i, '_valid', { flags: {}, msg: '' });
    hidden(i, '_states', new Set());
    INTERNALS.set(el, i);
    return i;
}
Object.defineProperties(ElementInternals.prototype, {
    form: { get() { return this._el.closest ? this._el.closest('form') : null; }, configurable: true },
    shadowRoot: { get() { return this._el.shadowRoot || null; }, configurable: true },
    labels: { get() { return []; }, configurable: true },
    states: { get() { return this._states; }, configurable: true },
    willValidate: { get() { return true; }, configurable: true },
    validity: { get() { return Object.assign({ valid: !this._valid.msg }, this._valid.flags); }, configurable: true },
    validationMessage: { get() { return this._valid.msg; }, configurable: true },
});
Object.assign(ElementInternals.prototype, {
    setFormValue() {}, setValidity(flags, msg) { this._valid = { flags: flags || {}, msg: msg || '' }; },
    checkValidity() { return !this._valid.msg; }, reportValidity() { return !this._valid.msg; },
});
Object.defineProperty(HTMLElement.prototype, 'attachInternals', { value() { return makeInternals(this); }, writable: true, configurable: true });
for (const aria of ['role', 'ariaLabel', 'ariaChecked', 'ariaDisabled', 'ariaExpanded', 'ariaHidden', 'ariaPressed', 'ariaSelected', 'ariaValueNow', 'ariaValueText', 'ariaLive', 'ariaBusy'])
    Object.defineProperty(ElementInternals.prototype, aria, { get() { return this['_' + aria] === undefined ? null : this['_' + aria]; }, set(v) { hidden(this, '_' + aria, v); }, configurable: true, enumerable: true });
class VTTCue extends EventTarget {
    constructor(start, end, text) {
        super();
        this.startTime = +start; this.endTime = +end; this.text = String(text); this.id = ''; this.pauseOnExit = false;
        this.vertical = ''; this.snapToLines = true; this.line = 'auto'; this.lineAlign = 'start'; this.position = 'auto'; this.positionAlign = 'auto'; this.size = 100; this.align = 'center'; this.region = null; this.track = null;
    }
    getCueAsHTML() { const f = document.createDocumentFragment(); f.appendChild(document.createTextNode(this.text)); return f; }
}
class TextTrackCue extends VTTCue { }
class TextTrack extends EventTarget {
    constructor() { illegal(); }
}
const navMediaSession = Object.assign({ metadata: null, playbackState: 'none' }, {
    setActionHandler() {}, setPositionState() {}, setCameraActive() {}, setMicrophoneActive() {},
});
class MediaMetadata { constructor(init) { init = init || {}; this.title = init.title || ''; this.artist = init.artist || ''; this.album = init.album || ''; this.artwork = init.artwork || []; } }
class Notification extends EventTarget {
    constructor(title) { super(); this.title = String(title); }
    close() {}
    static get permission() { return 'denied'; }
    static requestPermission(cb) { const p = Promise.resolve('denied'); if (typeof cb === 'function') p.then(cb); return p; }
}
class Credential { constructor() { illegal(); } }
class CredentialsContainer {
    constructor() { illegal(); }
    get() { return Promise.reject(new DOMException('The credential manager is not available.', 'NotSupportedError')); }
    create() { return Promise.reject(new DOMException('The credential manager is not available.', 'NotSupportedError')); }
    store() { return Promise.resolve(); }
    preventSilentAccess() { return Promise.resolve(); }
}
{
    const cc = Object.create(CredentialsContainer.prototype);
    idlGet(Navigator.prototype, 'credentials', () => cc);
    idlGet(Navigator.prototype, 'mediaSession', () => navMediaSession);
}
// exposed on the global object next to the others
for (const C of [MessagePort, FileReader, FileList, EventSource, WritableStream, WritableStreamDefaultWriter, TransformStream, TextEncoderStream,
    TextDecoderStream, CompressionStream, DecompressionStream, MediaQueryListEvent, DragEvent, Touch, TouchList, PerformanceEntry,
    PerformanceNavigationTiming, PerformanceResourceTiming, PerformancePaintTiming, ElementInternals, VTTCue, TextTrackCue, TextTrack, MediaMetadata,
    Notification, Credential, CredentialsContainer])
    Object.defineProperty(G, C.name, { value: C, writable: true, configurable: true, enumerable: false });
Object.defineProperty(G, 'PerformanceMark', { value: PerfMark, writable: true, configurable: true, enumerable: false });
Object.defineProperty(G, 'PerformanceMeasure', { value: PerfMeasure, writable: true, configurable: true, enumerable: false });
Object.defineProperty(G, 'reportError', { value: reportError, writable: true, configurable: true, enumerable: false });
const console = {};
for (const [name, lvl] of [['log', 1], ['info', 1], ['debug', 0], ['warn', 2], ['error', 3], ['trace', 0]])
    console[name] = (...a) => W.log(lvl, a.map(fmt).join(' '));
console.assert = (c, ...a) => { if (!c) W.log(3, 'Assertion failed: ' + a.map(fmt).join(' ')); };
console.dir = console.dirxml = console.table = console.log;
for (const n of ['group', 'groupCollapsed', 'groupEnd', 'time', 'timeEnd', 'timeLog', 'count', 'countReset', 'clear', 'profile', 'profileEnd', 'timeStamp'])
    console[n] = () => {};
function fmt(v) {
    if (typeof v === 'string') return v;
    if (v instanceof Error) return String(v);
    if (v instanceof Node) return '<' + v.nodeName.toLowerCase() + '>';
    if (typeof v === 'object' && v !== null) { try { const s = JSON.stringify(v); return s && s.length > 300 ? s.slice(0, 300) + '...' : s; } catch (e) { return Object.prototype.toString.call(v); } }
    return String(v);
}
// ---------------------------------------------------------------- crypto.subtle (natives in wjs_crypto.c)
const HASHES = { 'SHA-1': 0, 'SHA-256': 1, 'SHA-384': 2, 'SHA-512': 3 };
const HASH_BITS = { 'SHA-1': 160, 'SHA-256': 256, 'SHA-384': 384, 'SHA-512': 512 };
const subtleBytes = d => {
    if (d instanceof ArrayBuffer) return new Uint8Array(d);
    if (ArrayBuffer.isView(d)) return new Uint8Array(d.buffer, d.byteOffset, d.byteLength);
    throw new TypeError("Failed to execute on 'SubtleCrypto': parameter is not of type '(ArrayBuffer or ArrayBufferView)'.");
};
const toAB = u8 => u8.buffer.byteLength === u8.length && u8.byteOffset === 0 ? u8.buffer : u8.slice().buffer;
const b64uEnc = u8 => btoa(bytesToBinary(u8)).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
const b64uDec = s => { s = String(s).replace(/-/g, '+').replace(/_/g, '/'); while (s.length % 4) s += '='; const b = atob(s), o = new Uint8Array(b.length); for (let i = 0; i < b.length; i++) o[i] = b.charCodeAt(i); return o; };
function normAlg(a) {
    if (typeof a === 'string') a = { name: a };
    else if (a === null || typeof a !== 'object') throw new TypeError("Algorithm: Unrecognized name");
    const names = ['SHA-1', 'SHA-256', 'SHA-384', 'SHA-512', 'HMAC', 'AES-CBC', 'AES-CTR', 'AES-GCM', 'PBKDF2', 'HKDF', 'ECDSA', 'ECDH', 'RSA-OAEP', 'RSASSA-PKCS1-V1_5', 'RSA-PSS', 'ED25519', 'X25519', 'AES-KW'];
    const n = names.find(x => x.toLowerCase() === String(a.name).toLowerCase());
    if (!n) throw new DOMException('Unrecognized algorithm name', 'NotSupportedError');
    return Object.assign({}, a, { name: n });
}
function hashName(h) {
    const n = normAlg(h).name;
    if (!(n in HASHES)) throw new DOMException('Unrecognized hash algorithm', 'NotSupportedError');
    return n;
}
const KEY_TOKEN = {};
class CryptoKey {
    constructor(tok, type, extractable, algorithm, usages, raw) {
        if (tok !== KEY_TOKEN) illegal();
        Object.defineProperty(this, 'type', { value: type, enumerable: true });
        Object.defineProperty(this, 'extractable', { value: extractable, enumerable: true });
        Object.defineProperty(this, 'algorithm', { value: algorithm, enumerable: true });
        Object.defineProperty(this, 'usages', { value: usages, enumerable: true });
        hidden(this, '_raw', raw);
    }
}
Object.defineProperty(CryptoKey.prototype, Symbol.toStringTag, { value: 'CryptoKey', configurable: true });
const mkKey = (type, ext, alg, usages, raw) => new CryptoKey(KEY_TOKEN, type, ext, alg, usages, raw);
const need = (key, usage, alg) => {
    if (!(key instanceof CryptoKey)) throw new TypeError("parameter 2 is not of type 'CryptoKey'.");
    if (alg && key.algorithm.name !== alg) throw new DOMException('key.algorithm does not match that of operation', 'InvalidAccessError');
    if (!key.usages.includes(usage)) throw new DOMException('key.usages does not permit this operation', 'InvalidAccessError');
};
const checkUsages = (usages, allowed, what) => {
    const u = Array.from(usages || []);
    for (const x of u) if (!allowed.includes(x)) throw new DOMException("Unsupported key usage for " + what + " key", 'SyntaxError');
    return Array.from(new Set(u));
};
const AES_USAGES = ['encrypt', 'decrypt', 'wrapKey', 'unwrapKey'], HMAC_USAGES = ['sign', 'verify'], KDF_USAGES = ['deriveKey', 'deriveBits'];
const op = (fn) => new Promise((res, rej) => { try { res(fn()); } catch (e) { rej(e); } });
const opErr = () => new DOMException('The operation failed for an operation-specific reason', 'OperationError');
function aesCall(dec, alg, key, data) {
    const k = key._raw, d = subtleBytes(data), mode = { 'AES-CBC': 0, 'AES-CTR': 1, 'AES-GCM': 2 }[alg.name];
    let iv, aad, tl = 16, cbits = 64;
    if (mode === 1) {
        iv = subtleBytes(alg.counter); cbits = alg.length;
        if (iv.length !== 16) throw new DOMException('Counter must be 16 bytes', 'OperationError');
        if (!(cbits >= 1 && cbits <= 128)) throw new DOMException('Counter length must be between 1 and 128', 'OperationError');
    } else if (mode === 0) {
        iv = subtleBytes(alg.iv);
        if (iv.length !== 16) throw new DOMException('The iv must be 16 bytes', 'OperationError');
    } else {
        iv = subtleBytes(alg.iv); aad = alg.additionalData === undefined ? undefined : subtleBytes(alg.additionalData);
        if (alg.tagLength !== undefined) { if (![32, 64, 96, 104, 112, 120, 128].includes(alg.tagLength)) throw new DOMException('Invalid tagLength', 'OperationError'); tl = alg.tagLength / 8; }
    }
    const r = W.cryptoAes(dec ? 1 : 0, mode, k, iv, d, aad, tl, cbits);
    if (r === null) throw opErr();
    return r;
}
function hkdf(hash, ikm, salt, info, bytes) {
    const h = HASHES[hash], hl = HASH_BITS[hash] / 8;
    if (bytes > 255 * hl) throw opErr();
    const prk = new Uint8Array(W.cryptoHmac(h, salt.length ? salt : new Uint8Array(hl), ikm));
    const out = new Uint8Array(Math.ceil(bytes / hl) * hl);
    let t = new Uint8Array(0);
    for (let i = 1; i * hl <= out.length; i++) {
        const m = new Uint8Array(t.length + info.length + 1);
        m.set(t); m.set(info, t.length); m[m.length - 1] = i;
        t = new Uint8Array(W.cryptoHmac(h, prk, m));
        out.set(t, (i - 1) * hl);
    }
    return out.slice(0, bytes).buffer;
}
function deriveBits(alg0, key, length) {
    const alg = normAlg(alg0);
    if (!(key instanceof CryptoKey)) throw new TypeError("parameter 2 is not of type 'CryptoKey'.");
    if (alg.name !== key.algorithm.name) throw new DOMException('key.algorithm does not match that of operation', 'InvalidAccessError');
    if (alg.name === 'PBKDF2') {
        const hn = hashName(alg.hash);
        if (!(alg.iterations >= 1)) throw new DOMException('iterations must be at least 1', 'OperationError');
        if (length === null || length === undefined || length % 8) throw new DOMException('length must be a multiple of 8', 'OperationError');
        const r = W.cryptoPbkdf2(HASHES[hn], key._raw, subtleBytes(alg.salt), alg.iterations, length / 8);
        if (r === null) throw opErr();
        return r;
    }
    if (alg.name === 'HKDF') {
        const hn = hashName(alg.hash);
        if (length === null || length === undefined || length % 8) throw new DOMException('length must be a multiple of 8', 'OperationError');
        return hkdf(hn, key._raw, subtleBytes(alg.salt), subtleBytes(alg.info), length / 8);
    }
    throw new DOMException('Unsupported derive algorithm', 'NotSupportedError');
}
class SubtleCrypto {
    constructor() { illegal(); }
    digest(alg, data) {
        return op(() => {
            const n = hashName(alg);
            const r = W.cryptoDigest(HASHES[n], subtleBytes(data));
            if (r === null) throw opErr();
            return r;
        });
    }
    importKey(format, keyData, algorithm, extractable, usages) {
        return op(() => {
            const alg = normAlg(algorithm);
            format = String(format);
            let raw, ualg;
            if (format === 'raw') raw = subtleBytes(keyData).slice();
            else if (format === 'jwk') {
                if (keyData === null || typeof keyData !== 'object') throw new TypeError('JWK must be an object');
                if (keyData.kty !== 'oct') throw new DOMException('Only symmetric (oct) JWK keys are supported', 'NotSupportedError');
                if (typeof keyData.k !== 'string') throw new DOMException('JWK missing k', 'DataError');
                raw = b64uDec(keyData.k);
                if (keyData.ext === false && extractable) throw new DOMException('JWK ext is false', 'DataError');
            } else throw new DOMException("Unsupported key format '" + format + "'", 'NotSupportedError');
            const u = Array.from(usages || []);
            if (alg.name.startsWith('AES-') && alg.name !== 'AES-KW') {
                if (![16, 24, 32].includes(raw.length)) throw new DOMException('Invalid AES key length', 'DataError');
                ualg = { name: alg.name, length: raw.length * 8 };
                return mkKey('secret', !!extractable, ualg, checkUsages(u, AES_USAGES, alg.name), raw);
            }
            if (alg.name === 'HMAC') {
                const hn = hashName(alg.hash);
                if (!raw.length) throw new DOMException('Zero-length key is not supported', 'DataError');
                return mkKey('secret', !!extractable, { name: 'HMAC', hash: { name: hn }, length: alg.length || raw.length * 8 }, checkUsages(u, HMAC_USAGES, 'HMAC'), raw);
            }
            if (alg.name === 'PBKDF2' || alg.name === 'HKDF') {
                if (format !== 'raw') throw new SyntaxError('Key format must be raw');
                if (extractable) throw new SyntaxError('KDF keys must not be extractable');
                return mkKey('secret', false, { name: alg.name }, checkUsages(u, KDF_USAGES, alg.name), raw);
            }
            throw new DOMException("Unsupported algorithm '" + alg.name + "' for importKey", 'NotSupportedError');
        });
    }
    exportKey(format, key) {
        return op(() => {
            if (!(key instanceof CryptoKey)) throw new TypeError("parameter 2 is not of type 'CryptoKey'.");
            if (!key.extractable) throw new DOMException('key is not extractable', 'InvalidAccessError');
            format = String(format);
            if (format === 'raw') return toAB(key._raw.slice());
            if (format === 'jwk') {
                const a = key.algorithm, o = { kty: 'oct', k: b64uEnc(key._raw), ext: true, key_ops: key.usages.slice() };
                o.alg = a.name === 'HMAC' ? 'HS' + a.hash.name.slice(4) : ({ 'AES-CBC': 'A', 'AES-CTR': 'A', 'AES-GCM': 'A' }[a.name] || '') + a.length + ({ 'AES-CBC': 'CBC', 'AES-CTR': 'CTR', 'AES-GCM': 'GCM' }[a.name] || '');
                return o;
            }
            throw new DOMException("Unsupported key format '" + format + "'", 'NotSupportedError');
        });
    }
    generateKey(algorithm, extractable, usages) {
        return op(() => {
            const alg = normAlg(algorithm), u = Array.from(usages || []);
            if (alg.name === 'AES-CBC' || alg.name === 'AES-CTR' || alg.name === 'AES-GCM') {
                if (![128, 192, 256].includes(alg.length)) throw new DOMException('Invalid AES key length', 'OperationError');
                const raw = new Uint8Array(alg.length / 8); W.random(raw);
                return mkKey('secret', !!extractable, { name: alg.name, length: alg.length }, checkUsages(u, AES_USAGES, alg.name), raw);
            }
            if (alg.name === 'HMAC') {
                const hn = hashName(alg.hash), bits = alg.length || (hn === 'SHA-384' || hn === 'SHA-512' ? 1024 : 512);
                const raw = new Uint8Array(Math.ceil(bits / 8)); W.random(raw);
                return mkKey('secret', !!extractable, { name: 'HMAC', hash: { name: hn }, length: bits }, checkUsages(u, HMAC_USAGES, 'HMAC'), raw);
            }
            throw new DOMException("Unsupported algorithm '" + alg.name + "' for generateKey", 'NotSupportedError');
        });
    }
    encrypt(algorithm, key, data) { return op(() => { const alg = normAlg(algorithm); need(key, 'encrypt', alg.name); return aesCall(false, alg, key, data); }); }
    decrypt(algorithm, key, data) { return op(() => { const alg = normAlg(algorithm); need(key, 'decrypt', alg.name); return aesCall(true, alg, key, data); }); }
    sign(algorithm, key, data) {
        return op(() => {
            const alg = normAlg(algorithm);
            need(key, 'sign', alg.name);
            if (alg.name !== 'HMAC') throw new DOMException('Unsupported sign algorithm', 'NotSupportedError');
            const r = W.cryptoHmac(HASHES[key.algorithm.hash.name], key._raw, subtleBytes(data));
            if (r === null) throw opErr();
            return r;
        });
    }
    verify(algorithm, key, signature, data) {
        return op(() => {
            const alg = normAlg(algorithm);
            need(key, 'verify', alg.name);
            if (alg.name !== 'HMAC') throw new DOMException('Unsupported verify algorithm', 'NotSupportedError');
            const mac = new Uint8Array(W.cryptoHmac(HASHES[key.algorithm.hash.name], key._raw, subtleBytes(data))), sig = subtleBytes(signature);
            let diff = mac.length ^ sig.length;
            for (let i = 0; i < mac.length; i++) diff |= mac[i] ^ (sig[i] || 0);
            return diff === 0;
        });
    }
    deriveBits(algorithm, key, length) { return op(() => { need(key, 'deriveBits'); return deriveBits(algorithm, key, length); }); }
    deriveKey(algorithm, baseKey, derivedKeyType, extractable, usages) {
        return op(() => {
            const dt = normAlg(derivedKeyType);
            let bits;
            if (dt.name.startsWith('AES-')) bits = dt.length;
            else if (dt.name === 'HMAC') bits = dt.length || 512;
            else throw new DOMException('Unsupported derived key type', 'NotSupportedError');
            need(baseKey, 'deriveKey');
            const raw = new Uint8Array(deriveBits(algorithm, baseKey, bits));
            const u = Array.from(usages || []);
            if (dt.name === 'HMAC') return mkKey('secret', !!extractable, { name: 'HMAC', hash: { name: hashName(dt.hash) }, length: bits }, checkUsages(u, HMAC_USAGES, 'HMAC'), raw);
            if (![128, 192, 256].includes(bits)) throw new DOMException('Invalid AES key length', 'OperationError');
            return mkKey('secret', !!extractable, { name: dt.name, length: bits }, checkUsages(u, AES_USAGES, dt.name), raw);
        });
    }
    wrapKey() { return Promise.reject(new DOMException('wrapKey is not supported', 'NotSupportedError')); }
    unwrapKey() { return Promise.reject(new DOMException('unwrapKey is not supported', 'NotSupportedError')); }
}
const crypto = {
    getRandomValues(a) { if (!ArrayBuffer.isView(a)) throw new TypeError('getRandomValues: not a typed array'); W.random(new Uint8Array(a.buffer, a.byteOffset, a.byteLength)); return a; },
    randomUUID() {
        const b = new Uint8Array(16); W.random(b);
        b[6] = (b[6] & 15) | 64; b[8] = (b[8] & 63) | 128;
        const h = Array.from(b, x => (x + 256).toString(16).slice(1)).join('');
        return h.slice(0, 8) + '-' + h.slice(8, 12) + '-' + h.slice(12, 16) + '-' + h.slice(16, 20) + '-' + h.slice(20);
    },
    subtle: Object.create(SubtleCrypto.prototype)
};
Object.defineProperty(G, 'SubtleCrypto', { value: SubtleCrypto, writable: true, configurable: true });
Object.defineProperty(G, 'CryptoKey', { value: CryptoKey, writable: true, configurable: true });
class MediaQueryList extends EventTarget {
    constructor(q) { super(); this.media = q; this.onchange = null; }
    get matches() { return W.mq(this.media); }
    addListener(cb) { this.addEventListener('change', cb); }
    removeListener(cb) { this.removeEventListener('change', cb); }
}
function matchMedia(q) { return new MediaQueryList(String(q)); }
// ---- CSSStyleDeclaration surface tables (generated from a real Chrome; see
//      build-host/night/chrome_cssprops.txt + chrome_cs_keys_*.json): the indexed
//      supported-property names in Chrome's order, each property's computed
//      initial value, and the own enumerable key lists Chrome exposes on
//      computed and inline declarations. CS tables are data, like the CLDR pool.
const CS_IDX = [
"accent-color",
"align-content",
"align-items",
"align-self",
"alignment-baseline",
"anchor-name",
"anchor-scope",
"animation-composition",
"animation-delay",
"animation-direction",
"animation-duration",
"animation-fill-mode",
"animation-iteration-count",
"animation-name",
"animation-play-state",
"animation-range-end",
"animation-range-start",
"animation-timeline",
"animation-timing-function",
"animation-trigger",
"app-region",
"appearance",
"aspect-ratio",
"backdrop-filter",
"backface-visibility",
"background-attachment",
"background-blend-mode",
"background-clip",
"background-color",
"background-image",
"background-origin",
"background-position",
"background-repeat",
"background-size",
"baseline-shift",
"baseline-source",
"block-size",
"border-block-end-color",
"border-block-end-style",
"border-block-end-width",
"border-block-start-color",
"border-block-start-style",
"border-block-start-width",
"border-bottom-color",
"border-bottom-left-radius",
"border-bottom-right-radius",
"border-bottom-style",
"border-bottom-width",
"border-collapse",
"border-end-end-radius",
"border-end-start-radius",
"border-image-outset",
"border-image-repeat",
"border-image-slice",
"border-image-source",
"border-image-width",
"border-inline-end-color",
"border-inline-end-style",
"border-inline-end-width",
"border-inline-start-color",
"border-inline-start-style",
"border-inline-start-width",
"border-left-color",
"border-left-style",
"border-left-width",
"border-right-color",
"border-right-style",
"border-right-width",
"border-shape",
"border-start-end-radius",
"border-start-start-radius",
"border-top-color",
"border-top-left-radius",
"border-top-right-radius",
"border-top-style",
"border-top-width",
"bottom",
"box-decoration-break",
"box-shadow",
"box-sizing",
"break-after",
"break-before",
"break-inside",
"buffered-rendering",
"caption-side",
"caret-animation",
"caret-color",
"caret-shape",
"clear",
"clip",
"clip-path",
"clip-rule",
"color",
"color-interpolation",
"color-interpolation-filters",
"color-rendering",
"color-scheme",
"column-count",
"column-fill",
"column-gap",
"column-height",
"column-rule-break",
"column-rule-color",
"column-rule-inset-cap-end",
"column-rule-inset-cap-start",
"column-rule-inset-junction-end",
"column-rule-inset-junction-start",
"column-rule-style",
"column-rule-visibility-items",
"column-rule-width",
"column-span",
"column-width",
"column-wrap",
"contain",
"contain-intrinsic-block-size",
"contain-intrinsic-height",
"contain-intrinsic-inline-size",
"contain-intrinsic-size",
"contain-intrinsic-width",
"container-name",
"container-type",
"content",
"content-visibility",
"corner-bottom-left-shape",
"corner-bottom-right-shape",
"corner-end-end-shape",
"corner-end-start-shape",
"corner-start-end-shape",
"corner-start-start-shape",
"corner-top-left-shape",
"corner-top-right-shape",
"counter-increment",
"counter-reset",
"counter-set",
"cursor",
"cx",
"cy",
"d",
"direction",
"display",
"dominant-baseline",
"dynamic-range-limit",
"empty-cells",
"field-sizing",
"fill",
"fill-opacity",
"fill-rule",
"filter",
"flex-basis",
"flex-direction",
"flex-grow",
"flex-line-count",
"flex-shrink",
"flex-wrap",
"float",
"flood-color",
"flood-opacity",
"font-family",
"font-feature-settings",
"font-kerning",
"font-language-override",
"font-optical-sizing",
"font-palette",
"font-size",
"font-size-adjust",
"font-stretch",
"font-style",
"font-synthesis-small-caps",
"font-synthesis-style",
"font-synthesis-weight",
"font-variant",
"font-variant-alternates",
"font-variant-caps",
"font-variant-east-asian",
"font-variant-emoji",
"font-variant-ligatures",
"font-variant-numeric",
"font-variant-position",
"font-variation-settings",
"font-weight",
"forced-color-adjust",
"grid-auto-columns",
"grid-auto-flow",
"grid-auto-rows",
"grid-column-end",
"grid-column-start",
"grid-row-end",
"grid-row-start",
"grid-template-areas",
"grid-template-columns",
"grid-template-rows",
"height",
"hyphenate-character",
"hyphenate-limit-chars",
"hyphens",
"image-orientation",
"image-rendering",
"initial-letter",
"inline-size",
"inset-block-end",
"inset-block-start",
"inset-inline-end",
"inset-inline-start",
"interactivity",
"interest-delay-end",
"interest-delay-start",
"interpolate-size",
"isolation",
"justify-content",
"justify-items",
"justify-self",
"left",
"letter-spacing",
"lighting-color",
"line-break",
"line-height",
"list-style-image",
"list-style-position",
"list-style-type",
"margin-block-end",
"margin-block-start",
"margin-bottom",
"margin-inline-end",
"margin-inline-start",
"margin-left",
"margin-right",
"margin-top",
"marker-end",
"marker-mid",
"marker-start",
"mask-clip",
"mask-composite",
"mask-image",
"mask-mode",
"mask-origin",
"mask-position",
"mask-repeat",
"mask-size",
"mask-type",
"math-depth",
"math-shift",
"math-style",
"max-block-size",
"max-height",
"max-inline-size",
"max-width",
"min-block-size",
"min-height",
"min-inline-size",
"min-width",
"mix-blend-mode",
"object-fit",
"object-position",
"object-view-box",
"offset-anchor",
"offset-distance",
"offset-path",
"offset-position",
"offset-rotate",
"opacity",
"order",
"orphans",
"outline-color",
"outline-offset",
"outline-style",
"outline-width",
"overflow-anchor",
"overflow-block",
"overflow-clip-margin",
"overflow-inline",
"overflow-wrap",
"overflow-x",
"overflow-y",
"overlay",
"overscroll-behavior-block",
"overscroll-behavior-inline",
"overscroll-behavior-x",
"overscroll-behavior-y",
"padding-block-end",
"padding-block-start",
"padding-bottom",
"padding-inline-end",
"padding-inline-start",
"padding-left",
"padding-right",
"padding-top",
"paint-order",
"perspective",
"perspective-origin",
"pointer-events",
"position",
"position-anchor",
"position-area",
"position-try-fallbacks",
"position-try-order",
"position-visibility",
"print-color-adjust",
"quotes",
"r",
"reading-flow",
"reading-order",
"resize",
"right",
"rotate",
"row-gap",
"row-rule-break",
"row-rule-color",
"row-rule-inset-cap-end",
"row-rule-inset-cap-start",
"row-rule-inset-junction-end",
"row-rule-inset-junction-start",
"row-rule-style",
"row-rule-visibility-items",
"row-rule-width",
"ruby-align",
"ruby-overhang",
"ruby-position",
"rule-overlap",
"rx",
"ry",
"scale",
"scroll-behavior",
"scroll-initial-target",
"scroll-margin-block-end",
"scroll-margin-block-start",
"scroll-margin-bottom",
"scroll-margin-inline-end",
"scroll-margin-inline-start",
"scroll-margin-left",
"scroll-margin-right",
"scroll-margin-top",
"scroll-marker-group",
"scroll-padding-block-end",
"scroll-padding-block-start",
"scroll-padding-bottom",
"scroll-padding-inline-end",
"scroll-padding-inline-start",
"scroll-padding-left",
"scroll-padding-right",
"scroll-padding-top",
"scroll-snap-align",
"scroll-snap-stop",
"scroll-snap-type",
"scroll-target-group",
"scroll-timeline-axis",
"scroll-timeline-name",
"scrollbar-color",
"scrollbar-gutter",
"scrollbar-width",
"shape-image-threshold",
"shape-margin",
"shape-outside",
"shape-rendering",
"speak",
"stop-color",
"stop-opacity",
"stroke",
"stroke-dasharray",
"stroke-dashoffset",
"stroke-linecap",
"stroke-linejoin",
"stroke-miterlimit",
"stroke-opacity",
"stroke-width",
"tab-size",
"table-layout",
"text-align",
"text-align-last",
"text-anchor",
"text-autospace",
"text-box-edge",
"text-box-trim",
"text-combine-upright",
"text-decoration",
"text-decoration-color",
"text-decoration-line",
"text-decoration-skip-ink",
"text-decoration-style",
"text-decoration-thickness",
"text-emphasis-color",
"text-emphasis-position",
"text-emphasis-style",
"text-fit",
"text-indent",
"text-justify",
"text-orientation",
"text-overflow",
"text-rendering",
"text-shadow",
"text-size-adjust",
"text-spacing-trim",
"text-transform",
"text-underline-offset",
"text-underline-position",
"text-wrap-mode",
"text-wrap-style",
"timeline-scope",
"timeline-trigger-activation-range-end",
"timeline-trigger-activation-range-start",
"timeline-trigger-active-range-end",
"timeline-trigger-active-range-start",
"timeline-trigger-name",
"timeline-trigger-source",
"top",
"touch-action",
"transform",
"transform-box",
"transform-origin",
"transform-style",
"transition-behavior",
"transition-delay",
"transition-duration",
"transition-property",
"transition-timing-function",
"translate",
"trigger-scope",
"unicode-bidi",
"user-select",
"vector-effect",
"vertical-align",
"view-timeline-axis",
"view-timeline-inset",
"view-timeline-name",
"view-transition-class",
"view-transition-group",
"view-transition-name",
"view-transition-scope",
"visibility",
"white-space-collapse",
"widows",
"width",
"will-change",
"window-drag",
"word-break",
"word-spacing",
"writing-mode",
"x",
"y",
"z-index",
"zoom",
"-electron-corner-smoothing",
"-webkit-border-horizontal-spacing",
"-webkit-border-image",
"-webkit-border-vertical-spacing",
"-webkit-box-align",
"-webkit-box-decoration-break",
"-webkit-box-direction",
"-webkit-box-flex",
"-webkit-box-ordinal-group",
"-webkit-box-orient",
"-webkit-box-pack",
"-webkit-box-reflect",
"-webkit-font-smoothing",
"-webkit-line-break",
"-webkit-line-clamp",
"-webkit-locale",
"-webkit-mask-box-image",
"-webkit-mask-box-image-outset",
"-webkit-mask-box-image-repeat",
"-webkit-mask-box-image-slice",
"-webkit-mask-box-image-source",
"-webkit-mask-box-image-width",
"-webkit-mask-position-x",
"-webkit-mask-position-y",
"-webkit-rtl-ordering",
"-webkit-ruby-position",
"-webkit-tap-highlight-color",
"-webkit-text-combine",
"-webkit-text-decorations-in-effect",
"-webkit-text-fill-color",
"-webkit-text-orientation",
"-webkit-text-security",
"-webkit-text-stroke-color",
"-webkit-text-stroke-width",
"-webkit-user-drag",
"-webkit-user-modify",
"-webkit-writing-mode"
];
const CS_DEF = [
"auto",
"normal",
"normal",
"auto",
"auto",
"none",
"none",
"replace",
"0s",
"normal",
"0s",
"none",
"1",
"none",
"running",
"normal",
"normal",
"auto",
"ease",
"none",
"none",
"none",
"auto",
"none",
"visible",
"scroll",
"normal",
"border-box",
"rgba(0, 0, 0, 0)",
"none",
"padding-box",
"0% 0%",
"repeat",
"auto",
"0px",
"auto",
"0px",
"rgb(0, 0, 0)",
"none",
"0px",
"rgb(0, 0, 0)",
"none",
"0px",
"rgb(0, 0, 0)",
"0px",
"0px",
"none",
"0px",
"separate",
"0px",
"0px",
"0",
"stretch",
"100%",
"none",
"1",
"rgb(0, 0, 0)",
"none",
"0px",
"rgb(0, 0, 0)",
"none",
"0px",
"rgb(0, 0, 0)",
"none",
"0px",
"rgb(0, 0, 0)",
"none",
"0px",
"none",
"0px",
"0px",
"rgb(0, 0, 0)",
"0px",
"0px",
"none",
"0px",
"auto",
"slice",
"none",
"content-box",
"auto",
"auto",
"auto",
"auto",
"top",
"auto",
"rgb(0, 0, 0)",
"auto",
"none",
"auto",
"none",
"nonzero",
"rgb(0, 0, 0)",
"srgb",
"linearrgb",
"auto",
"normal",
"auto",
"balance",
"normal",
"auto",
"normal",
"rgb(0, 0, 0)",
"0px",
"0px",
"0px",
"0px",
"none",
"normal",
"3px",
"none",
"auto",
"auto",
"none",
"none",
"none",
"none",
"none",
"none",
"none",
"normal",
"normal",
"visible",
"superellipse(1)",
"superellipse(1)",
"superellipse(1)",
"superellipse(1)",
"superellipse(1)",
"superellipse(1)",
"superellipse(1)",
"superellipse(1)",
"none",
"none",
"none",
"auto",
"0px",
"0px",
"none",
"ltr",
"block",
"auto",
"no-limit",
"show",
"fixed",
"rgb(0, 0, 0)",
"1",
"nonzero",
"none",
"auto",
"row",
"0",
"1",
"1",
"nowrap",
"none",
"rgb(0, 0, 0)",
"1",
"\"Times New Roman\"",
"normal",
"auto",
"normal",
"auto",
"normal",
"16px",
"none",
"100%",
"normal",
"auto",
"auto",
"auto",
"normal",
"normal",
"normal",
"normal",
"normal",
"normal",
"normal",
"normal",
"normal",
"400",
"auto",
"auto",
"row",
"auto",
"auto",
"auto",
"auto",
"auto",
"none",
"none",
"none",
"0px",
"auto",
"auto",
"manual",
"from-image",
"auto",
"normal",
"1264px",
"auto",
"auto",
"auto",
"auto",
"auto",
"normal",
"normal",
"numeric-only",
"auto",
"normal",
"normal",
"auto",
"auto",
"normal",
"rgb(255, 255, 255)",
"auto",
"normal",
"none",
"outside",
"disc",
"0px",
"0px",
"0px",
"0px",
"0px",
"0px",
"0px",
"0px",
"none",
"none",
"none",
"border-box",
"add",
"none",
"match-source",
"border-box",
"0% 0%",
"repeat",
"auto",
"luminance",
"0",
"normal",
"normal",
"none",
"none",
"none",
"none",
"0px",
"0px",
"0px",
"0px",
"normal",
"fill",
"50% 50%",
"none",
"auto",
"0px",
"none",
"normal",
"auto 0deg",
"1",
"0",
"2",
"rgb(0, 0, 0)",
"0px",
"none",
"3px",
"auto",
"visible",
"0px",
"visible",
"normal",
"visible",
"visible",
"none",
"auto",
"auto",
"auto",
"auto",
"0px",
"0px",
"0px",
"0px",
"0px",
"0px",
"0px",
"0px",
"normal",
"none",
"632px 0px",
"auto",
"static",
"normal",
"none",
"none",
"normal",
"anchors-visible",
"economy",
"auto",
"0px",
"normal",
"0",
"none",
"auto",
"none",
"normal",
"normal",
"rgb(0, 0, 0)",
"0px",
"0px",
"0px",
"0px",
"none",
"normal",
"3px",
"space-around",
"auto",
"over",
"row-over-column",
"auto",
"auto",
"none",
"auto",
"none",
"0px",
"0px",
"0px",
"0px",
"0px",
"0px",
"0px",
"0px",
"none",
"auto",
"auto",
"auto",
"auto",
"auto",
"auto",
"auto",
"auto",
"none",
"normal",
"none",
"none",
"block",
"none",
"auto",
"auto",
"auto",
"0",
"0px",
"none",
"auto",
"normal",
"rgb(0, 0, 0)",
"1",
"none",
"none",
"0px",
"butt",
"miter",
"4",
"1",
"1px",
"8",
"auto",
"start",
"auto",
"start",
"no-autospace",
"auto",
"none",
"none",
"none",
"rgb(0, 0, 0)",
"none",
"auto",
"solid",
"auto",
"rgb(0, 0, 0)",
"over",
"none",
"none",
"0px",
"auto",
"mixed",
"clip",
"auto",
"none",
"auto",
"normal",
"none",
"auto",
"auto",
"wrap",
"auto",
"none",
"normal",
"normal",
"auto",
"auto",
"none",
"auto",
"auto",
"auto",
"none",
"view-box",
"632px 0px",
"flat",
"normal",
"0s",
"0s",
"all",
"ease",
"none",
"none",
"isolate",
"auto",
"none",
"baseline",
"block",
"auto",
"none",
"none",
"normal",
"none",
"none",
"visible",
"collapse",
"2",
"1264px",
"auto",
"none",
"normal",
"0px",
"horizontal-tb",
"0px",
"0px",
"auto",
"1",
"none",
"0px",
"none",
"0px",
"stretch",
"slice",
"normal",
"0",
"1",
"horizontal",
"start",
"none",
"auto",
"auto",
"none",
"auto",
"none",
"0",
"stretch",
"0 fill",
"none",
"auto",
"0%",
"0%",
"logical",
"before",
"rgba(0, 0, 0, 0.18)",
"none",
"none",
"rgb(0, 0, 0)",
"vertical-right",
"none",
"rgb(0, 0, 0)",
"0px",
"auto",
"read-only",
"horizontal-tb"
];
const CS_OWN_C = [
"0",
"1",
"2",
"3",
"4",
"5",
"6",
"7",
"8",
"9",
"10",
"11",
"12",
"13",
"14",
"15",
"16",
"17",
"18",
"19",
"20",
"21",
"22",
"23",
"24",
"25",
"26",
"27",
"28",
"29",
"30",
"31",
"32",
"33",
"34",
"35",
"36",
"37",
"38",
"39",
"40",
"41",
"42",
"43",
"44",
"45",
"46",
"47",
"48",
"49",
"50",
"51",
"52",
"53",
"54",
"55",
"56",
"57",
"58",
"59",
"60",
"61",
"62",
"63",
"64",
"65",
"66",
"67",
"68",
"69",
"70",
"71",
"72",
"73",
"74",
"75",
"76",
"77",
"78",
"79",
"80",
"81",
"82",
"83",
"84",
"85",
"86",
"87",
"88",
"89",
"90",
"91",
"92",
"93",
"94",
"95",
"96",
"97",
"98",
"99",
"100",
"101",
"102",
"103",
"104",
"105",
"106",
"107",
"108",
"109",
"110",
"111",
"112",
"113",
"114",
"115",
"116",
"117",
"118",
"119",
"120",
"121",
"122",
"123",
"124",
"125",
"126",
"127",
"128",
"129",
"130",
"131",
"132",
"133",
"134",
"135",
"136",
"137",
"138",
"139",
"140",
"141",
"142",
"143",
"144",
"145",
"146",
"147",
"148",
"149",
"150",
"151",
"152",
"153",
"154",
"155",
"156",
"157",
"158",
"159",
"160",
"161",
"162",
"163",
"164",
"165",
"166",
"167",
"168",
"169",
"170",
"171",
"172",
"173",
"174",
"175",
"176",
"177",
"178",
"179",
"180",
"181",
"182",
"183",
"184",
"185",
"186",
"187",
"188",
"189",
"190",
"191",
"192",
"193",
"194",
"195",
"196",
"197",
"198",
"199",
"200",
"201",
"202",
"203",
"204",
"205",
"206",
"207",
"208",
"209",
"210",
"211",
"212",
"213",
"214",
"215",
"216",
"217",
"218",
"219",
"220",
"221",
"222",
"223",
"224",
"225",
"226",
"227",
"228",
"229",
"230",
"231",
"232",
"233",
"234",
"235",
"236",
"237",
"238",
"239",
"240",
"241",
"242",
"243",
"244",
"245",
"246",
"247",
"248",
"249",
"250",
"251",
"252",
"253",
"254",
"255",
"256",
"257",
"258",
"259",
"260",
"261",
"262",
"263",
"264",
"265",
"266",
"267",
"268",
"269",
"270",
"271",
"272",
"273",
"274",
"275",
"276",
"277",
"278",
"279",
"280",
"281",
"282",
"283",
"284",
"285",
"286",
"287",
"288",
"289",
"290",
"291",
"292",
"293",
"294",
"295",
"296",
"297",
"298",
"299",
"300",
"301",
"302",
"303",
"304",
"305",
"306",
"307",
"308",
"309",
"310",
"311",
"312",
"313",
"314",
"315",
"316",
"317",
"318",
"319",
"320",
"321",
"322",
"323",
"324",
"325",
"326",
"327",
"328",
"329",
"330",
"331",
"332",
"333",
"334",
"335",
"336",
"337",
"338",
"339",
"340",
"341",
"342",
"343",
"344",
"345",
"346",
"347",
"348",
"349",
"350",
"351",
"352",
"353",
"354",
"355",
"356",
"357",
"358",
"359",
"360",
"361",
"362",
"363",
"364",
"365",
"366",
"367",
"368",
"369",
"370",
"371",
"372",
"373",
"374",
"375",
"376",
"377",
"378",
"379",
"380",
"381",
"382",
"383",
"384",
"385",
"386",
"387",
"388",
"389",
"390",
"391",
"392",
"393",
"394",
"395",
"396",
"397",
"398",
"399",
"400",
"401",
"402",
"403",
"404",
"405",
"406",
"407",
"408",
"409",
"410",
"411",
"412",
"413",
"414",
"415",
"416",
"417",
"418",
"419",
"420",
"421",
"422",
"423",
"424",
"425",
"426",
"427",
"428",
"429",
"430",
"431",
"432",
"433",
"434",
"435",
"436",
"437",
"438",
"439",
"440",
"441",
"442",
"443",
"444",
"445",
"446",
"447",
"448",
"449",
"450",
"451",
"452",
"453",
"454",
"455",
"456",
"457",
"458",
"459",
"460",
"461",
"462",
"463",
"464",
"465",
"466",
"467",
"468",
"469",
"470",
"471",
"472",
"473",
"474",
"475",
"476",
"accentColor",
"additiveSymbols",
"alignContent",
"alignItems",
"alignSelf",
"alignmentBaseline",
"all",
"anchorName",
"anchorScope",
"animation",
"animationComposition",
"animationDelay",
"animationDirection",
"animationDuration",
"animationFillMode",
"animationIterationCount",
"animationName",
"animationPlayState",
"animationRange",
"animationRangeEnd",
"animationRangeStart",
"animationTimeline",
"animationTimingFunction",
"animationTrigger",
"appRegion",
"appearance",
"ascentOverride",
"aspectRatio",
"backdropFilter",
"backfaceVisibility",
"background",
"backgroundAttachment",
"backgroundBlendMode",
"backgroundClip",
"backgroundColor",
"backgroundImage",
"backgroundOrigin",
"backgroundPosition",
"backgroundPositionX",
"backgroundPositionY",
"backgroundRepeat",
"backgroundSize",
"basePalette",
"baselineShift",
"baselineSource",
"blockSize",
"border",
"borderBlock",
"borderBlockColor",
"borderBlockEnd",
"borderBlockEndColor",
"borderBlockEndStyle",
"borderBlockEndWidth",
"borderBlockStart",
"borderBlockStartColor",
"borderBlockStartStyle",
"borderBlockStartWidth",
"borderBlockStyle",
"borderBlockWidth",
"borderBottom",
"borderBottomColor",
"borderBottomLeftRadius",
"borderBottomRightRadius",
"borderBottomStyle",
"borderBottomWidth",
"borderCollapse",
"borderColor",
"borderEndEndRadius",
"borderEndStartRadius",
"borderImage",
"borderImageOutset",
"borderImageRepeat",
"borderImageSlice",
"borderImageSource",
"borderImageWidth",
"borderInline",
"borderInlineColor",
"borderInlineEnd",
"borderInlineEndColor",
"borderInlineEndStyle",
"borderInlineEndWidth",
"borderInlineStart",
"borderInlineStartColor",
"borderInlineStartStyle",
"borderInlineStartWidth",
"borderInlineStyle",
"borderInlineWidth",
"borderLeft",
"borderLeftColor",
"borderLeftStyle",
"borderLeftWidth",
"borderRadius",
"borderRight",
"borderRightColor",
"borderRightStyle",
"borderRightWidth",
"borderShape",
"borderSpacing",
"borderStartEndRadius",
"borderStartStartRadius",
"borderStyle",
"borderTop",
"borderTopColor",
"borderTopLeftRadius",
"borderTopRightRadius",
"borderTopStyle",
"borderTopWidth",
"borderWidth",
"bottom",
"boxDecorationBreak",
"boxShadow",
"boxSizing",
"breakAfter",
"breakBefore",
"breakInside",
"bufferedRendering",
"captionSide",
"caretAnimation",
"caretColor",
"caretShape",
"clear",
"clip",
"clipPath",
"clipRule",
"color",
"colorInterpolation",
"colorInterpolationFilters",
"colorRendering",
"colorScheme",
"columnCount",
"columnFill",
"columnGap",
"columnHeight",
"columnRule",
"columnRuleBreak",
"columnRuleColor",
"columnRuleInset",
"columnRuleInsetCap",
"columnRuleInsetCapEnd",
"columnRuleInsetCapStart",
"columnRuleInsetEnd",
"columnRuleInsetJunction",
"columnRuleInsetJunctionEnd",
"columnRuleInsetJunctionStart",
"columnRuleInsetStart",
"columnRuleStyle",
"columnRuleVisibilityItems",
"columnRuleWidth",
"columnSpan",
"columnWidth",
"columnWrap",
"columns",
"contain",
"containIntrinsicBlockSize",
"containIntrinsicHeight",
"containIntrinsicInlineSize",
"containIntrinsicSize",
"containIntrinsicWidth",
"container",
"containerName",
"containerType",
"content",
"contentVisibility",
"cornerBlockEndShape",
"cornerBlockStartShape",
"cornerBottomLeftShape",
"cornerBottomRightShape",
"cornerBottomShape",
"cornerEndEndShape",
"cornerEndStartShape",
"cornerInlineEndShape",
"cornerInlineStartShape",
"cornerLeftShape",
"cornerRightShape",
"cornerShape",
"cornerStartEndShape",
"cornerStartStartShape",
"cornerTopLeftShape",
"cornerTopRightShape",
"cornerTopShape",
"counterIncrement",
"counterReset",
"counterSet",
"cursor",
"cx",
"cy",
"d",
"descentOverride",
"direction",
"display",
"dominantBaseline",
"dynamicRangeLimit",
"emptyCells",
"fallback",
"fieldSizing",
"fill",
"fillOpacity",
"fillRule",
"filter",
"flex",
"flexBasis",
"flexDirection",
"flexFlow",
"flexGrow",
"flexLineCount",
"flexShrink",
"flexWrap",
"float",
"floodColor",
"floodOpacity",
"font",
"fontDisplay",
"fontFamily",
"fontFeatureSettings",
"fontKerning",
"fontLanguageOverride",
"fontOpticalSizing",
"fontPalette",
"fontSize",
"fontSizeAdjust",
"fontStretch",
"fontStyle",
"fontSynthesis",
"fontSynthesisSmallCaps",
"fontSynthesisStyle",
"fontSynthesisWeight",
"fontVariant",
"fontVariantAlternates",
"fontVariantCaps",
"fontVariantEastAsian",
"fontVariantEmoji",
"fontVariantLigatures",
"fontVariantNumeric",
"fontVariantPosition",
"fontVariationSettings",
"fontWeight",
"forcedColorAdjust",
"gap",
"grid",
"gridArea",
"gridAutoColumns",
"gridAutoFlow",
"gridAutoRows",
"gridColumn",
"gridColumnEnd",
"gridColumnGap",
"gridColumnStart",
"gridGap",
"gridRow",
"gridRowEnd",
"gridRowGap",
"gridRowStart",
"gridTemplate",
"gridTemplateAreas",
"gridTemplateColumns",
"gridTemplateRows",
"height",
"hyphenateCharacter",
"hyphenateLimitChars",
"hyphens",
"imageOrientation",
"imageRendering",
"inherits",
"initialLetter",
"initialValue",
"inlineSize",
"inset",
"insetBlock",
"insetBlockEnd",
"insetBlockStart",
"insetInline",
"insetInlineEnd",
"insetInlineStart",
"interactivity",
"interestDelay",
"interestDelayEnd",
"interestDelayStart",
"interpolateSize",
"isolation",
"justifyContent",
"justifyItems",
"justifySelf",
"left",
"letterSpacing",
"lightingColor",
"lineBreak",
"lineGapOverride",
"lineHeight",
"listStyle",
"listStyleImage",
"listStylePosition",
"listStyleType",
"margin",
"marginBlock",
"marginBlockEnd",
"marginBlockStart",
"marginBottom",
"marginInline",
"marginInlineEnd",
"marginInlineStart",
"marginLeft",
"marginRight",
"marginTop",
"marker",
"markerEnd",
"markerMid",
"markerStart",
"mask",
"maskClip",
"maskComposite",
"maskImage",
"maskMode",
"maskOrigin",
"maskPosition",
"maskRepeat",
"maskSize",
"maskType",
"mathDepth",
"mathShift",
"mathStyle",
"maxBlockSize",
"maxHeight",
"maxInlineSize",
"maxWidth",
"minBlockSize",
"minHeight",
"minInlineSize",
"minWidth",
"mixBlendMode",
"navigation",
"negative",
"objectFit",
"objectPosition",
"objectViewBox",
"offset",
"offsetAnchor",
"offsetDistance",
"offsetPath",
"offsetPosition",
"offsetRotate",
"opacity",
"order",
"orphans",
"outline",
"outlineColor",
"outlineOffset",
"outlineStyle",
"outlineWidth",
"overflow",
"overflowAnchor",
"overflowBlock",
"overflowClipMargin",
"overflowInline",
"overflowWrap",
"overflowX",
"overflowY",
"overlay",
"overrideColors",
"overscrollBehavior",
"overscrollBehaviorBlock",
"overscrollBehaviorInline",
"overscrollBehaviorX",
"overscrollBehaviorY",
"pad",
"padding",
"paddingBlock",
"paddingBlockEnd",
"paddingBlockStart",
"paddingBottom",
"paddingInline",
"paddingInlineEnd",
"paddingInlineStart",
"paddingLeft",
"paddingRight",
"paddingTop",
"page",
"pageBreakAfter",
"pageBreakBefore",
"pageBreakInside",
"pageMarginSafety",
"pageOrientation",
"paintOrder",
"perspective",
"perspectiveOrigin",
"placeContent",
"placeItems",
"placeSelf",
"pointerEvents",
"position",
"positionAnchor",
"positionArea",
"positionTry",
"positionTryFallbacks",
"positionTryOrder",
"positionVisibility",
"prefix",
"printColorAdjust",
"quotes",
"r",
"range",
"readingFlow",
"readingOrder",
"resize",
"result",
"right",
"rotate",
"rowGap",
"rowRule",
"rowRuleBreak",
"rowRuleColor",
"rowRuleInset",
"rowRuleInsetCap",
"rowRuleInsetCapEnd",
"rowRuleInsetCapStart",
"rowRuleInsetEnd",
"rowRuleInsetJunction",
"rowRuleInsetJunctionEnd",
"rowRuleInsetJunctionStart",
"rowRuleInsetStart",
"rowRuleStyle",
"rowRuleVisibilityItems",
"rowRuleWidth",
"rubyAlign",
"rubyOverhang",
"rubyPosition",
"rule",
"ruleBreak",
"ruleColor",
"ruleInset",
"ruleInsetCap",
"ruleInsetEnd",
"ruleInsetJunction",
"ruleInsetStart",
"ruleOverlap",
"ruleStyle",
"ruleVisibilityItems",
"ruleWidth",
"rx",
"ry",
"scale",
"scrollBehavior",
"scrollInitialTarget",
"scrollMargin",
"scrollMarginBlock",
"scrollMarginBlockEnd",
"scrollMarginBlockStart",
"scrollMarginBottom",
"scrollMarginInline",
"scrollMarginInlineEnd",
"scrollMarginInlineStart",
"scrollMarginLeft",
"scrollMarginRight",
"scrollMarginTop",
"scrollMarkerGroup",
"scrollPadding",
"scrollPaddingBlock",
"scrollPaddingBlockEnd",
"scrollPaddingBlockStart",
"scrollPaddingBottom",
"scrollPaddingInline",
"scrollPaddingInlineEnd",
"scrollPaddingInlineStart",
"scrollPaddingLeft",
"scrollPaddingRight",
"scrollPaddingTop",
"scrollSnapAlign",
"scrollSnapStop",
"scrollSnapType",
"scrollTargetGroup",
"scrollTimeline",
"scrollTimelineAxis",
"scrollTimelineName",
"scrollbarColor",
"scrollbarGutter",
"scrollbarWidth",
"shapeImageThreshold",
"shapeMargin",
"shapeOutside",
"shapeRendering",
"size",
"sizeAdjust",
"speak",
"speakAs",
"src",
"stopColor",
"stopOpacity",
"stroke",
"strokeDasharray",
"strokeDashoffset",
"strokeLinecap",
"strokeLinejoin",
"strokeMiterlimit",
"strokeOpacity",
"strokeWidth",
"suffix",
"symbols",
"syntax",
"system",
"tabSize",
"tableLayout",
"textAlign",
"textAlignLast",
"textAnchor",
"textAutospace",
"textBox",
"textBoxEdge",
"textBoxTrim",
"textCombineUpright",
"textDecoration",
"textDecorationColor",
"textDecorationLine",
"textDecorationSkipInk",
"textDecorationStyle",
"textDecorationThickness",
"textEmphasis",
"textEmphasisColor",
"textEmphasisPosition",
"textEmphasisStyle",
"textFit",
"textIndent",
"textJustify",
"textOrientation",
"textOverflow",
"textRendering",
"textShadow",
"textSizeAdjust",
"textSpacingTrim",
"textTransform",
"textUnderlineOffset",
"textUnderlinePosition",
"textWrap",
"textWrapMode",
"textWrapStyle",
"timelineScope",
"timelineTrigger",
"timelineTriggerActivationRange",
"timelineTriggerActivationRangeEnd",
"timelineTriggerActivationRangeStart",
"timelineTriggerActiveRange",
"timelineTriggerActiveRangeEnd",
"timelineTriggerActiveRangeStart",
"timelineTriggerName",
"timelineTriggerSource",
"top",
"touchAction",
"transform",
"transformBox",
"transformOrigin",
"transformStyle",
"transition",
"transitionBehavior",
"transitionDelay",
"transitionDuration",
"transitionProperty",
"transitionTimingFunction",
"translate",
"triggerScope",
"types",
"unicodeBidi",
"unicodeRange",
"userSelect",
"vectorEffect",
"verticalAlign",
"viewTimeline",
"viewTimelineAxis",
"viewTimelineInset",
"viewTimelineName",
"viewTransitionClass",
"viewTransitionGroup",
"viewTransitionName",
"viewTransitionScope",
"visibility",
"webkitAlignContent",
"webkitAlignItems",
"webkitAlignSelf",
"webkitAnimation",
"webkitAnimationDelay",
"webkitAnimationDirection",
"webkitAnimationDuration",
"webkitAnimationFillMode",
"webkitAnimationIterationCount",
"webkitAnimationName",
"webkitAnimationPlayState",
"webkitAnimationTimingFunction",
"webkitAppRegion",
"webkitAppearance",
"webkitBackfaceVisibility",
"webkitBackgroundClip",
"webkitBackgroundOrigin",
"webkitBackgroundSize",
"webkitBorderAfter",
"webkitBorderAfterColor",
"webkitBorderAfterStyle",
"webkitBorderAfterWidth",
"webkitBorderBefore",
"webkitBorderBeforeColor",
"webkitBorderBeforeStyle",
"webkitBorderBeforeWidth",
"webkitBorderBottomLeftRadius",
"webkitBorderBottomRightRadius",
"webkitBorderEnd",
"webkitBorderEndColor",
"webkitBorderEndStyle",
"webkitBorderEndWidth",
"webkitBorderHorizontalSpacing",
"webkitBorderImage",
"webkitBorderRadius",
"webkitBorderStart",
"webkitBorderStartColor",
"webkitBorderStartStyle",
"webkitBorderStartWidth",
"webkitBorderTopLeftRadius",
"webkitBorderTopRightRadius",
"webkitBorderVerticalSpacing",
"webkitBoxAlign",
"webkitBoxDecorationBreak",
"webkitBoxDirection",
"webkitBoxFlex",
"webkitBoxOrdinalGroup",
"webkitBoxOrient",
"webkitBoxPack",
"webkitBoxReflect",
"webkitBoxShadow",
"webkitBoxSizing",
"webkitClipPath",
"webkitColumnBreakAfter",
"webkitColumnBreakBefore",
"webkitColumnBreakInside",
"webkitColumnCount",
"webkitColumnGap",
"webkitColumnRule",
"webkitColumnRuleColor",
"webkitColumnRuleStyle",
"webkitColumnRuleWidth",
"webkitColumnSpan",
"webkitColumnWidth",
"webkitColumns",
"webkitFilter",
"webkitFlex",
"webkitFlexBasis",
"webkitFlexDirection",
"webkitFlexFlow",
"webkitFlexGrow",
"webkitFlexShrink",
"webkitFlexWrap",
"webkitFontFeatureSettings",
"webkitFontSmoothing",
"webkitHyphenateCharacter",
"webkitJustifyContent",
"webkitLineBreak",
"webkitLineClamp",
"webkitLocale",
"webkitLogicalHeight",
"webkitLogicalWidth",
"webkitMarginAfter",
"webkitMarginBefore",
"webkitMarginEnd",
"webkitMarginStart",
"webkitMask",
"webkitMaskBoxImage",
"webkitMaskBoxImageOutset",
"webkitMaskBoxImageRepeat",
"webkitMaskBoxImageSlice",
"webkitMaskBoxImageSource",
"webkitMaskBoxImageWidth",
"webkitMaskClip",
"webkitMaskComposite",
"webkitMaskImage",
"webkitMaskOrigin",
"webkitMaskPosition",
"webkitMaskPositionX",
"webkitMaskPositionY",
"webkitMaskRepeat",
"webkitMaskSize",
"webkitMaxLogicalHeight",
"webkitMaxLogicalWidth",
"webkitMinLogicalHeight",
"webkitMinLogicalWidth",
"webkitOpacity",
"webkitOrder",
"webkitPaddingAfter",
"webkitPaddingBefore",
"webkitPaddingEnd",
"webkitPaddingStart",
"webkitPerspective",
"webkitPerspectiveOrigin",
"webkitPerspectiveOriginX",
"webkitPerspectiveOriginY",
"webkitPrintColorAdjust",
"webkitRtlOrdering",
"webkitRubyPosition",
"webkitShapeImageThreshold",
"webkitShapeMargin",
"webkitShapeOutside",
"webkitTapHighlightColor",
"webkitTextCombine",
"webkitTextDecorationsInEffect",
"webkitTextEmphasis",
"webkitTextEmphasisColor",
"webkitTextEmphasisPosition",
"webkitTextEmphasisStyle",
"webkitTextFillColor",
"webkitTextOrientation",
"webkitTextSecurity",
"webkitTextSizeAdjust",
"webkitTextStroke",
"webkitTextStrokeColor",
"webkitTextStrokeWidth",
"webkitTransform",
"webkitTransformOrigin",
"webkitTransformOriginX",
"webkitTransformOriginY",
"webkitTransformOriginZ",
"webkitTransformStyle",
"webkitTransition",
"webkitTransitionDelay",
"webkitTransitionDuration",
"webkitTransitionProperty",
"webkitTransitionTimingFunction",
"webkitUserDrag",
"webkitUserModify",
"webkitUserSelect",
"webkitWritingMode",
"whiteSpace",
"whiteSpaceCollapse",
"widows",
"width",
"willChange",
"windowDrag",
"wordBreak",
"wordSpacing",
"wordWrap",
"writingMode",
"x",
"y",
"zIndex",
"zoom"
];
const CS_OWN_I = [
"accentColor",
"additiveSymbols",
"alignContent",
"alignItems",
"alignSelf",
"alignmentBaseline",
"all",
"anchorName",
"anchorScope",
"animation",
"animationComposition",
"animationDelay",
"animationDirection",
"animationDuration",
"animationFillMode",
"animationIterationCount",
"animationName",
"animationPlayState",
"animationRange",
"animationRangeEnd",
"animationRangeStart",
"animationTimeline",
"animationTimingFunction",
"animationTrigger",
"appRegion",
"appearance",
"ascentOverride",
"aspectRatio",
"backdropFilter",
"backfaceVisibility",
"background",
"backgroundAttachment",
"backgroundBlendMode",
"backgroundClip",
"backgroundColor",
"backgroundImage",
"backgroundOrigin",
"backgroundPosition",
"backgroundPositionX",
"backgroundPositionY",
"backgroundRepeat",
"backgroundSize",
"basePalette",
"baselineShift",
"baselineSource",
"blockSize",
"border",
"borderBlock",
"borderBlockColor",
"borderBlockEnd",
"borderBlockEndColor",
"borderBlockEndStyle",
"borderBlockEndWidth",
"borderBlockStart",
"borderBlockStartColor",
"borderBlockStartStyle",
"borderBlockStartWidth",
"borderBlockStyle",
"borderBlockWidth",
"borderBottom",
"borderBottomColor",
"borderBottomLeftRadius",
"borderBottomRightRadius",
"borderBottomStyle",
"borderBottomWidth",
"borderCollapse",
"borderColor",
"borderEndEndRadius",
"borderEndStartRadius",
"borderImage",
"borderImageOutset",
"borderImageRepeat",
"borderImageSlice",
"borderImageSource",
"borderImageWidth",
"borderInline",
"borderInlineColor",
"borderInlineEnd",
"borderInlineEndColor",
"borderInlineEndStyle",
"borderInlineEndWidth",
"borderInlineStart",
"borderInlineStartColor",
"borderInlineStartStyle",
"borderInlineStartWidth",
"borderInlineStyle",
"borderInlineWidth",
"borderLeft",
"borderLeftColor",
"borderLeftStyle",
"borderLeftWidth",
"borderRadius",
"borderRight",
"borderRightColor",
"borderRightStyle",
"borderRightWidth",
"borderShape",
"borderSpacing",
"borderStartEndRadius",
"borderStartStartRadius",
"borderStyle",
"borderTop",
"borderTopColor",
"borderTopLeftRadius",
"borderTopRightRadius",
"borderTopStyle",
"borderTopWidth",
"borderWidth",
"bottom",
"boxDecorationBreak",
"boxShadow",
"boxSizing",
"breakAfter",
"breakBefore",
"breakInside",
"bufferedRendering",
"captionSide",
"caretAnimation",
"caretColor",
"caretShape",
"clear",
"clip",
"clipPath",
"clipRule",
"color",
"colorInterpolation",
"colorInterpolationFilters",
"colorRendering",
"colorScheme",
"columnCount",
"columnFill",
"columnGap",
"columnHeight",
"columnRule",
"columnRuleBreak",
"columnRuleColor",
"columnRuleInset",
"columnRuleInsetCap",
"columnRuleInsetCapEnd",
"columnRuleInsetCapStart",
"columnRuleInsetEnd",
"columnRuleInsetJunction",
"columnRuleInsetJunctionEnd",
"columnRuleInsetJunctionStart",
"columnRuleInsetStart",
"columnRuleStyle",
"columnRuleVisibilityItems",
"columnRuleWidth",
"columnSpan",
"columnWidth",
"columnWrap",
"columns",
"contain",
"containIntrinsicBlockSize",
"containIntrinsicHeight",
"containIntrinsicInlineSize",
"containIntrinsicSize",
"containIntrinsicWidth",
"container",
"containerName",
"containerType",
"content",
"contentVisibility",
"cornerBlockEndShape",
"cornerBlockStartShape",
"cornerBottomLeftShape",
"cornerBottomRightShape",
"cornerBottomShape",
"cornerEndEndShape",
"cornerEndStartShape",
"cornerInlineEndShape",
"cornerInlineStartShape",
"cornerLeftShape",
"cornerRightShape",
"cornerShape",
"cornerStartEndShape",
"cornerStartStartShape",
"cornerTopLeftShape",
"cornerTopRightShape",
"cornerTopShape",
"counterIncrement",
"counterReset",
"counterSet",
"cursor",
"cx",
"cy",
"d",
"descentOverride",
"direction",
"display",
"dominantBaseline",
"dynamicRangeLimit",
"emptyCells",
"fallback",
"fieldSizing",
"fill",
"fillOpacity",
"fillRule",
"filter",
"flex",
"flexBasis",
"flexDirection",
"flexFlow",
"flexGrow",
"flexLineCount",
"flexShrink",
"flexWrap",
"float",
"floodColor",
"floodOpacity",
"font",
"fontDisplay",
"fontFamily",
"fontFeatureSettings",
"fontKerning",
"fontLanguageOverride",
"fontOpticalSizing",
"fontPalette",
"fontSize",
"fontSizeAdjust",
"fontStretch",
"fontStyle",
"fontSynthesis",
"fontSynthesisSmallCaps",
"fontSynthesisStyle",
"fontSynthesisWeight",
"fontVariant",
"fontVariantAlternates",
"fontVariantCaps",
"fontVariantEastAsian",
"fontVariantEmoji",
"fontVariantLigatures",
"fontVariantNumeric",
"fontVariantPosition",
"fontVariationSettings",
"fontWeight",
"forcedColorAdjust",
"gap",
"grid",
"gridArea",
"gridAutoColumns",
"gridAutoFlow",
"gridAutoRows",
"gridColumn",
"gridColumnEnd",
"gridColumnGap",
"gridColumnStart",
"gridGap",
"gridRow",
"gridRowEnd",
"gridRowGap",
"gridRowStart",
"gridTemplate",
"gridTemplateAreas",
"gridTemplateColumns",
"gridTemplateRows",
"height",
"hyphenateCharacter",
"hyphenateLimitChars",
"hyphens",
"imageOrientation",
"imageRendering",
"inherits",
"initialLetter",
"initialValue",
"inlineSize",
"inset",
"insetBlock",
"insetBlockEnd",
"insetBlockStart",
"insetInline",
"insetInlineEnd",
"insetInlineStart",
"interactivity",
"interestDelay",
"interestDelayEnd",
"interestDelayStart",
"interpolateSize",
"isolation",
"justifyContent",
"justifyItems",
"justifySelf",
"left",
"letterSpacing",
"lightingColor",
"lineBreak",
"lineGapOverride",
"lineHeight",
"listStyle",
"listStyleImage",
"listStylePosition",
"listStyleType",
"margin",
"marginBlock",
"marginBlockEnd",
"marginBlockStart",
"marginBottom",
"marginInline",
"marginInlineEnd",
"marginInlineStart",
"marginLeft",
"marginRight",
"marginTop",
"marker",
"markerEnd",
"markerMid",
"markerStart",
"mask",
"maskClip",
"maskComposite",
"maskImage",
"maskMode",
"maskOrigin",
"maskPosition",
"maskRepeat",
"maskSize",
"maskType",
"mathDepth",
"mathShift",
"mathStyle",
"maxBlockSize",
"maxHeight",
"maxInlineSize",
"maxWidth",
"minBlockSize",
"minHeight",
"minInlineSize",
"minWidth",
"mixBlendMode",
"navigation",
"negative",
"objectFit",
"objectPosition",
"objectViewBox",
"offset",
"offsetAnchor",
"offsetDistance",
"offsetPath",
"offsetPosition",
"offsetRotate",
"opacity",
"order",
"orphans",
"outline",
"outlineColor",
"outlineOffset",
"outlineStyle",
"outlineWidth",
"overflow",
"overflowAnchor",
"overflowBlock",
"overflowClipMargin",
"overflowInline",
"overflowWrap",
"overflowX",
"overflowY",
"overlay",
"overrideColors",
"overscrollBehavior",
"overscrollBehaviorBlock",
"overscrollBehaviorInline",
"overscrollBehaviorX",
"overscrollBehaviorY",
"pad",
"padding",
"paddingBlock",
"paddingBlockEnd",
"paddingBlockStart",
"paddingBottom",
"paddingInline",
"paddingInlineEnd",
"paddingInlineStart",
"paddingLeft",
"paddingRight",
"paddingTop",
"page",
"pageBreakAfter",
"pageBreakBefore",
"pageBreakInside",
"pageMarginSafety",
"pageOrientation",
"paintOrder",
"perspective",
"perspectiveOrigin",
"placeContent",
"placeItems",
"placeSelf",
"pointerEvents",
"position",
"positionAnchor",
"positionArea",
"positionTry",
"positionTryFallbacks",
"positionTryOrder",
"positionVisibility",
"prefix",
"printColorAdjust",
"quotes",
"r",
"range",
"readingFlow",
"readingOrder",
"resize",
"result",
"right",
"rotate",
"rowGap",
"rowRule",
"rowRuleBreak",
"rowRuleColor",
"rowRuleInset",
"rowRuleInsetCap",
"rowRuleInsetCapEnd",
"rowRuleInsetCapStart",
"rowRuleInsetEnd",
"rowRuleInsetJunction",
"rowRuleInsetJunctionEnd",
"rowRuleInsetJunctionStart",
"rowRuleInsetStart",
"rowRuleStyle",
"rowRuleVisibilityItems",
"rowRuleWidth",
"rubyAlign",
"rubyOverhang",
"rubyPosition",
"rule",
"ruleBreak",
"ruleColor",
"ruleInset",
"ruleInsetCap",
"ruleInsetEnd",
"ruleInsetJunction",
"ruleInsetStart",
"ruleOverlap",
"ruleStyle",
"ruleVisibilityItems",
"ruleWidth",
"rx",
"ry",
"scale",
"scrollBehavior",
"scrollInitialTarget",
"scrollMargin",
"scrollMarginBlock",
"scrollMarginBlockEnd",
"scrollMarginBlockStart",
"scrollMarginBottom",
"scrollMarginInline",
"scrollMarginInlineEnd",
"scrollMarginInlineStart",
"scrollMarginLeft",
"scrollMarginRight",
"scrollMarginTop",
"scrollMarkerGroup",
"scrollPadding",
"scrollPaddingBlock",
"scrollPaddingBlockEnd",
"scrollPaddingBlockStart",
"scrollPaddingBottom",
"scrollPaddingInline",
"scrollPaddingInlineEnd",
"scrollPaddingInlineStart",
"scrollPaddingLeft",
"scrollPaddingRight",
"scrollPaddingTop",
"scrollSnapAlign",
"scrollSnapStop",
"scrollSnapType",
"scrollTargetGroup",
"scrollTimeline",
"scrollTimelineAxis",
"scrollTimelineName",
"scrollbarColor",
"scrollbarGutter",
"scrollbarWidth",
"shapeImageThreshold",
"shapeMargin",
"shapeOutside",
"shapeRendering",
"size",
"sizeAdjust",
"speak",
"speakAs",
"src",
"stopColor",
"stopOpacity",
"stroke",
"strokeDasharray",
"strokeDashoffset",
"strokeLinecap",
"strokeLinejoin",
"strokeMiterlimit",
"strokeOpacity",
"strokeWidth",
"suffix",
"symbols",
"syntax",
"system",
"tabSize",
"tableLayout",
"textAlign",
"textAlignLast",
"textAnchor",
"textAutospace",
"textBox",
"textBoxEdge",
"textBoxTrim",
"textCombineUpright",
"textDecoration",
"textDecorationColor",
"textDecorationLine",
"textDecorationSkipInk",
"textDecorationStyle",
"textDecorationThickness",
"textEmphasis",
"textEmphasisColor",
"textEmphasisPosition",
"textEmphasisStyle",
"textFit",
"textIndent",
"textJustify",
"textOrientation",
"textOverflow",
"textRendering",
"textShadow",
"textSizeAdjust",
"textSpacingTrim",
"textTransform",
"textUnderlineOffset",
"textUnderlinePosition",
"textWrap",
"textWrapMode",
"textWrapStyle",
"timelineScope",
"timelineTrigger",
"timelineTriggerActivationRange",
"timelineTriggerActivationRangeEnd",
"timelineTriggerActivationRangeStart",
"timelineTriggerActiveRange",
"timelineTriggerActiveRangeEnd",
"timelineTriggerActiveRangeStart",
"timelineTriggerName",
"timelineTriggerSource",
"top",
"touchAction",
"transform",
"transformBox",
"transformOrigin",
"transformStyle",
"transition",
"transitionBehavior",
"transitionDelay",
"transitionDuration",
"transitionProperty",
"transitionTimingFunction",
"translate",
"triggerScope",
"types",
"unicodeBidi",
"unicodeRange",
"userSelect",
"vectorEffect",
"verticalAlign",
"viewTimeline",
"viewTimelineAxis",
"viewTimelineInset",
"viewTimelineName",
"viewTransitionClass",
"viewTransitionGroup",
"viewTransitionName",
"viewTransitionScope",
"visibility",
"webkitAlignContent",
"webkitAlignItems",
"webkitAlignSelf",
"webkitAnimation",
"webkitAnimationDelay",
"webkitAnimationDirection",
"webkitAnimationDuration",
"webkitAnimationFillMode",
"webkitAnimationIterationCount",
"webkitAnimationName",
"webkitAnimationPlayState",
"webkitAnimationTimingFunction",
"webkitAppRegion",
"webkitAppearance",
"webkitBackfaceVisibility",
"webkitBackgroundClip",
"webkitBackgroundOrigin",
"webkitBackgroundSize",
"webkitBorderAfter",
"webkitBorderAfterColor",
"webkitBorderAfterStyle",
"webkitBorderAfterWidth",
"webkitBorderBefore",
"webkitBorderBeforeColor",
"webkitBorderBeforeStyle",
"webkitBorderBeforeWidth",
"webkitBorderBottomLeftRadius",
"webkitBorderBottomRightRadius",
"webkitBorderEnd",
"webkitBorderEndColor",
"webkitBorderEndStyle",
"webkitBorderEndWidth",
"webkitBorderHorizontalSpacing",
"webkitBorderImage",
"webkitBorderRadius",
"webkitBorderStart",
"webkitBorderStartColor",
"webkitBorderStartStyle",
"webkitBorderStartWidth",
"webkitBorderTopLeftRadius",
"webkitBorderTopRightRadius",
"webkitBorderVerticalSpacing",
"webkitBoxAlign",
"webkitBoxDecorationBreak",
"webkitBoxDirection",
"webkitBoxFlex",
"webkitBoxOrdinalGroup",
"webkitBoxOrient",
"webkitBoxPack",
"webkitBoxReflect",
"webkitBoxShadow",
"webkitBoxSizing",
"webkitClipPath",
"webkitColumnBreakAfter",
"webkitColumnBreakBefore",
"webkitColumnBreakInside",
"webkitColumnCount",
"webkitColumnGap",
"webkitColumnRule",
"webkitColumnRuleColor",
"webkitColumnRuleStyle",
"webkitColumnRuleWidth",
"webkitColumnSpan",
"webkitColumnWidth",
"webkitColumns",
"webkitFilter",
"webkitFlex",
"webkitFlexBasis",
"webkitFlexDirection",
"webkitFlexFlow",
"webkitFlexGrow",
"webkitFlexShrink",
"webkitFlexWrap",
"webkitFontFeatureSettings",
"webkitFontSmoothing",
"webkitHyphenateCharacter",
"webkitJustifyContent",
"webkitLineBreak",
"webkitLineClamp",
"webkitLocale",
"webkitLogicalHeight",
"webkitLogicalWidth",
"webkitMarginAfter",
"webkitMarginBefore",
"webkitMarginEnd",
"webkitMarginStart",
"webkitMask",
"webkitMaskBoxImage",
"webkitMaskBoxImageOutset",
"webkitMaskBoxImageRepeat",
"webkitMaskBoxImageSlice",
"webkitMaskBoxImageSource",
"webkitMaskBoxImageWidth",
"webkitMaskClip",
"webkitMaskComposite",
"webkitMaskImage",
"webkitMaskOrigin",
"webkitMaskPosition",
"webkitMaskPositionX",
"webkitMaskPositionY",
"webkitMaskRepeat",
"webkitMaskSize",
"webkitMaxLogicalHeight",
"webkitMaxLogicalWidth",
"webkitMinLogicalHeight",
"webkitMinLogicalWidth",
"webkitOpacity",
"webkitOrder",
"webkitPaddingAfter",
"webkitPaddingBefore",
"webkitPaddingEnd",
"webkitPaddingStart",
"webkitPerspective",
"webkitPerspectiveOrigin",
"webkitPerspectiveOriginX",
"webkitPerspectiveOriginY",
"webkitPrintColorAdjust",
"webkitRtlOrdering",
"webkitRubyPosition",
"webkitShapeImageThreshold",
"webkitShapeMargin",
"webkitShapeOutside",
"webkitTapHighlightColor",
"webkitTextCombine",
"webkitTextDecorationsInEffect",
"webkitTextEmphasis",
"webkitTextEmphasisColor",
"webkitTextEmphasisPosition",
"webkitTextEmphasisStyle",
"webkitTextFillColor",
"webkitTextOrientation",
"webkitTextSecurity",
"webkitTextSizeAdjust",
"webkitTextStroke",
"webkitTextStrokeColor",
"webkitTextStrokeWidth",
"webkitTransform",
"webkitTransformOrigin",
"webkitTransformOriginX",
"webkitTransformOriginY",
"webkitTransformOriginZ",
"webkitTransformStyle",
"webkitTransition",
"webkitTransitionDelay",
"webkitTransitionDuration",
"webkitTransitionProperty",
"webkitTransitionTimingFunction",
"webkitUserDrag",
"webkitUserModify",
"webkitUserSelect",
"webkitWritingMode",
"whiteSpace",
"whiteSpaceCollapse",
"widows",
"width",
"willChange",
"windowDrag",
"wordBreak",
"wordSpacing",
"wordWrap",
"writingMode",
"x",
"y",
"zIndex",
"zoom"
];
const CS_DEFM = new Map(); for (let i = 0; i < CS_IDX.length; i++) CS_DEFM.set(CS_IDX[i], CS_DEF[i]);
const CS_NAMESET = new Set(CS_OWN_C); for (const n of CS_OWN_I) CS_NAMESET.add(n); for (const n of CS_IDX) CS_NAMESET.add(n);

function getComputedStyle(el, pseudo) {
    const m = (el instanceof Element && !pseudo) ? W.cstyle(el) : {};
    const decl = Object.create(CSSStyleDeclaration.prototype);
    // A computed declaration exposes Chrome's full supported-property surface:
    // indexed names CS_IDX in Chrome's order, one computed value per name (the
    // engine's cascade where it has one, Chrome's initial value otherwise), and
    // CS_OWN_C as the own enumerable keys (kebab + camel + vendor spellings).
    const value = p => {
        p = String(p);
        if (p in m) return m[p];
        if (p.startsWith('--')) return W.cssVar(el, p) || '';
        const d = CS_DEFM.get(p);
        return d === undefined ? '' : d;
    };
    const idxGet = k => { const i = +k; return i >= 0 && i < CS_IDX.length ? CS_IDX[i] : undefined; };
    const anyGet = k => {
        if (/^\d+$/.test(k)) return idxGet(k);
        const n = camelToDash(k);
        // property access: supported names read their value; anything else is
        // undefined (getPropertyValue('x') still answers '' for unknown names)
        if (!CS_NAMESET.has(n) && !CS_NAMESET.has(k)) return undefined;
        return value(n);
    };
    return new Proxy(decl, {
        get(t, k) {
            if (k === 'getPropertyValue') return value;
            if (k === 'getPropertyPriority') return () => '';
            if (k === 'length') return CS_IDX.length;
            if (k === 'item') return i => { i = +i; return i >= 0 && i < CS_IDX.length ? CS_IDX[i] : ''; };
            if (k === 'cssText') return '';
            if (k === 'setProperty' || k === 'removeProperty') return () => { throw new DOMException('read-only', 'NoModificationAllowedError'); };
            // inherited members (constructor, toString, ...) must reach the prototype,
            // not answer as unsupported property names — unbound, as in Chrome
            if (k in t) return Reflect.get(t, k, t);
            if (typeof k !== 'string') return undefined;
            return anyGet(k);
        },
        has(t, k) {
            if (k in t) return true;
            if (typeof k !== 'string') return false;
            if (/^\d+$/.test(k)) return +k >= 0 && +k < CS_IDX.length;
            return CS_NAMESET.has(k);
        },
        ownKeys() { return CS_OWN_C; },
        getOwnPropertyDescriptor(t, k) {
            if (typeof k !== 'string') return undefined;
            return { enumerable: true, configurable: true, get: () => anyGet(k), set: undefined };
        }
    });
}
function queueMicrotask(cb) { Promise.resolve().then(() => { try { cb(); } catch (e) { report(e, 'microtask'); } }); }
function structuredClone(v) {
    const seen = new Map();
    const c = x => {
        if (x === null || typeof x !== 'object') { if (typeof x === 'function' || typeof x === 'symbol') throw new DOMException('could not be cloned', 'DataCloneError'); return x; }
        if (seen.has(x)) return seen.get(x);
        let r;
        if (x instanceof Date) r = new Date(x.getTime());
        else if (x instanceof RegExp) r = new RegExp(x.source, x.flags);
        else if (x instanceof Map) { r = new Map(); seen.set(x, r); for (const [k, v] of x) r.set(c(k), c(v)); return r; }
        else if (x instanceof Set) { r = new Set(); seen.set(x, r); for (const v of x) r.add(c(v)); return r; }
        else if (x instanceof ArrayBuffer) r = x.slice(0);
        else if (ArrayBuffer.isView(x)) r = new x.constructor(x);
        else if (Array.isArray(x)) { r = []; seen.set(x, r); for (let i = 0; i < x.length; i++) r[i] = c(x[i]); return r; }
        else if (x instanceof Node) throw new DOMException('could not be cloned', 'DataCloneError');
        else { r = {}; seen.set(x, r); for (const k of Object.keys(x)) r[k] = c(x[k]); return r; }
        seen.set(x, r);
        return r;
    };
    return c(v);
}
function getSelection() {
    return { rangeCount: 0, isCollapsed: true, type: 'None', anchorNode: null, focusNode: null, anchorOffset: 0, focusOffset: 0,
        toString() { return ''; }, getRangeAt() { return new Range(); }, removeAllRanges() {}, addRange() {}, collapse() {}, empty() {},
        selectAllChildren() {}, containsNode() { return false; }, extend() {}, setBaseAndExtent() {} };
}
class WebSocket extends EventTarget {
    constructor(url) { super(); this.url = String(url); this.readyState = 3; this.protocol = ''; this.extensions = ''; this.bufferedAmount = 0; this.binaryType = 'blob'; this.onopen = this.onclose = this.onerror = this.onmessage = null;
        setTimeout(() => { const e = new Event('error'); if (this.onerror) try { this.onerror(e); } catch (x) {} dispatch(this, e); const c = Object.assign(new Event('close'), { code: 1006, reason: '', wasClean: false }); if (this.onclose) try { this.onclose(c); } catch (x) {} dispatch(this, c); }, 0); }
    send() { throw new DOMException('WebSocket is not open', 'InvalidStateError'); }
    close() {}
}
WebSocket.CONNECTING = 0; WebSocket.OPEN = 1; WebSocket.CLOSING = 2; WebSocket.CLOSED = 3;
function postMessage(data, origin) {
    // WebIDL: both arguments are required (Turnstile calls window.postMessage() with zero
    // arguments as a probe; a browser throws and delivers nothing — dispatching data=undefined
    // made their listener crash on event.data.source, which their handler treats as fatal)
    if (arguments.length < 2) throw new TypeError("Failed to execute 'postMessage' on 'Window': 2 arguments required, but only " + arguments.length + " present.");
    setTimeout(() => dispatch(G, new MessageEvent('message', { data, origin: location.origin, source: G })), 0);
}

// ---------------------------------------------------------------- Web Workers
// A worker runs in this realm (one engine, one thread) inside a sandbox: the script is compiled as the body of a
// function whose `with (scope)` block makes `scope` - a WorkerGlobalScope holding only what a worker may see - win every
// identifier lookup. `window`, `document` and the other page-only globals are shadowed with undefined, `self`/`this`/
// `globalThis` are the scope, and top-level declarations of a script are exported to the scope when it has run (so
// importScripts() libraries that define globals work). Limits: classic scripts only (no `type: 'module'`), importScripts()
// is synchronous in a real worker, so every importScripts('literal') is fetched before the script starts (a computed URL
// that was not found by that scan throws NetworkError), and a worker shares the page's CPU: a busy loop blocks the page.
const WORKER_HIDE = ['window', 'document', 'parent', 'top', 'frames', 'opener', 'frameElement', 'localStorage', 'sessionStorage', 'alert', 'confirm', 'prompt',
    'requestAnimationFrame', 'cancelAnimationFrame', 'customElements', 'getComputedStyle', 'matchMedia', 'getSelection', 'innerWidth', 'innerHeight',
    'outerWidth', 'outerHeight', 'screen', 'history', 'open', 'print', 'focus', 'blur', 'scrollTo', 'scroll', 'scrollBy', 'devicePixelRatio', 'visualViewport',
    'Node', 'Element', 'HTMLElement', 'Document', 'Window', 'DocumentFragment', 'MutationObserver', 'IntersectionObserver', 'ResizeObserver', 'DOMParser',
    'XMLSerializer', 'HTMLCanvasElement', 'HTMLVideoElement', 'HTMLAudioElement', 'MediaSource', 'SourceBuffer', 'Storage', 'requestIdleCallback', 'cancelIdleCallback'];
const WORKER_SHARE = ['Event', 'CustomEvent', 'ErrorEvent', 'ProgressEvent', 'MessageEvent', 'EventTarget', 'DOMException', 'URL', 'URLSearchParams', 'Headers', 'Request',
    'Response', 'Blob', 'File', 'FileReader', 'FormData', 'AbortController', 'AbortSignal', 'TextEncoder', 'TextDecoder', 'ReadableStream', 'WritableStream', 'TransformStream',
    'TextEncoderStream', 'TextDecoderStream', 'CompressionStream', 'DecompressionStream', 'MessageChannel', 'MessagePort', 'BroadcastChannel', 'XMLHttpRequest',
    'Performance', 'PerformanceObserver', 'OffscreenCanvas', 'ImageData', 'ImageBitmap', 'createImageBitmap', 'CanvasRenderingContext2D', 'Path2D', 'DOMMatrix', 'DOMPoint',
    'WebGL2RenderingContext', 'WebGLRenderingContext', 'WebGLShader', 'WebGLProgram', 'WebGLBuffer', 'WebGLVertexArrayObject', 'WebGLTexture', 'WebGLFramebuffer', 'WebGLRenderbuffer', 'WebGLSampler', 'WebGLQuery', 'WebGLSync', 'WebGLUniformLocation',
    'SubtleCrypto', 'CryptoKey', 'EventSource', 'WebSocket', 'structuredClone', 'atob', 'btoa', 'queueMicrotask', 'crypto', 'performance', 'console', 'Intl', 'WebAssembly',
    'indexedDB', 'IDBKeyRange', 'caches', 'reportError', 'isSecureContext', 'origin', 'crossOriginIsolated', 'scheduler'];

// names declared at the top level of a script (var/let/const/function/class), best effort: a small tokenizer that skips
// strings, comments, template literals and regex literals and watches the bracket depth
function topLevelNames(src) {
    const names = [];
    let i = 0, depth = 0, lastSig = '', atStmt = true;
    const n = src.length, idStart = /[A-Za-z_$ -￿]/, idPart = /[A-Za-z0-9_$ -￿]/;
    const word = () => { let j = i; while (j < n && idPart.test(src[j])) j++; return src.slice(i, j); };
    const skipWs = j => { while (j < n && /\s/.test(src[j])) j++; return j; };
    while (i < n) {
        const c = src[i];
        if (c === '/' && src[i + 1] === '/') { while (i < n && src[i] !== '\n') i++; continue; }
        if (c === '/' && src[i + 1] === '*') { const e = src.indexOf('*/', i + 2); i = e < 0 ? n : e + 2; continue; }
        if (c === '"' || c === "'") { i++; while (i < n && src[i] !== c) { if (src[i] === '\\') i++; i++; } i++; lastSig = 'a'; atStmt = false; continue; }
        if (c === '`') {                      // template literal (nested ${ } handled by depth counting of braces inside)
            i++;
            let d = 0;
            while (i < n) {
                if (src[i] === '\\') { i += 2; continue; }
                if (d === 0 && src[i] === '`') break;
                if (src[i] === '$' && src[i + 1] === '{') { d++; i += 2; continue; }
                if (d > 0 && src[i] === '}') { d--; i++; continue; }
                i++;
            }
            i++; lastSig = 'a'; atStmt = false; continue;
        }
        if (c === '/' && !/[A-Za-z0-9_$)\]]/.test(lastSig)) {   // regex literal
            i++;
            let cls = false;
            while (i < n && (cls || src[i] !== '/') && src[i] !== '\n') { if (src[i] === '\\') i++; else if (src[i] === '[') cls = true; else if (src[i] === ']') cls = false; i++; }
            i++; lastSig = 'a'; atStmt = false; continue;
        }
        if (c === '{' || c === '(' || c === '[') { depth++; lastSig = c; atStmt = c === '{'; i++; continue; }
        if (c === '}' || c === ')' || c === ']') { depth--; lastSig = c; atStmt = c === '}' && depth === 0; i++; continue; }
        if (c === ';') { lastSig = c; atStmt = true; i++; continue; }
        if (c === '\n') { i++; if (depth === 0 && /[A-Za-z0-9_$)\]}'"`]/.test(lastSig)) atStmt = true; continue; }
        if (/\s/.test(c)) { i++; continue; }
        if (idStart.test(c)) {
            const w = word();
            const stmtStart = atStmt && depth === 0;
            i += w.length;
            if (stmtStart && (w === 'var' || w === 'let' || w === 'const')) {
                // declarators: name [= expr] {, name [= expr]}
                for (;;) {
                    let j = skipWs(i);
                    if (idStart.test(src[j] || '')) { const s0 = i; i = j; const nm = word(); names.push(nm); i += nm.length; void s0; }
                    else break;
                    // skip the initialiser up to a depth-0 ',' (next declarator) or the end of the statement
                    let d2 = 0, found = false;
                    while (i < n) {
                        const ch = src[i];
                        if (ch === '"' || ch === "'") { i++; while (i < n && src[i] !== ch) { if (src[i] === '\\') i++; i++; } i++; continue; }
                        if (ch === '`') { i++; while (i < n && src[i] !== '`') { if (src[i] === '\\') i++; i++; } i++; continue; }
                        if (ch === '(' || ch === '{' || ch === '[') d2++;
                        else if (ch === ')' || ch === '}' || ch === ']') { if (d2 === 0) break; d2--; }
                        else if (d2 === 0 && ch === ',') { i++; found = true; break; }
                        else if (d2 === 0 && (ch === ';' || ch === '\n')) {
                            if (ch === '\n') { const k = skipWs(i); if (/[+\-*\/%&|^?:.,=<>(\[`]/.test(src[k] || ';') && !/^(\+\+|--)/.test(src.slice(k, k + 2))) { i = k; continue; } }
                            break;
                        }
                        i++;
                    }
                    if (!found) break;
                }
                lastSig = ';'; atStmt = true; continue;
            }
            if (stmtStart && (w === 'function' || w === 'class' || (w === 'async' && /^\s+function\b/.test(src.slice(i, i + 12))))) {
                let j = skipWs(i);
                if (w === 'async') { j = skipWs(j + 8); }
                if (src[j] === '*') j = skipWs(j + 1);
                if (idStart.test(src[j] || '')) { i = j; const nm = word(); names.push(nm); i += nm.length; }
                lastSig = 'a'; atStmt = false; continue;
            }
            lastSig = 'a'; atStmt = false;
            continue;
        }
        lastSig = c; atStmt = false; i++;
    }
    return Array.from(new Set(names)).filter(x => !/^(arguments|eval|undefined|NaN|Infinity)$/.test(x));
}
function importScriptsList(src) {
    const out = [];
    const re = /\bimportScripts\s*\(([^)]*)\)/g;
    let m;
    while ((m = re.exec(src))) for (const q of m[1].matchAll(/(["'`])((?:\\.|(?!\1).)*)\1/g)) out.push(q[2]);
    return out;
}
class WorkerGlobalScope extends EventTarget { constructor() { illegal(); } }
class DedicatedWorkerGlobalScope extends WorkerGlobalScope { constructor() { illegal(); } }
class SharedWorkerGlobalScope extends WorkerGlobalScope { constructor() { illegal(); } }
defineHandlers(WorkerGlobalScope.prototype);
for (const k of ['onconnect', 'onlanguagechange', 'onrejectionhandled', 'onunhandledrejection', 'onmessageerror'])
    Object.defineProperty(WorkerGlobalScope.prototype, k, { configurable: true, enumerable: true, get() { const m = HANDLERS.get(this); return (m && m.get(k.slice(2))) || null; }, set(f) { let m = HANDLERS.get(this); if (!m) HANDLERS.set(this, m = new Map()); m.set(k.slice(2), typeof f === 'function' ? f : null); } });

function fetchScriptText(abs) {
    if (/^blob:/i.test(abs)) { const o = OBJURLS.get(abs); try { fw('WFETCH blob hit=' + (o instanceof Blob) + ' text=' + (o instanceof Blob ? JSON.stringify(o._text()).slice(0, 400) : '-')); } catch (e) { try { fw('WFETCH blob log-err ' + e); } catch (_) {} } return o instanceof Blob ? Promise.resolve(o._text()) : Promise.reject(new Error('network error: ' + abs)); }
    if (/^data:/i.test(abs)) {
        const i = abs.indexOf(','), meta = abs.slice(5, i), body = abs.slice(i + 1);
        try { return Promise.resolve(/;base64$/i.test(meta) ? new TextDecoder().decode(Uint8Array.from(atob(body), c => c.charCodeAt(0))) : decodeURIComponent(body)); } catch (e) { return Promise.reject(e); }
    }
    return fetch(abs).then(r => { if (!r.ok) throw new Error('network error: HTTP ' + r.status + ' for ' + abs); return r.text(); });
}
// everything a worker script needs from the network before it can start: itself and (recursively) importScripts('literals')
function loadWorkerScripts(abs, depth, texts) {
    try { fw('WLOAD enter d=' + depth + ' url=' + String(abs).slice(0, 60)); } catch (_) {}
    if (texts.has(abs)) return Promise.resolve();
    texts.set(abs, null);
    return fetchScriptText(abs).then(text => {
        try { fw('WLOAD fetched srclen=' + (text ? text.length : -1)); } catch (_) {}
        texts.set(abs, text);
        if (depth > 8) return;
        const subs = [];
        for (const u of importScriptsList(text)) { const r = W.resolve(u, abs) || u; subs.push(loadWorkerScripts(r, depth + 1, texts).catch(() => {})); }
        try { fw('WLOAD subs=' + subs.length); } catch (_) {}
        return Promise.all(subs);
    });
}

const WORKERS = new Set();
function makeWorkerScope(Kind, abs, name, hooks) {
    const timers = new Set();
    const scope = Object.create(Kind.prototype);
    const u = new URL(abs);
    const loc = { href: u.href, origin: u.origin, protocol: u.protocol, host: u.host, hostname: u.hostname, port: u.port, pathname: u.pathname, search: u.search, hash: u.hash, toString() { return u.href; } };
    const nav = { userAgent: navigator.userAgent, language: navigator.language, languages: navigator.languages, onLine: true, hardwareConcurrency: navigator.hardwareConcurrency,
        platform: navigator.platform, appVersion: navigator.appVersion, locks: navigator.locks, storage: navigator.storage, permissions: navigator.permissions };
    const def = (k, v) => Object.defineProperty(scope, k, { value: v, writable: true, configurable: true, enumerable: true });
    for (const k of WORKER_HIDE) def(k, undefined);
    for (const k of WORKER_SHARE) if (G[k] !== undefined) def(k, G[k]);
    // self.Math, globalThis.JSON ... are real properties of a worker global (reCAPTCHA finds its global with `g.Math == Math`)
    for (const k of WORKER_INTRINSICS) if (k !== 'NaN' && k !== 'Infinity' && k !== 'undefined' && G[k] !== undefined) hidden(scope, k, G[k]);
    def('self', scope); def('globalThis', scope); def('name', name || ''); def('location', loc); def('navigator', nav);
    def('Worker', G.Worker); def('SharedWorker', undefined);
    def('WorkerGlobalScope', WorkerGlobalScope); def(Kind.name, Kind);
    const guard = f => typeof f === 'function' ? (...x) => { try { f(...x); } catch (e) { hooks.error(e); } } : f;
    // A string timer body evals in THIS worker scope (a real browser's timer eval): self, postMessage,
    // name and the worker's own setTimeout resolve here — evaluating it in the page's global would
    // turn self.postMessage into window.postMessage and the owner never hears the callback.
    const workerCode = code => (...x) => NATIVE_FUNCTION('__w', 'with (this) {\n' + code + '\n}//# sourceURL=worker-timer').call(scope, scope._px);
    const wrapFn = f => typeof f === 'function' ? f : workerCode(String(f));
    def('setTimeout', (f, ms, ...a) => { const id = setTimeout((...x) => { timers.delete(id); guard(wrapFn(f))(...x); }, ms, ...a); timers.add(id); return id; });
    def('setInterval', (f, ms, ...a) => { const id = setInterval(guard(wrapFn(f)), ms, ...a); timers.add(id); return id; });
    def('clearTimeout', id => { timers.delete(id); clearTimeout(id); });
    def('clearInterval', id => { timers.delete(id); clearInterval(id); });
    def('fetch', (i, o) => fetch(i instanceof Request ? i : new URL(String(i), abs).href, o));
    def('close', () => hooks.close());
    def('postMessage', (d, t) => hooks.post(d, t));
    def('importScripts', (...urls) => { for (const x of urls) hooks.importScript(String(x)); });
    def('onerror', null);
    hidden(scope, '_timers', timers);
    return scope;
}
// ECMAScript intrinsics a worker script may name (everything else it reads from the scope object or is undefined)
const WORKER_INTRINSICS = new Set(('Object Function Array String Number Boolean Symbol BigInt Math JSON Date RegExp Error TypeError RangeError SyntaxError ReferenceError EvalError URIError ' +
    'AggregateError Map Set WeakMap WeakSet WeakRef FinalizationRegistry Promise Proxy Reflect ArrayBuffer SharedArrayBuffer DataView Int8Array Uint8Array Uint8ClampedArray Int16Array ' +
    'Uint16Array Int32Array Uint32Array Float32Array Float64Array BigInt64Array BigUint64Array Atomics Iterator isNaN isFinite parseInt parseFloat encodeURI encodeURIComponent ' +
    'decodeURI decodeURIComponent escape unescape eval NaN Infinity undefined').split(' '));
// The realm's native Function/eval, captured before the Trusted Types wrappers below
// replace G.Function/G.eval: the user agent compiles worker scripts and delivers their
// messages — page TT policy (the challenge page's blanking default policy) must not blank
// the worker bootstrap, and the worker's eval must stay a direct eval so a payload evaluated
// inside the `with (scope)` sees the worker scope (its postMessage reaches the owner).
const NATIVE_EVAL = eval;
const NATIVE_FUNCTION = Function;
const workerHandler = {
    has(t, k) { return typeof k === 'string' && k !== 'arguments'; },
    get(t, k) {
        if (typeof k !== 'string') return undefined;
        if (k === 'eval') return NATIVE_EVAL;   // the engine's direct-eval path needs the native: the eval'd payload then sees this scope
        if (k in t) {
            const v = Reflect.get(t, k, t);
            // methods inherited from EventTarget must run on the scope, not on the proxy the `with` hands them
            return typeof v === 'function' && !Object.prototype.hasOwnProperty.call(t, k) ? v.bind(t) : v;
        }
        return WORKER_INTRINSICS.has(k) ? G[k] : undefined;
    },
    set(t, k, v) { return Reflect.set(t, k, v, t); },
    deleteProperty(t, k) { return Reflect.deleteProperty(t, k); },
};
function runInWorkerScope(scope, src, filename) {
    // Every identifier lookup of the script passes the proxy first (so assignments to undeclared names and top-level `var`s land on the
    // scope, never on the page); let/const/class/function declared in the script's block are found before it. Those are exported to the
    // scope after the run, for the importScripts() scripts that follow.
    if (W.workerBudget) W.workerBudget(600000);   // background work: the page's per-task budget must not kill it mid-run
    const names = topLevelNames(src);
    const exp = names.length ? '\n;' + names.map(n => 'try{__x(' + JSON.stringify(n) + ',' + n + ')}catch(e){}').join('') : '';
    const fn = NATIVE_FUNCTION('__s', 'with (__s) {\n' + src + exp + '\n}\n//# sourceURL=' + filename);
    if (!scope._px) hidden(scope, '_px', new Proxy(scope, workerHandler));
    hidden(scope, '__x', (k, v) => { if (v !== undefined) Object.defineProperty(scope, k, { value: v, writable: true, configurable: true, enumerable: true }); });
    fn.call(scope, scope._px);
}

class AbstractWorker extends EventTarget { }
class Worker extends AbstractWorker {
    constructor(url, opts) {
        try { fw('WORKER-CALL ' + String(url).slice(0, 140) + ' name=' + String((opts && opts.name) || '').slice(0, 40)); } catch (_) {}
        if (arguments.length === 0) throw new TypeError("Failed to construct 'Worker': 1 argument required, but only 0 present.");
        super();
        let abs;
        try { abs = W.resolve(String(url)) || String(url); } catch (e) { try { fw('WORKER-RESOLVE-THROW ' + e); } catch (_) {} throw e; }
        if (opts && opts.type === 'module') throw new DOMException("Failed to construct 'Worker': module workers are not supported", 'NotSupportedError');
        try {
            if (!/^(blob|data):/i.test(abs) && new URL(abs).origin !== location.origin)
                throw new DOMException("Failed to construct 'Worker': Script at '" + abs + "' cannot be accessed from origin '" + location.origin + "'.", 'SecurityError');
        } catch (e) { try { fw('WORKER-ORIGIN-THROW ' + e); } catch (_) {} throw e; }
        hidden(this, '_dead', false); hidden(this, '_inbox', []); hidden(this, '_scope', null); hidden(this, '_ready', false);
        this.onmessage = null; this.onerror = null; this.onmessageerror = null;
        const texts = new Map();
        const self = this;
        const hooks = {
            post(d) { try { fw('WORKER-SCOPE-POST ' + String(JSON.stringify(d)).slice(0, 420)); } catch (_) {} let c; try { c = structuredClone(d); } catch (e) { try { fw('WORKER-SCOPE-POST-CLONE-FAIL ' + String(e && e.message || e)); } catch (_) {} return; } setTimeout(() => { try { fw('WOWNER-DISP ' + String(typeof c === 'string' ? c.slice(0, 60) : (c && c.event != null ? JSON.stringify(c).slice(0, 60) : typeof c))); } catch (_) {} if (!self._dead) { const e = new MessageEvent('message', { data: c, origin: '' }); hidden(e, 'isTrusted', true); dispatch(self, e); } }, 0); },
            close() { try { fw('WORKER-SCOPE-CLOSE'); } catch (_) {} self.terminate(); },
            error(e) { fail(e); },
            importScript(u) {
                const r = W.resolve(u, abs) || u, text = texts.get(r);
                if (text === undefined || text === null) throw new DOMException("Failed to execute 'importScripts' on 'WorkerGlobalScope': The script at '" + r + "' failed to load (only literal importScripts URLs are supported).", 'NetworkError');
                runInWorkerScope(self._scope, text, r);
            },
        };
        const fail = e => {
            if (self._dead) return;
            try { fw('WORKER-FAIL ' + String(e && e.message || e).slice(0, 200)); } catch (_) {}
            const ev = new ErrorEvent('error', { message: String(e && e.message || e), filename: abs, error: e });
            W.log(3, 'Worker ' + abs + ': ' + String(e && e.message || e));
            dispatch(self, ev);
        };
        // A blob: worker's source is already local — no fetch, no promise: boot it from a timer slot so the
        // boot does not wait for the page's microtask checkpoint (a page task can run for tens of seconds;
        // in a real browser the worker load runs independently of the constructing task).
        const boot = () => {
            try { fw('WORKER-BOOT dead=' + self._dead); } catch (_) {}
            if (self._dead) return;
            try { fw('WORKER-READY bytes=' + (texts.get(abs) ? texts.get(abs).length : -1)); } catch (_) {}
            try { const t0 = texts.get(abs); if (t0 && t0.length < 2000) fw('WORKER-SRC ' + t0); } catch (_) {}
            const scope = makeWorkerScope(DedicatedWorkerGlobalScope, abs, opts && opts.name, hooks);
            self._scope = scope;
            try { runInWorkerScope(scope, texts.get(abs), abs); } catch (e) { fail(e); }
            try { const m = HANDLERS.get(scope); fw('WORKER-RAN handlers=' + Array.from((m || new Map()).keys()).join(',') + ' dead=' + self._dead); } catch (_) {}
            self._ready = true;
            for (const d of self._inbox.splice(0)) self._deliver(d);
        };
        const blob0 = /^blob:/i.test(abs) ? OBJURLS.get(abs) : null;
        if (blob0 instanceof Blob) { texts.set(abs, blob0._text()); setTimeout(boot, 0); }
        else loadWorkerScripts(abs, 0, texts).then(() => setTimeout(boot, 0), fail);
        WORKERS.add(this);
    }
    _deliver(d) {
        const scope = this._scope;
        try { const m = HANDLERS.get(scope); fw('WMSG-IN keys=' + (d && typeof d === 'object' ? Object.keys(d).join(',') : typeof d).slice(0, 100) + ' handler=' + !!(m && m.get('message')) + ' data=' + String(typeof d === 'string' ? d.slice(0, 90) : (d && d.event != null ? JSON.stringify(d).slice(0, 90) : typeof d))); } catch (_) {}
        setTimeout(() => {
            if (this._dead) return;
            // the user agent delivers worker messages, so isTrusted is true; widget scripts
            // (Cloudflare Turnstile's eval worker) drop untrusted messages outright
            try { const ev = new MessageEvent('message', { data: structuredClone(d), origin: '' }); hidden(ev, 'isTrusted', true); dispatch(scope, ev); } catch (e) { report(e, 'worker message'); }
        }, 0);
    }
    postMessage(d, transfer) {
        if (arguments.length === 0) throw new TypeError("Failed to execute 'postMessage' on 'Worker': 1 argument required, but only 0 present.");
        try { fw('WMSG-OUT ev=' + String((d && (d.event || d.type)) || typeof d).slice(0, 40) + ' keys=' + ((d && typeof d === 'object') ? Object.keys(d).join(',') : '-').slice(0, 120) + ' transfer=' + (transfer && transfer.length || 0) + ' len=' + (typeof d === 'string' ? d.length : -1) + ' data=' + String(typeof d === 'string' ? d.slice(0, 6000) : (d && d.event != null ? JSON.stringify(d).slice(0, 200) : typeof d))); } catch (_) {}
        let c;
        try { c = structuredClone(d); } catch (e) { try { fw('WMSG-OUT-CLONE-FAIL ' + String(e && e.message || e)); } catch (_) {} throw e; }
        if (this._dead) return;
        if (this._ready) this._deliver(c); else this._inbox.push(c);
    }
    terminate() {
        try { fw('WORKER-TERMINATE'); } catch (_) {}
        this._dead = true;
        WORKERS.delete(this);
        if (this._scope) for (const id of this._scope._timers) { clearTimeout(id); clearInterval(id); }
    }
}
defineHandlers(Worker.prototype, ['error', 'message', 'messageerror']);
const SHARED = new Map();
class SharedWorker extends AbstractWorker {
    constructor(url, opts) {
        if (arguments.length === 0) throw new TypeError("Failed to construct 'SharedWorker': 1 argument required, but only 0 present.");
        super();
        const abs = W.resolve(String(url)) || String(url);
        const name = typeof opts === 'string' ? opts : (opts && opts.name) || '';
        if (!/^(blob|data):/i.test(abs) && new URL(abs).origin !== location.origin)
            throw new DOMException("Failed to construct 'SharedWorker': Script at '" + abs + "' cannot be accessed from origin '" + location.origin + "'.", 'SecurityError');
        const key = abs + '\n' + name;
        let sw = SHARED.get(key);
        const ch = new MessageChannel();
        this.port = ch.port1;
        if (!sw) {
            sw = { scope: null, queue: [], ready: false };
            SHARED.set(key, sw);
            const texts = new Map();
            const hooks = { post() {}, close() {}, error(e) { W.log(3, 'SharedWorker ' + abs + ': ' + String(e && e.message || e)); }, importScript(u) { const r = W.resolve(u, abs) || u, t = texts.get(r); if (t == null) throw new DOMException('importScripts: not preloaded', 'NetworkError'); runInWorkerScope(sw.scope, t, r); } };
            loadWorkerScripts(abs, 0, texts).then(() => {
                sw.scope = makeWorkerScope(SharedWorkerGlobalScope, abs, name, hooks);
                try { runInWorkerScope(sw.scope, texts.get(abs), abs); } catch (e) { report(e, 'SharedWorker'); }
                sw.ready = true;
                for (const p of sw.queue.splice(0)) connectShared(sw, p);
            }, e => W.log(3, 'SharedWorker ' + abs + ': ' + String(e && e.message || e)));
        }
        if (sw.ready) connectShared(sw, ch.port2); else sw.queue.push(ch.port2);
    }
}
function connectShared(sw, port) {
    setTimeout(() => { const ev = new MessageEvent('connect', { ports: [port] }); dispatch(sw.scope, ev); }, 0);
}
for (const C of [Worker, SharedWorker, WorkerGlobalScope, DedicatedWorkerGlobalScope, SharedWorkerGlobalScope, AbstractWorker])
    Object.defineProperty(G, C.name, { value: C, writable: true, configurable: true, enumerable: false });

// ---------------------------------------------------------------- windows of other frames: window.parent / top, iframe.contentWindow
// Frames are separate documents with their own realms, so another frame's window is a RemoteWindow: it carries postMessage()
// (routed by the shell to the other realm) and the identity properties; its document and script objects are not reachable.
const FRAME_DEPTH = W.frameDepth();
const FRAME_NAME = (W.frameName && W.frameName()) || '';   // the <iframe name=""> this realm lives in (window.name)
const REMOTE_TOKEN = {};
const REMOTES = new WeakMap();
// Sibling WindowProxies (parent.frames[name] of a frame realm), cached per <iframe> node id in
// the parent document so repeated lookups and event.source are the same object.
const SIBREMOTES = new Map();
// Frame debugging: every RemoteWindow / frames access the engine cannot serve is traced here
// (level 4 = engine trace with its own budget). This is the "what does the widget want" list
// used to grow the cross-frame surface honestly.
const FW_TAG = (() => { try { const u = W.docURL().split('/').pop() || W.docURL(); return u.slice(0, 28); } catch (e) { return '?'; } })();
let fw_n = 0, fw_last = '', fw_rep = 0;
// TEMP: dump small JSON.parse inputs that look like challenge verdict payloads
try {
    let _jp_n = 0;
    const _oparse = JSON.parse;
    JSON.parse = function (t) {
        try {
            if (_jp_n < 24 && typeof t === 'string' && t.length > 2 && t.length < 20000 &&
                (t[0] === '{' || t[0] === '[') && t.indexOf('frame') < 0) {
                _jp_n++;
                W.log(1, '[JSONP] ' + t.slice(0, 500));
            }
        } catch (_) {}
        return _oparse.apply(this, arguments);
    };
} catch (_) {}
function fw(m) {
    if (fw_n >= 4000) return;
    if (m === fw_last) { fw_rep++; if (fw_rep % 10) return; } else { fw_last = m; fw_rep = 0; }
    try { W.log(4, '[fwtrace ' + FW_TAG + '] ' + m + (fw_rep ? ' (x' + (fw_rep + 1) + ')' : '')); } catch (e) { /* tracing must never break the page */ }
    fw_n++;
}
function fwStack() {
    try {
        const s = String(new Error().stack || '');
        return s.split('\n').slice(3, 8).map(x => x.trim().replace(/\?.*:/, ':').slice(0, 90)).join(' | ');
    } catch (e) { return ''; }
}
// The shell's table of the child frames of one of this realm's ancestor windows, refreshed
// before every realm run: [{name, node, origin}, ...]. which 0 = my parent's children (for a
// top-level document: its own children), 1 = my top's children.
function sibTable(which) {
    try { const t = JSON.parse(W.frameSiblings(which) || '[]'); return Array.isArray(t) ? t : []; } catch (e) { return []; }
}
function sibOriginOf(node) {
    for (const s of sibTable(0)) if (s.node === node) return s.origin || '';
    return '';
}
// ---- same-origin frame documents (the bridge) ----------------------------------------
// A same-origin frame's document is reachable: own children through contentWindow, siblings
// through parent.frames[name]. The proxies below forward every access to the C sibdom()
// dispatcher (wjs_dom.c), which works on the child document's DOM directly — same process,
// no realm reentrancy: reads are plain lookups, writes run the child realm's own mutation
// hooks so its pipeline restyles, relayouts and repaints. The surface grows with the
// [fwtrace] list as widgets ask for more; unserved accesses are traced, never faked.
// sibdom() op codes — keep in sync with the SB_* enum in wjs_dom.c
const SB_VALID = 0, SB_BYID = 1, SB_TAG = 2, SB_TYPE = 3, SB_GETATTR = 4, SB_SETATTR = 5, SB_HASATTR = 6,
      SB_REMOVEATTR = 7, SB_TEXT = 8, SB_SETTEXT = 9, SB_HTML = 10, SB_SETHTML = 11, SB_CHILDREN = 12,
      SB_PARENT = 13, SB_CONNECTED = 14, SB_RECT = 15, SB_QUERY = 16, SB_BODY = 17, SB_ROOT = 18,
      SB_CREATE = 19, SB_CREATETEXT = 20, SB_APPEND = 21, SB_INSERTBEFORE = 22, SB_REMOVECHILD = 23,
      SB_APPENDHTML = 24;
const SIBDOCS = new Map(), SIBELS = new Map();
const SB_NAMES = ['valid', 'byId', 'tag', 'type', 'getAttr', 'setAttr', 'hasAttr', 'rmAttr', 'text', 'setText', 'html', 'setHTML', 'children', 'parent', 'conn', 'rect', 'query', 'body', 'root', 'create', 'createText', 'append', 'insBefore', 'rmChild', 'appendHTML'];
function sibTraceOp(which, elnode, opName, n, a) {
    fw('sibop ' + which + ':' + elnode + ' ' + opName + ' n=' + n + (typeof a === 'string' ? ' [' + a.slice(0, 48) + ']' : ''));
}
function sibBodyProbe(which, elnode, epoch, r) {   // TEMP: distinguish lookup failure from an empty body
    if (typeof r === 'number') return r;
    fw('sibdoc ' + which + ':' + elnode + ' body lookup failed (epoch=' + epoch + ')');
    return -1;
}
function sibEntry(which, elnode) {
    if (typeof elnode !== 'number' || elnode < 0) return null;
    for (const e of sibTable(which)) if (e.node === elnode) return e;
    return null;
}
function ancEntry(kind) {                     // 0 = parent document, 1 = top document
    try { const t = JSON.parse(W.frameAncestors() || '[]'); return (Array.isArray(t) && t[kind]) || null; } catch (e) { return null; }
}
function sibStyleProxy(doc, node) {
    const op = doc._op;
    const attr = (v) => { if (v === undefined) { const s = op(SB_GETATTR, node, 'style'); return s === null ? '' : s; } op(SB_SETATTR, node, 'style', String(v)); };
    const decls = () => parseDecls(attr());
    const commit = list => attr(serializeDecls(list));
    return new Proxy({
        get cssText() { return attr(); },
        set cssText(v) { attr(String(v)); },
        get length() { return decls().length; },
        item(i) { const d = decls()[i]; return d ? d[0] : ''; },
        getPropertyValue(p) { const n = String(p).startsWith('--') ? String(p) : String(p).toLowerCase(); const d = decls().find(x => x[0] === n); return d ? d[1] : ''; },
        setProperty(p, v, prio) {
            const name = String(p).startsWith('--') ? String(p) : String(p).toLowerCase();
            const list = decls();
            const i = list.findIndex(x => x[0] === name);
            if (v === null || v === undefined || String(v) === '') { if (i >= 0) { list.splice(i, 1); commit(list); } return; }
            const d = [name, String(v).trim(), prio === 'important' ? 'important' : ''];
            if (i >= 0) list[i] = d; else list.push(d);
            commit(list);
        },
        removeProperty(p) { const old = this.getPropertyValue(p); this.setProperty(p, ''); return old; }
    }, styleProxyHandler);
}
function sibClassList(doc, node) {
    const op = doc._op;
    const set = () => new Set((op(SB_GETATTR, node, 'class') || '').split(/\s+/).filter(Boolean));
    const put = s => op(SB_SETATTR, node, 'class', Array.from(s).join(' '));
    return {
        add(...cs) { const s = set(); for (const c of cs) s.add(c); put(s); },
        remove(...cs) { const s = set(); for (const c of cs) s.delete(c); put(s); },
        contains(c) { return set().has(c); },
        toggle(c, force) { const s = set(); const has = s.has(c); if (force === undefined ? !has : force) s.add(c); else s.delete(c); put(s); return !has; }
    };
}
function sibEl(doc, node) {
    if (typeof node !== 'number' || node < 0) return null;
    const key = doc._k + ':' + node;
    let el = SIBELS.get(key);
    if (el) return el;
    const op = doc._op;
    const self = { _doc: doc, _node: node, _op: op };
    const attr = nm => { const v = op(SB_GETATTR, node, nm); return v === null ? null : v; };
    const rect = () => { const r = op(SB_RECT, node); return r ? { x: r[0], y: r[1], width: r[2], height: r[3], top: r[1], left: r[0], bottom: r[1] + r[3], right: r[0] + r[2] } : null; };
    el = new Proxy(self, {
        get(t, k) {
            if (typeof k === 'symbol') return undefined;
            // state the challenge stored on this element (el._x = v) reads back
            if (Object.prototype.hasOwnProperty.call(t, k) && k !== '_op' && k !== '_doc') return t[k];
            switch (k) {
            case '_node': return node;
            case 'nodeType': { const ty = op(SB_TYPE, node); return ty === 1 ? 1 : ty === 2 ? 3 : ty === 3 ? 8 : ty === 0 ? 9 : 11; }
            case 'tagName': case 'nodeName': { const tg = op(SB_TAG, node); return tg ? String(tg).toUpperCase() : undefined; }
            case 'localName': return op(SB_TAG, node) || undefined;
            case 'id': { const v = attr('id'); return v === null ? '' : v; }
            case 'className': { const v = attr('class'); return v === null ? '' : v; }
            case 'isConnected': return op(SB_CONNECTED, node) === true;
            case 'parentNode': case 'parentElement': { const p = op(SB_PARENT, node); return p >= 0 ? sibEl(doc, p) : null; }
            case 'childNodes': { const a = op(SB_CHILDREN, node) || []; return a.map(n => sibEl(doc, n)); }
            case 'children': {
                const a = op(SB_CHILDREN, node) || [];
                return a.filter(n => op(SB_TYPE, n) === 1).map(n => sibEl(doc, n));
            }
            case 'firstChild': case 'firstElementChild': { const a = op(SB_CHILDREN, node) || []; return a.length ? sibEl(doc, a[0]) : null; }
            case 'lastChild': case 'lastElementChild': { const a = op(SB_CHILDREN, node) || []; return a.length ? sibEl(doc, a[a.length - 1]) : null; }
            case 'nextSibling': case 'nextElementSibling': case 'previousSibling': case 'previousElementSibling': {
                const p = op(SB_PARENT, node);
                if (p < 0) return null;
                const a = op(SB_CHILDREN, p) || [];
                const i = a.indexOf(node);
                if (i < 0) return null;
                const j = k.startsWith('next') ? i + 1 : i - 1;
                return j >= 0 && j < a.length ? sibEl(doc, a[j]) : null;
            }
            case 'textContent': return op(SB_TEXT, node) || '';
            case 'text': case 'innerText': {   // script.text is the code; div.innerText is the rendered text (Chrome)
                const tg = String(op(SB_TAG, node) || '').toLowerCase();
                if (tg === 'script' || tg === 'style') return op(SB_TEXT, node) || '';
                if (k === 'innerText') return op(SB_TEXT, node) || '';
                return undefined;
            }
            case 'innerHTML': return op(SB_HTML, node, false) || '';
            case 'outerHTML': return op(SB_HTML, node, true) || '';
            case 'value': { const v = attr('value'); return v === null ? '' : v; }
            case 'checked': return attr('checked') !== null;
            case 'type': case 'name': case 'title': { const v = attr(k); return v === null ? '' : v; }
            case 'style': return sibStyleProxy(doc, node);
            case 'classList': return sibClassList(doc, node);
            case 'offsetWidth': case 'clientWidth': case 'scrollWidth': { const r = op(SB_RECT, node); return r ? r.width : 0; }
            case 'offsetHeight': case 'clientHeight': case 'scrollHeight': { const r = op(SB_RECT, node); return r ? r.height : 0; }
            case 'offsetLeft': { const r = op(SB_RECT, node); return r ? r.left : 0; }
            case 'offsetTop': { const r = op(SB_RECT, node); return r ? r.top : 0; }
            }
            switch (k) {
            case 'getAttribute': return nm => { const v = op(SB_GETATTR, node, String(nm)); return v === null ? null : v; };
            case 'setAttribute': return (nm, v) => { op(SB_SETATTR, node, String(nm), v === null || v === undefined ? '' : String(v)); };
            case 'removeAttribute': return nm => { op(SB_REMOVEATTR, node, String(nm)); };
            case 'hasAttribute': return nm => op(SB_HASATTR, node, String(nm)) === true;
            case 'getAttributeNames': return () => { fw('sibel.getAttributeNames — not served'); return []; };
            case 'appendChild': return c => {
                if (!c || typeof c._node !== 'number') { fw('sibel.appendChild(foreign)'); return c; }
                op(SB_APPEND, node, c._node);
                return c;
            };
            case 'insertBefore': return (c, ref) => {
                if (!c || typeof c._node !== 'number') { fw('sibel.insertBefore(foreign)'); return c; }
                op(SB_INSERTBEFORE, node, c._node, ref && typeof ref._node === 'number' ? ref._node : -1);
                return c;
            };
            case 'removeChild': return c => {
                if (!c || typeof c._node !== 'number') return c;
                op(SB_REMOVECHILD, node, c._node);
                return c;
            };
            case 'remove': return () => { const p = op(SB_PARENT, node); if (p >= 0) op(SB_REMOVECHILD, p, node); };
            case 'querySelector': return s => { const n = op(SB_QUERY, node, String(s), 0); return typeof n === 'number' && n >= 0 ? sibEl(doc, n) : null; };
            case 'querySelectorAll': return s => { const a = op(SB_QUERY, node, String(s), 1); return a || []; };
            case 'getBoundingClientRect': return () => rect();
            case 'addEventListener': return (ty) => { fw('sibel.addEventListener(' + ty + ') recorded, not delivered'); };
            case 'removeEventListener': return () => {};
            case 'focus': case 'blur': case 'click': return () => { fw('sibel.' + k + '() — not delivered'); };
            case 'contains': return () => false;
            }
            fw('sibel.' + op(SB_TAG, node) + '#' + node + '.' + String(k) + ' — not served');
            return undefined;
        },
        set(t, k, v) {
            if (typeof k !== 'string') return true;
            switch (k) {
            case 'id': case 'name': case 'title': case 'type': op(SB_SETATTR, node, k, String(v)); return true;
            case 'className': op(SB_SETATTR, node, 'class', String(v)); return true;
            case 'value': op(SB_SETATTR, node, 'value', String(v)); return true;
            case 'checked': if (v) op(SB_SETATTR, node, 'checked', ''); else op(SB_REMOVEATTR, node, 'checked'); return true;
            case 'textContent': case 'text': case 'innerText': op(SB_SETTEXT, node, v === null || v === undefined ? '' : String(v)); return true;
            case 'innerHTML': op(SB_SETHTML, node, v === null || v === undefined ? '' : String(v)); return true;
            case 'src': op(SB_SETATTR, node, 'src', v === null || v === undefined ? '' : String(v)); return true;
            case 'outerHTML': fw('sibel.outerHTML set — not served'); return true;
            case 'hidden': if (v) op(SB_SETATTR, node, 'hidden', ''); else op(SB_REMOVEATTR, node, 'hidden'); return true;
            }
            // custom properties (el._x = v): stored on the target so the get trap reads them back
            t[k] = v;
            return true;
        },
        has(t, k) { return typeof k === 'string'; }
    });
    SIBELS.set(key, el);
    return el;
}
// Is this RemoteWindow a window of OUR origin (so its own properties and intrinsics are
// readable, as in Chrome)? Own child: the frame table says so, or it is src-less/about:blank
// (which inherits the creator's origin). Sibling: its table origin. Parent/top: the ancestor
// table. Cross-origin windows stay on the small spec surface (postMessage, frames, ...).
function childSameOrigin(w) {
    try {
        let nd = -1;
        try { nd = W.nodeId(w._node); } catch (_) {}
        const e = (typeof sibEntry === 'function' && nd >= 0) ? sibEntry(2, nd) : null;
        if (e && e.origin && e.origin === location.origin) return true;
        let src = null;
        try { src = w._node && w._node.getAttribute ? w._node.getAttribute('src') : null; } catch (_) {}
        return src === null || src === '' || /^about:blank/i.test(String(src || ''));
    } catch (e) { return false; }
}
function remoteSameOrigin(w) {
    if (w._kind === 2) return childSameOrigin(w);
    if (w._kind === 3) return !!w._origin && w._origin === location.origin;
    if (FRAME_DEPTH > 0) { const a = ancEntry(w._kind === 1 ? 1 : 0); return !!(a && a.origin && a.origin === location.origin); }
    return false;
}
// A same-origin window's Function is a real intrinsic of ITS realm: Chrome creates one
// Function per global, so `child.Function !== Function` and scripts fingerprint realm
// isolation with exactly that. This is a distinct function object (one per window, like the
// eval facade below) whose toString is native and which constructs real functions here.
function remoteFunction(w) {
    if (w._fnFacade) return w._fnFacade;
    let nat = null;
    try { nat = (typeof ttNativeFn === 'function') ? ttNativeFn : null; } catch (_) {}
    if (!nat) nat = G.Function;
    const fn = function (...args) { return nat.apply(this, args); };
    try { Object.defineProperty(fn, 'name', { value: 'Function', configurable: true }); } catch (_) {}
    try { Object.defineProperty(fn, 'length', { value: 1, configurable: true }); } catch (_) {}
    try { fn.prototype = nat.prototype; } catch (_) {}
    try { fn.toString = nat.toString.bind(nat); } catch (_) {}
    hidden(w, '_fnFacade', fn);
    return fn;
}
function sibDocProxy(which, elnode, epoch) {
    const key = which + ':' + elnode + ':' + epoch;
    let doc = SIBDOCS.get(key);
    if (doc) return doc;
    const op = (o, n, a, b) => {
        sibTraceOp(which, elnode, SB_NAMES[o] || o, n, a);
        if ((o === 5 || o === 11) && typeof b === 'string') fw('sibval ' + which + ':' + elnode + ' ' + (SB_NAMES[o] || o) + ' [' + b.slice(0, 200) + ']');   // TEMP: attr/write values
        return W.sibdom(o, which, elnode, epoch, n, a === undefined ? 0 : a, b === undefined ? 0 : b);
    };
    const bodyNode = () => sibBodyProbe(which, elnode, epoch, op(SB_BODY, -1));
    doc = new Proxy({ _which: which, _elnode: elnode, _epoch: epoch, _op: op }, {
        get(t, k) {
            if (typeof k === 'symbol') return undefined;
            // state the challenge stored on this document object (doc._x = v) reads back
            if (Object.prototype.hasOwnProperty.call(t, k) && k !== '_op') return t[k];
            switch (k) {
            case '_k': return key;
            case '_op': return t._op;   // sibEl captures the dispatcher (sibdoc[...]._op — not served)
            case 'nodeType': return 9;
            case 'nodeName': return '#document';
            case 'readyState': return 'complete';
            case 'body': { const n = bodyNode(); return n >= 0 ? sibEl(doc, n) : null; }
            case 'documentElement': { const n = op(SB_ROOT, -1); return typeof n === 'number' && n >= 0 ? sibEl(doc, n) : null; }
            case 'hidden': return false;
            case 'visibilityState': case 'visibilitystate': return 'visible';
            }
            switch (k) {
            case 'getElementById': return id => { const n = op(SB_BYID, String(id)); return typeof n === 'number' && n >= 0 ? sibEl(doc, n) : null; };
            case 'querySelector': return s => { const n = op(SB_QUERY, -1, String(s), 0); return typeof n === 'number' && n >= 0 ? sibEl(doc, n) : null; };
            case 'querySelectorAll': return s => { const a = op(SB_QUERY, -1, String(s), 1); return a || []; };
            case 'createElement': return tag => { const n = op(SB_CREATE, String(tag)); return typeof n === 'number' && n >= 0 ? sibEl(doc, n) : null; };
            case 'createTextNode': return s => { const n = op(SB_CREATETEXT, String(s)); return typeof n === 'number' && n >= 0 ? sibEl(doc, n) : null; };
            case 'addEventListener': return ty => { fw('sibdoc.addEventListener(' + ty + ') recorded, not delivered'); };
            case 'removeEventListener': return () => {};
            case 'write': return s => { const n = bodyNode(); if (n >= 0) op(SB_APPENDHTML, n, String(s)); };
            case 'open': case 'close': return () => {};
            }
            fw('sibdoc[' + key + '].' + String(k) + ' — not served');
            return undefined;
        },
        has(t, k) {   // Chrome: `k in document` is true for real document members (and named elements), false otherwise —
                      // a blanket true here makes the challenge's environment probes see properties that don't exist
            if (typeof k !== 'string') return false;
            if (Object.prototype.hasOwnProperty.call(t, k)) return true;
            switch (k) {
            case '_k': case '_op': case 'nodeType': case 'nodeName': case 'readyState': case 'body':
            case 'documentElement': case 'hidden': case 'visibilityState': case 'visibilitystate':
            case 'getElementById': case 'querySelector': case 'querySelectorAll': case 'createElement':
            case 'createTextNode': case 'addEventListener': case 'removeEventListener':
            case 'write': case 'open': case 'close': return true;
            }
            return false;
        }
    });
    SIBDOCS.set(key, doc);
    return doc;
}
// A same-origin ancestor's Location: DDG's /post3.html redirect helper assigns parent.location.href.
// The assignment travels through the shell (W.frameNavigate), which resolves the ancestor slot and
// re-checks the origin; it is never a raw cross-realm write.
function frameLocURL(w, v) {
    const s = String(v);
    try {
        const a = ancEntry(w._kind === 1 ? 1 : 0);
        if (a && a.url && a.url !== 'about:blank') return new URL(s, a.url).href;
    } catch (e) { /* leave the URL as written */ }
    return s;
}
function remoteLocation(w) {
    if (w._loc) return w._loc;
    const which = w._kind === 1 ? 2 : 1;     // shell: 1 = parent, 2 = top
    const anc = () => ancEntry(w._kind === 1 ? 1 : 0);
    const nav = (v, repl) => {
        const a = anc();
        if (!a || !a.origin || a.origin !== location.origin) w._blocked('location');
        if (!W.frameNavigate(frameLocURL(w, v), !!repl, which)) w._blocked('location');
    };
    const loc = {
        get href() { const a = anc(); return a && a.url ? a.url : ''; },
        set href(v) { nav(v, false); },
        assign(v) { nav(v, false); },
        replace(v) { nav(v, true); },
        reload() { const a = anc(); nav(a && a.url ? a.url : location.href, true); },
        toString() { return this.href; }
    };
    hidden(w, '_loc', loc);
    return loc;
}
class RemoteWindow {
    constructor(tok, kind, node, origin) {
        if (tok !== REMOTE_TOKEN) illegal();
        hidden(this, '_kind', kind); hidden(this, '_node', node); hidden(this, '_origin', origin || '');
    }
    _tag() { return this._kind === 0 ? 'parent' : this._kind === 1 ? 'top' : this._kind === 3 ? 'sib#' + this._node : 'child#' + this._node; }
    _elDesc() {
        if (this._kind !== 2 || !this._node || typeof this._node.getAttribute !== 'function') return '';
        let s = '';
        try {
            const src = this._node.getAttribute('src'), nm = this._node.getAttribute('name');
            s = ' src=' + (src ? JSON.stringify(src).slice(0, 60) : '(none)');
            if (nm) s += ' name=' + JSON.stringify(nm).slice(0, 40);
            const id = this._node.id;
            if (id) s += ' id=' + JSON.stringify(String(id)).slice(0, 40);
        } catch (e) { /* the element may be stale */ }
        return s;
    }
    _blocked(k) {
        if (this._kind === 3 && this._origin && this._origin === location.origin)
            fw('sib#' + this._node + ' SAME-ORIGIN .' + k + ' wanted (bridge pending) @' + fwStack());
        else if (this._kind === 2)
            fw(this._tag() + '.' + k + ' blocked' + this._elDesc() + ' @' + fwStack());
        else fw(this._tag() + '.' + k + ' blocked @' + fwStack());
        throw new DOMException("Blocked a frame from accessing a cross-origin frame.", 'SecurityError');
    }
    postMessage(msg, opts, transfer) {
        if (arguments.length < 2) throw new TypeError("Failed to execute 'postMessage' on 'Window': 2 arguments required, but only " + arguments.length + " present.");
        // postMessage(msg), postMessage(msg, targetOrigin), postMessage(msg, [transfer]) and
        // postMessage(msg, { targetOrigin, transfer }) are all valid
        let target, list = null;
        if (Array.isArray(opts)) { list = opts; target = '/'; }
        else if (opts && typeof opts === 'object') { target = opts.targetOrigin; list = opts.transfer || transfer || null; }
        else { target = opts; list = transfer || null; }
        if (target === undefined) target = '/';
        target = String(target);
        if (target !== '*' && target !== '/') {
            let u = null;
            try { u = new URL(target); } catch (e) { /* below */ }
            if (!u || u.origin === 'null') throw new DOMException("Failed to execute 'postMessage' on 'Window': Invalid target origin '" + target + "' in a call to 'postMessage'.", 'SyntaxError');
            target = u.origin;
        } else if (target === '/') target = location.origin;
        let payload = msg;
        if (list && list.length) {
            const ids = [];
            for (const t of list) if (t instanceof MessagePort) { const id = xportLocal(t, this); if (id) ids.push(id); }
            if (ids.length) payload = { [XFER_TAG]: ids, [XDATA_TAG]: msg };
        }
        try { const ev = payload && typeof payload === 'object' ? String(payload.event || (payload[XDATA_TAG] && payload[XDATA_TAG].event) || (payload[PORT_TAG] !== undefined ? 'port:' + String(payload.event) : '?')) : typeof payload; if (ev !== '?') fw('RW-POST k=' + this._kind + '/' + this._node + ' ev=' + ev + ' to=' + String(target).slice(0, 24)); } catch (_) {}
        W.postFrameMsg(this._kind, this._node === null ? -1 : this._node, xser(payload), target);
    }
    get closed() { return false; }
    get length() {
        // window.length = the number of child frames of THAT window
        if (this._kind === 0 || this._kind === 1) return sibTable(this._kind === 1 ? 1 : 0).length;
        return 0;
    }
    get window() { return this; }
    get self() { return this; }
    get parent() { return FRAME_DEPTH > 0 ? remoteWindow(0, null) : G; }
    get top() { return FRAME_DEPTH > 0 ? remoteWindow(1, null) : G; }
    get opener() { return null; }
    get frames() { return framesRemote(this); }
    get location() {
        // same-origin ancestors can navigate themselves from this frame (DDG's post3 helper);
        // anything else keeps the spec's SecurityError
        if ((this._kind === 0 || this._kind === 1) && remoteSameOrigin(this)) return remoteLocation(this);
        return this._blocked('location');
    }
    get document() {
        // same-origin frames expose their document through the bridge; everything else stays blocked
        if (this._kind === 2 && this._node && typeof this._node.getAttribute === 'function') {
            const nd = W.nodeId(this._node);
            const e = sibEntry(2, nd);
            if (e && e.origin && e.origin === location.origin) return sibDocProxy(2, nd, e.epoch);
            fw('child#' + nd + '.document unavailable (origin=' + (e ? e.origin : 'no-slot') + ' own=' + location.origin + ')');
        }
        if (this._kind === 3 && this._origin && this._origin === location.origin) {
            const e = sibEntry(0, this._node);
            if (e && e.origin === location.origin) return sibDocProxy(0, this._node, e.epoch);
            fw('sib#' + this._node + '.document unavailable (no current table entry)');
        }
        if ((this._kind === 0 || this._kind === 1) && FRAME_DEPTH > 0) {
            // a nested frame reaching its parent/top document (a blob frame's UI writes into its parent)
            const a = ancEntry(this._kind === 1 ? 1 : 0);
            if (a && a.origin && a.origin === location.origin) return sibDocProxy(this._kind === 1 ? 4 : 3, -1, a.epoch);
            fw('RW(' + this._tag() + ').document unavailable (anc origin=' + (a ? a.origin : 'none') + ' own=' + location.origin + ')');
        }
        return this._blocked('document');
    }
    focus() {}
    blur() {}
    close() {}
}
Object.defineProperty(RemoteWindow.prototype, Symbol.toStringTag, { value: 'Window', configurable: true });
function sibRemote(node, originHint) {
    let r = SIBREMOTES.get(node);
    if (!r) {
        r = wrapRemote(new RemoteWindow(REMOTE_TOKEN, 3, node, originHint !== undefined ? originHint : sibOriginOf(node)));
        SIBREMOTES.set(node, r);
        fw('frames -> sib#' + node + ' origin=' + (r._origin || '?'));
    }
    return r;
}
function remoteWindow(kind, el) {
    if (kind === 3) return sibRemote(el);
    if (kind === 2) {
        let r = REMOTES.get(el);
        if (!r) REMOTES.set(el, r = wrapRemote(new RemoteWindow(REMOTE_TOKEN, 2, el)));
        return r;
    }
    const key = kind === 0 || FRAME_DEPTH === 1 ? PARENT_KEY : TOP_KEY;
    let r = REMOTES.get(key);
    if (!r) REMOTES.set(key, r = wrapRemote(new RemoteWindow(REMOTE_TOKEN, kind, null)));
    return r;
}
// The cross-origin window surface: another frame's window is a RemoteWindow whose own
// properties are reachable, plus the realm's intrinsics — bot-detection probes compare
// `otherWindow.JSON` / Math / Date across frames, and an undefined hole there is fatal
// to them (reCAPTCHA then calls methods on the hole). Everything else reads undefined.
const REMOTE_GLOBALS = new Set(['JSON', 'Math', 'Date', 'Object', 'Array', 'String', 'Number', 'Boolean', 'RegExp',
    'Error', 'TypeError', 'RangeError', 'SyntaxError', 'EvalError', 'URIError', 'AggregateError', 'Promise', 'Reflect',
    'Proxy', 'Symbol', 'Map', 'Set', 'WeakMap', 'WeakSet', 'WeakRef', 'ArrayBuffer', 'DataView', 'Int8Array', 'Uint8Array',
    'Uint8ClampedArray', 'Int16Array', 'Uint16Array', 'Int32Array', 'Uint32Array', 'Float32Array', 'Float64Array',
    'BigInt', 'BigInt64Array', 'BigUint64Array', 'Intl', 'TextEncoder', 'TextDecoder', 'URL', 'URLSearchParams', 'atob',
    'btoa', 'crypto', 'performance', 'navigator', 'clientInformation', 'screen', 'isSecureContext', 'ontouchstart',
    'isNaN', 'isFinite', 'parseInt', 'parseFloat',
    'encodeURI', 'encodeURIComponent', 'decodeURI', 'decodeURIComponent']);
function wrapRemote(w) {
    return new Proxy(w, {
        get(t, k, r) {
            if (typeof k === 'symbol' || k in t) return Reflect.get(t, k, r);
            if (REMOTE_GLOBALS.has(k) && G[k] !== undefined) return G[k];
            // Same-origin about:blank children have their own realm in Chrome, so console /
            // trustedTypes are real objects there; undefined here is a fingerprint mismatch.
            if (w._kind === 2 && (k === 'console' || k === 'trustedTypes') && childSameOrigin(w) && G[k] !== undefined) return G[k];
            // Same-origin child windows expose a real eval venue (an <iframe> without src is
            // about:blank and inherits the parent origin; the Turnstile VM creates one and reads
            // contentWindow.eval.toString() to fingerprint a clean realm). The bridge below is a
            // distinct function object (like Chrome's per-realm eval) whose toString is the native
            // eval string; calling it evaluates in this realm (the VM only fingerprints it).
            if (w._kind === 2 && k === 'eval') {
                const same = childSameOrigin(w);
                if (same) {
                    if (!w._evalFn) {
                        let nat = null;
                        try { nat = (typeof ttNativeEval === 'function') ? ttNativeEval : null; } catch (_) {}
                        if (!nat) nat = G.eval;
                        const fn = function (s) { return nat(String(s)); };
                        try { Object.defineProperty(fn, 'name', { value: 'eval', configurable: true }); } catch (_) {}
                        try { fn.toString = nat.toString.bind(nat); } catch (_) {}
                        hidden(w, '_evalFn', fn);
                    }
                    return w._evalFn;
                }
            }
            // A same-origin window's Function (see remoteFunction above).
            if (k === 'Function' && remoteSameOrigin(w)) return remoteFunction(w);
            // anything else is not reachable from this realm: undefined, not a throw (a
            // throw here breaks widgets that probe `frame[name]` while they set up)
            let st = '';
            if (typeof k === 'string' && fw_n < 400) {
                if (!w._stk) hidden(w, '_stk', {});
                if (!w._stk[k]) { w._stk[k] = 1; st = ' @' + fwStack(); }
            }
            fw('RW(' + (w._kind === 2 ? 'child{' + w._elDesc() + '}' : w._tag()) + ').' + String(k) + ' -> undefined' + st);
            return undefined;
        },
        has(t, k) { return k in t || (typeof k === 'string' && ((REMOTE_GLOBALS.has(k) && G[k] !== undefined) || (k === 'Function' && remoteSameOrigin(w)))); },
        set(t, k, v) { return Reflect.set(t, k, v, t); }
    });
}
// Another window's `frames`: indexed and named access to that window's child frames, from the
// shell's table (frameSiblings, refreshed before every realm run). A frame that looks itself up
// by name in an ancestor (parent.frames[window.name], which is how reCAPTCHA's bframe finds its
// own window) gets this realm's window; a named sibling gets its WindowProxy — per spec this
// works across origins (postMessage, frames, length, ...), and it is the SAME-ORIGIN case (both
// frames of a reCAPTCHA widget are google.com) that unlocks .document on it. Child windows' own
// children live in their document and stay unreachable from here.
function framesRemote(w) {
    if (w._kind === 2) {
        if (!w._frames) hidden(w, '_frames', new Proxy({}, {
            get(t, k) { if (k === 'length') return 0; if (typeof k !== 'symbol') fw('child#' + w._node + '.frames[' + String(k) + '] miss'); return undefined; },
            has(t, k) { return typeof k === 'string'; }
        }));
        return w._frames;
    }
    const which = w._kind === 1 ? 1 : 0;
    if (!w._frames) hidden(w, '_frames', new Proxy({}, {
        get(t, k) {
            if (typeof k === 'symbol') return undefined;
            const tb = sibTable(which);
            if (k === 'length') return tb.length;
            if (/^\d+$/.test(String(k))) { const e = tb[+k]; if (e) return sibRemote(e.node, e.origin); fw('frames[' + String(k) + '] miss'); return undefined; }
            if (FRAME_NAME && String(k) === FRAME_NAME) return G;
            for (const e of tb) if (e.name === String(k)) { fw('frames[' + String(k) + '] -> sib#' + e.node + ' epoch=' + e.epoch); return sibRemote(e.node, e.origin); }
            fw('frames[' + String(k) + '] miss (which=' + which + ' have[' + tb.map(x => x.name).join(',') + '])');
            return undefined;
        },
        has(t, k) { return typeof k === 'string'; }
    }));
    return w._frames;
}
const PARENT_KEY = {}, TOP_KEY = {};
// ---- MessagePort transfer across frames ------------------------------------------------
// A port cannot cross a realm boundary (separate heaps), so the far side gets a proxy and
// both ends talk through the same frame-message channel. reCAPTCHA v2's anchor handshake is
// exactly this (postMessage("recaptcha-setup", [port])); dropping the transfer list left the
// widget without a port, so it timed out and fell back to an image challenge.
const XPORT = new Map();          // id -> local end: the peer that stayed here, or a proxy
let XPORT_N = 0;
const XFER_TAG = '__okai_xfer__', XDATA_TAG = '__okai_xdata__', PORT_TAG = '__okai_port__', PDATA_TAG = '__okai_pdata__';
function xportLocal(port, dest) {
    const peer = port._peer;              // the end that stays in this realm
    if (!peer) return null;
    const id = 'x' + (++XPORT_N);
    hidden(port, '_detached', true);      // the transferred end belongs to the far side now
    hidden(peer, '_remoteId', id);
    hidden(peer, '_remoteSource', dest);
    XPORT.set(id, peer);
    return id;
}
function xportProxy(id, source) {
    const p = new MessagePort(PORT_TOKEN);
    hidden(p, '_remoteId', id);
    hidden(p, '_remoteSource', source);
    XPORT.set(id, p);
    return p;
}
function xportDeliver(id, d) {
    const p = XPORT.get(id);
    if (!p || p._closed) return;
    p._q.push(d);
    p._kick();
}
// structured clone across realms: a tagged JSON text
function xser(v) {
    let budget = 20000;
    const enc = (x, d) => {
        if (--budget < 0 || d > 200) throw new DOMException('The object could not be cloned (too large or cyclic).', 'DataCloneError');
        switch (typeof x) {
        case 'undefined': return { $: 'u' };
        case 'boolean': case 'string': return x;
        case 'number': return Number.isFinite(x) && !Object.is(x, -0) ? x : { $: 'n', v: Object.is(x, -0) ? '-0' : String(x) };
        case 'bigint': return { $: 'i', v: String(x) };
        case 'function': case 'symbol': throw new DOMException('could not be cloned.', 'DataCloneError');
        }
        if (x === null) return null;
        if (x instanceof Date) return { $: 'D', v: x.getTime() };
        if (x instanceof RegExp) return { $: 'R', s: x.source, f: x.flags };
        if (x instanceof Map) return { $: 'M', v: Array.from(x, ([k, y]) => [enc(k, d + 1), enc(y, d + 1)]) };
        if (x instanceof Set) return { $: 'S', v: Array.from(x, y => enc(y, d + 1)) };
        if (x instanceof ArrayBuffer) return { $: 'B', v: btoa(bytesToBinary(new Uint8Array(x))) };
        if (ArrayBuffer.isView(x)) return { $: 'V', t: x.constructor.name, v: btoa(bytesToBinary(new Uint8Array(x.buffer, x.byteOffset, x.byteLength))) };
        if (x instanceof Blob) return { $: 'L', t: x.type, v: btoa(bytesToBinary(x._b)) };
        if (x instanceof Error) return { $: 'E', n: x.name, m: x.message, s: x.stack };
        if (x instanceof Node || x instanceof Window) throw new DOMException('could not be cloned.', 'DataCloneError');
        if (Array.isArray(x)) { const a = []; for (let i = 0; i < x.length; i++) a.push(enc(x[i], d + 1)); return a; }
        const o = {};
        for (const k of Object.keys(x)) o[k] = enc(x[k], d + 1);
        return Object.prototype.hasOwnProperty.call(o, '$') ? { $: 'O', v: o } : o;
    };
    return JSON.stringify(enc(v, 0));
}
function xdes(text) {
    const b64 = s => { const b = atob(s), u = new Uint8Array(b.length); for (let i = 0; i < b.length; i++) u[i] = b.charCodeAt(i); return u; };
    const dec = x => {
        if (x === null || typeof x !== 'object') return x;
        if (Array.isArray(x)) return x.map(dec);
        switch (x.$) {
        case 'u': return undefined;
        case 'n': return x.v === '-0' ? -0 : +x.v;
        case 'i': return BigInt(x.v);
        case 'D': return new Date(x.v);
        case 'R': return new RegExp(x.s, x.f);
        case 'M': return new Map(x.v.map(([k, y]) => [dec(k), dec(y)]));
        case 'S': return new Set(x.v.map(dec));
        case 'B': return b64(x.v).buffer;
        case 'V': { const u = b64(x.v), C = G[x.t] || Uint8Array; return new C(u.buffer, 0, u.length / (C.BYTES_PER_ELEMENT || 1)); }
        case 'L': return new Blob([b64(x.v)], { type: x.t });
        case 'E': { const E = G[x.n] && G[x.n].prototype instanceof Error ? G[x.n] : Error; const e = new E(x.m); if (x.s) try { e.stack = x.s; } catch (_) {} return e; }
        case 'O': { const o = {}; for (const k of Object.keys(x.v)) o[k] = dec(x.v[k]); return o; }
        }
        const o = {};
        for (const k of Object.keys(x)) o[k] = dec(x[k]);
        return o;
    };
    return dec(JSON.parse(text));
}
// the shell delivers a message from another frame
function onFrameMessage(data, fromOrigin, targetOrigin, srcKind, srcEl) {
    const own = location.origin;
    if (targetOrigin !== '*' && targetOrigin !== own) return;           // addressed to another origin: dropped, as a browser does
    fw('MSG from=' + fromOrigin + ' [' + String(data).slice(0, 600) + ']');
    // a cross-frame message is dispatched by the user agent, so isTrusted must be true:
    // widget scripts (Cloudflare Turnstile) drop untrusted messages outright
    const mk = (type, init) => { const e = new MessageEvent(type, init); hidden(e, 'isTrusted', true); return e; };
    let v, ports = [];
    try { v = xdes(data); } catch (e) { dispatch(G, mk('messageerror', { origin: fromOrigin })); return; }
    try { const s = JSON.stringify(v); if (s && s.length > 400) for (let i = 0; i * 400 < Math.min(s.length, 8000); i++) W.log(1, '[MSGDUMP ' + i + '] ' + s.slice(i * 400, i * 400 + 400)); } catch (_) {}
    const source = srcKind === 2 && srcEl ? remoteWindow(2, srcEl)
                 : srcKind === 3 ? sibRemote(typeof srcEl === 'number' ? srcEl : -1)
                 : remoteWindow(0, null);
    if (v && typeof v === 'object' && !Array.isArray(v)) {
        if (Array.isArray(v[XFER_TAG])) {                       // transferred MessagePorts
            for (const id of v[XFER_TAG]) ports.push(xportProxy(String(id), source));
            v = v[XDATA_TAG];
        } else if (typeof v[PORT_TAG] === 'string') {           // a message on a transferred port
            xportDeliver(v[PORT_TAG], v[PDATA_TAG]);
            return;
        }
    }
    dispatch(G, mk('message', { data: v, origin: fromOrigin, source, ports }));
}
// contentWindow exists as soon as the element does (a browser creates the WindowProxy
// before insertion); widget scripts capture it at render time, so returning null for a
// detached iframe leaves them holding null and they drop every reply
accessor(HTMLIFrameElement.prototype, 'contentWindow', function () { return remoteWindow(2, this); });

// ---------------------------------------------------------------- IndexedDB (in memory, per origin, gone when the tab closes)
// Databases live in this realm. Transactions run their requests in order on timer ticks and finish (complete / abort) when
// nothing is queued any more. Keys are numbers, strings, Dates, ArrayBuffers and arrays of those, compared as the spec says.
const IDB_DBS = new Map();     // name -> { name, version, stores: Map(name -> store model) }
const idbType = k => typeof k === 'number' ? 1 : k instanceof Date ? 2 : typeof k === 'string' ? 3 : k instanceof ArrayBuffer || ArrayBuffer.isView(k) ? 4 : Array.isArray(k) ? 5 : 0;
function idbCmp(a, b) {
    const ta = idbType(a), tb = idbType(b);
    if (!ta || !tb) throw new DOMException('The parameter is not a valid key.', 'DataError');
    if (ta !== tb) return ta < tb ? -1 : 1;
    switch (ta) {
    case 1: return a < b ? -1 : a > b ? 1 : 0;
    case 2: { const x = a.getTime(), y = b.getTime(); return x < y ? -1 : x > y ? 1 : 0; }
    case 3: return a < b ? -1 : a > b ? 1 : 0;
    case 4: { const x = subtleBytes(a), y = subtleBytes(b), n = Math.min(x.length, y.length); for (let i = 0; i < n; i++) if (x[i] !== y[i]) return x[i] < y[i] ? -1 : 1; return x.length < y.length ? -1 : x.length > y.length ? 1 : 0; }
    default: { const n = Math.min(a.length, b.length); for (let i = 0; i < n; i++) { const c = idbCmp(a[i], b[i]); if (c) return c; } return a.length < b.length ? -1 : a.length > b.length ? 1 : 0; }
    }
}
function idbValidKey(k, throwing) {
    const t = idbType(k);
    let ok = t > 0 && !(t === 1 && k !== k) && !(t === 2 && k.getTime() !== k.getTime());
    if (ok && t === 5) ok = k.every(x => idbValidKey(x, false));
    if (!ok && throwing) throw new DOMException('The parameter is not a valid key.', 'DataError');
    return ok;
}
function idbKeyFromPath(v, path) {
    if (Array.isArray(path)) { const out = []; for (const p of path) { const k = idbKeyFromPath(v, p); if (k === undefined) return undefined; out.push(k); } return out; }
    if (path === '') return v;
    let cur = v;
    for (const part of String(path).split('.')) {
        if (cur === null || cur === undefined || (typeof cur !== 'object' && typeof cur !== 'string')) return undefined;
        if (!(part in Object(cur))) { if (part === 'length' && typeof cur === 'string') { cur = cur.length; continue; } return undefined; }
        cur = cur[part];
    }
    return cur;
}
function idbInject(v, path, key) {
    const parts = String(path).split('.');
    let cur = v;
    for (let i = 0; i < parts.length - 1; i++) { if (cur[parts[i]] === undefined) cur[parts[i]] = {}; cur = cur[parts[i]]; }
    cur[parts[parts.length - 1]] = key;
}
class IDBKeyRange {
    constructor() { illegal(); }
    static only(v) { idbValidKey(v, true); return idbMakeRange(v, v, false, false); }
    static lowerBound(v, open) { idbValidKey(v, true); return idbMakeRange(v, undefined, !!open, true); }
    static upperBound(v, open) { idbValidKey(v, true); return idbMakeRange(undefined, v, true, !!open); }
    static bound(l, u, lo, uo) {
        idbValidKey(l, true); idbValidKey(u, true);
        const c = idbCmp(l, u);
        if (c > 0 || (c === 0 && (lo || uo))) throw new DOMException('The lower key is greater than the upper key.', 'DataError');
        return idbMakeRange(l, u, !!lo, !!uo);
    }
    includes(k) { idbValidKey(k, true); return idbInRange(this, k); }
}
function idbMakeRange(lower, upper, lowerOpen, upperOpen) {
    const r = Object.create(IDBKeyRange.prototype);
    Object.defineProperties(r, { lower: { value: lower, enumerable: true }, upper: { value: upper, enumerable: true }, lowerOpen: { value: lowerOpen, enumerable: true }, upperOpen: { value: upperOpen, enumerable: true } });
    return r;
}
function idbInRange(r, k) {
    if (r === undefined || r === null) return true;
    if (r.lower !== undefined) { const c = idbCmp(k, r.lower); if (c < 0 || (c === 0 && r.lowerOpen)) return false; }
    if (r.upper !== undefined) { const c = idbCmp(k, r.upper); if (c > 0 || (c === 0 && r.upperOpen)) return false; }
    return true;
}
const idbRange = q => q === undefined || q === null ? null : q instanceof IDBKeyRange ? q : (idbValidKey(q, true), IDBKeyRange.only(q));

class IDBRequest extends EventTarget {
    constructor() { super(); this.result = undefined; this.error = null; this.source = null; this.transaction = null; this.readyState = 'pending'; this.onsuccess = null; this.onerror = null; }
}
class IDBOpenDBRequest extends IDBRequest { constructor() { super(); this.onupgradeneeded = null; this.onblocked = null; } }
defineHandlers(IDBRequest.prototype, ['success', 'error']);
defineHandlers(IDBOpenDBRequest.prototype, ['blocked', 'upgradeneeded']);

class IDBTransaction extends EventTarget {
    constructor(db, names, mode) {
        super();
        this.db = db; this.mode = mode; this.error = null; this.durability = 'default';
        hidden(this, '_aborted', false); hidden(this, '_names', names); hidden(this, '_q', []); hidden(this, '_done', false); hidden(this, '_sched', false); hidden(this, '_undo', []); hidden(this, '_active', true);
        this.oncomplete = this.onerror = this.onabort = null;
        setTimeout(() => this._kick(), 0);
    }
    get objectStoreNames() { return Object.assign(Array.from(this._names), { contains(n) { return this.includes(n); }, item(i) { return this[i] || null; } }); }
    objectStore(name) {
        if (this._done) throw new DOMException('The transaction has finished.', 'InvalidStateError');
        if (!this._names.includes(String(name))) throw new DOMException("The specified object store was not found.", 'NotFoundError');
        return new IDBObjectStore(this, this.db._m.stores.get(String(name)));
    }
    _add(req, fn) {
        if (this._done) throw new DOMException('The transaction has finished.', 'TransactionInactiveError');
        this._q.push({ req, fn });
        this._kick();
        return req;
    }
    _kick() {
        if (this._sched || this._done) return;
        this._sched = true;
        setTimeout(() => { this._sched = false; this._run(); }, 0);
    }
    _run() {
        if (this._done) return;
        const job = this._q.shift();
        if (!job) { this._finish(null); return; }
        const { req, fn } = job;
        let res, err = null;
        try { res = fn(); } catch (e) { err = e instanceof DOMException ? e : new DOMException(String(e && e.message || e), 'UnknownError'); }
        req.readyState = 'done';
        this._active = true;
        if (err) {
            req.error = err; req.result = undefined;
            const ev = new Event('error', { bubbles: true, cancelable: true });
            dispatch(req, ev);
            if (!ev.defaultPrevented) { this._abort(err); return; }
        } else {
            req.result = res;
            dispatch(req, new Event('success'));
        }
        this._active = false;
        this._kick();
    }
    _finish(err) {
        if (this._done) return;
        this._done = true;
        if (err) { for (let i = this._undo.length - 1; i >= 0; i--) this._undo[i](); this.error = err; }
        this._q.length = 0;
        dispatch(this, new Event(err === null ? 'complete' : 'abort', { bubbles: err !== null }));
        if (this._onfinish) this._onfinish();
    }
    _abort(err) {
        if (this._done) return;
        this._done = true;
        this._aborted = true;
        for (let i = this._undo.length - 1; i >= 0; i--) this._undo[i]();
        this.error = err || null;
        this._q.length = 0;
        setTimeout(() => {      // events are asynchronous: a handler assigned right after abort() still sees them
            if (err) dispatch(this, new Event('error', { bubbles: true }));
            dispatch(this, new Event('abort', { bubbles: true }));
            if (this._onfinish) this._onfinish();
        }, 0);
    }
    abort() { if (this._done) throw new DOMException('The transaction has already finished.', 'InvalidStateError'); this._abort(null); }
    commit() { if (this._done) throw new DOMException('The transaction has already finished.', 'InvalidStateError'); }
}
defineHandlers(IDBTransaction.prototype, ['abort', 'complete', 'error']);

function idbStoreModel(name, keyPath, autoInc) { return { name, keyPath, autoInc, recs: [], next: 1, indexes: new Map() }; }
// records of a store: sorted array of { k, v }; indexes: { name, keyPath, unique, multi }
const idbFind = (recs, k) => { let lo = 0, hi = recs.length; while (lo < hi) { const mid = (lo + hi) >> 1; if (idbCmp(recs[mid].k, k) < 0) lo = mid + 1; else hi = mid; } return lo; };
function idbIndexKeys(ix, v) {
    let k = idbKeyFromPath(v, ix.keyPath);
    if (k === undefined) return [];
    if (ix.multi && Array.isArray(k)) { const out = [], seen = []; for (const x of k) if (idbValidKey(x, false) && !seen.some(y => idbCmp(x, y) === 0)) { seen.push(x); out.push(x); } return out; }
    return idbValidKey(k, false) ? [k] : [];
}
class IDBObjectStore {
    constructor(tx, m) { hidden(this, '_tx', tx); hidden(this, '_m', m); this.transaction = tx; }
    get name() { return this._m.name; }
    get keyPath() { return this._m.keyPath; }
    get autoIncrement() { return this._m.autoInc; }
    get indexNames() { return Object.assign(Array.from(this._m.indexes.keys()).sort(), { contains(n) { return this.includes(n); } }); }
    _req() { const r = new IDBRequest(); r.source = this; r.transaction = this._tx; return r; }
    _write(v, key, noOverwrite) {
        const tx = this._tx, m = this._m;
        if (tx.mode === 'readonly') throw new DOMException('The transaction is read-only.', 'ReadOnlyError');
        let k = key;
        v = structuredClone(v);
        if (m.keyPath !== null) {
            if (key !== undefined) throw new DOMException('The object store uses in-line keys and the key parameter was provided.', 'DataError');
            k = idbKeyFromPath(v, m.keyPath);
            if (k === undefined) {
                if (!m.autoInc) throw new DOMException('Evaluating the object store\'s key path did not yield a value.', 'DataError');
                k = null;
            } else idbValidKey(k, true);
        } else if (key === undefined) { if (!m.autoInc) throw new DOMException('The object store uses out-of-line keys and has no key generator and the key parameter was not provided.', 'DataError'); k = null; }
        else idbValidKey(k, true);
        return tx._add(this._req(), () => {
            let kk = k, bumped = null;
            if (kk === null) { kk = m.next++; bumped = true; if (m.keyPath !== null) idbInject(v, m.keyPath, kk); }
            else if (m.autoInc && typeof kk === 'number' && kk >= m.next) { bumped = m.next; m.next = Math.floor(kk) + 1; }
            const i = idbFind(m.recs, kk), exists = i < m.recs.length && idbCmp(m.recs[i].k, kk) === 0;
            if (exists && noOverwrite) throw new DOMException('A record with the given key already exists in the object store.', 'ConstraintError');
            // unique indexes
            for (const ix of m.indexes.values()) if (ix.unique) for (const ik of idbIndexKeys(ix, v)) for (const r of m.recs) if (r.k !== (exists ? m.recs[i].k : undefined) && idbIndexKeys(ix, r.v).some(x => idbCmp(x, ik) === 0)) throw new DOMException('Unable to add key to index \'' + ix.name + '\': at least one key does not satisfy the uniqueness requirements.', 'ConstraintError');
            const prev = exists ? m.recs[i] : null;
            if (exists) m.recs[i] = { k: kk, v }; else m.recs.splice(i, 0, { k: kk, v });
            tx._undo.push(() => { const j = idbFind(m.recs, kk); if (prev) m.recs[j] = prev; else m.recs.splice(j, 1); if (bumped) m.next = Math.max(1, m.next - 1); });
            return kk;
        });
    }
    add(v, key) { return this._write(v, key, true); }
    put(v, key) { return this._write(v, key, false); }
    get(q) { const r = idbRange(q); if (!r) throw new DOMException('The parameter is not a valid key.', 'DataError'); return this._tx._add(this._req(), () => { const x = this._m.recs.find(x => idbInRange(r, x.k)); return x === undefined ? undefined : structuredClone(x.v); }); }
    getKey(q) { const r = idbRange(q); if (!r) throw new DOMException('The parameter is not a valid key.', 'DataError'); return this._tx._add(this._req(), () => { const x = this._m.recs.find(x => idbInRange(r, x.k)); return x === undefined ? undefined : x.k; }); }
    getAll(q, count) { const r = idbRange(q); return this._tx._add(this._req(), () => this._m.recs.filter(x => idbInRange(r, x.k)).slice(0, count || undefined).map(x => structuredClone(x.v))); }
    getAllKeys(q, count) { const r = idbRange(q); return this._tx._add(this._req(), () => this._m.recs.filter(x => idbInRange(r, x.k)).slice(0, count || undefined).map(x => x.k)); }
    count(q) { const r = idbRange(q); return this._tx._add(this._req(), () => this._m.recs.filter(x => idbInRange(r, x.k)).length); }
    delete(q) {
        if (this._tx.mode === 'readonly') throw new DOMException('The transaction is read-only.', 'ReadOnlyError');
        const r = idbRange(q);
        if (!r) throw new DOMException('The parameter is not a valid key.', 'DataError');
        return this._tx._add(this._req(), () => { const m = this._m, gone = m.recs.filter(x => idbInRange(r, x.k)); m.recs = m.recs.filter(x => !idbInRange(r, x.k)); this._tx._undo.push(() => { m.recs = m.recs.concat(gone).sort((a, b) => idbCmp(a.k, b.k)); }); return undefined; });
    }
    clear() {
        if (this._tx.mode === 'readonly') throw new DOMException('The transaction is read-only.', 'ReadOnlyError');
        return this._tx._add(this._req(), () => { const m = this._m, old = m.recs; m.recs = []; this._tx._undo.push(() => { m.recs = old; }); return undefined; });
    }
    openCursor(q, dir) { return this._cursor(q, dir, true, null); }
    openKeyCursor(q, dir) { return this._cursor(q, dir, false, null); }
    _cursor(q, dir, withValue, index) { return idbOpenCursor(this, this._tx, q, dir || 'next', withValue, index); }
    createIndex(name, keyPath, opts) {
        const tx = this._tx;
        if (!tx._upgrade) throw new DOMException('The database is not running a version change transaction.', 'InvalidStateError');
        name = String(name);
        if (this._m.indexes.has(name)) throw new DOMException('An index with the specified name already exists.', 'ConstraintError');
        const ix = { name, keyPath, unique: !!(opts && opts.unique), multi: !!(opts && opts.multiEntry) };
        if (ix.multi && Array.isArray(keyPath)) throw new DOMException('multiEntry cannot be used with an array key path.', 'InvalidAccessError');
        for (const r of this._m.recs) if (ix.unique) { const ks = idbIndexKeys(ix, r.v); for (const k of ks) if (this._m.recs.some(o => o !== r && idbIndexKeys(ix, o.v).some(x => idbCmp(x, k) === 0))) throw new DOMException('Unable to add key to index: uniqueness.', 'ConstraintError'); }
        this._m.indexes.set(name, ix);
        return new IDBIndex(this, ix);
    }
    index(name) { const ix = this._m.indexes.get(String(name)); if (!ix) throw new DOMException("The specified index was not found.", 'NotFoundError'); return new IDBIndex(this, ix); }
    deleteIndex(name) { if (!this._tx._upgrade) throw new DOMException('The database is not running a version change transaction.', 'InvalidStateError'); if (!this._m.indexes.delete(String(name))) throw new DOMException('The specified index was not found.', 'NotFoundError'); }
}
class IDBIndex {
    constructor(store, ix) { hidden(this, '_s', store); hidden(this, '_ix', ix); this.objectStore = store; }
    get name() { return this._ix.name; } get keyPath() { return this._ix.keyPath; } get unique() { return this._ix.unique; } get multiEntry() { return this._ix.multi; }
    _entries(r) {
        const out = [];
        for (const x of this._s._m.recs) for (const ik of idbIndexKeys(this._ix, x.v)) if (idbInRange(r, ik)) out.push({ ik, pk: x.k, v: x.v });
        out.sort((a, b) => idbCmp(a.ik, b.ik) || idbCmp(a.pk, b.pk));
        return out;
    }
    _req() { const r = new IDBRequest(); r.source = this; r.transaction = this._s._tx; return r; }
    get(q) { const r = idbRange(q); return this._s._tx._add(this._req(), () => { const e = this._entries(r)[0]; return e ? structuredClone(e.v) : undefined; }); }
    getKey(q) { const r = idbRange(q); return this._s._tx._add(this._req(), () => { const e = this._entries(r)[0]; return e ? e.pk : undefined; }); }
    getAll(q, n) { const r = idbRange(q); return this._s._tx._add(this._req(), () => this._entries(r).slice(0, n || undefined).map(e => structuredClone(e.v))); }
    getAllKeys(q, n) { const r = idbRange(q); return this._s._tx._add(this._req(), () => this._entries(r).slice(0, n || undefined).map(e => e.pk)); }
    count(q) { const r = idbRange(q); return this._s._tx._add(this._req(), () => this._entries(r).length); }
    openCursor(q, dir) { return idbOpenCursor(this._s, this._s._tx, q, dir || 'next', true, this); }
    openKeyCursor(q, dir) { return idbOpenCursor(this._s, this._s._tx, q, dir || 'next', false, this); }
}
class IDBCursor {
    constructor() { illegal(); }
    continue(key) { return this._step(key, 1); }
    advance(n) { n = Math.trunc(+n); if (!(n > 0)) throw new TypeError("Failed to execute 'advance' on 'IDBCursor': A count argument with value 0 (zero) was passed, but the count argument must be greater than zero."); return this._step(undefined, n); }
    continuePrimaryKey(key, pk) { return this._step(key, 1, pk); }
    update(v) {
        const st = this._store, c = this;
        if (st._tx.mode === 'readonly') throw new DOMException('The transaction is read-only.', 'ReadOnlyError');
        if (!this._withValue) throw new DOMException('The cursor is a key cursor.', 'InvalidStateError');
        return st._tx._add(st._req(), () => {
            const m = st._m, i = idbFind(m.recs, c._pk), old = m.recs[i];
            const nv = structuredClone(v);
            if (m.keyPath !== null && idbCmp(idbKeyFromPath(nv, m.keyPath), c._pk) !== 0) throw new DOMException('The effective key of the object does not match the cursor position.', 'DataError');
            m.recs[i] = { k: c._pk, v: nv };
            st._tx._undo.push(() => { m.recs[idbFind(m.recs, c._pk)] = old; });
            return c._pk;
        });
    }
    delete() {
        const st = this._store, c = this;
        if (st._tx.mode === 'readonly') throw new DOMException('The transaction is read-only.', 'ReadOnlyError');
        return st._tx._add(st._req(), () => { const m = st._m, i = idbFind(m.recs, c._pk); const old = m.recs[i]; m.recs.splice(i, 1); st._tx._undo.push(() => { m.recs.splice(idbFind(m.recs, c._pk), 0, old); }); return undefined; });
    }
}
function idbOpenCursor(store, tx, q, dir, withValue, index) {
    const r = idbRange(q), req = new IDBRequest();
    req.source = index || store; req.transaction = tx;
    const prev = dir === 'prev' || dir === 'prevunique', uniq = dir === 'nextunique' || dir === 'prevunique';
    const list = () => {
        if (index) return index._entries(r).map(e => ({ k: e.ik, pk: e.pk, v: e.v }));
        return store._m.recs.filter(x => idbInRange(r, x.k)).map(x => ({ k: x.k, pk: x.k, v: x.v }));
    };
    let snapshot = null, pos = -1;
    const cursor = Object.create(IDBCursor.prototype);
    hidden(cursor, '_store', store); hidden(cursor, '_withValue', withValue);
    cursor.source = index || store; cursor.direction = dir;
    const place = () => {
        if (pos < 0 || pos >= snapshot.length) { req.result = null; return false; }
        const e = snapshot[pos];
        hidden(cursor, '_pk', e.pk);
        Object.defineProperty(cursor, 'key', { value: e.k, configurable: true, enumerable: true });
        Object.defineProperty(cursor, 'primaryKey', { value: e.pk, configurable: true, enumerable: true });
        if (withValue) Object.defineProperty(cursor, 'value', { value: structuredClone(e.v), configurable: true, enumerable: true });
        req.result = cursor;
        return true;
    };
    hidden(cursor, '_step', (key, n, pk) => {
        if (snapshot === null || pos < 0) throw new DOMException('The cursor is being iterated or has iterated past its end.', 'InvalidStateError');
        hidden(cursor, '_busy', true);
        req.readyState = 'pending';
        tx._add(req, () => {
            const startKey = snapshot[pos].k;
            for (let step = 0; step < n; step++) {
                do { pos += 1; } while (pos >= 0 && pos < snapshot.length && ((uniq && idbCmp(snapshot[pos].k, startKey) === 0) || (key !== undefined && (prev ? idbCmp(snapshot[pos].k, key) > 0 : idbCmp(snapshot[pos].k, key) < 0)) ));
                if (pos < 0 || pos >= snapshot.length) break;
            }
            if (!place()) pos = -2;
            return req.result;
        });
        return undefined;
    });
    tx._add(req, () => {
        snapshot = list();
        if (prev) snapshot.reverse();
        pos = 0;
        if (uniq) { const seen = []; snapshot = snapshot.filter(e => { if (seen.some(k => idbCmp(k, e.k) === 0)) return false; seen.push(e.k); return true; }); }
        if (!place()) pos = -2;
        return req.result;
    });
    return req;
}
class IDBDatabase extends EventTarget {
    constructor(m) {
        super();
        hidden(this, '_m', m); hidden(this, '_closed', false); hidden(this, '_open', new Set());
        this.onabort = this.onclose = this.onerror = this.onversionchange = null;
    }
    get name() { return this._m.name; } get version() { return this._m.version; }
    get objectStoreNames() { return Object.assign(Array.from(this._m.stores.keys()).sort(), { contains(n) { return this.includes(n); }, item(i) { return this[i] || null; } }); }
    createObjectStore(name, opts) {
        const tx = this._upgradeTx;
        if (!tx || tx._done) throw new DOMException('The database is not running a version change transaction.', 'InvalidStateError');
        name = String(name);
        if (this._m.stores.has(name)) throw new DOMException('A store with the specified name already exists.', 'ConstraintError');
        const kp = opts && opts.keyPath !== undefined && opts.keyPath !== null ? opts.keyPath : null, ai = !!(opts && opts.autoIncrement);
        if (ai && (kp === '' || Array.isArray(kp))) throw new DOMException('The autoIncrement option was set but the keyPath is empty or an array.', 'InvalidAccessError');
        const m = idbStoreModel(name, kp, ai);
        this._m.stores.set(name, m);
        tx._names.push(name);
        return new IDBObjectStore(tx, m);
    }
    deleteObjectStore(name) {
        const tx = this._upgradeTx;
        if (!tx || tx._done) throw new DOMException('The database is not running a version change transaction.', 'InvalidStateError');
        if (!this._m.stores.delete(String(name))) throw new DOMException('The specified object store was not found.', 'NotFoundError');
        tx._names.splice(tx._names.indexOf(String(name)), 1);
    }
    transaction(names, mode) {
        if (this._closed) throw new DOMException('The database connection is closing.', 'InvalidStateError');
        names = Array.isArray(names) ? names.map(String) : [String(names)];
        if (!names.length) throw new DOMException('The storeNames parameter was empty.', 'InvalidAccessError');
        for (const n of names) if (!this._m.stores.has(n)) throw new DOMException("One of the specified object stores was not found.", 'NotFoundError');
        const tx = new IDBTransaction(this, names, mode || 'readonly');
        this._open.add(tx);
        tx._onfinish = () => this._open.delete(tx);
        return tx;
    }
    close() { this._closed = true; }
}
defineHandlers(IDBDatabase.prototype, ['abort', 'close', 'error', 'versionchange']);
class IDBFactory {
    constructor() { illegal(); }
    open(name, version) {
        name = String(name);
        if (version !== undefined && (!(+version >= 1) || !Number.isFinite(+version))) throw new TypeError("Failed to execute 'open' on 'IDBFactory': The version provided must be a positive integer.");
        const req = new IDBOpenDBRequest();
        setTimeout(() => {
            let m = IDB_DBS.get(name);
            const want = version === undefined ? (m ? m.version : 1) : Math.floor(+version);
            if (m && want < m.version) {
                req.error = new DOMException('The requested version (' + want + ') is less than the existing version (' + m.version + ').', 'VersionError');
                req.readyState = 'done';
                dispatch(req, new Event('error', { bubbles: true, cancelable: true }));
                return;
            }
            const created = !m;
            if (!m) { m = { name, version: 0, stores: new Map(), conns: new Set() }; IDB_DBS.set(name, m); }
            const db = new IDBDatabase(m);
            const finish = () => { m.conns.add(db); req.result = db; req.readyState = 'done'; dispatch(req, new Event('success')); };
            if (want > m.version) {
                const old = m.version;
                for (const c of m.conns) if (!c._closed && c.onversionchange) { try { c.onversionchange(Object.assign(new Event('versionchange'), { oldVersion: old, newVersion: want })); } catch (e) { report(e); } }
                const tx = new IDBTransaction(db, Array.from(m.stores.keys()), 'versionchange');
                tx._upgrade = true; db._upgradeTx = tx;
                const snapshot = JSON.stringify([old]);
                void snapshot;
                m.version = want;
                req.result = db; req.readyState = 'done'; req.transaction = tx;
                const ev = Object.assign(new Event('upgradeneeded'), { oldVersion: old, newVersion: want });
                try { dispatch(req, ev); } catch (e) { report(e, 'upgradeneeded'); }
                tx._onfinish = () => {
                    db._upgradeTx = null; req.transaction = null;
                    if (tx.error !== null || tx._aborted) { if (created) IDB_DBS.delete(name); else m.version = old; req.result = undefined; req.error = new DOMException('The upgrade transaction was aborted.', 'AbortError'); dispatch(req, new Event('error', { bubbles: true })); }
                    else finish();
                };
                tx._kick();
                if (tx._q.length === 0) setTimeout(() => tx._kick(), 0);
                return;
            }
            finish();
        }, 0);
        return req;
    }
    deleteDatabase(name) {
        name = String(name);
        const req = new IDBOpenDBRequest();
        setTimeout(() => {
            const m = IDB_DBS.get(name), old = m ? m.version : 0;
            if (m) { for (const c of m.conns) c._closed = true; IDB_DBS.delete(name); }
            req.result = undefined; req.readyState = 'done';
            dispatch(req, Object.assign(new Event('success'), { oldVersion: old, newVersion: null }));
        }, 0);
        return req;
    }
    databases() { return Promise.resolve(Array.from(IDB_DBS.values(), m => ({ name: m.name, version: m.version }))); }
    cmp(a, b) { idbValidKey(a, true); idbValidKey(b, true); return idbCmp(a, b); }
}
const indexedDBInstance = Object.create(IDBFactory.prototype);
for (const C of [IDBKeyRange, IDBRequest, IDBOpenDBRequest, IDBTransaction, IDBObjectStore, IDBIndex, IDBCursor, IDBDatabase, IDBFactory])
    Object.defineProperty(G, C.name, { value: C, writable: true, configurable: true, enumerable: false });
Object.defineProperty(G, 'indexedDB', { value: indexedDBInstance, writable: true, configurable: true, enumerable: true });
Object.defineProperty(G, 'IDBCursorWithValue', { value: IDBCursor, writable: true, configurable: true, enumerable: false });

// ---------------------------------------------------------------- Cache API (in memory) and WakeLock
const CACHES = new Map();      // cache name -> Cache
const cacheKey = (req, ignoreSearch) => {
    const u = new URL(req instanceof Request ? req.url : String(req), location.href);
    if (ignoreSearch) u.search = '';
    u.hash = '';
    return u.href;
};
class Cache {
    constructor() { illegal(); }
    _find(req, opts) {
        const method = req instanceof Request ? req.method : 'GET';
        if (method !== 'GET' && !(opts && opts.ignoreMethod)) return [];
        const k = cacheKey(req, opts && opts.ignoreSearch);
        return this._e.filter(e => (opts && opts.ignoreSearch ? cacheKey(e.url, true) : e.url) === k);
    }
    match(req, opts) { const m = this._find(req, opts)[0]; return Promise.resolve(m ? m.res.clone() : undefined); }
    matchAll(req, opts) { return Promise.resolve(req === undefined ? this._e.map(e => e.res.clone()) : this._find(req, opts).map(e => e.res.clone())); }
    add(req) { return this.addAll([req]); }
    addAll(reqs) {
        return Promise.all(Array.from(reqs, r => fetch(r).then(res => { if (!res.ok) throw new TypeError('Request failed'); return this.put(r, res); }))).then(() => undefined);
    }
    put(req, res) {
        if (!(res instanceof Response)) return Promise.reject(new TypeError("Failed to execute 'put' on 'Cache': parameter 2 is not of type 'Response'."));
        const method = req instanceof Request ? req.method : 'GET';
        if (method !== 'GET') return Promise.reject(new TypeError("Failed to execute 'put' on 'Cache': Request method '" + method + "' is unsupported"));
        const url = cacheKey(req, false);
        this._e = this._e.filter(e => e.url !== url);
        this._e.push({ url, req: req instanceof Request ? req : new Request(url), res: res.clone() });
        return Promise.resolve();
    }
    delete(req, opts) { const hit = this._find(req, opts); this._e = this._e.filter(e => !hit.includes(e)); return Promise.resolve(hit.length > 0); }
    keys(req, opts) { return Promise.resolve(req === undefined ? this._e.map(e => e.req) : this._find(req, opts).map(e => e.req)); }
}
class CacheStorage {
    constructor() { illegal(); }
    open(name) {
        name = String(name);
        let c = CACHES.get(name);
        if (!c) { c = Object.create(Cache.prototype); hidden(c, '_e', []); CACHES.set(name, c); }
        return Promise.resolve(c);
    }
    has(name) { return Promise.resolve(CACHES.has(String(name))); }
    delete(name) { return Promise.resolve(CACHES.delete(String(name))); }
    keys() { return Promise.resolve(Array.from(CACHES.keys())); }
    match(req, opts) {
        for (const c of CACHES.values()) { const m = c._find(req, opts)[0]; if (m) return Promise.resolve(m.res.clone()); }
        return Promise.resolve(undefined);
    }
}
class WakeLockSentinel extends EventTarget {
    constructor() { illegal(); }
    get released() { return this._rel; }
    get type() { return this._type; }
    release() { if (!this._rel) { this._rel = true; dispatch(this, new Event('release')); } return Promise.resolve(); }
}
{
    const wl = {
        request(type) {
            if (type !== undefined && type !== 'screen') return Promise.reject(new TypeError("The provided value '" + type + "' is not a valid enum value of type WakeLockType."));
            const s = Object.create(WakeLockSentinel.prototype);
            hidden(s, '_rel', false); hidden(s, '_type', 'screen');
            return Promise.resolve(s);
        },
    };
    idlGet(Navigator.prototype, 'wakeLock', () => wl);
}
for (const C of [Cache, CacheStorage, WakeLockSentinel]) Object.defineProperty(G, C.name, { value: C, writable: true, configurable: true, enumerable: false });
Object.defineProperty(G, 'caches', { value: Object.create(CacheStorage.prototype), writable: true, configurable: true, enumerable: true });

// ---------------------------------------------------------------- WebAssembly (core in wasm.c, natives in wjs_wasm.c)
// MVP + sign-extension, saturating float-to-int, multi-value, bulk memory, reference types. No SIMD, threads, exceptions,
// tail calls, memory64 or GC: such modules fail to compile with a CompileError, as in an older browser.
const WA_KIND_NAMES = ['function', 'table', 'memory', 'global'];
class WACompileError extends Error { constructor(m) { super(m); Object.defineProperty(this, 'name', { value: 'CompileError', configurable: true, writable: true }); } }
class WALinkError extends Error { constructor(m) { super(m); Object.defineProperty(this, 'name', { value: 'LinkError', configurable: true, writable: true }); } }
class WARuntimeError extends Error { constructor(m) { super(m); Object.defineProperty(this, 'name', { value: 'RuntimeError', configurable: true, writable: true }); } }
const waBytes = (src, what) => {
    let u8;
    if (src instanceof ArrayBuffer) u8 = new Uint8Array(src);
    else if (ArrayBuffer.isView(src)) u8 = new Uint8Array(src.buffer, src.byteOffset, src.byteLength);
    else throw new TypeError(what + ': Argument 0 must be a buffer source');
    return u8.slice().buffer;
};
const EXTERNS = [null];               // externref values by handle (never released: references are small and pages short-lived)
const EXTERN_IDS = new Map();
const waExtern = v => { if (v === null) return 0; if (EXTERN_IDS.has(v)) return EXTERN_IDS.get(v); EXTERNS.push(v); if (typeof v !== 'object' && typeof v !== 'function') EXTERN_IDS.set(v, EXTERNS.length - 1); return EXTERNS.length - 1; };
const FN_OF = new WeakMap();          // exported wasm function -> fn id
const FN_OBJ = new Map();             // fn id -> exported function object
const HOSTS = [];                     // host function table of the interpreter: { fn, params, results }
function waToBigInt(v) {
    if (typeof v === 'bigint') return v;
    if (typeof v === 'boolean') return v ? 1n : 0n;
    if (typeof v === 'string') { try { return BigInt(v); } catch (e) { throw new SyntaxError("Cannot convert " + v + " to a BigInt"); } }
    throw new TypeError('Cannot convert ' + String(v) + ' to a BigInt');
}
// ToWebAssemblyValue: write one JS value into slot i of a DataView
function waPut(dv, i, ch, v) {
    const o = i * 8;
    switch (ch) {
    case 'i': dv.setInt32(o, v | 0, true); break;
    case 'I': dv.setBigInt64(o, BigInt.asIntN(64, waToBigInt(v)), true); break;
    case 'f': dv.setFloat32(o, +v, true); break;
    case 'F': dv.setFloat64(o, +v, true); break;
    case 'r': {
        if (v === null) { dv.setUint32(o, 0, true); break; }
        const id = typeof v === 'function' ? FN_OF.get(v) : undefined;
        if (id === undefined) throw new TypeError('WebAssembly: function-typed values must be null or an exported WebAssembly function');
        dv.setUint32(o, id, true);
        break;
    }
    default: dv.setUint32(o, waExtern(v), true);
    }
}
function waGet(dv, i, ch) {
    const o = i * 8;
    switch (ch) {
    case 'i': return dv.getInt32(o, true);
    case 'I': return dv.getBigInt64(o, true);
    case 'f': return dv.getFloat32(o, true);
    case 'F': return dv.getFloat64(o, true);
    case 'r': { const id = dv.getUint32(o, true); return id ? wrapWasmFn(id) : null; }
    default: { const h = dv.getUint32(o, true); return EXTERNS[h]; }
    }
}
function wrapWasmFn(id, nameIdx) {
    let f = FN_OBJ.get(id);
    if (f) return f;
    const sig = W.wasmFnSig(id), gt = sig.indexOf('>');
    const params = sig.slice(0, gt), results = sig.slice(gt + 1);
    f = function (...args) {
        const buf = new ArrayBuffer(Math.max(8, params.length * 8)), dv = new DataView(buf);
        for (let i = 0; i < params.length; i++) waPut(dv, i, params[i], args[i]);
        const r = W.wasmCall(id, buf);
        if (typeof r === 'string') { if (r === 'call stack exhausted') throw new RangeError('Maximum call stack size exceeded'); throw new WARuntimeError(r); }
        if (!results.length) return undefined;
        const rv = new DataView(r);
        if (results.length === 1) return waGet(rv, 0, results[0]);
        const out = [];
        for (let i = 0; i < results.length; i++) out.push(waGet(rv, i, results[i]));
        return out;
    };
    Object.defineProperty(f, 'name', { value: String(nameIdx === undefined ? id : nameIdx), configurable: true });
    Object.defineProperty(f, 'length', { value: params.length, configurable: true });
    FN_OF.set(f, id);
    FN_OBJ.set(id, f);
    return f;
}
let waHostSet = false;
const waHost = (hostId, argBuf) => {
    const h = HOSTS[hostId];
    const dv = new DataView(argBuf);
    const args = [];
    for (let i = 0; i < h.params.length; i++) args.push(waGet(dv, i, h.params[i]));
    const r = h.fn(...args);
    const n = h.results.length;
    if (!n) return undefined;
    const buf = new ArrayBuffer(n * 8), out = new DataView(buf);
    if (n === 1) waPut(out, 0, h.results[0], r);
    else {
        if (r === null || r === undefined || typeof r[Symbol.iterator] !== 'function') throw new TypeError('multi-value host function must return an iterable');
        const vals = Array.from(r);
        if (vals.length !== n) throw new TypeError('multi-value host function returned ' + vals.length + ' values, expected ' + n);
        for (let i = 0; i < n; i++) waPut(out, i, h.results[i], vals[i]);
    }
    return buf;
};
function waEnsure() { if (!waHostSet) { waHostSet = true; W.wasmSetHost(waHost); } }
const waU32 = (v, what) => { const n = Number(v); if (!Number.isFinite(n) || n < 0 || n > 4294967295) throw new TypeError(what + ': value ' + String(v) + ' is out of range for an unsigned 32-bit integer'); return Math.trunc(n); };
const WA_TOKEN = {};
const MEM_OBJ = new Map(), TAB_OBJ = new Map(), GLOB_OBJ = new Map();
class WAMemory {
    constructor(desc, tok) {
        if (tok === WA_TOKEN) { hidden(this, '_id', desc); return; }
        if (desc === null || typeof desc !== 'object') throw new TypeError("WebAssembly.Memory(): Argument 0 must be a memory descriptor");
        const init = desc.initial !== undefined ? desc.initial : desc.minimum;
        if (init === undefined) throw new TypeError("WebAssembly.Memory(): Property 'initial' is required");
        const max = desc.maximum === undefined ? -1 : +desc.maximum;
        if (!(+init >= 0) || +init > 65536 || (max >= 0 && (max < +init || max > 65536))) throw new RangeError("WebAssembly.Memory(): Property 'initial': value " + init + " is above the upper bound 65536");
        waEnsure();
        const id = W.wasmMemNew(+init >>> 0, max);
        if (!id) throw new RangeError('WebAssembly.Memory(): could not allocate memory');
        hidden(this, '_id', id);
        MEM_OBJ.set(id, this);
    }
    get buffer() { return W.wasmMemBuf(this._id); }
    grow(delta) {
        const r = W.wasmMemGrow(this._id, waU32(delta, 'WebAssembly.Memory.grow()'));
        if (r < 0) throw new RangeError('WebAssembly.Memory.grow(): Maximum memory size exceeded');
        return r;
    }
}
const memObj = id => { let m = MEM_OBJ.get(id); if (!m) { m = new WAMemory(id, WA_TOKEN); MEM_OBJ.set(id, m); } return m; };
const waRefChar = e => e === 'anyfunc' || e === 'funcref' ? 'r' : e === 'externref' ? 'e' : null;
class WATable {
    constructor(desc, init, tok) {
        if (tok === WA_TOKEN) { hidden(this, '_id', desc); return; }
        if (desc === null || typeof desc !== 'object') throw new TypeError("WebAssembly.Table(): Argument 0 must be a table descriptor");
        const ch = waRefChar(desc.element);
        if (!ch) throw new TypeError("WebAssembly.Table(): Descriptor property 'element' must be 'anyfunc' or 'externref'");
        const initial = desc.initial !== undefined ? desc.initial : desc.minimum;
        if (initial === undefined) throw new TypeError("WebAssembly.Table(): Property 'initial' is required");
        const max = desc.maximum === undefined ? -1 : +desc.maximum;
        if (!(+initial >= 0) || +initial > 10000000 || (max >= 0 && max < +initial)) throw new RangeError("WebAssembly.Table(): Property 'initial' is out of range");
        let v = 0;
        if (init !== undefined) { const b = new ArrayBuffer(8), dv = new DataView(b); waPut(dv, 0, ch, init); v = dv.getUint32(0, true); }
        else if (ch === 'e') v = waExtern(undefined);
        waEnsure();
        const id = W.wasmTabNew(ch, +initial >>> 0, max, v);
        if (!id) throw new RangeError('WebAssembly.Table(): could not allocate the table');
        hidden(this, '_id', id);
        TAB_OBJ.set(id, this);
    }
    get length() { return W.wasmTabLen(this._id); }
    get(i) {
        const info = W.wasmTabInfo(this._id), v = W.wasmTabGet(this._id, waU32(i, 'WebAssembly.Table.get()'));
        if (v < 0) throw new RangeError('WebAssembly.Table.get(): invalid address ' + i + ' in ' + (info[0] === 'r' ? 'funcref' : 'externref') + ' table of size ' + info[1]);
        return info[0] === 'r' ? (v ? wrapWasmFn(v) : null) : EXTERNS[v];
    }
    set(i, v) {
        i = waU32(i, 'WebAssembly.Table.set()');
        const info = W.wasmTabInfo(this._id);
        let slot = 0;
        if (arguments.length < 2 && info[0] === 'e') v = undefined;
        if (!(info[0] === 'r' && (v === null || v === undefined))) { const b = new ArrayBuffer(8), dv = new DataView(b); waPut(dv, 0, info[0], v === undefined && info[0] === 'r' ? null : v); slot = dv.getUint32(0, true); }
        if (!W.wasmTabSet(this._id, waU32(i, 'WebAssembly.Table.set()'), slot)) throw new RangeError('WebAssembly.Table.set(): invalid address ' + i + ' in table of size ' + info[1]);
    }
    grow(delta, init) {
        const info = W.wasmTabInfo(this._id);
        let slot = 0;
        if (init !== undefined) { const b = new ArrayBuffer(8), dv = new DataView(b); waPut(dv, 0, info[0], init); slot = dv.getUint32(0, true); }
        const r = W.wasmTabGrow(this._id, waU32(delta, 'WebAssembly.Table.grow()'), slot);
        if (r < 0) throw new RangeError('WebAssembly.Table.grow(): failed to grow table by ' + delta);
        return r;
    }
}
const tabObj = id => { let t = TAB_OBJ.get(id); if (!t) { t = new WATable(id, undefined, WA_TOKEN); TAB_OBJ.set(id, t); } return t; };
const WA_TYPES = { i32: 'i', i64: 'I', f32: 'f', f64: 'F', anyfunc: 'r', funcref: 'r', externref: 'e' };
const WA_TYPE_NAMES = { i: 'i32', I: 'i64', f: 'f32', F: 'f64', r: 'anyfunc', e: 'externref' };
class WAGlobal {
    constructor(desc, v, tok) {
        if (tok === WA_TOKEN) { hidden(this, '_id', desc); return; }
        if (desc === null || typeof desc !== 'object') throw new TypeError("WebAssembly.Global(): Argument 0 must be a global descriptor");
        const ch = WA_TYPES[desc.value];
        if (!ch) throw new TypeError("WebAssembly.Global(): Descriptor property 'value' must be a WebAssembly type");
        const buf = new ArrayBuffer(8), dv = new DataView(buf);
        if (v === undefined) { if (ch === 'e') waPut(dv, 0, 'e', undefined); else if (ch === 'I') dv.setBigInt64(0, 0n, true); else waPut(dv, 0, ch, ch === 'r' ? null : 0); }
        else waPut(dv, 0, ch, v);
        waEnsure();
        const id = W.wasmGlobNew(ch, !!desc.mutable, buf);
        if (!id) throw new RangeError('WebAssembly.Global(): could not allocate the global');
        hidden(this, '_id', id);
        GLOB_OBJ.set(id, this);
    }
    get value() { const info = W.wasmGlobInfo(this._id); return waGet(new DataView(W.wasmGlobGet(this._id)), 0, info[0]); }
    set value(v) {
        const info = W.wasmGlobInfo(this._id);
        if (!info[1]) throw new TypeError("WebAssembly.Global.value: Can't set the value of an immutable global.");
        const b = new ArrayBuffer(8);
        waPut(new DataView(b), 0, info[0], v);
        W.wasmGlobSet(this._id, b);
    }
    valueOf() { return this.value; }
}
const globObj = id => { let g = GLOB_OBJ.get(id); if (!g) { g = new WAGlobal(id, undefined, WA_TOKEN); GLOB_OBJ.set(id, g); } return g; };
for (const [C, n] of [[WAMemory, 'WebAssembly.Memory'], [WATable, 'WebAssembly.Table'], [WAGlobal, 'WebAssembly.Global']])
    Object.defineProperty(C.prototype, Symbol.toStringTag, { value: n, configurable: true });
class WAModule {
    constructor(bytes) {
        if (arguments.length === 0) throw new TypeError('WebAssembly.Module(): Argument 0 must be a buffer source');
        waEnsure();
        const r = W.wasmModule(waBytes(bytes, 'WebAssembly.Module()'));
        if (typeof r === 'string') throw new WACompileError('WebAssembly.Module(): ' + r);
        hidden(this, '_id', r);
    }
    static exports(m) { if (!(m instanceof WAModule)) throw new TypeError('WebAssembly.Module.exports(): Argument 0 must be a WebAssembly.Module'); return W.wasmExports(m._id).map(e => ({ name: e[0], kind: WA_KIND_NAMES[e[1]] })); }
    static imports(m) { if (!(m instanceof WAModule)) throw new TypeError('WebAssembly.Module.imports(): Argument 0 must be a WebAssembly.Module'); return W.wasmImports(m._id).map(e => ({ module: e[0], name: e[1], kind: WA_KIND_NAMES[e[2]] })); }
    static customSections(m, name) { if (!(m instanceof WAModule)) throw new TypeError('WebAssembly.Module.customSections(): Argument 0 must be a WebAssembly.Module'); if (name === undefined) throw new TypeError('WebAssembly.Module.customSections(): Argument 1 is required'); return W.wasmCustom(m._id, String(name)); }
}
Object.defineProperty(WAModule.prototype, Symbol.toStringTag, { value: 'WebAssembly.Module', configurable: true });
function waInstantiate(mod, importObject, ctx) {
    const imps = W.wasmImports(mod._id), ids = [];
    if (imps.length && (importObject === undefined || importObject === null || typeof importObject !== 'object')) throw new TypeError(ctx + ': Imports argument must be present and must be an object');
    imps.forEach((im, i) => {
        const [modName, name, kind] = im;
        const ns = importObject[modName];
        const where = ctx + ': Import #' + i + ' module="' + modName + '"';
        if (ns === null || (typeof ns !== 'object' && typeof ns !== 'function')) throw new TypeError(where + ': module is not an object or function');
        const v = ns[name];
        const w2 = where + ' ' + (kind === 0 ? 'function' : WA_KIND_NAMES[kind]) + '="' + name + '"';
        if (kind === 0) {
            if (typeof v !== 'function') throw new WALinkError(w2 + ': function import requires a callable');
            if (FN_OF.has(v)) { ids.push(FN_OF.get(v)); return; }
            const sig = im[3], gt = sig.indexOf('>');
            HOSTS.push({ fn: v, params: sig.slice(0, gt), results: sig.slice(gt + 1) });
            const fid = W.wasmHostFn(sig, HOSTS.length - 1);
            if (!fid) throw new WARuntimeError('out of memory');
            ids.push(fid);
        } else if (kind === 1) {
            if (!(v instanceof WATable)) throw new WALinkError(w2 + ': table import requires a WebAssembly.Table');
            ids.push(v._id);
        } else if (kind === 2) {
            if (!(v instanceof WAMemory)) throw new WALinkError(w2 + ': memory import must be a WebAssembly.Memory object');
            ids.push(v._id);
        } else {
            const ch = im[3], mut = im[4];
            if (v instanceof WAGlobal) ids.push(v._id);
            else {
                if (mut) throw new WALinkError(w2 + ': imported mutable global must be a WebAssembly.Global object');
                if (ch === 'I' && typeof v !== 'bigint') throw new WALinkError(w2 + ': global import must be a BigInt');
                if ((ch === 'i' || ch === 'f' || ch === 'F') && typeof v !== 'number') throw new WALinkError(w2 + ': global import must be a number');
                const b = new ArrayBuffer(8);
                waPut(new DataView(b), 0, ch, v);
                const gid = W.wasmGlobNew(ch, false, b);
                ids.push(gid);
            }
        }
    });
    const r = W.wasmInstantiate(mod._id, ids);
    if (r[0] === '1') throw new WALinkError(ctx + ': ' + r[1]);
    if (r[0] === '2') throw new WARuntimeError(ctx + ': ' + r[1]);
    const exports = Object.create(null);
    for (const e of r[1]) {
        let v;
        if (e[1] === 0) v = wrapWasmFn(e[2], e[4]);
        else if (e[1] === 1) v = tabObj(e[2]);
        else if (e[1] === 2) v = memObj(e[2]);
        else v = globObj(e[2]);
        Object.defineProperty(exports, e[0], { value: v, enumerable: true, writable: false, configurable: false });
    }
    Object.freeze(exports);
    return exports;
}
class WAInstance {
    constructor(module, importObject) {
        if (!(module instanceof WAModule)) throw new TypeError('WebAssembly.Instance(): Argument 0 must be a WebAssembly.Module');
        const exports = waInstantiate(module, importObject, 'WebAssembly.Instance()');
        Object.defineProperty(this, 'exports', { value: exports, enumerable: true, configurable: true, writable: false });
    }
}
Object.defineProperty(WAInstance.prototype, Symbol.toStringTag, { value: 'WebAssembly.Instance', configurable: true });
const WebAssemblyNS = {
    Module: WAModule, Instance: WAInstance, Memory: WAMemory, Table: WATable, Global: WAGlobal,
    CompileError: WACompileError, LinkError: WALinkError, RuntimeError: WARuntimeError,
    validate(bytes) {
        waEnsure();
        const r = W.wasmModule(waBytes(bytes, 'WebAssembly.validate()'));
        return typeof r !== 'string';
    },
    compile(bytes) { return new Promise((res, rej) => { try { res(new WAModule(bytes)); } catch (e) { rej(e); } }); },
    instantiate(src, imports) {
        return new Promise((res, rej) => {
            setTimeout(() => {
                try {
                    if (src instanceof WAModule) { res(new WAInstance(src, imports)); return; }
                    const module = new WAModule(src);
                    res({ module, instance: new WAInstance(module, imports) });
                } catch (e) { rej(e); }
            }, 0);
        });
    },
    compileStreaming(source) {
        return Promise.resolve(source).then(resp => {
            if (!(resp instanceof Response)) throw new TypeError('WebAssembly.compileStreaming(): Argument 0 must be a Response or a Promise for a Response');
            if (!/^application\/wasm(;|$)/i.test(resp.headers.get('content-type') || '')) throw new TypeError("WebAssembly.compileStreaming(): Incorrect response MIME type. Expected 'application/wasm'.");
            return resp.arrayBuffer().then(b => new WAModule(b));
        });
    },
    instantiateStreaming(source, imports) {
        return WebAssemblyNS.compileStreaming(source).then(module => ({ module, instance: new WAInstance(module, imports) }));
    },
};
Object.defineProperty(WebAssemblyNS, Symbol.toStringTag, { value: 'WebAssembly', configurable: true });
for (const k of Object.keys(WebAssemblyNS)) Object.defineProperty(WebAssemblyNS, k, { enumerable: false });
const nameOf = { Module: 'Module', Instance: 'Instance', Memory: 'Memory', Table: 'Table', Global: 'Global', CompileError: 'CompileError', LinkError: 'LinkError', RuntimeError: 'RuntimeError' };
for (const k of Object.keys(nameOf)) Object.defineProperty(WebAssemblyNS[k], 'name', { value: nameOf[k], configurable: true });
Object.defineProperty(G, 'WebAssembly', { value: WebAssemblyNS, writable: true, configurable: true, enumerable: false });

// window properties
function Window() { illegal(); }
Window.prototype = Object.create(EventTarget.prototype, { constructor: { value: Window, writable: true, configurable: true } });
Object.setPrototypeOf(Window, EventTarget);
// window.frames: indexed and named access to this document's <iframe>s (window.frames[0],
// window.frames['name']) — reCAPTCHA's client posts to its bframe through it, and a plain
// object made the lookup undefined so the widget never talked to its challenge frame.
const framesIndex = () => document.querySelectorAll('iframe');
const framesHandler = {
    get(t, k) {
        if (typeof k === 'symbol') return G[k];
        if (k === 'length') return framesIndex().length;
        if (/^\d+$/.test(String(k))) { const el = framesIndex()[+k]; return el ? el.contentWindow : undefined; }
        for (const el of framesIndex()) if (el.getAttribute('name') === String(k)) return el.contentWindow;
        for (const el of framesIndex()) if (el.id === String(k)) return el.contentWindow;
        return G[k];
    },
    has(t, k) { return typeof k === 'string'; },
    getOwnPropertyDescriptor(t, k) { return { configurable: true, enumerable: true, value: framesHandler.get(t, k) }; },
    ownKeys() { const a = []; for (let i = 0; i < framesIndex().length; i++) a.push(String(i)); return a; }
};
const framesProxy = new Proxy({}, framesHandler);
const win = {
    window: G, self: G, globalThis: G, top: G, parent: G, frames: framesProxy, opener: null, frameElement: null, closed: false,
    document, location, history, navigator, clientInformation: navigator, screen, performance, console, crypto, localStorage, sessionStorage,
    customElements: new CustomElementRegistry(), length: 0, name: FRAME_NAME, status: '', origin: location.origin,
    isSecureContext: /^https:/.test(W.docURL()), crossOriginIsolated: false, devicePixelRatio: 1,
    visualViewport: null, speechSynthesis: undefined,
    trustedTypes, TrustedTypePolicy, TrustedTypePolicyFactory, TrustedHTML, TrustedScript, TrustedScriptURL,
    setTimeout, setInterval, clearTimeout, clearInterval: clearTimeout, requestAnimationFrame, cancelAnimationFrame,
    requestIdleCallback, cancelIdleCallback: clearTimeout, queueMicrotask, structuredClone, matchMedia, getComputedStyle,
    getSelection, postMessage, fetch, atob, btoa,
    alert(m) { W.log(1, 'alert: ' + m); }, confirm(m) { W.log(1, 'confirm: ' + m); return false; }, prompt(m) { W.log(1, 'prompt: ' + m); return null; },
    print() {}, focus() {}, blur() {}, stop() {}, close() {}, moveTo() {}, resizeTo() {}, moveBy() {}, resizeBy() {},
    open(url) { if (url) navigate(url, false); return null; },
    scrollTo(x, y) { if (typeof x === 'object' && x) y = x.top; if (y !== undefined) W.scroll(Math.max(0, +y | 0)); },
    scroll(x, y) { G.scrollTo(x, y); },
    scrollBy(x, y) { if (typeof x === 'object' && x) y = x.top; W.scroll(Math.max(0, (W.view()[2] + (+y || 0)) | 0)); },
    captureEvents() {}, releaseEvents() {},
    Event, CustomEvent, UIEvent, MouseEvent, PointerEvent, WheelEvent, KeyboardEvent, FocusEvent, InputEvent, ErrorEvent,
    ProgressEvent, MessageEvent, PopStateEvent, HashChangeEvent, PageTransitionEvent, SubmitEvent, StorageEvent,
    AnimationEvent, TransitionEvent, PromiseRejectionEvent, TouchEvent, CompositionEvent, ClipboardEvent,
    EventTarget, DOMException, Node, Element, CharacterData, Text, Comment, Document, HTMLDocument, DocumentFragment,
    URL, URLSearchParams, Location, History, Headers, Request, Response, Blob, File, FormData, AbortController, AbortSignal,
    CanvasRenderingContext2D, CanvasGradient, CanvasPattern, ImageData, Path2D, OffscreenCanvas, ImageBitmap, createImageBitmap, DOMMatrix, DOMMatrixReadOnly,
    WebGL2RenderingContext, WebGLRenderingContext,
    WebGLShader, WebGLProgram, WebGLBuffer, WebGLVertexArrayObject, WebGLTexture, WebGLFramebuffer,
    WebGLRenderbuffer, WebGLSampler, WebGLQuery, WebGLSync, WebGLUniformLocation,
    DOMPoint, DOMPointReadOnly, TextMetrics,
    MediaSource, SourceBuffer, SourceBufferList, TimeRanges, MediaError, ReadableStream, ReadableStreamDefaultReader,
    XMLHttpRequest, TextEncoder, TextDecoder, Storage, MutationObserver, MutationRecord, IntersectionObserver, IntersectionObserverEntry, ResizeObserver,
    CustomElementRegistry, MediaQueryList, PerformanceObserver, Range, TreeWalker, NodeIterator: TreeWalker, NodeFilter,
    DOMParser, XMLSerializer, FontFace, BroadcastChannel, MessageChannel, WebSocket,
    CSSStyleSheet, StyleSheet, CSSRule, Window, Navigator,
    Screen, Performance,
    Crypto: function Crypto() { illegal(); }, Selection: function Selection() { illegal(); },
    NamedNodeMap: function NamedNodeMap() { illegal(); }, DOMStringMap: function DOMStringMap() { illegal(); },
    StyleSheetList: function StyleSheetList() { illegal(); }, MediaList: function MediaList() { illegal(); },
    ValidityState: function ValidityState() { illegal(); }, HTMLOptionsCollection: HTMLCollection,
    VisualViewport: function VisualViewport() { illegal(); }, CSSStyleRule: CSSRule, CSSMediaRule: CSSRule,
    CSS: { supports(a, b) { return W.supports(b === undefined ? String(a) : '(' + a + ': ' + b + ')'); }, escape: cssEscape },
};
for (const k of Object.keys(win)) {
    if (win[k] === undefined) continue;
    Object.defineProperty(G, k, { value: win[k], writable: true, configurable: true, enumerable: false });
}
// ---- Trusted Types enforcement ----
// Chrome turns `require-trusted-types-for 'script'` into global-sink enforcement:
// eval/new Function/setTimeout/setInterval accept TrustedScript values and route
// plain strings through the default policy (pages use a blanking default policy to
// disable raw evals and force everything through named policies). The directive can
// arrive through a <meta http-equiv=content-security-policy> tag, which does not
// exist yet when the prelude runs, so the wrappers scan lazily on first use and put
// the native functions back if the document carries no directive (their first call
// then goes through an indirect eval — a one-shot directness loss only).
let ttEnforce = null;
let ttAllow = null;
function ttScan() {
    if (ttEnforce !== null) return;
    ttEnforce = false;
    let metas = null;
    try { metas = document.querySelectorAll('meta'); } catch (_) { return; }
    for (let i = 0; i < metas.length; i++) {
        const m = metas[i];
        let he = null, csp = null;
        try { he = String(m.getAttribute('http-equiv') || '').toLowerCase(); csp = String(m.getAttribute('content') || ''); } catch (_) { continue; }
        if (he !== 'content-security-policy') continue;
        if (/require-trusted-types-for[\s;'"]*script/.test(csp)) ttEnforce = true;
        const tm = /(?:^|;)\s*trusted-types\s+([^;]+)/.exec(csp);
        if (tm) ttAllow = tm[1].trim().split(/\s+/);
    }
}
function ttScriptOf(x, what) {               // the sink conversion: TrustedScript passes, strings go through the default policy
    if (x instanceof TrustedScript) return String(x);
    const s = String(x);
    if (!TT_DEFAULT) throw new TypeError("Failed to execute '" + what + "' on 'Window': Refused to evaluate string as code because 'require-trusted-types-for' is enforced.");
    return String(TT_DEFAULT.createScript(s));
}
const ttNativeEval = eval;
const ttNativeFn = Function;
const ttNativeSt = setTimeout;
const ttNativeSi = setInterval;
const ttEvalWrap = function (...args) {
    ttScan();
    if (!ttEnforce) { G.eval = ttNativeEval; return ttNativeEval.apply(this, args); }
    if (args.length === 0) return undefined;
    const x = args[0];
    if (x instanceof TrustedScript) return (0, ttNativeEval)(String(x));
    if (typeof x === 'string') return (0, ttNativeEval)(ttScriptOf(x, 'eval'));
    return x;                                // spec: eval of a non-string, non-TrustedScript value returns it unchanged
};
const ttFnWrap = function (...args) {
    ttScan();
    if (!ttEnforce) { G.Function = ttNativeFn; return ttNativeFn.apply(this, args); }
    if (args.length === 0) args = [''];
    const body = ttScriptOf(args[args.length - 1], 'Function');
    const a = args.slice(0, -1);
    a.push(body);
    return ttNativeFn.apply(this, a);
};
const ttStWrap = function (fn, ms, ...args) {
    ttScan();
    if (!ttEnforce) { G.setTimeout = ttNativeSt; return ttNativeSt(fn, ms, ...args); }
    return ttNativeSt(typeof fn === 'string' ? ttScriptOf(fn, 'setTimeout') : fn, ms, ...args);
};
const ttSiWrap = function (fn, ms, ...args) {
    ttScan();
    if (!ttEnforce) { G.setInterval = ttNativeSi; return ttNativeSi(fn, ms, ...args); }
    return ttNativeSi(typeof fn === 'string' ? ttScriptOf(fn, 'setInterval') : fn, ms, ...args);
};
// the page-visible identity of Function must stay intact: code reads
// Function.prototype.bind/call and does `typeof Function` constantly
ttFnWrap.prototype = ttNativeFn.prototype;
try { Object.defineProperty(ttFnWrap, 'name', { value: 'Function', configurable: true }); } catch (_) {}
try { Object.defineProperty(ttFnWrap, 'length', { value: 1, configurable: true }); } catch (_) {}
G.eval = ttEvalWrap;
G.Function = ttFnWrap;
G.setTimeout = ttStWrap;
G.setInterval = ttSiWrap;
// The wrappers above enforce Trusted Types like Chrome's native sinks do; their toString must
// stay the native one (widgets fingerprint eval.toString() in a fresh iframe for clean-realm
// detection). Bind the native toString so the observable matches Chrome.
try { ttEvalWrap.toString = ttNativeEval.toString.bind(ttNativeEval); } catch (_) {}
try { ttFnWrap.toString = ttNativeFn.toString.bind(ttNativeFn); } catch (_) {}
try { ttStWrap.toString = ttNativeSt.toString.bind(ttNativeSt); } catch (_) {}
try { ttSiWrap.toString = ttNativeSi.toString.bind(ttNativeSi); } catch (_) {}
// window.location = url (and a bare `location = url`) navigates: [PutForwards=href]. go-away's js-refresh step is exactly this.
accessor(G, 'location', () => location, v => { location.href = v; });
accessor(G, 'innerWidth', () => W.view()[0]);
accessor(G, 'innerHeight', () => W.view()[1]);
accessor(G, 'outerWidth', () => W.view()[0]);
accessor(G, 'outerHeight', () => W.view()[1] + 96);
accessor(G, 'scrollX', () => 0);
accessor(G, 'scrollY', () => W.view()[2]);
accessor(G, 'pageXOffset', () => 0);
accessor(G, 'pageYOffset', () => W.view()[2]);
accessor(G, 'screenX', () => 0);
accessor(G, 'screenY', () => 0);
accessor(G, 'screenLeft', () => 0);
accessor(G, 'screenTop', () => 0);
// window.event is the event currently being dispatched (innermost, for nested dispatch), and
// undefined — NOT null — when nothing is dispatching. React's getEventPriority does
// `void 0===window.event?16:Xt(e.type)`; a null return fails that check and it dereferences
// null.type. Chrome leaves window.event undefined outside dispatch.
accessor(G, 'event', () => CUR_EVENTS.length ? CUR_EVENTS[CUR_EVENTS.length - 1] : void 0);
Object.setPrototypeOf(G, Window.prototype);
defineHandlers(G);
if (FRAME_DEPTH > 0) {          // an <iframe> document: its parent and top windows are other realms
    Object.defineProperty(G, 'parent', { get: () => remoteWindow(0, null), configurable: true, enumerable: true });
    Object.defineProperty(G, 'top', { get: () => remoteWindow(1, null), configurable: true, enumerable: true });
}

// ---------------------------------------------------------------- ES additions
// Array.fromAsync (ES2026): async iterables, sync iterables (values awaited) and
// array-likes; `this` may be a constructor, like Array.from
if (typeof Array.fromAsync !== 'function') {
    const isCtor = C => { try { Reflect.construct(String, [], C); return true; } catch (_) { return false; } };
    const put = (A, k, v) => Object.defineProperty(A, k, { value: v, writable: true, enumerable: true, configurable: true });
    const fromAsync = async function fromAsync(items, mapfn = undefined, thisArg = undefined) {
        const C = this, mapping = mapfn !== undefined;
        if (mapping && typeof mapfn !== 'function') throw new TypeError('Array.fromAsync: mapper is not a function');
        const asyncIt = items == null ? undefined : items[Symbol.asyncIterator];
        const syncIt = asyncIt == null && items != null ? items[Symbol.iterator] : undefined;
        if (asyncIt != null || syncIt != null) {
            const A = isCtor(C) ? new C() : [];
            let k = 0;
            const it = asyncIt != null ? asyncIt.call(items) : syncIt.call(items);
            const source = asyncIt != null ? { [Symbol.asyncIterator]: () => it } : { [Symbol.iterator]: () => it };
            for await (const v of source) {
                put(A, k, mapping ? await mapfn.call(thisArg, v, k) : v);
                k++;
            }
            A.length = k;
            return A;
        }
        const arrayLike = Object(items);
        const len = Math.min(Math.max(Math.trunc(Number(arrayLike.length)) || 0, 0), Number.MAX_SAFE_INTEGER);
        const A = isCtor(C) ? new C(len) : new Array(len);
        for (let k = 0; k < len; k++) {
            const v = await arrayLike[k];
            put(A, k, mapping ? await mapfn.call(thisArg, v, k) : v);
        }
        A.length = len;
        return A;
    };
    hidden(Array, 'fromAsync', fromAsync);
}

// lifecycle: listeners added after the event already fired still run once
let dclFired = false, loadFired = false;
function lateLifecycle(type, rec) {
    if ((type === 'DOMContentLoaded' && dclFired) || (type === 'load' && loadFired)) {
        // spec: no; reality: many loaders check readyState first. Only
        // listeners added *during* the dispatch would be missed: ignore.
    }
}
function setReady(s) {
    readyState = s;
    dispatch(document, new Event('readystatechange'));
}
function fireDCL() {
    if (readyState === 'loading') setReady('interactive');
    dclFired = true;
    dispatch(document, new Event('DOMContentLoaded', { bubbles: true }));
    try { mediaScan(); } catch (e) { report(e, 'media'); }
}
function fireLoad() {
    setReady('complete');
    loadFired = true;
    dispatch(G, new Event('load'));
    dispatch(G, new PageTransitionEvent('pageshow', { persisted: false }));
}
// C: an external/dynamic <script> finished (fires load/error on the element)
function scriptEvent(el, ok) { dispatch(el, new Event(ok ? 'load' : 'error')); }
// C: an <img> finished loading (or failed)
function imageEvent(el, ok) { dispatch(el, new Event(ok ? 'load' : 'error')); }   // also <link rel=stylesheet> (wjs_link_event)
// C: an <iframe>'s own document completed (or failed): the parent page's load event on the element
function iframeEvent(el, ok) { dispatch(el, new Event(ok ? 'load' : 'error')); }
// C: UI events from the shell
function uiEvent(target, type, x, y, button, key) {
    let ev;
    const base = { bubbles: true, cancelable: true, view: G, clientX: x, clientY: y, button, buttons: button ? 0 : 1 };
    if (type === 'click' || type === 'mousedown' || type === 'mouseup' || type === 'mousemove' || type === 'mouseover' || type === 'mouseout' || type === 'dblclick' || type === 'contextmenu' || type === 'auxclick')
        ev = new MouseEvent(type, base);
    else if (type === 'pointerdown' || type === 'pointerup' || type === 'pointermove')
        ev = new PointerEvent(type, base);
    else if (type === 'keydown' || type === 'keyup' || type === 'keypress') {
        const k = key === 13 ? 'Enter' : key === 8 ? 'Backspace' : key === 9 ? 'Tab' : key === 27 ? 'Escape' : String.fromCharCode(key);
        ev = new KeyboardEvent(type, { bubbles: true, cancelable: true, key: k, code: k.length === 1 ? 'Key' + k.toUpperCase() : k, keyCode: key === 13 ? 13 : key, charCode: type === 'keypress' ? key : 0 });
    } else if (type === 'input') ev = new InputEvent('input', { bubbles: true, data: key ? String.fromCharCode(key) : null, inputType: key === 8 ? 'deleteContentBackward' : 'insertText' });
    else if (type === 'change') ev = new Event('change', { bubbles: true });
    else if (type === 'focus' || type === 'blur') ev = new FocusEvent(type, {});
    else if (type === 'focusin' || type === 'focusout') ev = new FocusEvent(type, { bubbles: true });
    else if (type === 'submit') ev = new SubmitEvent('submit', { bubbles: true, cancelable: true, submitter: null });
    else if (type === 'scroll') ev = new Event('scroll', { bubbles: target === document });
    else if (type === 'resize') ev = new UIEvent('resize', {});
    else if (type === 'wheel') ev = new WheelEvent('wheel', Object.assign(base, { deltaY: key }));
    else ev = new Event(type, { bubbles: true, cancelable: true });
    hidden(ev, 'isTrusted', true);
    if (type === 'click' || type === 'mousedown' || type === 'keydown' || type === 'pointerdown') {
        if (!userActivated) {
            userActivated = true;
            for (const m of W.query(document, 'video,audio', true)) if (mst(m).deferred) mediaLoad(m);
        }
    }
    return dispatch(target || G, ev);
}
function dispatchClick(el) {
    if (el.disabled) return;
    const ev = new MouseEvent('click', { bubbles: true, cancelable: true, view: G, button: 0 });
    if (!dispatch(el, ev)) return;
    activate(el);   // default action: links, submit buttons, checkboxes
}
// default activation behaviour of a script-initiated click()
function activate(el) {
    const a = el.closest('a[href],area[href]');
    if (a) { navigate(a.href, false); return; }
    const name = W.name(el);
    const type = name === 'input' ? el.type : name === 'button' ? el.type : '';
    if (name === 'input' && (type === 'checkbox' || type === 'radio')) {
        if (type === 'checkbox') el.checked = !el.checked; else el.checked = true;
        dispatch(el, new InputEvent('input', { bubbles: true }));
        dispatch(el, new Event('change', { bubbles: true }));
        return;
    }
    if ((name === 'button' || name === 'input') && (type === 'submit' || type === 'image')) {
        const f = el.form;
        if (f) f.requestSubmit(el);
        return;
    }
    if (name === 'label') { const c = el.control; if (c && c !== el) dispatchClick(c); return; }
    if (name === 'summary') { const d = W.parent(el); if (d && W.name(d) === 'details') d.open = !d.open; }
}

// the shell asks for a blob: URL's bytes when an <iframe src="blob:..."> gets its frame slot:
// blob documents are real same-origin documents (the Turnstile challenge nests its UI frame this way)
function blobContent(url) {
    const b = OBJURLS.get(String(url));
    if (b instanceof Blob) return new Uint8Array(b._b);
    return null;
}
// a resource completed: performance resource timing entry (per-resource durations are not
// tracked yet, so startTime/duration are coarse; sizes are 0 = "not exposed", which is what
// the spec says for cross-origin resources without Timing-Allow-Origin)
function onResourceTiming(url, status, bytes) {
    try {
        const t = W.now();
        perfAdd(perfEntry(PerformanceResourceTiming.prototype, {
            name: String(url), entryType: 'resource', startTime: t, duration: 0,
            initiatorType: 'other', nextHopProtocol: 'h2',
            transferSize: 0, encodedBodySize: 0, decodedBodySize: 0,
            responseStart: Math.max(0, t - 1), responseEnd: t, serverTiming: []
        }));
    } catch (e) { /* timing must never break the load */ }
}

// hide the natives; freeze what pages must not break
return { dispatch, uiEvent, onFetch, onFetchHead, onFetchData, nextDue, runDue, runFrame, fireDCL, fireLoad, setReady, scriptEvent, imageEvent, iframeEvent,
         protoFor, report, moChildList, ceConnect, ceUpgradeTree, dispatchClick, observersCheck, onFrameMessage, blobContent, onResourceTiming };
})
