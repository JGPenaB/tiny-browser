// Web APIs that are written in JavaScript on top of the native DOM and network primitives. This text is run
// once for every page that has scripts, before any of the page's own code.
#pragma once

namespace tb {

static const char kScriptPrelude[] = R"JS((function () {
'use strict';
var G = globalThis;
var net = G.__net, netSync = G.__netSync, netAbort = G.__netAbort, parseUrl = G.__url;
delete G.__net; delete G.__netSync; delete G.__netAbort; delete G.__url;
delete G.SharedArrayBuffer;  // only for cross-origin isolated pages, which do not exist here yet

class DOMException extends Error {
  constructor(message, name) { super(message); this.name = name || 'Error'; this.code = 0; }
}
G.__domException(DOMException);  // what the engine's own DOM code throws
delete G.__domException;

// ---- event targets that are not DOM nodes (XMLHttpRequest, AbortSignal, MessagePort...)
// DOM 2.7: listeners are kept per type, once each for a callback and capture; options once, passive and signal
var listenerLists = new WeakMap(), immediatelyStopped = new WeakSet();
var nativeStopImmediate = Event.prototype.stopImmediatePropagation;
Event.prototype.stopImmediatePropagation = function () { immediatelyStopped.add(this); return nativeStopImmediate.call(this); };
function flattenOptions(options) { return typeof options === 'boolean' ? options : !!(options && options.capture); }
class EventTarget {
  addEventListener(type, callback, options) {
    if (callback === null || callback === undefined) return;
    var capture = flattenOptions(options), once = false, passive = false, signal = null;
    if (options && typeof options === 'object') { once = !!options.once; passive = !!options.passive; signal = options.signal || null; }
    if (signal && signal.aborted) return;
    type = String(type);
    var map = listenerLists.get(this);
    if (!map) listenerLists.set(this, map = new Map());
    if (!map.has(type)) map.set(type, []);
    var list = map.get(type);
    for (var l of list) if (l.callback === callback && l.capture === capture) return;
    list.push({ callback: callback, capture: capture, once: once, passive: passive, removed: false });
    if (signal) { var self = this; signal.addEventListener('abort', function () { self.removeEventListener(type, callback, { capture: capture }); }); }
  }
  removeEventListener(type, callback, options) {
    var capture = flattenOptions(options), map = listenerLists.get(this), list = map && map.get(String(type));
    if (!list) return;
    for (var i = 0; i < list.length; i++)
      if (list[i].callback === callback && list[i].capture === capture) { list[i].removed = true; list.splice(i, 1); return; }
  }
  dispatchEvent(e) {
    if (!(e instanceof Event)) throw new TypeError("Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
    e.target = this;
    e.currentTarget = this;
    e.eventPhase = 2;
    var h = this['on' + e.type];
    if (typeof h === 'function') { try { if (h.call(this, e) === false) e.preventDefault(); } catch (err) { reportException(err); } }
    var map = listenerLists.get(this), list = map && map.get(e.type);
    if (list)
      for (var l of list.slice()) {
        if (l.removed || immediatelyStopped.has(e)) continue;
        if (l.once) this.removeEventListener(e.type, l.callback, { capture: l.capture });
        try {
          if (typeof l.callback === 'function') l.callback.call(this, e);
          else {
            var he = l.callback.handleEvent;
            if (typeof he !== 'function') throw new TypeError("'handleEvent' property of event listener should be a function");
            he.call(l.callback, e);
          }
        } catch (err) { reportException(err); }
      }
    e.eventPhase = 0;
    e.currentTarget = null;
    return !e.defaultPrevented;
  }
}
function reportException(err) { if (typeof G.reportError === 'function') G.reportError(err); else console.error(err); }
Object.setPrototypeOf(Node.prototype, EventTarget.prototype);

class AbortSignal extends EventTarget {
  constructor() { super(); this.aborted = false; this.reason = undefined; this.onabort = null; }
  throwIfAborted() { if (this.aborted) throw this.reason; }
  static abort(reason) { var s = new AbortSignal(); s.aborted = true; s.reason = reason; return s; }
  static timeout(ms) { var c = new AbortController(); setTimeout(function () { c.abort(new DOMException('The operation timed out.', 'TimeoutError')); }, ms); return c.signal; }
  static any(signals) {  // DOM 3.2: aborted as soon as one of them is
    var c = new AbortController(), list = Array.from(signals);
    for (var x of list) if (x.aborted) { c.abort(x.reason); return c.signal; }
    for (var y of list) y.addEventListener('abort', function () { c.abort(this.reason); }, { once: true });
    return c.signal;
  }
}
class AbortController {
  constructor() { this.signal = new AbortSignal(); }
  abort(reason) {
    var s = this.signal; if (s.aborted) return;
    s.aborted = true; s.reason = reason === undefined ? new DOMException('The operation was aborted.', 'AbortError') : reason;
    s.dispatchEvent(new Event('abort'));
  }
}

// ---- URL and URLSearchParams
function enc(s) { return encodeURIComponent(s).replace(/%20/g, '+').replace(/[!'()~]/g, function (c) { return '%' + c.charCodeAt(0).toString(16).toUpperCase(); }); }
function dec(s) { try { return decodeURIComponent(s.replace(/\+/g, ' ')); } catch (e) { return s; } }
class URLSearchParams {
  constructor(init) {
    this._l = []; this._url = null;
    if (init == null) return;
    if (typeof init === 'string') {
      if (init[0] === '?') init = init.slice(1);
      for (var part of init.split('&')) { if (!part) continue; var i = part.indexOf('='); this._l.push(i < 0 ? [dec(part), ''] : [dec(part.slice(0, i)), dec(part.slice(i + 1))]); }
    } else if (init instanceof URLSearchParams) this._l = init._l.map(function (p) { return [p[0], p[1]]; });
    else if (typeof init[Symbol.iterator] === 'function') for (var p of init) this._l.push([String(p[0]), String(p[1])]);
    else for (var k of Object.keys(init)) this._l.push([k, String(init[k])]);
  }
  _sync() { if (this._url) this._url._setSearch(this.toString()); }
  append(k, v) { this._l.push([String(k), String(v)]); this._sync(); }
  delete(k) { k = String(k); this._l = this._l.filter(function (p) { return p[0] !== k; }); this._sync(); }
  get(k) { k = String(k); var p = this._l.find(function (p) { return p[0] === k; }); return p ? p[1] : null; }
  getAll(k) { k = String(k); return this._l.filter(function (p) { return p[0] === k; }).map(function (p) { return p[1]; }); }
  has(k) { k = String(k); return this._l.some(function (p) { return p[0] === k; }); }
  set(k, v) {
    k = String(k); var i = this._l.findIndex(function (p) { return p[0] === k; });
    if (i < 0) this._l.push([k, String(v)]);
    else { this._l[i][1] = String(v); this._l = this._l.filter(function (p, j) { return j <= i || p[0] !== k; }); }
    this._sync();
  }
  sort() { this._l.sort(function (a, b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; }); this._sync(); }
  forEach(f, t) { for (var p of this._l.slice()) f.call(t, p[1], p[0], this); }
  keys() { return this._l.map(function (p) { return p[0]; })[Symbol.iterator](); }
  values() { return this._l.map(function (p) { return p[1]; })[Symbol.iterator](); }
  entries() { return this._l.map(function (p) { return [p[0], p[1]]; })[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
  get size() { return this._l.length; }
  toString() { return this._l.map(function (p) { return enc(p[0]) + '=' + enc(p[1]); }).join('&'); }
}
// parts: 0 href, 1 protocol, 2 host, 3 hostname, 4 port, 5 pathname, 6 search, 7 hash, 8 origin
class URL {
  constructor(url, base) {
    var p = parseUrl(String(url), base === undefined ? undefined : String(base));
    if (!p) throw new TypeError("Failed to construct 'URL': Invalid URL");
    this._p = p; this._sp = null;
  }
  _re(href) { var p = parseUrl(href); if (p) { this._p = p; } }
  _base() { return this._p[1] + '//' + this._p[2]; }
  _setSearch(q) { this._re(this._base() + this._p[5] + (q ? '?' + q : '') + this._p[7]); }
  get href() { return this._p[0]; }
  set href(v) { var p = parseUrl(String(v)); if (!p) throw new TypeError('Invalid URL'); this._p = p; this._sp = null; }
  get protocol() { return this._p[1]; }
  set protocol(v) { v = String(v).replace(/:$/, ''); this._re(v + '://' + this._p[2] + this._p[5] + this._p[6] + this._p[7]); }
  get host() { return this._p[2]; }
  set host(v) { this._re(this._p[1] + '//' + v + this._p[5] + this._p[6] + this._p[7]); }
  get hostname() { return this._p[3]; }
  set hostname(v) { this._re(this._p[1] + '//' + v + (this._p[4] ? ':' + this._p[4] : '') + this._p[5] + this._p[6] + this._p[7]); }
  get port() { return this._p[4]; }
  set port(v) { this._re(this._p[1] + '//' + this._p[3] + (v === '' ? '' : ':' + v) + this._p[5] + this._p[6] + this._p[7]); }
  get pathname() { return this._p[5]; }
  set pathname(v) { v = String(v); this._re(this._base() + (v[0] === '/' ? v : '/' + v) + this._p[6] + this._p[7]); }
  get search() { return this._p[6]; }
  set search(v) { v = String(v); this._setSearch(v[0] === '?' ? v.slice(1) : v); this._sp = null; }
  get hash() { return this._p[7]; }
  set hash(v) { v = String(v); this._re(this._base() + this._p[5] + this._p[6] + (v && v[0] !== '#' ? '#' + v : v)); }
  get origin() { return this._p[8]; }
  get username() { return ''; }
  get password() { return ''; }
  get searchParams() { if (!this._sp) { this._sp = new URLSearchParams(this._p[6]); this._sp._url = this; } return this._sp; }
  toString() { return this._p[0]; }
  toJSON() { return this._p[0]; }
  static canParse(u, b) { return !!parseUrl(String(u), b === undefined ? undefined : String(b)); }
  static createObjectURL() { return 'blob:null/' + crypto.randomUUID(); }
  static revokeObjectURL() {}
}

// ---- Blob and FormData (enough for requests and feature tests)
class Blob {
  constructor(parts, opts) {
    this.type = (opts && opts.type) || '';
    var chunks = [], size = 0;
    for (var p of parts || []) {
      var u8;
      if (p instanceof Blob) u8 = p._d;
      else if (p instanceof ArrayBuffer) u8 = new Uint8Array(p);
      else if (ArrayBuffer.isView(p)) u8 = new Uint8Array(p.buffer, p.byteOffset, p.byteLength);
      else u8 = new TextEncoder().encode(String(p));
      chunks.push(u8); size += u8.length;
    }
    var d = new Uint8Array(size), o = 0;
    for (var c of chunks) { d.set(c, o); o += c.length; }
    this._d = d; this.size = size;
  }
  text() { return Promise.resolve(new TextDecoder().decode(this._d)); }
  arrayBuffer() { return Promise.resolve(this._d.slice().buffer); }
  slice(a, b, type) { return new Blob([this._d.slice(a, b)], { type: type }); }
}
class File extends Blob {
  constructor(parts, name, opts) { super(parts, opts); this.name = String(name); this.lastModified = Date.now(); }
}
class FormData {
  constructor(form) {
    this._l = [];
    if (form && form.querySelectorAll) for (var el of form.querySelectorAll('input, select, textarea')) {
      var n = el.name, t = (el.type || '').toLowerCase();
      if (!n || el.disabled || t === 'submit' || t === 'button' || t === 'file' || t === 'image' || t === 'reset') continue;
      if ((t === 'checkbox' || t === 'radio') && !el.checked) continue;
      this._l.push([n, t === 'checkbox' || t === 'radio' ? (el.getAttribute('value') === null ? 'on' : el.value) : String(el.value)]);
    }
  }
  append(k, v) { this._l.push([String(k), v instanceof Blob ? v : String(v)]); }
  delete(k) { k = String(k); this._l = this._l.filter(function (p) { return p[0] !== k; }); }
  get(k) { k = String(k); var p = this._l.find(function (p) { return p[0] === k; }); return p ? p[1] : null; }
  getAll(k) { k = String(k); return this._l.filter(function (p) { return p[0] === k; }).map(function (p) { return p[1]; }); }
  has(k) { k = String(k); return this._l.some(function (p) { return p[0] === k; }); }
  set(k, v) { this.delete(k); this.append(k, v); }
  forEach(f, t) { for (var p of this._l.slice()) f.call(t, p[1], p[0], this); }
  keys() { return this._l.map(function (p) { return p[0]; })[Symbol.iterator](); }
  values() { return this._l.map(function (p) { return p[1]; })[Symbol.iterator](); }
  entries() { return this._l.map(function (p) { return [p[0], p[1]]; })[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
}
)JS"
R"JS(
// ---- fetch, Headers, Request, Response, XMLHttpRequest
class Headers {
  constructor(init) {
    this._m = new Map();
    if (!init) return;
    if (init instanceof Headers) { var self = this; init.forEach(function (v, k) { self.append(k, v); }); }
    else if (Array.isArray(init)) for (var p of init) this.append(p[0], p[1]);
    else for (var k of Object.keys(init)) this.append(k, init[k]);
  }
  append(k, v) { k = String(k).toLowerCase(); v = String(v); this._m.set(k, this._m.has(k) ? this._m.get(k) + ', ' + v : v); }
  set(k, v) { this._m.set(String(k).toLowerCase(), String(v)); }
  get(k) { var v = this._m.get(String(k).toLowerCase()); return v === undefined ? null : v; }
  has(k) { return this._m.has(String(k).toLowerCase()); }
  delete(k) { this._m.delete(String(k).toLowerCase()); }
  forEach(f, t) { var self = this; this._m.forEach(function (v, k) { f.call(t, v, k, self); }); }
  keys() { return this._m.keys(); }
  values() { return this._m.values(); }
  entries() { return this._m.entries(); }
  [Symbol.iterator]() { return this._m.entries(); }
}
function parseHeaders(raw) {
  var h = new Headers();
  for (var line of String(raw || '').split('\r\n')) { var i = line.indexOf(':'); if (i > 0) h.append(line.slice(0, i).trim(), line.slice(i + 1).trim()); }
  return h;
}
// Request body -> [what to send, default Content-Type]
function bodyOf(b) {
  if (b == null) return [null, null];
  if (typeof b === 'string') return [b, 'text/plain;charset=UTF-8'];
  if (b instanceof URLSearchParams) return [b.toString(), 'application/x-www-form-urlencoded;charset=UTF-8'];
  if (b instanceof FormData) return [new URLSearchParams(b._l.filter(function (p) { return typeof p[1] === 'string'; })).toString(), 'application/x-www-form-urlencoded;charset=UTF-8'];
  if (b instanceof Blob) return [b._d, b.type || null];
  if (b instanceof ArrayBuffer || ArrayBuffer.isView(b)) return [b, null];
  return [String(b), 'text/plain;charset=UTF-8'];
}
class Response {
  constructor(body, init) {
    init = init || {};
    this.status = init.status === undefined ? 200 : init.status;
    this.statusText = init.statusText || '';
    this.headers = new Headers(init.headers);
    this.ok = this.status >= 200 && this.status < 300;
    this.url = init.url || ''; this.redirected = false; this.type = 'basic';
    this._b = body == null ? null : (body instanceof Blob ? body._d : body);
  }
  text() { return this._take().then(function (b) { return typeof b === 'string' ? b : new TextDecoder().decode(b); }); }
  json() { return this.text().then(JSON.parse); }
  arrayBuffer() { return this._take().then(function (b) { return typeof b === 'string' ? new TextEncoder().encode(b).buffer : (b instanceof ArrayBuffer ? b : b.slice().buffer); }); }
  blob() { var type = this.headers.get('content-type') || ''; return this._take().then(function (b) { return new Blob([b], { type: type }); }); }
  formData() { return this.text().then(function (t) { var f = new FormData(); new URLSearchParams(t).forEach(function (v, k) { f.append(k, v); }); return f; }); }
  clone() {
    if (this.bodyUsed) throw new TypeError("Failed to execute 'clone' on 'Response': Response body is already used");
    var b = this._b;
    if (this._stream || b instanceof ReadableStream) { var two = this.body.tee(); this._stream = two[0]; b = two[1]; }
    var r = new Response(b, { status: this.status, statusText: this.statusText, headers: this.headers, url: this.url });
    r.redirected = this.redirected; r.type = this.type;
    return r;
  }
  static error() { var r = new Response(null, { status: 0 }); r.type = 'error'; return r; }
  static json(data, init) { init = init || {}; var h = new Headers(init.headers); if (!h.has('content-type')) h.set('content-type', 'application/json'); return new Response(JSON.stringify(data), { status: init.status, statusText: init.statusText, headers: h }); }
  static redirect(url, status) { return new Response(null, { status: status || 302, headers: { location: String(url) } }); }
}
class Request {
  constructor(input, init) {
    init = init || {};
    if (input instanceof Request) { this.url = input.url; this.method = input.method; this.headers = new Headers(input.headers); this._b = input._b; this.credentials = input.credentials; this.signal = input.signal; }
    else { this.url = new URL(String(input), document.baseURI).href; this.method = 'GET'; this.headers = new Headers(); this._b = null; this.credentials = 'same-origin'; this.signal = null; }
    if (init.method) this.method = String(init.method).toUpperCase();
    if (init.headers) this.headers = new Headers(init.headers);
    if (init.body !== undefined) this._b = init.body;
    if (init.credentials) this.credentials = init.credentials;
    if (init.signal) this.signal = init.signal;
    this.mode = init.mode || 'cors'; this.cache = init.cache || 'default'; this.redirect = init.redirect || 'follow'; this.referrer = 'about:client';
  }
  clone() { return new Request(this); }
  text() { return this._take().then(function (b) { return typeof b === 'string' ? b : new TextDecoder().decode(bodyBytes(b)); }); }
  json() { return this.text().then(JSON.parse); }
  arrayBuffer() { return this.bytes().then(function (b) { return b.buffer; }); }
  blob() { var type = this.headers.get('content-type') || ''; return this.bytes().then(function (b) { return new Blob([b], { type: type }); }); }
}
function fetch(input, init) {
  var req;
  try { req = new Request(input, init); } catch (e) { return Promise.reject(e); }
  if (req._b instanceof ReadableStream) return readAllBytes(req._b).then(function (bytes) { return fetch(req, { body: bytes }); });
  if (/^blob:/.test(req.url)) {  // File API 8.3: what the URL was made for, here
    var made = objectURLs.get(req.url.replace(/#.*$/, ''));
    if (!(made instanceof Blob) || req.method !== 'GET') return Promise.reject(new TypeError('Failed to fetch'));
    return Promise.resolve(new Response(made, { status: 200, statusText: 'OK', headers: { 'content-type': made.type, 'content-length': String(made.size) }, url: req.url }));
  }
  return new Promise(function (resolve, reject) {
    var sig = req.signal;
    if (sig && sig.aborted) { reject(sig.reason); return; }
    var pair = bodyOf(req._b), hs = [], hasType = false;
    req.headers.forEach(function (v, k) { hs.push([k, v]); if (k === 'content-type') hasType = true; });
    if (!hasType && pair[1]) hs.push(['content-type', pair[1]]);
    var id = net(req.method, req.url, hs, pair[0], (req.credentials === 'include' ? 1 : 0) | 2, function (err, status, statusText, url, raw, data) {
      if (sig && sig.aborted) return;
      if (err) { reject(new TypeError('Failed to fetch: ' + err)); return; }
      var r = new Response(data, { status: status, statusText: statusText, headers: parseHeaders(raw), url: url });
      r.redirected = url !== req.url;
      resolve(r);
    });
    if (sig) sig.addEventListener('abort', function () { netAbort(id); reject(sig.reason); });
  });
}
class XMLHttpRequest extends EventTarget {
  constructor() {
    super();
    this.readyState = 0; this.status = 0; this.statusText = ''; this.responseText = ''; this.response = ''; this.responseType = '';
    this.responseURL = ''; this.timeout = 0; this.withCredentials = false; this.upload = new EventTarget();
    this._h = []; this._rh = null; this._id = 0; this._async = true;
  }
  open(method, url, async) { this._m = String(method).toUpperCase(); this._u = new URL(String(url), document.baseURI).href; this._async = async !== false; this._h = []; this._rh = null; this.status = 0; this._set(1); }
  setRequestHeader(k, v) { this._h.push([String(k), String(v)]); }
  getResponseHeader(k) { return this._rh ? this._rh.get(k) : null; }
  getAllResponseHeaders() { if (!this._rh) return ''; var s = ''; this._rh.forEach(function (v, k) { s += k + ': ' + v + '\r\n'; }); return s; }
  overrideMimeType() {}
  _set(state) { this.readyState = state; this.dispatchEvent(new Event('readystatechange')); }
  _fire(type) { var e = new Event(type); e.loaded = this.responseText.length; e.total = e.loaded; e.lengthComputable = true; this.dispatchEvent(e); }
  _done(err, status, statusText, url, raw, data) {
    this._id = 0;
    if (err) { this.status = 0; this._set(4); this._fire('error'); this._fire('loadend'); return; }
    this.status = status; this.statusText = statusText; this.responseURL = url; this._rh = parseHeaders(raw);
    var t = this.responseType;
    if (t === 'arraybuffer') this.response = data;
    else if (t === 'blob') this.response = new Blob([data], { type: this._rh.get('content-type') || '' });
    else {
      var text = typeof data === 'string' ? data : new TextDecoder().decode(data);
      this.responseText = text;
      if (t === 'json') { try { this.response = JSON.parse(text); } catch (e) { this.response = null; } } else this.response = text;
    }
    this._set(2); this._set(3); this._set(4); this._fire('load'); this._fire('loadend');
  }
  send(body) {
    var pair = bodyOf(body), hs = this._h.slice(), self = this;
    if (pair[1] && !hs.some(function (h) { return h[0].toLowerCase() === 'content-type'; })) hs.push(['content-type', pair[1]]);
    var flags = (this.withCredentials ? 1 : 0) | (this.responseType === 'arraybuffer' || this.responseType === 'blob' ? 2 : 0);
    if (!this._async) { this._done.apply(this, netSync(this._m, this._u, hs, pair[0], flags)); return; }
    this._id = net(this._m, this._u, hs, pair[0], flags, function () { self._done.apply(self, arguments); });
    if (this.timeout > 0) setTimeout(function () { if (!self._id) return; netAbort(self._id); self._id = 0; self.status = 0; self._set(4); self._fire('timeout'); self._fire('loadend'); }, this.timeout);
  }
  abort() { if (this._id) { netAbort(this._id); this._id = 0; this._set(4); this._fire('abort'); this._fire('loadend'); } this.readyState = 0; }
}
['UNSENT', 'OPENED', 'HEADERS_RECEIVED', 'LOADING', 'DONE'].forEach(function (n, i) { XMLHttpRequest[n] = XMLHttpRequest.prototype[n] = i; });

// ---- TreeWalker / NodeIterator
var NodeFilter = { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3, SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 1, SHOW_ATTRIBUTE: 2, SHOW_TEXT: 4, SHOW_COMMENT: 128, SHOW_DOCUMENT: 256, SHOW_DOCUMENT_FRAGMENT: 1024 };
class TreeWalker {
  constructor(root, show, filter) { this.root = root; this.whatToShow = show == null ? 0xFFFFFFFF : show >>> 0; this.filter = filter || null; this.currentNode = root; }
  _accept(n) {
    if (!((1 << (n.nodeType - 1)) & this.whatToShow)) return 3;
    var f = this.filter;
    return !f ? 1 : typeof f === 'function' ? f(n) : f.acceptNode(n);
  }
  nextNode() {
    var n = this.currentNode, r = 1;
    for (;;) {
      while (r !== 2 && n.firstChild) { n = n.firstChild; r = this._accept(n); if (r === 1) return this.currentNode = n; }
      var s = null;
      for (var t = n; t; t = t.parentNode) { if (t === this.root) return null; s = t.nextSibling; if (s) break; }
      if (!s) return null;
      n = s; r = this._accept(n);
      if (r === 1) return this.currentNode = n;
    }
  }
  previousNode() {
    var n = this.currentNode;
    while (n !== this.root) {
      var s = n.previousSibling;
      while (s) {
        n = s; var r = this._accept(n);
        while (r !== 2 && n.lastChild) { n = n.lastChild; r = this._accept(n); }
        if (r === 1) return this.currentNode = n;
        s = n.previousSibling;
      }
      if (n === this.root || !n.parentNode) return null;
      n = n.parentNode;
      if (this._accept(n) === 1) return this.currentNode = n;
    }
    return null;
  }
  parentNode() { var n = this.currentNode; while (n && n !== this.root) { n = n.parentNode; if (n && this._accept(n) === 1) return this.currentNode = n; } return null; }
  firstChild() { for (var c = this.currentNode.firstChild; c; c = c.nextSibling) if (this._accept(c) === 1) return this.currentNode = c; return null; }
  lastChild() { for (var c = this.currentNode.lastChild; c; c = c.previousSibling) if (this._accept(c) === 1) return this.currentNode = c; return null; }
  nextSibling() { for (var c = this.currentNode.nextSibling; c; c = c.nextSibling) if (this._accept(c) === 1) return this.currentNode = c; return null; }
  previousSibling() { for (var c = this.currentNode.previousSibling; c; c = c.previousSibling) if (this._accept(c) === 1) return this.currentNode = c; return null; }
}
Document.prototype.createTreeWalker = function (root, show, filter) { return new TreeWalker(root, show, filter); };
Document.prototype.createNodeIterator = function (root, show, filter) { var w = new TreeWalker(root, show, filter); w.referenceNode = root; w.detach = function () {}; return w; };
)JS"
R"JS(
// ---- smaller pieces pages expect to find
function zeroRect() { return { x: 0, y: 0, width: 0, height: 0, top: 0, left: 0, right: 0, bottom: 0 }; }
Document.prototype.createRange = function () {
  return {
    setStart: function () {}, setEnd: function () {}, setStartBefore: function () {}, setEndAfter: function () {}, selectNode: function () {}, selectNodeContents: function () {},
    collapse: function () {}, detach: function () {}, cloneRange: function () { return this; }, getBoundingClientRect: zeroRect, getClientRects: function () { return []; },
    createContextualFragment: function (html) { var t = document.createElement('div'); t.innerHTML = html; var f = document.createDocumentFragment(); while (t.firstChild) f.appendChild(t.firstChild); return f; },
    commonAncestorContainer: document, collapsed: true, startOffset: 0, endOffset: 0
  };
};
G.getSelection = Document.prototype.getSelection = function () {
  return { rangeCount: 0, isCollapsed: true, anchorNode: null, focusNode: null, type: 'None', toString: function () { return ''; }, removeAllRanges: function () {}, addRange: function () {}, collapse: function () {}, getRangeAt: function () { return document.createRange(); } };
};
Document.prototype.elementFromPoint = function () { return document.body; };
Document.prototype.elementsFromPoint = function () { return [document.body]; };
Document.prototype.execCommand = function () { return false; };
Document.prototype.queryCommandSupported = function () { return false; };
Document.prototype.adoptNode = function (n) { return n; };
Document.prototype.importNode = function (n, deep) { return n.cloneNode(!!deep); };
function inertDocument(title) {
  var html = document.createElement('html'), head = document.createElement('head'), body = document.createElement('body');
  html.appendChild(head); html.appendChild(body);
  if (title !== undefined && title !== null) { var t = document.createElement('title'); t.textContent = String(title); head.appendChild(t); }
  var d = {
    nodeType: 9, nodeName: '#document', documentElement: html, head: head, body: body, defaultView: null, readyState: 'complete', compatMode: 'CSS1Compat',
    createElement: function (n) { return document.createElement(n); }, createElementNS: function (ns, n) { return document.createElementNS(ns, n); },
    createTextNode: function (t) { return document.createTextNode(t); }, createComment: function (t) { return document.createComment(t); },
    createDocumentFragment: function () { return document.createDocumentFragment(); }, createEvent: function (t) { return document.createEvent(t); },
    createRange: function () { return document.createRange(); }, createTreeWalker: function (r, w, f) { return document.createTreeWalker(r, w, f); },
    importNode: function (n, deep) { return n.cloneNode(!!deep); }, adoptNode: function (n) { return n; },
    querySelector: function (q) { return html.querySelector(q); }, querySelectorAll: function (q) { return html.querySelectorAll(q); },
    getElementById: function (id) { return html.querySelector('#' + CSS.escape(String(id))); },
    getElementsByTagName: function (n) { return html.getElementsByTagName(n); }, getElementsByClassName: function (n) { return html.getElementsByClassName(n); },
    addEventListener: function () {}, removeEventListener: function () {}, dispatchEvent: function () { return true; },
    open: function () { body.innerHTML = ''; return d; }, close: function () {}, write: function (h) { body.insertAdjacentHTML('beforeend', String(h)); },
    appendChild: function (n) { return html.appendChild(n); }, contains: function (n) { return html.contains(n); }
  };
  Object.defineProperty(d, 'title', { get: function () { var t = head.querySelector('title'); return t ? t.textContent : ''; }, set: function (v) { var t = head.querySelector('title') || head.appendChild(document.createElement('title')); t.textContent = v; } });
  d.implementation = { hasFeature: function () { return true; }, createHTMLDocument: inertDocument, createDocument: function () { return inertDocument(); } };
  return d;
}
Object.defineProperty(Document.prototype, 'implementation', { get: function () { return { hasFeature: function () { return true; }, createHTMLDocument: inertDocument, createDocument: function () { return inertDocument(); }, createDocumentType: function () { return null; } }; }, configurable: true });
Object.defineProperty(Document.prototype, 'styleSheets', { get: function () { return []; }, configurable: true });
Object.defineProperty(Document.prototype, 'fonts', { get: function () { return { ready: Promise.resolve(), status: 'loaded', check: function () { return true; }, load: function () { return Promise.resolve([]); }, addEventListener: function () {}, removeEventListener: function () {} }; }, configurable: true });
Object.defineProperty(Document.prototype, 'scrollingElement', { get: function () { return document.documentElement; }, configurable: true });
HTMLElement.prototype.animate = function () { return { cancel: function () {}, finish: function () {}, play: function () {}, pause: function () {}, finished: Promise.resolve(), addEventListener: function () {}, removeEventListener: function () {} }; };
HTMLElement.prototype.getAnimations = function () { return []; };
HTMLElement.prototype.setPointerCapture = HTMLElement.prototype.releasePointerCapture = HTMLElement.prototype.scrollTo = HTMLElement.prototype.scroll = HTMLElement.prototype.scrollBy = HTMLElement.prototype.requestFullscreen = function () {};
Object.defineProperty(HTMLElement.prototype, 'isContentEditable', { get: function () { return false; }, configurable: true });
)JS"
R"JS(
function prop(ctor, name, get, set) { Object.defineProperty(ctor.prototype, name, { get: get, set: set, configurable: true, enumerable: true }); }
function textProp(ctor) { prop(ctor, 'text', function () { return this.textContent; }, function (v) { this.textContent = v; }); }
[HTMLScriptElement, HTMLAnchorElement, HTMLOptionElement, HTMLTitleElement].forEach(textProp);
// getContext (HTML 4.12.5.1): a 2D or WebGL 1 context, made the first time and the same one after; null for
// another kind than the canvas already has
var webglContext = G.__webglContext, canvas2d = G.__canvas2d, canvasReset = G.__canvasReset, canvasDataURL = G.__canvasDataURL;
delete G.__webglContext; delete G.__canvas2d; delete G.__canvasReset; delete G.__canvasDataURL;
var canvasKinds = new WeakMap();
HTMLCanvasElement.prototype.getContext = function (type, attributes) {
  type = String(type);
  var kind = type === 'experimental-webgl' ? 'webgl' : type, had = canvasKinds.get(this);
  if (had && had !== kind) return null;
  var ctx = kind === '2d' ? canvas2d(this, attributes) : kind === 'webgl' ? webglContext(this, type, attributes) : null;
  if (ctx) canvasKinds.set(this, kind);
  return ctx;
};
// width and height reflect the attributes as unsigned longs with the bitmap's defaults; setting either starts
// the bitmap afresh, even with the size it had (HTML 4.12.5)
[['width', 300], ['height', 150]].forEach(function (d) {
  Object.defineProperty(HTMLCanvasElement.prototype, d[0], {
    get: function () {
      var m = /^[ \t\n\f\r]*\+?(\d+)/.exec(this.getAttribute(d[0]) || '');
      var n = m ? Number(m[1]) : NaN;
      return n >= 0 && n <= 2147483647 ? n : d[1];
    },
    set: function (v) { v = v >>> 0; this.setAttribute(d[0], String(v > 2147483647 ? d[1] : v)); canvasReset(this); },
    enumerable: true, configurable: true
  });
});
HTMLCanvasElement.prototype.toDataURL = function (type, quality) { return canvasDataURL(this, type, quality); };
HTMLCanvasElement.prototype.toBlob = function (callback, type, quality) {
  if (typeof callback !== 'function') throw new TypeError("Failed to execute 'toBlob' on 'HTMLCanvasElement': parameter 1 is not of type 'BlobCallback'.");
  var url = canvasDataURL(this, type, quality);
  setTimeout(function () {
    if (url === 'data:,') { callback(null); return; }
    var comma = url.indexOf(','), bytes = atob(url.slice(comma + 1)), data = new Uint8Array(bytes.length);
    for (var i = 0; i < bytes.length; i++) data[i] = bytes.charCodeAt(i);
    callback(new Blob([data], { type: url.slice(5, url.indexOf(';')) }));
  }, 0);
};
// DOMMatrix (Geometry Interfaces 1, 6), the 2D part a canvas uses: a b c d e f, also named m11 m12 m21 m22 m41 m42
class DOMMatrixReadOnly {
  constructor(init) {
    var v = [1, 0, 0, 1, 0, 0];
    if (typeof init === 'string') {
      var m = /matrix\(([^)]*)\)/.exec(init);
      if (m) v = m[1].split(',').map(Number);
    } else if (init && init.length === 6) v = Array.prototype.map.call(init, Number);
    else if (init && init.length === 16) v = [init[0], init[1], init[4], init[5], init[12], init[13]].map(Number);
    else if (init !== undefined) throw new TypeError("Failed to construct 'DOMMatrix': The sequence must contain 6 or 16 elements.");
    this.a = v[0]; this.b = v[1]; this.c = v[2]; this.d = v[3]; this.e = v[4]; this.f = v[5];
  }
  get m11() { return this.a; } get m12() { return this.b; } get m21() { return this.c; } get m22() { return this.d; }
  get m41() { return this.e; } get m42() { return this.f; }
  get m13() { return 0; } get m14() { return 0; } get m23() { return 0; } get m24() { return 0; } get m31() { return 0; } get m32() { return 0; }
  get m33() { return 1; } get m34() { return 0; } get m43() { return 0; } get m44() { return 1; }
  get is2D() { return true; }
  get isIdentity() { return this.a === 1 && this.b === 0 && this.c === 0 && this.d === 1 && this.e === 0 && this.f === 0; }
  multiply(o) {
    var m = new DOMMatrix([o.a, o.b, o.c, o.d, o.e, o.f]);
    return new DOMMatrix([this.a * m.a + this.c * m.b, this.b * m.a + this.d * m.b, this.a * m.c + this.c * m.d, this.b * m.c + this.d * m.d,
                          this.a * m.e + this.c * m.f + this.e, this.b * m.e + this.d * m.f + this.f]);
  }
  translate(x, y) { return this.multiply({ a: 1, b: 0, c: 0, d: 1, e: x || 0, f: y || 0 }); }
  scale(x, y) { if (y === undefined) y = x === undefined ? 1 : x; return this.multiply({ a: x === undefined ? 1 : x, b: 0, c: 0, d: y, e: 0, f: 0 }); }
  rotate(deg) { var r = (deg || 0) * Math.PI / 180, cs = Math.cos(r), sn = Math.sin(r); return this.multiply({ a: cs, b: sn, c: -sn, d: cs, e: 0, f: 0 }); }
  inverse() {
    var det = this.a * this.d - this.b * this.c;
    if (!det) return new DOMMatrix([NaN, NaN, NaN, NaN, NaN, NaN]);
    return new DOMMatrix([this.d / det, -this.b / det, -this.c / det, this.a / det, (this.c * this.f - this.d * this.e) / det, (this.b * this.e - this.a * this.f) / det]);
  }
  transformPoint(p) { p = p || {}; var x = p.x || 0, y = p.y || 0; return new DOMPoint(this.a * x + this.c * y + this.e, this.b * x + this.d * y + this.f, p.z || 0, p.w === undefined ? 1 : p.w); }
  toFloat32Array() { return new Float32Array([this.a, this.b, 0, 0, this.c, this.d, 0, 0, 0, 0, 1, 0, this.e, this.f, 0, 1]); }
  toFloat64Array() { return new Float64Array([this.a, this.b, 0, 0, this.c, this.d, 0, 0, 0, 0, 1, 0, this.e, this.f, 0, 1]); }
  toString() { return 'matrix(' + [this.a, this.b, this.c, this.d, this.e, this.f].join(', ') + ')'; }
  toJSON() { return { a: this.a, b: this.b, c: this.c, d: this.d, e: this.e, f: this.f, is2D: true, isIdentity: this.isIdentity }; }
  static fromMatrix(o) { o = o || {}; return new this([o.a === undefined ? (o.m11 === undefined ? 1 : o.m11) : o.a, o.b === undefined ? (o.m12 || 0) : o.b, o.c === undefined ? (o.m21 || 0) : o.c,
                                                       o.d === undefined ? (o.m22 === undefined ? 1 : o.m22) : o.d, o.e === undefined ? (o.m41 || 0) : o.e, o.f === undefined ? (o.m42 || 0) : o.f]); }
}
class DOMMatrix extends DOMMatrixReadOnly {
  multiplySelf(o) { var m = this.multiply(o); this.a = m.a; this.b = m.b; this.c = m.c; this.d = m.d; this.e = m.e; this.f = m.f; return this; }
  translateSelf(x, y) { return this.multiplySelf({ a: 1, b: 0, c: 0, d: 1, e: x || 0, f: y || 0 }); }
  scaleSelf(x, y) { var m = this.scale(x, y); return this.multiplySelf({ a: 1, b: 0, c: 0, d: 1, e: 0, f: 0 }), Object.assign(this, { a: m.a, b: m.b, c: m.c, d: m.d, e: m.e, f: m.f }); }
  rotateSelf(deg) { var m = this.rotate(deg); return Object.assign(this, { a: m.a, b: m.b, c: m.c, d: m.d, e: m.e, f: m.f }); }
  invertSelf() { var m = this.inverse(); return Object.assign(this, { a: m.a, b: m.b, c: m.c, d: m.d, e: m.e, f: m.f }); }
}
[['DOMMatrix', DOMMatrix], ['DOMMatrixReadOnly', DOMMatrixReadOnly], ['WebKitCSSMatrix', DOMMatrix]].forEach(function (e) {
  Object.defineProperty(G, e[0], { value: e[1], writable: true, configurable: true });
});
)JS"
R"JS(
// ---- media elements (HTML 4.8.11) and Media Source Extensions, on the engine's Media Foundation players
var mediaNative = G.__media; delete G.__media;
var mediaOf = new WeakMap(), elementOfPlayer = new Map(), objectURLs = new Map();
var mediaKey = {};
class TimeRanges {
  constructor(key, list) { if (key !== mediaKey) throw new TypeError('Illegal constructor'); Object.defineProperty(this, '_r', { value: list || [] }); }
  get length() { return this._r.length / 2; }
  start(i) { i = i >>> 0; if (i >= this.length) throw new DOMException('The index provided (' + i + ') is greater than or equal to the maximum bound (' + this.length + ').', 'IndexSizeError'); return this._r[2 * i]; }
  end(i) { i = i >>> 0; if (i >= this.length) throw new DOMException('The index provided (' + i + ') is greater than or equal to the maximum bound (' + this.length + ').', 'IndexSizeError'); return this._r[2 * i + 1]; }
}
var mediaErrorMessages = ['', 'The fetching of the media was aborted.', 'A network error stopped the fetching of the media.',
                          'The media could not be decoded.', 'The media or its source is not supported.'];
class MediaError {
  constructor(key, code) { if (key !== mediaKey) throw new TypeError('Illegal constructor'); Object.defineProperty(this, 'code', { value: code, enumerable: true }); Object.defineProperty(this, 'message', { value: mediaErrorMessages[code] || '', enumerable: true }); }
}
['MEDIA_ERR_ABORTED', 'MEDIA_ERR_NETWORK', 'MEDIA_ERR_DECODE', 'MEDIA_ERR_SRC_NOT_SUPPORTED'].forEach(function (n, i) {
  Object.defineProperty(MediaError, n, { value: i + 1, enumerable: true });
  Object.defineProperty(MediaError.prototype, n, { value: i + 1, enumerable: true });
});
// A media element's player and what this side keeps of it: the play() promises waiting, the error, the source
function playerFor(el) {
  var st = mediaOf.get(el);
  if (!st) {
    st = { id: mediaNative.create(el, el.localName === 'video'), waiting: [], error: null, currentSrc: '', loaded: false, source: null, defaultRate: 1, srcObject: null };
    mediaOf.set(el, st);
    if (st.id >= 0) elementOfPlayer.set(st.id, el);
  }
  return st;
}
function mediaState(el) { var st = mediaOf.get(el); return st && st.id >= 0 && st.loaded ? mediaNative.state(st.id) : null; }
function settlePlays(st, error) {
  var w = st.waiting;
  st.waiting = [];
  w.forEach(function (p) { error ? p.reject(error) : p.resolve(); });
}
// The resource selection algorithm (4.8.11.5), simplified: srcObject, the src attribute, or the first <source> whose
// type can be played; a blob: URL of a MediaSource attaches that MediaSource
function loadMedia(el) {
  var st = playerFor(el);
  st.error = null;
  settlePlays(st, new DOMException('The play() request was interrupted by a new load request.', 'AbortError'));
  if (st.source) { st.source._detach(); st.source = null; }
  var url = null, target = st.srcObject;
  if (!target) {
    var src = el.getAttribute('src');
    if (src !== null) url = src === '' ? '' : new URL(src, document.baseURI).href;
    else
      for (var s of el.querySelectorAll('source')) {
        var t = s.getAttribute('type');
        if (s.getAttribute('src') !== null && (!t || mediaNative.canPlay(t) > 0)) { url = new URL(s.getAttribute('src'), document.baseURI).href; break; }
      }
    if (url && objectURLs.get(url) instanceof MediaSource) target = objectURLs.get(url);
  }
  st.currentSrc = url || '';
  if (st.id < 0) { mediaFail(el, 4); return; }
  if (target instanceof MediaSource) {
    if (target.readyState !== 'closed') { mediaFail(el, 4); return; }
    st.source = target;
    st.loaded = true;
    target._attach(el);
    mediaNative.load(st.id, 'tbmse:' + target._id);
  } else if (url) {
    st.loaded = true;
    mediaNative.load(st.id, url);
  } else if (el.hasAttribute('src') || st.srcObject === null) {
    st.loaded = false;
  }
  if (el.hasAttribute('autoplay')) mediaNative.play(st.id);
}
function mediaFail(el, code) {
  var st = playerFor(el);
  st.error = new MediaError(mediaKey, code);
  settlePlays(st, new DOMException(mediaErrorMessages[code], 'NotSupportedError'));
  setTimeout(function () { el.dispatchEvent(new Event('error')); }, 0);
}
var MP = HTMLMediaElement.prototype;
delete MP.paused; delete MP.ended; delete MP.currentTime; delete MP.duration; delete MP.volume; delete MP.readyState; delete MP.networkState; delete MP.playbackRate;
function mediaProp(name, get, set) { Object.defineProperty(MP, name, { get: get, set: set, enumerable: true, configurable: true }); }
var NS = function (el) { return mediaState(el); };
mediaProp('src', function () { var v = this.getAttribute('src'); return v === null ? '' : new URL(v, document.baseURI).href; }, function (v) { this.setAttribute('src', String(v)); loadMedia(this); });
mediaProp('srcObject', function () { var st = mediaOf.get(this); return st ? st.srcObject : null; }, function (v) { playerFor(this).srcObject = v === undefined ? null : v; loadMedia(this); });
mediaProp('currentSrc', function () { var st = mediaOf.get(this); return st ? st.currentSrc : ''; });
mediaProp('currentTime', function () { var s = NS(this); return s ? s[0] : 0; }, function (v) { var st = playerFor(this); v = Number(v); if (!isFinite(v)) throw new TypeError("Failed to set the 'currentTime' property on 'HTMLMediaElement': The provided double value is non-finite."); if (st.id >= 0 && st.loaded) mediaNative.seek(st.id, v); });
mediaProp('duration', function () { var st = mediaOf.get(this), s = NS(this); if (st && st.source) return this.readyState > 0 ? st.source._duration : NaN; return s ? s[1] : NaN; });
mediaProp('paused', function () { var s = NS(this), st = mediaOf.get(this); return s ? (s[2] && !st.stalled) || (s[3] && !!st.endPaused) : true; });
mediaProp('ended', function () { var s = NS(this); return s ? s[3] : false; });
mediaProp('readyState', function () {
  var st = mediaOf.get(this), s = NS(this);
  return st && st.source ? st.rs || 0 : s ? s[4] : 0;  // a MediaSource's follows what is buffered (mseMonitor)
});
mediaProp('networkState', function () { var s = NS(this); return s ? s[5] : (this.currentSrc ? 1 : 0); });
mediaProp('seeking', function () { var s = NS(this); return s ? s[6] : false; });
mediaProp('volume', function () { var s = NS(this); return s ? s[7] : (playerFor(this).volume === undefined ? 1 : playerFor(this).volume); }, function (v) {
  v = Number(v);
  if (!(v >= 0 && v <= 1)) throw new DOMException("Failed to set the 'volume' property on 'HTMLMediaElement': The volume provided (" + v + ') is outside the range [0, 1].', 'IndexSizeError');
  var st = playerFor(this); st.volume = v; if (st.id >= 0) mediaNative.set(st.id, 'volume', v);
  var el = this; setTimeout(function () { el.dispatchEvent(new Event('volumechange')); }, 0);
});
mediaProp('muted', function () { var s = NS(this); return s ? s[8] : !!playerFor(this).muted; }, function (v) {
  var st = playerFor(this); st.muted = !!v; if (st.id >= 0) mediaNative.set(st.id, 'muted', !!v);
  var el = this; setTimeout(function () { el.dispatchEvent(new Event('volumechange')); }, 0);
});
mediaProp('playbackRate', function () { var s = NS(this); return s ? s[9] : 1; }, function (v) { var st = playerFor(this); if (st.id >= 0) mediaNative.set(st.id, 'playbackRate', Number(v)); });
mediaProp('defaultPlaybackRate', function () { return playerFor(this).defaultRate; }, function (v) { playerFor(this).defaultRate = Number(v); });
mediaProp('preservesPitch', function () { return true; }, function () {});
mediaProp('error', function () { var st = mediaOf.get(this); if (!st) return null; var s = NS(this); return st.error || (s && s[12] ? new MediaError(mediaKey, s[12]) : null); });
mediaProp('buffered', function () { var st = mediaOf.get(this); return new TimeRanges(mediaKey, !st || st.id < 0 || !st.loaded ? [] : st.source ? st.source._buffered() : mediaNative.buffered(st.id)); });
mediaProp('seekable', function () { var st = mediaOf.get(this), d = this.duration; if (st && st.source) return new TimeRanges(mediaKey, this.readyState > 0 ? st.source._seekable() : []); return new TimeRanges(mediaKey, isFinite(d) && d > 0 ? [0, d] : []); });
mediaProp('played', function () { return new TimeRanges(mediaKey, []); });
mediaProp('loop', function () { return this.hasAttribute('loop'); }, function (v) { v ? this.setAttribute('loop', '') : this.removeAttribute('loop'); var st = playerFor(this); if (st.id >= 0) mediaNative.set(st.id, 'loop', !!v); });
mediaProp('textTracks', function () { var st = playerFor(this); return st.tracks || (st.tracks = Object.assign(new EventTarget(), { length: 0, getTrackById: function () { return null; }, onaddtrack: null, onremovetrack: null, onchange: null })); });
MP.load = function () { loadMedia(this); };
MP.play = function () {
  var st = playerFor(this), el = this;
  return new Promise(function (resolve, reject) {
    if (st.error && st.error.code === 4) { reject(new DOMException('The element has no supported sources.', 'NotSupportedError')); return; }
    if (st.id < 0) { reject(new DOMException('Media playback is not available.', 'NotSupportedError')); return; }
    if (!st.loaded) loadMedia(el);
    if (!st.loaded) { reject(new DOMException('The element has no supported sources.', 'NotSupportedError')); return; }
    st.waiting.push({ resolve: resolve, reject: reject });
    if (!st.stalled) mediaNative.play(st.id);  // (a stalled one plays on by itself when data comes)
  });
};
MP.pause = function () {
  var st = playerFor(this);
  settlePlays(st, new DOMException('The play() request was interrupted by a call to pause().', 'AbortError'));
  if (st.stalled) {  // its player is paused already, waiting for data
    st.stalled = false;
    mseFire(this, 'timeupdate');
    mseFire(this, 'pause');
    return;
  }
  if (st.id >= 0 && st.loaded) {
    var s = mediaNative.state(st.id);
    if (s && !s[2] && this.paused) st.quietPause = true;  // paused already by reaching the end: the player's own pause is no event
    mediaNative.pause(st.id);
  }
};
MP.fastSeek = function (t) { this.currentTime = t; };
MP.canPlayType = function (type) { return ['', 'maybe', 'probably'][mediaNative.canPlay(String(type))] || ''; };
MP.addTextTrack = function (kind, label, language) { return Object.assign(new EventTarget(), { kind: kind, label: label || '', language: language || '', mode: 'hidden', cues: [], activeCues: [], addCue: function (c) { this.cues.push(c); }, removeCue: function () {} }); };
MP.setSinkId = function () { return Promise.resolve(); };
MP.sinkId = '';
Object.defineProperty(MP, 'captureStream', { value: undefined, writable: true, configurable: true });
var VP = HTMLVideoElement.prototype;
delete VP.width; delete VP.height;
Object.defineProperty(VP, 'videoWidth', { get: function () { var s = NS(this); return s ? s[10] : 0; }, enumerable: true, configurable: true });
Object.defineProperty(VP, 'videoHeight', { get: function () { var s = NS(this); return s ? s[11] : 0; }, enumerable: true, configurable: true });
[['width', 'width'], ['height', 'height']].forEach(function (d) {
  Object.defineProperty(VP, d[0], { get: function () { var v = parseInt(this.getAttribute(d[1]), 10); return v >= 0 ? v : 0; }, set: function (v) { this.setAttribute(d[1], String(v >>> 0)); }, enumerable: true, configurable: true });
});
VP.getVideoPlaybackQuality = function () { return { creationTime: performance.now(), totalVideoFrames: 0, droppedVideoFrames: 0, corruptedVideoFrames: 0 }; };
VP.requestVideoFrameCallback = function (cb) {
  var el = this;
  return requestAnimationFrame(function (now) { cb(now, { presentationTime: now, expectedDisplayTime: now, width: el.videoWidth, height: el.videoHeight, mediaTime: el.currentTime, presentedFrames: 0 }); });
};
VP.cancelVideoFrameCallback = function (h) { cancelAnimationFrame(h); };
// what the players and sources report, as events (media_pump)
mediaNative.hooks(function (kind, id, type) {
  try {
    var el = elementOfPlayer.get(id);
    if (!el) return;
    var st = mediaOf.get(el);
    if (st.source) {
      mseMonitor(el);
      // a MediaSource element's ready state comes from what is buffered, and these events with it
      if (type === 'loadeddata' || type === 'canplay' || type === 'canplaythrough' || type === 'playing' || type === 'waiting') return;
    }
    if (type === 'pause' && st.quietPause) { st.quietPause = false; return; }
    if (type === 'play' && st.quietPlay) { st.quietPlay = false; return; }
    if (type === 'playing') settlePlays(st);
    if (type === 'error') { var s = mediaNative.state(id); settlePlays(st, new DOMException(mediaErrorMessages[s[12]] || 'The media could not be played.', 'NotSupportedError')); }
    if (type === 'ended' && !el.loop) {  // reaching the end pauses (HTML 4.8.11.8)
      st.endPaused = true;
      el.dispatchEvent(new Event('pause'));
    }
    if (type === 'play') st.endPaused = false;
    el.dispatchEvent(new Event(type));
    if (type === 'play' && st.source) {  // HTML play(): waiting, or notify about playing
      if ((st.rs || 0) >= 3) mediaPlaying(el); else mseFire(el, 'waiting');
    }
  } catch (e) { reportError(e); }
});
// notify about playing (HTML 4.8.11.8): playing, and the play() promises resolve
function mediaPlaying(el) { mseTask(function () { el.dispatchEvent(new Event('playing')); settlePlays(mediaOf.get(el)); }); }
)JS"
R"JS(
// -- MediaSource and SourceBuffer (Media Source Extensions). The bytes are parsed and buffered natively (mse.cpp) and
// played as a media source of the element's player; readyState, updating and the events are kept here.
function mseTask(fn) { setTimeout(fn, 0); }
function mseFire(target, type) { mseTask(function () { target.dispatchEvent(new Event(type)); }); }
class SourceBufferList extends EventTarget {
  constructor(key) { if (key !== mediaKey) throw new TypeError('Illegal constructor'); super(); Object.defineProperty(this, '_l', { value: [] }); this.onaddsourcebuffer = null; this.onremovesourcebuffer = null; }
  get length() { return this._l.length; }
  [Symbol.iterator]() { return this._l[Symbol.iterator](); }
}
function listAdd(list, sb) { list._l.push(sb); list[list._l.length - 1] = sb; mseFire(list, 'addsourcebuffer'); }
function listRemove(list, sb) {
  var i = list._l.indexOf(sb);
  if (i < 0) return;
  list._l.splice(i, 1);
  for (var k = 0; k <= list._l.length; k++) { if (k < list._l.length) list[k] = list._l[k]; else delete list[k]; }
  mseFire(list, 'removesourcebuffer');
}
function mseError(what, type, message, name) { return new DOMException("Failed to execute '" + what + "' on '" + type + "': " + message, name); }
class MediaSource extends EventTarget {
  constructor() {
    super();
    var id = mediaNative.mseCreate();
    if (id < 0) throw new DOMException('Media Source Extensions are not available.', 'NotSupportedError');
    Object.defineProperty(this, '_id', { value: id });
    Object.defineProperty(this, '_buffers', { value: new SourceBufferList(mediaKey) });
    Object.defineProperty(this, '_active', { value: new SourceBufferList(mediaKey) });
    Object.defineProperty(this, '_el', { value: null, writable: true });
    Object.defineProperty(this, '_state', { value: 'closed', writable: true });
    Object.defineProperty(this, '_duration', { value: NaN, writable: true });
    Object.defineProperty(this, '_live', { value: null, writable: true });
    Object.defineProperty(this, '_metadata', { value: false, writable: true });  // every SourceBuffer has had an initialization segment
    this.onsourceopen = null; this.onsourceended = null; this.onsourceclose = null;
  }
  get readyState() { return this._state; }
  get sourceBuffers() { return this._buffers; }
  get activeSourceBuffers() { return this._active; }
  get duration() { return this._state === 'closed' ? NaN : this._duration; }
  set duration(v) {
    v = Number(v);
    if (isNaN(v) || v < 0) throw new TypeError("Failed to set the 'duration' property on 'MediaSource': The value provided (" + v + ') is outside the range [0, Infinity].');
    if (this._state !== 'open') throw new DOMException("Failed to set the 'duration' property on 'MediaSource': The MediaSource's readyState is not 'open'.", 'InvalidStateError');
    if (this._updating()) throw new DOMException("Failed to set the 'duration' property on 'MediaSource': The 'updating' attribute is true on one or more of this MediaSource's SourceBuffers.", 'InvalidStateError');
    var highest = -Infinity;
    this._buffers._l.forEach(function (b) { var h = mediaNative.sbHighest(b._id); if (h > highest) highest = h; });
    if (v < highest) throw new DOMException("Failed to set the 'duration' property on 'MediaSource': Setting duration below highest presentation timestamp of any buffered coded frames is disallowed.", 'InvalidStateError');
    this._setDuration(v);
  }
  _updating() { return this._buffers._l.some(function (b) { return b._updating; }); }
  // the duration change algorithm (MSE 2.4.6)
  _setDuration(v) {
    if (this._duration === v) return;
    this._duration = v;
    mediaNative.mseDuration(this._id, v);
    if (this._el && this._el.readyState > 0) mseFire(this._el, 'durationchange');
  }
  addSourceBuffer(type) {
    type = String(type);
    if (!type) throw new TypeError("Failed to execute 'addSourceBuffer' on 'MediaSource': The type provided is empty.");
    if (!mediaNative.mseIsTypeSupported(type)) throw mseError('addSourceBuffer', 'MediaSource', "The type provided ('" + type + "') is unsupported.", 'NotSupportedError');
    if (this._state !== 'open') throw mseError('addSourceBuffer', 'MediaSource', "The MediaSource's readyState is not 'open'.", 'InvalidStateError');
    var id = mediaNative.mseAddSourceBuffer(this._id, type);
    if (id === -1) throw mseError('addSourceBuffer', 'MediaSource', "The type provided ('" + type + "') is unsupported.", 'NotSupportedError');
    if (id < 0) throw mseError('addSourceBuffer', 'MediaSource', 'This MediaSource has reached the limit of SourceBuffer objects it can handle. No additional SourceBuffer objects may be added.', 'QuotaExceededError');
    var sb = new SourceBuffer(mediaKey, id, this);
    listAdd(this._buffers, sb);
    return sb;
  }
  removeSourceBuffer(sb) {
    if (!(sb instanceof SourceBuffer)) throw new TypeError("Failed to execute 'removeSourceBuffer' on 'MediaSource': parameter 1 is not of type 'SourceBuffer'.");
    if (this._buffers._l.indexOf(sb) < 0) throw mseError('removeSourceBuffer', 'MediaSource', 'The SourceBuffer provided is not contained in this MediaSource.', 'NotFoundError');
    sb._stop();
    mediaNative.sbRemoveFrom(sb._id);
    sb._removed = true;
    listRemove(this._active, sb);
    listRemove(this._buffers, sb);
  }
  endOfStream(error) {
    if (this._state !== 'open') throw mseError('endOfStream', 'MediaSource', "The MediaSource's readyState is not 'open'.", 'InvalidStateError');
    if (this._updating()) throw mseError('endOfStream', 'MediaSource', "The 'updating' attribute is true on one or more of this MediaSource's SourceBuffers.", 'InvalidStateError');
    if (error !== undefined && error !== 'network' && error !== 'decode') throw new TypeError("Failed to execute 'endOfStream' on 'MediaSource': The provided value '" + error + "' is not a valid enum value of type EndOfStreamError.");
    this._end(error);
  }
  // the end of stream algorithm (MSE 2.4.7)
  _end(error) {
    this._state = 'ended';
    mseFire(this, 'sourceended');
    if (error === undefined) {
      var highest = 0;
      this._buffers._l.forEach(function (b) { var r = mediaNative.sbBuffered(b._id); if (r.length && r[r.length - 1] > highest) highest = r[r.length - 1]; });
      this._setDuration(highest);
      mediaNative.mseEndOfStream(this._id, true);
      if (this._el) mseMonitor(this._el);
    } else if (this._el) {
      mediaFail(this._el, error === 'network' ? 2 : 3);
    }
  }
  // appendBuffer() and remove() on an ended MediaSource open it again
  _reopen() {
    if (this._state !== 'ended') return;
    this._state = 'open';
    mediaNative.mseEndOfStream(this._id, false);
    mseFire(this, 'sourceopen');
  }
  setLiveSeekableRange(start, end) {
    if (this._state !== 'open') throw mseError('setLiveSeekableRange', 'MediaSource', "The MediaSource's readyState is not 'open'.", 'InvalidStateError');
    start = Number(start); end = Number(end);
    if (!(start >= 0) || !(start <= end)) throw new TypeError("Failed to execute 'setLiveSeekableRange' on 'MediaSource': The start provided (" + start + ') is outside the range (0, ' + end + ').');
    this._live = [start, end];
  }
  clearLiveSeekableRange() {
    if (this._state !== 'open') throw mseError('clearLiveSeekableRange', 'MediaSource', "The MediaSource's readyState is not 'open'.", 'InvalidStateError');
    this._live = null;
  }
  // attaching to a media element (MSE 2.4.1 "Attaching to a media element") and detaching (2.4.2)
  _attach(el) { this._el = el; this._state = 'open'; mseWatch(el, true); mseFire(this, 'sourceopen'); }
  _detach() {
    var ms = this, st = this._el && mediaOf.get(this._el);
    if (st) { st.rs = 0; st.loadedData = st.stalled = false; mseWatch(this._el, false); }
    this._el = null;
    this._state = 'closed';
    this._duration = NaN;
    this._live = null;
    this._metadata = false;
    this._buffers._l.slice().forEach(function (sb) { sb._stop(); sb._removed = true; listRemove(ms._active, sb); listRemove(ms._buffers, sb); });
    mediaNative.mseDetach(this._id);
    mseFire(this, 'sourceclose');
  }
  // what the element has buffered (MSE 2.4.5's HTMLMediaElement.buffered): where all active SourceBuffers have data
  _buffered() {
    var lists = this._active._l.map(function (b) { return mediaNative.sbBuffered(b._id); });
    if (!lists.length) return [];
    if (this._state === 'ended') {
      var hi = 0;
      lists.forEach(function (r) { if (r.length && r[r.length - 1] > hi) hi = r[r.length - 1]; });
      lists.forEach(function (r) { if (r.length) r[r.length - 1] = hi; });
    }
    return lists.reduce(intersectRanges);
  }
  _seekable() {
    var d = this._duration;
    if (isNaN(d)) return [];
    if (d !== Infinity) return [0, d];
    var b = this._buffered();
    if (this._live) return [Math.min(this._live[0], b.length ? b[0] : Infinity), Math.max(this._live[1], b.length ? b[b.length - 1] : 0)];
    return b.length ? [0, b[b.length - 1]] : [];
  }
  static isTypeSupported(type) { return mediaNative.mseIsTypeSupported(String(type)); }
  static get canConstructInDedicatedWorker() { return false; }
}
// A MediaSource element's readyState follows what is buffered at the current position (MSE 2.4.4 "SourceBuffer
// Monitoring"), with HTML's events for each change (HTML 4.8.11.7); checked as data comes and while it plays
var mseElements = new Set(), mseTimer = 0;
function mseMonitor(el) {
  var st = mediaOf.get(el), ms = st && st.source;
  if (!ms) return;
  var s = mediaNative.state(st.id), rs = ms._metadata ? 1 : 0;
  if (rs && s && s[4] > 0) {  // the player has the source
    var ct = s[0], b = ms._buffered(), ended = ms._state === 'ended', ahead = -1;
    for (var i = 0; i < b.length; i += 2) if (b[i] <= ct + 0.001 && ct < b[i + 1]) ahead = b[i + 1] - ct;
    if (ahead >= 0) rs = ended || ahead >= 1 ? 4 : ahead >= 0.05 ? 3 : 2;
    else if (ended && b.length && ct >= b[b.length - 1] - 0.05) rs = 4;  // at the end of it all
  }
  // Playback stops where the data runs out and goes on when it comes, which the player does not do by itself: it is
  // paused and played again, quietly (paused stays false meanwhile)
  if (rs <= 2 && !st.stalled && !el.paused) { st.stalled = st.quietPause = true; mediaNative.pause(st.id); }
  else if (rs >= 3 && st.stalled) { st.stalled = false; st.quietPlay = true; mediaNative.play(st.id); }
  var old = st.rs || 0;
  st.rs = rs;
  if (rs === old) return;
  if (old < 2 && rs >= 2 && !st.loadedData) { st.loadedData = true; mseFire(el, 'loadeddata'); }
  if (old >= 3 && rs <= 2 && !el.paused) { mseFire(el, 'timeupdate'); mseFire(el, 'waiting'); }
  if (old <= 2 && rs >= 3) { mseFire(el, 'canplay'); if (!el.paused) mediaPlaying(el); }
  if (rs === 4) mseFire(el, 'canplaythrough');
}
function mseWatch(el, on) {
  if (on) mseElements.add(el); else mseElements.delete(el);
  if (mseElements.size && !mseTimer) mseTimer = setInterval(function () { mseElements.forEach(mseMonitor); }, 100);
  else if (!mseElements.size && mseTimer) { clearInterval(mseTimer); mseTimer = 0; }
}
function intersectRanges(a, b) {
  var out = [];
  for (var i = 0, j = 0; i < a.length && j < b.length;) {
    var s = Math.max(a[i], b[j]), e = Math.min(a[i + 1], b[j + 1]);
    if (s < e) out.push(s, e);
    if (a[i + 1] < b[j + 1]) i += 2; else j += 2;
  }
  return out;
}
)JS"
R"JS(
class SourceBuffer extends EventTarget {
  constructor(key, id, source) {
    if (key !== mediaKey) throw new TypeError('Illegal constructor');
    super();
    Object.defineProperty(this, '_id', { value: id });
    Object.defineProperty(this, '_source', { value: source });
    Object.defineProperty(this, '_removed', { value: false, writable: true });
    Object.defineProperty(this, '_updating', { value: false, writable: true });
    Object.defineProperty(this, '_removing', { value: false, writable: true });
    Object.defineProperty(this, '_init', { value: false, writable: true });
    Object.defineProperty(this, '_run', { value: 0, writable: true });  // which append or remove is running
    Object.defineProperty(this, '_mode', { value: 'segments', writable: true });
    Object.defineProperty(this, '_window', { value: [0, Infinity], writable: true });
    this.onupdatestart = null; this.onupdate = null; this.onupdateend = null; this.onerror = null; this.onabort = null;
  }
  _check(what) {
    if (this._removed) throw mseError(what, 'SourceBuffer', 'This SourceBuffer has been removed from the parent media source.', 'InvalidStateError');
    if (this._updating) throw mseError(what, 'SourceBuffer', "This SourceBuffer is still processing an 'appendBuffer' or 'remove' operation.", 'InvalidStateError');
  }
  _set(what) {
    if (this._removed) throw new DOMException("Failed to set the '" + what + "' property on 'SourceBuffer': This SourceBuffer has been removed from the parent media source.", 'InvalidStateError');
    if (this._updating) throw new DOMException("Failed to set the '" + what + "' property on 'SourceBuffer': This SourceBuffer is still processing an 'appendBuffer' or 'remove' operation.", 'InvalidStateError');
  }
  get updating() { return this._updating; }
  get buffered() {
    if (this._removed) throw new DOMException("Failed to read the 'buffered' property from 'SourceBuffer': This SourceBuffer has been removed from the parent media source.", 'InvalidStateError');
    return new TimeRanges(mediaKey, mediaNative.sbBuffered(this._id));
  }
  get mode() { return this._mode; }
  set mode(m) {
    m = String(m);
    if (m !== 'segments' && m !== 'sequence') return;
    this._set('mode');
    this._source._reopen();
    if (!mediaNative.sbMode(this._id, m === 'sequence')) throw new DOMException("Failed to set the 'mode' property on 'SourceBuffer': The mode cannot be changed while a media segment is being parsed.", 'InvalidStateError');
    this._mode = m;
  }
  get timestampOffset() { return mediaNative.sbTimestampOffset(this._id); }
  set timestampOffset(v) {
    v = Number(v);
    if (!isFinite(v)) throw new TypeError("Failed to set the 'timestampOffset' property on 'SourceBuffer': The provided double value is non-finite.");
    this._set('timestampOffset');
    this._source._reopen();
    if (!mediaNative.sbTimestampOffset(this._id, v)) throw new DOMException("Failed to set the 'timestampOffset' property on 'SourceBuffer': The timestamp offset may not be set while the SourceBuffer's append state is 'PARSING_MEDIA_SEGMENT'.", 'InvalidStateError');
  }
  get appendWindowStart() { return this._window[0]; }
  set appendWindowStart(v) {
    v = Number(v);
    this._set('appendWindowStart');
    if (!(v >= 0) || v >= this._window[1]) throw new TypeError("Failed to set the 'appendWindowStart' property on 'SourceBuffer': The value provided (" + v + ') is outside the range [0, ' + this._window[1] + ').');
    this._window = [v, this._window[1]];
    mediaNative.sbAppendWindow(this._id, v, this._window[1]);
  }
  get appendWindowEnd() { return this._window[1]; }
  set appendWindowEnd(v) {
    v = Number(v);
    this._set('appendWindowEnd');
    if (isNaN(v)) throw new TypeError("Failed to set the 'appendWindowEnd' property on 'SourceBuffer': The value provided is NaN.");
    if (v <= this._window[0]) throw new TypeError("Failed to set the 'appendWindowEnd' property on 'SourceBuffer': The value provided (" + v + ') is less than or equal to the minimum value (' + this._window[0] + ').');
    this._window = [this._window[0], v];
    mediaNative.sbAppendWindow(this._id, this._window[0], v);
  }
  // appendBuffer and remove run as tasks after updatestart; abort() and removing the SourceBuffer stop them
  _start(work) {
    var sb = this, run = ++this._run;
    this._updating = true;
    mseTask(function () { if (run === sb._run) sb.dispatchEvent(new Event('updatestart')); });
    mseTask(function () { if (run === sb._run) work(); });
  }
  _finish() {
    this._updating = this._removing = false;
    if (this._source._el) mseMonitor(this._source._el);
    mseFire(this, 'update');
    mseFire(this, 'updateend');
  }
  _stop() {
    if (!this._updating) return;
    ++this._run;
    this._updating = this._removing = false;
    mseFire(this, 'abort');
    mseFire(this, 'updateend');
  }
  appendBuffer(data) {
    if (!(data instanceof ArrayBuffer) && !ArrayBuffer.isView(data)) throw new TypeError("Failed to execute 'appendBuffer' on 'SourceBuffer': The provided value is not of type '(ArrayBuffer or ArrayBufferView)'.");
    // the prepare append algorithm (MSE 3.5.4)
    this._check('appendBuffer');
    var el = this._source._el;
    if (el && el.error) throw mseError('appendBuffer', 'SourceBuffer', 'The HTMLMediaElement.error attribute is not null.', 'InvalidStateError');
    this._source._reopen();
    var bytes = ArrayBuffer.isView(data) ? new Uint8Array(data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength)) : new Uint8Array(data.slice(0));
    var sb = this;
    this._start(function () {
      var r = mediaNative.sbAppend(sb._id, bytes), ms = sb._source;
      if (r[0]) {  // the append error algorithm (MSE 3.5.3)
        sb._updating = false;
        sb.dispatchEvent(new Event('error'));
        sb.dispatchEvent(new Event('updateend'));
        ms._end('decode');
        return;
      }
      if (r[1] !== -1) {  // an initialization segment (MSE 3.5.7)
        if (isNaN(ms._duration)) ms._setDuration(r[1]);
        if (ms._active._l.indexOf(sb) < 0) listAdd(ms._active, sb);
        sb._init = true;
        if (ms._buffers._l.every(function (b) { return b._init; })) ms._metadata = true;
      }
      if (r[2] !== -1 && r[2] > ms._duration) ms._setDuration(r[2]);
      sb._finish();
    });
  }
  remove(start, end) {
    this._check('remove');
    start = Number(start); end = Number(end);
    var d = this._source._duration;
    if (isNaN(d) || !(start >= 0) || start > d) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': The start provided (" + start + ') is outside the range (0, ' + d + ').');
    if (!(end > start)) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': The end value provided (" + end + ') must be greater than the start value provided (' + start + ').');
    this._source._reopen();
    var sb = this;
    this._removing = true;
    this._start(function () { mediaNative.sbRemove(sb._id, start, end); sb._finish(); });
  }
  abort() {
    if (this._removed) throw mseError('abort', 'SourceBuffer', 'This SourceBuffer has been removed from the parent media source.', 'InvalidStateError');
    if (this._source._state !== 'open') throw mseError('abort', 'SourceBuffer', "The parent media source's readyState is not 'open'.", 'InvalidStateError');
    if (this._removing) throw mseError('abort', 'SourceBuffer', 'Aborting asynchronous remove() operation is disallowed.', 'InvalidStateError');
    this._stop();
    mediaNative.sbAbort(this._id);
    this._window = [0, Infinity];
    mediaNative.sbAppendWindow(this._id, 0, Infinity);
  }
  changeType(type) {
    type = String(type);
    if (!type) throw new TypeError("Failed to execute 'changeType' on 'SourceBuffer': The type provided is empty.");
    this._check('changeType');
    if (!MediaSource.isTypeSupported(type)) throw mseError('changeType', 'SourceBuffer', "The type provided ('" + type + "') is not supported.", 'NotSupportedError');
    this._source._reopen();
    mediaNative.sbAbort(this._id);
  }
}
// blob: URLs (File API 8): for Blobs and MediaSources, served from here
URL.createObjectURL = function (obj) {
  if (!(obj instanceof Blob) && !(obj instanceof MediaSource)) throw new TypeError("Failed to execute 'createObjectURL' on 'URL': Overload resolution failed.");
  var u = 'blob:' + (location.origin === 'null' || !location.origin ? 'null' : location.origin) + '/' + crypto.randomUUID();
  objectURLs.set(u, obj);
  return u;
};
URL.revokeObjectURL = function (u) { objectURLs.delete(String(u)); };
[['TimeRanges', TimeRanges], ['MediaError', MediaError], ['MediaSource', MediaSource], ['SourceBuffer', SourceBuffer], ['SourceBufferList', SourceBufferList],
 ['ManagedMediaSource', undefined]].forEach(function (e) {
  if (e[1]) Object.defineProperty(G, e[0], { value: e[1], writable: true, configurable: true });
});
// media elements in the page as parsed: those that play by themselves start loading (ones a script loaded already
// are left as they are)
document.addEventListener('DOMContentLoaded', function () {
  for (var el of document.querySelectorAll('video[src], audio[src], video[autoplay], audio[autoplay]')) {
    var st = mediaOf.get(el);
    if ((!st || !st.loaded) && (el.hasAttribute('autoplay') || el.getAttribute('preload') !== 'none')) loadMedia(el);
  }
});
)JS"
R"JS(
var F = HTMLFormElement.prototype;
prop(HTMLFormElement, 'elements', function () { return this.querySelectorAll('input, select, textarea, button'); });
prop(HTMLFormElement, 'length', function () { return this.elements.length; });


F.reset = function () {};
[HTMLFormElement, HTMLInputElement, HTMLTextAreaElement, HTMLSelectElement, HTMLButtonElement].forEach(function (c) {
  c.prototype.checkValidity = c.prototype.reportValidity = function () { return true; };
  c.prototype.setCustomValidity = function () {};
  prop(c, 'validity', function () { return { valid: true, valueMissing: false, typeMismatch: false, patternMismatch: false, customError: false }; });
  prop(c, 'willValidate', function () { return true; });
});
[HTMLInputElement, HTMLTextAreaElement].forEach(function (c) {
  c.prototype.select = c.prototype.setSelectionRange = c.prototype.setRangeText = function () {};
  prop(c, 'selectionStart', function () { return this.value.length; }, function () {});
  prop(c, 'selectionEnd', function () { return this.value.length; }, function () {});
});
prop(HTMLSelectElement, 'options', function () { return this.querySelectorAll('option'); });
prop(HTMLSelectElement, 'length', function () { return this.options.length; });
prop(HTMLSelectElement, 'selectedIndex', function () { var v = this.value, o = this.options; for (var i = 0; i < o.length; i++) if (o[i].value === v) return i; return o.length ? 0 : -1; }, function (i) { var o = this.options[i]; if (o) this.value = o.value; });
prop(HTMLSelectElement, 'selectedOptions', function () { var i = this.selectedIndex; return i < 0 ? [] : [this.options[i]]; });
prop(HTMLOptionElement, 'index', function () { var s = this.closest('select'); return s ? Array.prototype.indexOf.call(s.options, this) : 0; });
prop(HTMLImageElement, 'currentSrc', function () { return this.src; });
HTMLImageElement.prototype.decode = function () { return Promise.resolve(); };
function sheetOf() { return { cssRules: [], rules: [], disabled: false, ownerNode: this, insertRule: function () { return 0; }, deleteRule: function () {}, addRule: function () {}, removeRule: function () {} }; }
prop(HTMLStyleElement, 'sheet', sheetOf); prop(HTMLLinkElement, 'sheet', sheetOf);
prop(HTMLLinkElement, 'relList', function () { var el = this; return { contains: function (t) { return (' ' + el.rel + ' ').indexOf(' ' + t + ' ') >= 0; }, supports: function () { return false; }, add: function (t) { el.rel = (el.rel + ' ' + t).trim(); } }; });
var E = Element.prototype;
var attrsDesc = Object.getOwnPropertyDescriptor(E, 'attributes');
Object.defineProperty(E, 'attributes', { get: function () {
  var el = this, a = attrsDesc.get.call(this);
  a.forEach(function (x) { x.nodeName = x.localName = x.name; x.nodeValue = x.textContent = x.value; x.specified = true; x.ownerElement = el; x.nodeType = 2; });
  a.getNamedItem = function (n) { n = String(n).toLowerCase(); for (var i = 0; i < a.length; i++) if (a[i].name === n) return a[i]; return null; };
  a.item = function (i) { return a[i] || null; };
  a.setNamedItem = function (attr) { el.setAttribute(attr.name, attr.value); return null; };
  a.removeNamedItem = function (n) { el.removeAttribute(n); };
  return a;
}, configurable: true, enumerable: true });
E.hasAttributes = function () { return this.getAttributeNames().length > 0; };
E.getAttributeNS = function (ns, n) { return this.getAttribute(n); };
E.setAttributeNS = function (ns, n, v) { this.setAttribute(String(n).replace(/^.*:/, ''), v); };
E.removeAttributeNS = function (ns, n) { this.removeAttribute(n); };
E.hasAttributeNS = function (ns, n) { return this.hasAttribute(n); };
E.getAttributeNode = function (n) { var v = this.getAttribute(n); return v === null ? null : { name: n, value: v, specified: true, ownerElement: this }; };
E.getElementsByTagNameNS = function (ns, n) { return this.getElementsByTagName(n); };
E.msMatchesSelector = E.mozMatchesSelector = E.matches;
E.scrollIntoViewIfNeeded = E.scrollIntoView;
Object.defineProperty(E, 'namespaceURI', { get: function () { return 'http://www.w3.org/1999/xhtml'; }, configurable: true });
Object.defineProperty(E, 'prefix', { get: function () { return null; }, configurable: true });
Node.prototype.isSameNode = function (o) { return this === o; };
Node.prototype.isEqualNode = function (o) { return !!o && (this === o || (this.nodeType === o.nodeType && (this.nodeType === 1 ? this.outerHTML === o.outerHTML : this.nodeValue === o.nodeValue))); };
Node.prototype.normalize = function () {};
Node.prototype.lookupNamespaceURI = function () { return null; };
Node.prototype.isDefaultNamespace = function () { return true; };
Document.prototype.getElementsByTagNameNS = function (ns, n) { return this.getElementsByTagName(n); };
prop(HTMLLabelElement, 'control', function () { var id = this.htmlFor; return id ? document.getElementById(id) : this.querySelector('input, select, textarea, button'); });
prop(HTMLIFrameElement, 'contentWindow', function () { return null; }); prop(HTMLIFrameElement, 'contentDocument', function () { return null; });
['protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin'].forEach(function (part) {
  prop(HTMLAnchorElement, part, function () { try { return new URL(this.href)[part]; } catch (e) { return ''; } }, function (v) { try { var u = new URL(this.href); u[part] = v; this.href = u.href; } catch (e) {} });
});
prop(CharacterData, 'length', function () { return this.data.length; });
Text.prototype.splitText = function (at) { var rest = document.createTextNode(this.data.slice(at)); this.data = this.data.slice(0, at); if (this.parentNode) this.parentNode.insertBefore(rest, this.nextSibling); return rest; };
Text.prototype.appendData = function (s) { this.data += s; };

)JS"
R"JS(
// interfaces that scripts look for by name (feature tests, instanceof, prototype patching)
function named(name, instance) {
  var ctor = function () { throw new TypeError('Illegal constructor'); };
  Object.defineProperty(ctor, 'name', { value: name });
  if (instance) { var p = Object.create(Object.getPrototypeOf(instance)); Object.setPrototypeOf(instance, p); ctor.prototype = p; }
  Object.defineProperty(ctor.prototype, 'constructor', { value: ctor, writable: true, configurable: true });
  Object.defineProperty(G, name, { value: ctor, writable: true, configurable: true });
  return ctor;
}
named('Navigator', navigator); named('Location', location); named('Screen', screen); named('Performance', performance);
var windowProto = Object.create(EventTarget.prototype);
Object.setPrototypeOf(G, windowProto);
named('Window').prototype = windowProto;
['Range', 'Selection', 'NamedNodeMap', 'Attr', 'DocumentType', 'ProcessingInstruction', 'CDATASection', 'XMLDocument', 'MediaQueryList', 'StyleSheet',
 'CSSRule', 'CSSRuleList', 'StyleSheetList', 'MutationRecord', 'DOMRectList', 'DataTransfer', 'FileList', 'ValidityState', 'Touch',
 'DOMImplementation', 'DOMStringMap', 'NodeIterator', 'Plugin', 'MimeType', 'PluginArray', 'MimeTypeArray'].forEach(function (n) { named(n); });
// ImageData (HTML 4.12.5.1.15): width by height RGBA pixels in a Uint8ClampedArray
class ImageData {
  #width; #height; #data;
  constructor(a, b, c) {
    if (arguments.length < 2) throw new TypeError("Failed to construct 'ImageData': 2 arguments required");
    var data, w, h;
    if (a instanceof Uint8ClampedArray) {
      data = a; w = b >>> 0;
      if (!data.length || data.length % 4) throw new DOMException('The input data length is not a multiple of 4.', 'InvalidStateError');
      if (!w) throw new DOMException('The source width is zero or not a number.', 'IndexSizeError');
      if ((data.length / 4) % w) throw new DOMException('The input data length is not a multiple of (4 * width).', 'IndexSizeError');
      h = data.length / 4 / w;
      if (c !== undefined && (c >>> 0) !== h) throw new DOMException('The input data length is not equal to (4 * width * height).', 'IndexSizeError');
    } else {
      w = a >>> 0; h = b >>> 0;
      if (!w || !h) throw new DOMException('The source ' + (w ? 'height' : 'width') + ' is zero or not a number.', 'IndexSizeError');
      data = new Uint8ClampedArray(w * h * 4);
    }
    this.#width = w; this.#height = h; this.#data = data;
  }
  get width() { return this.#width; }
  get height() { return this.#height; }
  get data() { return this.#data; }
  get colorSpace() { return 'srgb'; }
}
class DOMRect {
  constructor(x, y, w, h) { this.x = x || 0; this.y = y || 0; this.width = w || 0; this.height = h || 0; }
  get left() { return this.x; } get top() { return this.y; } get right() { return this.x + this.width; } get bottom() { return this.y + this.height; }
  toJSON() { return { x: this.x, y: this.y, width: this.width, height: this.height, top: this.top, left: this.left, right: this.right, bottom: this.bottom }; }
  static fromRect(r) { r = r || {}; return new DOMRect(r.x, r.y, r.width, r.height); }
}
class DOMPoint { constructor(x, y, z, w) { this.x = x || 0; this.y = y || 0; this.z = z || 0; this.w = w === undefined ? 1 : w; } }
class FileReader extends EventTarget {
  constructor() { super(); this.readyState = 0; this.result = null; this.error = null; }
  _read(blob, how) { var self = this; this.readyState = 1; Promise.resolve().then(function () { self.result = how(blob); self.readyState = 2; self.dispatchEvent(new Event('load')); self.dispatchEvent(new Event('loadend')); }); }
  readAsText(b) { this._read(b, function (b) { return new TextDecoder().decode(b._d); }); }
  readAsArrayBuffer(b) { this._read(b, function (b) { return b._d.slice().buffer; }); }
  readAsDataURL(b) { this._read(b, function (b) { var s = ''; for (var i = 0; i < b._d.length; i++) s += String.fromCharCode(b._d[i]); return 'data:' + (b.type || 'application/octet-stream') + ';base64,' + btoa(s); }); }
  abort() {}
}
// Connections that are not supported yet fail the way a refused connection would, instead of throwing.
class WebSocket extends EventTarget {
  constructor(url) { super(); this.url = String(url); this.readyState = 0; this.protocol = ''; this.extensions = ''; this.bufferedAmount = 0; this.binaryType = 'blob'; var self = this; setTimeout(function () { self.readyState = 3; self.dispatchEvent(new Event('error')); var e = new Event('close'); e.code = 1006; e.reason = ''; e.wasClean = false; self.dispatchEvent(e); }, 0); }
  send() { throw new DOMException('WebSocket is not open', 'InvalidStateError'); }
  close() { this.readyState = 3; }
}
WebSocket.CONNECTING = 0; WebSocket.OPEN = 1; WebSocket.CLOSING = 2; WebSocket.CLOSED = 3;
class Notification { constructor() { throw new TypeError('Notifications are not supported'); } static requestPermission() { return Promise.resolve('denied'); } }
Notification.permission = 'denied';
var more = { ImageData: ImageData, DOMRect: DOMRect, DOMRectReadOnly: DOMRect, DOMPoint: DOMPoint, FileReader: FileReader, WebSocket: WebSocket, Notification: Notification };
for (var key of Object.keys(more)) Object.defineProperty(G, key, { value: more[key], writable: true, configurable: true });

)JS"
R"JS(
G.Image = function Image(w, h) { var i = document.createElement('img'); if (w !== undefined) i.width = w; if (h !== undefined) i.height = h; return i; };
G.Audio = function Audio(src) { var a = document.createElement('audio'); if (src) a.src = src; return a; };
G.Option = function Option(text, value) { var o = document.createElement('option'); if (text !== undefined) o.textContent = text; if (value !== undefined) o.value = value; return o; };
G.Image.prototype = G.Audio.prototype = G.Option.prototype = HTMLElement.prototype;

function emptyList() { var a = []; a.item = function () { return null; }; a.namedItem = function () { return null; }; a.refresh = function () {}; return a; }
navigator.plugins = emptyList(); navigator.mimeTypes = emptyList();
navigator.permissions = { query: function () { return Promise.resolve({ state: 'prompt', addEventListener: function () {}, removeEventListener: function () {} }); } };
navigator.storage = { estimate: function () { return Promise.resolve({ quota: 0, usage: 0 }); }, persist: function () { return Promise.resolve(false); }, persisted: function () { return Promise.resolve(false); } };
navigator.connection = { effectiveType: '4g', downlink: 10, rtt: 50, saveData: false, addEventListener: function () {}, removeEventListener: function () {} };
navigator.clipboard = { writeText: function () { return Promise.reject(new DOMException('Clipboard access is not available', 'NotAllowedError')); }, readText: function () { return Promise.reject(new DOMException('Clipboard access is not available', 'NotAllowedError')); } };
navigator.webdriver = false; navigator.pdfViewerEnabled = false; navigator.deviceMemory = 8;

performance.timeOrigin = Date.now() - performance.now();
var t0 = Math.floor(performance.timeOrigin);
performance.timing = { navigationStart: t0, fetchStart: t0, domainLookupStart: t0, domainLookupEnd: t0, connectStart: t0, connectEnd: t0, secureConnectionStart: t0, requestStart: t0, responseStart: t0, responseEnd: t0,
  domLoading: t0, domInteractive: 0, domContentLoadedEventStart: 0, domContentLoadedEventEnd: 0, domComplete: 0, loadEventStart: 0, loadEventEnd: 0, unloadEventStart: 0, unloadEventEnd: 0, redirectStart: 0, redirectEnd: 0 };
performance.navigation = { type: 0, redirectCount: 0 };
performance.memory = { usedJSHeapSize: 0, totalJSHeapSize: 0, jsHeapSizeLimit: 0 };

G.requestIdleCallback = function (cb) { return setTimeout(function () { cb({ didTimeout: false, timeRemaining: function () { return 10; } }); }, 1); };
G.reportError = function (e) { console.error(e); };
G.open = function () { return null; };
)JS"
R"JS(
// ---- Streams (WHATWG Streams): readable streams, their readers and controllers. Each object keeps its state under
// the symbol $ (the standard's internal slots); the algorithms below follow the standard's names.
var $ = Symbol('[[internal]]'), streamKey = {};
function illegal(k) { if (k !== streamKey) throw new TypeError('Illegal constructor'); }
function newDeferred() { var d = {}; d.promise = new Promise(function (res, rej) { d.resolve = res; d.reject = rej; }); return d; }
function handled(p) { p.catch(function () {}); return p; }
function rejectedWith(e) { return handled(Promise.reject(e)); }
function highWaterMark(strategy, dflt) {
  var h = strategy && strategy.highWaterMark;
  if (h === undefined) return dflt;
  h = Number(h);
  if (isNaN(h) || h < 0) throw new RangeError('A queuing strategy\'s highWaterMark must be a non-negative number.');
  return h;
}
function sizeAlgorithm(strategy) {
  var s = strategy && strategy.size;
  if (s === undefined) return function () { return 1; };
  if (typeof s !== 'function') throw new TypeError('A queuing strategy\'s size must be a function.');
  return function (chunk) { return s.call(undefined, chunk); };
}
function method(obj, name, args) {  // a member of an underlying source, sink or transformer, called as a promise
  var f = obj[name];
  if (f === undefined) return function () { return Promise.resolve(); };
  if (typeof f !== 'function') throw new TypeError(name + ' must be a function.');
  return function (x, y) { try { return Promise.resolve(f.call(obj, x, y)); } catch (e) { return Promise.reject(e); } };
}
function enqueueWithSize(q, v, size) {
  size = Number(size);
  if (!isFinite(size) || size < 0) throw new RangeError('The size of a chunk must be a finite, non-negative number.');
  q.queue.push({ v: v, size: size });
  q.total += size;
}
function dequeue(q) { var p = q.queue.shift(); q.total = Math.max(0, q.total - p.size); return p.v; }

class ReadableStream {
  constructor(source, strategy) {
    if (source === null) throw new TypeError("Failed to construct 'ReadableStream': The provided value is not of type 'UnderlyingSource'.");
    source = source === undefined ? {} : source;
    strategy = strategy === undefined ? {} : strategy;
    this[$] = { state: 'readable', reader: undefined, storedError: undefined, disturbed: false, controller: undefined };
    var type = source.type;
    if (type !== undefined && String(type) === 'bytes') {
      if (strategy.size !== undefined) throw new RangeError('The strategy for a byte stream cannot have a size function.');
      setUpByteController(this, source, highWaterMark(strategy, 0));
    } else if (type !== undefined) throw new TypeError("Failed to construct 'ReadableStream': The provided value '" + type + "' is not a valid enum value of type ReadableStreamType.");
    else setUpDefaultController(this, source, highWaterMark(strategy, 1), sizeAlgorithm(strategy));
  }
  get locked() { return this[$].reader !== undefined; }
  cancel(reason) {
    if (this[$].reader !== undefined) return rejectedWith(new TypeError('Cannot cancel a locked stream.'));
    return rsCancel(this, reason);
  }
  getReader(options) {
    var mode = options && options.mode;
    if (mode === undefined) return new ReadableStreamDefaultReader(this);
    if (String(mode) !== 'byob') throw new TypeError("The provided value '" + mode + "' is not a valid enum value of type ReadableStreamReaderMode.");
    return new ReadableStreamBYOBReader(this);
  }
  pipeThrough(transform, options) {
    if (!transform || !(transform.readable instanceof ReadableStream) || !(transform.writable instanceof WritableStream)) throw new TypeError('pipeThrough needs a { readable, writable } pair.');
    if (this.locked) throw new TypeError('Cannot pipe a locked stream.');
    if (transform.writable.locked) throw new TypeError('Cannot pipe to a locked stream.');
    handled(pipe(this, transform.writable, options || {}));
    return transform.readable;
  }
  pipeTo(dest, options) {
    if (!(dest instanceof WritableStream)) return rejectedWith(new TypeError("Failed to execute 'pipeTo' on 'ReadableStream': parameter 1 is not of type 'WritableStream'."));
    if (this.locked) return rejectedWith(new TypeError('Cannot pipe a locked stream.'));
    if (dest.locked) return rejectedWith(new TypeError('Cannot pipe to a locked stream.'));
    return pipe(this, dest, options || {});
  }
  tee() { return teeStream(this); }
  values(options) {
    var reader = this.getReader(), preventCancel = !!(options && options.preventCancel), done = false;
    var it = Object.create(asyncIteratorProto);
    it[$] = {
      next: function () {
        if (done) return Promise.resolve({ value: undefined, done: true });
        return reader.read().then(function (r) { if (r.done) { done = true; reader.releaseLock(); } return r; }, function (e) { done = true; reader.releaseLock(); throw e; });
      },
      ret: function (value) {
        if (done) return Promise.resolve({ value: value, done: true });
        done = true;
        if (!preventCancel) { var p = reader.cancel(value); reader.releaseLock(); return p.then(function () { return { value: value, done: true }; }); }
        reader.releaseLock();
        return Promise.resolve({ value: value, done: true });
      }
    };
    return it;
  }
  [Symbol.asyncIterator](options) { return this.values(options); }
  static from(iterable) {
    var it;
    if (iterable && typeof iterable[Symbol.asyncIterator] === 'function') it = iterable[Symbol.asyncIterator]();
    else if (iterable && typeof iterable[Symbol.iterator] === 'function') {
      var sync = iterable[Symbol.iterator]();
      it = { next: function () { var r = sync.next(); return Promise.resolve(r.value).then(function (v) { return { value: v, done: r.done }; }); },
             return: function (v) { return Promise.resolve(typeof sync.return === 'function' ? sync.return(v) : { done: true }); } };
    } else throw new TypeError('ReadableStream.from needs an iterable or async iterable.');
    return new ReadableStream({
      pull: function (c) { return Promise.resolve(it.next()).then(function (r) { if (!r || typeof r !== 'object') throw new TypeError('The iterator result is not an object.'); if (r.done) c.close(); else c.enqueue(r.value); }); },
      cancel: function (reason) { return typeof it.return === 'function' ? Promise.resolve(it.return(reason)).then(function () {}) : undefined; }
    }, { highWaterMark: 0 });
  }
}
var asyncIteratorProto = Object.create(Object.getPrototypeOf(Object.getPrototypeOf(async function* () {}).prototype), {
  next: { value: function () { return this[$].next(); }, writable: true, configurable: true },
  return: { value: function (v) { return this[$].ret(v); }, writable: true, configurable: true }
});

function rsAddReadRequest(s, req) { s[$].reader[$].readRequests.push(req); }
function rsClose(s) {
  var st = s[$];
  st.state = 'closed';
  var r = st.reader;
  if (!r) return;
  r[$].closed.resolve();
  if (r instanceof ReadableStreamDefaultReader) { var reqs = r[$].readRequests; r[$].readRequests = []; reqs.forEach(function (q) { q.close(); }); }
}
function rsError(s, e) {
  var st = s[$];
  st.state = 'errored';
  st.storedError = e;
  var r = st.reader;
  if (!r) return;
  r[$].closed.reject(e);
  handled(r[$].closed.promise);
  var reqs = r[$].readRequests;
  r[$].readRequests = [];
  reqs.forEach(function (q) { q.error(e); });
}
function rsCancel(s, reason) {
  var st = s[$];
  st.disturbed = true;
  if (st.state === 'closed') return Promise.resolve();
  if (st.state === 'errored') return rejectedWith(st.storedError);
  rsClose(s);
  var r = st.reader;
  if (r instanceof ReadableStreamBYOBReader) { var reqs = r[$].readRequests; r[$].readRequests = []; reqs.forEach(function (q) { q.close(undefined); }); }
  return st.controller[$].cancelSteps(reason).then(function () {});
}
function readerInit(r, s) {
  if (s[$].reader !== undefined) throw new TypeError('This stream is already locked to a reader.');
  r[$] = { stream: s, readRequests: [], closed: newDeferred() };
  s[$].reader = r;
  var state = s[$].state;
  if (state === 'closed') r[$].closed.resolve();
  else if (state === 'errored') { r[$].closed.reject(s[$].storedError); handled(r[$].closed.promise); }
}
function readerRelease(r) {
  var s = r[$].stream, e = new TypeError('The reader was released.');
  if (s[$].state === 'readable') r[$].closed.reject(e);
  else { r[$].closed = newDeferred(); r[$].closed.reject(e); }
  handled(r[$].closed.promise);
  s[$].reader = undefined;
  r[$].stream = undefined;
  var reqs = r[$].readRequests;
  r[$].readRequests = [];
  reqs.forEach(function (q) { q.error(e); });
}
function readerRead(r, req) {
  var s = r[$].stream;
  s[$].disturbed = true;
  if (s[$].state === 'closed') req.close();
  else if (s[$].state === 'errored') req.error(s[$].storedError);
  else s[$].controller[$].pullSteps(req);
}
class ReadableStreamDefaultReader {
  constructor(stream) {
    if (!(stream instanceof ReadableStream)) throw new TypeError("Failed to construct 'ReadableStreamDefaultReader': parameter 1 is not of type 'ReadableStream'.");
    readerInit(this, stream);
  }
  get closed() { return this[$].closed.promise; }
  read() {
    if (!this[$].stream) return rejectedWith(new TypeError('This reader has been released.'));
    var r = this;
    return new Promise(function (resolve, reject) {
      readerRead(r, { chunk: function (v) { resolve({ value: v, done: false }); }, close: function () { resolve({ value: undefined, done: true }); }, error: reject });
    });
  }
  releaseLock() { if (this[$].stream) readerRelease(this); }
  cancel(reason) { return this[$].stream ? rsCancel(this[$].stream, reason) : rejectedWith(new TypeError('This reader has been released.')); }
}

// -- the default controller
function setUpDefaultController(stream, source, hwm, size) {
  var c = Object.create(ReadableStreamDefaultController.prototype);
  var startAlgo = source.start, pull = method(source, 'pull'), cancel = method(source, 'cancel');
  var q = { queue: [], total: 0 };
  c[$] = {
    stream: stream, q: q, started: false, closeRequested: false, pulling: false, pullAgain: false, hwm: hwm, size: size,
    pull: function () { return pull(c); }, cancel: cancel,
    cancelSteps: function (reason) { q.queue = []; q.total = 0; var p = c[$].cancel(reason); clear(c); return p; },
    pullSteps: function (req) {
      if (q.queue.length) {
        var chunk = dequeue(q);
        if (c[$].closeRequested && !q.queue.length) { clear(c); rsClose(stream); } else callPullIfNeeded(c);
        req.chunk(chunk);
      } else { rsAddReadRequest(stream, req); callPullIfNeeded(c); }
    }
  };
  stream[$].controller = c;
  if (startAlgo !== undefined && typeof startAlgo !== 'function') throw new TypeError('start must be a function.');
  var started = startAlgo ? startAlgo.call(source, c) : undefined;
  Promise.resolve(started).then(function () { c[$].started = true; callPullIfNeeded(c); }, function (e) { dcError(c, e); });
}
function clear(c) { c[$].pull = function () { return Promise.resolve(); }; c[$].cancel = function () { return Promise.resolve(); }; c[$].size = function () { return 1; }; }
function canCloseOrEnqueue(c) { return !c[$].closeRequested && c[$].stream[$].state === 'readable'; }
function dcDesiredSize(c) {
  var st = c[$].stream[$].state;
  return st === 'errored' ? null : st === 'closed' ? 0 : c[$].hwm - c[$].q.total;
}
function shouldPull(c) {
  var s = c[$].stream;
  if (!canCloseOrEnqueue(c) || !c[$].started) return false;
  if (s[$].reader && s[$].reader[$].readRequests.length) return true;
  return dcDesiredSize(c) > 0;
}
function callPullIfNeeded(c) {
  if (!shouldPull(c)) return;
  if (c[$].pulling) { c[$].pullAgain = true; return; }
  c[$].pulling = true;
  c[$].pull().then(function () {
    c[$].pulling = false;
    if (c[$].pullAgain) { c[$].pullAgain = false; callPullIfNeeded(c); }
  }, function (e) { dcError(c, e); });
}
function dcError(c, e) {
  var s = c[$].stream;
  if (s[$].state !== 'readable') return;
  c[$].q.queue = []; c[$].q.total = 0;
  clear(c);
  rsError(s, e);
}
function dcClose(c) {
  if (!canCloseOrEnqueue(c)) return;
  c[$].closeRequested = true;
  if (!c[$].q.queue.length) { clear(c); rsClose(c[$].stream); }
}
function dcEnqueue(c, chunk) {
  if (!canCloseOrEnqueue(c)) return;
  var s = c[$].stream, r = s[$].reader;
  if (r && r[$].readRequests.length) r[$].readRequests.shift().chunk(chunk);
  else {
    var size;
    try { size = c[$].size(chunk); enqueueWithSize(c[$].q, chunk, size); } catch (e) { dcError(c, e); throw e; }
  }
  callPullIfNeeded(c);
}
class ReadableStreamDefaultController {
  constructor(k) { illegal(k); }
  get desiredSize() { return dcDesiredSize(this); }
  close() { if (!canCloseOrEnqueue(this)) throw new TypeError('The stream is not in a state that permits close.'); dcClose(this); }
  enqueue(chunk) { if (!canCloseOrEnqueue(this)) throw new TypeError('The stream is not in a state that permits enqueue.'); dcEnqueue(this, chunk); }
  error(e) { dcError(this, e); }
}
)JS"
R"JS(
// -- byte streams: chunks are bytes; a BYOB reader reads into a buffer of its own. Queued chunks keep their own
// copy, pending BYOB reads are filled from them, and byobRequest lets a source write into a reader's buffer.
function toBytes(view) { return new Uint8Array(view.buffer, view.byteOffset, view.byteLength); }
function setUpByteController(stream, source, hwm) {
  var c = Object.create(ReadableByteStreamController.prototype);
  var startAlgo = source.start, pull = method(source, 'pull'), cancel = method(source, 'cancel');
  var q = { queue: [], total: 0 };
  c[$] = {
    stream: stream, q: q, started: false, closeRequested: false, pulling: false, pullAgain: false, hwm: hwm, size: function (b) { return b.byteLength; },
    pending: [],  // BYOB reads waiting: { view, filled, min, req }
    byobRequest: null,
    pull: function () { return pull(c); }, cancel: cancel,
    cancelSteps: function (reason) { q.queue = []; q.total = 0; c[$].pending = []; c[$].byobRequest = null; var p = c[$].cancel(reason); clear(c); return p; },
    pullSteps: function (req) {
      if (q.queue.length) {
        var bytes = dequeue(q);
        if (c[$].closeRequested && !q.queue.length) { clear(c); rsClose(stream); } else callPullIfNeeded(c);
        req.chunk(bytes);
      } else { rsAddReadRequest(stream, req); callPullIfNeeded(c); }
    }
  };
  stream[$].controller = c;
  stream[$].isByte = true;
  var started = startAlgo ? startAlgo.call(source, c) : undefined;
  Promise.resolve(started).then(function () { c[$].started = true; callPullIfNeeded(c); }, function (e) { dcError(c, e); });
}
function fillPending(c) {  // BYOB reads take what the queue holds
  var q = c[$].q;
  while (c[$].pending.length && q.queue.length) {
    var p = c[$].pending[0], room = p.view.byteLength - p.filled, head = q.queue[0], bytes = head.v;
    var n = Math.min(room, bytes.byteLength);
    new Uint8Array(p.view.buffer, p.view.byteOffset + p.filled, n).set(bytes.subarray(0, n));
    p.filled += n;
    if (n === bytes.byteLength) dequeue(q);
    else { head.v = bytes.subarray(n); head.size -= n; q.total -= n; }
    if (p.filled >= p.min) { c[$].pending.shift(); c[$].byobRequest = null; finishPending(p, false); }
  }
}
function finishPending(p, done) {
  var Ctor = p.view.constructor, el = Ctor.BYTES_PER_ELEMENT || 1;
  var out = p.view instanceof DataView ? new DataView(p.view.buffer, p.view.byteOffset, p.filled) : new Ctor(p.view.buffer, p.view.byteOffset, Math.floor(p.filled / el));
  done ? p.req.close(out) : p.req.chunk(out);
}
function bcEnqueue(c, chunk) {
  if (!ArrayBuffer.isView(chunk)) throw new TypeError('The chunk must be an ArrayBufferView.');
  if (!chunk.byteLength) throw new TypeError('The chunk must not be empty.');
  if (!canCloseOrEnqueue(c)) throw new TypeError('The stream is not in a state that permits enqueue.');
  var bytes = new Uint8Array(chunk.byteLength);
  bytes.set(toBytes(chunk));
  var s = c[$].stream, r = s[$].reader;
  if (r instanceof ReadableStreamDefaultReader && r[$].readRequests.length) r[$].readRequests.shift().chunk(bytes);
  else { enqueueWithSize(c[$].q, bytes, bytes.byteLength); fillPending(c); }
  callPullIfNeeded(c);
}
class ReadableByteStreamController {
  constructor(k) { illegal(k); }
  get byobRequest() {
    var c = this;
    if (!c[$].byobRequest && c[$].pending.length) {
      var p = c[$].pending[0], req = Object.create(ReadableStreamBYOBRequest.prototype);
      req[$] = { controller: c, pending: p, view: new Uint8Array(p.view.buffer, p.view.byteOffset + p.filled, p.view.byteLength - p.filled) };
      c[$].byobRequest = req;
    }
    return c[$].byobRequest;
  }
  get desiredSize() { return dcDesiredSize(this); }
  close() {
    if (!canCloseOrEnqueue(this)) throw new TypeError('The stream is not in a state that permits close.');
    var c = this;
    if (c[$].pending.length && c[$].pending[0].filled % (c[$].pending[0].view.constructor.BYTES_PER_ELEMENT || 1)) {
      var e = new TypeError('Insufficient bytes to fill elements in the given buffer');
      dcError(c, e);
      throw e;
    }
    c[$].closeRequested = true;
    if (!c[$].q.queue.length) {
      var pend = c[$].pending;
      c[$].pending = [];
      clear(c);
      rsClose(c[$].stream);
      pend.forEach(function (p) { finishPending(p, true); });
    }
  }
  enqueue(chunk) { bcEnqueue(this, chunk); }
  error(e) { this[$].pending = []; dcError(this, e); }
}
class ReadableStreamBYOBRequest {
  constructor(k) { illegal(k); }
  get view() { return this[$] ? this[$].view : null; }
  respond(bytesWritten) {
    var st = this[$];
    if (!st) throw new TypeError('This request has already been responded to.');
    bytesWritten = Number(bytesWritten);
    if (!(bytesWritten >= 0) || bytesWritten > st.view.byteLength) throw new RangeError('bytesWritten out of range');
    var c = st.controller, p = st.pending;
    this[$] = null;
    c[$].byobRequest = null;
    p.filled += bytesWritten;
    if (p.filled >= p.min || (c[$].closeRequested && bytesWritten === 0)) {
      c[$].pending.shift();
      finishPending(p, c[$].stream[$].state === 'closed');
    }
    callPullIfNeeded(c);
  }
  respondWithNewView(view) {
    var st = this[$];
    if (!st) throw new TypeError('This request has already been responded to.');
    if (!ArrayBuffer.isView(view)) throw new TypeError('respondWithNewView needs an ArrayBufferView.');
    var target = new Uint8Array(st.view.buffer, st.view.byteOffset, view.byteLength);
    if (target.buffer !== view.buffer || target.byteOffset !== view.byteOffset) target.set(toBytes(view));
    this.respond(view.byteLength);
  }
}
class ReadableStreamBYOBReader {
  constructor(stream) {
    if (!(stream instanceof ReadableStream)) throw new TypeError("Failed to construct 'ReadableStreamBYOBReader': parameter 1 is not of type 'ReadableStream'.");
    if (!stream[$].isByte) throw new TypeError('Cannot construct a ReadableStreamBYOBReader for a stream not constructed with a byte source.');
    readerInit(this, stream);
  }
  get closed() { return this[$].closed.promise; }
  read(view, options) {
    if (!ArrayBuffer.isView(view)) return rejectedWith(new TypeError("Failed to execute 'read' on 'ReadableStreamBYOBReader': parameter 1 is not of type 'ArrayBufferView'."));
    if (!view.byteLength) return rejectedWith(new TypeError('This readable stream reader cannot be used to read as the view has byte length equal to 0'));
    if (!this[$].stream) return rejectedWith(new TypeError('This reader has been released.'));
    var el = view.constructor.BYTES_PER_ELEMENT || 1, min = options && options.min !== undefined ? Number(options.min) : 1;
    if (!(min >= 1) || min * el > view.byteLength) return rejectedWith(new RangeError('options.min is out of range'));
    var s = this[$].stream, r = this;
    return new Promise(function (resolve, reject) {
      var req = { chunk: function (v) { resolve({ value: v, done: false }); }, close: function (v) { resolve({ value: v, done: true }); }, error: reject };
      s[$].disturbed = true;
      if (s[$].state === 'errored') { reject(s[$].storedError); return; }
      var p = { view: view, filled: 0, min: min * el, req: req };
      if (s[$].state === 'closed') { finishPending(p, true); return; }
      var c = s[$].controller;
      r[$].readRequests.push(req);
      c[$].pending.push(p);
      fillPending(c);
      if (c[$].pending.indexOf(p) < 0) { r[$].readRequests.splice(r[$].readRequests.indexOf(req), 1); }
      else if (c[$].closeRequested && !c[$].q.queue.length) { c[$].pending.splice(c[$].pending.indexOf(p), 1); r[$].readRequests.splice(r[$].readRequests.indexOf(req), 1); finishPending(p, true); }
      else {
        var orig = req.chunk;
        req.chunk = function (v) { var i = r[$].readRequests.indexOf(req); if (i >= 0) r[$].readRequests.splice(i, 1); orig(v); };
        callPullIfNeeded(c);
      }
    });
  }
  releaseLock() { if (this[$].stream) { this[$].stream[$].controller[$].pending = []; readerRelease(this); } }
  cancel(reason) { return this[$].stream ? rsCancel(this[$].stream, reason) : rejectedWith(new TypeError('This reader has been released.')); }
}

)JS"
R"JS(
// -- tee (ReadableStreamDefaultTee): two branches that each get every chunk; cancelled when both are
function teeStream(stream) {
  var reader = stream.getReader(), reading = false, readAgain = false, canceled = [false, false], reasons = [], branches = [], ctrls = [];
  var cancelDone = newDeferred(), isByte = !!stream[$].isByte;
  function pull() {
    if (reading) { readAgain = true; return Promise.resolve(); }
    reading = true;
    reader.read().then(function (r) {
      queueMicrotask(function () {
        readAgain = false;
        if (r.done) { for (var i = 0; i < 2; i++) if (!canceled[i]) ctrls[i].close(); cancelDone.resolve(); reading = false; return; }
        var a = r.value, b = isByte ? new Uint8Array(a) : a;
        if (!canceled[0]) ctrls[0].enqueue(a);
        if (!canceled[1]) ctrls[1].enqueue(b);
        reading = false;
        if (readAgain) pull();
      });
    }, function () { reading = false; });
    return Promise.resolve();
  }
  function cancelBranch(i) {
    return function (reason) {
      canceled[i] = true; reasons[i] = reason;
      if (canceled[1 - i]) cancelDone.resolve(rsCancel(stream, [reasons[0], reasons[1]]));
      return cancelDone.promise;
    };
  }
  for (var i = 0; i < 2; i++)
    branches.push(new ReadableStream((function (k) {
      var src = { start: function (c) { ctrls[k] = c; }, pull: pull, cancel: cancelBranch(k) };
      if (isByte) src.type = 'bytes';
      return src;
    })(i)));
  reader.closed.catch(function (e) { ctrls.forEach(function (c) { c.error(e); }); cancelDone.resolve(); });
  return branches;
}

// -- pipeTo (ReadableStreamPipeTo): chunks go from the reader to the writer as the writer is ready
function pipe(source, dest, options) {
  var preventClose = !!options.preventClose, preventAbort = !!options.preventAbort, preventCancel = !!options.preventCancel, signal = options.signal;
  if (signal !== undefined && !(signal instanceof AbortSignal)) return rejectedWith(new TypeError("Failed to execute 'pipeTo': member signal is not of type AbortSignal."));
  var reader = source.getReader(), writer = dest.getWriter(), done = newDeferred(), shuttingDown = false, currentWrite = Promise.resolve();
  source[$].disturbed = true;
  function finalize(isError, error) {
    writer.releaseLock();
    reader.releaseLock();
    if (signal) signal.removeEventListener('abort', onAbort);
    isError ? done.reject(error) : done.resolve();
  }
  function waitForWrites() { var w = currentWrite; return w.then(function () { return w !== currentWrite ? waitForWrites() : undefined; }, function () {}); }
  function shutdown(action, isError, error) {
    if (shuttingDown) return;
    shuttingDown = true;
    var before = dest[$].state === 'writable' && !writerCloseQueued(dest) ? waitForWrites() : Promise.resolve();
    before.then(function () {
      if (!action) { finalize(isError, error); return; }
      action().then(function () { finalize(isError, error); }, function (e) { finalize(true, e); });
    });
  }
  function onAbort() {
    var error = signal.reason;
    var actions = [];
    if (!preventAbort) actions.push(function () { return dest[$].state === 'writable' ? wsAbort(dest, error) : Promise.resolve(); });
    if (!preventCancel) actions.push(function () { return source[$].state === 'readable' ? rsCancel(source, error) : Promise.resolve(); });
    shutdown(function () { return Promise.all(actions.map(function (a) { return a(); })); }, true, error);
  }
  if (signal) { if (signal.aborted) { onAbort(); return done.promise; } signal.addEventListener('abort', onAbort); }
  function pump() {
    if (shuttingDown) return;
    writer.ready.then(function () {
      if (shuttingDown || !reader[$].stream) return;
      // the chunk is written in the read's own steps, before the source's closing is seen: nothing read is lost
      readerRead(reader, {
        chunk: function (v) { currentWrite = handled(writer.write(v)); queueMicrotask(pump); },
        close: function () {}, error: function () {}
      });
    }).catch(function () {});
  }
  reader.closed.then(function () {
    if (!preventClose) shutdown(function () { return writerCloseWithErrorPropagation(writer); });
    else shutdown();
  }, function (e) {
    if (!preventAbort) shutdown(function () { return wsAbort(dest, e); }, true, e);
    else shutdown(null, true, e);
  });
  writer.closed.then(function () {
    var e = new TypeError('the destination writable stream closed before all data could be piped to it');
    if (!preventCancel) shutdown(function () { return rsCancel(source, e); }, true, e);
    else shutdown(null, true, e);
  }, function (e) {
    if (!preventCancel) shutdown(function () { return rsCancel(source, e); }, true, e);
    else shutdown(null, true, e);
  });
  pump();
  return done.promise;
}
)JS"
R"JS(
// -- writable streams: writes are queued and handed to the sink one at a time
class WritableStream {
  constructor(sink, strategy) {
    if (sink === null) throw new TypeError("Failed to construct 'WritableStream': The provided value is not of type 'UnderlyingSink'.");
    sink = sink === undefined ? {} : sink;
    if (sink.type !== undefined) throw new RangeError('Invalid type is specified');
    this[$] = { state: 'writable', storedError: undefined, writer: undefined, controller: undefined, writeRequests: [], inFlightWrite: null,
                closeRequest: null, inFlightClose: null, pendingAbort: null, backpressure: false };
    var c = Object.create(WritableStreamDefaultController.prototype), write = method(sink, 'write'), close = method(sink, 'close'), abort = method(sink, 'abort');
    var abortController = new AbortController();
    c[$] = { stream: this, q: { queue: [], total: 0 }, started: false, hwm: highWaterMark(strategy, 1), size: sizeAlgorithm(strategy),
             write: function (chunk) { return write(chunk, c); }, close: function () { return close(); }, abort: abort, signal: abortController.signal, abortController: abortController };
    this[$].controller = c;
    this[$].backpressure = wcDesiredSize(c) <= 0;
    if (sink.start !== undefined && typeof sink.start !== 'function') throw new TypeError('start must be a function.');
    var started = sink.start ? sink.start.call(sink, c) : undefined, self = this;
    Promise.resolve(started).then(function () { c[$].started = true; wcAdvance(c); }, function (e) { c[$].started = true; wsDealWithRejection(self, e); });
  }
  get locked() { return this[$].writer !== undefined; }
  abort(reason) { return this.locked ? rejectedWith(new TypeError('Cannot abort a locked stream.')) : wsAbort(this, reason); }
  close() {
    if (this.locked) return rejectedWith(new TypeError('Cannot close a locked stream.'));
    if (writerCloseQueued(this)) return rejectedWith(new TypeError('The stream is already closing.'));
    return wsClose(this);
  }
  getWriter() { return new WritableStreamDefaultWriter(this); }
}
function writerCloseQueued(s) { return s[$].closeRequest !== null || s[$].inFlightClose !== null; }
function wcDesiredSize(c) { return c[$].hwm - c[$].q.total; }
function wsAbort(s, reason) {
  var st = s[$];
  if (st.state === 'closed' || st.state === 'errored') return Promise.resolve();
  st.controller[$].abortController.abort(reason);
  if (st.state === 'closed' || st.state === 'errored') return Promise.resolve();
  if (st.pendingAbort) return st.pendingAbort.d.promise;
  var wasErroring = st.state === 'erroring';
  if (wasErroring) reason = undefined;
  var d = newDeferred();
  st.pendingAbort = { d: d, reason: reason, wasErroring: wasErroring };
  if (!wasErroring) wsStartErroring(s, reason);
  return d.promise;
}
function wsClose(s) {
  var st = s[$];
  if (st.state === 'closed' || st.state === 'errored') return rejectedWith(new TypeError('The stream is closed or errored.'));
  var d = newDeferred();
  st.closeRequest = d;
  if (st.writer && st.backpressure && st.state === 'writable') st.writer[$].ready.resolve();
  enqueueWithSize(st.controller[$].q, closeSentinel, 0);
  wcAdvance(st.controller);
  return d.promise;
}
var closeSentinel = {};
function wsStartErroring(s, reason) {
  var st = s[$];
  st.state = 'erroring';
  st.storedError = reason;
  if (st.writer) writerEnsureReadyRejected(st.writer, reason);
  if (!st.inFlightWrite && !st.inFlightClose && st.controller[$].started) wsFinishErroring(s);
}
function wsFinishErroring(s) {
  var st = s[$];
  st.state = 'errored';
  st.controller[$].q = { queue: [], total: 0 };
  var e = st.storedError;
  st.writeRequests.forEach(function (d) { d.reject(e); });
  st.writeRequests = [];
  if (!st.pendingAbort) { wsRejectCloseAndClosed(s); return; }
  var abortReq = st.pendingAbort;
  st.pendingAbort = null;
  if (abortReq.wasErroring) { abortReq.d.reject(e); wsRejectCloseAndClosed(s); return; }
  st.controller[$].abort(abortReq.reason).then(function () { abortReq.d.resolve(); wsRejectCloseAndClosed(s); }, function (r) { abortReq.d.reject(r); wsRejectCloseAndClosed(s); });
}
function wsRejectCloseAndClosed(s) {
  var st = s[$];
  if (st.closeRequest) { st.closeRequest.reject(st.storedError); st.closeRequest = null; }
  if (st.writer) { st.writer[$].closed.reject(st.storedError); handled(st.writer[$].closed.promise); }
}
function wsDealWithRejection(s, e) { if (s[$].state === 'writable') wsStartErroring(s, e); else wsFinishErroring(s); }
function wsUpdateBackpressure(s, bp) {
  var st = s[$];
  if (st.writer && bp !== st.backpressure) {
    if (bp) st.writer[$].ready = newDeferred();
    else st.writer[$].ready.resolve();
  }
  st.backpressure = bp;
}
function wcAdvance(c) {
  var s = c[$].stream, st = s[$];
  if (!c[$].started || st.inFlightWrite) return;
  if (st.state === 'erroring') { wsFinishErroring(s); return; }
  if (!c[$].q.queue.length) return;
  var value = c[$].q.queue[0].v;
  if (value === closeSentinel) {
    dequeue(c[$].q);
    st.inFlightClose = st.closeRequest;
    st.closeRequest = null;
    c[$].close().then(function () {
      st.inFlightClose.resolve(); st.inFlightClose = null;
      if (st.state === 'erroring') { st.storedError = undefined; if (st.pendingAbort) { st.pendingAbort.d.resolve(); st.pendingAbort = null; } }
      st.state = 'closed';
      if (st.writer) st.writer[$].closed.resolve();
    }, function (e) {
      st.inFlightClose.reject(e); st.inFlightClose = null;
      if (st.pendingAbort) { st.pendingAbort.d.reject(e); st.pendingAbort = null; }
      wsDealWithRejection(s, e);
    });
    return;
  }
  st.inFlightWrite = st.writeRequests.shift();
  c[$].write(value).then(function () {
    st.inFlightWrite.resolve(); st.inFlightWrite = null;
    var state = st.state;
    dequeue(c[$].q);
    if (!writerCloseQueued(s) && state === 'writable') wsUpdateBackpressure(s, wcDesiredSize(c) <= 0);
    wcAdvance(c);
  }, function (e) {
    st.inFlightWrite.reject(e); st.inFlightWrite = null;
    if (st.state === 'writable') c[$].q = { queue: [], total: 0 };
    wsDealWithRejection(s, e);
  });
}
function writerEnsureReadyRejected(w, e) {
  if (w[$].readySettled) w[$].ready = newDeferred();
  w[$].ready.reject(e);
  w[$].readySettled = true;
  handled(w[$].ready.promise);
}
class WritableStreamDefaultWriter {
  constructor(stream) {
    if (!(stream instanceof WritableStream)) throw new TypeError("Failed to construct 'WritableStreamDefaultWriter': parameter 1 is not of type 'WritableStream'.");
    if (stream.locked) throw new TypeError('This stream is already locked to a writer.');
    var st = stream[$];
    this[$] = { stream: stream, ready: newDeferred(), closed: newDeferred(), readySettled: false };
    st.writer = this;
    var w = this[$];
    if (st.state === 'writable') { if (writerCloseQueued(stream) || !st.backpressure) w.ready.resolve(); }
    else if (st.state === 'erroring') { w.ready.reject(st.storedError); handled(w.ready.promise); }
    else if (st.state === 'closed') { w.ready.resolve(); w.closed.resolve(); }
    else { w.ready.reject(st.storedError); handled(w.ready.promise); w.closed.reject(st.storedError); handled(w.closed.promise); }
  }
  get closed() { return this[$].closed.promise; }
  get ready() { return this[$].ready.promise; }
  get desiredSize() {
    var s = this[$].stream;
    if (!s) throw new TypeError('This writer has been released.');
    var state = s[$].state;
    return state === 'errored' || state === 'erroring' ? null : state === 'closed' ? 0 : wcDesiredSize(s[$].controller);
  }
  abort(reason) { return this[$].stream ? wsAbort(this[$].stream, reason) : rejectedWith(new TypeError('This writer has been released.')); }
  close() {
    var s = this[$].stream;
    if (!s) return rejectedWith(new TypeError('This writer has been released.'));
    if (writerCloseQueued(s)) return rejectedWith(new TypeError('The stream is already closing.'));
    return wsClose(s);
  }
  releaseLock() {
    var s = this[$].stream;
    if (!s) return;
    var e = new TypeError('The writer was released.');
    writerEnsureReadyRejected(this, e);
    if (s[$].state === 'writable' || s[$].closeRequest) { this[$].closed.reject(e); } else { this[$].closed = newDeferred(); this[$].closed.reject(e); }
    handled(this[$].closed.promise);
    s[$].writer = undefined;
    this[$].stream = undefined;
  }
  write(chunk) {
    var s = this[$].stream;
    if (!s) return rejectedWith(new TypeError('This writer has been released.'));
    var st = s[$], c = st.controller, size;
    try { size = c[$].size(chunk); } catch (e) { if (st.state === 'writable') wsStartErroring(s, e); size = 1; }
    if (st.state === 'errored' || st.state === 'erroring') return rejectedWith(st.storedError);
    if (writerCloseQueued(s) || st.state === 'closed') return rejectedWith(new TypeError('The stream is closing or closed and cannot be written to.'));
    var d = newDeferred();
    st.writeRequests.push(d);
    try { enqueueWithSize(c[$].q, chunk, size); } catch (e) { wsStartErroring(s, e); return d.promise; }
    if (!writerCloseQueued(s) && st.state === 'writable') wsUpdateBackpressure(s, wcDesiredSize(c) <= 0);
    wcAdvance(c);
    return d.promise;
  }
}
function writerCloseWithErrorPropagation(w) {
  var s = w[$].stream, state = s[$].state;
  if (writerCloseQueued(s) || state === 'closed') return Promise.resolve();
  if (state === 'errored') return rejectedWith(s[$].storedError);
  return w.close();
}
class WritableStreamDefaultController {
  constructor(k) { illegal(k); }
  get signal() { return this[$].signal; }
  error(e) { if (this[$].stream[$].state === 'writable') { this[$].q = { queue: [], total: 0 }; wsStartErroring(this[$].stream, e); } }
}

)JS"
R"JS(
// -- transform streams: what is written to the writable side comes out of the readable side, transformed
class TransformStream {
  constructor(transformer, writableStrategy, readableStrategy) {
    transformer = transformer === undefined ? {} : transformer;
    if (transformer === null) throw new TypeError("Failed to construct 'TransformStream': The provided value is not of type 'Transformer'.");
    if (transformer.readableType !== undefined || transformer.writableType !== undefined) throw new RangeError('Invalid readableType or writableType');
    var ts = this, startPromise = newDeferred(), transform = transformer.transform, flush = method(transformer, 'flush'), cancel = method(transformer, 'cancel');
    var c = Object.create(TransformStreamDefaultController.prototype);
    var st = { backpressure: undefined, backpressureChange: null, readableController: null };
    this[$] = st;
    function setBackpressure(bp) { if (st.backpressureChange) st.backpressureChange.resolve(); st.backpressureChange = newDeferred(); st.backpressure = bp; }
    function errorBoth(e) { dcError(st.readableController, e); errorWritable(e); }
    function errorWritable(e) { st.writable[$].controller.error(e); if (st.backpressure) setBackpressure(false); }
    function doTransform(chunk) {
      if (transform === undefined) { try { c.enqueue(chunk); return Promise.resolve(); } catch (e) { return Promise.reject(e); } }
      try { return Promise.resolve(transform.call(transformer, chunk, c)).catch(function (e) { errorBoth(e); throw e; }); }
      catch (e) { errorBoth(e); return Promise.reject(e); }
    }
    c[$] = { stream: this, errorBoth: errorBoth, setBackpressure: setBackpressure };
    st.writable = new WritableStream({
      start: function () { return startPromise.promise; },
      write: function (chunk) {
        if (st.backpressure) return st.backpressureChange.promise.then(function () {
          var w = st.writable[$];
          if (w.state === 'erroring') throw w.storedError;
          return doTransform(chunk);
        });
        return doTransform(chunk);
      },
      close: function () {
        return flush(c).then(function () {
          if (st.readable[$].state === 'errored') throw st.readable[$].storedError;
          dcClose(st.readableController);
        }, function (e) { errorBoth(e); throw e; });
      },
      abort: function (reason) { return cancel(reason).then(function () { dcError(st.readableController, reason); }, function (e) { dcError(st.readableController, e); throw e; }); }
    }, writableStrategy);
    st.readable = new ReadableStream({
      start: function (rc) { st.readableController = rc; return startPromise.promise; },
      pull: function () { setBackpressure(false); return st.backpressureChange.promise; },
      cancel: function (reason) { return cancel(reason).then(function () { errorWritable(reason); }, function (e) { errorWritable(e); throw e; }); }
    }, readableStrategy === undefined ? { highWaterMark: 0 } : readableStrategy);
    setBackpressure(true);
    if (transformer.start !== undefined && typeof transformer.start !== 'function') throw new TypeError('start must be a function.');
    try { startPromise.resolve(transformer.start ? transformer.start.call(transformer, c) : undefined); } catch (e) { startPromise.reject(e); }
  }
  get readable() { return this[$].readable; }
  get writable() { return this[$].writable; }
}
class TransformStreamDefaultController {
  constructor(k) { illegal(k); }
  get desiredSize() { return dcDesiredSize(this[$].stream[$].readableController); }
  enqueue(chunk) {
    var st = this[$].stream[$], rc = st.readableController;
    if (!canCloseOrEnqueue(rc)) throw new TypeError('Readable side is not in a state that permits enqueue');
    try { dcEnqueue(rc, chunk); } catch (e) { this[$].errorBoth(e); throw st.readable[$].storedError; }
    var bp = !shouldPull(rc);  // ReadableStreamDefaultControllerHasBackpressure
    if (bp !== st.backpressure) this[$].setBackpressure(true);
  }
  error(reason) { this[$].errorBoth(reason); }
  terminate() {
    var st = this[$].stream[$];
    dcClose(st.readableController);
    var e = new TypeError('TransformStream terminated');
    st.writable[$].controller.error(e);
    if (st.backpressure) this[$].setBackpressure(false);
  }
}

// -- queuing strategies, and the text streams (Encoding 7)
class ByteLengthQueuingStrategy {
  constructor(init) { if (!init || init.highWaterMark === undefined) throw new TypeError("Failed to construct 'ByteLengthQueuingStrategy': required member highWaterMark is undefined."); Object.defineProperty(this, $, { value: Number(init.highWaterMark) }); }
  get highWaterMark() { return this[$]; }
  get size() { return byteLengthSize; }
}
function byteLengthSize(chunk) { return chunk.byteLength; }
class CountQueuingStrategy {
  constructor(init) { if (!init || init.highWaterMark === undefined) throw new TypeError("Failed to construct 'CountQueuingStrategy': required member highWaterMark is undefined."); Object.defineProperty(this, $, { value: Number(init.highWaterMark) }); }
  get highWaterMark() { return this[$]; }
  get size() { return countSize; }
}
function countSize() { return 1; }
class TextEncoderStream {
  constructor() {
    var enc = new TextEncoder(), pendingHigh = '';
    var t = new TransformStream({
      transform: function (chunk, c) {
        var s = pendingHigh + String(chunk);
        pendingHigh = '';
        var last = s.charCodeAt(s.length - 1);
        if (last >= 0xd800 && last <= 0xdbff) { pendingHigh = s.slice(-1); s = s.slice(0, -1); }
        if (s) c.enqueue(enc.encode(s));
      },
      flush: function (c) { if (pendingHigh) c.enqueue(new Uint8Array([0xef, 0xbf, 0xbd])); }
    });
    Object.defineProperty(this, $, { value: t });
  }
  get encoding() { return 'utf-8'; }
  get readable() { return this[$].readable; }
  get writable() { return this[$].writable; }
}
class TextDecoderStream {
  constructor(label, options) {
    var dec = new TextDecoder(label === undefined ? 'utf-8' : label, options);
    var t = new TransformStream({
      transform: function (chunk, c) {
        if (!(chunk instanceof ArrayBuffer) && !ArrayBuffer.isView(chunk)) throw new TypeError('TextDecoderStream needs BufferSource chunks.');
        var s = dec.decode(chunk, { stream: true });
        if (s) c.enqueue(s);
      },
      flush: function (c) { var s = dec.decode(); if (s) c.enqueue(s); }
    });
    Object.defineProperty(this, $, { value: { t: t, dec: dec } });
  }
  get encoding() { return this[$].dec.encoding; }
  get fatal() { return this[$].dec.fatal; }
  get ignoreBOM() { return this[$].dec.ignoreBOM; }
  get readable() { return this[$].t.readable; }
  get writable() { return this[$].t.writable; }
}
// A byte stream of some bytes, 64 KiB at a time (Blob.stream(), Response.body)
function bytesStream(bytes) {
  var at = 0;
  return new ReadableStream({
    type: 'bytes',
    pull: function (c) {
      if (at >= bytes.length) { c.close(); var r = c.byobRequest; if (r) r.respond(0); return; }
      var n = Math.min(65536, bytes.length - at);
      c.enqueue(bytes.subarray(at, at + n));
      at += n;
    }
  });
}
// All the bytes a stream gives, as one Uint8Array
function readAllBytes(stream) {
  var reader = stream.getReader(), parts = [], total = 0;
  function next() {
    return reader.read().then(function (r) {
      if (r.done) { var out = new Uint8Array(total), o = 0; parts.forEach(function (p) { out.set(p, o); o += p.length; }); return out; }
      if (!(r.value instanceof Uint8Array)) throw new TypeError('The body stream must give Uint8Array chunks.');
      parts.push(r.value); total += r.value.length;
      return next();
    });
  }
  return next();
}
[['ReadableStream', ReadableStream], ['ReadableStreamDefaultReader', ReadableStreamDefaultReader], ['ReadableStreamBYOBReader', ReadableStreamBYOBReader],
 ['ReadableStreamDefaultController', ReadableStreamDefaultController], ['ReadableByteStreamController', ReadableByteStreamController],
 ['ReadableStreamBYOBRequest', ReadableStreamBYOBRequest], ['WritableStream', WritableStream], ['WritableStreamDefaultWriter', WritableStreamDefaultWriter],
 ['WritableStreamDefaultController', WritableStreamDefaultController], ['TransformStream', TransformStream],
 ['TransformStreamDefaultController', TransformStreamDefaultController], ['ByteLengthQueuingStrategy', ByteLengthQueuingStrategy],
 ['CountQueuingStrategy', CountQueuingStrategy], ['TextEncoderStream', TextEncoderStream], ['TextDecoderStream', TextDecoderStream]].forEach(function (e) {
  Object.defineProperty(G, e[0], { value: e[1], writable: true, configurable: true });
});
Blob.prototype.stream = function () { return bytesStream(this._d.slice()); };
Blob.prototype.bytes = function () { return Promise.resolve(this._d.slice()); };
// Bodies (Fetch 5): a Response or Request body is a stream, read whole by text(), json() and the rest
function bodyBytes(b) {
  if (typeof b === 'string') return new TextEncoder().encode(b);
  if (b instanceof ArrayBuffer) return new Uint8Array(b.slice(0));
  if (ArrayBuffer.isView(b)) return new Uint8Array(b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength));
  if (b instanceof URLSearchParams) return new TextEncoder().encode(b.toString());
  return new TextEncoder().encode(String(b));
}
[Response, Request].forEach(function (C) {
  Object.defineProperty(C.prototype, 'body', { get: function () {
    if (this._stream === undefined) this._stream = this._b == null ? null : this._b instanceof ReadableStream ? this._b : bytesStream(bodyBytes(this._b));
    return this._stream;
  }, enumerable: true, configurable: true });
  Object.defineProperty(C.prototype, 'bodyUsed', { get: function () { var s = this._stream || (this._b instanceof ReadableStream ? this._b : null); return !!this._used || !!(s && s[$].disturbed); }, enumerable: true, configurable: true });
  C.prototype._take = function () {
    if (this.bodyUsed) return Promise.reject(new TypeError('Body has already been consumed.'));
    var s = this._stream || (this._b instanceof ReadableStream ? this._b : null);
    if (s) { if (s.locked) return Promise.reject(new TypeError('Body stream is locked.')); return readAllBytes(s); }
    this._used = true;
    return Promise.resolve(this._b == null ? '' : this._b);
  };
  C.prototype.bytes = function () { return this._take().then(function (b) { return typeof b === 'string' ? new TextEncoder().encode(b) : bodyBytes(b); }); };
});
)JS"
R"JS(
// ---- structured cloning (HTML 2.7): what postMessage, MessagePort, BroadcastChannel and structuredClone copy
function brand(fn, v) { try { fn.call(v); return true; } catch (e) { return false; } }
var taTag = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Int8Array.prototype), Symbol.toStringTag).get;
var abLength = Object.getOwnPropertyDescriptor(ArrayBuffer.prototype, 'byteLength').get;
var dvLength = Object.getOwnPropertyDescriptor(DataView.prototype, 'byteLength').get;
var errorNames = ['Error', 'EvalError', 'RangeError', 'ReferenceError', 'SyntaxError', 'TypeError', 'URIError'];
function cloneError(what) { return new DOMException(what + ' could not be cloned.', 'DataCloneError'); }
// A copy of value as another realm would receive it; transfer: the ArrayBuffers whose contents move instead
function structuredCopy(value, transfer) {
  var memory = new Map();
  for (var t of transfer || []) {
    if (!brand(abLength, t)) continue;  // MessagePorts are moved by the caller
    if (memory.has(t)) throw new DOMException('ArrayBuffer at index ' + transfer.indexOf(t) + ' is a duplicate of an earlier ArrayBuffer.', 'DataCloneError');
    if (t.detached) throw new DOMException('An ArrayBuffer is detached and could not be cloned.', 'DataCloneError');
    memory.set(t, null);
  }
  for (var t2 of memory.keys()) memory.set(t2, t2.transfer());
  function copy(v) {
    if (typeof v === 'symbol') throw cloneError('Symbol()');
    if (v === null || (typeof v !== 'object' && typeof v !== 'function')) return v;
    if (typeof v === 'function') throw cloneError(String(v).slice(0, 60));
    if (memory.has(v)) return memory.get(v);
    var out;
    if (brand(Boolean.prototype.valueOf, v)) out = Object(Boolean.prototype.valueOf.call(v));
    else if (brand(Number.prototype.valueOf, v)) out = Object(Number.prototype.valueOf.call(v));
    else if (brand(String.prototype.valueOf, v)) out = Object(String.prototype.valueOf.call(v));
    else if (typeof BigInt === 'function' && brand(BigInt.prototype.valueOf, v)) out = Object(BigInt.prototype.valueOf.call(v));
    else if (brand(Date.prototype.getTime, v)) out = new Date(Date.prototype.getTime.call(v));
    else if (v instanceof RegExp) out = new RegExp(v.source, v.flags);
    else if (brand(abLength, v)) {
      if (v.detached) throw new DOMException('An ArrayBuffer is detached and could not be cloned.', 'DataCloneError');
      out = v.resizable ? new ArrayBuffer(v.byteLength, { maxByteLength: v.maxByteLength }) : new ArrayBuffer(v.byteLength);
      new Uint8Array(out).set(new Uint8Array(v));
    } else if (taTag.call(v) !== undefined) {
      var buf = copy(v.buffer);
      out = new G[taTag.call(v)](buf, v.byteOffset, v.length);
    } else if (brand(dvLength, v)) out = new DataView(copy(v.buffer), v.byteOffset, v.byteLength);
    else if (brand(Map.prototype.has, v)) {
      out = new Map();
      memory.set(v, out);
      for (var e of Map.prototype.entries.call(v)) out.set(copy(e[0]), copy(e[1]));
      return out;
    } else if (brand(Set.prototype.has, v)) {
      out = new Set();
      memory.set(v, out);
      for (var s of Set.prototype.values.call(v)) out.add(copy(s));
      return out;
    } else if (v instanceof Error) {
      var name = errorNames.indexOf(v.name) >= 0 ? v.name : 'Error';
      out = Object.prototype.hasOwnProperty.call(v, 'message') ? new G[name](String(v.message)) : new G[name]();
      if (typeof v.stack === 'string') Object.defineProperty(out, 'stack', { value: v.stack, writable: true, configurable: true });
    } else if (v instanceof Blob) out = typeof File === 'function' && v instanceof File ? new File([v], v.name, { type: v.type, lastModified: v.lastModified }) : new Blob([v], { type: v.type });
    else if (v instanceof ImageData) out = new ImageData(new Uint8ClampedArray(v.data), v.width, v.height);
    else if (v instanceof DOMMatrixReadOnly) out = new (v instanceof DOMMatrix ? DOMMatrix : DOMMatrixReadOnly)([v.a, v.b, v.c, v.d, v.e, v.f]);
    else if (v instanceof DOMPoint) out = new DOMPoint(v.x, v.y, v.z, v.w);
    else if (v instanceof DOMRect) out = new DOMRect(v.x, v.y, v.width, v.height);
    else if (v === G || (typeof Node === 'function' && v instanceof Node) || v instanceof EventTarget || v instanceof Event || v instanceof Promise ||
             brand(WeakMap.prototype.has, v) || brand(WeakSet.prototype.has, v) || (typeof WeakRef === 'function' && brand(WeakRef.prototype.deref, v)) ||
             v instanceof MessagePort) throw cloneError(Object.prototype.toString.call(v));
    else if (Array.isArray(v)) {
      out = new Array(v.length);
      memory.set(v, out);
      for (var k of Object.keys(v)) out[k] = copy(v[k]);
      return out;
    } else {
      out = {};
      memory.set(v, out);
      for (var key of Object.keys(v)) out[key] = copy(v[key]);
      return out;
    }
    memory.set(v, out);
    return out;
  }
  return copy(value);
}
G.structuredClone = function structuredClone(value, options) {
  if (arguments.length < 1) throw new TypeError("Failed to execute 'structuredClone' on 'Window': 1 argument required, but only 0 present.");
  return structuredCopy(value, options && options.transfer ? Array.from(options.transfer) : []);
};
// The transfer list of postMessage(message, transfer) or postMessage(message, { transfer })
function transferList(arg) {
  var list = arg && typeof arg === 'object' && !(Symbol.iterator in arg) ? arg.transfer : arg;
  return list === undefined || list === null ? [] : Array.from(list);
}
function messageEvent(init) {
  return new MessageEvent('message', Object.assign({ data: null, origin: '', lastEventId: '', source: null, ports: [] }, init));
}

// ---- MessageChannel and MessagePort (HTML 9.4): two entangled ports; a port keeps what it is sent until started
var portKey = {}, portState = new WeakMap();
class MessagePort extends EventTarget {
  constructor(key) {
    if (key !== portKey) throw new TypeError('Illegal constructor');
    super();
    portState.set(this, { peer: null, queue: [], started: false, closed: false, onmessage: null, onmessageerror: null });
  }
  postMessage(message, transfer) {
    var st = portState.get(this), list = transferList(transfer);
    if (list.indexOf(this) >= 0) throw new DOMException('Port at index ' + list.indexOf(this) + ' is the source port.', 'DataCloneError');
    var ports = list.filter(function (p) { return p instanceof MessagePort; });
    var data = structuredCopy(message, list);
    var moved = ports.map(movePort);
    var peer = st.peer;
    if (!peer || st.closed) return;
    portState.get(peer).queue.push({ data: data, ports: moved });
    deliver(peer);
  }
  start() { var st = portState.get(this); if (st.started) return; st.started = true; deliver(this); }
  close() {
    var st = portState.get(this);
    st.closed = true;
    if (st.peer) { portState.get(st.peer).peer = null; st.peer = null; }
  }
  get onmessage() { return portState.get(this).onmessage; }
  set onmessage(f) { portState.get(this).onmessage = typeof f === 'function' ? f : null; this.start(); }
  get onmessageerror() { return portState.get(this).onmessageerror; }
  set onmessageerror(f) { portState.get(this).onmessageerror = typeof f === 'function' ? f : null; }
}
function newPort() { return new MessagePort(portKey); }
// A port sent in a transfer list: a new port entangled with the same peer takes its place, and it is left unusable
function movePort(p) {
  var st = portState.get(p), np = newPort(), nst = portState.get(np);
  nst.peer = st.peer; nst.queue = st.queue;
  if (st.peer) portState.get(st.peer).peer = np;
  st.peer = null; st.queue = []; st.closed = true;
  return np;
}
function deliver(port) {
  var st = portState.get(port);
  if (!st.started || st.delivering) return;
  st.delivering = true;
  setTimeout(function next() {
    st.delivering = false;
    var m = st.queue.shift();
    if (!m) return;
    port.dispatchEvent(messageEvent({ data: m.data, ports: m.ports }));
    if (st.queue.length) { st.delivering = true; setTimeout(next, 0); }
  }, 0);
}
class MessageChannel {
  constructor() {
    var a = newPort(), b = newPort();
    portState.get(a).peer = b; portState.get(b).peer = a;
    Object.defineProperty(this, 'port1', { value: a, enumerable: true });
    Object.defineProperty(this, 'port2', { value: b, enumerable: true });
  }
}

// window.postMessage(message, targetOrigin, transfer) (HTML 9.3.3): to this window, which is the only one there is
G.postMessage = function postMessage(message, targetOrigin, transfer) {
  if (arguments.length < 1) throw new TypeError("Failed to execute 'postMessage' on 'Window': 1 argument required, but only 0 present.");
  var list;
  if (targetOrigin && typeof targetOrigin === 'object') { list = transferList(targetOrigin); targetOrigin = targetOrigin.targetOrigin === undefined ? '/' : targetOrigin.targetOrigin; }
  else { if (targetOrigin === undefined) throw new TypeError("Failed to execute 'postMessage' on 'Window': 2 arguments required."); list = transferList(transfer); }
  targetOrigin = String(targetOrigin);
  if (targetOrigin === '/') targetOrigin = location.origin;
  else if (targetOrigin !== '*') {
    try { targetOrigin = new URL(targetOrigin).origin; } catch (e) { throw new DOMException("Invalid target origin '" + targetOrigin + "' in a call to 'postMessage'.", 'SyntaxError'); }
  }
  var ports = list.filter(function (p) { return p instanceof MessagePort; });
  var data = structuredCopy(message, list), moved = ports.map(movePort), origin = location.origin;
  setTimeout(function () {
    if (targetOrigin !== '*' && targetOrigin !== location.origin) return;
    G.dispatchEvent(messageEvent({ data: data, origin: origin, source: G, ports: moved }));
  }, 0);
};

// ---- BroadcastChannel (HTML 9.5): every other channel of the same name in this document
var channelsByName = new Map(), channelState = new WeakMap();
class BroadcastChannel extends EventTarget {
  constructor(name) {
    if (arguments.length < 1) throw new TypeError("Failed to construct 'BroadcastChannel': 1 argument required, but only 0 present.");
    super();
    name = String(name);
    channelState.set(this, { name: name, closed: false, onmessage: null, onmessageerror: null });
    if (!channelsByName.has(name)) channelsByName.set(name, new Set());
    channelsByName.get(name).add(this);
  }
  get name() { return channelState.get(this).name; }
  postMessage(message) {
    var st = channelState.get(this);
    if (st.closed) throw new DOMException("Failed to execute 'postMessage' on 'BroadcastChannel': Channel is closed", 'InvalidStateError');
    var data = structuredCopy(message), origin = location.origin, self = this;
    for (var other of channelsByName.get(st.name) || []) {
      if (other === self) continue;
      (function (dest) {
        setTimeout(function () { if (!channelState.get(dest).closed) dest.dispatchEvent(messageEvent({ data: structuredCopy(data), origin: origin })); }, 0);
      })(other);
    }
  }
  close() { var st = channelState.get(this); st.closed = true; var set = channelsByName.get(st.name); if (set) set.delete(this); }
  get onmessage() { return channelState.get(this).onmessage; }
  set onmessage(f) { channelState.get(this).onmessage = typeof f === 'function' ? f : null; }
  get onmessageerror() { return channelState.get(this).onmessageerror; }
  set onmessageerror(f) { channelState.get(this).onmessageerror = typeof f === 'function' ? f : null; }
}

// ---- CSS (CSSOM 9.1, Conditional Rules 3, 8.1): supports() asks the style engine; escape() serialises an identifier
var cssSupports = G.__cssSupports; delete G.__cssSupports;
G.CSS = {
  supports: function (a, b) {
    if (arguments.length >= 2) {
      var prop = String(a).trim();
      return /^[-\w]+$/.test(prop) && cssSupports('(' + prop + ': ' + String(b) + ')');
    }
    var text = String(a);
    return cssSupports(text) || cssSupports('(' + text + ')');
  },
  escape: function (ident) {
    var s = String(ident), out = '';
    for (var i = 0; i < s.length; i++) {
      var c = s.charCodeAt(i), ch = s[i];
      if (c === 0) out += '�';
      else if ((c >= 1 && c <= 0x1f) || c === 0x7f || (c >= 0x30 && c <= 0x39 && (i === 0 || (i === 1 && s.charCodeAt(0) === 0x2d)))) out += '\\' + c.toString(16) + ' ';
      else if (i === 0 && c === 0x2d && s.length === 1) out += '\\' + ch;
      else if (c >= 0x80 || c === 0x2d || c === 0x5f || (c >= 0x30 && c <= 0x39) || (c >= 0x41 && c <= 0x5a) || (c >= 0x61 && c <= 0x7a)) out += ch;
      else out += '\\' + ch;
    }
    return out;
  }
};
)JS"
R"JS(
)JS"
R"JS(
// ---- Prioritized Task Scheduling (WICG): scheduler.postTask() and scheduler.yield(), TaskController, TaskSignal
var taskPriorities = ['user-blocking', 'user-visible', 'background'];
function checkPriority(p, where) {
  if (taskPriorities.indexOf(p) < 0) throw new TypeError("Failed to execute '" + where + "': The provided value '" + p + "' is not a valid enum value of type TaskPriority.");
  return p;
}
var signalPriority = new WeakMap();
class TaskSignal extends AbortSignal {
  constructor(key) { if (key !== portKey) throw new TypeError('Illegal constructor'); super(); this.onprioritychange = null; }
  get priority() { return signalPriority.get(this) || 'user-visible'; }
  static any(signals, init) {
    var s = new TaskSignal(portKey), list = Array.from(signals);
    var p = init && init.priority;
    signalPriority.set(s, p instanceof TaskSignal ? p.priority : p ? checkPriority(p, 'any') : 'user-visible');
    for (var x of list) if (x.aborted) { s.aborted = true; s.reason = x.reason; return s; }
    for (var y of list) y.addEventListener('abort', function () { if (!s.aborted) { s.aborted = true; s.reason = this.reason; s.dispatchEvent(new Event('abort')); } });
    return s;
  }
}
class TaskPriorityChangeEvent extends Event {
  constructor(type, init) {
    if (!init || init.previousPriority === undefined) throw new TypeError("Failed to construct 'TaskPriorityChangeEvent': required member previousPriority is undefined.");
    super(type, init);
    Object.defineProperty(this, 'previousPriority', { value: checkPriority(init.previousPriority, 'TaskPriorityChangeEvent'), enumerable: true });
  }
}
class TaskController extends AbortController {
  constructor(init) {
    super();
    var s = new TaskSignal(portKey);
    signalPriority.set(s, checkPriority(init && init.priority !== undefined ? String(init.priority) : 'user-visible', 'TaskController'));
    Object.defineProperty(this, 'signal', { value: s, configurable: true });
  }
  setPriority(p) {
    p = checkPriority(String(p), 'setPriority');
    var s = this.signal, was = s.priority;
    if (s._changing) throw new DOMException('Priority change is already in progress.', 'NotAllowedError');
    if (p === was) return;
    signalPriority.set(s, p);
    s._changing = true;
    try { s.dispatchEvent(new TaskPriorityChangeEvent('prioritychange', { previousPriority: was })); } finally { s._changing = false; }
  }
}
var taskQueues = { 'user-blocking': [[], []], 'user-visible': [[], []], 'background': [[], []] };  // [continuations, tasks]
var taskPumpDue = false, runningPriority = null;
function pumpTasks() {
  taskPumpDue = false;
  for (var p of taskPriorities)
    for (var q of taskQueues[p])
      if (q.length) {
        var t = q.shift();
        if (!t.done) {
          t.done = true;
          runningPriority = t.priority();
          try { t.resolve(t.callback()); } catch (e) { t.reject(e); } finally { runningPriority = null; }
        }
        schedulePump();
        return;
      }
}
function schedulePump() {
  if (taskPumpDue) return;
  for (var p of taskPriorities) for (var q of taskQueues[p]) if (q.length) { taskPumpDue = true; setTimeout(pumpTasks, 0); return; }
}
function queueTask(callback, options, continuation) {
  options = options || {};
  var signal = options.signal, explicit = options.priority !== undefined ? checkPriority(String(options.priority), 'postTask') : null;
  var delay = Math.max(0, Number(options.delay) || 0);
  return new Promise(function (resolve, reject) {
    if (signal && signal.aborted) { reject(signal.reason); return; }
    var task = { callback: callback, resolve: resolve, reject: reject, done: false,
                 priority: function () { return explicit || (signal instanceof TaskSignal ? signal.priority : 'user-visible'); } };
    if (signal) signal.addEventListener('abort', function () { if (!task.done) { task.done = true; reject(signal.reason); } });
    var enqueue = function () { if (!task.done) { taskQueues[task.priority()][continuation ? 0 : 1].push(task); schedulePump(); } };
    delay > 0 ? setTimeout(enqueue, delay) : enqueue();
  });
}
class Scheduler {
  constructor(key) { if (key !== portKey) throw new TypeError('Illegal constructor'); }
  postTask(callback, options) {  // its argument errors reject the promise it returns (WebIDL 3.10.27)
    try {
      if (typeof callback !== 'function') throw new TypeError("Failed to execute 'postTask' on 'Scheduler': parameter 1 is not of type 'SchedulerPostTaskCallback'.");
      return queueTask(callback, options, false);
    } catch (e) { return Promise.reject(e); }
  }
  yield() { var p = runningPriority || 'user-visible'; return queueTask(function () {}, { priority: p }, true); }
}

// ---- Web Locks (W3C): navigator.locks, granted in this document
var lockQueues = new Map(), heldLocks = [];
class Lock {
  constructor(key, name, mode) { if (key !== portKey) throw new TypeError('Illegal constructor'); Object.defineProperty(this, 'name', { value: name, enumerable: true }); Object.defineProperty(this, 'mode', { value: mode, enumerable: true }); }
}
function grantable(name, mode) {
  var held = heldLocks.filter(function (h) { return h.name === name; });
  return mode === 'shared' ? held.every(function (h) { return h.mode === 'shared'; }) : held.length === 0;
}
function grantLock(req) {
  var lock = new Lock(portKey, req.name, req.mode), entry = { name: req.name, mode: req.mode, req: req };
  heldLocks.push(entry);
  setTimeout(function () {
    var result;
    try { result = Promise.resolve(req.callback(lock)); } catch (e) { result = Promise.reject(e); }
    result.then(function (v) { releaseLock(entry); req.resolve(v); }, function (e) { releaseLock(entry); req.reject(e); });
  }, 0);
}
function releaseLock(entry) {
  var i = heldLocks.indexOf(entry);
  if (i < 0) return;
  heldLocks.splice(i, 1);
  processLocks(entry.name);
}
function processLocks(name) {
  var q = lockQueues.get(name) || [];
  while (q.length && grantable(name, q[0].mode)) grantLock(q.shift());
}
class LockManager {
  constructor(key) { if (key !== portKey) throw new TypeError('Illegal constructor'); }
  request(name, options, callback) {
    if (callback === undefined) { callback = options; options = {}; }
    options = options || {};
    return new Promise(function (resolve, reject) {
      if (typeof callback !== 'function') throw new TypeError("Failed to execute 'request' on 'LockManager': The callback provided as parameter 2 is not a function.");
      name = String(name);
      var mode = options.mode === undefined ? 'exclusive' : String(options.mode);
      if (mode !== 'exclusive' && mode !== 'shared') throw new TypeError("The provided value '" + mode + "' is not a valid enum value of type LockMode.");
      if (name[0] === '-') throw new DOMException("Names starting with '-' are reserved.", 'NotSupportedError');
      if (options.steal && options.ifAvailable) throw new DOMException("The 'steal' and 'ifAvailable' options cannot be used together.", 'NotSupportedError');
      if (options.steal && mode !== 'exclusive') throw new DOMException("The 'steal' option may only be used with 'exclusive' locks.", 'NotSupportedError');
      if (options.signal && (options.steal || options.ifAvailable)) throw new DOMException("The 'signal' option may not be used with 'steal' or 'ifAvailable'.", 'NotSupportedError');
      if (options.signal && options.signal.aborted) { reject(options.signal.reason); return; }
      var req = { name: name, mode: mode, callback: callback, resolve: resolve, reject: reject };
      if (!lockQueues.has(name)) lockQueues.set(name, []);
      var q = lockQueues.get(name);
      if (options.steal) {
        for (var h of heldLocks.filter(function (h) { return h.name === name; })) { heldLocks.splice(heldLocks.indexOf(h), 1); h.req.reject(new DOMException('The lock was stolen.', 'AbortError')); }
        q.unshift(req);
      } else if (options.ifAvailable && !(q.length === 0 && grantable(name, mode))) {
        setTimeout(function () { try { Promise.resolve(callback(null)).then(resolve, reject); } catch (e) { reject(e); } }, 0);
        return;
      } else q.push(req);
      if (options.signal) options.signal.addEventListener('abort', function () {
        var i = q.indexOf(req);
        if (i >= 0) { q.splice(i, 1); reject(options.signal.reason); }
      });
      processLocks(name);
    });
  }
  query() {
    var held = heldLocks.map(function (h) { return { name: h.name, mode: h.mode, clientId: '' }; }), pending = [];
    lockQueues.forEach(function (q) { q.forEach(function (r) { pending.push({ name: r.name, mode: r.mode, clientId: '' }); }); });
    return Promise.resolve({ held: held, pending: pending });
  }
}

// ---- Trusted Types (W3C): policies make TrustedHTML, TrustedScript and TrustedScriptURL; nothing requires them
// here (no Content-Security-Policy require-trusted-types-for), so the sinks still take strings as well
var trustedValue = new WeakMap();
function trustedClass(name) {
  var C = class {
    constructor(key, v) { if (key !== portKey) throw new TypeError('Illegal constructor'); trustedValue.set(this, v); }
    toString() { return trustedValue.get(this); }
    toJSON() { return trustedValue.get(this); }
  };
  Object.defineProperty(C, 'name', { value: name });
  return C;
}
var TrustedHTML = trustedClass('TrustedHTML'), TrustedScript = trustedClass('TrustedScript'), TrustedScriptURL = trustedClass('TrustedScriptURL');
class TrustedTypePolicy {
  constructor(key, name, options) { if (key !== portKey) throw new TypeError('Illegal constructor'); Object.defineProperty(this, 'name', { value: name, enumerable: true }); this._o = options; }
}
[['createHTML', TrustedHTML], ['createScript', TrustedScript], ['createScriptURL', TrustedScriptURL]].forEach(function (d) {
  Object.defineProperty(TrustedTypePolicy.prototype, d[0], { value: function (input) {
    var fn = this._o[d[0]];
    if (typeof fn !== 'function') throw new TypeError("Failed to execute '" + d[0] + "' on 'TrustedTypePolicy': Policy " + this.name + "'s TrustedTypePolicyOptions did not specify a '" + d[0] + "' member.");
    var r = fn.apply(undefined, [String(input)].concat(Array.prototype.slice.call(arguments, 1)));
    return new d[1](portKey, r === null || r === undefined ? '' : String(r));
  }, writable: true, configurable: true });
});
var defaultTrustedPolicy = null;
class TrustedTypePolicyFactory {
  constructor(key) { if (key !== portKey) throw new TypeError('Illegal constructor'); }
  createPolicy(name, options) {
    name = String(name);
    if (name === 'default' && defaultTrustedPolicy) throw new TypeError("Failed to execute 'createPolicy' on 'TrustedTypePolicyFactory': Policy with name \"default\" already exists.");
    var o = {};
    for (var k of ['createHTML', 'createScript', 'createScriptURL']) if (options && options[k] !== undefined) o[k] = options[k];
    var p = new TrustedTypePolicy(portKey, name, o);
    if (name === 'default') defaultTrustedPolicy = p;
    return p;
  }
  isHTML(v) { return v instanceof TrustedHTML && trustedValue.has(v); }
  isScript(v) { return v instanceof TrustedScript && trustedValue.has(v); }
  isScriptURL(v) { return v instanceof TrustedScriptURL && trustedValue.has(v); }
  get emptyHTML() { return new TrustedHTML(portKey, ''); }
  get emptyScript() { return new TrustedScript(portKey, ''); }
  get defaultPolicy() { return defaultTrustedPolicy; }
  getAttributeType(tagName, attribute, elementNs, attrNs) {
    var tag = String(tagName).toLowerCase(), attr = String(attribute).toLowerCase();
    if ((attrNs === undefined || attrNs === null || attrNs === '') && /^on/.test(attr)) return 'TrustedScript';
    if (tag === 'iframe' && attr === 'srcdoc') return 'TrustedHTML';
    if (tag === 'script' && attr === 'src') return 'TrustedScriptURL';
    return null;
  }
  getPropertyType(tagName, property) {
    var tag = String(tagName).toLowerCase(), prop = String(property);
    if (prop === 'innerHTML' || prop === 'outerHTML') return 'TrustedHTML';
    if (tag === 'iframe' && prop === 'srcdoc') return 'TrustedHTML';
    if (tag === 'script' && prop === 'src') return 'TrustedScriptURL';
    if (tag === 'script' && (prop === 'text' || prop === 'innerText' || prop === 'textContent')) return 'TrustedScript';
    return null;
  }
}

// ---- Media Session (W3C): what the page says it is playing, and the actions it handles
class MediaMetadata {
  constructor(init) {
    init = init || {};
    this.title = init.title === undefined ? '' : String(init.title);
    this.artist = init.artist === undefined ? '' : String(init.artist);
    this.album = init.album === undefined ? '' : String(init.album);
    this.artwork = init.artwork || [];
  }
  get artwork() { return this._art; }
  set artwork(list) {
    this._art = Object.freeze(Array.from(list).map(function (a) {
      if (!a || a.src === undefined) throw new TypeError("Failed to set 'artwork': required member src is undefined.");
      return Object.freeze({ src: new URL(String(a.src), document.baseURI).href, sizes: a.sizes === undefined ? '' : String(a.sizes), type: a.type === undefined ? '' : String(a.type) });
    }));
  }
}
var mediaActions = ['play', 'pause', 'seekbackward', 'seekforward', 'previoustrack', 'nexttrack', 'skipad', 'stop', 'seekto', 'togglemicrophone',
                    'togglecamera', 'hangup', 'previousslide', 'nextslide', 'enterpictureinpicture', 'voiceactivity'];
class MediaSession {
  constructor(key) { if (key !== portKey) throw new TypeError('Illegal constructor'); this._meta = null; this._state = 'none'; this._handlers = {}; }
  get metadata() { return this._meta; }
  set metadata(m) { if (m !== null && !(m instanceof MediaMetadata)) throw new TypeError("Failed to set the 'metadata' property on 'MediaSession': The provided value is not of type 'MediaMetadata'."); this._meta = m; }
  get playbackState() { return this._state; }
  set playbackState(s) { if (['none', 'paused', 'playing'].indexOf(s) >= 0) this._state = s; }
  setActionHandler(action, handler) {
    if (mediaActions.indexOf(action) < 0) throw new TypeError("Failed to execute 'setActionHandler' on 'MediaSession': The provided value '" + action + "' is not a valid enum value of type MediaSessionAction.");
    this._handlers[action] = handler === null ? undefined : handler;
  }
  setPositionState(state) {
    if (!state) return;
    var d = state.duration, p = state.position === undefined ? 0 : state.position, r = state.playbackRate === undefined ? 1 : state.playbackRate;
    if (d === undefined || d < 0 || isNaN(d)) throw new TypeError("Failed to execute 'setPositionState' on 'MediaSession': The provided duration cannot be less than zero.");
    if (p < 0 || p > d) throw new TypeError("Failed to execute 'setPositionState' on 'MediaSession': The provided position cannot be greater than the duration.");
    if (r === 0) throw new TypeError("Failed to execute 'setPositionState' on 'MediaSession': The provided playbackRate cannot be equal to zero.");
  }
  setMicrophoneActive() {}
  setCameraActive() {}
}

// ---- view transitions (CSS View Transitions 1): the update runs, and the transition itself is skipped, as the
// standard has it when a transition cannot be captured: ready rejects, finished follows the update
class ViewTransition {
  constructor(key, update) {
    if (key !== portKey) throw new TypeError('Illegal constructor');
    var done = Promise.resolve().then(function () { return typeof update === 'function' ? update() : undefined; }).then(function () {});
    var ready = done.then(function () { throw new DOMException('Transition was skipped', 'AbortError'); });
    ready.catch(function () {});
    Object.defineProperty(this, 'updateCallbackDone', { value: done });
    Object.defineProperty(this, 'ready', { value: ready });
    Object.defineProperty(this, 'finished', { value: done });
    Object.defineProperty(this, 'types', { value: new Set() });
  }
  skipTransition() {}
}
)JS"
R"JS(
)JS"
R"JS(
// ---- wiring the APIs above into the window, navigator and document
G.scheduler = new Scheduler(portKey);
var lockManager = new LockManager(portKey), mediaSession = new MediaSession(portKey), trustedTypesFactory = new TrustedTypePolicyFactory(portKey);
if (isSecureContext) Object.defineProperty(navigator, 'locks', { get: function () { return lockManager; }, enumerable: true, configurable: true });  // [SecureContext]
Object.defineProperty(navigator, 'mediaSession', { get: function () { return mediaSession; }, enumerable: true, configurable: true });
Object.defineProperty(G, 'trustedTypes', { get: function () { return trustedTypesFactory; }, enumerable: true, configurable: true });
[['Scheduler', Scheduler], ['TaskController', TaskController], ['TaskSignal', TaskSignal], ['TaskPriorityChangeEvent', TaskPriorityChangeEvent],
 ['LockManager', LockManager], ['Lock', Lock], ['TrustedHTML', TrustedHTML], ['TrustedScript', TrustedScript], ['TrustedScriptURL', TrustedScriptURL],
 ['TrustedTypePolicy', TrustedTypePolicy], ['TrustedTypePolicyFactory', TrustedTypePolicyFactory], ['MediaMetadata', MediaMetadata],
 ['MediaSession', MediaSession], ['ViewTransition', ViewTransition], ['MessagePort', MessagePort], ['MessageChannel', MessageChannel],
 ['BroadcastChannel', BroadcastChannel]].forEach(function (e) {
  Object.defineProperty(G, e[0], { value: e[1], writable: true, configurable: true });
});
var docProto = Object.getPrototypeOf(document);
function docGetter(name, get) { Object.defineProperty(docProto, name, { get: get, enumerable: true, configurable: true }); }
docGetter('contentType', function () { return 'text/html'; });     // HTML documents (DOM 4.5)
docGetter('prerendering', function () { return false; });          // Prerendering Revamped: never prerendered here
docProto.onprerenderingchange = null;
docProto.hasStorageAccess = function () { return Promise.resolve(true); };  // Storage Access API: a top-level document has it
docProto.requestStorageAccess = function () { return Promise.resolve(); };
docProto.hasUnpartitionedCookieAccess = function () { return Promise.resolve(true); };
docProto.startViewTransition = function (arg) {
  return new ViewTransition(portKey, typeof arg === 'function' ? arg : arg && typeof arg === 'object' ? arg.update : undefined);
};
docGetter('activeViewTransition', function () { return null; });
// window: its position on the screen (CSSOM View 4.2) is not known here, so 0; origin (HTML 7.1); frameElement of a top-level window
['screenX', 'screenY', 'screenLeft', 'screenTop'].forEach(function (n) { Object.defineProperty(G, n, { get: function () { return 0; }, enumerable: true, configurable: true }); });
Object.defineProperty(G, 'origin', { get: function () { return location.origin; }, enumerable: true, configurable: true });
Object.defineProperty(G, 'frameElement', { get: function () { return null; }, enumerable: true, configurable: true });
Object.defineProperty(screen, 'availLeft', { value: 0, enumerable: true, configurable: true });
Object.defineProperty(screen, 'availTop', { value: 0, enumerable: true, configurable: true });
// Resource Timing 2: no entries are kept, so the buffer has nothing to clear
performance.clearResourceTimings = function () {};
performance.setResourceTimingBufferSize = function () {};
performance.onresourcetimingbufferfull = null;
)JS"
R"JS(
class DOMParser {
  parseFromString(text) { var d = inertDocument(); d.body.innerHTML = String(text); return d; }
}
class XMLSerializer { serializeToString(n) { return n.outerHTML !== undefined ? n.outerHTML : String(n.textContent || ''); } }

)JS"
R"JS(
// ---- module scripts: how specifiers become URLs (import maps), how module text is fetched, and the order in
// which a page's deferred scripts and modules run
var modules = G.__modules, reportError = G.__reportError;
delete G.__modules; delete G.__reportError;
var importMap = { imports: [], scopes: [] }, inlineModules = 0;
var JS_TYPE = /^(application|text)\/(x-)?(javascript|ecmascript)$|^text\/(javascript1\.[0-5]|jscript|livescript)$/;
function urlLike(specifier, base) {
  if (/^(\/|\.\/|\.\.\/)/.test(specifier)) { try { return new URL(specifier, base).href; } catch (e) { return null; } }
  try { return new URL(specifier).href; } catch (e) { return null; }
}
function specifierMap(obj, base) {  // sorted so that the longest, most specific keys are tried first
  var out = [];
  if (!obj || typeof obj !== 'object' || Array.isArray(obj)) throw new TypeError('An import map must hold objects of specifier to address');
  Object.keys(obj).forEach(function (key) {
    if (key === '') return;
    var address = typeof obj[key] === 'string' ? urlLike(obj[key], base) : null;
    if (address !== null && key.endsWith('/') && !address.endsWith('/')) address = null;
    out.push([urlLike(key, base) || key, address]);
  });
  return out;
}
function byKeyDescending(a, b) { return a[0] < b[0] ? 1 : a[0] > b[0] ? -1 : 0; }
function addEntries(list, more) {  // earlier import maps win
  more.forEach(function (e) { if (!list.some(function (x) { return x[0] === e[0]; })) list.push(e); });
  list.sort(byKeyDescending);
}
function registerImportMap(text) {
  try {
    var parsed = JSON.parse(text), base = document.baseURI;
    if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) throw new TypeError('An import map must be a JSON object');
    if (parsed.imports !== undefined) addEntries(importMap.imports, specifierMap(parsed.imports, base));
    if (parsed.scopes !== undefined) {
      if (!parsed.scopes || typeof parsed.scopes !== 'object' || Array.isArray(parsed.scopes)) throw new TypeError("An import map's scopes must be an object");
      Object.keys(parsed.scopes).forEach(function (prefix) {
        var url; try { url = new URL(prefix, base).href; } catch (e) { return; }
        var entry = importMap.scopes.find(function (s) { return s[0] === url; });
        if (!entry) importMap.scopes.push(entry = [url, []]);
        addEntries(entry[1], specifierMap(parsed.scopes[prefix], base));
      });
      importMap.scopes.sort(byKeyDescending);
    }
  } catch (e) { reportError(e); }
}
function importsMatch(specifier, asURL, map) {
  for (var i = 0; i < map.length; i++) {
    var key = map[i][0], address = map[i][1];
    if (key === specifier) {
      if (address === null) throw new TypeError('The import map blocks the module specifier "' + specifier + '"');
      return address;
    }
    if (key.endsWith('/') && specifier.startsWith(key) && (asURL === null || /^(https?|file|ftp|wss?):/.test(asURL))) {
      if (address === null) throw new TypeError('The import map blocks the module specifier "' + specifier + '"');
      var url; try { url = new URL(specifier.slice(key.length), address).href; } catch (e) { url = ''; }
      if (!url.startsWith(address)) throw new TypeError('The import map entry for "' + key + '" cannot resolve "' + specifier + '"');
      return url;
    }
  }
  return null;
}
modules.host.resolve = function (specifier, referrer) {
  var base; try { base = new URL(referrer, document.baseURI).href; } catch (e) { base = document.baseURI; }
  var asURL = urlLike(specifier, base), normalized = asURL !== null ? asURL : specifier;
  for (var i = 0; i < importMap.scopes.length; i++) {
    var prefix = importMap.scopes[i][0];
    if (prefix === base || (prefix.endsWith('/') && base.startsWith(prefix))) {
      var scoped = importsMatch(normalized, asURL, importMap.scopes[i][1]);
      if (scoped !== null) return scoped;
    }
  }
  var top = importsMatch(normalized, asURL, importMap.imports);
  if (top !== null) return top;
  if (asURL !== null) return asURL;
  throw new TypeError('Failed to resolve module specifier "' + specifier + '". Relative references must start with either "/", "./", or "../".');
};
modules.host.fetch = function (url) {
  return fetch(url, { credentials: 'same-origin' }).then(function (r) {
    if (!r.ok) throw new TypeError('Failed to load module ' + url + ' (status ' + r.status + ')');
    var type = (r.headers.get('content-type') || '').split(';')[0].trim().toLowerCase();
    if (!JS_TYPE.test(type) && !(type === '' && /^file:/.test(url)))
      throw new TypeError('Failed to load module ' + url + ': expected JavaScript but the server sent "' + type + '"');
    return r.text().then(function (source) { return { source: source, url: r.url || url }; });
  }, function () { throw new TypeError('Failed to load module ' + url); });
};
function loadModuleScript(src, code) {
  var ready = src ? modules.load(src) : modules.load(document.URL.split('#')[0] + '#module-script-' + (++inlineModules), code, document.baseURI);
  ready.catch(function () {});
  return ready;
}
function signal(el, type) { if (el) { try { el.dispatchEvent(new Event(type)); } catch (e) { reportError(e); } } }
function runModuleScript(el, ready, external) {
  return ready.then(function (record) {
    try { modules.run(record).catch(reportError); } catch (e) { reportError(e); }
    if (external) signal(el, 'load');
  }, function (e) { reportError(e); signal(el, 'error'); });
}
Object.defineProperty(G, '__pageScripts', { configurable: true, value: {
  importMap: registerImportMap,
  // items: [is module, element, src, inline code, run (classic scripts), async], in document order
  deferred: function (items, done) {
    var chain = Promise.resolve();
    items.forEach(function (it) {
      if (!it[0]) { chain = chain.then(it[4]); return; }
      var ready = loadModuleScript(it[2], it[3]);
      var exec = function () { return runModuleScript(it[1], ready, !!it[2]); };
      if (it[5]) exec(); else chain = chain.then(exec);
    });
    chain.then(done, done);
  },
  dynamic: function (el, src, code) { runModuleScript(el, loadModuleScript(src, code), !!src); }
} });
G.reportError = function (e) { reportError(e); };

)JS"
R"JS(
// ---- custom elements (HTML 4.13). The engine says which elements are custom and notes when they enter or leave
// the document or have an attribute changed; the registry, the upgrades and the callbacks are here.
var shadowOf = G.__shadowOf;  // shadowOf.call(element): its shadow root, open or closed
delete G.__shadowOf;
var ceHook = G.__ceHook, ceState = G.__ceState, isConstructor = G.__isConstructor;  // ceState(element[, state]): 0 not custom (yet), 1 custom, 2 failed
delete G.__ceHook; delete G.__ceState; delete G.__isConstructor;
var reflectApply = Reflect.apply, reflectConstruct = Reflect.construct, setPrototypeOf = Object.setPrototypeOf;
var nativeCreateElement = Document.prototype.createElement;
var definitions = new Map(), byConstructor = new Map(), definitionOf = new WeakMap(), waitingForName = new Map();
var CONSTRUCTED = {};  // on a construction stack: the element there has been handed out already
var defining = false;
function validCustomName(name) {  // PotentialCustomElementName: a lowercase letter first, at least one hyphen
  return /^[a-z][-.0-9_a-z·À-￿]*-[-.0-9_a-z·À-￿]*$/.test(name) &&
    ['annotation-xml', 'color-profile', 'font-face', 'font-face-src', 'font-face-uri', 'font-face-format', 'font-face-name', 'missing-glyph'].indexOf(name) < 0;
}
function callbackOf(proto, name) {
  var f = proto[name];
  if (f !== undefined && typeof f !== 'function') throw new TypeError(name + ' must be a function');
  return f;
}
// "Upgrade an element" (4.13.5): its constructor runs with the element as the one it will be given by HTMLElement
function upgradeElement(el, def) {
  if (ceState(el) !== 0) return;
  definitionOf.set(el, def);
  ceState(el, 2);  // failed, until the constructor has come back with it
  var names = el.getAttributeNames(), values = [], connected = el.isConnected;
  for (var i = 0; i < names.length; i++) values.push(el.getAttribute(names[i]));
  def.stack.push(el);
  try {
    if (reflectConstruct(def.ctor, []) !== el) throw new TypeError("The constructor of <" + def.name + "> did not return the element being upgraded");
  } catch (e) {
    definitionOf.delete(el);
    throw e;
  } finally { def.stack.pop(); }
  ceState(el, 1);
  for (var i = 0; i < names.length; i++) react(2, el, names[i], null, values[i]);
  if (connected) react(0, el);
}
// The [HTMLConstructor] steps (3.2.3), which every custom element's constructor reaches through super()
function htmlConstructor(newTarget) {
  var def = byConstructor.get(newTarget);
  if (!def) throw new TypeError('Illegal constructor');
  var proto = newTarget.prototype, el;
  if (Object(proto) !== proto) proto = HTMLElement.prototype;
  if (def.stack.length === 0) {  // new X(): the element is made here
    el = reflectApply(nativeCreateElement, document, [def.name]);
    setPrototypeOf(el, proto);
    definitionOf.set(el, def);
    ceState(el, 1);
    return el;
  }
  el = def.stack[def.stack.length - 1];
  if (el === CONSTRUCTED) throw new TypeError("The constructor of <" + def.name + "> made its element twice");
  setPrototypeOf(el, proto);
  def.stack[def.stack.length - 1] = CONSTRUCTED;
  return el;
}
// One reaction (4.13.6). kind: 0 connected, 1 disconnected, 2 attribute changed, 3 an element that may be waiting
// for its definition, 4 the HTMLElement constructor (el is then new.target)
function react(kind, el, name, oldValue, newValue) {
  if (kind === 4) return htmlConstructor(el);
  try {
    if (kind === 3) {
      var waitedFor = definitions.get(el.localName);
      if (waitedFor) upgradeElement(el, waitedFor);
      return;
    }
    var def = definitionOf.get(el);
    if (!def || ceState(el) !== 1) return;
    if (kind === 0) { if (def.connected) reflectApply(def.connected, el, []); }
    else if (kind === 1) { if (def.disconnected) reflectApply(def.disconnected, el, []); }
    else if (def.attributeChanged && def.observed.has(name)) reflectApply(def.attributeChanged, el, [name, oldValue, newValue, null]);
  } catch (e) { reportError(e); }
}
// Upgrades what was waiting for a definition, in tree order, shadow trees included (name: only elements of that name)
var upgradeCandidates = G.__upgradeCandidates;
delete G.__upgradeCandidates;
function upgradeAll(root, name) {
  var list = upgradeCandidates(root, name);  // found by the engine: walking the tree here cost seconds on large pages
  for (var i = 0; i < list.length; i++) if (ceState(list[i]) === 0) react(3, list[i]);
}
// ---- style sheets made by script (CSSOM 6.1.2 and 6.2): new CSSStyleSheet(), replaceSync, adoptedStyleSheets.
// The engine gets the text of what each document or shadow root has adopted, again whenever that changes.
var adopt = G.__adopt;
delete G.__adopt;
var adoptedBy = new WeakMap();  // document or shadow root -> its list of sheets
function syncAdopted(root) {
  var texts = [], list = adoptedBy.get(root) || [];
  for (var i = 0; i < list.length; i++) if (!list[i].disabled) texts.push(list[i]._text);
  adopt(root, texts);
}
class CSSStyleSheet {
  constructor(options) {
    Object.defineProperty(this, '_text', { value: '', writable: true });
    Object.defineProperty(this, '_roots', { value: new Set() });
    this.disabled = !!(options && options.disabled);
    this.cssRules = []; this.rules = this.cssRules; this.ownerNode = null; this.media = { mediaText: (options && options.media) || '' };
  }
  replaceSync(text) { this._text = String(text); this._roots.forEach(syncAdopted); }
  replace(text) { this.replaceSync(text); return Promise.resolve(this); }
  insertRule(rule, index) { this._text += '\n' + rule; this._roots.forEach(syncAdopted); return index === undefined ? 0 : index; }
  deleteRule() {}
  addRule(selector, style) { return this.insertRule(selector + '{' + style + '}'); }
  removeRule() {}
}
[Document.prototype, ShadowRoot.prototype].forEach(function (proto) {
  Object.defineProperty(proto, 'adoptedStyleSheets', {
    configurable: true, enumerable: true,
    get: function () {
      var root = this, list = adoptedBy.get(root);
      if (!list) adoptedBy.set(root, list = []);
      // an observable array: changing it in place counts as well
      return new Proxy(list, {
        set: function (t, k, v) { t[k] = v; if (v instanceof CSSStyleSheet) v._roots.add(root); syncAdopted(root); return true; },
        deleteProperty: function (t, k) { delete t[k]; syncAdopted(root); return true; }
      });
    },
    set: function (sheets) {
      var list = Array.from(sheets), root = this;
      list.forEach(function (sheet) {
        if (!(sheet instanceof CSSStyleSheet)) throw new TypeError('adoptedStyleSheets takes CSSStyleSheet objects');
        sheet._roots.add(root);
      });
      adoptedBy.set(root, list);
      syncAdopted(root);
    }
  });
});
// attachShadow: the engine's refusals become DOMExceptions, and a custom element may have opted out of shadow trees
var nativeAttachShadow = Element.prototype.attachShadow;
Element.prototype.attachShadow = function attachShadow(init) {
  var def = definitionOf.get(this);
  if (def && def.noShadow) throw new DOMException('This custom element does not take a shadow root', 'NotSupportedError');
  try { return reflectApply(nativeAttachShadow, this, [init]); } catch (e) {
    var named = e && !(e instanceof TypeError) && /^(\w+Error): (.*)$/.exec(e.message);
    throw named ? new DOMException(named[2], named[1]) : e;
  }
};
function CustomElementRegistry() { throw new TypeError('Illegal constructor'); }
CustomElementRegistry.prototype = {
  constructor: CustomElementRegistry,
  define: function define(name, ctor, options) {
    name = String(name);
    if (!isConstructor(ctor)) throw new TypeError('customElements.define: the second argument must be a constructor');
    if (!validCustomName(name)) throw new DOMException("'" + name + "' is not a valid custom element name", 'SyntaxError');
    if (definitions.has(name)) throw new DOMException("The name '" + name + "' has already been defined", 'NotSupportedError');
    if (byConstructor.has(ctor)) throw new DOMException('This constructor has already been used for another custom element', 'NotSupportedError');
    if (options && options.extends !== undefined && options.extends !== null) throw new DOMException('Customized built-in elements are not supported', 'NotSupportedError');
    if (defining) throw new DOMException('Another custom element is being defined', 'NotSupportedError');
    var def = { name: name, ctor: ctor, stack: [], observed: new Set() };
    defining = true;
    try {
      var proto = ctor.prototype;
      if (Object(proto) !== proto) throw new TypeError("The constructor's prototype is not an object");
      def.connected = callbackOf(proto, 'connectedCallback');
      def.disconnected = callbackOf(proto, 'disconnectedCallback');
      def.adopted = callbackOf(proto, 'adoptedCallback');
      def.attributeChanged = callbackOf(proto, 'attributeChangedCallback');
      if (def.attributeChanged) {
        var observed = ctor.observedAttributes;
        if (observed !== undefined) for (var a of observed) def.observed.add(String(a));
      }
      var disabled = ctor.disabledFeatures;
      if (disabled !== undefined) for (var feature of disabled) if (String(feature) === 'shadow') def.noShadow = true;
      def.formAssociated = !!ctor.formAssociated;
    } finally { defining = false; }
    definitions.set(name, def);
    byConstructor.set(ctor, def);
    ceHook(react);  // from here on the engine notes what happens to custom elements
    upgradeAll(document, name);
    var promised = waitingForName.get(name);
    if (promised) { waitingForName.delete(name); promised.resolve(ctor); }
  },
  get: function get(name) { var def = definitions.get(String(name)); return def ? def.ctor : undefined; },
  getName: function getName(ctor) { var def = byConstructor.get(ctor); return def ? def.name : null; },
  whenDefined: function whenDefined(name) {
    name = String(name);
    if (!validCustomName(name)) return Promise.reject(new DOMException("'" + name + "' is not a valid custom element name", 'SyntaxError'));
    var def = definitions.get(name), promised = waitingForName.get(name);
    if (def) return Promise.resolve(def.ctor);
    if (!promised) {
      promised = {};
      promised.promise = new Promise(function (resolve) { promised.resolve = resolve; });
      waitingForName.set(name, promised);
    }
    return promised.promise;
  },
  upgrade: function upgrade(root) {
    if (root.nodeType === 1) react(3, root);
    upgradeAll(root);
  }
};
Object.defineProperty(G, 'CustomElementRegistry', { value: CustomElementRegistry, writable: true, configurable: true });
Object.defineProperty(G, 'customElements', { value: Object.create(CustomElementRegistry.prototype), configurable: true, enumerable: true });
// document.createElement of a defined name runs the constructor at once (DOM 4.9, "create an element", synchronously)
Document.prototype.createElement = function createElement(name) {
  var def = definitions.size ? definitions.get(String(name).toLowerCase()) : undefined;
  if (!def) return reflectApply(nativeCreateElement, this, [name]);
  try {
    var el = reflectConstruct(def.ctor, []);
    if (!(el instanceof HTMLElement) || el.localName !== def.name) throw new TypeError("The constructor of <" + def.name + "> returned something else");
    if (el.getAttributeNames().length || el.firstChild || el.parentNode) throw new DOMException("The constructor of <" + def.name + "> must not give its element attributes, children or a parent", 'NotSupportedError');
    return el;
  } catch (e) {
    reportError(e);
    var failed = reflectApply(nativeCreateElement, this, [name]);
    ceState(failed, 2);
    return failed;
  }
};

)JS"
R"JS(
// ---- IntersectionObserver and ResizeObserver. The browser has no rendering steps to hang them on yet, so both
// look at their targets on a timer for as long as there is something to watch.
var setIntervalOwn = G.setInterval, clearIntervalOwn = G.clearInterval;
var watchers = new Set(), watchTimer = 0;
function checkWatchers() {
  watchers.forEach(function (w) { try { w._check(); } catch (e) { reportError(e); } });
}
function watch(w) {
  watchers.add(w);
  if (!watchTimer) watchTimer = setIntervalOwn(checkWatchers, 100);
}
function unwatch(w) {
  if (w._targets.size) return;
  watchers.delete(w);
  if (!watchers.size) { clearIntervalOwn(watchTimer); watchTimer = 0; }
}
function rectOf(left, top, width, height) {
  return { x: left, y: top, left: left, top: top, width: width, height: height, right: left + width, bottom: top + height,
    toJSON: function () { return { x: left, y: top, width: width, height: height, top: top, left: left, right: left + width, bottom: top + height }; } };
}
function hidden(object, name, value) { Object.defineProperty(object, name, { value: value, writable: true }); }
function IntersectionObserverEntry() { throw new TypeError('Illegal constructor'); }
function ResizeObserverEntry() { throw new TypeError('Illegal constructor'); }
// rootMargin: one to four lengths in px or %, as in the CSS margin shorthand
function marginsOf(text) {
  var parts = String(text === undefined ? '0px' : text).trim().split(/\s+/);
  if (parts.length > 4 || parts[0] === '') throw new SyntaxError('rootMargin takes one to four lengths');
  var m = parts.map(function (p) {
    var found = /^(-?(?:\d+\.?\d*|\.\d+))(px|%)$/.exec(p);
    if (!found) throw new SyntaxError("rootMargin lengths are in pixels or percent, not '" + p + "'");
    return { n: +found[1], percent: found[2] === '%' };
  });
  return [m[0], m[1] || m[0], m[2] || m[0], m[3] || m[1] || m[0]];
}
class IntersectionObserver {
  constructor(callback, options) {
    if (typeof callback !== 'function') throw new TypeError('IntersectionObserver needs a callback function');
    options = options || {};
    var margins = marginsOf(options.rootMargin);
    var thresholds = (options.threshold === undefined ? [0] : [].concat(options.threshold)).map(Number);
    thresholds.forEach(function (t) { if (!(t >= 0 && t <= 1)) throw new RangeError('A threshold must be between 0 and 1'); });
    thresholds.sort(function (a, b) { return a - b; });
    this.root = options.root || null;
    this.rootMargin = margins.map(function (m) { return m.n + (m.percent ? '%' : 'px'); }).join(' ');
    this.thresholds = thresholds;
    hidden(this, '_callback', callback); hidden(this, '_margins', margins); hidden(this, '_targets', new Map()); hidden(this, '_queue', []);
  }
  observe(target) {
    if (!(target instanceof Element)) throw new TypeError('IntersectionObserver.observe needs an element');
    if (this._targets.has(target)) return;
    this._targets.set(target, { index: -1, intersecting: false });
    watch(this);
  }
  unobserve(target) { this._targets.delete(target); unwatch(this); }
  disconnect() { this._targets.clear(); this._queue = []; unwatch(this); }
  takeRecords() { var q = this._queue; this._queue = []; return q; }
  // "Run the update intersection observations steps" (Intersection Observer 3.2.7) for this observer
  _check() {
    var self = this, m = this._margins, time = performance.now(), left = 0, top = 0, right = G.innerWidth, bottom = G.innerHeight;
    if (this.root && this.root.nodeType === 1) { var rr = this.root.getBoundingClientRect(); left = rr.left; top = rr.top; right = rr.right; bottom = rr.bottom; }
    var w = right - left, h = bottom - top;
    top -= m[0].percent ? h * m[0].n / 100 : m[0].n; right += m[1].percent ? w * m[1].n / 100 : m[1].n;
    bottom += m[2].percent ? h * m[2].n / 100 : m[2].n; left -= m[3].percent ? w * m[3].n / 100 : m[3].n;
    this._targets.forEach(function (state, target) {
      var r = target.getBoundingClientRect(), rendered = target.isConnected && target.getClientRects().length > 0;
      var x0 = Math.max(r.left, left), y0 = Math.max(r.top, top), x1 = Math.min(r.right, right), y1 = Math.min(r.bottom, bottom);
      var intersecting = rendered && x1 >= x0 && y1 >= y0;  // edge-adjacent counts
      var area = r.width * r.height, ratio = !intersecting ? 0 : area > 0 ? Math.min(1, (x1 - x0) * (y1 - y0) / area) : 1;
      var index = 0;
      while (index < self.thresholds.length && self.thresholds[index] <= ratio) index++;
      if (index === state.index && intersecting === state.intersecting) return;
      state.index = index; state.intersecting = intersecting;
      var entry = Object.create(IntersectionObserverEntry.prototype);
      entry.time = time; entry.target = target; entry.isIntersecting = intersecting; entry.intersectionRatio = ratio; entry.isVisible = false;
      entry.boundingClientRect = rectOf(r.left, r.top, r.width, r.height);
      entry.rootBounds = rectOf(left, top, right - left, bottom - top);
      entry.intersectionRect = intersecting ? rectOf(x0, y0, x1 - x0, y1 - y0) : rectOf(0, 0, 0, 0);
      self._queue.push(entry);
    });
    if (this._queue.length) reflectApply(this._callback, this, [this.takeRecords(), this]);
  }
}
class ResizeObserver {
  constructor(callback) {
    if (typeof callback !== 'function') throw new TypeError('ResizeObserver needs a callback function');
    hidden(this, '_callback', callback); hidden(this, '_targets', new Map());
  }
  observe(target) {
    if (!(target instanceof Element)) throw new TypeError('ResizeObserver.observe needs an element');
    this._targets.set(target, { width: 0, height: 0 });  // the size last reported (Resize Observer 3.3)
    watch(this);
  }
  unobserve(target) { this._targets.delete(target); unwatch(this); }
  disconnect() { this._targets.clear(); unwatch(this); }
  _check() {
    var entries = [];
    this._targets.forEach(function (state, target) {
      var r = target.getBoundingClientRect();
      if (r.width === state.width && r.height === state.height) return;
      state.width = r.width; state.height = r.height;
      var entry = Object.create(ResizeObserverEntry.prototype), size = [{ inlineSize: r.width, blockSize: r.height }];
      entry.target = target; entry.contentRect = rectOf(0, 0, r.width, r.height);
      entry.borderBoxSize = size; entry.contentBoxSize = size; entry.devicePixelContentBoxSize = size;
      entries.push(entry);
    });
    if (entries.length) reflectApply(this._callback, this, [entries, this]);
  }
}

// ---- scrollTop (CSSOM View): the scroll event is not fired from inside the setter but in a task of its own, once
// for however many times the element scrolled until then
var scrollTopOf = G.__scrollTop;  // scrollTopOf(element[, offset]): reads, or scrolls and says whether it moved
delete G.__scrollTop;
var scrollEventsOwed = new Set();
Object.defineProperty(Element.prototype, 'scrollTop', {
  get: function () { return scrollTopOf(this); },
  set: function (y) {
    y = +y;
    if (!scrollTopOf(this, isFinite(y) ? y : 0)) return;
    var target = this;
    if (scrollEventsOwed.has(target)) return;
    scrollEventsOwed.add(target);
    setTimeout(function () { scrollEventsOwed.delete(target); target.dispatchEvent(new Event('scroll')); }, 0);
  },
  enumerable: true, configurable: true
});

)JS"
R"JS(
// ---- the Navigation API (HTML 7.2.6): window.navigation over this document's session history entries. The native
// side (G.__navigation) keeps the entries with their keys, ids and navigation API state, and tells this side when
// the browser itself navigates, so that the navigate event can be cancelled or intercepted.
var navNative = G.__navigation;
delete G.__navigation;
function makeEvent(proto, type, init, fields) {
  var e = new Event(type, { bubbles: false, cancelable: !!(init && init.cancelable) });
  Object.setPrototypeOf(e, proto);
  for (var k in fields) Object.defineProperty(e, k, { value: fields[k], enumerable: true, configurable: true });
  return e;
}
function NavigationHistoryEntry() { throw new TypeError('Illegal constructor'); }
NavigationHistoryEntry.prototype = Object.create(EventTarget.prototype, {
  constructor: { value: NavigationHistoryEntry, writable: true, configurable: true },
  url: { get: function () { return this._e[0]; }, configurable: true, enumerable: true },
  key: { get: function () { return this._e[1]; }, configurable: true, enumerable: true },
  id: { get: function () { return this._e[2]; }, configurable: true, enumerable: true },
  index: { get: function () { return this._i; }, configurable: true, enumerable: true },
  sameDocument: { get: function () { return true; }, configurable: true, enumerable: true },
  getState: { value: function getState() { var s = this._e[3]; return s === undefined ? undefined : structuredClone(s); }, writable: true, configurable: true }
});
var entryObjects = new Map();
function entryAt(i, data) {
  var o = entryObjects.get(data[2]);
  if (!o) { o = Object.create(NavigationHistoryEntry.prototype); o.ondispose = null; entryObjects.set(data[2], o); }
  o._i = i; o._e = data;
  return o;
}
function currentEntry() { var list = navNative.entries(), i = navNative.index(); return entryAt(i, list[i]); }
function NavigationDestination() { throw new TypeError('Illegal constructor'); }
NavigationDestination.prototype = {
  constructor: NavigationDestination,
  getState: function getState() { return this._state === undefined ? undefined : structuredClone(this._state); }
};
function destination(url, entry, state) {
  var d = Object.create(NavigationDestination.prototype);
  d.url = url; d.key = entry ? entry.key : ''; d.id = entry ? entry.id : ''; d.index = entry ? entry.index : -1;
  d.sameDocument = !!entry || sameDocumentUrl(url); d._state = state;
  return d;
}
function NavigateEvent(type, init) {
  if (!new.target) throw new TypeError("Constructor NavigateEvent requires 'new'");
  init = init || {};
  var e = makeEvent(NavigateEvent.prototype, type, init, {
    navigationType: init.navigationType || 'push', destination: init.destination, canIntercept: !!init.canIntercept,
    userInitiated: !!init.userInitiated, hashChange: !!init.hashChange, signal: init.signal || new AbortController().signal,
    formData: init.formData || null, downloadRequest: init.downloadRequest == null ? null : String(init.downloadRequest),
    info: init.info, hasUAVisualTransition: !!init.hasUAVisualTransition, sourceElement: init.sourceElement || null });
  e._handlers = []; e._intercepted = false;
  return e;
}
NavigateEvent.prototype = Object.create(Event.prototype, {
  constructor: { value: NavigateEvent, writable: true, configurable: true },
  intercept: { value: function intercept(options) {
    if (!this.canIntercept) throw new DOMException('This navigation cannot be intercepted', 'SecurityError');
    if (!this._dispatching) throw new DOMException('intercept() must be called while the navigate event is dispatched', 'InvalidStateError');
    this._intercepted = true;
    if (options && typeof options.handler === 'function') this._handlers.push(options.handler);
  }, writable: true, configurable: true },
  scroll: { value: function scroll() {}, writable: true, configurable: true }
});
function NavigationCurrentEntryChangeEvent(type, init) {
  if (!new.target) throw new TypeError("Constructor NavigationCurrentEntryChangeEvent requires 'new'");
  init = init || {};
  return makeEvent(NavigationCurrentEntryChangeEvent.prototype, type, init, { navigationType: init.navigationType == null ? null : init.navigationType, from: init.from });
}
NavigationCurrentEntryChangeEvent.prototype = Object.create(Event.prototype, { constructor: { value: NavigationCurrentEntryChangeEvent, writable: true, configurable: true } });
function NavigationTransition() { throw new TypeError('Illegal constructor'); }
function Navigation() { throw new TypeError('Illegal constructor'); }
Navigation.prototype = Object.create(EventTarget.prototype, {
  constructor: { value: Navigation, writable: true, configurable: true },
  entries: { value: function entries() { return navNative.entries().map(function (e, i) { return entryAt(i, e); }); }, writable: true, configurable: true },
  currentEntry: { get: function () { return currentEntry(); }, configurable: true, enumerable: true },
  canGoBack: { get: function () { return navNative.index() > 0; }, configurable: true, enumerable: true },
  canGoForward: { get: function () { return navNative.index() < navNative.entries().length - 1; }, configurable: true, enumerable: true },
  updateCurrentEntry: { value: function updateCurrentEntry(options) {
    if (!options || !('state' in options)) throw new TypeError("updateCurrentEntry: 'state' is required");
    navNative.setState(structuredClone(options.state));
    var from = lastCurrent;
    lastCurrent = currentEntry();
    navigation.dispatchEvent(new NavigationCurrentEntryChangeEvent('currententrychange', { navigationType: null, from: from }));
  }, writable: true, configurable: true },
  navigate: { value: function navigate(url, options) {
    options = options || {};
    try { url = new URL(String(url), document.baseURI).href; } catch (e) { return failed(new DOMException('Invalid URL', 'SyntaxError')); }
    var state = options.state === undefined ? undefined : structuredClone(options.state);
    // "auto" replaces the entry for the same URL, and while the document is still loading (HTML 7.4.2.2)
    var mode = options.history === 'replace' || (options.history !== 'push' && (url === location.href || document.readyState !== 'complete')) ? 'replace' : 'push';
    if (url.split('#')[0] !== location.href.split('#')[0] && /^javascript:/i.test(url)) mode = 'replace';
    return run(mode, url, state, options.info, function (r) {
      if (r.intercepted) { navNative.commit(url, state, mode === 'replace'); return 'done'; }
      navNative.go(url, mode === 'replace');  // a fragment navigation, or another document
      return sameDocumentUrl(url) ? 'later' : 'away';
    });
  }, writable: true, configurable: true },
  reload: { value: function reload(options) {
    options = options || {};
    var state = 'state' in options ? structuredClone(options.state) : currentEntry().getState();
    return run('reload', location.href, state, options.info, function (r) {
      if (r.intercepted) { navNative.setState(state); return 'done'; }
      navNative.reload();
      return 'away';
    });
  }, writable: true, configurable: true },
  traverseTo: { value: function traverseTo(key, options) {
    var list = navNative.entries(), at = navNative.index(), to = -1;
    for (var i = 0; i < list.length; ++i) if (list[i][1] === key) to = i;
    if (to < 0) return failed(new DOMException('No entry with that key', 'InvalidStateError'));
    if (to === at) { var e = currentEntry(); return { committed: Promise.resolve(e), finished: Promise.resolve(e) }; }
    var target = entryAt(to, list[to]);
    var r = fireNavigate('traverse', target.url, target, target.getState(), options && options.info, true, false);
    if (r.canceled) return failed(new DOMException('The navigation was cancelled', 'AbortError'));
    pending = r;
    navNative.traverse(to - at);
    var settled = settle(r);
    return { committed: settled.committed, finished: settled.finished };
  }, writable: true, configurable: true },
  back: { value: function back(options) {
    var at = navNative.index();
    if (at === 0) return failed(new DOMException('Cannot go back', 'InvalidStateError'));
    return this.traverseTo(navNative.entries()[at - 1][1], options);
  }, writable: true, configurable: true },
  forward: { value: function forward(options) {
    var list = navNative.entries(), at = navNative.index();
    if (at >= list.length - 1) return failed(new DOMException('Cannot go forward', 'InvalidStateError'));
    return this.traverseTo(list[at + 1][1], options);
  }, writable: true, configurable: true }
});
var navigation = Object.create(Navigation.prototype);
navigation.onnavigate = navigation.onnavigatesuccess = navigation.onnavigateerror = navigation.oncurrententrychange = null;
navigation.transition = null;
var lastCurrent = currentEntry();
navigation.activation = { entry: lastCurrent, from: null, navigationType: 'push' };
var pending = null;  // a navigation whose commit the browser carries out: its handlers run once it is committed
var ongoing = null;  // the navigation whose navigatesuccess or navigateerror has not come yet (HTML 7.2.6.10)
function navigateError(r, error) {
  if (navigation.transition && navigation.transition === r.transition) navigation.transition = null;
  var ev = new Event('navigateerror');
  Object.defineProperty(ev, 'error', { value: error, enumerable: true });
  Object.defineProperty(ev, 'message', { value: String(error && error.message || error), enumerable: true });
  navigation.dispatchEvent(ev);
}
// A new navigation aborts the one still under way: its signal, navigateerror, and its finished promise
function abortOngoing() {
  var r = ongoing;
  ongoing = null;
  if (!r || r.settled) return;
  r.settled = true;
  var error = new DOMException('The navigation was aborted', 'AbortError');
  r.controller.abort(error);
  navigateError(r, error);
  if (r.reject) r.reject(error);
}
function failed(error) {
  var p = Promise.reject(error), q = Promise.reject(error);
  p.catch(function () {}); q.catch(function () {});
  return { committed: p, finished: q };
}
function sameDocumentUrl(url) { return url.split('#')[0] === location.href.split('#')[0] && url.indexOf('#') >= 0; }
// The navigate event (HTML 7.4.2.3, "inner navigate event firing algorithm")
function fireNavigate(type, url, entry, state, info, cancelable, user) {
  abortOngoing();
  var controller = new AbortController();
  var ev = new NavigateEvent('navigate', {
    navigationType: type, destination: destination(url, entry, state), cancelable: cancelable, userInitiated: user,
    canIntercept: navNative.canRewrite(url), hashChange: type !== 'traverse' && type !== 'reload' && sameDocumentUrl(url) && url !== location.href,
    info: info, signal: controller.signal });
  ev._dispatching = true;
  var go = navigation.dispatchEvent(ev);
  ev._dispatching = false;
  var r = { canceled: !go && ev.cancelable, intercepted: ev._intercepted, handlers: ev._handlers, type: type, controller: controller };
  if (r.canceled) {
    var error = new DOMException('The navigation was cancelled', 'AbortError');
    controller.abort(error);
    r.settled = true;
    navigateError(r, error);
  } else ongoing = r;
  return r;
}
function entryChanged(type) {
  var from = lastCurrent;
  lastCurrent = currentEntry();
  if (from === lastCurrent && type !== 'reload') return;
  navigation.dispatchEvent(new NavigationCurrentEntryChangeEvent('currententrychange', { navigationType: type, from: from }));
}
// After the commit: the intercepting handlers, then navigatesuccess or navigateerror
function settle(r) {
  var commit, done, fail;
  var committed = new Promise(function (res) { commit = res; });
  var finished = new Promise(function (res, rej) { done = res; fail = rej; });
  finished.catch(function () {});
  r.reject = fail;
  r.onCommit = function () {
    var entry = currentEntry();
    commit(entry);
    var results = r.handlers.map(function (h) { try { return Promise.resolve(h()); } catch (e) { return Promise.reject(e); } });
    var all = Promise.all(results);
    var transition = Object.create(NavigationTransition.prototype);
    transition.navigationType = r.type; transition.from = r.from; transition.finished = all.then(function () {});
    transition.finished.catch(function () {});
    navigation.transition = transition;
    r.transition = transition;
    all.then(function () {
      if (r.settled) return;
      r.settled = true;
      if (ongoing === r) ongoing = null;
      if (navigation.transition === transition) navigation.transition = null;
      navigation.dispatchEvent(new Event('navigatesuccess'));
      done(entry);
    }, function (error) {
      if (r.settled) return;
      r.settled = true;
      if (ongoing === r) ongoing = null;
      navigateError(r, error);
      fail(error);
    });
  };
  return { committed: committed, finished: finished };
}
// A navigation the page asked for: 'done' when commitFn committed it here, 'later' when the browser will (the
// changed hook then finishes it), 'away' when another document is coming
function run(type, url, state, info, commitFn) {
  var target = type === 'reload' ? currentEntry() : null;
  var r = fireNavigate(type, url, target, state, info, true, false);
  if (r.canceled) return failed(new DOMException('The navigation was cancelled', 'AbortError'));
  r.from = lastCurrent;
  var settled = settle(r);
  var how = commitFn(r);
  if (how === 'done') { entryChanged(type); r.onCommit(); }
  else if (how === 'later') pending = r;
  return how === 'away' ? { committed: new Promise(function () {}), finished: new Promise(function () {}) } : settled;
}
navNative.hooks({
  // the browser is about to navigate (a link, a location change, a form): 0 go on, 1 cancelled, 2 intercepted
  before: function (url, type, user) {
    var traverse = type === 'traverse';
    var r = fireNavigate(type, url, null, undefined, undefined, !traverse, !!user);
    if (r.canceled) return 1;
    r.from = lastCurrent;
    settle(r);
    if (r.intercepted && !traverse && !sameDocumentUrl(url)) {
      navNative.commit(url, undefined, type === 'replace');
      entryChanged(type);
      r.onCommit();
      return 2;
    }
    pending = r;
    return 0;
  },
  // history.pushState() or replaceState(): true when cancelled
  history: function (url, type) {
    var r = fireNavigate(type, url, null, undefined, undefined, true, false);
    if (r.canceled) return true;
    r.from = lastCurrent;
    settle(r);
    pending = r;
    return false;
  },
  // the current entry changed without a load: currententrychange, then what intercepted the navigation
  changed: function (type) {
    var r = pending;
    pending = null;
    entryChanged(type);
    if (r && r.onCommit) r.onCommit();
  }
});
Object.defineProperty(G, 'navigation', { get: function () { return navigation; }, configurable: true, enumerable: true });
)JS"
R"JS(
var exported = { IntersectionObserver: IntersectionObserver, IntersectionObserverEntry: IntersectionObserverEntry, ResizeObserver: ResizeObserver,
  ResizeObserverEntry: ResizeObserverEntry, CSSStyleSheet: CSSStyleSheet, DOMException: DOMException, EventTarget: EventTarget, AbortController: AbortController, AbortSignal: AbortSignal, URL: URL, URLSearchParams: URLSearchParams,
  Blob: Blob, File: File, FormData: FormData, Headers: Headers, Request: Request, Response: Response, fetch: fetch, XMLHttpRequest: XMLHttpRequest,
  NodeFilter: NodeFilter, TreeWalker: TreeWalker, MessageChannel: MessageChannel, DOMParser: DOMParser, XMLSerializer: XMLSerializer,
  Navigation: Navigation, NavigateEvent: NavigateEvent, NavigationHistoryEntry: NavigationHistoryEntry, NavigationDestination: NavigationDestination,
  NavigationTransition: NavigationTransition, NavigationCurrentEntryChangeEvent: NavigationCurrentEntryChangeEvent };
for (var name of Object.keys(exported)) Object.defineProperty(G, name, { value: exported[name], writable: true, configurable: true, enumerable: false });
G.webkitURL = URL;
})();
)JS";

}  // namespace tb
