// Web APIs that are written in JavaScript on top of the native DOM and network primitives. This text is run
// once for every page that has scripts, before any of the page's own code.
#pragma once

namespace tb {

static const char kScriptPrelude[] = R"JS((function () {
'use strict';
var G = globalThis;
// (the prelude's own references: a worker's scripts see no window or document, while this code still uses them)
var document = G.document, window = G.window;
var netSync = G.__netSync, netAbort = G.__netAbort, parseUrl = G.__url;
delete G.__netSync; delete G.__netAbort; delete G.__url;
// A document sandboxed without allow-same-origin has an opaque origin of its own (HTML 7.1.5): `self.origin` is
// "null", whatever its URL's origin (location.origin) is
var opaqueOrigin = ((G.__sandbox | 0) & 16) !== 0, documentOrigin = G.__origin;
delete G.__sandbox; delete G.__origin;
delete G.SharedArrayBuffer;  // only for cross-origin isolated pages, which do not exist here yet

class DOMException extends Error {
  constructor(message, name) { super(message); this.name = name || 'Error'; this.code = 0; }
}
G.__domException(DOMException);  // what the engine's own DOM code throws
delete G.__domException;

// ---- event targets that are not DOM nodes (XMLHttpRequest, AbortSignal, MessagePort...)
// DOM 2.7: listeners are kept per type, once each for a callback and capture; options once, passive and signal
var isEvent = G.__isEvent;  // (an Event of any window)
delete G.__isEvent;
var listenerLists = new WeakMap(), immediatelyStopped = new WeakSet(), propagationStopped = new WeakSet(), listenerThrew = new WeakSet();
var nativeStopImmediate = Event.prototype.stopImmediatePropagation, nativeStopPropagation = Event.prototype.stopPropagation;
Event.prototype.stopImmediatePropagation = function () { immediatelyStopped.add(this); propagationStopped.add(this); return nativeStopImmediate.call(this); };
Event.prototype.stopPropagation = function () { propagationStopped.add(this); return nativeStopPropagation.call(this); };
function flattenOptions(options) { return typeof options === 'boolean' ? options : !!(options && options.capture); }
// Targets kept alive while they have listeners, as an event can come to them at any time with nothing else holding
// them (a MediaQueryList): listenedTargets holds those of them that have any now
var keptWhileListened = new WeakSet(), listenedTargets = new Set();
function noteListeners(target) {
  if (!keptWhileListened.has(target)) return;
  var map = listenerLists.get(target), any = false;
  if (map) for (var list of map.values()) if (list.length) { any = true; break; }
  if (any) listenedTargets.add(target); else listenedTargets.delete(target);
}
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
    noteListeners(this);
    if (signal) { var self = this; signal.addEventListener('abort', function () { self.removeEventListener(type, callback, { capture: capture }); }); }
  }
  removeEventListener(type, callback, options) {
    var capture = flattenOptions(options), map = listenerLists.get(this), list = map && map.get(String(type));
    if (!list) return;
    for (var i = 0; i < list.length; i++)
      if (list[i].callback === callback && list[i].capture === capture) { list[i].removed = true; list.splice(i, 1); noteListeners(this); return; }
  }
  // DOM 2.9: the path is this target and each "get the parent" (_parentFor) of the one before; capture listeners
  // run from the top down to the target, then the target's, then on the way back up when the event bubbles
  dispatchEvent(e) {
    if (!isEvent(e)) throw new TypeError("Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
    var path = [this];
    for (var p = this._parentFor && this._parentFor(e); p; p = p._parentFor && p._parentFor(e)) path.push(p);
    e.target = this;
    for (var i = path.length - 1; i > 0 && !propagationStopped.has(e); i--) invokeListeners(path[i], e, 1);
    if (!propagationStopped.has(e)) invokeListeners(this, e, 2);
    if (e.bubbles) for (var j = 1; j < path.length && !propagationStopped.has(e); j++) invokeListeners(path[j], e, 3);
    e.eventPhase = 0;
    e.currentTarget = null;
    return !e.defaultPrevented;
  }
}
var swapCurrentEvent;  // (the engine's: makes an event the window's current one, giving back the one before)
// trustEvent(e, trusted = true): e, its isTrusted set: true for one the browser fires. browserDispatch(target, e):
// dispatches one the browser fires (DOM 2.9, dispatch), trusted, past whatever the page did to dispatchEvent; the
// browser's events go through it, for dispatchEvent() makes an event untrusted.
var trustEvent = G.__trustEvent, browserDispatch;
delete G.__trustEvent;
function invokeListeners(target, e, phase) {
  e.currentTarget = target;
  e.eventPhase = phase;
  var before = swapCurrentEvent(e);  // (DOM 2.10, inner invoke: window.event while the listeners run)
  try { invokeListenersNow(target, e, phase); } finally { swapCurrentEvent(before); }
}
function invokeListenersNow(target, e, phase) {
  var map = listenerLists.get(target), list = map && map.get(e.type);
  // (a handler that eventHandler() made is among the listeners, in its place; one kept as a plain property comes first)
  var h = phase === 1 || (list && list.some(function (l) { return l.handler; })) ? null : target['on' + e.type];
  if (typeof h === 'function') { try { if (h.call(target, e) === false) e.preventDefault(); } catch (err) { listenerThrew.add(e); reportException(err); } }
  if (list)
    for (var l of list.slice()) {
      if (l.removed || immediatelyStopped.has(e) || (phase === 1 && !l.capture) || (phase === 3 && l.capture)) continue;
      if (l.once) target.removeEventListener(e.type, l.callback, { capture: l.capture });
      try {
        if (typeof l.callback === 'function') l.callback.call(target, e);
        else {
          var he = l.callback.handleEvent;
          if (typeof he !== 'function') throw new TypeError("'handleEvent' property of event listener should be a function");
          he.call(l.callback, e);
        }
      } catch (err) { listenerThrew.add(e); reportException(err); }
    }
}
// (DOM 2.9, inner invoke: report the exception; the browser's own report, which no page's reportError replaces)
function reportException(err) { if (typeof reportError === 'function') reportError(err); else console.error(err); }
// An event handler IDL attribute (HTML 8.1.8.1) of an interface made here: its listener joins the target's list when
// the handler is first set and leaves it when the handler is null, so it runs in that place among the listeners
var handlerValues = new WeakMap();
function eventHandler(proto, name) {
  var type = name.slice(2);
  Object.defineProperty(proto, name, {
    get: function () { var v = handlerValues.get(this); return (v && v[name]) || null; },
    set: function (f) {
      var v = handlerValues.get(this);
      if (!v) handlerValues.set(this, v = {});
      f = (typeof f === 'function' || (typeof f === 'object' && f !== null)) ? f : null;  // (WebIDL: a non-object is null)
      var had = !!v[name];
      v[name] = f;
      var map = listenerLists.get(this);
      if (!map) listenerLists.set(this, map = new Map());
      if (!map.has(type)) map.set(type, []);
      var list = map.get(type);
      if (f && !had)
        list.push({ capture: false, once: false, passive: false, removed: false, handler: true,
                    callback: function (e) { var h = v[name]; if (typeof h === 'function' && h.call(this, e) === false) e.preventDefault(); } });
      if (!f && had)
        for (var i = 0; i < list.length; i++) if (list[i].handler) { list[i].removed = true; list.splice(i, 1); break; }
      noteListeners(this);
    },
    enumerable: true, configurable: true
  });
}
)JS"
R"JS(
// Nodes and the window inherit EventTarget's operations (DOM 2.7) like every other target, but the engine keeps
// their listeners, since it fires their events: the operations hand those targets over to it.
// Window.prototype, above the window's named properties (WindowProperties, HTML 7.2.2.3), above EventTarget.prototype
var windowNamesObject = G.__windowNames;
delete G.__windowNames;
Object.setPrototypeOf(windowNamesObject, EventTarget.prototype);
var windowProto = Object.create(windowNamesObject);
Object.setPrototypeOf(G, windowProto);
Object.setPrototypeOf(Node.prototype, EventTarget.prototype);
Object.setPrototypeOf(Node, EventTarget);
(function () {
  var engine = G.__domEvents, P = EventTarget.prototype;
  delete G.__domEvents;
  swapCurrentEvent = engine.swapCurrentEvent;
  var own = { add: P.addEventListener, remove: P.removeEventListener, dispatch: P.dispatchEvent };
  function inEngine(target) { return target === undefined || target === null || engine.isTarget(target); }
  var operations = {
    addEventListener(type, callback) {
      var options = arguments[2];
      if (!inEngine(this)) return own.add.call(this, type, callback, options);
      var signal = options && typeof options === 'object' ? options.signal : undefined;
      if (signal && signal.aborted) return;
      engine.addEventListener.call(this, type, callback, options);
      if (signal && callback) {
        var target = this == null ? G : this;
        signal.addEventListener('abort', function () { engine.removeEventListener.call(target, type, callback, options); });
      }
    },
    removeEventListener(type, callback) {
      var options = arguments[2];
      return inEngine(this) ? engine.removeEventListener.call(this, type, callback, options) : own.remove.call(this, type, callback, options);
    },
    // (DOM 2.7: an event being dispatched cannot be dispatched again; one a script dispatches is not trusted)
    dispatchEvent(event) {
      if (isEvent(event) && event.eventPhase !== 0)
        throw new DOMException("Failed to execute 'dispatchEvent' on 'EventTarget': The event is already being dispatched.", 'InvalidStateError');
      trustEvent(event, false);
      return inEngine(this) ? engine.dispatchEvent.call(this, event) : own.dispatch.call(this, event);
    }
  };
  for (var name of Object.keys(operations)) Object.defineProperty(P, name, { value: operations[name], writable: true, enumerable: true, configurable: true });
  browserDispatch = function (target, event) {
    trustEvent(event);
    return inEngine(target) ? engine.dispatchEvent.call(target, event) : own.dispatch.call(target, event);
  };
  engine.setBrowserDispatch(browserDispatch);
})();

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
    browserDispatch(s, new Event('abort'));
  }
}

// ---- URL and URLSearchParams (URL Standard 6), on the URL parser of url.cpp
var urlSet = G.__urlSet; delete G.__urlSet;
// A WebIDL USVString: a symbol cannot be one, and a lone surrogate becomes U+FFFD
function usv(v) { return domString(v).toWellFormed(); }
// A WebIDL DOMString: what ToString gives, which a symbol cannot be
function domString(v) { if (typeof v === 'symbol') throw new TypeError('Cannot convert a Symbol value to a string'); return String(v); }
function needArgs(args, n, what) { if (args.length < n) throw new TypeError('Failed to execute ' + what + ': ' + n + ' argument' + (n > 1 ? 's' : '') + ' required, but only ' + args.length + ' present.'); }
// application/x-www-form-urlencoded (5.1, 5.2): bytes not ASCII alphanumerics, *, -, . or _ are percent-encoded and a
// space is +; parsing splits on &, then at the first =, turns + into a space and percent-decodes the UTF-8 bytes,
// decoding what is not UTF-8 as U+FFFD
function formEncode(s) { return encodeURIComponent(s).replace(/%20/g, '+').replace(/[!'()~]/g, function (c) { return '%' + c.charCodeAt(0).toString(16).toUpperCase(); }); }
function formDecode(s) {
  s = s.replace(/\+/g, ' ');
  if (s.indexOf('%') < 0) return s;
  var bytes = new TextEncoder().encode(s), out = new Uint8Array(bytes.length), n = 0;
  var hex = function (b) { return b >= 48 && b <= 57 ? b - 48 : b >= 65 && b <= 70 ? b - 55 : b >= 97 && b <= 102 ? b - 87 : -1; };
  for (var i = 0; i < bytes.length; i++) {
    if (bytes[i] === 37 && i + 2 < bytes.length && hex(bytes[i + 1]) >= 0 && hex(bytes[i + 2]) >= 0) { out[n++] = hex(bytes[i + 1]) * 16 + hex(bytes[i + 2]); i += 2; }
    else out[n++] = bytes[i];
  }
  return new TextDecoder('utf-8', { ignoreBOM: true }).decode(out.subarray(0, n));
}
function formParse(s) {
  var list = [];
  for (var part of s.split('&')) { if (!part) continue; var i = part.indexOf('='); list.push(i < 0 ? [formDecode(part), ''] : [formDecode(part.slice(0, i)), formDecode(part.slice(i + 1))]); }
  return list;
}
class URLSearchParams {
  // init: a sequence of pairs, a record, or a string (with one leading ? dropped)
  constructor(init) {
    this._l = []; this._url = null;
    if (init === undefined) return;
    if (init !== null && (typeof init === 'object' || typeof init === 'function')) {
      var iter = init[Symbol.iterator];
      if (iter !== undefined && iter !== null) {
        if (typeof iter !== 'function') throw new TypeError("Failed to construct 'URLSearchParams': The object's [Symbol.iterator] is not a function.");
        for (var pair of init) {
          if (pair === null || (typeof pair !== 'object' && typeof pair !== 'function')) throw new TypeError("Failed to construct 'URLSearchParams': The provided value cannot be converted to a sequence.");
          var inner = Array.from(pair);
          if (inner.length !== 2) throw new TypeError("Failed to construct 'URLSearchParams': Sequence initializer must only contain pair elements");
          this._l.push([usv(inner[0]), usv(inner[1])]);
        }
      } else {
        for (var k of Reflect.ownKeys(init)) {
          var d = Object.getOwnPropertyDescriptor(init, k);
          if (d && d.enumerable) this._l.push([usv(k), usv(init[k])]);
        }
      }
      return;
    }
    var s = usv(init);
    this._l = formParse(s[0] === '?' ? s.slice(1) : s);
  }
  // the update steps: the URL's query becomes the serialization (none when it is empty)
  _update() { if (this._url) this._url._set(7, this.toString()); }
  append(name, value) { needArgs(arguments, 2, "'append' on 'URLSearchParams'"); this._l.push([usv(name), usv(value)]); this._update(); }
  delete(name, value) {
    needArgs(arguments, 1, "'delete' on 'URLSearchParams'");
    name = usv(name); if (value !== undefined) value = usv(value);
    this._l = this._l.filter(function (p) { return !(p[0] === name && (value === undefined || p[1] === value)); });
    this._update();
  }
  get(name) { needArgs(arguments, 1, "'get' on 'URLSearchParams'"); name = usv(name); var p = this._l.find(function (p) { return p[0] === name; }); return p ? p[1] : null; }
  getAll(name) { needArgs(arguments, 1, "'getAll' on 'URLSearchParams'"); name = usv(name); return this._l.filter(function (p) { return p[0] === name; }).map(function (p) { return p[1]; }); }
  has(name, value) {
    needArgs(arguments, 1, "'has' on 'URLSearchParams'");
    name = usv(name); if (value !== undefined) value = usv(value);
    return this._l.some(function (p) { return p[0] === name && (value === undefined || p[1] === value); });
  }
  set(name, value) {  // (the first pair of that name takes the value, in its place; the others go)
    needArgs(arguments, 2, "'set' on 'URLSearchParams'");
    name = usv(name); value = usv(value);
    var i = this._l.findIndex(function (p) { return p[0] === name; });
    if (i < 0) this._l.push([name, value]);
    else { this._l[i] = [name, value]; this._l = this._l.filter(function (p, j) { return j <= i || p[0] !== name; }); }
    this._update();
  }
  sort() { this._l.sort(function (a, b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; }); this._update(); }  // (stable, by code units)
  forEach(f, t) { for (var i = 0; i < this._l.length; i++) f.call(t, this._l[i][1], this._l[i][0], this); }
  keys() { return this._l.map(function (p) { return p[0]; })[Symbol.iterator](); }
  values() { return this._l.map(function (p) { return p[1]; })[Symbol.iterator](); }
  entries() { return this._l.map(function (p) { return [p[0], p[1]]; })[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
  get size() { return this._l.length; }
  toString() { return this._l.map(function (p) { return formEncode(p[0]) + '=' + formEncode(p[1]); }).join('&'); }
}
// _p, the parts of the URL: 0 href, 1 protocol, 2 username, 3 password, 4 host, 5 hostname, 6 port, 7 pathname,
// 8 search, 9 hash, 10 origin. A setter changes the URL record with a state override in url.cpp (_set, whose numbers
// are Url::Part's: protocol, username, password, host, hostname, port, pathname, search, hash).
function urlFromParts(p) { var u = Object.create(URL.prototype); Object.defineProperties(u, { _p: { value: p, writable: true }, _q: { value: null, writable: true } }); return u; }
class URL {
  constructor(url, base) {
    needArgs(arguments, 1, "'URL'");
    var p = parseUrl(usv(url), base === undefined ? undefined : usv(base));
    if (!p) throw new TypeError("Failed to construct 'URL': Invalid URL");
    Object.defineProperties(this, { _p: { value: p, writable: true }, _q: { value: null, writable: true } });
  }
  _set(which, value) { var p = urlSet(this._p[0], which, value); if (p) this._p = p; }
  _searchChanged() { if (this._q) this._q._l = formParse(this._p[8].slice(1)); }
  get href() { return this._p[0]; }
  set href(v) { var p = parseUrl(usv(v)); if (!p) throw new TypeError("Failed to set the 'href' property on 'URL': Invalid URL"); this._p = p; this._searchChanged(); }
  get origin() { return this._p[10]; }
  get protocol() { return this._p[1]; }
  set protocol(v) { this._set(0, usv(v)); }
  get username() { return this._p[2]; }
  set username(v) { this._set(1, usv(v)); }
  get password() { return this._p[3]; }
  set password(v) { this._set(2, usv(v)); }
  get host() { return this._p[4]; }
  set host(v) { this._set(3, usv(v)); }
  get hostname() { return this._p[5]; }
  set hostname(v) { this._set(4, usv(v)); }
  get port() { return this._p[6]; }
  set port(v) { this._set(5, usv(v)); }
  get pathname() { return this._p[7]; }
  set pathname(v) { this._set(6, usv(v)); }
  get search() { return this._p[8]; }
  set search(v) { this._set(7, usv(v)); this._searchChanged(); }
  get hash() { return this._p[9]; }
  set hash(v) { this._set(8, usv(v)); }
  get searchParams() {  // ([SameObject]: made on first use, from the query as it is then)
    if (!this._q) { this._q = new URLSearchParams(this._p[8].slice(1)); this._q._url = this; }
    return this._q;
  }
  toString() { return this._p[0]; }
  toJSON() { return this._p[0]; }
  static parse(url, base) { needArgs(arguments, 1, "'parse' on 'URL'"); var p = parseUrl(usv(url), base === undefined ? undefined : usv(base)); return p ? urlFromParts(p) : null; }
  static canParse(url, base) { needArgs(arguments, 1, "'canParse' on 'URL'"); return !!parseUrl(usv(url), base === undefined ? undefined : usv(base)); }
}

)JS"
R"JS(
// ---- Blob and File (File API 3, 4): a byte sequence and its type, and a File's name and last modified time, kept
// internal. Their bytes never change once made, so slices and bodies share them; what script is handed is a copy.
// A file the user chose in a picker is read when its bytes are first needed, through its handle, as the file is then.
var blobState = new WeakMap(), internalBlob = {};
var fileBytes = G.__fileBytes, fileState = G.__fileState, multipart = G.__multipart;
delete G.__fileBytes; delete G.__fileState; delete G.__multipart;
function blobOf(b) {  // (Blob's brand check: its state, or a TypeError)
  var s = blobState.get(b);
  if (!s) throw new TypeError('Illegal invocation');
  return s;
}
function fileOf(f) {
  var s = blobOf(f);
  if (s.name === undefined) throw new TypeError('Illegal invocation');
  return s;
}
function blobBytes(b) {
  var s = blobOf(b);
  if (!s.bytes) s.bytes = new Uint8Array(s.read());
  return s.bytes;
}
// A Blob, or a File when file gives its name and lastModified, whose type is the one given (as a response's, which
// the constructors would lowercase)
function makeBlob(bytes, type, file) {
  var b = Object.create((file ? File : Blob).prototype);
  blobState.set(b, { bytes: bytes, size: bytes.length, type: type, name: file ? file.name : undefined, lastModified: file ? file.lastModified : undefined });
  return b;
}
function chosenFile(c) {  // ([handle, name, size, last modified, type])
  var f = Object.create(File.prototype);
  blobState.set(f, { bytes: null, read: function () { return fileBytes(c[0]); }, size: c[2], type: c[4], name: c[1], lastModified: c[3] });
  return f;
}
// A type as the constructors and slice() take it: ASCII lowercased, or empty when it is not all printable ASCII
function blobType(t) { return /^[\x20-\x7e]*$/.test(t) ? asciiLower(t) : ''; }
// WebIDL: sequence<BlobPart>, each a (BufferSource or Blob or USVString)
function blobParts(v, fail) {
  if (v === null || (typeof v !== 'object' && typeof v !== 'function')) throw new TypeError(fail + 'The provided value cannot be converted to a sequence.');
  var method = v[Symbol.iterator];
  if (typeof method !== 'function') throw new TypeError(fail + "The object must have a callable @@iterator property.");
  return sequenceFrom(v, method, function (part) {
    if (blobState.has(part)) return part;
    if (ArrayBuffer.isView(part)) {
      if (!brand(abLength, part.buffer)) throw new TypeError(fail + 'The provided ArrayBufferView value must not be shared.');
    } else if (!brand(abLength, part)) return usv(part);  // (a SharedArrayBuffer too: it is no BufferSource)
    if ((ArrayBuffer.isView(part) ? part.buffer : part).resizable) throw new TypeError(fail + 'The provided ArrayBuffer value must not be resizable.');
    return part;
  });
}
// WebIDL: BlobPropertyBag, or FilePropertyBag, its members read in order (the inherited ones first)
function blobOptions(v, fail, file) {
  var o = { endings: 'transparent', type: '' }, x;
  if (v === undefined || v === null) return o;
  if (typeof v !== 'object' && typeof v !== 'function') throw new TypeError(fail + "The provided value is not of type '" + (file ? 'FilePropertyBag' : 'BlobPropertyBag') + "'.");
  if ((x = v.endings) !== undefined) o.endings = enumValue(x, ['transparent', 'native'], 'EndingType', fail);
  if ((x = v.type) !== undefined) o.type = domString(x);
  if (file && (x = v.lastModified) !== undefined) o.lastModified = longLong(x);
  return o;
}
function longLong(v) {  // WebIDL: ToNumber, truncated, modulo 2^64 into the signed range (NaN and the infinities are 0)
  var x = +v;
  return isFinite(x) ? Number(BigInt.asIntN(64, BigInt(Math.trunc(x)))) : 0;
}
function clampedLongLong(v) {  // WebIDL [Clamp]: ToNumber, clamped, rounded to the nearest (a tie to the even one)
  var x = +v;
  if (x !== x) return 0;
  x = Math.min(Math.max(x, -9223372036854775808), 9223372036854775807);
  var r = Math.round(x);
  if (r - x === 0.5 && r % 2 !== 0) r--;
  return r + 0;
}
function processBlobParts(parts, endings) {  // File API 3.1.1: the parts' bytes, one after another
  var chunks = [], size = 0;
  for (var p of parts) {
    // (a string's line endings made native, on Windows CR LF)
    var u8 = blobState.has(p) ? blobBytes(p) : typeof p === 'string' ? utf8Encode(endings === 'native' ? p.replace(/\r\n|\r|\n/g, '\r\n') : p) : bufferSourceBytes(p);
    chunks.push(u8);
    size += u8.length;
  }
  if (chunks.length === 1 && blobState.has(parts[0])) return chunks[0];
  var bytes = new Uint8Array(size), at = 0;
  for (var c of chunks) { bytes.set(c, at); at += c.length; }
  return bytes;
}
// A Blob's get stream (File API 3): a byte stream whose chunks are enqueued in a task (the file reading task source)
function blobStream(b) {
  var bytes = blobBytes(b), controller;
  var stream = new ReadableStream({ type: 'bytes', start: function (c) { controller = c; } });
  xhrSetTimeout(function () {
    if (!canCloseOrEnqueue(controller)) return;  // (cancelled already)
    for (var at = 0; at < bytes.length; at += 65536) bcEnqueue(controller, bytes.subarray(at, at + 65536));
    byteClose.call(controller);
    var pending = controller.byobRequest;
    if (pending) pending.respond(0);
  }, 0);
  return stream;
}
function blobRead(b, convert) {  // (its brand check rejects, as a promise-returning operation's does)
  try { return readAllBytes(blobStream(b)).then(convert); } catch (e) { return Promise.reject(e); }
}
class Blob {
  constructor() {
    var bytes, type;
    if (arguments[0] === internalBlob) { bytes = arguments[1]; type = arguments[2]; }  // (File's)
    else {
      var fail = "Failed to construct 'Blob': ", parts = arguments[0] === undefined ? [] : blobParts(arguments[0], fail), options = blobOptions(arguments[1], fail, false);
      bytes = processBlobParts(parts, options.endings);
      type = blobType(options.type);
    }
    blobState.set(this, { bytes: bytes, size: bytes.length, type: type, name: undefined, lastModified: undefined });
  }
  get size() { return blobOf(this).size; }
  get type() { return blobOf(this).type; }
  slice() {  // slice blob (File API 2): start and end from the end when negative, then clamped to the size
    var size = blobOf(this).size, start = arguments[0], end = arguments[1], contentType = arguments[2];
    start = start === undefined ? 0 : clampedLongLong(start);
    end = end === undefined ? size : clampedLongLong(end);
    contentType = contentType === undefined ? '' : blobType(domString(contentType));
    var from = start < 0 ? Math.max(size + start, 0) : Math.min(start, size), to = end < 0 ? Math.max(size + end, 0) : Math.min(end, size);
    return makeBlob(blobBytes(this).subarray(from, Math.max(to, from)), contentType, null);
  }
  stream() { return blobStream(this); }
  text() { return blobRead(this, function (bytes) { return new TextDecoder().decode(bytes); }); }
  arrayBuffer() { return blobRead(this, function (bytes) { return bytes.buffer; }); }
  textStream() {
    var decoder = new TextDecoderStream();
    handled(pipe(blobStream(this), decoder.writable, {}));
    return decoder.readable;
  }
  bytes() { return blobRead(this, function (bytes) { return bytes; }); }
}
enumerableMembers(Blob);
class File extends Blob {
  constructor(fileBits, fileName) {
    var fail = "Failed to construct 'File': ";
    argsNeeded(arguments, 2, fail);
    var parts = blobParts(fileBits, fail), name = usv(fileName), options = blobOptions(arguments[2], fail, true);
    super(internalBlob, processBlobParts(parts, options.endings), blobType(options.type));
    var s = blobState.get(this);
    s.name = name;
    s.lastModified = 'lastModified' in options ? options.lastModified : dateNow();
  }
  get name() { return fileOf(this).name; }
  get lastModified() { return fileOf(this).lastModified; }
  get webkitRelativePath() { fileOf(this); return ''; }  // (File and Directory Entries: none for a file chosen alone)
}
enumerableMembers(File);
// FileList (File API 5)
var fileListKey = {};
class FileList {  // (an input's or a DataTransfer's, which can change it in place: _set)
  constructor(key, files) {
    if (key !== fileListKey) throw new TypeError('Illegal constructor');
    Object.defineProperty(this, '_f', { value: [] });
    this._set(files);
  }
  _set(files) {
    for (var i = 0; i < this._f.length; i++) delete this[i];
    this._f.length = 0;
    for (var j = 0; j < files.length; j++) { this._f.push(files[j]); Object.defineProperty(this, j, { value: files[j], enumerable: true, configurable: true }); }
  }
  get length() { return this._f.length; }
  item(i) { return this._f[i >>> 0] || null; }
  [Symbol.iterator]() { return this._f[Symbol.iterator](); }
}
Object.defineProperty(FileList.prototype, Symbol.toStringTag, { value: 'FileList', configurable: true });
)JS"
R"JS(
// A file input's selected files (HTML 4.10.5.1.18): a FileList, which the files setter shares with what it was given
// and emptying empties in place. The engine knows their names (for the validity and the button), and counts the
// resets that empty them.
var inputFiles = new WeakMap();  // input: { list, resets seen }
function filesOf(input) {
  var s = inputFiles.get(input), resets = fileState(input);
  if (!s) inputFiles.set(input, s = { list: new FileList(fileListKey, []), resets: resets });
  else if (s.resets !== resets) { s.resets = resets; s.list._set([]); }
  return s.list;
}
function setFiles(input, list) {
  inputFiles.set(input, { list: list, resets: fileState(input) });
  fileState(input, Array.from(list, function (f) { return f.name; }));
}
Object.defineProperty(HTMLInputElement.prototype, 'files', {
  get: function () { return this.type === 'file' ? filesOf(this) : null; },
  set: function (v) { if (this.type === 'file' && v instanceof FileList) setFiles(this, v); },
  enumerable: true, configurable: true
});
(function () {  // a file input's value: its first file's name after C:\fakepath\ (4.10.5.1, filename mode); '' empties it
  var d = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value');
  Object.defineProperty(HTMLInputElement.prototype, 'value', {
    get: function () { if (this.type !== 'file') return d.get.call(this); var f = filesOf(this); return f.length ? 'C:\\fakepath\\' + f[0].name : ''; },
    set: function (v) { d.set.call(this, v); if (this.type === 'file') { filesOf(this)._set([]); fileState(this, []); } },
    enumerable: true, configurable: true
  });
})();
// What the picker gave: the input's new files, with input and change events when they are not the same files; a
// cancel event when it was closed without a choice
// showPicker() (HTML 4.10.5.4): a mutable control's picker, with a user's activation; file and color inputs have one
var showPicker = G.__showPicker; delete G.__showPicker;
HTMLInputElement.prototype.showPicker = function () {
  var what = "Failed to execute 'showPicker' on 'HTMLInputElement': ";
  if (this.disabled || (this.readOnly && ['file', 'color', 'checkbox', 'radio', 'submit', 'reset', 'button', 'image', 'range', 'hidden'].indexOf(this.type) < 0))
    throw new DOMException(what + 'HTMLInputElement::showPicker() cannot be used on immutable controls.', 'InvalidStateError');
  if (!showPicker(this)) throw new DOMException(what + 'HTMLInputElement::showPicker() requires a user gesture.', 'NotAllowedError');
};
G.__fileHook(function (input, chosen, cancelled) {
  if (cancelled) { browserDispatch(input, new Event('cancel', { bubbles: true })); return; }
  var before = filesOf(input), files = chosen.map(chosenFile);
  var same = before.length === files.length && files.every(function (f, i) { return f.name === before[i].name && f.size === before[i].size && f.lastModified === before[i].lastModified; });
  setFiles(input, new FileList(fileListKey, files));
  if (same) return;
  browserDispatch(input, new Event('input', { bubbles: true, composed: true }));
  browserDispatch(input, new Event('change', { bubbles: true }));
});
delete G.__fileHook;
// An entry as the engine takes it: [name, string], or a file's [name, file name, type, bytes]
function engineEntry(p) {
  if (!blobState.has(p[1])) return [p[0], String(p[1])];
  var s = fileOf(p[1]);
  return [p[0], s.name, s.type, blobBytes(p[1])];
}
// An entry's value (XHR 4.3, create an entry): a Blob that is no File, or one given a file name, is a File of that
// name ("blob" by default)
function formEntryValue(v, filename, argc, what) {
  if (blobState.has(v)) {
    var s = blobOf(v), isFile = s.name !== undefined;
    if (isFile && filename === undefined) return v;
    return makeBlob(blobBytes(v), s.type, { name: filename === undefined ? 'blob' : usv(filename), lastModified: isFile ? s.lastModified : dateNow() });
  }
  if (argc > 2) throw new TypeError("Failed to execute '" + what + "' on 'FormData': parameter 2 is not of type 'Blob'.");
  return String(v);
}
)JS"
R"JS(
class FormData {
  // XHR 4.3: with a form, its entry list (HTML 4.10.21.4) as a submission by `submitter` would make it
  constructor(form, submitter) {
    this._l = [];
    if (form === undefined) return;
    if (!(form instanceof HTMLFormElement)) throw new TypeError("Failed to construct 'FormData': parameter 1 is not of type 'HTMLFormElement'.");
    if (submitter !== undefined && submitter !== null) {
      var kind = submitter instanceof HTMLButtonElement ? submitter.type : submitter instanceof HTMLInputElement ? submitter.type : '';
      if (kind !== 'submit' && kind !== 'image') throw new TypeError("Failed to construct 'FormData': The specified element is not a submit button.");
      if (submitter.form !== form) throw new DOMException("Failed to construct 'FormData': The specified element is not owned by this form element.", 'NotFoundError');
    }
    var list = constructEntryList(form, submitter);
    if (!list) throw new DOMException("Failed to construct 'FormData': The form is constructing an entry list already.", 'InvalidStateError');
    this._l = list._l;
  }
  append(k, v, filename) {
    if (arguments.length < 2) throw new TypeError("Failed to execute 'append' on 'FormData': 2 arguments required, but only " + arguments.length + ' present.');
    this._l.push([String(k), formEntryValue(v, filename, arguments.length, 'append')]);
  }
  delete(k) { k = String(k); this._l = this._l.filter(function (p) { return p[0] !== k; }); }
  get(k) { k = String(k); var p = this._l.find(function (p) { return p[0] === k; }); return p ? p[1] : null; }
  getAll(k) { k = String(k); return this._l.filter(function (p) { return p[0] === k; }).map(function (p) { return p[1]; }); }
  has(k) { k = String(k); return this._l.some(function (p) { return p[0] === k; }); }
  set(k, v, filename) {  // (the first entry of that name takes the value, in its place; the others go)
    if (arguments.length < 2) throw new TypeError("Failed to execute 'set' on 'FormData': 2 arguments required, but only " + arguments.length + ' present.');
    k = String(k); v = formEntryValue(v, filename, arguments.length, 'set');
    var i = this._l.findIndex(function (p) { return p[0] === k; });
    if (i < 0) { this._l.push([k, v]); return; }
    this._l[i] = [k, v];
    this._l = this._l.filter(function (p, j) { return j <= i || p[0] !== k; });
  }
  forEach(f, t) { for (var p of this._l.slice()) f.call(t, p[1], p[0], this); }
  keys() { return this._l.map(function (p) { return p[0]; })[Symbol.iterator](); }
  values() { return this._l.map(function (p) { return p[1]; })[Symbol.iterator](); }
  entries() { return this._l.map(function (p) { return [p[0], p[1]]; })[Symbol.iterator](); }
  [Symbol.iterator]() { return this.entries(); }
}
)JS"
R"JS(
// Constructing the entry list (HTML 4.10.21.4): the controls' entries (__formEntries), then the formdata event, whose
// handlers may change them; null while the form is constructing one already
var formEntries = G.__formEntries; delete G.__formEntries;
var constructingEntryList = new WeakSet();
function constructEntryList(form, submitter) {
  if (constructingEntryList.has(form)) return null;
  constructingEntryList.add(form);
  try {
    var data = new FormData();
    for (var e of formEntries(form, submitter || null)) {
      if (e[0] === null) faceEntries(e[1], data);  // (a form-associated custom element)
      else if (!e[2]) data._l.push([e[0], e[1]]);
      else {  // (a file input: an entry for each of its files, or an empty one)
        var files = e[3] ? filesOf(e[3]) : null;
        if (!files || !files.length) data._l.push([e[0], new File([], '', { type: 'application/octet-stream' })]);
        else for (var f of files) data._l.push([e[0], f]);
      }
    }
    browserDispatch(form, new FormDataEvent('formdata', { bubbles: true, formData: data }));
    return data;
  } finally { constructingEntryList.delete(form); }
}
class FormDataEvent extends Event {
  constructor(type, init) {
    if (!init || !(init.formData instanceof FormData)) throw new TypeError("Failed to construct 'FormDataEvent': Failed to read the 'formData' property from 'FormDataEventInit': Required member is undefined.");
    super(type, init);
    Object.defineProperty(this, '_formData', { value: init.formData });
  }
  get formData() { return this._formData; }
}
G.FormDataEvent = FormDataEvent;
// (a submission's entries, for the engine: a file's name stands for it)
G.__entryListHook(function (form, submitter) {
  var data = constructEntryList(form, submitter);
  return data && data._l.map(engineEntry);
});
delete G.__entryListHook;
)JS"
R"JS(
// DataTransfer (HTML 6.11.3) as script makes it: its items, strings by type and files, and its files as a FileList
// (what drag and drop would fill)
var dataTransferKey = {};
class DataTransferItem {
  constructor(key, kind, type, data) { if (key !== dataTransferKey) throw new TypeError('Illegal constructor'); Object.defineProperties(this, { _kind: { value: kind }, _type: { value: type }, _data: { value: data } }); }
  get kind() { return this._kind; }
  get type() { return this._type; }
  getAsFile() { return this._kind === 'file' ? this._data : null; }
  getAsString(callback) { var data = this._data; if (this._kind === 'string' && typeof callback === 'function') setTimeout(function () { callback(data); }, 0); }
}
class DataTransferItemList {
  constructor(key, items, files) {
    if (key !== dataTransferKey) throw new TypeError('Illegal constructor');
    Object.defineProperties(this, { _items: { value: items }, _files: { value: files } });
  }
  get length() { return this._items.length; }
  _index() {  // (the items as indexed properties, and the files in the files list, as they now are)
    for (var i = 0; this.hasOwnProperty(i); i++) delete this[i];
    for (var j = 0; j < this._items.length; j++) Object.defineProperty(this, j, { value: this._items[j], enumerable: true, configurable: true });
    this._files._set(this._items.filter(function (it) { return it.kind === 'file'; }).map(function (it) { return it._data; }));
  }
  add(data, type) {
    if (arguments.length < 1) throw new TypeError("Failed to execute 'add' on 'DataTransferItemList': 1 argument required, but only 0 present.");
    var item;
    if (data instanceof File) item = new DataTransferItem(dataTransferKey, 'file', data.type, data);
    else {
      if (arguments.length < 2) throw new TypeError("Failed to execute 'add' on 'DataTransferItemList': parameter 1 is not of type 'File'.");
      type = String(type).toLowerCase();
      if (this._items.some(function (i) { return i.kind === 'string' && i.type === type; })) throw new DOMException("Failed to execute 'add' on 'DataTransferItemList': An item already exists for type '" + type + "'.", 'NotSupportedError');
      item = new DataTransferItem(dataTransferKey, 'string', type, String(data));
    }
    this._items.push(item);
    this._index();
    return item;
  }
  remove(i) { i = i >>> 0; if (i < this._items.length) { this._items.splice(i, 1); this._index(); } }
  clear() { this._items.length = 0; this._index(); }
}
class DataTransfer {
  constructor() {
    var items = [], files = new FileList(fileListKey, []);
    Object.defineProperties(this, { _items: { value: items }, _files: { value: files }, _list: { value: new DataTransferItemList(dataTransferKey, items, files) } });
    this.dropEffect = 'none'; this.effectAllowed = 'all';
  }
  get items() { return this._list; }
  get files() { return this._files; }  // (the same list, live)
  get types() {
    var t = this._items.filter(function (i) { return i.kind === 'string'; }).map(function (i) { return i.type; });
    if (this._items.some(function (i) { return i.kind === 'file'; })) t.push('Files');
    return Object.freeze(t);
  }
  _format(f) { f = String(f).toLowerCase(); return f === 'text' ? 'text/plain' : f === 'url' ? 'text/uri-list' : f; }
  getData(format) {
    var f = this._format(format), item = this._items.find(function (i) { return i.kind === 'string' && i.type === f; });
    if (!item) return '';
    return String(format).toLowerCase() === 'url' ? (item._data.split(/\r?\n/).find(function (l) { return l && l[0] !== '#'; }) || '') : item._data;
  }
  setData(format, data) {
    var f = this._format(format);
    this.clearData(f);
    this._list.add(String(data), f);
  }
  clearData(format) {
    var f = format === undefined ? null : this._format(format);
    for (var i = this._items.length - 1; i >= 0; i--) if (this._items[i].kind === 'string' && (f === null || this._items[i].type === f)) this._items.splice(i, 1);
    this._list._index();
  }
  setDragImage() {}
}
[['DataTransfer', DataTransfer], ['DataTransferItemList', DataTransferItemList], ['DataTransferItem', DataTransferItem]].forEach(function (e) {
  Object.defineProperty(e[1].prototype, Symbol.toStringTag, { value: e[0], configurable: true });
});
)JS"
R"JS(
// ---- editing (HTML 6.8, Input Events 2): typing, deleting, new paragraphs and line breaks where the selection is in an
// editable region, each a beforeinput (which can cancel it) and an input event at its editing host; and moving the
// caret left and right (by lines and to a line's ends the browser moves it, which knows where the lines are)
var trustedEvent = G.__trustedEvent, designModeNative = G.__designMode, trustedErrorEvent = G.__errorEvent;
delete G.__trustedEvent; delete G.__designMode; delete G.__errorEvent;
function editingHost(node) {  // the topmost editable element round a point, or null
  var el = node && (node.nodeType === 1 ? node : node.parentElement);
  if (!el || !el.isContentEditable) return null;
  if (document.designMode === 'on') return document.body;
  while (el.parentElement && el.parentElement.isContentEditable) el = el.parentElement;
  return el;
}
function isBlock(el) { return el.nodeType === 1 && /^(block|list-item|flex|grid|table)$/.test(getComputedStyle(el).display); }
function blockOf(node, host) {  // the nearest block round a point inside host, or null
  for (var n = node.nodeType === 1 ? node : node.parentNode; n && n !== host; n = n.parentNode) if (isBlock(n)) return n;
  return null;
}
function lastLeaf(n) { while (n.lastChild) n = n.lastChild; return n; }
function firstLeaf(n) { while (n.firstChild) n = n.firstChild; return n; }
function rawLeafBefore(node, offset, host) {  // the leaf just before a point, within host
  var n;
  if (node.nodeType !== 3 && offset > 0) return lastLeaf(node.childNodes[offset - 1]);
  n = node;
  while (n !== host && !n.previousSibling) n = n.parentNode;
  return n === host ? null : lastLeaf(n.previousSibling);
}
function rawLeafAfter(node, offset, host) {
  var n;
  if (node.nodeType !== 3 && offset < node.childNodes.length) return firstLeaf(node.childNodes[offset]);
  n = node;
  while (n !== host && !n.nextSibling) n = n.parentNode;
  return n === host ? null : firstLeaf(n.nextSibling);
}
// (what a caret passes over: not comments, nor text of collapsible white space only, which shows nothing there)
function unseen(n) { return n.nodeType === 8 || (n.nodeType === 3 && /^[ \t\n\r]*$/.test(n.data) && !/^pre/.test(getComputedStyle(n.parentNode).whiteSpace)); }
function leafBefore(node, offset, host) {
  var l = rawLeafBefore(node, offset, host);
  while (l && unseen(l)) l = rawLeafBefore(l, 0, host);
  return l;
}
function leafAfter(node, offset, host) {
  var l = rawLeafAfter(node, offset, host);
  while (l && unseen(l)) l = rawLeafAfter(l, l.nodeType === 3 ? l.length : 0, host);
  return l;
}
function insertTextAt(node, offset, text) {  // [node, offset] after it
  if (node.nodeType === 3) { node.insertData(offset, text); return [node, offset + text.length]; }
  var before = node.childNodes[offset - 1], after = node.childNodes[offset];
  if (before && before.nodeType === 3) { var l = before.length; before.appendData(text); return [before, l + text.length]; }
  if (after && after.nodeType === 3) { after.insertData(0, text); return [after, text.length]; }
  var made = document.createTextNode(text);
  node.insertBefore(made, after || null);
  if (made.nextSibling && made.nextSibling.nodeName === 'BR' && !made.nextSibling.nextSibling) made.nextSibling.remove();  // (a placeholder)
  return [made, text.length];
}
// The white space round a point in text, where it would collapse, made to show as typed (as other engines do it): a
// run of spaces alternates no-break and normal ones, starting no-break when longer than one, and is no-break at the
// start or the end of a paragraph (a block's, or by a <br>)
function rebalance(node, offset, host) {
  if (!node || node.nodeType !== 3 || /^(pre|pre-wrap|break-spaces)$/.test(getComputedStyle(node.parentNode).whiteSpace)) return;
  var d = node.data, a = offset, b = offset, out = '', prev = '';
  while (a > 0 && (d[a - 1] === ' ' || d[a - 1] === '\u00a0')) a--;
  while (b < d.length && (d[b] === ' ' || d[b] === '\u00a0')) b++;
  if (a === b) return;
  var edge = function (l) { return !l || l.nodeName === 'BR' || blockOf(l, host) !== blockOf(node, host); };
  var atStart = a === 0 && edge(leafBefore(node, 0, host)), atEnd = b === d.length && edge(leafAfter(node, d.length, host));
  for (var i = a; i < b; i++) {
    prev = (i === a && atStart) || (i === b - 1 && atEnd) || prev === ' ' ? '\u00a0' : prev === '\u00a0' ? ' ' : i + 1 < b ? '\u00a0' : ' ';
    out += prev;
  }
  if (out !== d.slice(a, b)) node.replaceData(a, b - a, out);
}
// After a split into two lines (a new paragraph, a line break) at `at`: the white space either side of it, now at the
// end of a line and the start of one, made to show
function splitSpaces(at, host) {
  var after = at[0].nodeType === 3 ? at[0] : leafAfter(at[0], at[1], host), before = leafBefore(at[0], at[1], host);
  if (after && after.nodeType === 3) rebalance(after, 0, host);
  if (before && before.nodeType === 3) rebalance(before, before.length, host);
}
// a block left empty keeps a line: a <br> in it (and no empty text)
function keepLine(block) {
  Array.from(block.childNodes).forEach(function (k) { if (k.nodeType === 3 && !k.length) k.remove(); });
  if (!block.textContent && !block.querySelector('br, img')) block.appendChild(document.createElement('br'));
}
function editDelete(sel, host, backward) {  // [node, offset] where the caret goes, or null for nothing to delete
  var node = sel.focusNode, offset = sel.focusOffset;
  if (node.nodeType === 3 && (backward ? offset > 0 : offset < node.length)) {
    var n = 1, d = node.data;
    if (backward && offset > 1 && /[\uDC00-\uDFFF]/.test(d[offset - 1]) && /[\uD800-\uDBFF]/.test(d[offset - 2])) n = 2;
    if (!backward && /[\uD800-\uDBFF]/.test(d[offset]) && /[\uDC00-\uDFFF]/.test(d[offset + 1] || '')) n = 2;
    node.deleteData(backward ? offset - n : offset, n);
    if (node.length) return [node, backward ? offset - n : offset];
    var up = node.parentNode, k = Array.prototype.indexOf.call(up.childNodes, node), blk = blockOf(up, host);
    node.remove();  // (text left empty goes; its block, or the host, keeps its line)
    keepLine(blk || host);
    return [up, k];
  }
  var leaf = backward ? leafBefore(node, offset, host) : leafAfter(node, offset, host);
  if (!leaf) return null;
  var here = blockOf(node, host), there = blockOf(leaf, host);
  if (here !== there) {  // across a block's edge: the two join
    var first = backward ? there : here, second = backward ? here : there;
    if (first && second && first.parentNode === second.parentNode)  // (and the white space that formatted the source between them)
      while (first.nextSibling !== second && unseen(first.nextSibling)) first.nextSibling.remove();
    var into = first || host, at = first ? first.childNodes.length : Array.prototype.indexOf.call(host.childNodes, second);
    if (first && first.lastChild && first.lastChild.nodeName === 'BR') { first.lastChild.remove(); at--; }
    if (second) {
      var moved = Array.from(second.childNodes).filter(function (k) { return k.nodeName !== 'BR' || second.childNodes.length > 1; });
      var ref = first ? null : second;
      moved.forEach(function (k) { into.insertBefore(k, ref); });
      second.remove();
    }
    if (first) keepLine(first);
    at = Math.min(at, into.childNodes.length);
    var left = into.childNodes[at - 1], right = into.childNodes[at];
    if (left && right && left.nodeType === 3 && right.nodeType === 3) {
      var l = left.length;
      left.appendData(right.data);
      right.remove();
      return [left, l];
    }
    return [into, at];
  }
  if (leaf.nodeType === 3) {
    if (!leaf.length) { leaf.remove(); return [node, offset]; }
    var p = backward ? leaf.length - 1 : 0;
    leaf.deleteData(p, 1);
    return [leaf, p];
  }
  var parent = leaf.parentNode, i = Array.prototype.indexOf.call(parent.childNodes, leaf);  // (a <br>, a picture)
  leaf.remove();
  return [parent, i];
}
function editParagraph(sel, host) {  // the content after the caret in its block (or in host) becomes a new block
  var node = sel.focusNode, offset = sel.focusOffset, block = blockOf(node, host);
  var r = document.createRange();
  r.setStart(node, offset);
  r.setEnd(block || host, (block || host).childNodes.length);
  var rest = r.extractContents(), made = block ? block.cloneNode(false) : document.createElement(paragraphSeparator);
  made.appendChild(rest);
  keepLine(made);
  if (block) { keepLine(block); block.after(made); } else host.appendChild(made);
  var start = firstLeaf(made);
  return start.nodeType === 3 ? [start, 0] : [start.parentNode, 0];
}
function editLineBreak(sel, host) {
  var r = sel.getRangeAt(0), br = document.createElement('br');
  r.insertNode(br);
  [br.previousSibling, br.nextSibling].forEach(function (k) { if (k && k.nodeType === 3 && !k.length) k.remove(); });  // (a text split at its end)
  var parent = br.parentNode, i = Array.prototype.indexOf.call(parent.childNodes, br) + 1, block = blockOf(br, host);
  if (!leafAfter(parent, i, host) || blockOf(leafAfter(parent, i, host), host) !== block) br.after(document.createElement('br'));
  return [parent, i];
}
// Left and right (a character's two halves together; across a block's edge or a <br>, one step for the line break)
function editMove(sel, host, kind) {
  var node = sel.focusNode, offset = sel.focusOffset, back = kind === 'left', d = node.data;
  if (node.nodeType === 3 && (back ? offset > 0 : offset < node.length)) {
    var n = back ? (/[\uDC00-\uDFFF]/.test(d[offset - 1]) && /[\uD800-\uDBFF]/.test(d[offset - 2] || '') ? 2 : 1)
                 : (/[\uD800-\uDBFF]/.test(d[offset]) && /[\uDC00-\uDFFF]/.test(d[offset + 1] || '') ? 2 : 1);
    return [node, offset + (back ? -n : n)];
  }
  var here = blockOf(node, host);
  for (var l = back ? leafBefore(node, offset, host) : leafAfter(node, offset, host); l; l = back ? leafBefore(l, 0, host) : leafAfter(l, l.nodeType === 3 ? l.length : 0, host)) {
    var crossed = blockOf(l, host) !== here;
    if (l.nodeType === 3 && l.length) return [l, crossed ? (back ? l.length : 0) : back ? l.length - 1 : 1];
    if (l.nodeName === 'BR' || l.nodeName === 'IMG' || crossed) {
      var pa = l.parentNode, ix = Array.prototype.indexOf.call(pa.childNodes, l);
      return [pa, crossed ? (back ? ix + (l.nodeName === 'BR' ? 0 : 1) : ix) : back ? ix : ix + 1];
    }
  }
  return null;
}
// where text is either side of a point between nodes, the caret goes in it (as other engines put it): at the end of
// the text before, else at the start of the text after
function inText(at) {
  if (at[0].nodeType !== 1) return at;
  var before = at[0].childNodes[at[1] - 1], after = at[0].childNodes[at[1]];
  return before && before.nodeType === 3 && before.length ? [before, before.length] : after && after.nodeType === 3 && after.length ? [after, 0] : at;
}
)JS"
R"JS(
// Moving by words (as other engines do on Windows): to the start of the next word, over the rest of this one and the
// space after it as far as its line's end (from a space, a line's or a block's edge is space too); or back to the start
// of this word or the one before, stopping at the end of the line before. A word is a run of letters, digits and marks, or of other visible characters.
function stepOver(at, host, back) {  // [where one step goes, the character it passes ('\n' for an edge)], or null
  var to = editMove({ focusNode: at[0], focusOffset: at[1] }, host, back ? 'left' : 'right');
  if (!to) return null;
  var n = to[0], ch = '\n';
  if (n.nodeType === 3 && (back ? to[1] < n.length : to[1] > 0) && (n !== at[0] || Math.abs(to[1] - at[1]) <= 2)) ch = back ? n.data[to[1]] : n.data[to[1] - 1];
  return [to, ch];
}
function charClass(c) { return /\s/.test(c) ? 0 : /[\p{L}\p{N}\p{M}_\uD800-\uDFFF]/u.test(c) ? 1 : 2; }
function wordMove(at, host, back) {
  var run = function (pos, k) { var s; while ((s = stepOver(pos, host, back)) && charClass(s[1]) === k) pos = s[0]; return pos; };
  var s = stepOver(at, host, back);
  if (!s) return null;
  if (!back && !charClass(s[1])) return run(at, 0);
  if (!back) {  // (the space after a word, but not on past the line's end)
    var end = run(at, charClass(s[1]));
    while ((s = stepOver(end, host, false)) && s[1] !== '\n' && charClass(s[1]) === 0) end = s[0];
    return end;
  }
  var pos = at;
  while ((s = stepOver(pos, host, true)) && s[1] !== '\n' && charClass(s[1]) === 0) pos = s[0];
  if (s && s[1] === '\n') return s[0];
  return s ? run(pos, charClass(s[1])) : pos === at ? null : pos;
}
function rangeTo(sel, to) {  // the range from the caret to a point, in tree order
  var r = document.createRange(), node = sel.focusNode, offset = sel.focusOffset;
  r.setStart(node, offset);
  if (to) {
    if (r.comparePoint(to[0], to[1]) < 0) r.setStart(to[0], to[1]);
    else r.setEnd(to[0], to[1]);
  }
  return r;
}
function clipboardEvent(type, host, text, html) {  // false when script cancelled it (Clipboard API 5.1); its clipboardData
  var data = new DataTransfer();
  if (text !== undefined) data.setData('text/plain', text);
  if (html) data.setData('text/html', html);
  var e = trustedEvent(type, true, true);
  Object.defineProperty(e, 'clipboardData', { value: data, enumerable: true });
  Object.setPrototypeOf(e, ClipboardEvent.prototype);
  return [browserDispatch(host, e), data];
}
// Formatting (as the Editing APIs draft's simple commands, the way other engines do it without styleWithCSS): bold,
// italic, underline and strikethrough of what is selected. Where some selected text lacks the style, each such piece
// is wrapped in <b>, <i>, <u> or <strike> (joining one next to it); where all has it, each piece is taken out of the
// elements that give it, which are split round it. A collapsed selection is left as it is.
var formatStyles = {
  bold: { tag: 'B', tags: /^(B|STRONG)$/, on: function (n) { return parseInt(getComputedStyle(n.parentNode).fontWeight, 10) >= 600; } },
  italic: { tag: 'I', tags: /^(I|EM)$/, on: function (n) { return /italic|oblique/.test(getComputedStyle(n.parentNode).fontStyle); } },
  underline: { tag: 'U', tags: /^U$/, on: function (n) { return decorated(n, 'underline'); } },
  strikethrough: { tag: 'STRIKE', tags: /^(S|STRIKE|DEL)$/, on: function (n) { return decorated(n, 'line-through'); } }
};
// The CSS styling flag and the default single-line container name (Editing APIs draft, 7.27 styleWithCSS and useCSS,
// 7.? defaultParagraphSeparator): with the flag, the format and value commands make spans with a style instead of
// <b>, <i>, <u>, <strike> and <font>; new paragraphs out of no block, and loose lines aligned, are divs or ps.
var cssStyling = false, paragraphSeparator = 'div';
// The style property each format command sets, and whether an element's own style gives it
var formatCss = {
  bold: { prop: 'font-weight', value: 'bold', gives: function (v) { return v === 'bold' || v === 'bolder' || parseInt(v, 10) >= 600; } },
  italic: { prop: 'font-style', value: 'italic', gives: function (v) { return v === 'italic' || /^oblique/.test(v); } },
  underline: { prop: 'text-decoration-line', value: 'underline', gives: function (v) { return v.split(' ').indexOf('underline') >= 0; } },
  strikethrough: { prop: 'text-decoration-line', value: 'line-through', gives: function (v) { return v.split(' ').indexOf('line-through') >= 0; } }
};
function onlyStyle(el, prop) { return el.nodeName === 'SPAN' && el.attributes.length === 1 && el.style.length > 0 && el.style.getPropertyValue(prop) !== '' && Array.from(el.style).every(function (p) { return p === prop; }); }
function formatFor(style) {  // (what restyle() wraps with: the element of the command, or with the flag a span)
  var f = Object.assign({ css: formatCss[style] }, formatStyles[style]);
  if (!cssStyling) return f;
  var css = f.css;
  return Object.assign(f, {
    tag: 'SPAN',
    make: function () { var s = document.createElement('span'); s.style.setProperty(css.prop, css.value); return s; },
    same: function (n) { return onlyStyle(n, css.prop) && n.style.getPropertyValue(css.prop) === css.value; },
    // a span round just this text takes the property itself (another line added to the ones it has)
    onto: function (n) {
      if (n.nodeName !== 'SPAN' || n.attributes.length !== 1 || !n.hasAttribute('style')) return false;
      var had = n.style.getPropertyValue(css.prop);
      n.style.setProperty(css.prop, css.prop === 'text-decoration-line' && had && had !== 'none' ? had + ' ' + css.value : css.value);
      return true;
    }
  });
}
function decorated(n, line) {  // (text-decoration is not inherited: an element round it draws the line)
  for (var e = n.parentNode; e && e.nodeType === 1; e = e.parentNode) if (getComputedStyle(e).textDecorationLine.indexOf(line) >= 0) return true;
  return false;
}
function selectedTexts(range) {  // the text nodes the range has some of, each cut to the part it has
  var out = [], root = range.commonAncestorContainer, w = document.createTreeWalker(root.nodeType === 3 ? root.parentNode : root, NodeFilter.SHOW_TEXT);
  for (var n = w.nextNode(); n; n = w.nextNode()) {
    if (!range.intersectsNode(n)) continue;
    var s = n === range.startContainer ? range.startOffset : 0, e = n === range.endContainer ? range.endOffset : n.length;
    if (s < e && !unseen(n)) out.push([n, s, e]);
  }
  return out.map(function (p) {
    var n = p[0];
    if (p[2] < n.length) n.splitText(p[2]);
    return p[1] > 0 ? n.splitText(p[1]) : n;
  });
}
function formatState(sel, style) {
  if (!sel.rangeCount) return false;
  var r = sel.getRangeAt(0), texts = [], w;
  if (r.collapsed) return r.startContainer.nodeType === 3 ? formatStyles[style].on(r.startContainer) : false;
  w = document.createTreeWalker(r.commonAncestorContainer.nodeType === 3 ? r.commonAncestorContainer.parentNode : r.commonAncestorContainer, NodeFilter.SHOW_TEXT);
  for (var n = w.nextNode(); n; n = w.nextNode()) if (r.intersectsNode(n) && !unseen(n)) texts.push(n);
  return texts.length > 0 && texts.every(formatStyles[style].on);
}
function format(sel, host, style) {
  if (sel.getRangeAt(0).collapsed) return;
  restyle(sel, host, formatFor(style), formatState(sel, style));
}
// Each piece of selected text wrapped in an element f makes (f.make, else one of tag f.tag; joined with a neighbour
// of its kind, f.same saying which; or f.onto gives the element round just this text the style), unless f.on says it
// has the style already; or, to take it off, out of the elements round it that f.tags names, and those whose own
// style gives it (f.css): that property taken out of them, and they out of the way when nothing is left of them.
// The pieces stay selected.
function restyle(sel, host, f, off) {
  var pieces = selectedTexts(sel.getRangeAt(0));
  var kin = function (n) { return n && n.nodeName === f.tag && (!f.same || f.same(n)); };
  pieces.forEach(function (t) {
    var on = off;
    if (!on) {
      if (f.on(t)) return;
      if (f.onto && t.parentNode !== host && t.parentNode.childNodes.length === 1 && f.onto(t.parentNode)) return;
      var prev = t.previousSibling, next = t.nextSibling, wrap;
      if (kin(prev)) { prev.appendChild(t); wrap = prev; }
      else { wrap = f.make ? f.make() : document.createElement(f.tag); t.before(wrap); wrap.appendChild(t); }
      if (kin(next) && next !== wrap) { while (next.firstChild) wrap.appendChild(next.firstChild); next.remove(); }
      return;
    }
    // (out of each element round it, inside the host, that gives the style: the element split round it)
    for (var a = t.parentNode; a && a !== host; a = a.parentNode) {
      if (a.nodeType !== 1) continue;
      var byTag = f.tags.test(a.nodeName), byStyle = f.css && a.style && !blockNode(a) && f.css.gives(a.style.getPropertyValue(f.css.prop));
      if (!byTag && !byStyle) continue;
      var r = document.createRange();
      r.setStart(a, 0); r.setEndBefore(t);
      var before = r.extractContents();
      r.setStartAfter(t); r.setEnd(a, a.childNodes.length);
      var after = r.extractContents();
      [[before, 'before'], [after, 'after']].forEach(function (part) {
        if (!part[0].textContent) return;
        var copy = a.cloneNode(false);
        copy.appendChild(part[0]);
        a[part[1]](copy);
      });
      if (!byTag) {  // (the property out of it: another line kept)
        var lines = f.css.prop === 'text-decoration-line' ? a.style.textDecorationLine.split(' ').filter(function (l) { return l !== f.css.value && l !== 'none'; }) : [];
        if (lines.length) a.style.textDecorationLine = lines.join(' ');
        else a.style.removeProperty(f.css.prop === 'text-decoration-line' ? 'text-decoration' : f.css.prop);
        if (!a.style.length) a.removeAttribute('style');
        if (a.nodeName !== 'SPAN' || a.attributes.length) { a = t; continue; }
      }
      var parent = a.parentNode, kept = Array.from(a.childNodes);
      kept.forEach(function (k) { parent.insertBefore(k, a); });
      a.remove();
      a = t;  // (and on from it again, for an element further out)
    }
  });
  if (pieces.length) sel.setBaseAndExtent(pieces[0], 0, pieces[pieces.length - 1], pieces[pieces.length - 1].length);
}
)JS"
R"JS(
// insertHTML (Editing APIs, 7.20): the selection deleted, the markup's nodes put where it was, a space next to them
// kept from collapsing (unless `asIs`: a link made where the caret is, as other engines insert it), text either side
// joined with theirs; the caret after them, in their last text
function insertHTMLAt(sel, host, html, asIs) {  // (html: markup, or a fragment)
  var range = sel.getRangeAt(0);
  if (!range.collapsed) range.deleteContents();
  var frag = html;
  if (typeof html === 'string') {
    var tpl = document.createElement('template');
    tpl.innerHTML = html;
    frag = tpl.content;
  }
  var first = frag.firstChild, last = frag.lastChild, made = Array.from(frag.childNodes);
  var node = range.startContainer, offset = range.startOffset, parent, before;
  if (!first) return [node, offset];
  if (node.nodeType === 3) { before = node.splitText(offset); parent = node.parentNode; }
  else { parent = node; before = node.childNodes[offset] || null; }
  var keep = function (t, atStart) {  // (a space at the edge of the text next to them, made no-break)
    if (!t || t.nodeType !== 3 || !t.length || /^pre/.test(getComputedStyle(t.parentNode).whiteSpace)) return;
    var i = atStart ? 0 : t.length - 1;
    if (t.data[i] === ' ') t.replaceData(i, 1, '\u00a0');
  };
  if (!asIs) {
    keep(first.previousSibling || (before ? before.previousSibling : parent.lastChild), false);
    keep(before, true);
  }
  parent.insertBefore(frag, before);
  if (before && before.nodeType === 3 && !before.length) { var gone = before; before = before.nextSibling; gone.remove(); }
  var at;
  if (last.nodeType === 3 && last.nextSibling && last.nextSibling.nodeType === 3) {
    var l = last.length;
    last.appendData(last.nextSibling.data);
    last.nextSibling.remove();
    at = [last, l];
  } else if (last.nodeType === 3) at = [last, last.length];
  else { var leaf = lastLeaf(last); at = leaf.nodeType === 3 ? [leaf, leaf.length] : [last.parentNode, indexOf(last) + 1]; }
  var prev = first.previousSibling;
  if (first.nodeType === 3 && prev && prev.nodeType === 3) {
    var pl = prev.length;
    prev.appendData(first.data);
    if (at[0] === first) at = [prev, pl + at[1]];
    first.remove();
  } else if (prev && prev.nodeType === 3 && !prev.length) prev.remove();
  made.forEach(function (n) { if (n.parentNode && n.nodeType === 1) fixAncestors(n, host); });
  if (at[0].nodeType !== 3 && last.parentNode) at = [last.parentNode, indexOf(last) + 1];
  return at;
}
// What insertHTML and pasting put in, where the draft's "fix disallowed ancestors" moves it (Editing APIs 7.20 and
// 2.x): a block out of a paragraph, heading, pre or inline element, an item, term or heading out of one of its kind,
// a link out of a link (each split round it); then an item outside a list a div, a term or description outside a dl
// put in one, table parts outside a table their content, a pre inside a pre its content.
function allowedIn(n, p) {
  var a = n.nodeName, b = p.nodeName;
  if (a === b && /^(A|NOBR|LI|P)$/.test(a)) return false;
  if ((/^(DT|DD)$/.test(a) && /^(DT|DD)$/.test(b)) || (/^H[1-6]$/.test(a) && /^H[1-6]$/.test(b))) return false;
  return !(blockNode(n) && (/^(P|H[1-6]|ADDRESS|PRE|DT)$/.test(b) || !blockNode(p)));
}
function fixAncestors(n, host) {
  if (n.nodeName === 'PRE' && n.parentNode.closest('pre')) { unwrap(n); return; }
  while (n.parentNode !== host && !allowedIn(n, n.parentNode)) splitAround(n.parentNode, [n]);
  var p = n.parentNode;
  if (n.nodeName === 'LI' && !/^(OL|UL|DIR|MENU)$/.test(p.nodeName)) rename(n, 'div');
  else if (/^(DT|DD)$/.test(n.nodeName) && p.nodeName !== 'DL') { var dl = document.createElement('dl'); n.before(dl); dl.appendChild(n); }
  else if (/^(TD|TH|TR|THEAD|TBODY|TFOOT|CAPTION|COL|COLGROUP)$/.test(n.nodeName) && !p.closest('table')) unwrap(n);
}
// Pasted markup without what would run or does not belong in a body (Clipboard API 7.2: scripts, event handlers and
// javascript: URLs; documents' head content, frames and plugins; comments)
function pasteFragment(html) {
  var tpl = document.createElement('template');
  tpl.innerHTML = html;
  var frag = tpl.content;
  Array.from(frag.querySelectorAll('script, style, meta, link, title, base, iframe, frame, frameset, object, embed, noscript, template')).forEach(function (e) { e.remove(); });
  Array.from(frag.querySelectorAll('*')).forEach(function (e) {
    Array.from(e.attributes).forEach(function (a) {
      if (/^on/i.test(a.name) || (/^(href|src|action|formaction|xlink:href|data)$/i.test(a.name) && /^[\s\u0000-\u001f]*javascript:/i.test(a.value))) e.removeAttribute(a.name);
    });
  });
  for (var w = document.createTreeWalker(frag, NodeFilter.SHOW_COMMENT), c = w.nextNode(), gone = []; c; c = w.nextNode()) gone.push(c);
  gone.forEach(function (c) { c.remove(); });
  return frag;
}
// What is selected, as markup for the clipboard: its contents, in the inline elements round it up to its block
function selectionMarkup(sel) {
  if (!sel.rangeCount || sel.isCollapsed) return '';
  var r = sel.getRangeAt(0), frag = r.cloneContents(), box = document.createElement('div'), a = r.commonAncestorContainer;
  for (a = a.nodeType === 1 ? a : a.parentNode; a && a.nodeType === 1 && a !== document.body && !blockNode(a) && !a.hasAttribute('contenteditable'); a = a.parentNode) {
    var copy = a.cloneNode(false);
    copy.appendChild(frag);
    frag = copy;
  }
  box.appendChild(frag);
  return box.innerHTML;
}
var linkStyle = { tag: 'A', tags: /^A$/, on: function () { return false; } };
// The value commands (Editing APIs 7: foreColor, backColor and hiliteColor, fontName, fontSize) as other engines do
// them without styleWithCSS: the selected text in a <font> with color (#rrggbb), face or size (a legacy size, 1 to 7),
// or a <span> with a background-color; an element of that kind round just the text set again. A value that is not
// one: nothing done.
var colourProbe;
function commandColour(v) {  // (as a canvas serializes a colour: #rrggbb, or rgba() when it is see-through)
  colourProbe = colourProbe || document.createElement('canvas').getContext('2d');
  colourProbe.fillStyle = '#010203';
  colourProbe.fillStyle = v;
  var got = colourProbe.fillStyle;
  colourProbe.fillStyle = '#040506';
  colourProbe.fillStyle = v;
  return got === '#010203' && colourProbe.fillStyle === '#040506' ? null : got;
}
function legacyFontSize(v) {  // (HTML's rules for parsing a legacy font size: a number, or one up or down from 3; 1 to 7)
  var m = /^\s*([+-]?)(\d+)/.exec(String(v));
  if (!m) return null;
  var n = parseInt(m[2], 10);
  n = m[1] === '+' ? 3 + n : m[1] === '-' ? 3 - n : n;
  return String(Math.min(7, Math.max(1, n)));
}
function cssColour(value) {  // (a colour as the style takes it: a name as it is, else rgb())
  var c = commandColour(value);
  if (c === null) return null;
  return /^[a-z]+$/i.test(String(value).trim()) ? String(value).trim().toLowerCase()
       : c[0] === '#' ? 'rgb(' + parseInt(c.slice(1, 3), 16) + ', ' + parseInt(c.slice(3, 5), 16) + ', ' + parseInt(c.slice(5, 7), 16) + ')' : c;
}
var legacySizes = ['x-small', 'small', 'medium', 'large', 'x-large', 'xx-large', 'xxx-large'];
function spanStyle(prop, v) {
  return { tag: 'SPAN', set: function (el) { el.style.setProperty(prop, v); }, own: function (el) { return el.nodeName === 'SPAN' && el.attributes.length === 1 && el.hasAttribute('style'); } };
}
function valueStyle(kind, value) {
  if (kind === 'backColor' || kind === 'hiliteColor') {
    var css = cssColour(value);
    return css === null ? null : spanStyle('background-color', css);
  }
  if (cssStyling) {  // (the CSS styling flag: color, font-family, font-size)
    var cv = kind === 'foreColor' ? cssColour(value) : kind === 'fontSize' ? legacyFontSize(value) : String(value);
    if (cv === null || (kind === 'fontName' && !cv)) return null;
    return spanStyle(kind === 'foreColor' ? 'color' : kind === 'fontName' ? 'font-family' : 'font-size', kind === 'fontSize' ? legacySizes[cv - 1] : cv);
  }
  var attr = kind === 'foreColor' ? 'color' : kind === 'fontName' ? 'face' : 'size';
  var v = kind === 'foreColor' ? commandColour(value) : kind === 'fontSize' ? legacyFontSize(value) : String(value);
  if (v === null || (kind === 'fontName' && !v)) return null;
  return { tag: 'FONT', set: function (el) { el.setAttribute(attr, v); }, own: function (el) { return el.nodeName === 'FONT'; } };
}
function setValue(sel, host, s) {
  var pieces = selectedTexts(sel.getRangeAt(0));
  pieces.forEach(function (t) {
    var p = t.parentNode;
    if (p !== host && s.own(p) && p.childNodes.length === 1) { s.set(p); return; }  // (round just this text: set again)
    var el = document.createElement(s.tag);
    s.set(el);
    t.before(el);
    el.appendChild(t);
  });
  if (pieces.length) sel.setBaseAndExtent(pieces[0], 0, pieces[pieces.length - 1], pieces[pieces.length - 1].length);
}
)JS"
R"JS(
// ---- the block commands (Editing APIs draft 7: insertOrderedList, insertUnorderedList, indent, outdent, the justify
// commands), with the results the draft's tests have (web-platform-tests editing/data). They act on the paragraphs the
// selection has some of: a block that holds one, or a run of inline nodes that a <br> or a block ends (cut, when its
// block holds more, into a copy of that block of its own). Indenting, outdenting and aligning take the outermost
// element that holds only selected paragraphs, as the draft's block-extended range has it. A <br> that ended a line a
// block now ends goes.
var paragraphTags = /^(P|DIV|H[1-6]|PRE|ADDRESS|LI|DT|DD|LISTING|XMP)$/;
var indentStyle = 'margin: 0 0 0 40px; border: none; padding: 0px;';
var blockTouched = [];  // (what a command made or split: where a <br> may now show nothing)
function blankText(n) { return n.nodeType === 3 && /^[ \t\n\r]*$/.test(n.data); }
function shown(kids) { return Array.prototype.filter.call(kids, function (k) { return !blankText(k); }); }
function lastShown(el) { var s = shown(el.childNodes); return s[s.length - 1] || null; }
function sibling(n, dir) {  // the sibling before (dir < 0) or after, past white space
  var s = dir < 0 ? n.previousSibling : n.nextSibling;
  while (s && blankText(s)) s = dir < 0 ? s.previousSibling : s.nextSibling;
  return s;
}
function blockNode(n) { return !!n && n.nodeType === 1 && isBlock(n); }
function isList(n) { return !!n && (n.nodeName === 'OL' || n.nodeName === 'UL'); }
function firstOf(u) { return Array.isArray(u) ? u[0] : u; }
function itemOf(n, host) {  // the list item round a node, inside host
  for (var e = n; e && e !== host; e = e.parentNode) if (e.nodeName === 'LI' && isList(e.parentNode)) return e;
  return null;
}
function textPoint(at) {  // a boundary point between nodes moved into the text next to it, where there is some
  var n = at[0], o = at[1], l;
  if (n.nodeType !== 1) return at;
  if (n.childNodes[o] && (l = firstLeaf(n.childNodes[o])).nodeType === 3) return [l, 0];
  if (n.childNodes[o - 1] && (l = lastLeaf(n.childNodes[o - 1])).nodeType === 3) return [l, l.length];
  return at;
}
function paragraphOf(leaf, host) {
  var box = leaf !== host && blockNode(leaf) ? leaf : blockOf(leaf, host) || host;
  var kids = box.childNodes, breaks = Array.prototype.some.call(kids, function (k) { return k.nodeName === 'BR' && sibling(k, 1); });
  if (box !== host && !breaks && !Array.prototype.some.call(kids, blockNode)) return box;
  var c = leaf;
  while (c.parentNode !== box) c = c.parentNode;
  if (blockNode(c)) return c;
  var first = c, last = c, run = [];
  while (first.previousSibling && !blockNode(first.previousSibling) && first.previousSibling.nodeName !== 'BR') first = first.previousSibling;
  while (last.nodeName !== 'BR' && last.nextSibling && !blockNode(last.nextSibling)) last = last.nextSibling;
  for (var n = first; ; n = n.nextSibling) { run.push(n); if (n === last) break; }
  if (box !== host && paragraphTags.test(box.nodeName)) run.cut = true;  // (to be cut into a block of its own)
  return run;
}
function selectedParagraphs(range, host) {
  var units = [], keys = [];
  var add = function (leaf) {
    if (!leaf || leaf === host || !host.contains(leaf)) return;
    var u = paragraphOf(leaf, host), key = firstOf(u);
    if (keys.indexOf(key) < 0) { keys.push(key); units.push(u); }
  };
  var root = range.commonAncestorContainer, n = range.startContainer, o = range.startOffset;
  if (range.collapsed) add(n.nodeType !== 1 ? n : n.childNodes[o] ? firstLeaf(n.childNodes[o]) : n.childNodes[o - 1] ? lastLeaf(n.childNodes[o - 1]) : n);
  else if (root.nodeType !== 1) add(root);
  else for (var w = document.createTreeWalker(root, NodeFilter.SHOW_ELEMENT | NodeFilter.SHOW_TEXT), k = w.nextNode(); k; k = w.nextNode()) {
    if (k.firstChild || !range.intersectsNode(k)) continue;
    if (k.nodeType === 3 && (unseen(k) || (k === range.endContainer && range.endOffset === 0) || (k === range.startContainer && range.startOffset === k.length))) continue;
    add(k);
  }
  return units;
}
// The outermost element (inside host) for each paragraph that holds only selected ones, or the paragraph
function extendUnits(units, host) {
  var covered = new Set(), tops = [], out = [];
  units.forEach(function (u) { (Array.isArray(u) ? u : [u]).forEach(function (n) { covered.add(n); }); });
  units.forEach(function (u) {
    var top = u;
    for (var p = firstOf(u).parentNode; p && p !== host && shown(p.childNodes).every(function (k) { return covered.has(k); }); p = p.parentNode) {
      covered.add(p);
      top = p;
    }
    tops.push(top);
  });
  tops.forEach(function (t) {
    var n = firstOf(t);
    if (out.indexOf(t) < 0 && !tops.some(function (o) { return !Array.isArray(o) && o !== n && o.contains(n); })) out.push(t);
  });
  return out;
}
function unwrap(el) { var kids = Array.from(el.childNodes); kids.forEach(function (k) { el.before(k); }); el.remove(); return kids; }
function rename(el, tag) {  // (attributes kept)
  var made = document.createElement(tag);
  Array.prototype.forEach.call(el.attributes, function (a) { made.setAttribute(a.name, a.value); });
  el.before(made);
  while (el.firstChild) made.appendChild(el.firstChild);
  el.remove();
  return made;
}
function wrapIn(nodes, el) {  // (a run's last <br> goes: el ends its line)
  var last = nodes[nodes.length - 1];
  if (nodes.length > 1 && last.nodeName === 'BR') { last.remove(); nodes = nodes.slice(0, -1); }
  nodes[0].before(el);
  nodes.forEach(function (n) { el.appendChild(n); });
  blockTouched.push(el);
  return el;
}
// Nodes in a row in parent moved out of it, to its level: at its start before it, at its end after it, else between it
// and a copy of it (no id) that takes what was after them. A parent left with nothing but white space goes.
function splitAround(parent, nodes) {
  var first = nodes[0], last = nodes[nodes.length - 1], i;
  var stop = last.nextSibling;
  if (!sibling(first, -1)) { while (parent.firstChild !== stop && parent.firstChild) parent.before(parent.firstChild); }
  else if (!sibling(last, 1)) { var moving = []; for (var n = first; n; n = n.nextSibling) moving.push(n); for (i = moving.length - 1; i >= 0; i--) parent.after(moving[i]); }
  else {
    var rest = parent.cloneNode(false);
    rest.removeAttribute('id');
    while (last.nextSibling) rest.appendChild(last.nextSibling);
    parent.after(rest);
    for (i = nodes.length - 1; i >= 0; i--) parent.after(nodes[i]);
    blockTouched.push(rest);
  }
  if (!shown(parent.childNodes).length) unwrap(parent);
  else blockTouched.push(parent);
}
function ownBlock(u) {  // a run cut out of its block into a copy of its own, now
  if (!Array.isArray(u) || !u.cut) return u;
  var box = u[0].parentNode, copy = box.cloneNode(false);
  copy.removeAttribute('id');
  splitAround(box, u);
  return wrapIn(u, copy);
}
function mergeLines(a, b) {  // b's content after a's, in a, with a line break between inline content
  while (a.nextSibling !== b) a.appendChild(a.nextSibling);
  var end = lastShown(a), start = shown(b.childNodes)[0];
  if (end && start && !blockNode(end) && end.nodeName !== 'BR' && !blockNode(start)) a.appendChild(document.createElement('br'));
  while (b.firstChild) a.appendChild(b.firstChild);
  b.remove();
  return a;
}
function joinSiblings(el, same) {  // el joined with an element next to it that same() accepts
  var next = sibling(el, 1), prev = sibling(el, -1);
  if (next && same(next)) mergeLines(el, next);
  if (prev && same(prev)) el = mergeLines(prev, el);
  blockTouched.push(el);
  return el;
}
function tidyBreaks() {
  var endsText = function (br) { var p = sibling(br, -1); return !!p && p.nodeName !== 'BR' && !blockNode(p); };
  blockTouched.forEach(function (n) {
    if (!n.parentNode) return;
    var before = sibling(n, -1), last = lastShown(n);
    if (blockNode(n) && before && before.nodeName === 'BR' && endsText(before)) before.remove();
    if (last && last.nodeName === 'BR' && endsText(last)) last.remove();
  });
}
)JS"
R"JS(
// Lists: a list in an item, made the item's sibling (as the commands' sublists are), with what followed it in an item
function sublistOut(li) {
  var list = li.parentNode, owner = list.parentNode, rest = [];
  if (!owner || owner.nodeName !== 'LI' || !isList(owner.parentNode)) return;
  for (var n = list.nextSibling; n; n = n.nextSibling) rest.push(n);
  owner.after(list);
  if (shown(rest).length) { var item = document.createElement('li'); list.after(item); rest.forEach(function (k) { item.appendChild(k); }); }
}
function runsInDivs(el) {  // the runs of inline content in el, each in a div (as the default paragraph separator)
  var run = [];
  var flush = function () { if (shown(run).length) wrapIn(run, document.createElement('div')); run = []; };
  Array.from(el.childNodes).forEach(function (k) { if (blockNode(k)) flush(); else { run.push(k); if (k.nodeName === 'BR') flush(); } });
  flush();
}
function outOfList(li, host) {  // a list item one level out: an item of the list round its list, or out of lists (a div)
  sublistOut(li);
  splitAround(li.parentNode, [li]);
  if (isList(li.parentNode)) return;
  if (Array.prototype.some.call(li.childNodes, blockNode)) { runsInDivs(li); unwrap(li); }
  else blockTouched.push(rename(li, 'div'));
}
// An indentation element (Editing APIs draft 2.x): a blockquote, or a div whose style sets a margin
function indentation(n) { return !!n && n.nodeType === 1 && (n.nodeName === 'BLOCKQUOTE' || (n.nodeName === 'DIV' && /(^|;)\s*margin/i.test(n.getAttribute('style') || ''))); }
function intoList(li, tag) {  // into a list of its kind next to it, else a new one
  // (the first thing in a simple indentation that follows a list of the kind goes into that list, as a list of its
  // own there, and the indentation goes once nothing is left in it: the draft's toggle lists, wrap's new parent)
  var holder = li.parentNode, prev = holder && simpleIndent(holder) && shown(holder.childNodes)[0] === li ? sibling(holder, -1) : null;
  if (prev && prev.nodeName === tag) {
    var last = lastShown(prev), sub = last && last.nodeName === tag ? last : prev.appendChild(document.createElement(tag));
    sub.appendChild(li);
    if (!shown(holder.childNodes).length) holder.remove();
    return sub;
  }
  var list = document.createElement(tag);
  li.before(list);
  list.appendChild(li);
  return joinSiblings(list, function (n) { return n.nodeName === tag; });
}
function listState(units, tag, host) {
  return units.length > 0 && units.every(function (u) { var li = itemOf(firstOf(u), host); return !!li && li.parentNode.nodeName === tag; });
}
function toggleList(units, tag, host) {  // (all in lists of the kind: out of them; else each paragraph an item of one)
  // (an indentation is no paragraph of its own: what it holds is)
  units = units.map(function (u) { return !Array.isArray(u) && indentation(u) ? Array.from(u.childNodes) : u; });
  var on = !listState(units, tag, host);
  units.map(ownBlock).forEach(function (u) {
    var li = itemOf(firstOf(u), host);
    if (!on) { if (li) outOfList(li, host); return; }
    if (li && li.parentNode.nodeName === tag) return;
    if (li) { sublistOut(li); splitAround(li.parentNode, [li]); }
    else if (!Array.isArray(u) && /^(P|DIV)$/.test(u.nodeName)) li = rename(u, 'li');
    else li = wrapIn(Array.isArray(u) ? u : [u], document.createElement('li'));
    intoList(li, tag);
  });
}
// Indenting: an item into a list of its own in its list (joining one next to it), anything else into a blockquote
function simpleIndent(el) {
  return el.nodeName === 'BLOCKQUOTE' && Array.prototype.every.call(el.attributes, function (a) {
    return a.name === 'style' && /^\s*((margin|border|padding)(-[a-z]+)*\s*:[^;]*(;\s*|$))*$/.test(a.value);
  });
}
function indentNode(t) {
  var nodes = Array.isArray(t) ? t : [t], parent = nodes[0].parentNode;
  if (isList(parent)) {
    var prev = sibling(nodes[0], -1), tail = prev && prev.nodeName === 'LI' && lastShown(prev);
    if (tail && tail.nodeName === parent.nodeName && shown(prev.childNodes).length > 1) prev.after(tail);  // (to join it)
    tail = nodes[0].nodeName === 'LI' && lastShown(nodes[0]);
    if (tail && tail.nodeName === parent.nodeName && shown(nodes[0].childNodes).length > 1) nodes[0].after(tail);
    var list = document.createElement(parent.nodeName);
    nodes[0].before(list);
    nodes.forEach(function (n) { list.appendChild(n); });
    joinSiblings(list, function (n) { return n.nodeName === list.nodeName; });
    return;
  }
  var bq = document.createElement('blockquote');
  bq.setAttribute('style', indentStyle);
  joinSiblings(wrapIn(nodes, bq), simpleIndent);
}
function outdentNode(t, host) {  // out of the indentation or list item nearest round it
  var nodes = Array.isArray(t) ? t : [t];
  if (isList(nodes[0])) { Array.from(nodes[0].children).forEach(function (li) { if (li.nodeName === 'LI') outOfList(li, host); }); return; }
  for (var a = nodes[0]; a && a !== host; a = a.parentNode) {
    if (a.nodeName === 'LI' && isList(a.parentNode)) return outOfList(a, host);
    if (a.nodeName !== 'BLOCKQUOTE') continue;
    if (a !== nodes[0]) while (nodes[0].parentNode !== a) nodes = [nodes[0].parentNode];
    var all = a === nodes[0] || shown(a.childNodes).every(function (k) { return nodes.indexOf(k) >= 0; });
    if (simpleIndent(a)) all ? unwrap(a) : splitAround(a, nodes);
    else {  // (one with more to it than an indentation: a div, what else is in it indented still)
      var div = rename(a, 'div'), group = [];
      var flush = function () { if (shown(group).length) wrapIn(group, document.createElement('blockquote')); group = []; };
      if (!all) Array.from(div.childNodes).forEach(function (k) { if (nodes.indexOf(k) >= 0) flush(); else group.push(k); });
      flush();
    }
    return;
  }
}
// Aligning: the alignment set on what is selected goes (a div or span that had only that, too); then each paragraph
// aligned otherwise goes into a div with text-align (joining one of that alignment next to it), or a list item's content
var justifyValues = { formatJustifyCenter: 'center', formatJustifyFull: 'justify', formatJustifyLeft: 'left', formatJustifyRight: 'right' };
function alignmentOf(u) {
  var el = Array.isArray(u) || u.nodeType !== 1 ? firstOf(u).parentNode : u, cs = getComputedStyle(el), a = cs.textAlign, rtl = cs.direction === 'rtl';
  return a === 'start' || !a ? (rtl ? 'right' : 'left') : a === 'end' ? (rtl ? 'left' : 'right') : a.replace(/^-webkit-/, '');
}
function simpleAlign(el) {
  return el.nodeName === 'DIV' && el.attributes.length > 0 && Array.prototype.every.call(el.attributes, function (a) {
    return a.name === 'align' || (a.name === 'style' && /^\s*text-align\s*:[^;]*;?\s*$/.test(a.value));
  });
}
function clearAlign(el) {  // its alignment taken off; true when nothing is left of it
  if (!el.hasAttribute('align') && !el.style.textAlign) return false;
  el.removeAttribute('align');
  el.style.removeProperty('text-align');
  if (el.getAttribute('style') === '') el.removeAttribute('style');
  return /^(DIV|SPAN)$/.test(el.nodeName) && !el.attributes.length;
}
function groupsOf(nodes, groups) {  // nodes in a row: each block a group, and each run of inline content
  var run = [];
  var flush = function () { if (shown(run).length) groups.push(run); run = []; };
  nodes.forEach(function (n) { if (blockNode(n)) { flush(); groups.push(n); } else { run.push(n); if (n.nodeName === 'BR') flush(); } });
  flush();
}
function justify(units, host, align) {
  var groups = [];
  extendUnits(units, host).map(ownBlock).forEach(function (t) {
    var nodes = [];
    (Array.isArray(t) ? t : [t]).forEach(function (n) {
      if (n.nodeType === 1) Array.from(n.querySelectorAll('[align], [style]')).forEach(function (e) { if (clearAlign(e)) unwrap(e); });
      nodes = nodes.concat(n.nodeType === 1 && clearAlign(n) ? unwrap(n) : [n]);
    });
    groupsOf(nodes, groups);
  });
  groups.forEach(function (g) {
    if (alignmentOf(g) === align) return;
    var div = document.createElement(Array.isArray(g) ? paragraphSeparator : 'div');  // (a loose line: in the separator)
    div.setAttribute('style', 'text-align: ' + align + ';');
    var nodes = Array.isArray(g) ? g : g.nodeName === 'LI' ? Array.from(g.childNodes) : [g];
    if (!nodes.length) return;
    joinSiblings(wrapIn(nodes, div), function (n) { return simpleAlign(n) && alignmentOf(n) === align; });
  });
}
function blockCommand(sel, host, kind) {
  var units = selectedParagraphs(sel.getRangeAt(0), host);
  if (!units.length) return;
  var a = textPoint([sel.anchorNode, sel.anchorOffset]), f = textPoint([sel.focusNode, sel.focusOffset]);
  blockTouched = [];
  if (kind === 'insertOrderedList' || kind === 'insertUnorderedList') toggleList(units, kind === 'insertOrderedList' ? 'OL' : 'UL', host);
  else if (kind === 'formatIndent') extendUnits(units, host).map(ownBlock).forEach(indentNode);
  else if (kind === 'formatOutdent') extendUnits(units, host).map(ownBlock).forEach(function (t) { outdentNode(t, host); });
  else justify(units, host, justifyValues[kind]);
  tidyBreaks();
  blockTouched = [];
  var fit = function (p) { return [p[0], Math.min(p[1], p[0].nodeType === 1 ? p[0].childNodes.length : p[0].length)]; };
  if (host.contains(a[0]) && host.contains(f[0])) sel.setBaseAndExtent.apply(sel, fit(a).concat(fit(f)));
}
function blockQuery(doc, c) {  // queryCommandState and queryCommandValue for them: [state, value]
  var host = commandHost(doc), sel = doc.getSelection(), units = host ? selectedParagraphs(sel.getRangeAt(0), host) : [];
  if (c === 'insertorderedlist' || c === 'insertunorderedlist') return [listState(units, c === 'insertorderedlist' ? 'OL' : 'UL', host), ''];
  var value = units.length ? alignmentOf(units[0]) : 'left', want = justifyValues[commands[c]];
  return [units.length > 0 && units.every(function (u) { return alignmentOf(u) === want; }), value];
}
)JS"
R"JS(
// Formatting with nothing selected (Editing APIs draft 2.2, state and value overrides): what a format or value command
// at a caret would do, kept for the text typed there next. Edits keep them, as the draft has it (a delete, a new
// paragraph or line, the block commands, insertHTML); a caret moved elsewhere drops them.
var overrides = null;  // { at: [node, offset], states: { bold: true, ... }, values: { foreColor: 'red', ... } }
function overridesNow(sel) {
  if (overrides && sel.rangeCount && sel.isCollapsed && sel.focusNode === overrides.at[0] && sel.focusOffset === overrides.at[1]) return overrides;
  return overrides = null;
}
function overridesAt(sel) { return overridesNow(sel) || (overrides = { at: [sel.focusNode, sel.focusOffset], states: {}, values: {} }); }
function styledNow(sel, style) { var o = overridesNow(sel); return o && style in o.states ? o.states[style] : formatState(sel, style); }
function applyOverrides(sel, host, o, at, length) {  // to the text just typed: font and span outside, then b, i, u, strike
  sel.setBaseAndExtent(at[0], at[1] - length, at[0], at[1]);
  ['foreColor', 'fontName', 'fontSize', 'backColor'].forEach(function (k) {
    var s = k in o.values && valueStyle(k, o.values[k]);
    if (s) setValue(sel, host, s);
  });
  ['bold', 'italic', 'underline', 'strikethrough'].forEach(function (k) {
    if (k in o.states && o.states[k] !== formatState(sel, k)) restyle(sel, host, formatFor(k), !o.states[k]);
  });
  var r = sel.getRangeAt(0);
  sel.collapse(r.endContainer, r.endOffset);
}
var removable = /^(ABBR|ACRONYM|B|BDI|BDO|BIG|BLINK|CITE|CODE|DFN|EM|FONT|I|INS|KBD|MARK|NOBR|Q|S|SAMP|SMALL|SPAN|STRIKE|STRONG|SUB|SUP|TT|U|VAR)$/;
function editEvent(type, kind, data, pasted) {
  var e = trustedEvent(type, true, type === 'beforeinput');
  Object.defineProperties(e, { inputType: { value: kind, enumerable: true }, data: { value: kind === 'insertText' || kind === 'insertLink' ? data : null, enumerable: true },
                               isComposing: { value: false, enumerable: true }, dataTransfer: { value: pasted, enumerable: true } });
  return e;
}
// What the editing keys and commands do (scripted: by execCommand, which fires no beforeinput)
function editStep(kind, data, scripted, extra) {
  var sel = document.getSelection();
  if (kind === 'copyPage') {  // (a copy outside editable content: at the element the selection ends in, else the body)
    var at = sel.rangeCount ? sel.focusNode : null, target = at && (at.nodeType === 1 ? at : at.parentElement);
    var c = clipboardEvent('copy', target || document.body || document.documentElement);
    return c[0] ? true : [c[1].getData('text/plain'), c[1].getData('text/html')];
  }
  if (kind === 'selectionHTML') return selectionMarkup(sel);
  if (!sel.rangeCount && document.activeElement && document.activeElement.isContentEditable) {  // (a focused host: the caret at its start)
    var a = document.activeElement, first = leafAfter(a, 0, a);
    first && first.nodeType === 3 ? sel.collapse(first, 0) : sel.collapse(a, 0);
  }
  if (!sel.rangeCount) return false;
  var host = editingHost(sel.focusNode);
  if (!host || !editingHost(sel.anchorNode)) return false;
  if (kind === 'query') return true;
  if (kind === 'left' || kind === 'right' || kind === 'wordleft' || kind === 'wordright') {  // (data "extend": with shift, the focus moves and the anchor stays)
    var to, r0 = sel.getRangeAt(0), back = kind === 'left' || kind === 'wordleft';
    if (kind === 'wordleft' || kind === 'wordright') to = wordMove([sel.focusNode, sel.focusOffset], host, back);
    else if (data === 'extend' || sel.isCollapsed) to = editMove(sel, host, kind);
    else to = back ? [r0.startContainer, r0.startOffset] : [r0.endContainer, r0.endOffset];
    if (to && editingHost(to[0]) === host) sel[data === 'extend' ? 'extend' : 'collapse'].apply(sel, inText(to));
    return true;
  }
  if (kind === 'selectAll') {  // (from its first text to its last, where it has text)
    var first = leafAfter(host, 0, host), last = leafBefore(host, host.childNodes.length, host);
    sel.setBaseAndExtent.apply(sel, (first && first.nodeType === 3 ? [first, 0] : [host, 0]).concat(last && last.nodeType === 3 ? [last, last.length] : [host, host.childNodes.length]));
    return true;
  }
  // copy and cut (Clipboard API 5.2): a cancelled event's data is what goes on the clipboard (the browser copies what
  // is selected otherwise, and then a cut deletes it); paste: what is on it, as text, unless the event is cancelled
  if (kind === 'copy' || kind === 'cut') {
    var c = clipboardEvent(kind, host);
    return c[0] ? true : [c[1].getData('text/plain'), c[1].getData('text/html')];
  }
  if (kind === 'paste') {
    if (!clipboardEvent('paste', host, data, extra)[0]) return true;
    kind = 'insertFromPaste';
  }
  // (a host of plain text only, contenteditable=plaintext-only: no formatting, and a new paragraph is a line break,
  // a newline in its text, as other engines make it)
  var plain = /^plaintext-only$/i.test(host.getAttribute('contenteditable') || '');
  if (plain && kind === 'insertParagraph') kind = 'insertLineBreak';
  if (/^(foreColor|backColor|hiliteColor|fontName|fontSize|removeFormat|insertHorizontalRule)$/.test(kind)) {  // (execCommand's)
    if (plain) return true;
    if (kind === 'insertHorizontalRule') {  // (its block split round a rule; the caret after it)
      var hr = document.createElement('hr'), after = editParagraph(sel, host), block = blockOf(after[0], host) || after[0];
      splitSpaces(after, host);
      block.before(hr);
      sel.collapse(hr.parentNode, indexOf(hr) + 1);
    } else if (sel.isCollapsed) {
      if (kind !== 'removeFormat' && valueStyle(kind, data)) overridesAt(sel).values[kind === 'hiliteColor' ? 'backColor' : kind] = data;
      return true;
    } else if (kind === 'removeFormat') restyle(sel, host, { tags: removable }, true);
    else {
      var s = valueStyle(kind, data);
      if (!s) return true;
      setValue(sel, host, s);
    }
    browserDispatch(host, editEvent('input', kind === 'removeFormat' ? 'formatRemove' : '', null, null));
    return true;
  }
  if (kind === 'insertHTML' || kind === 'createLink' || kind === 'unlink') {  // (execCommand's; links not in plain text)
    if (plain && kind !== 'insertHTML') return true;
    var type = kind === 'createLink' ? 'insertLink' : '';  // (Input Events 2 has no input type for the other two)
    if (kind === 'insertHTML') {
      var to = insertHTMLAt(sel, host, plain ? String(data).replace(/[&<>]/g, function (c) { return c === '&' ? '&amp;' : c === '<' ? '&lt;' : '&gt;'; }) : data);
      sel.collapse(to[0], to[1]);
    } else if (kind === 'createLink') {
      if (!data) return true;
      if (sel.isCollapsed) {  // (a link of the URL itself, selected)
        var a = document.createElement('a');
        a.href = data;
        a.textContent = data;
        var spot = insertHTMLAt(sel, host, a.outerHTML, true), made = spot[0].nodeType === 3 ? spot[0] : null;
        if (made) sel.setBaseAndExtent(made, 0, made, made.length);
      } else restyle(sel, host, Object.assign({ make: function () { var a = document.createElement('a'); a.href = data; return a; },
                                                same: function (n) { return n.getAttribute('href') === data; } }, linkStyle), false);
    } else if (!sel.isCollapsed) restyle(sel, host, linkStyle, true);
    else return true;
    browserDispatch(host, editEvent('input', type, data, null));
    return true;
  }
  if (kind === 'insertOrderedList' || kind === 'insertUnorderedList' || kind === 'formatIndent' || kind === 'formatOutdent' || kind in justifyValues) {
    if (plain) return true;
    blockCommand(sel, host, kind);
    browserDispatch(host, editEvent('input', kind, null, null));
    return true;
  }
  var formats = { formatBold: 'bold', formatItalic: 'italic', formatUnderline: 'underline', formatStrikeThrough: 'strikethrough' };
  if (kind in formats) {  // (nothing selected: the style kept for what is typed next, and no input event)
    if (plain || (!scripted && !browserDispatch(host, editEvent('beforeinput', kind, null, null)))) return true;
    if (sel.isCollapsed) { overridesAt(sel).states[formats[kind]] = !styledNow(sel, formats[kind]); return true; }
    format(sel, host, formats[kind]);
    browserDispatch(host, editEvent('input', kind, null, null));
    return true;
  }
  // (an editing host's paste has its text in dataTransfer, not data: Input Events 2, 4.2)
  var deleting = /^delete/.test(kind), pasted = null;
  if (kind === 'insertFromPaste') {
    pasted = new DataTransfer();
    pasted.setData('text/plain', data);
    if (extra) pasted.setData('text/html', extra);
  }
  // (a word's delete with nothing selected: to where a move by a word would go)
  var range = sel.isCollapsed && (kind === 'deleteWordBackward' || kind === 'deleteWordForward')
              ? rangeTo(sel, wordMove([sel.focusNode, sel.focusOffset], host, kind === 'deleteWordBackward')) : sel.getRangeAt(0), at;
  if (deleting && range.collapsed && kind !== 'deleteContentBackward' && kind !== 'deleteContentForward') return true;  // (nothing to delete)
  if (!scripted && !browserDispatch(host, editEvent('beforeinput', kind, data, pasted))) return true;
  var typing = kind === 'insertText' ? overridesNow(sel) : null;
  if (!range.collapsed) {  // (what is selected goes first, and is all a delete does)
    range.deleteContents();
    sel.collapse(range.startContainer, range.startOffset);
    if (deleting) {
      at = [range.startContainer, range.startOffset];
      rebalance(at[0], at[1], host);
      var blk = blockOf(at[0], host);
      keepLine(blk || host);
      if (!host.contains(at[0])) at = [blk || host, 0];  // (text left empty went: the caret at the start of its line)
    }
  }
  if (!at) {
    if (kind === 'insertText') {
      at = insertTextAt(sel.focusNode, sel.focusOffset, data);
      rebalance(at[0], at[1], host);
      rebalance(at[0], at[1] - data.length, host);
      if (typing && data) {  // (the styles kept for it)
        applyOverrides(sel, host, typing, at, data.length);
        at = [sel.focusNode, sel.focusOffset];
        overrides = null;
      }
    } else if (kind === 'insertFromPaste' && extra && !plain) {  // (markup, without what would run)
      at = insertHTMLAt(sel, host, pasteFragment(extra));
    } else if (kind === 'insertFromPaste') {  // (text; each line after the first a new paragraph)
      data.split(/\r\n|\r|\n/).forEach(function (line, i) {
        if (i) { sel.collapse.apply(sel, at); at = editParagraph(sel, host); }
        var p = i ? at : [sel.focusNode, sel.focusOffset];
        if (line) {
          at = insertTextAt(p[0], p[1], line);
          rebalance(at[0], at[1], host);
          rebalance(at[0], at[1] - line.length, host);
        } else at = p;
      });
    } else if (kind === 'deleteContentBackward' || kind === 'deleteContentForward') {
      at = editDelete(sel, host, kind === 'deleteContentBackward');
      if (!at) return true;
      rebalance(at[0], at[1], host);
    } else if (kind === 'insertParagraph') {
      at = editParagraph(sel, host);
      splitSpaces(at, host);
    } else if (kind === 'insertLineBreak' && plain) {
      at = insertTextAt(sel.focusNode, sel.focusOffset, '\n');
    } else if (kind === 'insertLineBreak') {
      at = editLineBreak(sel, host);
      splitSpaces(at, host);
    }
  }
  if (at) sel.collapse.apply(sel, inText(at));
  browserDispatch(host, editEvent('input', kind, data, pasted));
  return true;
}
)JS"
R"JS(
// ---- undo and redo (Editing APIs, 8; Input Events 2: historyUndo, historyRedo). Each edit keeps the mutations it
// made (recorded as they happen) and where the selection was before and after it; undoing makes their inverse, in
// reverse order, which is itself recorded so that redoing can make the inverse of that. Nodes keep their identity.
// Typing runs on in one step until another kind of edit comes.
var undoSteps = [], redoSteps = [], mutating = /^(insertText|insertFromPaste|insertParagraph|insertLineBreak|delete|format|insertHTML|createLink|unlink|foreColor|backColor|hiliteColor|fontName|fontSize|removeFormat|insertHorizontalRule|insertOrderedList|insertUnorderedList|paste)/;
function recording(host, fn) {
  var rec = new MutationObserver(function () {});
  rec.observe(host, { childList: true, subtree: true, characterData: true, characterDataOldValue: true, attributes: true, attributeOldValue: true });
  try { fn(); } finally { var got = rec.takeRecords(); rec.disconnect(); }
  return got;
}
function undoRecords(recs) {
  for (var i = recs.length - 1; i >= 0; i--) {
    var r = recs[i];
    if (r.type === 'characterData') r.target.data = r.oldValue;
    else if (r.type === 'attributes') {
      if (r.oldValue === null) r.target.removeAttribute(r.attributeName);
      else r.target.setAttribute(r.attributeName, r.oldValue);
    } else {
      Array.from(r.addedNodes).forEach(function (n) { if (n.parentNode === r.target) n.remove(); });
      var next = r.nextSibling && r.nextSibling.parentNode === r.target ? r.nextSibling : null;
      var prev = r.previousSibling && r.previousSibling.parentNode === r.target ? r.previousSibling : null;
      Array.from(r.removedNodes).forEach(function (n) {
        r.target.insertBefore(n, next || (prev ? prev.nextSibling : r.target.firstChild));
        prev = n;
      });
    }
  }
}
function selectionNow() { var s = document.getSelection(); return s.rangeCount ? [s.anchorNode, s.anchorOffset, s.focusNode, s.focusOffset] : null; }
function selectionBack(at) { if (at) try { document.getSelection().setBaseAndExtent(at[0], at[1], at[2], at[3]); } catch (e) {} }
function history(kind, host, scripted) {  // historyUndo or historyRedo, of host's steps
  var from = kind === 'historyUndo' ? undoSteps : redoSteps, to = kind === 'historyUndo' ? redoSteps : undoSteps;
  var step = null;
  for (var i = from.length - 1; i >= 0 && !step; i--) if (from[i].host === host) step = from.splice(i, 1)[0];
  if (!step) return true;
  if (!scripted && !browserDispatch(host, editEvent('beforeinput', kind, null, null))) { from.push(step); return true; }
  step.records = recording(host, function () { undoRecords(step.records); });
  selectionBack(kind === 'historyUndo' ? step.before : step.after);
  step.open = false;
  to.push(step);
  browserDispatch(host, editEvent('input', kind, null, null));
  return true;
}
function editHook(kind, data, scripted, extra) {
  if (kind === 'historyUndo' || kind === 'historyRedo') {
    var s0 = document.getSelection(), h = s0.rangeCount ? editingHost(s0.focusNode) : null;
    if (!h && document.activeElement && document.activeElement.isContentEditable) h = editingHost(document.activeElement);
    return h ? history(kind, h, scripted) : false;
  }
  if (!mutating.test(kind)) return editStep(kind, data, scripted, extra);
  var sel = document.getSelection(), host = sel.rangeCount ? editingHost(sel.focusNode) : null, before = selectionNow(), result;
  if (!host) return editStep(kind, data, scripted, extra);
  overridesNow(sel);  // (dropped if the caret has moved since)
  var records = recording(host, function () { result = editStep(kind, data, scripted, extra); });
  if (overrides && sel.rangeCount && sel.isCollapsed) overrides.at = [sel.focusNode, sel.focusOffset];
  else overrides = null;
  if (records.length) {
    var last = undoSteps[undoSteps.length - 1], typing = kind === 'insertText' && !scripted;
    if (typing && last && last.open && last.host === host) { last.records = last.records.concat(records); last.after = selectionNow(); }
    else {
      if (last) last.open = false;
      undoSteps.push({ host: host, records: records, before: before, after: selectionNow(), open: typing });
      if (undoSteps.length > 100) undoSteps.shift();
    }
    redoSteps.length = 0;
  }
  return result;
}
G.__editHook(function (kind, data, extra, control) {
  if (control) {  // a text control's copy, cut or paste (Clipboard API 5.2): [text, markup] of its clipboardData when cancelled
    var c = clipboardEvent(kind, control, kind === 'paste' ? data : undefined, kind === 'paste' ? extra : undefined);
    return c[0] || [c[1].getData('text/plain'), c[1].getData('text/html')];
  }
  return editHook(kind, data, false, extra);
});
delete G.__editHook;
// execCommand (Editing APIs draft, 7): the commands above where the selection is in an editing host, true when done
var commands = { bold: 'formatBold', italic: 'formatItalic', underline: 'formatUnderline', strikethrough: 'formatStrikeThrough',
                 inserthtml: 'insertHTML', createlink: 'createLink', unlink: 'unlink', forecolor: 'foreColor', backcolor: 'backColor',
                 hilitecolor: 'hiliteColor', fontname: 'fontName', fontsize: 'fontSize', removeformat: 'removeFormat',
                 inserthorizontalrule: 'insertHorizontalRule', undo: 'historyUndo', redo: 'historyRedo',
                 insertorderedlist: 'insertOrderedList', insertunorderedlist: 'insertUnorderedList', indent: 'formatIndent',
                 outdent: 'formatOutdent', justifycenter: 'formatJustifyCenter', justifyfull: 'formatJustifyFull',
                 justifyleft: 'formatJustifyLeft', justifyright: 'formatJustifyRight',
                 inserttext: 'insertText', delete: 'deleteContentBackward', forwarddelete: 'deleteContentForward',
                 insertparagraph: 'insertParagraph', insertlinebreak: 'insertLineBreak', selectall: 'selectAll' };
var blockCommands = /^(insert(un)?orderedlist|indent|outdent|justify(center|full|left|right))$/;
function commandHost(doc) { var s = doc.getSelection(); return doc === document && s && s.rangeCount ? editingHost(s.focusNode) : null; }
function commandEnabled(doc, command) {  // (formatting: not in a host of plain text only)
  var c = String(command).toLowerCase(), host = commandHost(doc);
  if (c === 'undo' || c === 'redo') return !!host;
  return c in commands && !!host && !((c in formatStyles || blockCommands.test(c)) && /^plaintext-only$/i.test(host.getAttribute('contenteditable') || ''));
}
// The miscellaneous commands that set a flag (always enabled; true when the value is one they take)
var flagCommands = {
  stylewithcss: function (v) { cssStyling = String(v).toLowerCase() !== 'false'; return true; },
  usecss: function (v) { cssStyling = String(v).toLowerCase() === 'false'; return true; },
  defaultparagraphseparator: function (v) {
    v = String(v).toLowerCase();
    if (v !== 'p' && v !== 'div') return false;
    paragraphSeparator = v;
    return true;
  }
};
Document.prototype.execCommand = function execCommand(command, showUI, value) {
  var flag = flagCommands[String(command).toLowerCase()];
  if (flag) return this === document && flag(value);
  var kind = commands[String(command).toLowerCase()];
  if (!kind || !commandEnabled(this, command)) return false;
  var valued = /^(insertText|insertHTML|createLink|foreColor|backColor|hiliteColor|fontName|fontSize)$/.test(kind);
  editHook(kind, valued ? String(value === undefined || value === null ? '' : value) : '', true);
  return true;
};
Document.prototype.queryCommandSupported = function queryCommandSupported(command) { var c = String(command).toLowerCase(); return c in commands || c in flagCommands; };
Document.prototype.queryCommandEnabled = function queryCommandEnabled(command) {
  var c = String(command).toLowerCase(), host = commandHost(this);  // (undo and redo: when there is a step to take)
  if (c in flagCommands) return true;
  if (c === 'undo' || c === 'redo') return !!host && (c === 'undo' ? undoSteps : redoSteps).some(function (s) { return s.host === host; });
  return commandEnabled(this, command);
};
Document.prototype.queryCommandState = function queryCommandState(command) {
  var c = String(command).toLowerCase();
  if (c === 'stylewithcss') return cssStyling;
  if (blockCommands.test(c) && c !== 'indent' && c !== 'outdent') return !!commandHost(this) && blockQuery(this, c)[0];
  return c in formatStyles && !!commandHost(this) && styledNow(this.getSelection(), c);
};
Document.prototype.queryCommandIndeterm = function queryCommandIndeterm() { return false; };
// (a command's value: the alignment for the justify commands, and none, '', for the others here, as the draft has it;
// Chrome gives a state's "true" or "false" for bold and the lists)
Document.prototype.queryCommandValue = function queryCommandValue(command) {
  var c = String(command).toLowerCase();
  if (c === 'defaultparagraphseparator') return paragraphSeparator;
  return /^justify/.test(c) && blockCommands.test(c) && commandHost(this) ? blockQuery(this, c)[1] : '';
};
)JS"
R"JS(
// navigator.sendBeacon (Beacon 3.1): the data POSTed to an http(s) URL with keepalive and credentials, in no-cors
// mode unless its type is not a CORS-safelisted one; true once it is queued, false when it is more than the
// keepalive quota of 64 KiB (FormData's length is only known once it is sent: it is not held back)
navigator.sendBeacon = function sendBeacon(url, data) {
  if (arguments.length < 1) throw new TypeError("Failed to execute 'sendBeacon' on 'Navigator': 1 argument required, but only 0 present.");
  var u;
  try { u = new URL(String(url), document.baseURI); } catch (e) { throw new TypeError("Failed to execute 'sendBeacon' on 'Navigator': The URL argument is ill-formed or unsupported."); }
  if (u.protocol !== 'http:' && u.protocol !== 'https:') throw new TypeError("Failed to execute 'sendBeacon' on 'Navigator': Beacons are only supported over HTTP(S).");
  var size = 0, type = null;
  if (data !== undefined && data !== null) {
    if (typeof data === 'string' || (typeof data !== 'object')) { data = String(data); size = new TextEncoder().encode(data).length; type = 'text/plain'; }
    else if (data instanceof Blob) { size = data.size; type = data.type || null; }
    else if (data instanceof ArrayBuffer || ArrayBuffer.isView(data)) size = data.byteLength;
    else if (data instanceof URLSearchParams) { size = data.toString().length; type = 'application/x-www-form-urlencoded'; }
    else if (data instanceof FormData) type = 'multipart/form-data';
  }
  if (size > 65536) return false;
  var safe = type === null || /^(text\/plain|application\/x-www-form-urlencoded|multipart\/form-data)(;|$)/i.test(type);
  var init = { method: 'POST', keepalive: true, credentials: 'include', mode: safe ? 'no-cors' : 'cors' };
  if (data !== undefined && data !== null) init.body = data;
  fetchAs(2, u.href, init).catch(function () {});
  return true;
};
)JS"
R"JS(
// ---- XMLHttpRequest (XHR Standard) and ProgressEvent (XHR 5), with the parts of Fetch, MIME Sniffing and Encoding
// they use
var windowGlobal = !G.__workerScope;  // (a window's, where synchronous requests are restricted; not a worker's)
var dateNow = Date.now, xhrSetTimeout = setTimeout, xhrClearTimeout = clearTimeout;
var parseJSON = JSON.parse;
function asciiLower(s) { return s.replace(/[A-Z]+/g, function (c) { return c.toLowerCase(); }); }
function byteString(v, fail) {  // WebIDL ByteString
  var s = domString(v);
  if (/[^\x00-\xff]/.test(s)) throw new TypeError(fail + 'Value is not a valid ByteString.');
  return s;
}
// HTTP's grammar (Fetch 2.2, MIME Sniffing 2): a token
var httpToken = /^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/;
function httpSpace(c) { return c === '\t' || c === '\n' || c === '\r' || c === ' '; }
// Collect an HTTP quoted string (Fetch 2.2) from s at at.i: the string as it is written, or with extract its value
function quotedString(s, at, extract) {
  var start = at.i, value = '';
  for (at.i++; ;) {
    while (at.i < s.length && s[at.i] !== '"' && s[at.i] !== '\\') value += s[at.i++];
    if (at.i >= s.length) break;
    if (s[at.i++] !== '\\') break;
    if (at.i >= s.length) { value += '\\'; break; }
    value += s[at.i++];
  }
  return extract ? value : s.slice(start, at.i);
}
// Get, decode, and split a header value (Fetch 2.2.2): its comma-separated parts, a quoted string kept whole
function splitHeaderValue(input) {
  var at = { i: 0 }, values = [], value = '';
  for (;;) {
    while (at.i < input.length && input[at.i] !== '"' && input[at.i] !== ',') value += input[at.i++];
    if (at.i < input.length && input[at.i] === '"') {
      value += quotedString(input, at, false);
      if (at.i < input.length) continue;
    }
    values.push(value.replace(/^[\t ]+|[\t ]+$/g, ''));
    value = '';
    if (at.i >= input.length) return values;
    at.i++;  // (past the comma)
  }
}
// Parse a MIME type (MIME Sniffing 4.4): { type, subtype, params (a Map) }, or null for failure
function parseMime(input) {
  input = input.replace(/^[\t\n\r ]+|[\t\n\r ]+$/g, '');
  var slash = input.indexOf('/');
  if (slash < 0 || !httpToken.test(input.slice(0, slash))) return null;
  var semicolon = input.indexOf(';', slash);
  if (semicolon < 0) semicolon = input.length;
  var subtype = input.slice(slash + 1, semicolon).replace(/[\t\n\r ]+$/, '');
  if (!httpToken.test(subtype)) return null;
  var mime = { type: asciiLower(input.slice(0, slash)), subtype: asciiLower(subtype), params: new Map() }, at = { i: semicolon };
  while (at.i < input.length) {
    at.i++;  // (past the semicolon)
    while (at.i < input.length && httpSpace(input[at.i])) at.i++;
    var nameStart = at.i;
    while (at.i < input.length && input[at.i] !== ';' && input[at.i] !== '=') at.i++;
    var name = asciiLower(input.slice(nameStart, at.i)), value;
    if (at.i < input.length) {
      if (input[at.i] === ';') continue;
      at.i++;  // (past the equals sign)
    }
    if (at.i >= input.length) break;
    if (input[at.i] === '"') {
      value = quotedString(input, at, true);
      while (at.i < input.length && input[at.i] !== ';') at.i++;
    } else {
      var end = input.indexOf(';', at.i);
      if (end < 0) end = input.length;
      value = input.slice(at.i, end).replace(/[\t\n\r ]+$/, '');
      at.i = end;
      if (value === '') continue;
    }
    if (httpToken.test(name) && /^[\t\x20-\x7e\x80-\xff]*$/.test(value) && !mime.params.has(name)) mime.params.set(name, value);
  }
  return mime;
}
function mimeEssence(m) { return m.type + '/' + m.subtype; }
function serializeMime(m) {  // MIME Sniffing 4.5: a value that is not a token quoted
  var s = mimeEssence(m);
  m.params.forEach(function (v, k) { s += ';' + k + '=' + (httpToken.test(v) ? v : '"' + v.replace(/["\\]/g, '\\$&') + '"'); });
  return s;
}
function isXmlMime(m) { return /\+xml$/.test(m.subtype) || mimeEssence(m) === 'text/xml' || mimeEssence(m) === 'application/xml'; }
// A header list ([name, value] pairs, Fetch 2.2.2): get (its values combined, or null), set, combine
function headerGet(list, name) {
  var lower = asciiLower(name), out = null;
  for (var h of list) if (asciiLower(h[0]) === lower) out = out === null ? h[1] : out + ', ' + h[1];
  return out;
}
function headerSet(list, name, value) {
  var lower = asciiLower(name), at = -1;
  for (var i = list.length - 1; i >= 0; i--) if (asciiLower(list[i][0]) === lower) { if (at >= 0) list.splice(at, 1); at = i; }
  if (at >= 0) list[at][1] = value; else list.push([name, value]);
}
function headerCombine(list, name, value) {
  var lower = asciiLower(name);
  for (var h of list) if (asciiLower(h[0]) === lower) { h[1] += ', ' + value; return; }
  list.push([name, value]);
}
function extractMime(list) {  // Fetch 3.1.x, extract a MIME type: the last that parses, a charset carried over; null: failure
  var raw = headerGet(list, 'Content-Type'), charset = null, essence = null, mime = null;
  if (raw === null) return null;
  for (var value of splitHeaderValue(raw)) {
    var t = parseMime(value);
    if (!t || mimeEssence(t) === '*/*') continue;
    mime = t;
    if (mimeEssence(mime) !== essence) {
      charset = mime.params.has('charset') ? mime.params.get('charset') : null;
      essence = mimeEssence(mime);
    } else if (!mime.params.has('charset') && charset !== null) mime.params.set('charset', charset);
  }
  return mime;
}
function extractLength(list) {  // Fetch 3.1.x, extract a length: a number, or null (none, or failure)
  var raw = headerGet(list, 'Content-Length'), candidate = null;
  if (raw === null) return null;
  for (var value of splitHeaderValue(raw)) {
    if (candidate === null) candidate = value;
    else if (value !== candidate) return null;
  }
  return /^[0-9]+$/.test(candidate) ? Number(candidate) : null;
}
function forbiddenMethod(m) { return /^(connect|trace|track)$/i.test(m); }  // (Fetch 2.2.1)
function normalizeMethod(m) { return /^(delete|get|head|options|post|put)$/i.test(m) ? m.toUpperCase() : m; }
function forbiddenRequestHeader(name, value) {  // Fetch 2.2.2
  if (/^(accept-charset|accept-encoding|access-control-request-headers|access-control-request-method|connection|content-length|cookie|cookie2|date|dnt|expect|host|keep-alive|origin|referer|set-cookie|te|trailer|transfer-encoding|upgrade|via|proxy-.*|sec-.*)$/i.test(name)) return true;
  return /^(x-http-method|x-http-method-override|x-method-override)$/i.test(name) && splitHeaderValue(value).some(forbiddenMethod);
}
// Get an encoding (Encoding 4.2): its name, lowercase, or null for failure
function encodingOf(label) {
  label = label.replace(/^[\t\n\f\r ]+|[\t\n\f\r ]+$/g, '');
  if (/^(csiso2022kr|hz-gb-2312|iso-2022-cn|iso-2022-cn-ext|iso-2022-kr|replacement)$/i.test(label)) return 'replacement';
  try { return new TextDecoder(label).encoding; } catch (e) { return null; }
}
function encodingName(e) {  // an encoding's name as the Encoding Standard writes it (a document's characterSet)
  return e === 'big5' ? 'Big5' : e === 'shift_jis' ? 'Shift_JIS' : /^(utf-|iso-|koi8|euc-|ibm|gbk$)/.test(e) ? e.toUpperCase() : e;
}
function decodeBytes(bytes, fallback) {  // Encoding 6, decode: by a byte order mark's encoding, else the fallback
  var bom = bytes[0] === 0xEF && bytes[1] === 0xBB && bytes[2] === 0xBF ? 'utf-8' : bytes[0] === 0xFE && bytes[1] === 0xFF ? 'utf-16be' :
            bytes[0] === 0xFF && bytes[1] === 0xFE ? 'utf-16le' : null, encoding = bom || fallback;
  if (encoding === 'replacement') return bytes.length ? '\uFFFD' : '';
  return new TextDecoder(encoding).decode(bytes);
}
// An XML document's encoding as XML 1.0 (4.3.3, Appendix F) finds it without a byte order mark: UTF-16 by how its
// first characters are written, else what its XML declaration names, else UTF-8
function xmlEncoding(bytes) {
  if (bytes[0] === 0x3C && bytes[1] === 0 && bytes[2] === 0x3F && bytes[3] === 0) return 'utf-16le';
  if (bytes[0] === 0 && bytes[1] === 0x3C && bytes[2] === 0 && bytes[3] === 0x3F) return 'utf-16be';
  var head = String.fromCharCode.apply(null, bytes.subarray(0, 1024));
  var m = /^<\?xml[\t\n\r ][^?>]*?encoding[\t\n\r ]*=[\t\n\r ]*(["'])([A-Za-z][A-Za-z0-9._-]*)\1/.exec(head);
  return (m && encodingOf(m[2])) || 'utf-8';
}
)JS"
R"JS(
// The algorithm for extracting a character encoding from a meta element (HTML 2.6.x): an encoding, or null
function metaCharset(s) {
  var lower = asciiLower(s), space = /[\t\n\f\r ]/;
  for (var i = 0; ;) {
    i = lower.indexOf('charset', i);
    if (i < 0) return null;
    for (i += 7; i < s.length && space.test(s[i]); i++);
    if (s[i] !== '=') continue;
    for (i++; i < s.length && space.test(s[i]); i++);
    var c = s[i];
    if (c === '"' || c === "'") {
      var end = s.indexOf(c, i + 1);
      return end < 0 ? null : encodingOf(s.slice(i + 1, end));
    }
    return c === undefined ? null : encodingOf(/^[^\t\n\f\r ;]*/.exec(s.slice(i))[0]);
  }
}
// Prescan a byte stream to determine its encoding (HTML 13.2.3.2), its first 1024 bytes: an encoding, or null
function prescanEncoding(bytes) {
  var s = String.fromCharCode.apply(null, bytes.subarray(0, 1024)), at = 0;
  function space(c) { return c === '\t' || c === '\n' || c === '\f' || c === '\r' || c === ' '; }
  function lowerByte(c) { return c >= 'A' && c <= 'Z' ? c.toLowerCase() : c; }
  function attribute() {  // get an attribute: [name, value], or null when there is none (or the bytes ran out)
    while (space(s[at]) || s[at] === '/') at++;
    if (at >= s.length || s[at] === '>') return null;
    var name = '', value = '';
    for (;; at++) {
      var c = s[at];
      if (c === undefined) return null;
      if (c === '=' && name !== '') break;
      if (space(c)) {
        while (space(s[at])) at++;
        if (s[at] !== '=') return at < s.length ? [name, ''] : null;
        break;
      }
      if (c === '/' || c === '>') return [name, ''];
      name += lowerByte(c);
    }
    for (at++; space(s[at]); at++);
    var quote = s[at];
    if (quote === '"' || quote === "'") {
      for (at++; at < s.length; at++) {
        if (s[at] === quote) { at++; return [name, value]; }
        value += lowerByte(s[at]);
      }
      return null;
    }
    if (quote === '>') return [name, ''];
    for (; at < s.length; at++) {
      if (space(s[at]) || s[at] === '>') return [name, value];
      value += lowerByte(s[at]);
    }
    return null;
  }
  for (; at < s.length; at++) {
    if (s.startsWith('<!--', at)) {
      var close = s.indexOf('-->', at + 2);
      if (close < 0) return null;
      at = close + 2;
    } else if (/^<meta[\t\n\f\r /]/i.test(s.substr(at, 6))) {
      at += 5;
      var seen = [], gotPragma = false, needPragma = null, charset = null, a;  // (charset false: failure)
      while ((a = attribute())) {
        if (seen.indexOf(a[0]) >= 0) continue;
        seen.push(a[0]);
        if (a[0] === 'http-equiv') { if (a[1] === 'content-type') gotPragma = true; }
        else if (a[0] === 'content') {
          var found = metaCharset(a[1]);
          if (found !== null && charset === null) { charset = found; needPragma = true; }
        } else if (a[0] === 'charset') { charset = encodingOf(a[1]) || false; needPragma = false; }
      }
      if (needPragma === null || (needPragma && !gotPragma) || !charset) continue;
      return charset === 'utf-16be' || charset === 'utf-16le' ? 'utf-8' : charset === 'x-user-defined' ? 'windows-1252' : charset;
    } else if (/^<\/?[A-Za-z]/.test(s.substr(at, 3))) {
      while (at < s.length && !space(s[at]) && s[at] !== '>') at++;
      while (attribute());
    } else if (/^<[!\/?]/.test(s.substr(at, 2))) {
      at = s.indexOf('>', at + 1);
      if (at < 0) return null;
    }
  }
  return null;
}

class ProgressEvent extends Event {
  constructor(type) {
    var init = arguments[1], fail = "Failed to construct 'ProgressEvent': ";
    if (arguments.length < 1) throw new TypeError(fail + '1 argument required, but only 0 present.');
    if (init !== undefined && init !== null && Object(init) !== init) throw new TypeError(fail + "The provided value is not of type 'ProgressEventInit'.");
    super(type, init);
    delete this.lengthComputable;  // (the engine's Event leaves its init's members on the event: these are the prototype's)
    delete this.loaded;
    delete this.total;
    var d = { lengthComputable: false, loaded: 0, total: 0 };
    if (init !== undefined && init !== null) {  // (ProgressEventInit's members after EventInit's, in order)
      d.lengthComputable = !!init.lengthComputable;
      for (var member of ['loaded', 'total']) {
        var v = init[member];
        if (v === undefined) continue;
        d[member] = +v;
        if (!isFinite(d[member])) throw new TypeError(fail + "Failed to read the '" + member + "' property from 'ProgressEventInit': The provided double value is non-finite.");
      }
    }
    progressData.set(this, d);
  }
  get lengthComputable() { return progressOf(this).lengthComputable; }
  get loaded() { return progressOf(this).loaded; }
  get total() { return progressOf(this).total; }
}
enumerableMembers(ProgressEvent);
var progressData = new WeakMap();
function progressOf(e) {
  var d = progressData.get(e);
  if (!d) throw new TypeError('Illegal invocation');
  return d;
}
// Fire a progress event (XHR 5.1) or a plain event (readystatechange) at a target
function fireProgress(target, type, transmitted, length, computable) {  // (computable: unless the length is 0)
  var e = trustedEvent(type, false, false);
  Object.setPrototypeOf(e, ProgressEvent.prototype);
  progressData.set(e, { lengthComputable: computable === undefined ? length !== 0 : computable, loaded: transmitted, total: length });
  browserDispatch(target, e);
}
function fireReadyStateChange(s) { browserDispatch(s.xhr, trustedEvent('readystatechange', false, false)); }

var xhrKey = {}, xhrStates = new WeakMap(), responseFailure = {};
// a response that is a network error; another is { status, statusText, url, headers, bodyNull }
var networkError = Object.freeze({ error: true, status: 0, statusText: '', url: '', headers: [], bodyNull: true });
class XMLHttpRequestEventTarget extends EventTarget {
  constructor() {
    if (arguments[0] !== xhrKey) throw new TypeError('Illegal constructor');
    super();
  }
}
['onloadstart', 'onprogress', 'onabort', 'onerror', 'onload', 'ontimeout', 'onloadend'].forEach(function (n) { eventHandler(XMLHttpRequestEventTarget.prototype, n); });
class XMLHttpRequestUpload extends XMLHttpRequestEventTarget {
  constructor() {
    if (arguments[0] !== xhrKey) throw new TypeError('Illegal constructor');
    super(xhrKey);
  }
}
function xhrOf(x) {
  var s = xhrStates.get(x);
  if (!s) throw new TypeError('Illegal invocation');
  return s;
}
function forgetResponse(s) {  // (the received bytes, and what was made of them)
  s.chunks = [];
  s.received = 0;
  s.bytes = null;
  s.text = null;
  s.responseObject = null;
}
function receivedBytes(s) {
  if (s.bytes) return s.bytes;
  var all = new Uint8Array(s.received), at = 0;
  for (var c of s.chunks) { all.set(c, at); at += c.length; }
  s.chunks = [all];
  return s.bytes = all;
}
function responseMime(s) { return extractMime(s.response.headers) || parseMime('text/xml'); }
function finalMime(s) { return s.overrideMime || responseMime(s); }
function finalEncoding(s) {  // (not the final MIME type's charset: XHR 3.6.6 says that would not be web compatible)
  var label = null, override = s.overrideMime;
  if (responseMime(s).params.has('charset')) label = responseMime(s).params.get('charset');
  if (override && override.params.has('charset')) label = override.params.get('charset');
  return label === null ? null : encodingOf(label);
}
function textResponse(s) {
  if (s.response.bodyNull) return '';
  if (s.text && s.text.received === s.received) return s.text.value;
  var charset = finalEncoding(s);
  if (s.responseType === '' && charset === null && isXmlMime(finalMime(s))) charset = xmlEncoding(receivedBytes(s));
  s.text = { received: s.received, value: decodeBytes(receivedBytes(s), charset || 'utf-8') };
  return s.text.value;
}
// What a document an XMLHttpRequest response made says its URL, encoding and content type are (XHR 3.6.6)
var responseDocuments = new WeakMap();
function setDocumentResponse(s) {
  if (s.response.bodyNull) return;
  var mime = finalMime(s), html = mimeEssence(mime) === 'text/html', bytes = receivedBytes(s), charset = null, doc;
  if ((!html && !isXmlMime(mime)) || (html && s.responseType === '')) return;
  if (html) {
    charset = finalEncoding(s) || prescanEncoding(bytes) || 'utf-8';
    doc = newDocument(0, decodeBytes(bytes, charset));
  } else {
    doc = xmlDocument(newDocument(2), serializeMime(mime));
    try { parseXML(decodeBytes(bytes, finalEncoding(s) || xmlEncoding(bytes)), doc); } catch (e) { return; }
  }
  responseDocuments.set(doc, { url: s.response.url, encoding: encodingName(charset || 'utf-8'), type: serializeMime(mime) });
  s.responseObject = doc;
}
)JS"
R"JS(
function terminateFetch(s) {
  if (s.fetch) netAbort(s.fetch);
  s.fetch = 0;
  if (s.timer) xhrClearTimeout(s.timer);
  s.timer = 0;
}
function armTimeout(s) {  // a fetch that has not ended once the timeout has passed since send() ends as timed out
  if (s.timer) xhrClearTimeout(s.timer);
  s.timer = 0;
  if (!s.fetch || !s.timeout) return;
  var fetch = s.fetch;
  s.timer = xhrSetTimeout(function () {
    s.timer = 0;
    if (s.fetch !== fetch) return;
    s.timedOut = true;
    terminateFetch(s);
    handleErrors(s);
  }, Math.max(0, s.sentAt + s.timeout - dateNow()));
}
function handleErrors(s) {  // (XHR 3.5.6; an abort() runs the request error steps itself)
  if (!s.sendInvoked) return;
  if (s.timedOut) requestError(s, 'timeout', 'TimeoutError');
  else if (s.response.error) requestError(s, 'error', 'NetworkError');
}
function requestError(s, event, exception) {  // the request error steps
  s.state = 4;
  s.sendInvoked = false;
  s.response = networkError;
  if (s.sync && exception) throw domError(exception, "Failed to execute 'send' on 'XMLHttpRequest': Failed to load '" + s.url + "'.");
  fireReadyStateChange(s);
  if (!s.uploadComplete) {
    s.uploadComplete = true;
    if (s.uploadListener) {
      fireProgress(s.upload, event, 0, 0);
      fireProgress(s.upload, 'loadend', 0, 0);
    }
  }
  fireProgress(s.xhr, event, 0, 0);
  fireProgress(s.xhr, 'loadend', 0, 0);
}
function responseOf(status, statusText, url, lines, method) {
  // (a HEAD request's response, or a null body status's, has no body: Fetch 4.6)
  return { error: false, status: status, statusText: statusText, url: url, headers: headerLines(lines), bodyNull: method === 'HEAD' || isNullBodyStatus(status) };
}
function endOfBody(s) {  // handle response end-of-body (once handle errors found none)
  var transmitted = s.received, length = s.length;
  if (!s.sync) fireProgress(s.xhr, 'progress', transmitted, length);
  s.state = 4;
  s.sendInvoked = false;
  fireReadyStateChange(s);
  fireProgress(s.xhr, 'load', transmitted, length);
  fireProgress(s.xhr, 'loadend', transmitted, length);
}
// send()'s fetch, its response's body read as it comes (__netStream). The network reports no progress of the
// request's body: it was all sent once the response begins.
function fetchAsync(s, requestLength) {
  var flags = (s.credentials ? 1 : 0) | (s.uploadListener ? 256 : 0) | 512;  // (512: its Resource Timing entry, an xmlhttprequest's)
  var fetch = s.fetch = netStream(s.method, s.url, s.headers, s.body, flags, function (kind, a, b, c, statusText, lines) {
    if (s.fetch !== fetch) return;
    if (kind === 0) {
      // process request end-of-body. (Fetch tells of it for a request with no body too, but XHR fires no upload
      // events for one, having fired no upload loadstart: like Chromium, nothing is fired then.)
      if (!s.uploadComplete) {
        s.uploadComplete = true;
        if (s.uploadListener) {
          fireProgress(s.upload, 'progress', requestLength, requestLength);
          fireProgress(s.upload, 'load', requestLength, requestLength);
          fireProgress(s.upload, 'loadend', requestLength, requestLength);
        }
      }
      if (s.fetch !== fetch) return;
      // process response
      s.response = responseOf(a, statusText, c, lines, s.method);
      s.length = extractLength(s.response.headers) || 0;
      s.state = 2;
      fireReadyStateChange(s);
    } else if (kind === 1) {
      if (s.response.bodyNull || s.state < 2) return;
      // process body chunk: told of roughly every 50ms (since it last was), the first at once
      s.chunks.push(new Uint8Array(a));
      s.received += a.byteLength;
      s.bytes = null;
      var now = dateNow();
      if (s.lastProgress !== null && now - s.lastProgress < 50) return;
      s.lastProgress = now;
      if (s.state === 2) s.state = 3;
      fireReadyStateChange(s);
      fireProgress(s.xhr, 'progress', s.received, s.length);
    } else {
      s.fetch = 0;
      if (s.timer) xhrClearTimeout(s.timer);
      s.timer = 0;
      if (a !== null) {  // (a network error before the response, or while its body came)
        s.response = networkError;
        handleErrors(s);
      } else endOfBody(s);
    }
  });
  s.sentAt = dateNow();
  armTimeout(s);
}
function fetchSync(s) {
  var r = netSync(s.method, s.url, s.headers, s.body, (s.credentials ? 1 : 0) | (s.uploadListener ? 256 : 0) | 2);
  if (r[0] === null) {
    s.response = responseOf(r[1], r[2], r[3], r[4], s.method);
    s.length = extractLength(s.response.headers) || 0;
    if (!s.response.bodyNull) {
      s.chunks = [new Uint8Array(r[5])];
      s.received = r[5].byteLength;
    }
  } else s.response = networkError;
  if (s.response.error) handleErrors(s);
  else endOfBody(s);
}
function documentMarkup(doc) {  // the fragment serializing algorithm steps for a document, given false
  if (xmlDocumentTypes.has(doc)) return new XMLSerializer().serializeToString(doc);
  var out = '';
  for (var n = doc.firstChild; n; n = n.nextSibling)
    out += n.nodeType === 1 ? n.outerHTML : n.nodeType === 10 ? '<!DOCTYPE ' + n.name + '>' : n.nodeType === 8 ? '<!--' + n.data + '-->' :
           n.nodeType === 7 ? '<?' + n.target + ' ' + n.data + '>' : '';
  return out;
}
)JS"
R"JS(
class XMLHttpRequest extends XMLHttpRequestEventTarget {
  constructor() {
    super(xhrKey);
    var s = { xhr: this, upload: new XMLHttpRequestUpload(xhrKey), state: 0, sendInvoked: false, method: '', url: '', headers: [], body: null,
              sync: false, uploadListener: false, uploadComplete: false, timedOut: false, timeout: 0, credentials: false, responseType: '',
              overrideMime: null, response: networkError, length: 0, fetch: 0, timer: 0, sentAt: 0, lastProgress: null, sends: 0 };
    forgetResponse(s);
    xhrStates.set(this, s);
  }
  get readyState() { return xhrOf(this).state; }
  open(method, url) {
    var s = xhrOf(this), fail = "Failed to execute 'open' on 'XMLHttpRequest': ", async = true, username = null, password = null;
    if (arguments.length < 2) throw new TypeError(fail + '2 arguments required, but only ' + arguments.length + ' present.');
    method = byteString(method, fail);
    url = usv(url);
    if (arguments.length > 2) {  // (open(method, url, async, ...): an async given as undefined is false)
      async = !!arguments[2];
      if (arguments[3] !== undefined && arguments[3] !== null) username = usv(arguments[3]);
      if (arguments[4] !== undefined && arguments[4] !== null) password = usv(arguments[4]);
    }
    if (!httpToken.test(method)) throw domError('SyntaxError', fail + "'" + method + "' is not a valid HTTP method.");
    if (forbiddenMethod(method)) throw domError('SecurityError', fail + "'" + method + "' HTTP method is unsupported.");
    method = normalizeMethod(method);
    var parsed;
    try { parsed = new URL(url, document.baseURI); } catch (e) { throw domError('SyntaxError', fail + "Invalid URL"); }
    if (username !== null) parsed.username = username;  // (the setters do nothing for a URL that cannot have them)
    if (password !== null) parsed.password = password;
    if (!async && windowGlobal && (s.timeout !== 0 || s.responseType !== ''))
      throw domError('InvalidAccessError', fail + 'Synchronous requests from a document must not set a timeout or a response type.');
    terminateFetch(s);
    s.sends++;
    s.sendInvoked = false;
    s.method = method;
    s.url = parsed.href;
    s.headers = [];
    s.body = null;
    s.sync = !async;
    s.uploadListener = false;
    s.response = networkError;
    forgetResponse(s);
    if (s.state !== 1) {
      s.state = 1;
      fireReadyStateChange(s);
    }
  }
  setRequestHeader(name, value) {
    var s = xhrOf(this), fail = "Failed to execute 'setRequestHeader' on 'XMLHttpRequest': ";
    if (arguments.length < 2) throw new TypeError(fail + '2 arguments required, but only ' + arguments.length + ' present.');
    name = byteString(name, fail);
    value = byteString(value, fail).replace(/^[\t\n\r ]+|[\t\n\r ]+$/g, '');  // (normalized)
    if (s.state !== 1 || s.sendInvoked) throw domError('InvalidStateError', fail + "The object's state must be OPENED.");
    if (!httpToken.test(name)) throw domError('SyntaxError', fail + "'" + name + "' is not a valid HTTP header field name.");
    if (/[\0\n\r]/.test(value)) throw domError('SyntaxError', fail + "'" + value + "' is not a valid HTTP header field value.");
    if (!forbiddenRequestHeader(name, value)) headerCombine(s.headers, name, value);
  }
  get timeout() { return xhrOf(this).timeout; }
  set timeout(v) {
    var s = xhrOf(this);
    v = v >>> 0;  // (unsigned long)
    if (windowGlobal && s.sync) throw domError('InvalidAccessError', "Failed to set the 'timeout' property on 'XMLHttpRequest': Timeouts cannot be set for synchronous requests made from a document.");
    s.timeout = v;
    if (s.fetch) armTimeout(s);  // (from when send() was, as before)
  }
  get withCredentials() { return xhrOf(this).credentials; }
  set withCredentials(v) {
    var s = xhrOf(this);
    v = !!v;
    if ((s.state !== 0 && s.state !== 1) || s.sendInvoked) throw domError('InvalidStateError', "Failed to set the 'withCredentials' property on 'XMLHttpRequest': The value may only be set if the object's state is UNSENT or OPENED.");
    s.credentials = v;
  }
  get upload() { return xhrOf(this).upload; }
  send(body = null) {  // (an optional argument: send.length is 0)
    var s = xhrOf(this), fail = "Failed to execute 'send' on 'XMLHttpRequest': ";
    var given = body === undefined || body === null ? null : body instanceof Document ? { document: body } :
                body instanceof Blob || body instanceof FormData || body instanceof URLSearchParams || body instanceof ArrayBuffer || ArrayBuffer.isView(body) ? { value: body } :
                { string: usv(body) };
    if (s.state !== 1 || s.sendInvoked) throw domError('InvalidStateError', fail + "The object's state must be OPENED.");
    if (s.method === 'GET' || s.method === 'HEAD') given = null;
    var bytes = null;
    if (given) {
      var extracted = null, original = headerGet(s.headers, 'Content-Type');
      if (given.document) bytes = new TextEncoder().encode(documentMarkup(given.document));
      else if (given.string !== undefined) { bytes = new TextEncoder().encode(given.string); extracted = 'text/plain;charset=UTF-8'; }
      else {
        var withType = extractBody(given.value, false, fail);
        bytes = withType.body.bytes;
        extracted = withType.type;
      }
      if (original !== null) {
        if (given.document || given.string !== undefined || given.value instanceof URLSearchParams) {
          var record = parseMime(original);
          if (record && record.params.has('charset') && asciiLower(record.params.get('charset')) !== 'utf-8') {
            record.params.set('charset', 'UTF-8');
            headerSet(s.headers, 'Content-Type', serializeMime(record));
          }
        }
      } else if (given.document) headerSet(s.headers, 'Content-Type', xmlDocumentTypes.has(given.document) ? 'application/xml;charset=UTF-8' : 'text/html;charset=UTF-8');
      else if (extracted !== null) headerSet(s.headers, 'Content-Type', extracted);
    }
    var listened = listenerLists.get(s.upload);
    if (listened) for (var list of listened.values()) if (list.length) s.uploadListener = true;
    s.body = bytes;
    s.uploadComplete = bytes === null;
    s.timedOut = false;
    s.sendInvoked = true;
    s.lastProgress = null;
    if (s.sync) return fetchSync(s);
    var sends = s.sends, requestLength = bytes ? bytes.length : 0;
    fireProgress(this, 'loadstart', 0, 0);
    if (!s.uploadComplete && s.uploadListener) fireProgress(s.upload, 'loadstart', 0, requestLength);
    // (a listener may have called open() or abort(), and send() again: then this send is over)
    if (s.state !== 1 || !s.sendInvoked || s.sends !== sends) return;
    fetchAsync(s, requestLength);
  }
  abort() {
    var s = xhrOf(this);
    terminateFetch(s);
    if ((s.state === 1 && s.sendInvoked) || s.state === 2 || s.state === 3) requestError(s, 'abort');
    if (s.state === 4) {  // (no readystatechange: XHR 3.5.7)
      s.state = 0;
      s.response = networkError;
    }
  }
  get responseURL() { return xhrOf(this).response.url.replace(/#.*$/, ''); }
  get status() { return xhrOf(this).response.status; }
  get statusText() { return xhrOf(this).response.statusText; }
  getResponseHeader(name) {
    var s = xhrOf(this), fail = "Failed to execute 'getResponseHeader' on 'XMLHttpRequest': ";
    if (arguments.length < 1) throw new TypeError(fail + '1 argument required, but only 0 present.');
    return headerGet(s.response.headers, byteString(name, fail));
  }
  getAllResponseHeaders() {  // sorted by their names uppercased, as legacy content needs, and combined
    var list = xhrOf(this).response.headers, names = [], out = '';
    for (var h of list) if (names.indexOf(asciiLower(h[0])) < 0) names.push(asciiLower(h[0]));
    names.sort(function (a, b) { a = a.toUpperCase(); b = b.toUpperCase(); return a < b ? -1 : a > b ? 1 : 0; });
    for (var name of names) out += name + ': ' + headerGet(list, name) + '\r\n';
    return out;
  }
  overrideMimeType(mime) {
    var s = xhrOf(this), fail = "Failed to execute 'overrideMimeType' on 'XMLHttpRequest': ";
    if (arguments.length < 1) throw new TypeError(fail + '1 argument required, but only 0 present.');
    mime = domString(mime);
    if (s.state === 3 || s.state === 4) throw domError('InvalidStateError', fail + 'MimeType cannot be overridden when the state is LOADING or DONE.');
    s.overrideMime = parseMime(mime) || parseMime('application/octet-stream');
  }
  get responseType() { return xhrOf(this).responseType; }
  set responseType(v) {
    var s = xhrOf(this), fail = "Failed to set the 'responseType' property on 'XMLHttpRequest': ";
    v = domString(v);
    if (['', 'arraybuffer', 'blob', 'document', 'json', 'text'].indexOf(v) < 0 || (!windowGlobal && v === 'document')) return;
    if (s.state === 3 || s.state === 4) throw domError('InvalidStateError', fail + "The response type cannot be set if the object's state is LOADING or DONE.");
    if (windowGlobal && s.sync) throw domError('InvalidAccessError', fail + 'The response type cannot be changed for synchronous requests made from a document.');
    s.responseType = v;
  }
  get response() {
    var s = xhrOf(this), type = s.responseType;
    if (type === '' || type === 'text') return s.state === 3 || s.state === 4 ? textResponse(s) : '';
    if (s.state !== 4 || s.responseObject === responseFailure) return null;
    if (s.responseObject !== null) return s.responseObject;
    if (type === 'arraybuffer') {
      try { s.responseObject = receivedBytes(s).slice().buffer; } catch (e) { s.responseObject = responseFailure; return null; }
    } else if (type === 'blob') s.responseObject = makeBlob(receivedBytes(s), serializeMime(finalMime(s)), null);
    else if (type === 'document') setDocumentResponse(s);
    else {
      if (s.response.bodyNull) return null;
      try { s.responseObject = parseJSON(new TextDecoder('utf-8').decode(receivedBytes(s))); } catch (e) { return null; }  // (parse JSON from bytes)
    }
    return s.responseObject;
  }
  get responseText() {
    var s = xhrOf(this);
    if (s.responseType !== '' && s.responseType !== 'text') throw domError('InvalidStateError', "Failed to read the 'responseText' property from 'XMLHttpRequest': The value is only accessible if the object's 'responseType' is '' or 'text' (was '" + s.responseType + "').");
    return s.state === 3 || s.state === 4 ? textResponse(s) : '';
  }
  get responseXML() {
    var s = xhrOf(this);
    if (s.responseType !== '' && s.responseType !== 'document') throw domError('InvalidStateError', "Failed to read the 'responseXML' property from 'XMLHttpRequest': The value is only accessible if the object's 'responseType' is '' or 'document' (was '" + s.responseType + "').");
    if (s.state !== 4) return null;
    if (s.responseObject === null) setDocumentResponse(s);
    return s.responseObject;
  }
}
eventHandler(XMLHttpRequest.prototype, 'onreadystatechange');
['UNSENT', 'OPENED', 'HEADERS_RECEIVED', 'LOADING', 'DONE'].forEach(function (n, i) {
  Object.defineProperty(XMLHttpRequest, n, { value: i, enumerable: true });
  Object.defineProperty(XMLHttpRequest.prototype, n, { value: i, enumerable: true });
});
enumerableMembers(XMLHttpRequest);
if (!windowGlobal) delete XMLHttpRequest.prototype.responseXML;  // ([Exposed=Window])
)JS"
R"JS(
// ---- EventSource (HTML 9.2): server-sent events, read from a stream as it arrives (__netStream)
var netStream = G.__netStream; delete G.__netStream;
class EventSource extends EventTarget {
  constructor(url, init) {
    if (arguments.length < 1) throw new TypeError("Failed to construct 'EventSource': 1 argument required, but only 0 present.");
    super();
    var record;
    try { record = new URL(url, document.baseURI); } catch (e) { throw new DOMException("Failed to construct 'EventSource': Cannot open an EventSource to '" + url + "'. The URL is invalid.", 'SyntaxError'); }
    // the state: the stream's id, the last event ID string, the reconnection time (ms) and the timer waiting on it
    Object.defineProperty(this, '_s', { value: { url: record.href, credentials: !!(init && init.withCredentials), state: 0, id: 0, lastId: '', retry: 3000, timer: 0 } });
    esConnect(this);
  }
  get url() { return this._s.url; }
  get withCredentials() { return this._s.credentials; }
  get readyState() { return this._s.state; }
  close() {
    var s = this._s;
    s.state = 2;
    if (s.id) { netAbort(s.id); s.id = 0; }
    if (s.timer) { clearTimeout(s.timer); s.timer = 0; }
  }
}
['CONNECTING', 'OPEN', 'CLOSED'].forEach(function (n, i) {
  Object.defineProperty(EventSource, n, { value: i, enumerable: true });
  Object.defineProperty(EventSource.prototype, n, { value: i, enumerable: true });
});
['onopen', 'onmessage', 'onerror'].forEach(function (name) { eventHandler(EventSource.prototype, name); });
// 9.2.2: a GET of text/event-stream, with the last event ID after a reconnection, CORS with or without credentials
function esConnect(es) {
  var s = es._s, headers = [['Accept', 'text/event-stream']], parse = null;
  if (s.lastId !== '') headers.push(['Last-Event-ID', s.lastId]);
  var id = s.id = netStream('GET', s.url, headers, null, s.credentials ? 1 : 0, function (kind, a, b, c) {
    if (s.id !== id) return;
    if (kind === 0) {  // the response: a 200 of text/event-stream opens the connection; anything else fails it
      var type = String(b).split(';')[0].trim().toLowerCase();
      if (a !== 200 || type !== 'text/event-stream') { netAbort(id); s.id = 0; esFail(es); return; }
      parse = esParser(es, new URL(c).origin);
      s.state = 1;
      browserDispatch(es, new Event('open'));
    } else if (kind === 1) {
      if (parse) parse(a);
    } else {
      s.id = 0;
      // (a request refused here or blocked by CORS will not do better a second time: the error says "blocked" or
      // "cannot be requested"; any other end, a network error or the body's end, is reconnected)
      if (!parse && a !== null && /^blocked|cannot be requested/i.test(a)) esFail(es);
      else esReestablish(es);
    }
  });
}
function esFail(es) {  // 9.2.3: fail the connection
  if (es._s.state === 2) return;
  es._s.state = 2;
  browserDispatch(es, new Event('error'));
}
function esReestablish(es) {  // 9.2.3: reestablish the connection, after the reconnection time
  var s = es._s;
  if (s.state === 2) return;
  s.state = 0;
  browserDispatch(es, new Event('error'));
  if (s.state !== 0) return;
  s.timer = setTimeout(function () { s.timer = 0; if (s.state === 0) esConnect(es); }, s.retry);
}
// 9.2.6: the stream as UTF-8 (a leading BOM dropped), in lines that end at CRLF, LF or CR, each a field and a value; a
// blank line dispatches the event made so far, and what is left when the stream ends is dropped
function esParser(es, origin) {
  var decoder = new TextDecoder('utf-8'), rest = '', crLast = false, data = '', type = '', lastId = '';
  function line(l) {
    if (l === '') return dispatch();
    if (l[0] === ':') return;
    var i = l.indexOf(':'), field = i < 0 ? l : l.slice(0, i), value = i < 0 ? '' : l.slice(i + 1);
    if (value[0] === ' ') value = value.slice(1);
    if (field === 'event') type = value;
    else if (field === 'data') data += value + '\n';
    else if (field === 'id') { if (value.indexOf('\0') < 0) lastId = value; }
    else if (field === 'retry') { if (/^[0-9]+$/.test(value)) es._s.retry = parseInt(value, 10); }
  }
  function dispatch() {
    es._s.lastId = lastId;
    if (data === '') { type = ''; return; }
    var event = trustEvent(new MessageEvent(type || 'message', { data: data.slice(0, -1), origin: origin, lastEventId: lastId }));
    data = ''; type = '';
    if (es._s.state !== 2) browserDispatch(es, event);
  }
  return function (bytes) {
    var text = decoder.decode(new Uint8Array(bytes), { stream: true }), start = 0;
    if (crLast && text[0] === '\n') start = 1;  // (a CRLF split between two pieces)
    crLast = false;
    for (var i = start; i < text.length; i++) {
      var c = text[i];
      if (c !== '\r' && c !== '\n') continue;
      var l = rest + text.slice(start, i);
      rest = '';
      if (c === '\r') { if (i + 1 === text.length) crLast = true; else if (text[i + 1] === '\n') i++; }
      start = i + 1;
      line(l);
      if (es._s.state === 2) return;
    }
    rest += text.slice(start);
  };
}

// ---- Traversal (DOM 6): a NodeIterator or a TreeWalker walks the tree under its root, stopping at the nodes its
// whatToShow lets through and its filter accepts. The filter is a NodeFilter: a function, or an object whose acceptNode
// is looked up again for each node (WebIDL 3.11, call a user object's operation); a filter that runs the same walker
// again throws. document.createNodeIterator() and createTreeWalker() make them; neither can be constructed. Each keeps
// its state in a plain object, which a NodeIterator's removal steps (with the live ranges, below) reach weakly.
var NodeFilter = { NodeFilter() { throw new TypeError('Illegal constructor'); } }.NodeFilter;  // (WebIDL 3.11.1: a legacy callback interface object)
[['FILTER_ACCEPT', 1], ['FILTER_REJECT', 2], ['FILTER_SKIP', 3], ['SHOW_ALL', 0xFFFFFFFF], ['SHOW_ELEMENT', 0x1], ['SHOW_ATTRIBUTE', 0x2],
 ['SHOW_TEXT', 0x4], ['SHOW_CDATA_SECTION', 0x8], ['SHOW_ENTITY_REFERENCE', 0x10], ['SHOW_ENTITY', 0x20], ['SHOW_PROCESSING_INSTRUCTION', 0x40],
 ['SHOW_COMMENT', 0x80], ['SHOW_DOCUMENT', 0x100], ['SHOW_DOCUMENT_TYPE', 0x200], ['SHOW_DOCUMENT_FRAGMENT', 0x400], ['SHOW_NOTATION', 0x800]]
  .forEach(function (c) { Object.defineProperty(NodeFilter, c[0], { value: c[1], enumerable: true }); });
var FILTER_ACCEPT = 1, FILTER_REJECT = 2, FILTER_SKIP = 3, traversalKey = {};
// WebIDL 3.7.6, 3.7.7: an interface's attributes and operations are enumerable (a class's own members are not)
function enumerableMembers(cls) {
  for (var k of Object.getOwnPropertyNames(cls.prototype)) {
    if (k === 'constructor') continue;
    var d = Object.getOwnPropertyDescriptor(cls.prototype, k);
    d.enumerable = true;
    Object.defineProperty(cls.prototype, k, d);
  }
}
// filter a node within a traverser t: FILTER_ACCEPT, FILTER_REJECT, FILTER_SKIP, or what else the filter answers
// (its result is an unsigned short)
function filterNode(t, node) {
  if (t.active) throw domError('InvalidStateError', "The filter function can't be recursive.");
  if (!(t.whatToShow & (1 << (node.nodeType - 1)))) return FILTER_SKIP;
  if (t.filter === null) return FILTER_ACCEPT;
  t.active = true;
  try {
    var f = t.filter, self;
    if (typeof f !== 'function') {
      self = f;
      f = self.acceptNode;
      if (typeof f !== 'function') throw new TypeError("Failed to execute 'acceptNode' on 'NodeFilter': The provided callback is not callable.");
    }
    return Reflect.apply(f, self, [node]) & 0xFFFF;
  } finally {
    t.active = false;
  }
}
// a new traverser's state from createNodeIterator's or createTreeWalker's arguments
function traverser(method, args) {
  var fail = "Failed to execute '" + method + "' on 'Document': ";
  if (args.length < 1) throw new TypeError(fail + '1 argument required, but only 0 present.');
  var root = args[0], whatToShow = args[1], filter = args[2];
  if (!(root instanceof Node)) throw new TypeError(fail + "parameter 1 is not of type 'Node'.");
  whatToShow = whatToShow === undefined ? 0xFFFFFFFF : whatToShow >>> 0;
  if (filter === undefined) filter = null;
  else if (filter !== null && Object(filter) !== filter) throw new TypeError(fail + "parameter 3 is not of type 'Object'.");
  return { root: root, whatToShow: whatToShow, filter: filter, active: false };
}
// the node after n, and the node before it, among root's inclusive descendants in tree order
function followingIn(root, n) {
  if (n.firstChild !== null) return n.firstChild;
  for (; n !== root && n !== null; n = n.parentNode) if (n.nextSibling !== null) return n.nextSibling;
  return null;
}
function precedingIn(root, n) {
  if (n === root) return null;
  var p = n.previousSibling;
  if (p === null) return n.parentNode;
  while (p.lastChild !== null) p = p.lastChild;
  return p;
}
// adjust a node pointer ({node, before}) of an iterator's state for a node about to be removed (earlierGone: its
// previous siblings are being removed before it, by replace all, though still there)
function adjustNodePointer(pointer, it, gone, earlierGone) {
  if (!gone.contains(pointer.node) || gone.contains(it.root)) return pointer;
  if (pointer.before)
    for (var n = gone; n !== it.root && n !== null; n = n.parentNode) if (n.nextSibling !== null) return { node: n.nextSibling, before: true };
  var last = earlierGone ? null : gone.previousSibling;
  if (last === null) return { node: gone.parentNode, before: false };
  while (last.lastChild !== null) last = last.lastChild;
  return { node: last, before: false };
}
// the NodeIterator pre-remove steps
function iteratorPreRemove(it, gone, earlierGone) {
  it.reference = adjustNodePointer(it.reference, it, gone, earlierGone);
  if (it.candidate !== null) it.candidate = adjustNodePointer(it.candidate, it, gone, earlierGone);
}
function traverseIterator(it, next) {
  it.candidate = it.reference;
  var result = null;
  for (;;) {
    var c = it.candidate;
    if (next ? !c.before : c.before) {
      var n = next ? followingIn(it.root, c.node) : precedingIn(it.root, c.node);
      if (n === null) break;
      it.candidate = { node: n, before: !next };
    } else {
      it.candidate = { node: c.node, before: !next };
    }
    var node = it.candidate.node, filtered;
    try { filtered = filterNode(it, node); } catch (x) { it.candidate = null; throw x; }
    if (filtered === FILTER_ACCEPT) { it.reference = it.candidate; result = node; break; }
  }
  it.candidate = null;
  return result;
}
class NodeIterator {
  #it;
  constructor() {  // (no parameters: an interface object without a constructor has length 0)
    if (arguments[0] !== traversalKey) throw new TypeError('Illegal constructor');
    this.#it = arguments[1];
  }
  get root() { return this.#it.root; }
  get referenceNode() { return this.#it.reference.node; }
  get pointerBeforeReferenceNode() { return this.#it.reference.before; }
  get whatToShow() { return this.#it.whatToShow; }
  get filter() { return this.#it.filter; }
  nextNode() { return traverseIterator(this.#it, true); }
  previousNode() { return traverseIterator(this.#it, false); }
  detach() { this.#it; }
}
// a TreeWalker's traverse children and traverse siblings, first/next or last/previous
function traverseChildren(t, first) {
  var node = first ? t.current.firstChild : t.current.lastChild;
  while (node !== null) {
    var result = filterNode(t, node);
    if (result === FILTER_ACCEPT) { t.current = node; return node; }
    if (result === FILTER_SKIP) {
      var child = first ? node.firstChild : node.lastChild;
      if (child !== null) { node = child; continue; }
    }
    while (node !== null) {
      var sibling = first ? node.nextSibling : node.previousSibling;
      if (sibling !== null) { node = sibling; break; }
      var parent = node.parentNode;
      if (parent === null || parent === t.root || parent === t.current) return null;
      node = parent;
    }
  }
  return null;
}
function traverseSiblings(t, next) {
  var node = t.current;
  if (node === t.root) return null;
  for (;;) {
    var sibling = next ? node.nextSibling : node.previousSibling;
    while (sibling !== null) {
      node = sibling;
      var result = filterNode(t, node);
      if (result === FILTER_ACCEPT) { t.current = node; return node; }
      sibling = next ? node.firstChild : node.lastChild;
      if (result === FILTER_REJECT || sibling === null) sibling = next ? node.nextSibling : node.previousSibling;
    }
    node = node.parentNode;
    if (node === null || node === t.root) return null;
    if (filterNode(t, node) === FILTER_ACCEPT) return null;
  }
}
class TreeWalker {
  #t;
  constructor() {  // (length 0, as NodeIterator's)
    if (arguments[0] !== traversalKey) throw new TypeError('Illegal constructor');
    this.#t = arguments[1];
  }
  get root() { return this.#t.root; }
  get whatToShow() { return this.#t.whatToShow; }
  get filter() { return this.#t.filter; }
  get currentNode() { return this.#t.current; }
  set currentNode(node) {
    var t = this.#t;
    if (!(node instanceof Node)) throw new TypeError("Failed to set the 'currentNode' property on 'TreeWalker': Failed to convert value to 'Node'.");
    t.current = node;
  }
  parentNode() {
    var t = this.#t, node = t.current;
    while (node !== null && node !== t.root) {
      node = node.parentNode;
      if (node !== null && filterNode(t, node) === FILTER_ACCEPT) { t.current = node; return node; }
    }
    return null;
  }
  firstChild() { return traverseChildren(this.#t, true); }
  lastChild() { return traverseChildren(this.#t, false); }
  previousSibling() { return traverseSiblings(this.#t, false); }
  nextSibling() { return traverseSiblings(this.#t, true); }
  previousNode() {
    var t = this.#t, node = t.current;
    while (node !== t.root) {
      var sibling = node.previousSibling;
      while (sibling !== null) {
        node = sibling;
        var result = filterNode(t, node);
        while (result !== FILTER_REJECT && node.firstChild !== null) {
          node = node.lastChild;
          result = filterNode(t, node);
        }
        if (result === FILTER_ACCEPT) { t.current = node; return node; }
        sibling = node.previousSibling;
      }
      if (node === t.root || node.parentNode === null) return null;
      node = node.parentNode;
      if (filterNode(t, node) === FILTER_ACCEPT) { t.current = node; return node; }
    }
    return null;
  }
  nextNode() {
    var t = this.#t, node = t.current, result = FILTER_ACCEPT;
    for (;;) {
      while (result !== FILTER_REJECT && node.firstChild !== null) {
        node = node.firstChild;
        result = filterNode(t, node);
        if (result === FILTER_ACCEPT) { t.current = node; return node; }
      }
      var sibling = null;
      for (var temporary = node; temporary !== null; temporary = temporary.parentNode) {
        if (temporary === t.root) return null;
        sibling = temporary.nextSibling;
        if (sibling !== null) break;
      }
      if (sibling === null) return null;
      node = sibling;
      result = filterNode(t, node);
      if (result === FILTER_ACCEPT) { t.current = node; return node; }
    }
  }
}
enumerableMembers(NodeIterator);
enumerableMembers(TreeWalker);
Document.prototype.createNodeIterator = function createNodeIterator(root) {
  if (!(this instanceof Document)) throw new TypeError('Illegal invocation');
  var it = traverser('createNodeIterator', arguments);
  it.reference = { node: it.root, before: true };
  it.candidate = null;
  holdLive(liveIterators, it);
  return new NodeIterator(traversalKey, it);
};
Document.prototype.createTreeWalker = function createTreeWalker(root) {
  if (!(this instanceof Document)) throw new TypeError('Illegal invocation');
  var t = traverser('createTreeWalker', arguments);
  t.current = t.root;
  return new TreeWalker(traversalKey, t);
};
)JS"
R"JS(
// ---- smaller pieces pages expect to find
function zeroRect() { return { x: 0, y: 0, width: 0, height: 0, top: 0, left: 0, right: 0, bottom: 0 }; }

// CSSOM View 5: the elements at a viewport point, topmost first; a document sees a shadow tree's elements as their host
var elementsAt = G.__elementsAt;
delete G.__elementsAt;
function elementsFromPointIn(root, x, y, what) {
  x = Number(x); y = Number(y);
  if (!isFinite(x) || !isFinite(y)) throw new TypeError("Failed to execute '" + what + "' on 'Document': The provided double value is non-finite.");
  if (x < 0 || y < 0 || x > innerWidth || y > innerHeight) return [];
  var out = [];
  for (var el of elementsAt(x, y)) {
    while (el && el.getRootNode() !== root) el = el.getRootNode().host;
    if (el && out.indexOf(el) < 0) out.push(el);
  }
  return out;
}
Document.prototype.elementFromPoint = function elementFromPoint(x, y) { return elementsFromPointIn(this, x, y, 'elementFromPoint')[0] || null; };
Document.prototype.elementsFromPoint = function elementsFromPoint(x, y) { return elementsFromPointIn(this, x, y, 'elementsFromPoint'); };
ShadowRoot.prototype.elementFromPoint = Document.prototype.elementFromPoint;
ShadowRoot.prototype.elementsFromPoint = Document.prototype.elementsFromPoint;
// adoptNode and importNode (DOM 4.5): the node, or its copy, out of its parent and this document's
var newDocument = G.__newDocument, adoptInto = G.__adoptNode; delete G.__newDocument; delete G.__adoptNode;
Document.prototype.adoptNode = function (n) {
  if (!(n instanceof Node)) throw new TypeError("Failed to execute 'adoptNode' on 'Document': parameter 1 is not of type 'Node'.");
  if (n.nodeType === 9) throw new DOMException("Failed to execute 'adoptNode' on 'Document': The node provided is a document, which may not be adopted.", 'NotSupportedError');
  if (n instanceof ShadowRoot) throw new DOMException("Failed to execute 'adoptNode' on 'Document': The node provided is a shadow root, which may not be adopted.", 'HierarchyRequestError');
  adoptInto(this, n);
  return n;
};
Document.prototype.importNode = function (n, deep) {
  if (!(n instanceof Node)) throw new TypeError("Failed to execute 'importNode' on 'Document': parameter 1 is not of type 'Node'.");
  if (n.nodeType === 9 || n instanceof ShadowRoot) throw new DOMException("Failed to execute 'importNode' on 'Document': The node provided is a document or a shadow root, which may not be imported.", 'NotSupportedError');
  var copy = n.cloneNode(!!deep);
  adoptInto(this, copy);
  return copy;
};
// DOMImplementation (DOM 4.5.1): HTML documents with a doctype, html, head, an optional title and body, and empty
// ones with an optional doctype and element
function createHTMLDocument(title) { return newDocument(1, title === undefined ? undefined : String(title)); }
function createDocument(namespace, qualifiedName, doctype) {
  if (arguments.length < 2) throw new TypeError("Failed to execute 'createDocument' on 'DOMImplementation': 2 arguments required, but only " + arguments.length + ' present.');
  // (an XMLDocument, of the content type its namespace gives: DOM 4.5.1)
  var d = xmlDocument(newDocument(2), namespace === 'http://www.w3.org/1999/xhtml' ? 'application/xhtml+xml' : namespace === 'http://www.w3.org/2000/svg' ? 'image/svg+xml' : 'application/xml');
  if (doctype !== undefined && doctype !== null) d.appendChild(d.adoptNode(doctype));
  qualifiedName = qualifiedName === null ? '' : String(qualifiedName);
  if (qualifiedName) d.appendChild(d.createElementNS(namespace, qualifiedName));
  return d;
}
// createDocumentType (DOM 4.5.1): a name with no ASCII whitespace, NUL or > (a valid doctype name)
var createDoctype = G.__createDoctype; delete G.__createDoctype;
function createDocumentType(name, publicId, systemId) {
  if (arguments.length < 3) throw new TypeError("Failed to execute 'createDocumentType' on 'DOMImplementation': 3 arguments required, but only " + arguments.length + ' present.');
  name = String(name);
  if (/[\t\n\f\r >\0]/.test(name)) throw new DOMException("Failed to execute 'createDocumentType' on 'DOMImplementation': The qualified name provided ('" + name + "') contains the invalid character.", 'InvalidCharacterError');
  return createDoctype(name, String(publicId), String(systemId));
}
// each document's DOMImplementation, one for its life ([SameObject]); a doctype it makes is of its document
var implementationKey = {}, implementationDocs = new WeakMap(), implementations = new WeakMap();
function implementationDoc(i) { var d = implementationDocs.get(i); if (!d) throw new TypeError('Illegal invocation'); return d; }
class DOMImplementation {
  constructor(key, doc) { if (key !== implementationKey) throw new TypeError('Illegal constructor'); implementationDocs.set(this, doc); }
  createDocumentType(name, publicId, systemId) {
    var doc = implementationDoc(this), made = createDocumentType.apply(null, arguments);
    return doc === document ? made : doc.adoptNode(made);
  }
  createDocument(namespace, qualifiedName, doctype) { implementationDoc(this); return createDocument.apply(null, arguments); }
  createHTMLDocument(title) { implementationDoc(this); return createHTMLDocument(title); }
  hasFeature() { implementationDoc(this); return true; }
}
Object.defineProperty(G, 'DOMImplementation', { value: DOMImplementation, writable: true, configurable: true });
Object.defineProperty(Document.prototype, 'implementation', {
  get: function implementation() {
    if (!(this instanceof Document)) throw new TypeError('Illegal invocation');
    var i = implementations.get(this);
    if (!i) implementations.set(this, i = new DOMImplementation(implementationKey, this));
    return i;
  },
  enumerable: true, configurable: true
});
Object.defineProperty(Document.prototype, 'scrollingElement', { get: function () { return document.documentElement; }, configurable: true });
Element.prototype.animate = function () { return { cancel: function () {}, finish: function () {}, play: function () {}, pause: function () {}, finished: Promise.resolve(), addEventListener: function () {}, removeEventListener: function () {} }; };
)JS"
R"JS(
function prop(ctor, name, get, set) { Object.defineProperty(ctor.prototype, name, { get: get, set: set, configurable: true, enumerable: true }); }
function textProp(ctor) { prop(ctor, 'text', function () { return this.textContent; }, function (v) { this.textContent = v; }); }
[HTMLScriptElement, HTMLAnchorElement, HTMLTitleElement].forEach(textProp);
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
// ImageBitmap and createImageBitmap (HTML 8.10.6): a bitmap keeps its pixels in a canvas of its own, made from the
// source cropped to the source rectangle and formatted (resized, flipped); drawImage, createPattern and WebGL's
// texture uploads take it as that canvas. Any failure, a wrong argument's included, rejects the promise.
var bitmapKey = {};
class ImageBitmap {
  constructor(key) { if (key !== bitmapKey) throw new TypeError('Illegal constructor'); }
  get width() { return this._c ? this._c.width : 0; }
  get height() { return this._c ? this._c.height : 0; }
  close() { this._c = null; }
}
Object.defineProperty(ImageBitmap.prototype, Symbol.toStringTag, { value: 'ImageBitmap', configurable: true });
function bitmapCanvas(v, what) {  // (an ImageBitmap or an OffscreenCanvas: the canvas that holds its bitmap)
  if (!(v instanceof ImageBitmap) && !(typeof OffscreenCanvas === 'function' && v instanceof OffscreenCanvas)) return v;
  if (!v._c) throw new DOMException('Failed to execute ' + what + ': The image source is detached.', 'InvalidStateError');
  return v._c;
}
function takesBitmaps(proto, iface, names, at) {
  names.forEach(function (name) {
    var native = proto[name];
    if (typeof native !== 'function') return;
    var wrapped = function () {
      var args = Array.prototype.slice.call(arguments), i = at(name, args.length);
      if (i >= 0 && i < args.length) args[i] = bitmapCanvas(args[i], "'" + name + "' on '" + iface + "'");
      return Reflect.apply(native, this, args);
    };
    Object.defineProperty(wrapped, 'name', { value: name });
    Object.defineProperty(wrapped, 'length', { value: native.length });
    Object.defineProperty(proto, name, { value: wrapped, writable: true, configurable: true, enumerable: true });
  });
}
takesBitmaps(CanvasRenderingContext2D.prototype, 'CanvasRenderingContext2D', ['drawImage', 'createPattern'], function () { return 0; });
if (typeof WebGLRenderingContext === 'function')  // (the source of texImage2D's 6-argument form and texSubImage2D's 7)
  takesBitmaps(WebGLRenderingContext.prototype, 'WebGLRenderingContext', ['texImage2D', 'texSubImage2D'], function (name, n) { return name === 'texImage2D' ? (n === 6 ? 5 : -1) : (n === 7 ? 6 : -1); });
)JS"
R"JS(
function createImageBitmap(image, sx, sy, sw, sh, options) {
  var fail = function (name, message) { return Promise.reject(name === 'TypeError' ? new TypeError(message) : name === 'RangeError' ? new RangeError(message) : new DOMException(message, name)); };
  var what = "Failed to execute 'createImageBitmap' on 'Window': ";
  if (arguments.length < 1) return fail('TypeError', what + '1 argument required, but only 0 present.');
  var crop = arguments.length > 2;
  if (!crop) options = sx;
  if (crop && arguments.length < 5) return fail('TypeError', what + 'Valid arities are: [1, 2, 5, 6], but ' + arguments.length + ' arguments provided.');
  options = options === undefined || options === null ? {} : options;
  if (typeof options !== 'object') return fail('TypeError', what + "The provided value is not of type 'ImageBitmapOptions'.");
  var enums = { imageOrientation: ['from-image', 'flipY', 'none'], premultiplyAlpha: ['none', 'premultiply', 'default'], colorSpaceConversion: ['none', 'default'],
                resizeQuality: ['pixelated', 'low', 'medium', 'high'] };
  for (var key in enums)
    if (options[key] !== undefined && enums[key].indexOf(String(options[key])) < 0)
      return fail('TypeError', what + "The provided value '" + options[key] + "' is not a valid enum value of type " + key + '.');
  var resizeW = options.resizeWidth === undefined ? undefined : options.resizeWidth >>> 0, resizeH = options.resizeHeight === undefined ? undefined : options.resizeHeight >>> 0;
  if (crop) {
    sx = Math.trunc(Number(sx)) || 0; sy = Math.trunc(Number(sy)) || 0; sw = Math.trunc(Number(sw)) || 0; sh = Math.trunc(Number(sh)) || 0;
    if (!sw || !sh) return fail('RangeError', what + 'The crop rect ' + (sw ? 'height' : 'width') + ' is 0.');
  }
  if (resizeW === 0 || resizeH === 0) return fail('InvalidStateError', what + 'The resize width or height is 0.');
  var bad = function (why) { return fail('InvalidStateError', what + why); };
  // the source as something drawImage takes, and its size
  var made = function (source, w, h) {
    var x = crop ? sx : 0, y = crop ? sy : 0, cw = crop ? sw : w, ch = crop ? sh : h;
    if (cw < 0) { x += cw; cw = -cw; }  // (a negative width or height reaches left of or above the point)
    if (ch < 0) { y += ch; ch = -ch; }
    var outW = resizeW !== undefined ? resizeW : resizeH !== undefined ? Math.ceil(cw * resizeH / ch) : cw;
    var outH = resizeH !== undefined ? resizeH : resizeW !== undefined ? Math.ceil(ch * resizeW / cw) : ch;
    var c = document.createElement('canvas');
    c.width = outW; c.height = outH;
    var ctx = c.getContext('2d');
    ctx.imageSmoothingEnabled = options.resizeQuality !== 'pixelated';
    if (options.imageOrientation === 'flipY') { ctx.translate(0, outH); ctx.scale(1, -1); }
    ctx.drawImage(source, x, y, cw, ch, 0, 0, outW, outH);  // (what lies outside the source stays transparent black)
    var bitmap = new ImageBitmap(bitmapKey);
    bitmap._c = c;
    return bitmap;
  };
  try {
    if (image instanceof HTMLImageElement) {
      if (!image.complete || !image.naturalWidth) return bad('The image element contains no image data.');
      return Promise.resolve(made(image, image.naturalWidth, image.naturalHeight));
    }
    if (image instanceof HTMLCanvasElement) {
      if (!image.width || !image.height) return bad('The image source has a width or height of 0.');
      return Promise.resolve(made(image, image.width, image.height));
    }
    if (image instanceof HTMLVideoElement) {
      if (image.readyState < 2) return bad('The provided element has not retrieved data.');
      return Promise.resolve(made(image, image.videoWidth, image.videoHeight));
    }
    if (image instanceof ImageBitmap || image instanceof OffscreenCanvas) {
      if (!image._c) return bad('The image source is detached.');
      if (!image.width || !image.height) return bad('The image source has a width or height of 0.');
      return Promise.resolve(made(image._c, image.width, image.height));
    }
    if (image instanceof ImageData) {
      var holder = document.createElement('canvas');
      holder.width = image.width; holder.height = image.height;
      holder.getContext('2d').putImageData(image, 0, 0);
      return Promise.resolve(made(holder, image.width, image.height));
    }
    if (image instanceof Blob) {  // its bytes decoded as a picture
      return image.arrayBuffer().then(function (buffer) {
        var bytes = new Uint8Array(buffer), binary = '';
        for (var i = 0; i < bytes.length; i += 0x8000) binary += String.fromCharCode.apply(null, bytes.subarray(i, i + 0x8000));
        return new Promise(function (resolve, reject) {
          var img = new Image();
          img.onload = function () { resolve(made(img, img.naturalWidth, img.naturalHeight)); };
          img.onerror = function () { reject(new DOMException(what + 'The source image could not be decoded.', 'InvalidStateError')); };
          img.src = 'data:' + (image.type || 'application/octet-stream') + ';base64,' + btoa(binary);
        });
      });
    }
  } catch (e) { return Promise.reject(e); }
  return fail('TypeError', what + "The provided value is not of type '(Blob or HTMLCanvasElement or HTMLImageElement or HTMLVideoElement or ImageBitmap or ImageData)'.");
}
)JS"
R"JS(
// OffscreenCanvas (HTML 4.12.5.3), in a window: a canvas in no document, whose bitmap is that of a canvas element no
// document holds, or after transferControlToOffscreen() the placeholder element's own (what is drawn shows there).
// Its 2D context has a prototype of its own with the 2D methods but no focus or scrolling ones, so it is no
// CanvasRenderingContext2D.
var offscreenPlaceholders = new WeakSet(), elementGetContext = HTMLCanvasElement.prototype.getContext;
function OffscreenCanvasRenderingContext2D() { throw new TypeError('Illegal constructor'); }
(function () {
  var from = CanvasRenderingContext2D.prototype, to = OffscreenCanvasRenderingContext2D.prototype;
  Object.getOwnPropertyNames(from).forEach(function (name) {
    if (['constructor', 'canvas', 'drawFocusIfNeeded', 'scrollPathIntoView'].indexOf(name) < 0) Object.defineProperty(to, name, Object.getOwnPropertyDescriptor(from, name));
  });
  Object.defineProperty(to, 'canvas', { get: function () { return this._offscreen; }, enumerable: true, configurable: true });
  Object.defineProperty(to, Symbol.toStringTag, { value: 'OffscreenCanvasRenderingContext2D', configurable: true });
})();
function enforceSize(v, what) {  // ([EnforceRange] unsigned long long)
  var n = Number(v);
  if (!isFinite(n) || Math.trunc(n) < 0 || Math.trunc(n) > Number.MAX_SAFE_INTEGER) throw new TypeError("Failed to construct 'OffscreenCanvas': Value is outside the 'unsigned long long' value range.");
  return Math.trunc(n);
}
class OffscreenCanvas extends EventTarget {
  constructor(width, height) {
    if (arguments.length < 2) throw new TypeError("Failed to construct 'OffscreenCanvas': 2 arguments required, but only " + arguments.length + ' present.');
    width = enforceSize(width); height = enforceSize(height);
    super();
    var c = document.createElement('canvas');
    c.width = width; c.height = height;
    Object.defineProperties(this, { _c: { value: c, writable: true }, _mode: { value: null, writable: true } });
  }
  get width() { return this._c ? this._c.width : 0; }
  set width(v) { if (this._c) this._c.width = v; }
  get height() { return this._c ? this._c.height : 0; }
  set height(v) { if (this._c) this._c.height = v; }
  getContext(type, options) {
    if (arguments.length < 1) throw new TypeError("Failed to execute 'getContext' on 'OffscreenCanvas': 1 argument required, but only 0 present.");
    type = String(type);
    if (['2d', 'webgl', 'webgl2', 'bitmaprenderer'].indexOf(type) < 0) throw new TypeError("Failed to execute 'getContext' on 'OffscreenCanvas': The provided value '" + type + "' is not a valid enum value of type OffscreenRenderingContextId.");
    if (!this._c) throw new DOMException("Failed to execute 'getContext' on 'OffscreenCanvas': OffscreenCanvas object is detached", 'InvalidStateError');
    if (this._mode !== null && this._mode !== type) return null;
    var ctx = type === '2d' || type === 'webgl' ? Reflect.apply(elementGetContext, this._c, [type, options]) : null;
    if (!ctx) return null;
    if (this._mode === null) {
      this._mode = type;
      Object.defineProperty(ctx, '_offscreen', { value: this });
      if (type === '2d') Object.setPrototypeOf(ctx, OffscreenCanvasRenderingContext2D.prototype);
      else Object.defineProperty(ctx, 'canvas', { get: function () { return this._offscreen; }, configurable: true });
    }
    return ctx;
  }
  // its bitmap as an ImageBitmap, and a new blank one in its place
  transferToImageBitmap() {
    if (!this._c || this._mode === null) throw new DOMException("Failed to execute 'transferToImageBitmap' on 'OffscreenCanvas': Cannot transfer an ImageBitmap from an OffscreenCanvas with no context", 'InvalidStateError');
    var copy = document.createElement('canvas');
    copy.width = this._c.width; copy.height = this._c.height;
    if (copy.width && copy.height) copy.getContext('2d').drawImage(this._c, 0, 0);
    var bitmap = new ImageBitmap(bitmapKey);
    bitmap._c = copy;
    if (this._mode === '2d') { var ctx = Reflect.apply(elementGetContext, this._c, ['2d']); ctx.save(); ctx.setTransform(1, 0, 0, 1, 0, 0); ctx.clearRect(0, 0, this._c.width, this._c.height); ctx.restore(); }
    return bitmap;
  }
  convertToBlob(options) {
    var c = this._c, type = options && options.type !== undefined ? String(options.type) : 'image/png', quality = options ? options.quality : undefined;
    if (!c) return Promise.reject(new DOMException("Failed to execute 'convertToBlob' on 'OffscreenCanvas': OffscreenCanvas object is detached.", 'InvalidStateError'));
    if (!c.width || !c.height) return Promise.reject(new DOMException("Failed to execute 'convertToBlob' on 'OffscreenCanvas': The size of the OffscreenCanvas is zero.", 'IndexSizeError'));
    return new Promise(function (resolve) { c.toBlob(resolve, type, quality); });
  }
}
['oncontextlost', 'oncontextrestored'].forEach(function (name) { eventHandler(OffscreenCanvas.prototype, name); });
Object.defineProperty(OffscreenCanvas.prototype, Symbol.toStringTag, { value: 'OffscreenCanvas', configurable: true });
// a canvas element that hands its bitmap to an OffscreenCanvas: what is drawn there shows here, and this element
// gives no context and keeps its size
HTMLCanvasElement.prototype.transferControlToOffscreen = function () {
  if (canvasKinds.get(this) || offscreenPlaceholders.has(this)) throw new DOMException("Failed to execute 'transferControlToOffscreen' on 'HTMLCanvasElement': Cannot transfer control from a canvas that has a rendering context.", 'InvalidStateError');
  var off = new OffscreenCanvas(0, 0);
  off._c = this;
  offscreenPlaceholders.add(this);
  return off;
};
HTMLCanvasElement.prototype.getContext = function getContext(type, attributes) {
  if (offscreenPlaceholders.has(this)) throw new DOMException("Failed to execute 'getContext' on 'HTMLCanvasElement': Cannot get context from a canvas that has transferred its control to offscreen.", 'InvalidStateError');
  return Reflect.apply(elementGetContext, this, arguments);
};
['width', 'height'].forEach(function (name) {
  var d = Object.getOwnPropertyDescriptor(HTMLCanvasElement.prototype, name), set = d.set;
  d.set = function (v) {
    if (offscreenPlaceholders.has(this)) throw new DOMException("Failed to set the '" + name + "' property on 'HTMLCanvasElement': Cannot resize canvas after call to transferControlToOffscreen().", 'InvalidStateError');
    Reflect.apply(set, this, [v]);
  };
  Object.defineProperty(HTMLCanvasElement.prototype, name, d);
});
)JS"
R"JS(
// ---- Geometry Interfaces 1: points, rectangles, quadrilaterals and 4x4 matrices. Their values are internal
// (geometryState: the kind, whether it is one of the writable interfaces, and the values); DOMPoint, DOMRect and
// DOMMatrix extend the read-only interfaces with setters.
var geometryState = new WeakMap();
var typedArrayLength = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Int8Array.prototype), 'length').get;
var typedArrayBuffer = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Int8Array.prototype), 'buffer').get;
function geometryOf(o, kind, writable) {  // (an interface's brand check: the object's state, or a TypeError)
  var st = geometryState.get(o);
  if (!st || st.kind !== kind || (writable && !st.writable)) throw new TypeError('Illegal invocation');
  return st;
}
function geometryObject(cls, state) { var o = Object.create(cls.prototype); geometryState.set(o, state); return o; }
// WebIDL dictionaries: undefined and null are empty ones, another value that is no object a TypeError
function dictionaryOf(v, type, fail) {
  if (v === undefined || v === null) return {};
  if (typeof v !== 'object' && typeof v !== 'function') throw new TypeError(fail + "The provided value is not of type '" + type + "'.");
  return v;
}
function doubleMember(d, name, fallback) { var v = d[name]; return v === undefined ? fallback : +v; }  // (an unrestricted double)
function pointInit(v, fail) {  // DOMPointInit, its members read in order (w, x, y, z): a DOMPoint's state
  var d = dictionaryOf(v, 'DOMPointInit', fail);
  var w = doubleMember(d, 'w', 1), x = doubleMember(d, 'x', 0), y = doubleMember(d, 'y', 0), z = doubleMember(d, 'z', 0);
  return { kind: 'point', writable: true, x: x, y: y, z: z, w: w };
}
function rectInit(v, fail) {  // DOMRectInit (height, width, x, y): a DOMRect's state
  var d = dictionaryOf(v, 'DOMRectInit', fail);
  var height = doubleMember(d, 'height', 0), width = doubleMember(d, 'width', 0), x = doubleMember(d, 'x', 0), y = doubleMember(d, 'y', 0);
  return { kind: 'rect', writable: true, x: x, y: y, width: width, height: height };
}
function makePoint(x, y, z, w, readOnly) { return geometryObject(readOnly ? DOMPointReadOnly : DOMPoint, { kind: 'point', writable: !readOnly, x: x, y: y, z: z, w: w }); }
function makeRect(x, y, width, height, readOnly) { return geometryObject(readOnly ? DOMRectReadOnly : DOMRect, { kind: 'rect', writable: !readOnly, x: x, y: y, width: width, height: height }); }
function nanSafe(f, values) { return values.some(function (v) { return v !== v; }) ? NaN : f.apply(Math, values); }
// the attributes of a read-only interface (getters) and of the writable one that extends it (getters and setters)
function geometryAttributes(readOnly, writable, kind, names) {
  names.forEach(function (name) {
    var ro = { get [name]() { return geometryOf(this, kind)[name]; } };
    var rw = { get [name]() { return geometryOf(this, kind, true)[name]; }, set [name](v) { geometryOf(this, kind, true)[name] = +v; } };
    Object.defineProperty(readOnly.prototype, name, Object.assign(Object.getOwnPropertyDescriptor(ro, name), { enumerable: true }));
    Object.defineProperty(writable.prototype, name, Object.assign(Object.getOwnPropertyDescriptor(rw, name), { enumerable: true }));
  });
}
function geometryInterfaces(classes) {  // (WebIDL: their operations, attributes and static operations are enumerable)
  classes.forEach(function (cls) {
    enumerableMembers(cls);
    Object.getOwnPropertyNames(cls).forEach(function (name) {
      var d = Object.getOwnPropertyDescriptor(cls, name);
      if (typeof d.value === 'function') Object.defineProperty(cls, name, Object.assign(d, { enumerable: true }));
    });
  });
}

// -- DOMPointReadOnly and DOMPoint (Geometry 1, 2)
class DOMPointReadOnly {
  constructor(x = 0, y = 0, z = 0, w = 1) { geometryState.set(this, { kind: 'point', writable: false, x: +x, y: +y, z: +z, w: +w }); }
  static fromPoint(other = {}) { var st = pointInit(other, "Failed to execute 'fromPoint' on 'DOMPointReadOnly': "); st.writable = false; return geometryObject(DOMPointReadOnly, st); }
  matrixTransform(matrix = {}) {
    var st = geometryOf(this, 'point');
    return transformPoint(st, matrixInit(matrix, "Failed to execute 'matrixTransform' on 'DOMPointReadOnly': "));
  }
  toJSON() { var st = geometryOf(this, 'point'); return { x: st.x, y: st.y, z: st.z, w: st.w }; }
}
class DOMPoint extends DOMPointReadOnly {
  constructor(x = 0, y = 0, z = 0, w = 1) { super(x, y, z, w); geometryState.get(this).writable = true; }
  static fromPoint(other = {}) { return geometryObject(DOMPoint, pointInit(other, "Failed to execute 'fromPoint' on 'DOMPoint': ")); }
}
geometryAttributes(DOMPointReadOnly, DOMPoint, 'point', ['x', 'y', 'z', 'w']);

// -- DOMRectReadOnly and DOMRect (Geometry 1, 3): a width or height may be negative
function rectEdges(st) {
  return { top: nanSafe(Math.min, [st.y, st.y + st.height]), right: nanSafe(Math.max, [st.x, st.x + st.width]),
           bottom: nanSafe(Math.max, [st.y, st.y + st.height]), left: nanSafe(Math.min, [st.x, st.x + st.width]) };
}
class DOMRectReadOnly {
  constructor(x = 0, y = 0, width = 0, height = 0) { geometryState.set(this, { kind: 'rect', writable: false, x: +x, y: +y, width: +width, height: +height }); }
  static fromRect(other = {}) { var st = rectInit(other, "Failed to execute 'fromRect' on 'DOMRectReadOnly': "); st.writable = false; return geometryObject(DOMRectReadOnly, st); }
  get top() { return rectEdges(geometryOf(this, 'rect')).top; }
  get right() { return rectEdges(geometryOf(this, 'rect')).right; }
  get bottom() { return rectEdges(geometryOf(this, 'rect')).bottom; }
  get left() { return rectEdges(geometryOf(this, 'rect')).left; }
  toJSON() {
    var st = geometryOf(this, 'rect'), e = rectEdges(st);
    return { x: st.x, y: st.y, width: st.width, height: st.height, top: e.top, right: e.right, bottom: e.bottom, left: e.left };
  }
}
class DOMRect extends DOMRectReadOnly {
  constructor(x = 0, y = 0, width = 0, height = 0) { super(x, y, width, height); geometryState.get(this).writable = true; }
  static fromRect(other = {}) { return geometryObject(DOMRect, rectInit(other, "Failed to execute 'fromRect' on 'DOMRect': ")); }
}
geometryAttributes(DOMRectReadOnly, DOMRect, 'rect', ['x', 'y', 'width', 'height']);

// -- DOMQuad (Geometry 1, 5): four DOMPoints, which may be changed
class DOMQuad {
  constructor(p1 = {}, p2 = {}, p3 = {}, p4 = {}) {
    var fail = "Failed to construct 'DOMQuad': ", points = [pointInit(p1, fail), pointInit(p2, fail), pointInit(p3, fail), pointInit(p4, fail)];
    geometryState.set(this, { kind: 'quad', points: points.map(function (st) { return geometryObject(DOMPoint, st); }) });
  }
  static fromRect(other = {}) {
    var r = rectInit(other, "Failed to execute 'fromRect' on 'DOMQuad': "), x = r.x, y = r.y, w = r.width, h = r.height;
    return makeQuad([makePoint(x, y, 0, 1), makePoint(x + w, y, 0, 1), makePoint(x + w, y + h, 0, 1), makePoint(x, y + h, 0, 1)]);
  }
  static fromQuad(other = {}) {
    var fail = "Failed to execute 'fromQuad' on 'DOMQuad': ", d = dictionaryOf(other, 'DOMQuadInit', fail);
    return makeQuad(['p1', 'p2', 'p3', 'p4'].map(function (n) { return geometryObject(DOMPoint, pointInit(d[n], fail)); }));
  }
  get p1() { return geometryOf(this, 'quad').points[0]; }
  get p2() { return geometryOf(this, 'quad').points[1]; }
  get p3() { return geometryOf(this, 'quad').points[2]; }
  get p4() { return geometryOf(this, 'quad').points[3]; }
  getBounds() {
    var points = geometryOf(this, 'quad').points.map(function (p) { return geometryState.get(p); });
    var xs = points.map(function (p) { return p.x; }), ys = points.map(function (p) { return p.y; });
    var left = nanSafe(Math.min, xs), top = nanSafe(Math.min, ys), right = nanSafe(Math.max, xs), bottom = nanSafe(Math.max, ys);
    return makeRect(left, top, right - left, bottom - top);
  }
  toJSON() { var p = geometryOf(this, 'quad').points; return { p1: p[0], p2: p[1], p3: p[2], p4: p[3] }; }
}
function makeQuad(points) { return geometryObject(DOMQuad, { kind: 'quad', points: points }); }
// The serialization steps (2, 3, 6) keep a point's or rectangle's values and a matrix's 6 or 16 by "is 2D"; the
// deserialization steps make an object of the same interface (a quad's points are serialized on their own).
function geometryValues(st) {
  return st.kind === 'point' ? [st.x, st.y, st.z, st.w] : st.kind === 'rect' ? [st.x, st.y, st.width, st.height]
    : st.is2D ? [st.m[0], st.m[1], st.m[4], st.m[5], st.m[12], st.m[13]] : st.m.slice();
}
function geometryFromValues(kind, writable, v) {
  if (kind === 'point') return makePoint(v[0], v[1], v[2], v[3], !writable);
  if (kind === 'rect') return makeRect(v[0], v[1], v[2], v[3], !writable);
  return makeMatrix(writable ? DOMMatrix : DOMMatrixReadOnly, v.length === 6 ? matrix2d(v) : v, v.length === 6);
}
)JS"
R"JS(
// -- DOMMatrixReadOnly and DOMMatrix (Geometry 1, 6), their 16 elements in column-major order (m11, m12, m13,
// m14, m21, ...) and "is 2D"
var matrixNames = ['m11', 'm12', 'm13', 'm14', 'm21', 'm22', 'm23', 'm24', 'm31', 'm32', 'm33', 'm34', 'm41', 'm42', 'm43', 'm44'];
function identityElements() { return [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]; }
function matrix2d(six) { var m = identityElements(); m[0] = six[0]; m[1] = six[1]; m[4] = six[2]; m[5] = six[3]; m[12] = six[4]; m[13] = six[5]; return m; }
function makeMatrix(cls, m, is2D) { return geometryObject(cls, { kind: 'matrix', writable: cls === DOMMatrix, m: m, is2D: is2D }); }
function sameValueZero(a, b) { return a === b || (a !== a && b !== b); }
// A DOMMatrixInit dictionary converted, validated and fixed up (6.1): its elements and is2D
function matrixInit(v, fail) {
  var d = dictionaryOf(v, 'DOMMatrixInit', fail), o = {}, x;
  ['a', 'b', 'c', 'd', 'e', 'f', 'm11', 'm12', 'm21', 'm22', 'm41', 'm42'].forEach(function (k) { if ((x = d[k]) !== undefined) o[k] = +x; });
  if ((x = d.is2D) !== undefined) o.is2D = !!x;
  ['m13', 'm14', 'm23', 'm24', 'm31', 'm32', 'm33', 'm34', 'm43', 'm44'].forEach(function (k) { o[k] = doubleMember(d, k, k === 'm33' || k === 'm44' ? 1 : 0); });
  [['a', 'm11', 1], ['b', 'm12', 0], ['c', 'm21', 0], ['d', 'm22', 1], ['e', 'm41', 0], ['f', 'm42', 0]].forEach(function (p) {
    if (o[p[0]] !== undefined && o[p[1]] !== undefined && !sameValueZero(o[p[0]], o[p[1]]))
      throw new TypeError(fail + "The '" + p[0] + "' and '" + p[1] + "' members differ.");
    if (o[p[1]] === undefined) o[p[1]] = o[p[0]] === undefined ? p[2] : o[p[0]];
  });
  var third = o.m13 !== 0 || o.m14 !== 0 || o.m23 !== 0 || o.m24 !== 0 || o.m31 !== 0 || o.m32 !== 0 || o.m34 !== 0 || o.m43 !== 0 || o.m33 !== 1 || o.m44 !== 1;
  if (o.is2D === true && third) throw new TypeError(fail + "The 'is2D' member is true, but the matrix is a 3D one.");
  if (o.is2D === undefined) o.is2D = !third;
  return o.is2D ? { m: matrix2d([o.m11, o.m12, o.m21, o.m22, o.m41, o.m42]), is2D: true } : { m: matrixNames.map(function (n) { return o[n]; }), is2D: false };
}
function multiplyElements(a, b) {  // a times b
  var out = new Array(16);
  for (var c = 0; c < 4; c++)
    for (var r = 0; r < 4; r++) out[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
  return out;
}
function postMultiply(st, m) { st.m = multiplyElements(st.m, m); }
function transformPoint(p, matrix) {  // (2.1: the point as a column vector, pre-multiplied by the matrix)
  var m = matrix.m, v = [p.x, p.y, p.z, p.w];
  var out = [0, 1, 2, 3].map(function (r) { return m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3]; });
  return makePoint(out[0], out[1], out[2], out[3]);
}
// the matrices of CSS Transforms 2, 12 (angles in degrees)
function translation(tx, ty, tz) { var m = identityElements(); m[12] = tx; m[13] = ty; m[14] = tz; return m; }
function scaling(sx, sy, sz) { var m = identityElements(); m[0] = sx; m[5] = sy; m[10] = sz; return m; }
function sinCosDegrees(degrees) {  // [sin, cos], exact at multiples of 90 degrees
  if (degrees % 90 === 0) return [[0, 1], [1, 0], [0, -1], [-1, 0]][((degrees / 90) % 4 + 4) % 4];
  var rad = degrees * Math.PI / 180;
  return [Math.sin(rad), Math.cos(rad)];
}
function rotation(x, y, z, degrees) {  // about the vector [x, y, z], normalized (none when it cannot be)
  var m = identityElements(), length = Math.sqrt(x * x + y * y + z * z), sc = sinCosDegrees(degrees), s = sc[0], c = sc[1];
  if (length === 0) return m;
  x /= length; y /= length; z /= length;
  if (x === 0 && y === 0 && z === 1) { m[0] = c; m[1] = s; m[4] = -s; m[5] = c; return m; }
  if (x === 1 && y === 0 && z === 0) { m[5] = c; m[6] = s; m[9] = -s; m[10] = c; return m; }
  if (x === 0 && y === 1 && z === 0) { m[0] = c; m[2] = -s; m[8] = s; m[10] = c; return m; }
  var t = 1 - c;  // (the same matrix as the specification's, written with the whole angle's sine and cosine)
  m[0] = c + x * x * t; m[1] = x * y * t + z * s; m[2] = x * z * t - y * s;
  m[4] = x * y * t - z * s; m[5] = c + y * y * t; m[6] = y * z * t + x * s;
  m[8] = x * z * t + y * s; m[9] = y * z * t - x * s; m[10] = c + z * z * t;
  return m;
}
function skewing(ax, ay) { var m = identityElements(); m[4] = Math.tan(ax * Math.PI / 180); m[1] = Math.tan(ay * Math.PI / 180); return m; }
function perspective(d) { var m = identityElements(); m[11] = -1 / d; return m; }
function invert(st) {  // (a matrix that cannot be inverted becomes NaN throughout, and 3D)
  var a = st.m, inv, det;
  if (st.is2D) {
    det = a[0] * a[5] - a[1] * a[4];
    var r = 1 / det;
    inv = matrix2d([a[5] * r, -a[1] * r, -a[4] * r, a[0] * r, (a[4] * a[13] - a[5] * a[12]) * r, (a[1] * a[12] - a[0] * a[13]) * r]);
  } else {  // the adjugate over the determinant
    var c = new Array(16);
    c[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    c[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    c[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    c[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    c[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    c[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    c[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    c[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    c[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    c[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    c[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    c[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    c[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    c[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    c[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    c[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    det = a[0] * c[0] + a[1] * c[4] + a[2] * c[8] + a[3] * c[12];
    var r4 = 1 / det;
    inv = c.map(function (v) { return v * r4; });
  }
  if (det === 0 || !isFinite(det)) { st.m = matrixNames.map(function () { return NaN; }); st.is2D = false; }
  else st.m = inv;
}
// the mutable transformation methods (6.6), on a matrix's state
var matrixMethods = {
  translate: function (st, tx, ty, tz) { postMultiply(st, translation(tx, ty, tz)); if (tz !== 0) st.is2D = false; },
  scale: function (st, sx, sy, sz, ox, oy, oz) {
    matrixMethods.translate(st, ox, oy, oz);
    postMultiply(st, scaling(sx, sy, sz));
    matrixMethods.translate(st, -ox, -oy, -oz);
    if (sz !== 1) st.is2D = false;
  },
  scale3d: function (st, s, ox, oy, oz) {
    matrixMethods.translate(st, ox, oy, oz);
    postMultiply(st, scaling(s, s, s));
    matrixMethods.translate(st, -ox, -oy, -oz);
    if (s !== 1) st.is2D = false;
  },
  rotate: function (st, rotX, rotY, rotZ) {
    if (rotY === undefined && rotZ === undefined) { rotZ = rotX; rotX = 0; rotY = 0; }
    if (rotY === undefined) rotY = 0;
    if (rotZ === undefined) rotZ = 0;
    if (rotX !== 0 || rotY !== 0) st.is2D = false;
    postMultiply(st, rotation(0, 0, 1, rotZ));
    postMultiply(st, rotation(0, 1, 0, rotY));
    postMultiply(st, rotation(1, 0, 0, rotX));
  },
  rotateFromVector: function (st, x, y) { postMultiply(st, rotation(0, 0, 1, x === 0 && y === 0 ? 0 : Math.atan2(y, x) * 180 / Math.PI)); },
  rotateAxisAngle: function (st, x, y, z, angle) { postMultiply(st, rotation(x, y, z, angle)); if (x !== 0 || y !== 0) st.is2D = false; },
  skewX: function (st, sx) { postMultiply(st, skewing(sx, 0)); },
  skewY: function (st, sy) { postMultiply(st, skewing(0, sy)); },
  multiply: function (st, other, pre) { st.m = pre ? multiplyElements(other.m, st.m) : multiplyElements(st.m, other.m); if (!other.is2D) st.is2D = false; }
};
function isIdentity(m) { return m.every(function (v, i) { return v === (i % 5 === 0 ? 1 : 0); }); }
function optionalDouble(v) { return v === undefined ? undefined : +v; }
function copyOf(o) { var st = geometryOf(o, 'matrix'); return { kind: 'matrix', writable: true, m: st.m.slice(), is2D: st.is2D }; }
)JS"
R"JS(
class DOMMatrixReadOnly {
  constructor(init = undefined) {
    var fail = "Failed to construct '" + (this instanceof DOMMatrix ? 'DOMMatrix' : 'DOMMatrixReadOnly') + "': ", m;
    if (init === undefined) m = { m: identityElements(), is2D: true };
    else {
      // (DOMString or sequence<unrestricted double>): an object with an iterator is a sequence, anything else a string
      var method = init !== null && (typeof init === 'object' || typeof init === 'function') ? init[Symbol.iterator] : undefined;
      if (method !== undefined && method !== null) {
        if (typeof method !== 'function') throw new TypeError(fail + 'The object must have a callable @@iterator property.');
        var seq = sequenceFrom(init, method, function (x) { return +x; });
        if (seq.length === 6) m = { m: matrix2d(seq), is2D: true };
        else if (seq.length === 16) m = { m: seq, is2D: false };
        else throw new TypeError(fail + 'The sequence must contain 6 elements for a 2D matrix or 16 elements for a 3D matrix.');
      } else {
        var text = domString(init);
        if (!windowGlobal) throw new TypeError(fail + 'A string can only be parsed in a window.');
        m = parseTransformList(text);
        if (!m) throw new DOMException(fail + "Failed to parse '" + text + "'.", 'SyntaxError');
      }
    }
    geometryState.set(this, { kind: 'matrix', writable: false, m: m.m, is2D: m.is2D });
  }
  static fromMatrix(other = {}) { var o = matrixInit(other, "Failed to execute 'fromMatrix' on 'DOMMatrixReadOnly': "); return makeMatrix(DOMMatrixReadOnly, o.m, o.is2D); }
  static fromFloat32Array(array32) { return matrixFromArray(DOMMatrixReadOnly, arguments, 'Float32Array'); }
  static fromFloat64Array(array64) { return matrixFromArray(DOMMatrixReadOnly, arguments, 'Float64Array'); }
  get is2D() { return geometryOf(this, 'matrix').is2D; }
  get isIdentity() { return isIdentity(geometryOf(this, 'matrix').m); }
  translate(tx = 0, ty = 0, tz = 0) { var st = copyOf(this); matrixMethods.translate(st, +tx, +ty, +tz); return geometryObject(DOMMatrix, st); }
  scale(scaleX = 1, scaleY = undefined, scaleZ = 1, originX = 0, originY = 0, originZ = 0) {
    var st = copyOf(this), sx = +scaleX, sy = optionalDouble(scaleY);
    matrixMethods.scale(st, sx, sy === undefined ? sx : sy, +scaleZ, +originX, +originY, +originZ);
    return geometryObject(DOMMatrix, st);
  }
  scaleNonUniform(scaleX = 1, scaleY = 1) { var st = copyOf(this); matrixMethods.scale(st, +scaleX, +scaleY, 1, 0, 0, 0); return geometryObject(DOMMatrix, st); }
  scale3d(scale = 1, originX = 0, originY = 0, originZ = 0) { var st = copyOf(this); matrixMethods.scale3d(st, +scale, +originX, +originY, +originZ); return geometryObject(DOMMatrix, st); }
  rotate(rotX = 0, rotY = undefined, rotZ = undefined) {
    var st = copyOf(this);
    matrixMethods.rotate(st, +rotX, optionalDouble(rotY), optionalDouble(rotZ));
    return geometryObject(DOMMatrix, st);
  }
  rotateFromVector(x = 0, y = 0) { var st = copyOf(this); matrixMethods.rotateFromVector(st, +x, +y); return geometryObject(DOMMatrix, st); }
  rotateAxisAngle(x = 0, y = 0, z = 0, angle = 0) { var st = copyOf(this); matrixMethods.rotateAxisAngle(st, +x, +y, +z, +angle); return geometryObject(DOMMatrix, st); }
  skewX(sx = 0) { var st = copyOf(this); matrixMethods.skewX(st, +sx); return geometryObject(DOMMatrix, st); }
  skewY(sy = 0) { var st = copyOf(this); matrixMethods.skewY(st, +sy); return geometryObject(DOMMatrix, st); }
  multiply(other = {}) {
    var st = copyOf(this);
    matrixMethods.multiply(st, matrixInit(other, "Failed to execute 'multiply' on 'DOMMatrixReadOnly': "));
    return geometryObject(DOMMatrix, st);
  }
  flipX() { var st = copyOf(this); postMultiply(st, matrix2d([-1, 0, 0, 1, 0, 0])); return geometryObject(DOMMatrix, st); }
  flipY() { var st = copyOf(this); postMultiply(st, matrix2d([1, 0, 0, -1, 0, 0])); return geometryObject(DOMMatrix, st); }
  inverse() { var st = copyOf(this); invert(st); return geometryObject(DOMMatrix, st); }
  transformPoint(point = {}) {
    var st = geometryOf(this, 'matrix');
    return transformPoint(pointInit(point, "Failed to execute 'transformPoint' on 'DOMMatrixReadOnly': "), st);
  }
  toFloat32Array() { return new Float32Array(geometryOf(this, 'matrix').m); }
  toFloat64Array() { return new Float64Array(geometryOf(this, 'matrix').m); }
  toJSON() {
    var st = geometryOf(this, 'matrix'), m = st.m, j = { a: m[0], b: m[1], c: m[4], d: m[5], e: m[12], f: m[13] };
    matrixNames.forEach(function (n, i) { j[n] = m[i]; });
    j.is2D = st.is2D;
    j.isIdentity = isIdentity(m);
    return j;
  }
}
function matrixFromArray(cls, args, type) {  // fromFloat32Array() and fromFloat64Array()
  var fail = "Failed to execute 'from" + type + "' on '" + cls.name + "': ", a = args[0], m = [];
  argsNeeded(args, 1, fail);
  if (taTag.call(a) !== type) throw new TypeError(fail + "parameter 1 is not of type '" + type + "'.");
  if (typedArrayBuffer.call(a).resizable) throw new TypeError(fail + 'The provided ArrayBufferView value must not be resizable.');
  for (var i = 0, n = typedArrayLength.call(a); i < n; i++) m.push(a[i]);
  if (n === 6) return makeMatrix(cls, matrix2d(m), true);
  if (n === 16) return makeMatrix(cls, m, false);
  throw new TypeError(fail + 'The array must contain 6 elements for a 2D matrix or 16 elements for a 3D matrix.');
}
class DOMMatrix extends DOMMatrixReadOnly {
  constructor(init = undefined) { super(init); geometryState.get(this).writable = true; }
  static fromMatrix(other = {}) { var o = matrixInit(other, "Failed to execute 'fromMatrix' on 'DOMMatrix': "); return makeMatrix(DOMMatrix, o.m, o.is2D); }
  static fromFloat32Array(array32) { return matrixFromArray(DOMMatrix, arguments, 'Float32Array'); }
  static fromFloat64Array(array64) { return matrixFromArray(DOMMatrix, arguments, 'Float64Array'); }
  multiplySelf(other = {}) {
    var st = geometryOf(this, 'matrix', true);
    matrixMethods.multiply(st, matrixInit(other, "Failed to execute 'multiplySelf' on 'DOMMatrix': "));
    return this;
  }
  preMultiplySelf(other = {}) {
    var st = geometryOf(this, 'matrix', true);
    matrixMethods.multiply(st, matrixInit(other, "Failed to execute 'preMultiplySelf' on 'DOMMatrix': "), true);
    return this;
  }
  translateSelf(tx = 0, ty = 0, tz = 0) { matrixMethods.translate(geometryOf(this, 'matrix', true), +tx, +ty, +tz); return this; }
  scaleSelf(scaleX = 1, scaleY = undefined, scaleZ = 1, originX = 0, originY = 0, originZ = 0) {
    var st = geometryOf(this, 'matrix', true), sx = +scaleX, sy = optionalDouble(scaleY);
    matrixMethods.scale(st, sx, sy === undefined ? sx : sy, +scaleZ, +originX, +originY, +originZ);
    return this;
  }
  scale3dSelf(scale = 1, originX = 0, originY = 0, originZ = 0) { matrixMethods.scale3d(geometryOf(this, 'matrix', true), +scale, +originX, +originY, +originZ); return this; }
  rotateSelf(rotX = 0, rotY = undefined, rotZ = undefined) {
    var st = geometryOf(this, 'matrix', true);
    matrixMethods.rotate(st, +rotX, optionalDouble(rotY), optionalDouble(rotZ));
    return this;
  }
  rotateFromVectorSelf(x = 0, y = 0) { matrixMethods.rotateFromVector(geometryOf(this, 'matrix', true), +x, +y); return this; }
  rotateAxisAngleSelf(x = 0, y = 0, z = 0, angle = 0) { matrixMethods.rotateAxisAngle(geometryOf(this, 'matrix', true), +x, +y, +z, +angle); return this; }
  skewXSelf(sx = 0) { matrixMethods.skewX(geometryOf(this, 'matrix', true), +sx); return this; }
  skewYSelf(sy = 0) { matrixMethods.skewY(geometryOf(this, 'matrix', true), +sy); return this; }
  invertSelf() { invert(geometryOf(this, 'matrix', true)); return this; }
}
// m11 to m44 and their 2D aliases a to f. On a DOMMatrix, setting an element outside the 2D part to anything but its
// identity value makes the matrix 3D.
var matrixAttributes = { a: 0, b: 1, c: 4, d: 5, e: 12, f: 13 };
matrixNames.forEach(function (name, i) { matrixAttributes[name] = i; });
Object.keys(matrixAttributes).forEach(function (name) {
  var i = matrixAttributes[name], twoD = [0, 1, 4, 5, 12, 13].indexOf(i) >= 0, identity = i % 5 === 0 ? 1 : 0;
  var ro = { get [name]() { return geometryOf(this, 'matrix').m[i]; } };
  var rw = {
    get [name]() { return geometryOf(this, 'matrix', true).m[i]; },
    set [name](v) { var st = geometryOf(this, 'matrix', true); st.m[i] = +v; if (!twoD && st.m[i] !== identity) st.is2D = false; }
  };
  Object.defineProperty(DOMMatrixReadOnly.prototype, name, Object.assign(Object.getOwnPropertyDescriptor(ro, name), { enumerable: true }));
  Object.defineProperty(DOMMatrix.prototype, name, Object.assign(Object.getOwnPropertyDescriptor(rw, name), { enumerable: true }));
});
geometryInterfaces([DOMPointReadOnly, DOMPoint, DOMRectReadOnly, DOMRect, DOMQuad, DOMMatrixReadOnly, DOMMatrix]);
if (windowGlobal) {
  // ([Exposed=Window]) the stringifier, setMatrixValue(), and the legacy window aliases
  Object.defineProperty(DOMMatrixReadOnly.prototype, 'toString', { value: {
    toString() {
      var st = geometryOf(this, 'matrix'), m = st.m;
      if (!m.every(isFinite)) throw new DOMException("Failed to execute 'toString' on 'DOMMatrixReadOnly': DOMMatrix cannot be serialized with NaN or Infinity values.", 'InvalidStateError');
      return st.is2D ? 'matrix(' + [m[0], m[1], m[4], m[5], m[12], m[13]].join(', ') + ')' : 'matrix3d(' + m.join(', ') + ')';
    } }.toString, writable: true, enumerable: true, configurable: true });
  Object.defineProperty(DOMMatrix.prototype, 'setMatrixValue', { value: {
    setMatrixValue(transformList) {
      var st = geometryOf(this, 'matrix', true), fail = "Failed to execute 'setMatrixValue' on 'DOMMatrix': ";
      argsNeeded(arguments, 1, fail);
      var text = domString(transformList), m = parseTransformList(text);
      if (!m) throw new DOMException(fail + "Failed to parse '" + text + "'.", 'SyntaxError');
      st.m = m.m;
      st.is2D = m.is2D;
      return this;
    } }.setMatrixValue, writable: true, enumerable: true, configurable: true });
}
[['DOMPointReadOnly', DOMPointReadOnly], ['DOMPoint', DOMPoint], ['DOMRectReadOnly', DOMRectReadOnly], ['DOMRect', DOMRect], ['DOMQuad', DOMQuad],
 ['DOMMatrixReadOnly', DOMMatrixReadOnly], ['DOMMatrix', DOMMatrix]].concat(windowGlobal ? [['SVGPoint', DOMPoint], ['SVGRect', DOMRect], ['SVGMatrix', DOMMatrix], ['WebKitCSSMatrix', DOMMatrix]] : [])
  .forEach(function (e) { Object.defineProperty(G, e[0], { value: e[1], writable: true, configurable: true }); });
)JS"
R"JS(
// -- Parsing a string into an abstract matrix (6.2): the CSS transform property's grammar (CSS Transforms 1 and 2)
// read from CSS Syntax 3 tokens, its lengths in absolute units only and its angles in degrees, with the math functions
// of CSS Values 4 (10) worked out. Null when the string does not parse.
var transformLengths = { px: 1, cm: 96 / 2.54, mm: 96 / 25.4, q: 96 / 101.6, in: 96, pc: 16, pt: 4 / 3 };
var transformAngles = { deg: 1, grad: 0.9, rad: 180 / Math.PI, turn: 360 };
function transformTokens(s) {  // [{t: 'num' (v, unit), 'fn' (name), 'ident' (name), '(', ')', ',' or 'delim' (v), sp: after whitespace}]
  var out = [], i = 0, space = false, numberRe = /[+-]?(\d+(\.\d+)?|\.\d+)([eE][+-]?\d+)?/y;
  var white = function (c) { return c === ' ' || c === '\t' || c === '\n' || c === '\r' || c === '\f'; };
  var digit = function (c) { return c >= '0' && c <= '9'; };
  var nameStart = function (c) { return c !== undefined && (/[A-Za-z_]/.test(c) || c.charCodeAt(0) >= 0x80); };
  var escape = function (j) { return s[j] === '\\' && s[j + 1] !== '\n' && s[j + 1] !== '\r' && s[j + 1] !== '\f'; };
  var startsName = function (j) { return s[j] === '-' ? nameStart(s[j + 1]) || s[j + 1] === '-' || escape(j + 1) : nameStart(s[j]) || escape(j); };
  var startsNumber = function (j) { if (s[j] === '+' || s[j] === '-') j++; return digit(s[j]) || (s[j] === '.' && digit(s[j + 1])); };
  var name = function () {  // (an ident sequence, its escapes undone)
    for (var r = ''; ;) {
      if (nameStart(s[i]) || digit(s[i]) || s[i] === '-') r += s[i++];
      else if (!escape(i)) return r;
      else {
        var hex = /[0-9A-Fa-f]{1,6}/y;
        hex.lastIndex = ++i;
        var h = hex.exec(s);
        if (h) {
          i += h[0].length;
          if (s[i] === '\r' && s[i + 1] === '\n') i += 2; else if (white(s[i])) i++;
          var cp = parseInt(h[0], 16);
          r += cp === 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) ? '\uFFFD' : String.fromCodePoint(cp);
        } else if (i >= s.length) r += '\uFFFD';
        else { var ch = String.fromCodePoint(s.codePointAt(i)); r += ch; i += ch.length; }
      }
    }
  };
  while (i < s.length) {
    var c = s[i];
    if (white(c)) { i++; space = true; continue; }
    if (c === '/' && s[i + 1] === '*') { var end = s.indexOf('*/', i + 2); i = end < 0 ? s.length : end + 2; continue; }
    var tok = { sp: space };
    space = false;
    if (startsNumber(i)) {
      numberRe.lastIndex = i;
      var n = numberRe.exec(s)[0];
      i += n.length;
      tok.t = 'num';
      tok.v = Number(n) + 0;  // (CSS has no negative zero)
      tok.unit = startsName(i) ? asciiLower(name()) : s[i] === '%' ? (i++, '%') : '';
    } else if (startsName(i)) {
      tok.name = asciiLower(name());
      if (s[i] === '(') { i++; tok.t = 'fn'; } else tok.t = 'ident';
    } else {
      tok.t = c === '(' || c === ')' || c === ',' ? c : 'delim';
      tok.v = c;
      i++;
    }
    out.push(tok);
  }
  return out;
}
// The transform functions: their arguments' types (n a number, p a number or percentage, l a length, a an angle,
// d perspective's length or none), how many may be left out at the end, whether the function is a 3D one, and its matrix.
var transformFunctions = {
  matrix: ['nnnnnn', 0, false, function (v) { return matrix2d(v); }],
  translate: ['ll', 1, false, function (v) { return translation(v[0], v.length > 1 ? v[1] : 0, 0); }],
  translatex: ['l', 0, false, function (v) { return translation(v[0], 0, 0); }],
  translatey: ['l', 0, false, function (v) { return translation(0, v[0], 0); }],
  scale: ['pp', 1, false, function (v) { return scaling(v[0], v.length > 1 ? v[1] : v[0], 1); }],
  scalex: ['p', 0, false, function (v) { return scaling(v[0], 1, 1); }],
  scaley: ['p', 0, false, function (v) { return scaling(1, v[0], 1); }],
  rotate: ['a', 0, false, function (v) { return rotation(0, 0, 1, v[0]); }],
  skew: ['aa', 1, false, function (v) { return skewing(v[0], v.length > 1 ? v[1] : 0); }],
  skewx: ['a', 0, false, function (v) { return skewing(v[0], 0); }],
  skewy: ['a', 0, false, function (v) { return skewing(0, v[0]); }],
  matrix3d: ['nnnnnnnnnnnnnnnn', 0, true, function (v) { return v; }],
  translate3d: ['lll', 0, true, function (v) { return translation(v[0], v[1], v[2]); }],
  translatez: ['l', 0, true, function (v) { return translation(0, 0, v[0]); }],
  scale3d: ['ppp', 0, true, function (v) { return scaling(v[0], v[1], v[2]); }],
  scalez: ['p', 0, true, function (v) { return scaling(1, 1, v[0]); }],
  rotate3d: ['nnna', 0, true, function (v) { return rotation(v[0], v[1], v[2], v[3]); }],
  rotatex: ['a', 0, true, function (v) { return rotation(1, 0, 0, v[0]); }],
  rotatey: ['a', 0, true, function (v) { return rotation(0, 1, 0, v[0]); }],
  rotatez: ['a', 0, true, function (v) { return rotation(0, 0, 1, v[0]); }],
  // (none is no perspective; a depth below 1px counts as 1px)
  perspective: ['d', 0, true, function (v) { return v[0] === 'none' ? identityElements() : perspective(Math.max(v[0], 1)); }]
};
var mathConstants = { e: Math.E, pi: Math.PI, infinity: Infinity, '-infinity': -Infinity, nan: NaN };
)JS"
R"JS(
function parseTransformList(text) {
  var tokens = transformTokens(text === '' ? 'matrix(1, 0, 0, 1, 0, 0)' : text), pos = 0;
  var at = function (t, v) { var k = tokens[pos]; return k !== undefined && k.t === t && (v === undefined || k.v === v || k.name === v); };
  var closed = function () { if (pos >= tokens.length) return true; if (!at(')')) return false; pos++; return true; };  // (the end closes)
  // a calculation (CSS Values 4, 10.1): {type, v} with the type 'number', 'percentage', 'length' (px) or 'angle'
  // (degrees), or null when it is invalid
  var sum = function () {
    var a = product();
    while (a && (at('delim', '+') || at('delim', '-'))) {
      var op = tokens[pos++];
      if (!op.sp || !tokens[pos] || !tokens[pos].sp) return null;  // (whitespace on both sides)
      var b = product();
      if (!b || b.type !== a.type) return null;
      a = { type: a.type, v: op.v === '+' ? a.v + b.v : a.v - b.v };
    }
    return a;
  };
  var product = function () {
    var a = operand();
    while (a && (at('delim', '*') || at('delim', '/'))) {
      var op = tokens[pos++].v, b = operand();
      if (!b) return null;
      if (op === '*' && a.type !== 'number' && b.type !== 'number') return null;
      if (op === '/' && b.type !== 'number' && b.type !== a.type) return null;
      a = op === '*' ? { type: a.type === 'number' ? b.type : a.type, v: a.v * b.v } : { type: b.type === 'number' ? a.type : 'number', v: a.v / b.v };
    }
    return a;
  };
  var operand = function () {
    var k = tokens[pos++];
    if (!k) return null;
    if (k.t === 'num') return dimension(k);
    if (k.t === '(') { var r = sum(); return r && closed() ? r : null; }
    if (k.t === 'ident' && mathConstants.hasOwnProperty(k.name)) return { type: 'number', v: mathConstants[k.name] };
    if (k.t === 'fn') return mathFunction(k.name);
    return null;
  };
  var dimension = function (k) {
    if (k.unit === '') return { type: 'number', v: k.v };
    if (k.unit === '%') return { type: 'percentage', v: k.v };
    if (transformLengths.hasOwnProperty(k.unit)) return { type: 'length', v: k.v * transformLengths[k.unit] };
    if (transformAngles.hasOwnProperty(k.unit)) return { type: 'angle', v: k.v * transformAngles[k.unit] };
    return null;  // (a relative length, or no length at all)
  };
  var mathFunction = function (name) {
    var args = [], strategy = 'nearest';
    if (!mathFunctions.hasOwnProperty(name)) return null;
    if (name === 'round' && at('ident') && ['nearest', 'up', 'down', 'to-zero'].indexOf(tokens[pos].name) >= 0) {
      strategy = tokens[pos++].name;
      if (!at(',')) return null;
      pos++;
    }
    for (;;) {
      var a = name === 'clamp' && (args.length === 0 || args.length === 2) && at('ident', 'none') && (tokens[pos + 1] === undefined || tokens[pos + 1].t === ',' || tokens[pos + 1].t === ')')
        ? (pos++, 'none') : sum();
      if (!a) return null;
      args.push(a);
      if (!at(',')) break;
      pos++;
    }
    return closed() ? mathFunctions[name](args, strategy) : null;
  };
  // a transform function's argument: a literal (a 0 stands for a length or an angle), a math function (its result
  // censored: NaN is 0, an infinity the largest finite value), or none
  var argument = function (type) {
    var k = tokens[pos];
    if (!k) return null;
    if (type === 'd' && at('ident', 'none')) { pos++; return 'none'; }
    var literal = k.t === 'num', r = k.t === 'fn' ? (pos++, mathFunction(k.name)) : literal ? (pos++, dimension(k)) : null;
    if (!r) return null;
    if (literal && r.type === 'number' && r.v === 0 && (type === 'l' || type === 'a' || type === 'd')) return 0;
    var v = r.v !== r.v ? 0 : Math.max(-Number.MAX_VALUE, Math.min(Number.MAX_VALUE, r.v)) + 0;
    if (type === 'n' && r.type === 'number') return v;
    if (type === 'p' && (r.type === 'number' || r.type === 'percentage')) return r.type === 'percentage' ? v / 100 : v;
    if ((type === 'l' || type === 'd') && r.type === 'length') return type === 'd' && v < 0 ? (literal ? null : 0) : v;
    if (type === 'a' && r.type === 'angle') return v;
    return null;
  };
  if (tokens.length === 1 && at('ident', 'none')) return { m: identityElements(), is2D: true };
  var m = identityElements(), twoD = true;
  if (!tokens.length) return null;
  while (pos < tokens.length) {
    var f = tokens[pos++], def = f.t === 'fn' && transformFunctions.hasOwnProperty(f.name) ? transformFunctions[f.name] : null, args = [];
    if (!def) return null;
    for (var k = 0; k < def[0].length; k++) {
      if (k > 0) {
        if (k >= def[0].length - def[1] && (pos >= tokens.length || at(')'))) break;  // (an optional argument left out)
        if (!at(',')) return null;
        pos++;
      }
      var a = argument(def[0][k]);
      if (a === null) return null;
      args.push(a);
    }
    if (!closed()) return null;
    m = multiplyElements(m, def[3](args));
    if (def[2]) twoD = false;
  }
  return { m: m, is2D: twoD };
}
// The math functions (CSS Values 4, 10.2 to 10.7), on calculations of one type where they take several
var mathFunctions = (function () {
  var same = function (args) { return args.every(function (a) { return a === 'none' || a.type === args[1 % args.length].type; }); };
  var numbers = function (args) { return args.every(function (a) { return a.type === 'number'; }); };
  var number = function (v) { return { type: 'number', v: v }; }, angle = function (rad) { return { type: 'angle', v: rad * 180 / Math.PI }; };
  var radians = function (a) { return a.type === 'angle' ? a.v * Math.PI / 180 : a.v; };
  var trig = function (f) { return function (args) { return args.length === 1 && (args[0].type === 'number' || args[0].type === 'angle') ? number(f(radians(args[0]))) : null; }; };
  var arc = function (f) { return function (args) { return args.length === 1 && numbers(args) ? angle(f(args[0].v)) : null; }; };
  var stepped = function (f) { return function (args, strategy) { return args.length === 2 && same(args) ? { type: args[0].type, v: f(args[0].v, args[1].v, strategy) } : null; }; };
  return {
    calc: function (args) { return args.length === 1 ? args[0] : null; },
    min: function (args) { return same(args) ? { type: args[0].type, v: nanSafe(Math.min, args.map(function (a) { return a.v; })) } : null; },
    max: function (args) { return same(args) ? { type: args[0].type, v: nanSafe(Math.max, args.map(function (a) { return a.v; })) } : null; },
    clamp: function (args) {
      if (args.length !== 3 || args[1] === 'none' || !same(args)) return null;
      var lo = args[0] === 'none' ? -Infinity : args[0].v, hi = args[2] === 'none' ? Infinity : args[2].v;
      return { type: args[1].type, v: nanSafe(Math.max, [lo, nanSafe(Math.min, [args[1].v, hi])]) };
    },
    round: function (args, strategy) {
      if (args.length === 1 && args[0].type === 'number') args = [args[0], number(1)];
      return stepped(function (a, b) {
        if (b === 0 || (!isFinite(a) && !isFinite(b)) || a !== a || b !== b) return NaN;
        if (!isFinite(a)) return a;
        if (!isFinite(b)) {
          var positive = a > 0 || Object.is(a, 0);
          return strategy === 'up' ? (a > 0 ? Infinity : positive ? 0 : -0) : strategy === 'down' ? (a < 0 ? -Infinity : positive ? 0 : -0) : positive ? 0 : -0;
        }
        var step = Math.abs(b), lower = Math.floor(a / step) * step, upper = lower + step;  // (the multiples of B around A)
        if (a === lower) return a;
        var pick = strategy === 'up' ? upper : strategy === 'down' ? lower : strategy === 'to-zero' ? (Math.abs(lower) < Math.abs(upper) ? lower : upper)
          : (a - lower < upper - a ? lower : upper);
        return pick === 0 ? (lower === pick ? 0 : -0) : pick;
      })(args, strategy);
    },
    mod: stepped(function (a, b) {
      if (b === 0 || !isFinite(a) || a !== a || b !== b) return NaN;
      if (!isFinite(b)) return (a > 0 || Object.is(a, 0)) === b > 0 ? a : NaN;
      var r = a - Math.floor(a / b) * b;
      return r === 0 ? (b < 0 ? -0 : 0) : r;
    }),
    rem: stepped(function (a, b) { return b === 0 || !isFinite(a) || a !== a || b !== b ? NaN : !isFinite(b) ? a : a % b; }),
    abs: function (args) { return args.length === 1 ? { type: args[0].type, v: Math.abs(args[0].v) } : null; },
    sign: function (args) { return args.length === 1 ? number(Math.sign(args[0].v)) : null; },
    sin: trig(Math.sin), cos: trig(Math.cos), tan: trig(Math.tan),
    asin: arc(Math.asin), acos: arc(Math.acos), atan: arc(Math.atan),
    atan2: function (args) { return args.length === 2 && same(args) ? angle(Math.atan2(args[0].v, args[1].v)) : null; },
    pow: function (args) { return args.length === 2 && numbers(args) ? number(Math.pow(args[0].v, args[1].v)) : null; },
    sqrt: function (args) { return args.length === 1 && numbers(args) ? number(Math.sqrt(args[0].v)) : null; },
    hypot: function (args) { return same(args) ? { type: args[0].type, v: Math.hypot.apply(Math, args.map(function (a) { return a.v; })) } : null; },
    log: function (args) { return (args.length === 1 || args.length === 2) && numbers(args) ? number(Math.log(args[0].v) / (args.length > 1 ? Math.log(args[1].v) : 1)) : null; },
    exp: function (args) { return args.length === 1 && numbers(args) ? number(Math.exp(args[0].v)) : null; }
  };
})();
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
  setTimeout(function () { browserDispatch(el, new Event('error')); }, 0);
}
var MP = HTMLMediaElement.prototype;
delete MP.paused; delete MP.ended; delete MP.currentTime; delete MP.duration; delete MP.volume; delete MP.readyState; delete MP.networkState; delete MP.playbackRate;
function mediaProp(name, get, set) { Object.defineProperty(MP, name, { get: get, set: set, enumerable: true, configurable: true }); }
var NS = function (el) { return mediaState(el); };
mediaProp('src', function () { var v = this.getAttribute('src'); return v === null ? '' : new URL(v, document.baseURI).href; }, function (v) { this.setAttribute('src', String(v)); loadMedia(this); });
mediaProp('srcObject', function () { var st = mediaOf.get(this); return st ? st.srcObject : null; }, function (v) { playerFor(this).srcObject = v === undefined ? null : v; loadMedia(this); });
mediaProp('currentSrc', function () { var st = mediaOf.get(this); return st ? st.currentSrc : ''; });
mediaProp('currentTime', function () { var s = NS(this); return s ? s[0] : 0; }, function (v) {
  var st = playerFor(this); v = Number(v);
  if (!isFinite(v)) throw new TypeError("Failed to set the 'currentTime' property on 'HTMLMediaElement': The provided double value is non-finite.");
  if (st.id >= 0 && st.loaded) { st.seeking = true; mediaNative.seek(st.id, v); }  // (seeking from the start of the seek: HTML 4.8.11.9 step 4)
});
mediaProp('duration', function () { var st = mediaOf.get(this), s = NS(this); if (st && st.source) return this.readyState > 0 ? st.source._duration : NaN; return s ? s[1] : NaN; });
mediaProp('paused', function () { var s = NS(this), st = mediaOf.get(this); return s ? (s[2] && !st.stalled) || (s[3] && !!st.endPaused) : true; });
mediaProp('ended', function () { var s = NS(this); return s ? s[3] : false; });
mediaProp('readyState', function () {
  var st = mediaOf.get(this), s = NS(this);
  return st && st.source ? st.rs || 0 : s ? s[4] : 0;  // a MediaSource's follows what is buffered (mseMonitor)
});
mediaProp('networkState', function () { var s = NS(this); return s ? s[5] : (this.currentSrc ? 1 : 0); });
// true from a seek's start until seeked is fired (HTML 4.8.11.9), which the player may be done with before its seeking event
mediaProp('seeking', function () { var st = mediaOf.get(this), s = NS(this); return st && st.seeking !== undefined ? st.seeking : s ? s[6] : false; });
mediaProp('volume', function () { var s = NS(this); return s ? s[7] : (playerFor(this).volume === undefined ? 1 : playerFor(this).volume); }, function (v) {
  v = Number(v);
  if (!(v >= 0 && v <= 1)) throw new DOMException("Failed to set the 'volume' property on 'HTMLMediaElement': The volume provided (" + v + ') is outside the range [0, 1].', 'IndexSizeError');
  var st = playerFor(this); st.volume = v; if (st.id >= 0) mediaNative.set(st.id, 'volume', v);
  var el = this; setTimeout(function () { browserDispatch(el, new Event('volumechange')); }, 0);
});
mediaProp('muted', function () { var s = NS(this); return s ? s[8] : !!playerFor(this).muted; }, function (v) {
  var st = playerFor(this); st.muted = !!v; if (st.id >= 0) mediaNative.set(st.id, 'muted', !!v);
  var el = this; setTimeout(function () { browserDispatch(el, new Event('volumechange')); }, 0);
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
      browserDispatch(el, new Event('pause'));
    }
    if (type === 'play') st.endPaused = false;
    if (type === 'seeking') st.seeking = true;
    if (type === 'seeked') st.seeking = false;
    browserDispatch(el, new Event(type));
    if (type === 'play' && st.source) {  // HTML play(): waiting, or notify about playing
      if ((st.rs || 0) >= 3) mediaPlaying(el); else mseFire(el, 'waiting');
    }
  } catch (e) { reportError(e); }
});
// The states selectors see (HTML 4.16.3: :playing, :paused, :seeking, :buffering, :stalled, :muted), told to the style
// engine after each media event, which every change of them comes with
var setMediaPseudo = G.__mediaPseudo; delete G.__mediaPseudo;
['loadstart', 'emptied', 'play', 'pause', 'playing', 'waiting', 'seeking', 'seeked', 'volumechange', 'ended', 'stalled', 'canplay',
 'loadeddata', 'abort', 'error'].forEach(function (type) {
  G.addEventListener(type, function (e) {
    var el = e.target;
    if (!(el instanceof HTMLMediaElement)) return;
    var st = mediaOf.get(el), paused = el.paused, buffering = !paused && el.networkState === 2 && el.readyState <= 2;
    setMediaPseudo(el, 128 | (paused ? 2 : 1) | (el.seeking ? 4 : 0) | (buffering ? 8 : 0) | (buffering && st && st.stalled ? 16 : 0) | (el.muted ? 32 : 0));
  }, true);
});
// notify about playing (HTML 4.8.11.8): playing, and the play() promises resolve
function mediaPlaying(el) { mseTask(function () { browserDispatch(el, new Event('playing')); settlePlays(mediaOf.get(el)); }); }
)JS"
R"JS(
// ---- Web Audio (Web Audio API 1.1): contexts, their nodes and parameters, over the graph webaudio.cpp renders. A node
// has an id there; its parameters are numbered within it.
var audioNative = G.__audio;
delete G.__audio;
var audioKey = {}, audioSources = new Map();  // (source node id: the node, for its ended event)
function audioError(name, message) { return new DOMException(message, name); }
function finiteArg(v, what) {
  v = Number(v);
  if (!isFinite(v)) throw new TypeError("Failed to execute '" + what + "': The provided double value is non-finite.");
  return v;
}
function timeArg(v, what) {
  v = finiteArg(v, what);
  if (v < 0) throw new RangeError("Failed to execute '" + what + "': The time provided (" + v + ') is less than 0.');
  return v;
}
class AudioParam {
  constructor(key, node, index, value, lo, hi, rate) {
    if (key !== audioKey) throw new TypeError('Illegal constructor');
    this._node = node; this._index = index; this._default = value; this._min = lo; this._max = hi; this._rate = rate;
  }
  _op(op, a, b, c) { audioNative.param(this._node._ctx._id, this._node._id, this._index, op, a, b, c); return this; }
  get defaultValue() { return this._default; }
  get minValue() { return this._min; }
  get maxValue() { return this._max; }
  get automationRate() { return this._rate; }
  set automationRate(v) {
    v = String(v);
    if (v !== 'a-rate' && v !== 'k-rate') return;
    if (this._fixedRate && v !== this._rate) throw audioError('InvalidStateError', "Failed to set the 'automationRate' property on 'AudioParam': automationRate cannot be changed for this node.");
    this._rate = v;
  }
  get value() { return audioNative.param(this._node._ctx._id, this._node._id, this._index, -1); }
  set value(v) {  // (as setValueAtTime(value, currentTime): 1.6.2)
    v = finiteArg(v, 'value');
    this._op(0, v);
    this._op(1, v, this._node._ctx.currentTime);
  }
  setValueAtTime(value, startTime) { return this._op(1, finiteArg(value, 'setValueAtTime'), timeArg(startTime, 'setValueAtTime')); }
  linearRampToValueAtTime(value, endTime) { return this._op(2, finiteArg(value, 'linearRampToValueAtTime'), timeArg(endTime, 'linearRampToValueAtTime')); }
  exponentialRampToValueAtTime(value, endTime) {
    value = finiteArg(value, 'exponentialRampToValueAtTime');
    if (value === 0) throw new RangeError("Failed to execute 'exponentialRampToValueAtTime' on 'AudioParam': The float target value provided (0) should not be in the range (-1.40130e-45, 1.40130e-45).");
    return this._op(3, value, timeArg(endTime, 'exponentialRampToValueAtTime'));
  }
  setTargetAtTime(target, startTime, timeConstant) {
    target = finiteArg(target, 'setTargetAtTime'); startTime = timeArg(startTime, 'setTargetAtTime'); timeConstant = finiteArg(timeConstant, 'setTargetAtTime');
    if (timeConstant < 0) throw new RangeError("Failed to execute 'setTargetAtTime' on 'AudioParam': Time constant must be non-negative.");
    return timeConstant === 0 ? this._op(1, target, startTime) : this._op(4, target, startTime, timeConstant);
  }
  setValueCurveAtTime(values, startTime, duration) {
    var curve = Float32Array.from(values);
    startTime = timeArg(startTime, 'setValueCurveAtTime'); duration = finiteArg(duration, 'setValueCurveAtTime');
    if (curve.length < 2) throw audioError('InvalidStateError', "Failed to execute 'setValueCurveAtTime' on 'AudioParam': The curve length provided (" + curve.length + ') is less than the minimum bound (2).');
    if (duration <= 0) throw new RangeError("Failed to execute 'setValueCurveAtTime' on 'AudioParam': The duration provided (" + duration + ') is less than or equal to the minimum bound (0).');
    return this._op(5, curve, startTime, duration);
  }
  cancelScheduledValues(cancelTime) { return this._op(6, 0, timeArg(cancelTime, 'cancelScheduledValues')); }
  cancelAndHoldAtTime(cancelTime) { return this._op(7, 0, timeArg(cancelTime, 'cancelAndHoldAtTime')); }
}
var countModes = ['max', 'clamped-max', 'explicit'], interpretations = ['speakers', 'discrete'];
class AudioNode extends EventTarget {
  constructor(key) { if (key !== audioKey) throw new TypeError('Illegal constructor'); super(); }
  _init(context, type, inputs, outputs, options, count, mode, arg, interpretation) {
    if (!(context instanceof BaseAudioContext)) throw new TypeError("Failed to construct '" + this.constructor.name + "': parameter 1 is not of type 'BaseAudioContext'.");
    this._ctx = context; this._inputs = inputs; this._outputs = outputs; this._targets = [];
    this._id = type === 0 ? 0 : audioNative.create(context._id, type, arg);
    this._count = count || 2; this._mode = mode || 'max'; this._interp = interpretation || 'speakers';
    options = options || {};
    if (options.channelCount !== undefined) this.channelCount = options.channelCount;
    if (options.channelCountMode !== undefined) this.channelCountMode = options.channelCountMode;
    if (options.channelInterpretation !== undefined) this.channelInterpretation = options.channelInterpretation;
  }
  _param(index, value, lo, hi, rate, fixed) {
    var p = new AudioParam(audioKey, this, index, value, lo, hi, rate || 'a-rate');
    if (fixed) p._fixedRate = true;
    return p;
  }
  get context() { return this._ctx; }
  get numberOfInputs() { return this._inputs; }
  get numberOfOutputs() { return this._outputs; }
  get channelCount() { return this._count; }
  set channelCount(v) {
    v = v >>> 0;
    if (v < 1 || v > 32) throw audioError('NotSupportedError', "Failed to set the 'channelCount' property on 'AudioNode': The channel count provided (" + v + ') is outside the range [1, 32].');
    if (this._countRule) this._countRule(v);
    this._count = v;
    audioNative.set(this._ctx._id, this._id, 'channelCount', v);
  }
  get channelCountMode() { return this._mode; }
  set channelCountMode(v) {
    v = String(v);
    if (countModes.indexOf(v) < 0) return;
    if (this._modeRule) this._modeRule(v);
    this._mode = v;
    audioNative.set(this._ctx._id, this._id, 'channelCountMode', countModes.indexOf(v));
  }
  get channelInterpretation() { return this._interp; }
  set channelInterpretation(v) {
    v = String(v);
    if (interpretations.indexOf(v) < 0) return;
    if (this._interpretationRule) this._interpretationRule(v);
    this._interp = v;
    audioNative.set(this._ctx._id, this._id, 'channelInterpretation', interpretations.indexOf(v));
  }
  // connect() and disconnect() (1.5.?): to a node's input or to a parameter; the node is given back for chaining
  connect(destination, output, input) {
    output = output === undefined ? 0 : output >>> 0;
    if (output >= this._outputs) throw audioError('IndexSizeError', "Failed to execute 'connect' on 'AudioNode': output index (" + output + ') exceeds number of outputs (' + this._outputs + ').');
    if (destination instanceof AudioParam) {
      if (destination._node._ctx !== this._ctx) throw audioError('InvalidAccessError', "Failed to execute 'connect' on 'AudioNode': cannot connect to an AudioParam belonging to a different audio context.");
      audioNative.connect(this._ctx._id, this._id, output, destination._node._id, 0, destination._index);
      this._connected(destination, output, 0);
      return undefined;
    }
    if (!(destination instanceof AudioNode)) throw new TypeError("Failed to execute 'connect' on 'AudioNode': Overload resolution failed.");
    if (destination._ctx !== this._ctx) throw audioError('InvalidAccessError', "Failed to execute 'connect' on 'AudioNode': cannot connect to an AudioNode belonging to a different audio context.");
    input = input === undefined ? 0 : input >>> 0;
    if (input >= destination._inputs) throw audioError('IndexSizeError', "Failed to execute 'connect' on 'AudioNode': input index (" + input + ') exceeds number of inputs (' + destination._inputs + ').');
    audioNative.connect(this._ctx._id, this._id, output, destination._id, input, -1);
    this._connected(destination, output, input);
    return destination;
  }
  _connected(d, o, i) { if (!this._targets.some(function (x) { return x.d === d && x.o === o && x.i === i; })) this._targets.push({ d: d, o: o, i: i }); }
  // disconnect() (1.5.?): all, an output's, a destination's, from an output, to an input; a destination that is not
  // connected that way is an InvalidAccessError
  disconnect(destination, output, input) {
    var self = this, outputs = this._outputs;
    function index(v, what, of) {
      v = v >>> 0;
      if (v >= of) throw audioError('IndexSizeError', "Failed to execute 'disconnect' on 'AudioNode': The " + what + ' index provided (' + v + ') is outside the range [0, ' + (of - 1) + '].');
      return v;
    }
    if (destination === undefined || typeof destination === 'number') {
      var o = destination === undefined ? -1 : index(destination, 'output', outputs);
      audioNative.disconnect(this._ctx._id, this._id, o, -1, -1, -2);
      this._targets = this._targets.filter(function (x) { return o >= 0 && x.o !== o; });
      return;
    }
    var isParam = destination instanceof AudioParam;
    if (!isParam && !(destination instanceof AudioNode)) throw new TypeError("Failed to execute 'disconnect' on 'AudioNode': Overload resolution failed.");
    var out = output === undefined ? -1 : index(output, 'output', outputs), inp = input === undefined || isParam ? -1 : index(input, 'input', destination._inputs);
    var fits = function (x) { return x.d === destination && (out < 0 || x.o === out) && (inp < 0 || x.i === inp); };
    if (!this._targets.some(fits)) throw audioError('InvalidAccessError', "Failed to execute 'disconnect' on 'AudioNode': the given destination is not connected.");
    this._targets = this._targets.filter(function (x) { return !fits(x); });
    if (isParam) audioNative.disconnect(this._ctx._id, this._id, out, destination._node._id, -1, destination._index);
    else audioNative.disconnect(this._ctx._id, this._id, out, destination._id, inp, -1);
  }
}
class AudioDestinationNode extends AudioNode {
  constructor(key, context, channels) {
    if (key !== audioKey) throw new TypeError('Illegal constructor');
    super(audioKey);
    this._init(context, 0, 1, 0, null, channels, 'explicit');
    this._maxChannels = channels;
  }
  get maxChannelCount() { return this._maxChannels; }
}
)JS"
R"JS(
class AudioScheduledSourceNode extends AudioNode {
  start(when) {
    if (this._started) throw audioError('InvalidStateError', "Failed to execute 'start' on '" + this.constructor.name + "': cannot call start more than once.");
    when = when === undefined ? 0 : timeArg(when, 'start');
    this._started = true;
    audioSources.set(this._ctx._id + ':' + this._id, this);
    audioNative.start(this._ctx._id, this._id, when);
  }
  stop(when) {
    if (!this._started) throw audioError('InvalidStateError', "Failed to execute 'stop' on '" + this.constructor.name + "': cannot call stop without calling start first.");
    audioNative.stop(this._ctx._id, this._id, when === undefined ? 0 : timeArg(when, 'stop'));
  }
}
eventHandler(AudioScheduledSourceNode.prototype, 'onended');
class GainNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    this._init(context, 1, 1, 1, options);
    this._gain = this._param(0, 1, -3.4028234663852886e38, 3.4028234663852886e38);
    if (options && options.gain !== undefined) this._gain.value = options.gain;
  }
  get gain() { return this._gain; }
}
var waveTypes = ['sine', 'square', 'sawtooth', 'triangle', 'custom'];
class OscillatorNode extends AudioScheduledSourceNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    this._init(context, 2, 0, 1, options);
    var nyquist = context.sampleRate / 2;
    this._frequency = this._param(0, 440, -nyquist, nyquist);
    this._detune = this._param(1, 0, -153600, 153600);
    this._type = 'sine';
    if (options.type === 'custom' && !options.periodicWave) throw audioError('InvalidStateError', "Failed to construct 'OscillatorNode': A PeriodicWave must be specified if the type is set to \"custom\"");
    if (options.periodicWave) this.setPeriodicWave(options.periodicWave);
    else if (options.type !== undefined) this.type = options.type;
    if (options.frequency !== undefined) this._frequency.value = options.frequency;
    if (options.detune !== undefined) this._detune.value = options.detune;
  }
  get frequency() { return this._frequency; }
  get detune() { return this._detune; }
  get type() { return this._type; }
  set type(v) {
    v = String(v);
    if (waveTypes.indexOf(v) < 0) return;
    if (v === 'custom') throw audioError('InvalidStateError', "Failed to set the 'type' property on 'OscillatorNode': 'type' cannot be set directly to 'custom'.  Use setPeriodicWave() to create a custom Oscillator type.");
    this._type = v;
    audioNative.set(this._ctx._id, this._id, 'wave', waveTypes.indexOf(v));
  }
  setPeriodicWave(wave) {
    if (!(wave instanceof PeriodicWave)) throw new TypeError("Failed to execute 'setPeriodicWave' on 'OscillatorNode': parameter 1 is not of type 'PeriodicWave'.");
    this._type = 'custom';
    audioNative.set(this._ctx._id, this._id, 'periodicWave', wave._real, wave._imag, wave._normalize);
  }
}
class PeriodicWave {
  constructor(context, options) {
    if (!(context instanceof BaseAudioContext)) throw new TypeError("Failed to construct 'PeriodicWave': parameter 1 is not of type 'BaseAudioContext'.");
    options = options || {};
    var real = options.real ? Float32Array.from(options.real) : null, imag = options.imag ? Float32Array.from(options.imag) : null;
    if (real && imag && real.length !== imag.length) throw audioError('IndexSizeError', "Failed to construct 'PeriodicWave': length of real array (" + real.length + ') and length of imaginary array (' + imag.length + ') must match.');
    var n = real ? real.length : imag ? imag.length : 2;
    if (n < 2) throw audioError('IndexSizeError', "Failed to construct 'PeriodicWave': length of the arrays must be at least 2.");
    this._real = real || new Float32Array(n);
    this._imag = imag || (function () { var x = new Float32Array(n); x[1] = 1; return x; })();
    this._normalize = !options.disableNormalization;
  }
}
class AudioBufferSourceNode extends AudioScheduledSourceNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    this._init(context, 3, 0, 1, options);
    this._playbackRate = this._param(0, 1, -3.4028234663852886e38, 3.4028234663852886e38, 'k-rate', true);
    this._detune = this._param(1, 0, -3.4028234663852886e38, 3.4028234663852886e38, 'k-rate', true);
    this._buffer = null; this._loop = false; this._loopStart = 0; this._loopEnd = 0;
    if (options.buffer !== undefined && options.buffer !== null) this.buffer = options.buffer;
    if (options.playbackRate !== undefined) this._playbackRate.value = options.playbackRate;
    if (options.detune !== undefined) this._detune.value = options.detune;
    if (options.loop !== undefined) this.loop = options.loop;
    if (options.loopStart !== undefined) this.loopStart = options.loopStart;
    if (options.loopEnd !== undefined) this.loopEnd = options.loopEnd;
  }
  get playbackRate() { return this._playbackRate; }
  get detune() { return this._detune; }
  get buffer() { return this._buffer; }
  set buffer(b) {
    if (b !== null && !(b instanceof AudioBuffer)) throw new TypeError("Failed to set the 'buffer' property on 'AudioBufferSourceNode': The provided value is not of type 'AudioBuffer'.");
    if (b && this._buffer) throw audioError('InvalidStateError', "Failed to set the 'buffer' property on 'AudioBufferSourceNode': Cannot set buffer to non-null after it has been already been set to a non-null buffer");
    this._buffer = b;
    if (this._started && b) this._acquire();
  }
  _acquire() {  // (its content taken as it is now: 1.4.?, acquire the content)
    var b = this._buffer;
    audioNative.set(this._ctx._id, this._id, 'buffer', b._channels.map(function (c) { return c.slice(); }), b.sampleRate);
  }
  get loop() { return this._loop; }
  set loop(v) { this._loop = !!v; audioNative.set(this._ctx._id, this._id, 'loop', this._loop); }
  get loopStart() { return this._loopStart; }
  set loopStart(v) { this._loopStart = finiteArg(v, 'loopStart'); audioNative.set(this._ctx._id, this._id, 'loopStart', this._loopStart); }
  get loopEnd() { return this._loopEnd; }
  set loopEnd(v) { this._loopEnd = finiteArg(v, 'loopEnd'); audioNative.set(this._ctx._id, this._id, 'loopEnd', this._loopEnd); }
  start(when, offset, duration) {
    if (this._started) throw audioError('InvalidStateError', "Failed to execute 'start' on 'AudioBufferSourceNode': cannot call start more than once.");
    when = when === undefined ? 0 : timeArg(when, 'start');
    if (offset !== undefined) offset = timeArg(offset, 'start');
    if (duration !== undefined) duration = timeArg(duration, 'start');
    this._started = true;
    if (this._buffer) this._acquire();
    audioSources.set(this._ctx._id + ':' + this._id, this);
    audioNative.start(this._ctx._id, this._id, when, offset, duration);
  }
}
class ConstantSourceNode extends AudioScheduledSourceNode {
  constructor(context, options) {
    super(audioKey);
    this._init(context, 4, 0, 1, options);
    this._offset = this._param(0, 1, -3.4028234663852886e38, 3.4028234663852886e38);
    if (options && options.offset !== undefined) this._offset.value = options.offset;
  }
  get offset() { return this._offset; }
}
)JS"
R"JS(
// AudioBuffer (1.4): sample frames in channels of 32-bit floats
function bufferShape(what, channels, length, sampleRate) {
  if (channels < 1 || channels > 32) throw audioError('NotSupportedError', "Failed to " + what + ": The number of channels provided (" + channels + ') is outside the range [1, 32].');
  if (length < 1) throw audioError('NotSupportedError', "Failed to " + what + ": The number of frames provided (" + length + ') is less than or equal to the minimum bound (0).');
  if (!(sampleRate >= 3000 && sampleRate <= 768000)) throw audioError('NotSupportedError', "Failed to " + what + ": The sample rate provided (" + sampleRate + ') is outside the range [3000, 768000].');
}
class AudioBuffer {
  constructor(options) {
    if (!options || options.length === undefined || options.sampleRate === undefined) throw new TypeError("Failed to construct 'AudioBuffer': Failed to read the 'length' property from 'AudioBufferOptions': Required member is undefined.");
    var channels = options.numberOfChannels === undefined ? 1 : options.numberOfChannels >>> 0, length = options.length >>> 0, rate = Number(options.sampleRate);
    bufferShape("construct 'AudioBuffer'", channels, length, rate);
    this._rate = rate; this._length = length; this._channels = [];
    for (var i = 0; i < channels; i++) this._channels.push(new Float32Array(length));
  }
  get sampleRate() { return this._rate; }
  get length() { return this._length; }
  get duration() { return this._length / this._rate; }
  get numberOfChannels() { return this._channels.length; }
  getChannelData(channel) {
    channel = channel >>> 0;
    if (channel >= this._channels.length) throw audioError('IndexSizeError', "Failed to execute 'getChannelData' on 'AudioBuffer': channel index (" + channel + ') exceeds number of channels (' + this._channels.length + ')');
    return this._channels[channel];
  }
  copyFromChannel(destination, channel, start) {
    var data = this.getChannelData(channel), from = start === undefined ? 0 : start >>> 0;
    if (from < data.length) destination.set(data.subarray(from, from + destination.length));
  }
  copyToChannel(source, channel, start) {
    var data = this.getChannelData(channel), at = start === undefined ? 0 : start >>> 0;
    if (at < data.length) data.set(source.subarray(0, data.length - at), at);
  }
}
class BaseAudioContext extends EventTarget {
  constructor(key) { if (key !== audioKey) throw new TypeError('Illegal constructor'); super(); }
  _setup(sampleRate, channels) {
    this._id = audioNative.context(sampleRate, channels);
    this._rate = sampleRate;
    this._state = 'suspended';
    this._destination = new AudioDestinationNode(audioKey, this, channels);
  }
  _setState(state) {
    if (this._state === state) return;
    this._state = state;
    browserDispatch(this, new Event('statechange'));
  }
  _reportEnded() {  // (the ended events of the sources that ended, in order)
    var ctx = this;
    Array.prototype.forEach.call(audioNative.ended(this._id), function (id) {
      var key = ctx._id + ':' + id, node = audioSources.get(key);
      audioSources.delete(key);
      if (node) browserDispatch(node, new Event('ended'));
    });
  }
  get sampleRate() { return this._rate; }
  get currentTime() { return audioNative.time(this._id); }
  get destination() { return this._destination; }
  get state() { return this._state; }
  createGain() { return new GainNode(this); }
  createOscillator() { return new OscillatorNode(this); }
  createBufferSource() { return new AudioBufferSourceNode(this); }
  createConstantSource() { return new ConstantSourceNode(this); }
  createBuffer(numberOfChannels, length, sampleRate) {
    bufferShape("execute 'createBuffer' on 'BaseAudioContext'", numberOfChannels >>> 0, length >>> 0, Number(sampleRate));
    return new AudioBuffer({ numberOfChannels: numberOfChannels, length: length, sampleRate: sampleRate });
  }
  createPeriodicWave(real, imag, constraints) {
    return new PeriodicWave(this, { real: real, imag: imag, disableNormalization: !!(constraints && constraints.disableNormalization) });
  }
}
eventHandler(BaseAudioContext.prototype, 'onstatechange');
// OfflineAudioContext (1.3): renders its graph as fast as it can, once, into an AudioBuffer
class OfflineAudioCompletionEvent extends Event {
  constructor(type, init) {
    super(type, init);
    if (!init || !(init.renderedBuffer instanceof AudioBuffer)) throw new TypeError("Failed to construct 'OfflineAudioCompletionEvent': Failed to read the 'renderedBuffer' property from 'OfflineAudioCompletionEventInit': Required member is undefined.");
    this._buffer = init.renderedBuffer;
  }
  get renderedBuffer() { return this._buffer; }
}
class OfflineAudioContext extends BaseAudioContext {
  constructor(numberOfChannels, length, sampleRate) {
    super(audioKey);
    var o = typeof numberOfChannels === 'object' && numberOfChannels !== null ? numberOfChannels : { numberOfChannels: numberOfChannels, length: length, sampleRate: sampleRate };
    if (arguments.length === 0 || (arguments.length > 1 && arguments.length < 3)) throw new TypeError("Failed to construct 'OfflineAudioContext': 3 arguments required, but only " + arguments.length + ' present.');
    var channels = o.numberOfChannels === undefined ? 1 : o.numberOfChannels >>> 0;
    bufferShape("construct 'OfflineAudioContext'", channels, o.length >>> 0, Number(o.sampleRate));
    this._length = o.length >>> 0;
    this._setup(Number(o.sampleRate), channels);
    this._rendering = null;
  }
  get length() { return this._length; }
  startRendering() {
    if (this._rendering) return Promise.reject(audioError('InvalidStateError', "Failed to execute 'startRendering' on 'OfflineAudioContext': cannot call startRendering more than once"));
    var ctx = this;
    this._rendering = new Promise(function (resolve) {
      setTimeout(function () {
        ctx._setState('running');
        var data = audioNative.render(ctx._id, ctx._length);
        var buffer = new AudioBuffer({ numberOfChannels: data.length, length: ctx._length, sampleRate: ctx._rate });
        Array.prototype.forEach.call(data, function (d, i) { buffer._channels[i].set(d); });
        ctx._reportEnded();
        resolve(buffer);  // (then, in tasks of their own, the complete event and the close: 1.3.3)
        setTimeout(function () {
          browserDispatch(ctx, new OfflineAudioCompletionEvent('complete', { renderedBuffer: buffer }));
          setTimeout(function () { ctx._setState('closed'); }, 0);
        }, 0);
      }, 0);
    });
    return this._rendering;
  }
}
eventHandler(OfflineAudioContext.prototype, 'oncomplete');
// decodeAudioData (1.1.?): the file's audio in a buffer at the context's rate, in a task of its own; the ArrayBuffer
// is detached; EncodingError when there is none
BaseAudioContext.prototype.decodeAudioData = function decodeAudioData(audioData, successCallback, errorCallback) {
  if (!(audioData instanceof ArrayBuffer)) return Promise.reject(new TypeError("Failed to execute 'decodeAudioData' on 'BaseAudioContext': parameter 1 is not of type 'ArrayBuffer'."));
  if (audioData.detached) return Promise.reject(audioError('DataCloneError', "Failed to execute 'decodeAudioData' on 'BaseAudioContext': Cannot decode detached ArrayBuffer"));
  var bytes = new Uint8Array(audioData.slice(0)), ctx = this;
  audioData.transfer();  // (detached)
  return new Promise(function (resolve, reject) {
    setTimeout(function () {
      var data = audioNative.decode(bytes, ctx.sampleRate);
      if (!data || !data.length || !data[0].length) {
        var e = audioError('EncodingError', 'Unable to decode audio data');
        if (typeof errorCallback === 'function') errorCallback(e);
        reject(e);
        return;
      }
      var buffer = new AudioBuffer({ numberOfChannels: data.length, length: data[0].length, sampleRate: ctx.sampleRate });
      Array.prototype.forEach.call(data, function (d, i) { buffer._channels[i].set(d); });
      if (typeof successCallback === 'function') successCallback(buffer);
      resolve(buffer);
    }, 0);
  });
};
)JS"
R"JS(
// The other nodes (1.13 to 1.31): filters, delay, stereo panner, analyser, compressor, wave shaper, splitter, merger
var BIG = 3.4028234663852886e38, filterTypes = ['lowpass', 'highpass', 'bandpass', 'lowshelf', 'highshelf', 'peaking', 'notch', 'allpass'];
function floatArrays(what, list) {
  list.forEach(function (a) { if (!(a instanceof Float32Array)) throw new TypeError("Failed to execute 'getFrequencyResponse' on '" + what + "': parameter is not of type 'Float32Array'."); });
  if (list[1].length !== list[0].length || list[2].length !== list[0].length)
    throw audioError('InvalidAccessError', "Failed to execute 'getFrequencyResponse' on '" + what + "': the arrays must have the same length.");
}
function setOptions(node, options, names) { names.forEach(function (n) { if (options[n] !== undefined) node['_' + n].value = options[n]; }); }
class BiquadFilterNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    this._init(context, 5, 1, 1, options);
    this._frequency = this._param(0, 350, 0, context.sampleRate / 2);
    this._detune = this._param(1, 0, -153600, 153600);
    this._Q = this._param(2, 1, -BIG, BIG);
    this._gain = this._param(3, 0, -BIG, 1541.273681640625);
    this._type = 'lowpass';
    if (options.type !== undefined) this.type = options.type;
    setOptions(this, options, ['frequency', 'detune', 'Q', 'gain']);
  }
  get type() { return this._type; }
  set type(v) { v = String(v); if (filterTypes.indexOf(v) < 0) return; this._type = v; audioNative.set(this._ctx._id, this._id, 'filterType', filterTypes.indexOf(v)); }
  get frequency() { return this._frequency; }
  get detune() { return this._detune; }
  get Q() { return this._Q; }
  get gain() { return this._gain; }
  getFrequencyResponse(frequencyHz, magResponse, phaseResponse) {
    floatArrays('BiquadFilterNode', [frequencyHz, magResponse, phaseResponse]);
    audioNative.response(this._ctx._id, this._id, frequencyHz, magResponse, phaseResponse);
  }
}
class IIRFilterNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    if (!options || options.feedforward === undefined || options.feedback === undefined) throw new TypeError("Failed to construct 'IIRFilterNode': Failed to read the 'feedforward' property from 'IIRFilterOptions': Required member is undefined.");
    var ff = Float64Array.from(options.feedforward), fb = Float64Array.from(options.feedback);
    if (ff.length < 1 || ff.length > 20) throw audioError('NotSupportedError', "Failed to construct 'IIRFilterNode': The feedforward array length provided (" + ff.length + ') is outside the range [1, 20].');
    if (fb.length < 1 || fb.length > 20) throw audioError('NotSupportedError', "Failed to construct 'IIRFilterNode': The feedback array length provided (" + fb.length + ') is outside the range [1, 20].');
    if (ff.every(function (x) { return x === 0; })) throw audioError('InvalidStateError', "Failed to construct 'IIRFilterNode': At least one feedforward coefficient must be non-zero.");
    if (fb[0] === 0) throw audioError('InvalidStateError', "Failed to construct 'IIRFilterNode': First feedback coefficient cannot be zero.");
    this._init(context, 13, 1, 1, options);
    audioNative.set(this._ctx._id, this._id, 'iir', ff, fb);
  }
  getFrequencyResponse(frequencyHz, magResponse, phaseResponse) {
    floatArrays('IIRFilterNode', [frequencyHz, magResponse, phaseResponse]);
    audioNative.response(this._ctx._id, this._id, frequencyHz, magResponse, phaseResponse);
  }
}
class DelayNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    var most = options.maxDelayTime === undefined ? 1 : Number(options.maxDelayTime);
    if (!(most > 0 && most < 180)) throw audioError('NotSupportedError', "Failed to construct 'DelayNode': The max delay time provided (" + most + ') is outside the range (0, 180).');
    this._init(context, 6, 1, 1, options, 2, 'max', most);
    this._delayTime = this._param(0, 0, 0, most);
    setOptions(this, options, ['delayTime']);
  }
  get delayTime() { return this._delayTime; }
}
function atMostStereo(name) {  // (a node of two channels at most, whose count is never "max": 1.25, 1.21)
  return {
    count: function (v) { if (v > 2) throw audioError('NotSupportedError', "Failed to set the 'channelCount' property on '" + name + "': The channel count provided (" + v + ') is greater than 2.'); },
    mode: function (v) { if (v === 'max') throw audioError('NotSupportedError', "Failed to set the 'channelCountMode' property on '" + name + "': 'max' is not allowed."); }
  };
}
class StereoPannerNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    var rule = atMostStereo('StereoPannerNode');
    this._countRule = rule.count; this._modeRule = rule.mode;
    this._init(context, 7, 1, 1, options, 2, 'clamped-max');
    this._pan = this._param(0, 0, -1, 1);
    setOptions(this, options, ['pan']);
  }
  get pan() { return this._pan; }
}
)JS"
R"JS(
class AnalyserNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    this._init(context, 8, 1, 1, options);
    this._fft = 2048; this._min = -100; this._max = -30; this._smoothing = 0.8;
    if (options.fftSize !== undefined) this.fftSize = options.fftSize;
    if (options.minDecibels !== undefined || options.maxDecibels !== undefined) this._range(options.minDecibels === undefined ? -100 : options.minDecibels, options.maxDecibels === undefined ? -30 : options.maxDecibels, 'construct');
    if (options.smoothingTimeConstant !== undefined) this.smoothingTimeConstant = options.smoothingTimeConstant;
  }
  _range(min, max, how) {
    min = Number(min); max = Number(max);
    if (!(min < max)) throw audioError('IndexSizeError', "Failed to " + how + " 'AnalyserNode': The minDecibels (" + min + ') must be less than the maxDecibels (' + max + ').');
    this._min = min; this._max = max;
  }
  get fftSize() { return this._fft; }
  set fftSize(v) {
    v = v >>> 0;
    if (v < 32 || v > 32768 || (v & (v - 1))) throw audioError('IndexSizeError', "Failed to set the 'fftSize' property on 'AnalyserNode': The value provided (" + v + ') is not a power of two in the range [32, 32768].');
    this._fft = v;
  }
  get frequencyBinCount() { return this._fft / 2; }
  get minDecibels() { return this._min; }
  set minDecibels(v) { this._range(v, this._max, "set the 'minDecibels' property on"); }
  get maxDecibels() { return this._max; }
  set maxDecibels(v) { this._range(this._min, v, "set the 'maxDecibels' property on"); }
  get smoothingTimeConstant() { return this._smoothing; }
  set smoothingTimeConstant(v) {
    v = Number(v);
    if (!(v >= 0 && v <= 1)) throw audioError('IndexSizeError', "Failed to set the 'smoothingTimeConstant' property on 'AnalyserNode': The smoothing value provided (" + v + ') is outside the range [0, 1].');
    this._smoothing = v;
  }
  _data(kind, array, type, what) {
    if (!(array instanceof type)) throw new TypeError("Failed to execute '" + what + "' on 'AnalyserNode': parameter 1 is not of type '" + type.name + "'.");
    audioNative.analyse(this._ctx._id, this._id, kind, array, this._fft, this._smoothing, this._min, this._max);
  }
  getFloatTimeDomainData(array) { this._data(0, array, Float32Array, 'getFloatTimeDomainData'); }
  getByteTimeDomainData(array) { this._data(1, array, Uint8Array, 'getByteTimeDomainData'); }
  getFloatFrequencyData(array) { this._data(2, array, Float32Array, 'getFloatFrequencyData'); }
  getByteFrequencyData(array) { this._data(3, array, Uint8Array, 'getByteFrequencyData'); }
}
class DynamicsCompressorNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    var rule = atMostStereo('DynamicsCompressorNode');
    this._countRule = rule.count; this._modeRule = rule.mode;
    this._init(context, 9, 1, 1, options, 2, 'clamped-max');
    this._threshold = this._param(0, -24, -100, 0, 'k-rate', true);
    this._knee = this._param(1, 30, 0, 40, 'k-rate', true);
    this._ratio = this._param(2, 12, 1, 20, 'k-rate', true);
    this._attack = this._param(3, 0.003, 0, 1, 'k-rate', true);
    this._release = this._param(4, 0.25, 0, 1, 'k-rate', true);
    setOptions(this, options, ['threshold', 'knee', 'ratio', 'attack', 'release']);
  }
  get threshold() { return this._threshold; }
  get knee() { return this._knee; }
  get ratio() { return this._ratio; }
  get attack() { return this._attack; }
  get release() { return this._release; }
  get reduction() { return audioNative.reduction(this._ctx._id, this._id); }
}
var oversamples = ['none', '2x', '4x'];
class WaveShaperNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    this._init(context, 10, 1, 1, options);
    this._curve = null; this._oversample = 'none';
    if (options.curve !== undefined && options.curve !== null) this.curve = Float32Array.from(options.curve);
    if (options.oversample !== undefined) this.oversample = options.oversample;
  }
  get curve() { return this._curve; }
  set curve(v) {
    if (v !== null && !(v instanceof Float32Array)) throw new TypeError("Failed to set the 'curve' property on 'WaveShaperNode': The provided value is not of type 'Float32Array'.");
    if (v && v.length < 2) throw audioError('InvalidStateError', "Failed to set the 'curve' property on 'WaveShaperNode': The curve length provided (" + v.length + ') is less than the minimum bound (2).');
    if (v && this._curve) throw audioError('InvalidStateError', "Failed to set the 'curve' property on 'WaveShaperNode': Cannot set the curve more than once.");
    this._curve = v ? v.slice() : null;
    audioNative.set(this._ctx._id, this._id, 'curve', this._curve);
  }
  get oversample() { return this._oversample; }
  set oversample(v) { v = String(v); if (oversamples.indexOf(v) >= 0) this._oversample = v; }
}
function fixed(name, what, value) {  // (a channel setting a node keeps: 1.14, 1.15)
  return function (v) { if (v !== value) throw audioError('InvalidStateError', "Failed to set the '" + what + "' property on '" + name + "': It cannot be changed from " + value + '.'); };
}
class ChannelSplitterNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    var n = options.numberOfOutputs === undefined ? 6 : options.numberOfOutputs >>> 0;
    if (n < 1 || n > 32) throw audioError('IndexSizeError', "Failed to construct 'ChannelSplitterNode': The number of outputs provided (" + n + ') is outside the range [1, 32].');
    this._init(context, 11, 1, n, null, n, 'explicit', n, 'discrete');
    this._countRule = fixed('ChannelSplitterNode', 'channelCount', n);
    this._modeRule = fixed('ChannelSplitterNode', 'channelCountMode', 'explicit');
    this._interpretationRule = fixed('ChannelSplitterNode', 'channelInterpretation', 'discrete');
  }
}
class ChannelMergerNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    var n = options.numberOfInputs === undefined ? 6 : options.numberOfInputs >>> 0;
    if (n < 1 || n > 32) throw audioError('IndexSizeError', "Failed to construct 'ChannelMergerNode': The number of inputs provided (" + n + ') is outside the range [1, 32].');
    this._init(context, 12, n, 1, null, 1, 'explicit', n);
    this._countRule = fixed('ChannelMergerNode', 'channelCount', 1);
    this._modeRule = fixed('ChannelMergerNode', 'channelCountMode', 'explicit');
  }
}
Object.assign(BaseAudioContext.prototype, {
  createBiquadFilter: function createBiquadFilter() { return new BiquadFilterNode(this); },
  createIIRFilter: function createIIRFilter(feedforward, feedback) { return new IIRFilterNode(this, { feedforward: feedforward, feedback: feedback }); },
  createDelay: function createDelay(maxDelayTime) { return new DelayNode(this, { maxDelayTime: maxDelayTime === undefined ? 1 : maxDelayTime }); },
  createStereoPanner: function createStereoPanner() { return new StereoPannerNode(this); },
  createAnalyser: function createAnalyser() { return new AnalyserNode(this); },
  createDynamicsCompressor: function createDynamicsCompressor() { return new DynamicsCompressorNode(this); },
  createWaveShaper: function createWaveShaper() { return new WaveShaperNode(this); },
  createChannelSplitter: function createChannelSplitter(n) { return new ChannelSplitterNode(this, { numberOfOutputs: n === undefined ? 6 : n }); },
  createChannelMerger: function createChannelMerger(n) { return new ChannelMergerNode(this, { numberOfInputs: n === undefined ? 6 : n }); }
});
[BiquadFilterNode, IIRFilterNode, DelayNode, StereoPannerNode, AnalyserNode, DynamicsCompressorNode, WaveShaperNode, ChannelSplitterNode,
 ChannelMergerNode].forEach(function (c) {
  Object.defineProperty(c.prototype, Symbol.toStringTag, { value: c.name, configurable: true });
  Object.defineProperty(G, c.name, { value: c, writable: true, configurable: true });
});
// PannerNode and AudioListener (1.27, 1.?, 6): a source placed in space round the listener; "HRTF" pans as
// "equalpower" here (no head-related impulse responses are kept)
class AudioListener {
  constructor(key, context) {
    if (key !== audioKey) throw new TypeError('Illegal constructor');
    var self = { _ctx: context, _id: -1 }, names = ['positionX', 'positionY', 'positionZ', 'forwardX', 'forwardY', 'forwardZ', 'upX', 'upY', 'upZ'];
    var defaults = [0, 0, 0, 0, 0, -1, 0, 1, 0], listener = this;
    names.forEach(function (n, i) { listener['_' + n] = new AudioParam(audioKey, self, i, defaults[i], -BIG, BIG, 'a-rate'); });
  }
  setPosition(x, y, z) { this._positionX.value = x; this._positionY.value = y; this._positionZ.value = z; }
  setOrientation(x, y, z, ux, uy, uz) { this._forwardX.value = x; this._forwardY.value = y; this._forwardZ.value = z; this._upX.value = ux; this._upY.value = uy; this._upZ.value = uz; }
}
['positionX', 'positionY', 'positionZ', 'forwardX', 'forwardY', 'forwardZ', 'upX', 'upY', 'upZ'].forEach(function (n) {
  Object.defineProperty(AudioListener.prototype, n, { get: function () { return this['_' + n]; }, enumerable: true, configurable: true });
});
Object.defineProperty(BaseAudioContext.prototype, 'listener', { get: function () {
  if (!this._listener) this._listener = new AudioListener(audioKey, this);
  return this._listener;
}, enumerable: true, configurable: true });
var distanceModels = ['linear', 'inverse', 'exponential'], panningModels = ['equalpower', 'HRTF'];
class PannerNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    var rule = atMostStereo('PannerNode');
    this._countRule = rule.count; this._modeRule = rule.mode;
    this._init(context, 14, 1, 1, options, 2, 'clamped-max');
    var node = this;
    ['positionX', 'positionY', 'positionZ', 'orientationX', 'orientationY', 'orientationZ'].forEach(function (n, i) {
      node['_' + n] = node._param(i, i === 3 ? 1 : 0, -BIG, BIG);
    });
    this._distanceModel = 'inverse'; this._panningModel = 'equalpower';
    this._refDistance = 1; this._maxDistance = 10000; this._rolloffFactor = 1;
    this._coneInnerAngle = 360; this._coneOuterAngle = 360; this._coneOuterGain = 0;
    ['panningModel', 'distanceModel', 'refDistance', 'maxDistance', 'rolloffFactor', 'coneInnerAngle', 'coneOuterAngle', 'coneOuterGain'].forEach(function (n) {
      if (options[n] !== undefined) node[n] = options[n];
    });
    setOptions(this, options, ['positionX', 'positionY', 'positionZ', 'orientationX', 'orientationY', 'orientationZ']);
  }
  _set(name, v) { this['_' + name] = v; audioNative.set(this._ctx._id, this._id, name, v); }
  get panningModel() { return this._panningModel; }
  set panningModel(v) { v = String(v); if (panningModels.indexOf(v) >= 0) this._panningModel = v; }
  get distanceModel() { return this._distanceModel; }
  set distanceModel(v) { v = String(v); if (distanceModels.indexOf(v) < 0) return; this._distanceModel = v; audioNative.set(this._ctx._id, this._id, 'distanceModel', distanceModels.indexOf(v)); }
  get refDistance() { return this._refDistance; }
  set refDistance(v) {
    v = finiteArg(v, 'refDistance');
    if (v < 0) throw new RangeError("Failed to set the 'refDistance' property on 'PannerNode': The refDistance provided (" + v + ') is less than the minimum bound (0).');
    this._set('refDistance', v);
  }
  get maxDistance() { return this._maxDistance; }
  set maxDistance(v) {
    v = finiteArg(v, 'maxDistance');
    if (v <= 0) throw new RangeError("Failed to set the 'maxDistance' property on 'PannerNode': The maxDistance provided (" + v + ') is less than or equal to the minimum bound (0).');
    this._set('maxDistance', v);
  }
  get rolloffFactor() { return this._rolloffFactor; }
  set rolloffFactor(v) {
    v = finiteArg(v, 'rolloffFactor');
    if (v < 0) throw new RangeError("Failed to set the 'rolloffFactor' property on 'PannerNode': The rolloffFactor provided (" + v + ') is less than the minimum bound (0).');
    this._set('rolloffFactor', v);
  }
  get coneInnerAngle() { return this._coneInnerAngle; }
  set coneInnerAngle(v) { this._set('coneInnerAngle', finiteArg(v, 'coneInnerAngle')); }
  get coneOuterAngle() { return this._coneOuterAngle; }
  set coneOuterAngle(v) { this._set('coneOuterAngle', finiteArg(v, 'coneOuterAngle')); }
  get coneOuterGain() { return this._coneOuterGain; }
  set coneOuterGain(v) {
    v = finiteArg(v, 'coneOuterGain');
    if (v < 0 || v > 1) throw audioError('InvalidStateError', "Failed to set the 'coneOuterGain' property on 'PannerNode': The coneOuterGain provided (" + v + ') is outside the range [0, 1].');
    this._set('coneOuterGain', v);
  }
  setPosition(x, y, z) { this._positionX.value = x; this._positionY.value = y; this._positionZ.value = z; }
  setOrientation(x, y, z) { this._orientationX.value = x; this._orientationY.value = y; this._orientationZ.value = z; }
}
['positionX', 'positionY', 'positionZ', 'orientationX', 'orientationY', 'orientationZ'].forEach(function (n) {
  Object.defineProperty(PannerNode.prototype, n, { get: function () { return this['_' + n]; }, enumerable: true, configurable: true });
});
BaseAudioContext.prototype.createPanner = function createPanner() { return new PannerNode(this); };
// ConvolverNode (1.17): the input convolved with an impulse response of 1, 2 or 4 channels at the context's rate
class ConvolverNode extends AudioNode {
  constructor(context, options) {
    super(audioKey);
    options = options || {};
    var rule = atMostStereo('ConvolverNode');
    this._countRule = rule.count; this._modeRule = rule.mode;
    this._init(context, 16, 1, 1, options, 2, 'clamped-max');
    this._buffer = null;
    this._normalize = !options.disableNormalization;
    if (options.buffer !== undefined && options.buffer !== null) this.buffer = options.buffer;
  }
  get normalize() { return this._normalize; }
  set normalize(v) { this._normalize = !!v; }
  get buffer() { return this._buffer; }
  set buffer(b) {
    if (b !== null && !(b instanceof AudioBuffer)) throw new TypeError("Failed to set the 'buffer' property on 'ConvolverNode': The provided value is not of type 'AudioBuffer'.");
    if (b && [1, 2, 4].indexOf(b.numberOfChannels) < 0) throw audioError('NotSupportedError', "Failed to set the 'buffer' property on 'ConvolverNode': The buffer must have 1, 2, or 4 channels, not " + b.numberOfChannels);
    if (b && b.sampleRate !== this._ctx.sampleRate) throw audioError('NotSupportedError', "Failed to set the 'buffer' property on 'ConvolverNode': The buffer sample rate " + b.sampleRate + ' does not match the context rate of ' + this._ctx.sampleRate + ' Hz.');
    this._buffer = b;
    audioNative.set(this._ctx._id, this._id, 'convolver', b ? b._channels.map(function (c) { return c.slice(); }) : null, b ? b.sampleRate : 0, this._normalize);
  }
}
BaseAudioContext.prototype.createConvolver = function createConvolver() { return new ConvolverNode(this); };
Object.defineProperty(ConvolverNode.prototype, Symbol.toStringTag, { value: 'ConvolverNode', configurable: true });
Object.defineProperty(G, 'ConvolverNode', { value: ConvolverNode, writable: true, configurable: true });

[AudioListener, PannerNode].forEach(function (c) {
  Object.defineProperty(c.prototype, Symbol.toStringTag, { value: c.name, configurable: true });
  Object.defineProperty(G, c.name, { value: c, writable: true, configurable: true });
});
)JS"
R"JS(
// AudioContext (1.2): rendered in real time to the output (at the device's rate unless it is given one, resampled);
// it is allowed to start at once (nothing records a user's activation here), and so is running from its first task
var audioContexts = new Map();
audioNative.hooks(function (id) { var c = audioContexts.get(id); if (c) c._reportEnded(); });
var latencyHints = ['interactive', 'balanced', 'playback'];
class AudioContext extends BaseAudioContext {
  constructor(options) {
    super(audioKey);
    options = options || {};
    var device = audioNative.device(), rate = options.sampleRate === undefined ? device[0] : Number(options.sampleRate);
    if (!(rate >= 3000 && rate <= 768000)) throw audioError('NotSupportedError', "Failed to construct 'AudioContext': The hardware sample rate provided (" + rate + ') is outside the range [3000, 768000].');
    var hint = options.latencyHint === undefined ? 'interactive' : options.latencyHint;
    if (typeof hint !== 'number' && latencyHints.indexOf(String(hint)) < 0) throw new TypeError("Failed to construct 'AudioContext': Failed to read the 'latencyHint' property from 'AudioContextOptions': The provided value '" + hint + "' is not a valid enum value of type AudioContextLatencyCategory.");
    this._setup(rate, 2);
    this._destination._maxChannels = device[1];
    audioContexts.set(this._id, this);
    audioNative.realtime(this._id);
    this._resume(null);
  }
  _resume(done) {
    var ctx = this;
    audioNative.run(this._id, true);
    setTimeout(function () { if (ctx._state !== 'closed') ctx._setState('running'); if (done) done(); }, 0);
  }
  get baseLatency() { return 128 / this._rate; }
  get outputLatency() { return 0.02; }
  getOutputTimestamp() { return { contextTime: this.currentTime, performanceTime: performance.now() }; }
  resume() {
    if (this._state === 'closed') return Promise.reject(audioError('InvalidStateError', "Failed to execute 'resume' on 'AudioContext': Cannot resume a closed AudioContext."));
    var ctx = this;
    return new Promise(function (resolve) { ctx._resume(resolve); });
  }
  suspend() {
    if (this._state === 'closed') return Promise.reject(audioError('InvalidStateError', "Failed to execute 'suspend' on 'AudioContext': Cannot suspend a closed AudioContext."));
    audioNative.run(this._id, false);
    var ctx = this;
    return new Promise(function (resolve) { setTimeout(function () { ctx._setState('suspended'); resolve(); }, 0); });
  }
  close() {
    if (this._state === 'closed') return Promise.reject(audioError('InvalidStateError', "Failed to execute 'close' on 'AudioContext': Cannot close a closed AudioContext."));
    var ctx = this, at = this.currentTime;
    this._closedAt = at;
    audioNative.close(this._id);
    audioContexts.delete(this._id);
    return new Promise(function (resolve) { setTimeout(function () { ctx._setState('closed'); resolve(); }, 0); });
  }
  get currentTime() { return this._closedAt !== undefined ? this._closedAt : super.currentTime; }
}
Object.defineProperty(AudioContext.prototype, Symbol.toStringTag, { value: 'AudioContext', configurable: true });
Object.defineProperty(G, 'AudioContext', { value: AudioContext, writable: true, configurable: true });

[AudioParam, AudioNode, AudioDestinationNode, AudioScheduledSourceNode, GainNode, OscillatorNode, PeriodicWave, AudioBufferSourceNode,
 ConstantSourceNode, AudioBuffer, BaseAudioContext, OfflineAudioContext, OfflineAudioCompletionEvent].forEach(function (c) {
  Object.defineProperty(c.prototype, Symbol.toStringTag, { value: c.name, configurable: true });
  Object.defineProperty(G, c.name, { value: c, writable: true, configurable: true });
});
)JS"
R"JS(
// -- MediaSource and SourceBuffer (Media Source Extensions). The bytes are parsed and buffered natively (mse.cpp) and
// played as a media source of the element's player; readyState, updating and the events are kept here.
function mseTask(fn) { setTimeout(fn, 0); }
function mseFire(target, type) { mseTask(function () { browserDispatch(target, new Event(type)); }); }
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
    mseTask(function () { if (run === sb._run) browserDispatch(sb, new Event('updatestart')); });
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
        browserDispatch(sb, new Event('error'));
        browserDispatch(sb, new Event('updateend'));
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
// (an opaque origin's URLs are blob:null/..., the implementation-defined part)
Object.assign(URL, {
  createObjectURL(obj) {
    var fail = "Failed to execute 'createObjectURL' on 'URL': ";
    argsNeeded(arguments, 1, fail);
    if (!blobState.has(obj) && !(obj instanceof MediaSource)) throw new TypeError(fail + 'Overload resolution failed.');
    var u = 'blob:' + documentOrigin + '/' + crypto.randomUUID();
    objectURLs.set(u, obj);
    return u;
  },
  revokeObjectURL(url) {  // (a URL that is not a blob: URL of this store is let be)
    argsNeeded(arguments, 1, "Failed to execute 'revokeObjectURL' on 'URL': ");
    var parts = parseUrl(domString(url));
    if (parts && parts[1] === 'blob:') objectURLs.delete(parts[0]);
  }
});
// (a navigation to a blob: URL: the Blob's bytes and type, for the document made of them)
G.__blobHook(function (u) { var b = objectURLs.get(String(u).replace(/#.*$/, '')); return blobState.has(b) ? [blobBytes(b), blobOf(b).type] : null; });
delete G.__blobHook;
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
// ---- forms (HTML 4.10): what the native side leaves to this one
var F = HTMLFormElement.prototype;
function domError(name, message) { return new DOMException(message, name); }
function closestIn(el, name) { for (var p = el.parentNode; p && p.nodeType === 1; p = p.parentNode) if (p.localName === name) return p; return null; }
prop(HTMLFormElement, 'length', function () { return this.elements.length; });
prop(HTMLSelectElement, 'type', function () { return this.multiple ? 'select-multiple' : 'select-one'; });
prop(HTMLTextAreaElement, 'type', function () { return 'textarea'; });
prop(HTMLFieldSetElement, 'type', function () { return 'fieldset'; });
prop(HTMLOutputElement, 'type', function () { return 'output'; });
prop(HTMLTextAreaElement, 'textLength', function () { return this.value.length; });
prop(HTMLTextAreaElement, 'defaultValue', function () { return this.textContent; }, function (v) { this.textContent = v; });
prop(HTMLFieldSetElement, 'form', Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'form').get);
prop(HTMLLegendElement, 'form', function () { var f = this.parentNode; return f && f.localName === 'fieldset' ? f.form : null; });
// label.control (4.10.4): the element its for attribute names if that is labelable, else its first labelable descendant
function labelable(e) {
  var n = e.localName;
  return e.namespaceURI === 'http://www.w3.org/1999/xhtml' && (n === 'button' || n === 'meter' || n === 'output' || n === 'progress' || n === 'select' || n === 'textarea' || (n === 'input' && e.type !== 'hidden'));
}
prop(HTMLLabelElement, 'control', function () {
  if (this.hasAttribute('for')) {
    var root = this.getRootNode(), id = this.getAttribute('for'), found = null;
    if (id !== '') for (var e of root.querySelectorAll('*')) if (e.id === id) { found = e; break; }
    return found && labelable(found) ? found : null;
  }
  for (var d of this.querySelectorAll('*')) if (labelable(d)) return d;
  return null;
});
prop(HTMLLabelElement, 'form', function () { var c = this.control; return c ? c.form : null; });
// output (4.10.13): its value is its text; its default value is that, or what was set aside when a script set the value
var outputDefault = new WeakMap();
prop(HTMLOutputElement, 'value', function () { return this.textContent; }, function (v) { outputDefault.set(this, this.textContent); this.textContent = v; });
prop(HTMLOutputElement, 'defaultValue', function () { return outputDefault.has(this) ? outputDefault.get(this) : this.textContent; },
  function (v) { if (outputDefault.has(this)) outputDefault.set(this, String(v)); else this.textContent = v; });
// select and its options (4.10.7, 4.10.10)
prop(HTMLSelectElement, 'length', function () { return this.options.length; }, function (n) { this.options.length = n; });
HTMLSelectElement.prototype.item = function (i) { return this.options.item(i); };
HTMLSelectElement.prototype.namedItem = function (n) { return this.options.namedItem(n); };
HTMLSelectElement.prototype.add = function (element, before) { this.options.add(element, before); };
var childRemove = Element.prototype.remove;
HTMLSelectElement.prototype.remove = function (index) { if (arguments.length) this.options.remove(index); else childRemove.call(this); };
var OC = HTMLOptionsCollection.prototype, optionsLength = Object.getOwnPropertyDescriptor(HTMLCollection.prototype, 'length').get;
function optionsOwner(c) { var o = c[0]; return o ? closestIn(o, 'select') : null; }
var optionsSelect = new WeakMap();  // a collection and its select, which an empty collection cannot tell
var optionsGet = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, 'options').get;
Object.defineProperty(HTMLSelectElement.prototype, 'options', { get: function () { var c = optionsGet.call(this); optionsSelect.set(c, this); return c; }, enumerable: true, configurable: true });
Object.defineProperty(OC, 'length', {
  get: function () { return optionsLength.call(this); },
  set: function (n) {
    var s = optionsSelect.get(this) || optionsOwner(this), now = optionsLength.call(this);
    n = n >>> 0;
    if (!s || n > 100000) return;
    if (n > now) { var f = document.createDocumentFragment(); for (var i = now; i < n; i++) f.appendChild(document.createElement('option')); s.appendChild(f); }
    else while (optionsLength.call(this) > n) this[optionsLength.call(this) - 1].remove();
  }, enumerable: true, configurable: true
});
OC.add = function (element, before) {
  var s = optionsSelect.get(this);
  if (!(element instanceof HTMLOptionElement) && !(element instanceof HTMLOptGroupElement)) throw new TypeError("Failed to execute 'add' on 'HTMLOptionsCollection': The element is not an option or optgroup.");
  if (element.contains(s)) throw domError('HierarchyRequestError', 'The element is an ancestor of the select.');
  if (before instanceof Element && !s.contains(before)) throw domError('NotFoundError', 'The node before which to add is not in the select.');
  var ref = before instanceof Element ? before : before == null ? null : this[before >> 0] || null;
  (ref ? ref.parentNode : s).insertBefore(element, ref);
};
OC.remove = function (index) { var o = this[index >> 0]; if (o) o.remove(); };
prop(HTMLOptionsCollection, 'selectedIndex', function () { var s = optionsSelect.get(this); return s ? s.selectedIndex : -1; },
  function (i) { var s = optionsSelect.get(this); if (s) s.selectedIndex = i; });
Object.defineProperty(HTMLOptionElement.prototype, 'text', { get: Object.getOwnPropertyDescriptor(HTMLOptionElement.prototype, 'text').get, set: function (v) { this.textContent = v; }, enumerable: true, configurable: true });
prop(HTMLOptionElement, 'label', function () { var l = this.getAttribute('label'); return l !== null ? l : this.text; }, function (v) { this.setAttribute('label', v); });
prop(HTMLOptionElement, 'index', function () { var s = closestIn(this, 'select'); return s ? Array.prototype.indexOf.call(s.options, this) : 0; });
prop(HTMLOptionElement, 'form', function () { var s = closestIn(this, 'select'); return s ? s.form : null; });
// the Option constructor (4.10.10): text, value, defaultSelected, selected
function Option(text, value, defaultSelected, selected) {
  if (!new.target) throw new TypeError("Failed to construct 'Option': Please use the 'new' operator.");
  var o = document.createElement('option');
  if (text !== undefined && String(text) !== '') o.appendChild(document.createTextNode(String(text)));
  if (value !== undefined) o.setAttribute('value', value);
  if (defaultSelected) o.setAttribute('selected', '');
  if (selected) o.selected = true;
  return o;
}
Option.prototype = HTMLOptionElement.prototype;
G.Option = Option;
prop(HTMLInputElement, 'list', function () {
  var id = this.getAttribute('list');
  if (!id) return null;
  for (var e of this.getRootNode().querySelectorAll('*')) if (e.id === id) return e.localName === 'datalist' ? e : null;
  return null;
});
)JS"
R"JS(
// ---- input values as numbers and dates (HTML 4.10.5.1): the types that have them, how they parse and step
var DAY = 86400000;
function fullYear(y, m, d) { var t = new Date(0); t.setUTCFullYear(y, m - 1, d); t.setUTCHours(0, 0, 0, 0); return t.getTime(); }
function parseTime(s) {
  var m = /^(\d\d):(\d\d)(?::(\d\d)(?:\.(\d{1,3}))?)?$/.exec(s);
  if (!m || +m[1] > 23 || +m[2] > 59 || (m[3] && +m[3] > 59)) return NaN;
  return ((+m[1] * 60 + +m[2]) * 60 + (+m[3] || 0)) * 1000 + (m[4] ? +(m[4] + '00').slice(0, 3) : 0);
}
var inputNumbers = {
  date: { parse: function (s) {
            var m = /^(\d{4,})-(\d\d)-(\d\d)$/.exec(s); if (!m || +m[1] < 1) return NaN;
            var t = fullYear(+m[1], +m[2], +m[3]), d = new Date(t);
            return d.getUTCMonth() === +m[2] - 1 && d.getUTCDate() === +m[3] ? t : NaN; },
          text: function (n) { var d = new Date(n); return pad(d.getUTCFullYear(), 4) + '-' + pad(d.getUTCMonth() + 1, 2) + '-' + pad(d.getUTCDate(), 2); }, step: DAY, base: 0, date: true },
  month: { parse: function (s) { var m = /^(\d{4,})-(\d\d)$/.exec(s); return m && +m[2] >= 1 && +m[2] <= 12 ? (+m[1] - 1970) * 12 + +m[2] - 1 : NaN; },
           text: function (n) { var y = Math.floor(n / 12) + 1970, mo = n - (y - 1970) * 12 + 1; return pad(y, 4) + '-' + pad(mo, 2); }, step: 1, base: 0, toDate: function (n) { var y = Math.floor(n / 12) + 1970; return fullYear(y, n - (y - 1970) * 12 + 1, 1); },
           fromDate: function (t) { var d = new Date(t); return (d.getUTCFullYear() - 1970) * 12 + d.getUTCMonth(); } },
  week: { parse: function (s) {
            var m = /^(\d{4,})-W(\d\d)$/.exec(s); if (!m) return NaN;
            var y = +m[1], w = +m[2], jan4 = fullYear(y, 1, 4), monday = jan4 - ((new Date(jan4).getUTCDay() + 6) % 7) * DAY;
            var dow = new Date(fullYear(y, 1, 1)).getUTCDay(), leap = (y % 4 === 0 && y % 100 !== 0) || y % 400 === 0;
            var last = dow === 4 || (leap && dow === 3) ? 53 : 52;  // a year has 53 weeks when it starts on a Thursday
            return w >= 1 && w <= last ? monday + (w - 1) * 7 * DAY : NaN; },
          text: function (n) { var d = new Date(n + 3 * DAY), y = d.getUTCFullYear(), jan4 = fullYear(y, 1, 4), monday = jan4 - ((new Date(jan4).getUTCDay() + 6) % 7) * DAY; return pad(y, 4) + '-W' + pad(Math.floor((n - monday) / (7 * DAY)) + 1, 2); },
          step: 7 * DAY, base: -259200000, date: true },
  time: { parse: parseTime, text: function (n) { n = ((n % DAY) + DAY) % DAY; var ms = n % 1000, s = Math.floor(n / 1000) % 60, mi = Math.floor(n / 60000) % 60, h = Math.floor(n / 3600000); return pad(h, 2) + ':' + pad(mi, 2) + (s || ms ? ':' + pad(s, 2) + (ms ? '.' + pad(ms, 3) : '') : ''); },
          step: 60000, base: 0, date: true },
  'datetime-local': { parse: function (s) { var m = /^(\d{4,}-\d\d-\d\d)[T ](.+)$/.exec(s); if (!m) return NaN; var d = inputNumbers.date.parse(m[1]), t = parseTime(m[2]); return d + t; },
                      text: function (n) { return inputNumbers.date.text(n - (((n % DAY) + DAY) % DAY)) + 'T' + inputNumbers.time.text(n); }, step: 60000, base: 0 },
  number: { parse: function (s) { return /^-?(\d+|\d*\.\d+)([eE][-+]?\d+)?$/.test(s) ? +s : NaN; }, text: function (n) { return String(n); }, step: 1, base: 0 },
  range: { parse: function (s) { return /^-?(\d+|\d*\.\d+)([eE][-+]?\d+)?$/.test(s) ? +s : NaN; }, text: function (n) { return String(n); }, step: 1, base: 0 }
};
function pad(n, w) { var s = String(Math.abs(n)); while (s.length < w) s = '0' + s; return (n < 0 ? '-' : '') + s; }
function numbersOf(input) { return Object.prototype.hasOwnProperty.call(inputNumbers, input.type) ? inputNumbers[input.type] : null; }
prop(HTMLInputElement, 'valueAsNumber', function () { var t = numbersOf(this); return t ? t.parse(this.value) : NaN; }, function (v) {
  var t = numbersOf(this);
  if (!t) throw domError('InvalidStateError', "This input element's type does not support valueAsNumber.");
  v = +v;
  if (!isFinite(v)) { if (isNaN(v)) { this.value = ''; return; } throw new TypeError("Failed to set the 'valueAsNumber' property on 'HTMLInputElement': The value provided is infinite."); }
  this.value = t.text(v);
});
prop(HTMLInputElement, 'valueAsDate', function () {
  var t = numbersOf(this);
  if (!t || !(t.date || t.toDate)) return null;
  var n = t.parse(this.value);
  return isNaN(n) ? null : new Date(t.toDate ? t.toDate(n) : n);
}, function (d) {
  var t = numbersOf(this);
  if (!t || !(t.date || t.toDate)) throw domError('InvalidStateError', "This input element's type does not support valueAsDate.");
  if (d !== null && !(d instanceof Date)) throw new TypeError("Failed to set the 'valueAsDate' property on 'HTMLInputElement': The provided value is not a Date.");
  this.value = d === null || isNaN(d.getTime()) ? '' : t.text(t.fromDate ? t.fromDate(d.getTime()) : d.getTime());
});
// the allowed value step (4.10.5.3.8): the step attribute in the type's units, or its default; null for "any"
function allowedStep(input, t) {
  var s = input.getAttribute('step');
  if (s !== null && s.toLowerCase() === 'any') return null;
  var scale = t === inputNumbers.date ? DAY : t === inputNumbers.week ? 7 * DAY : t === inputNumbers.time || t === inputNumbers['datetime-local'] ? 1000 : 1;
  var n = s === null ? NaN : +s;
  if (!(n > 0) || !/^\s*[-+]?(\d+|\d*\.\d+)([eE][-+]?\d+)?\s*$/.test(s)) return t.step;
  return t === inputNumbers.date || t === inputNumbers.week || t === inputNumbers.month ? Math.max(1, Math.round(n)) * scale : n * scale;
}
function stepBase(input, t) {
  var min = t.parse(input.getAttribute('min') || ''), val = t.parse(input.getAttribute('value') || '');
  return !isNaN(min) ? min : !isNaN(val) ? val : t.base;
}
function stepBy(input, n, dir) {
  var t = numbersOf(input);
  if (!t) throw domError('InvalidStateError', "This form element's type does not support stepping.");
  var step = allowedStep(input, t);
  if (step === null) throw domError('InvalidStateError', 'This form element does not have an allowed value step.');
  var min = t.parse(input.getAttribute('min') || ''), max = t.parse(input.getAttribute('max') || '');
  if (input.type === 'range') { if (isNaN(min)) min = 0; if (isNaN(max)) max = 100; }
  if (!isNaN(min) && !isNaN(max) && min > max) return;
  var base = stepBase(input, t), value = t.parse(input.value);
  if (isNaN(value)) value = 0;
  var off = (value - base) / step;
  if (Math.abs(off - Math.round(off)) > 1e-9) value = dir > 0 ? base + Math.floor(off + 1) * step : base + Math.ceil(off - 1) * step;
  else value += step * n * dir;
  if (!isNaN(min) && value < min) value = base + Math.ceil((min - base) / step) * step;
  if (!isNaN(max) && value > max) value = base + Math.floor((max - base) / step) * step;
  input.value = t.text(Math.round(value * 1e9) / 1e9);
}
HTMLInputElement.prototype.stepUp = function (n) { stepBy(this, n === undefined ? 1 : n >> 0, 1); };
HTMLInputElement.prototype.stepDown = function (n) { stepBy(this, n === undefined ? 1 : n >> 0, -1); };
)JS"
R"JS(
// ---- constraint validation (HTML 4.10.20): the checks are native (__validity), shared with :valid and :invalid
var nativeValidity = G.__validity;
delete G.__validity;
var validityFlags = ['valueMissing', 'typeMismatch', 'patternMismatch', 'tooLong', 'tooShort', 'rangeUnderflow', 'rangeOverflow', 'stepMismatch', 'badInput', 'customError'];
var customMessages = new WeakMap();
function barred(e) { return !(nativeValidity(e) & 0x10000); }
function validityOf(e) {
  var bits = nativeValidity(e), v = {};
  validityFlags.forEach(function (k, i) { v[k] = !!(bits & (1 << i)); });
  v.valid = !(bits & 0x3ff);
  return v;
}
class ValidityState {
  #el;
  constructor(key, el) { if (key !== validityKey) throw new TypeError('Illegal constructor'); this.#el = el; }
  static read(s, k) { return validityOf(s.#el)[k]; }
}
var validityKey = {};
['valueMissing', 'typeMismatch', 'patternMismatch', 'tooLong', 'tooShort', 'rangeUnderflow', 'rangeOverflow', 'stepMismatch', 'badInput', 'customError', 'valid'].forEach(function (k) {
  Object.defineProperty(ValidityState.prototype, k, { get: function () { return ValidityState.read(this, k); }, enumerable: true, configurable: true });
});
G.ValidityState = ValidityState;
var validityObjects = new WeakMap();
var validationMessages = { valueMissing: 'Please fill out this field.', typeMismatch: 'Please enter a valid value.', patternMismatch: 'Please match the requested format.',
  rangeUnderflow: 'The value is too low.', rangeOverflow: 'The value is too high.', stepMismatch: 'Please enter a valid value.', tooLong: 'The value is too long.', tooShort: 'The value is too short.' };
function checkOne(e) {
  if (barred(e) || validityOf(e).valid) return true;
  browserDispatch(e, new Event('invalid', { cancelable: true }));
  return false;
}
[HTMLInputElement, HTMLTextAreaElement, HTMLSelectElement, HTMLButtonElement, HTMLFieldSetElement, HTMLOutputElement, HTMLObjectElement].forEach(function (c) {
  var candidate = c !== HTMLFieldSetElement && c !== HTMLOutputElement && c !== HTMLObjectElement;
  prop(c, 'willValidate', function () { return candidate && !barred(this); });
  prop(c, 'validity', function () { var v = validityObjects.get(this); if (!v) validityObjects.set(this, v = new ValidityState(validityKey, this)); return v; });
  prop(c, 'validationMessage', function () {
    if (!candidate || barred(this)) return '';
    var v = validityOf(this);
    if (v.valid) return '';
    if (v.customError) return customMessages.get(this);
    for (var k in validationMessages) if (v[k]) return validationMessages[k];
    return '';
  });
  c.prototype.setCustomValidity = function (message) { customMessages.set(this, String(message)); nativeValidity(this, String(message)); };
  c.prototype.checkValidity = c.prototype.reportValidity = function () { return !candidate || checkOne(this); };
});
F.checkValidity = F.reportValidity = function () {
  var ok = true;
  for (var e of Array.from(this.elements)) if (!checkOne(e)) ok = false;
  return ok;
};
// interactive validation before a form is submitted (4.10.21.3): false keeps it from being submitted
G.__validityHook(function (form) { return form.reportValidity(); });
delete G.__validityHook;
)JS"
R"JS(
// ---- progress and meter (4.10.14, 4.10.15)
function floatAttr(e, name) { var s = e.getAttribute(name); return s !== null && /^\s*-?(\d+|\d*\.\d+)([eE][-+]?\d+)?/.test(s) ? parseFloat(s) : NaN; }
function setFloat(e, name, v) { v = +v; if (!isFinite(v)) throw new TypeError("The provided double value is non-finite."); e.setAttribute(name, String(v)); }
prop(HTMLProgressElement, 'max', function () { var m = floatAttr(this, 'max'); return m > 0 ? m : 1; }, function (v) { if (+v > 0) setFloat(this, 'max', v); });
prop(HTMLProgressElement, 'value', function () { var v = floatAttr(this, 'value'); return !(v > 0) ? 0 : Math.min(v, this.max); }, function (v) { setFloat(this, 'value', v); });
prop(HTMLProgressElement, 'position', function () { return this.hasAttribute('value') ? this.value / this.max : -1; });
function meterRange(m) {
  var min = floatAttr(m, 'min'); if (isNaN(min)) min = 0;
  var max = floatAttr(m, 'max'); max = isNaN(max) ? Math.max(1, min) : Math.max(max, min);
  return [min, max];
}
prop(HTMLMeterElement, 'min', function () { return meterRange(this)[0]; }, function (v) { setFloat(this, 'min', v); });
prop(HTMLMeterElement, 'max', function () { return meterRange(this)[1]; }, function (v) { setFloat(this, 'max', v); });
prop(HTMLMeterElement, 'value', function () { var r = meterRange(this), v = floatAttr(this, 'value'); return Math.min(Math.max(isNaN(v) ? 0 : v, r[0]), r[1]); }, function (v) { setFloat(this, 'value', v); });
prop(HTMLMeterElement, 'low', function () { var r = meterRange(this), l = floatAttr(this, 'low'); return isNaN(l) ? r[0] : Math.min(Math.max(l, r[0]), r[1]); }, function (v) { setFloat(this, 'low', v); });
prop(HTMLMeterElement, 'high', function () { var r = meterRange(this), h = floatAttr(this, 'high'), l = this.low; return isNaN(h) ? r[1] : Math.max(Math.min(h, r[1]), l); }, function (v) { setFloat(this, 'high', v); });
prop(HTMLMeterElement, 'optimum', function () { var r = meterRange(this), o = floatAttr(this, 'optimum'); return isNaN(o) ? (r[0] + r[1]) / 2 : Math.min(Math.max(o, r[0]), r[1]); }, function (v) { setFloat(this, 'optimum', v); });
// ---- tables (4.9)
function firstChildNamed(e, name) { for (var k = e.firstElementChild; k; k = k.nextElementSibling) if (k.localName === name && k.namespaceURI === e.namespaceURI) return k; return null; }
function tablePart(name, place) {  // caption, tHead, tFoot: the first child of that name, set in its place
  var key = name === 'caption' ? 'caption' : name === 'thead' ? 'tHead' : 'tFoot';
  prop(HTMLTableElement, key, function () { return firstChildNamed(this, name); }, function (v) {
    if (v !== null && !(v instanceof (name === 'caption' ? HTMLTableCaptionElement : HTMLTableSectionElement))) throw new TypeError("Failed to set the '" + key + "' property on 'HTMLTableElement': The value is not of the right type.");
    if (v !== null && v.localName !== name) throw domError('HierarchyRequestError', 'The value is not a ' + name + ' element.');
    var old = firstChildNamed(this, name);
    if (old) old.remove();
    if (v) place(this, v);
  });
  HTMLTableElement.prototype['create' + (name === 'caption' ? 'Caption' : name === 'thead' ? 'THead' : 'TFoot')] = function () {
    var e = firstChildNamed(this, name);
    if (!e) place(this, e = document.createElement(name));
    return e;
  };
  HTMLTableElement.prototype['delete' + (name === 'caption' ? 'Caption' : name === 'thead' ? 'THead' : 'TFoot')] = function () { var e = firstChildNamed(this, name); if (e) e.remove(); };
}
tablePart('caption', function (t, e) { t.insertBefore(e, t.firstChild); });
tablePart('thead', function (t, e) {
  var k = t.firstChild;
  while (k && k.nodeType !== 1 || (k && (k.localName === 'caption' || k.localName === 'colgroup'))) k = k.nextSibling;
  t.insertBefore(e, k);
});
tablePart('tfoot', function (t, e) { t.appendChild(e); });
HTMLTableElement.prototype.createTBody = function () {
  var last = null;
  for (var k = this.firstElementChild; k; k = k.nextElementSibling) if (k.localName === 'tbody') last = k;
  var b = document.createElement('tbody');
  this.insertBefore(b, last ? last.nextSibling : null);
  return b;
};
HTMLTableElement.prototype.insertRow = function (index) {
  index = index === undefined ? -1 : index >> 0;
  var rows = this.rows, n = rows.length;
  if (index < -1 || index > n) throw domError('IndexSizeError', 'The index provided (' + index + ') is outside the range [-1, ' + n + '].');
  var tr = document.createElement('tr');
  if (!n && !this.tBodies.length) { var b = document.createElement('tbody'); b.appendChild(tr); this.appendChild(b); }
  else if (!n) this.tBodies[this.tBodies.length - 1].appendChild(tr);
  else if (index === -1 || index === n) rows[n - 1].parentNode.appendChild(tr);
  else rows[index].parentNode.insertBefore(tr, rows[index]);
  return tr;
};
function deleteRowOf(collection, index, what) {
  index = index >> 0;
  var n = collection.length;
  if (index === -1) { if (n) collection[n - 1].remove(); return; }
  if (index < 0 || index >= n) throw domError('IndexSizeError', 'The index provided (' + index + ') is outside the range [-1, ' + n + ').');
  collection[index].remove();
}
HTMLTableElement.prototype.deleteRow = function (index) { deleteRowOf(this.rows, index); };
HTMLTableSectionElement.prototype.insertRow = function (index) {
  index = index === undefined ? -1 : index >> 0;
  var rows = this.rows, n = rows.length;
  if (index < -1 || index > n) throw domError('IndexSizeError', 'The index provided (' + index + ') is outside the range [-1, ' + n + '].');
  var tr = document.createElement('tr');
  this.insertBefore(tr, index === -1 || index === n ? null : rows[index]);
  return tr;
};
HTMLTableSectionElement.prototype.deleteRow = function (index) { deleteRowOf(this.rows, index); };
HTMLTableRowElement.prototype.insertCell = function (index) {
  index = index === undefined ? -1 : index >> 0;
  var cells = this.cells, n = cells.length;
  if (index < -1 || index > n) throw domError('IndexSizeError', 'The index provided (' + index + ') is outside the range [-1, ' + n + '].');
  var td = document.createElement('td');
  this.insertBefore(td, index === -1 || index === n ? null : cells[index]);
  return td;
};
HTMLTableRowElement.prototype.deleteCell = function (index) { deleteRowOf(this.cells, index); };
function tableOf(tr) { var p = tr.parentNode; if (p && /^(thead|tbody|tfoot)$/.test(p.localName)) p = p.parentNode; return p && p.localName === 'table' ? p : null; }
prop(HTMLTableRowElement, 'rowIndex', function () { var t = tableOf(this); return t ? Array.prototype.indexOf.call(t.rows, this) : -1; });
prop(HTMLTableRowElement, 'sectionRowIndex', function () { var p = this.parentNode; return p && p.rows ? Array.prototype.indexOf.call(p.rows, this) : -1; });
prop(HTMLTableCellElement, 'cellIndex', function () { var p = this.parentNode; return p && p.localName === 'tr' ? Array.prototype.indexOf.call(p.cells, this) : -1; });
)JS"
R"JS(
// ---- HTMLElement members (HTML 6.6, 6.7, 6.8, 6.11): what they say comes from the attribute, or the parent's
function inheritedKeyword(el, attr, yes, no, rootDefault) {
  for (var e = el; e && e.nodeType === 1; e = e.parentElement) {
    var v = e.getAttribute(attr);
    if (v !== null) { v = v.toLowerCase(); if (v === yes || v === '') return true; if (v === no) return false; }
  }
  return rootDefault;
}
prop(HTMLElement, 'translate', function () { return inheritedKeyword(this, 'translate', 'yes', 'no', true); }, function (v) { this.setAttribute('translate', v ? 'yes' : 'no'); });
prop(HTMLElement, 'spellcheck', function () { return inheritedKeyword(this, 'spellcheck', 'true', 'false', true); }, function (v) { this.setAttribute('spellcheck', v ? 'true' : 'false'); });
prop(HTMLElement, 'draggable', function () {
  var v = (this.getAttribute('draggable') || '').toLowerCase();
  if (v === 'true') return true;
  if (v === 'false') return false;
  return this.localName === 'img' || (this.localName === 'a' && this.hasAttribute('href'));
}, function (v) { this.setAttribute('draggable', v ? 'true' : 'false'); });
prop(HTMLElement, 'autocapitalize', function () {
  var v = (this.getAttribute('autocapitalize') || '').toLowerCase();
  return v === 'off' || v === 'none' ? 'none' : v === 'on' || v === 'sentences' ? 'sentences' : v === 'words' || v === 'characters' ? v : '';
}, function (v) { this.setAttribute('autocapitalize', v); });
// contentEditable (6.8.1): its keyword, or "inherit"; isContentEditable: whether it is editable
function editableState(e) {
  var v = e.getAttribute('contenteditable');
  if (v === null) return 'inherit';
  v = v.toLowerCase();
  return v === '' || v === 'true' ? 'true' : v === 'false' ? 'false' : v === 'plaintext-only' ? 'plaintext-only' : 'inherit';
}
prop(HTMLElement, 'contentEditable', function () { return editableState(this); }, function (v) {
  v = String(v).toLowerCase();
  if (v === 'inherit') this.removeAttribute('contenteditable');
  else if (v === 'true' || v === 'false' || v === 'plaintext-only') this.setAttribute('contenteditable', v);
  else throw domError('SyntaxError', "The value provided ('" + v + "') is not one of 'true', 'false', 'plaintext-only', or 'inherit'.");
});
var designModeOn = false;
Object.defineProperty(HTMLElement.prototype, 'isContentEditable', { get: function () {
  if (!this.isConnected) return false;
  for (var e = this; e && e.nodeType === 1; e = e.parentElement) {
    var s = editableState(e);
    if (s !== 'inherit') return s !== 'false';
  }
  return designModeOn;
}, enumerable: true, configurable: true });
Object.defineProperty(Document.prototype, 'designMode', { get: function () { return designModeOn ? 'on' : 'off'; },
  set: function (v) { v = String(v).toLowerCase(); if (v === 'on' || v === 'off') { designModeOn = v === 'on'; designModeNative(designModeOn); } }, enumerable: true, configurable: true });
Object.defineProperty(Document.prototype, 'dir', { get: function () { var r = this.documentElement; return r && r.localName === 'html' ? r.dir : ''; },
  set: function (v) { var r = this.documentElement; if (r && r.localName === 'html') r.dir = v; }, enumerable: true, configurable: true });
// outerText: innerText to read; set, the element is replaced by the text, with a br for each line break
Object.defineProperty(HTMLElement.prototype, 'outerText', { get: function () { return this.innerText; }, set: function (v) {
  var p = this.parentNode;
  if (!p) throw domError('NoModificationAllowedError', 'The element has no parent.');
  var holder = document.createElement('div');
  holder.innerText = v;
  var f = document.createDocumentFragment();
  if (!holder.firstChild) f.appendChild(document.createTextNode(''));
  while (holder.firstChild) f.appendChild(holder.firstChild);
  p.replaceChild(f, this);
}, enumerable: true, configurable: true });
// document.lastModified (3.1.3): MM/DD/YYYY hh:mm:ss in local time; without a Last-Modified header, now
var loadedAt = new Date();
Object.defineProperty(Document.prototype, 'lastModified', { get: function () {
  var d = loadedAt;
  return pad(d.getMonth() + 1, 2) + '/' + pad(d.getDate(), 2) + '/' + pad(d.getFullYear(), 4) + ' ' + pad(d.getHours(), 2) + ':' + pad(d.getMinutes(), 2) + ':' + pad(d.getSeconds(), 2);
}, enumerable: true, configurable: true });
// checkVisibility (CSSOM View 6.1): false when it has no box, or with the options, when it or an ancestor hides it
Element.prototype.checkVisibility = function (options) {
  options = options || {};
  if (!this.isConnected) return false;
  for (var e = this; e && e.nodeType === 1; e = e.parentElement || (e.parentNode && e.parentNode.host)) {
    var s = getComputedStyle(e);
    if (s.display === 'none') return false;
    if (e !== this && s.contentVisibility === 'hidden') return false;
    if ((options.checkOpacity || options.opacityProperty) && parseFloat(s.opacity) === 0) return false;
  }
  var own = getComputedStyle(this);
  if ((options.checkVisibilityCSS || options.visibilityProperty) && own.visibility !== 'visible') return false;
  return true;
};
// getHTML (HTML 8.4.1): the markup of the children, and of the shadow roots asked for that allow it
Element.prototype.getHTML = ShadowRoot.prototype.getHTML = function (options) {
  options = options || {};
  if (!options.serializableShadowRoots && !(options.shadowRoots && options.shadowRoots.length)) return this.innerHTML;
  var wanted = options.shadowRoots || [];
  function markup(node) {
    var out = '';
    var host = node.nodeType === 1 && node.shadowRoot;
    if (node.nodeType === 1 && node.shadowRoot && (options.serializableShadowRoots && node.shadowRoot.serializable || wanted.indexOf(node.shadowRoot) >= 0))
      out += '<template shadowrootmode="' + node.shadowRoot.mode + '"' + (node.shadowRoot.delegatesFocus ? ' shadowrootdelegatesfocus=""' : '') +
             (node.shadowRoot.serializable ? ' shadowrootserializable=""' : '') + '>' + markup(node.shadowRoot) + '</template>';
    for (var k = node.firstChild; k; k = k.nextSibling) {
      if (k.nodeType !== 1) { var holder = document.createElement('div'); holder.appendChild(k.cloneNode(false)); out += holder.innerHTML; continue; }
      var shallow = k.cloneNode(false), html = shallow.outerHTML, close = html.lastIndexOf('</');
      out += close > 0 ? html.slice(0, close) + markup(k) + html.slice(close) : html;
    }
    return out;
  }
  return markup(this);
};
Element.prototype.setHTMLUnsafe = ShadowRoot.prototype.setHTMLUnsafe = function (html) { this.innerHTML = html; };
Document.parseHTMLUnsafe = function (html) { return new DOMParser().parseFromString(String(html), 'text/html'); };
)JS"
R"JS(
// ---- Range and StaticRange (DOM 5): boundary points in the tree. Every Range is live (5.5): a change to the tree
// moves its boundary points as insert, remove and replace data say; a NodeIterator's reference moves on removal too
// (DOM 6.1). Both are held weakly (a NodeIterator's by its state); the engine tells of the changes (__rangeHook) while
// there are any.
var liveRanges = [], liveIterators = [], rangeHook = G.__rangeHook, changesTold = false, rangeDataMuted = false;
delete G.__rangeHook;
function holdLive(list, o) { list.push(new WeakRef(o)); if (!changesTold) { changesTold = true; rangeHook(null, true); } }
function eachLive(list, f) {
  var kept = 0;
  for (var i = 0; i < list.length; i++) { var o = list[i].deref(); if (o) { list[kept++] = list[i]; f(o); } }
  list.length = kept;
  if (changesTold && !liveRanges.length && !liveIterators.length) { changesTold = false; rangeHook(null, false); }
}
function liveRange(r) { holdLive(liveRanges, r); }
function eachLiveRange(f) { eachLive(liveRanges, f); }
// replace data's steps for live ranges (4.10): `length` is the new data's
function rangesReplaceData(node, offset, count, length) {
  eachLiveRange(function (r) {
    if (r._sc === node && r._so > offset && r._so <= offset + count) r._so = offset;
    if (r._ec === node && r._eo > offset && r._eo <= offset + count) r._eo = offset;
    if (r._sc === node && r._so > offset + count) r._so += length - count;
    if (r._ec === node && r._eo > offset + count) r._eo += length - count;
  });
}
rangeHook(function (kind, a, b, index, earlierGone) {
  if (kind === 0) {  // inserted into a at index (4.2.3, insert)
    eachLiveRange(function (r) { if (r._sc === a && r._so > index) r._so++; if (r._ec === a && r._eo > index) r._eo++; });
  } else if (kind === 1) {  // a is about to leave b, where it is at index (4.2.3, remove)
    eachLiveRange(function (r) {
      if (a.contains(r._sc)) { r._sc = b; r._so = index; }
      if (a.contains(r._ec)) { r._ec = b; r._eo = index; }
      if (r._sc === b && r._so > index) r._so--;
      if (r._ec === b && r._eo > index) r._eo--;
    });
    eachLive(liveIterators, function (it) { iteratorPreRemove(it, a, earlierGone); });
  } else if (!rangeDataMuted) {  // a's whole data replaced: replace data from 0 over all of it
    eachLiveRange(function (r) { if (r._sc === a) r._so = 0; if (r._ec === a) r._eo = 0; });
  }
}, false);
function nodeLength(n) { return n.nodeType === 10 ? 0 : n.nodeType === 3 || n.nodeType === 8 || n.nodeType === 4 || n.nodeType === 7 ? n.data.length : n.childNodes.length; }
function rootOf(n) { while (n.parentNode) n = n.parentNode; return n; }
function indexOf(n) { var i = 0; while ((n = n.previousSibling)) i++; return i; }
// the position of a boundary point relative to another (DOM 5.2): -1 before, 0 equal, 1 after
function comparePoints(nA, oA, nB, oB) {
  if (nA === nB) return oA === oB ? 0 : oA < oB ? -1 : 1;
  if (nB.compareDocumentPosition(nA) & Node.DOCUMENT_POSITION_FOLLOWING) return -comparePoints(nB, oB, nA, oA);
  if (nA.contains(nB)) {
    var child = nB;
    while (child.parentNode !== nA) child = child.parentNode;
    if (indexOf(child) < oA) return 1;
  }
  return -1;
}
class AbstractRange {
  constructor(key) { if (key !== rangeKey) throw new TypeError('Illegal constructor'); }
  get startContainer() { return this._sc; }
  get startOffset() { return this._so; }
  get endContainer() { return this._ec; }
  get endOffset() { return this._eo; }
  get collapsed() { return this._sc === this._ec && this._so === this._eo; }
}
var rangeKey = {};
class StaticRange extends AbstractRange {
  constructor(init) {
    super(rangeKey);
    if (!init || !(init.startContainer instanceof Node) || !(init.endContainer instanceof Node)) throw new TypeError("Failed to construct 'StaticRange': The init dictionary needs startContainer and endContainer.");
    if (init.startContainer.nodeType === 10 || init.startContainer.nodeType === 2 || init.endContainer.nodeType === 10 || init.endContainer.nodeType === 2)
      throw domError('InvalidNodeTypeError', 'A StaticRange cannot hold a doctype or an attribute.');
    this._sc = init.startContainer; this._so = init.startOffset >>> 0; this._ec = init.endContainer; this._eo = init.endOffset >>> 0;
  }
}
function checkPoint(node, offset) {
  if (!(node instanceof Node)) throw new TypeError("The node provided is not a Node.");
  if (node.nodeType === 10) throw domError('InvalidNodeTypeError', 'The node provided is a doctype.');
  if (offset > nodeLength(node)) throw domError('IndexSizeError', 'The offset ' + offset + ' is larger than the node\'s length (' + nodeLength(node) + ').');
}
class Range extends AbstractRange {
  constructor() { super(rangeKey); this._sc = this._ec = document; this._so = this._eo = 0; liveRange(this); }
  get commonAncestorContainer() { var c = this._sc; while (!c.contains(this._ec)) c = c.parentNode; return c; }
  setStart(node, offset) {
    offset = offset >>> 0; checkPoint(node, offset);
    this._sc = node; this._so = offset;
    if (rootOf(node) !== rootOf(this._ec) || comparePoints(node, offset, this._ec, this._eo) > 0) { this._ec = node; this._eo = offset; }
    selectionFollows(this);
  }
  setEnd(node, offset) {
    offset = offset >>> 0; checkPoint(node, offset);
    this._ec = node; this._eo = offset;
    if (rootOf(node) !== rootOf(this._sc) || comparePoints(node, offset, this._sc, this._so) < 0) { this._sc = node; this._so = offset; }
    selectionFollows(this);
  }
  setStartBefore(n) { var p = n.parentNode; if (!p) throw domError('InvalidNodeTypeError', 'The node has no parent.'); this.setStart(p, indexOf(n)); }
  setStartAfter(n) { var p = n.parentNode; if (!p) throw domError('InvalidNodeTypeError', 'The node has no parent.'); this.setStart(p, indexOf(n) + 1); }
  setEndBefore(n) { var p = n.parentNode; if (!p) throw domError('InvalidNodeTypeError', 'The node has no parent.'); this.setEnd(p, indexOf(n)); }
  setEndAfter(n) { var p = n.parentNode; if (!p) throw domError('InvalidNodeTypeError', 'The node has no parent.'); this.setEnd(p, indexOf(n) + 1); }
  collapse(toStart) { if (toStart) { this._ec = this._sc; this._eo = this._so; } else { this._sc = this._ec; this._so = this._eo; } selectionFollows(this); }
  selectNode(n) {
    var p = n.parentNode;
    if (!p) throw domError('InvalidNodeTypeError', 'The node has no parent.');
    var i = indexOf(n);
    this._sc = this._ec = p; this._so = i; this._eo = i + 1;
    selectionFollows(this);
  }
  selectNodeContents(n) {
    if (n.nodeType === 10) throw domError('InvalidNodeTypeError', 'The node provided is a doctype.');
    this._sc = this._ec = n; this._so = 0; this._eo = nodeLength(n);
    selectionFollows(this);
  }
  compareBoundaryPoints(how, source) {
    if (how < 0 || how > 3) throw domError('NotSupportedError', 'The comparison method provided is not supported.');
    if (rootOf(this._sc) !== rootOf(source._sc)) throw domError('WrongDocumentError', 'The two ranges are in different trees.');
    var mine = how === 0 || how === 3 ? [this._sc, this._so] : [this._ec, this._eo];
    var theirs = how === 0 || how === 1 ? [source._sc, source._so] : [source._ec, source._eo];
    return comparePoints(mine[0], mine[1], theirs[0], theirs[1]);
  }
  comparePoint(node, offset) {
    if (rootOf(node) !== rootOf(this._sc)) throw domError('WrongDocumentError', 'The node is in another tree.');
    offset = offset >>> 0; checkPoint(node, offset);
    if (comparePoints(node, offset, this._sc, this._so) < 0) return -1;
    return comparePoints(node, offset, this._ec, this._eo) > 0 ? 1 : 0;
  }
  isPointInRange(node, offset) {
    if (rootOf(node) !== rootOf(this._sc)) return false;
    offset = offset >>> 0; checkPoint(node, offset);
    return comparePoints(node, offset, this._sc, this._so) >= 0 && comparePoints(node, offset, this._ec, this._eo) <= 0;
  }
  intersectsNode(node) {
    if (rootOf(node) !== rootOf(this._sc)) return false;
    var p = node.parentNode;
    if (!p) return true;
    var i = indexOf(node);
    return comparePoints(p, i, this._ec, this._eo) < 0 && comparePoints(p, i + 1, this._sc, this._so) > 0;
  }
  cloneRange() { var r = new Range(); r._sc = this._sc; r._so = this._so; r._ec = this._ec; r._eo = this._eo; return r; }
  detach() {}
  toString() {
    var s = this._sc, e = this._ec, out = '';
    if (s === e && s.nodeType === 3) return s.data.slice(this._so, this._eo);
    if (s.nodeType === 3) out += s.data.slice(this._so);
    var walker = document.createTreeWalker(this.commonAncestorContainer, NodeFilter.SHOW_TEXT);
    for (var t = walker.nextNode(); t; t = walker.nextNode())
      if (t !== s && t !== e && this.intersectsNode(t) && comparePoints(t, 0, this._sc, this._so) >= 0 && comparePoints(t, t.data.length, this._ec, this._eo) <= 0) out += t.data;
    if (e.nodeType === 3 && e !== s) out += e.data.slice(0, this._eo);
    return out;
  }
  // the contents (DOM 5.5): the nodes and parts of text between the boundary points, cloned or moved
  _contents(mode) {  // mode: 0 clone, 1 extract, 2 delete
    var frag = document.createDocumentFragment(), sc = this._sc, so = this._so, ec = this._ec, eo = this._eo;
    if (this.collapsed) return frag;
    if (sc === ec && (sc.nodeType === 3 || sc.nodeType === 8)) {
      var c = sc.cloneNode(false); c.data = sc.data.slice(so, eo); frag.appendChild(c);
      if (mode) { sc.replaceData(so, eo - so, ''); this._eo = so; }  // (where a live range would move to)
      return mode === 2 ? null : frag;
    }
    var common = this.commonAncestorContainer;
    var firstPartial = null, lastPartial = null;
    if (!sc.contains(ec)) { firstPartial = sc; while (firstPartial.parentNode !== common) firstPartial = firstPartial.parentNode; }
    if (!ec.contains(sc)) { lastPartial = ec; while (lastPartial.parentNode !== common) lastPartial = lastPartial.parentNode; }
    var contained = [];
    for (var k = common.firstChild; k; k = k.nextSibling) {
      if (k === firstPartial || k === lastPartial) continue;
      var i = indexOf(k);
      if (comparePoints(common, i, sc, so) >= 0 && comparePoints(common, i + 1, ec, eo) <= 0) contained.push(k);
    }
    var newNode, newOffset;
    if (mode && sc.contains(ec)) { newNode = sc; newOffset = so; }
    else if (mode) { var ref = sc; while (ref.parentNode && !ref.parentNode.contains(ec)) ref = ref.parentNode; newNode = ref.parentNode; newOffset = indexOf(ref) + 1; }
    function partial(child, start) {
      if (child.nodeType === 3 || child.nodeType === 8) {
        var c = child.cloneNode(false);
        c.data = start ? child.data.slice(so) : child.data.slice(0, eo);
        frag.appendChild(c);
        if (mode) start ? child.replaceData(so, child.data.length - so, '') : child.replaceData(0, eo, '');
        return;
      }
      var clone = child.cloneNode(false);
      frag.appendChild(clone);
      var sub = new Range();
      if (start) { sub.setStart(sc, so); sub.setEnd(child, nodeLength(child)); }
      else { sub.setStart(child, 0); sub.setEnd(ec, eo); }
      clone.appendChild(sub._contents(mode ? 1 : 0));
    }
    if (firstPartial) partial(firstPartial === sc ? sc : firstPartial, true);
    contained.forEach(function (n) { frag.appendChild(mode ? n : n.cloneNode(true)); });
    if (lastPartial) partial(lastPartial === ec ? ec : lastPartial, false);
    if (mode) { this._sc = this._ec = newNode; this._so = this._eo = newOffset; }
    return mode === 2 ? null : frag;
  }
  cloneContents() { return this._contents(0); }
  extractContents() { return this._contents(1); }
  deleteContents() { this._contents(2); }
  insertNode(node) {
    var sc = this._sc, so = this._so;
    if (sc.nodeType === 8 || sc.nodeType === 7 || (sc.nodeType === 3 && !sc.parentNode) || sc === node) throw domError('HierarchyRequestError', 'The node cannot be inserted there.');
    var ref = sc.nodeType === 3 ? sc : sc.childNodes[so] || null, parent = ref ? ref.parentNode : sc;
    if (sc.nodeType === 3) { ref = sc.splitText(so); parent = ref.parentNode; }
    if (node === ref) ref = ref.nextSibling;
    if (node.parentNode) node.remove();
    var newOffset = (ref ? indexOf(ref) : nodeLength(parent)) + (node.nodeType === 11 ? node.childNodes.length : 1);
    parent.insertBefore(node, ref);
    if (this.collapsed) { this._ec = parent; this._eo = newOffset; }
  }
  surroundContents(newParent) {
    if (newParent.nodeType === 9 || newParent.nodeType === 10 || newParent.nodeType === 11) throw domError('InvalidNodeTypeError', 'The node cannot surround the contents.');
    var f = this.extractContents();
    while (newParent.firstChild) newParent.firstChild.remove();
    this.insertNode(newParent);
    newParent.appendChild(f);
    this.selectNode(newParent);
  }
  createContextualFragment(html) {
    var ctx = this._sc.nodeType === 1 ? this._sc : this._sc.parentElement;
    var t = document.createElement(ctx && ctx.localName !== 'html' ? ctx.localName : 'body');
    t.innerHTML = html;
    var f = document.createDocumentFragment();
    while (t.firstChild) f.appendChild(t.firstChild);
    return f;
  }
  // the boxes of what it holds (CSSOM View 10): of each element it selects whose parent it does not, the element's
  // boxes; of each text node it selects some of, the boxes of that part as laid out (a collapsed range in text: the
  // caret's place, zero wide)
  getClientRects() {
    var rects = [], self = this, root = this.commonAncestorContainer;
    var selected = function (n) {  // (wholly inside the range)
      var p = n.parentNode;
      if (!p) return false;
      var i = indexOf(n);
      return comparePoints(self.startContainer, self.startOffset, p, i) <= 0 && comparePoints(p, i + 1, self.endContainer, self.endOffset) <= 0;
    };
    var walker = document.createTreeWalker(root, NodeFilter.SHOW_ELEMENT | NodeFilter.SHOW_TEXT);
    for (var n = walker.currentNode; n; n = walker.nextNode()) {
      if (n.nodeType === 3) {
        if (n !== this.startContainer && n !== this.endContainer && !selected(n)) continue;
        var from = n === this.startContainer ? this.startOffset : 0, to = n === this.endContainer ? this.endOffset : n.length;
        var r = textRects(n, from, to);
        for (var i = 0; i + 3 < r.length; i += 4) rects.push(new DOMRect(r[i], r[i + 1], r[i + 2], r[i + 3]));
      } else if (n !== root && selected(n) && !selected(n.parentNode)) {
        Array.prototype.forEach.call(n.getClientRects(), function (x) { rects.push(x); });
      }
    }
    return rects;
  }
  getBoundingClientRect() {
    var rs = this.getClientRects(), l = Infinity, t = Infinity, r = -Infinity, b = -Infinity;
    for (var x of rs) { l = Math.min(l, x.left); t = Math.min(t, x.top); r = Math.max(r, x.right); b = Math.max(b, x.bottom); }
    return rs.length ? new DOMRect(l, t, r - l, b - t) : new DOMRect(0, 0, 0, 0);
  }
}
var textRects = G.__textRects, lineMove = G.__lineMove; delete G.__textRects; delete G.__lineMove;
Range.START_TO_START = 0; Range.START_TO_END = 1; Range.END_TO_END = 2; Range.END_TO_START = 3;
['START_TO_START', 'START_TO_END', 'END_TO_END', 'END_TO_START'].forEach(function (k) { Range.prototype[k] = Range[k]; });
G.AbstractRange = AbstractRange; G.StaticRange = StaticRange; G.Range = Range;
)JS"
R"JS(
// ---- Selection (Selection API 2): the document's one selection, which the browser keeps (the user's too) and
// paints; it holds one range, from its anchor to its focus. A change queues a selectionchange at the document.
var selectionNative = G.__selection;
delete G.__selection;
// Its range (2.?: the selection's range) is one live Range, kept while it spans the selection's points (a change to the
// tree moves both alike): the one given to addRange(), or one made for it; a change to that range moves the selection,
// forward. The Selection's own methods give it a new range.
var selectionKey = {}, documentSelection = null, selectionRange = null;
function selectionChange() {
  if (selectionChange.queued) return;
  selectionChange.queued = true;
  setTimeout(function () { selectionChange.queued = false; browserDispatch(document, new Event('selectionchange')); }, 0);
}
function setSelection(an, ao, fn, fo) { selectionRange = null; selectionNative.set(an, ao, fn, fo); selectionChange(); }
function selectionFollows(r) { if (r === selectionRange) { selectionNative.set(r._sc, r._so, r._ec, r._eo); selectionChange(); } }
class Selection {
  constructor(key) { if (key !== selectionKey) throw new TypeError('Illegal constructor'); }
  get anchorNode() { var s = selectionNative.get(); return s ? s[0] : null; }
  get anchorOffset() { var s = selectionNative.get(); return s ? s[1] : 0; }
  get focusNode() { var s = selectionNative.get(); return s ? s[2] : null; }
  get focusOffset() { var s = selectionNative.get(); return s ? s[3] : 0; }
  get isCollapsed() { var s = selectionNative.get(); return !s || (s[0] === s[2] && s[1] === s[3]); }
  get rangeCount() { return selectionNative.get() ? 1 : 0; }
  get type() { var s = selectionNative.get(); return !s ? 'None' : s[0] === s[2] && s[1] === s[3] ? 'Caret' : 'Range'; }
  get direction() {
    var s = selectionNative.get();
    return !s || (s[0] === s[2] && s[1] === s[3]) ? 'none' : comparePoints(s[0], s[1], s[2], s[3]) < 0 ? 'forward' : 'backward';
  }
  getRangeAt(index) {
    var s = selectionNative.get();
    if (!s || index >>> 0 !== 0) throw new DOMException("Failed to execute 'getRangeAt' on 'Selection': " + (index >>> 0) + " is not a valid index.", 'IndexSizeError');
    var forward = comparePoints(s[0], s[1], s[2], s[3]) <= 0, sc = forward ? s[0] : s[2], so = forward ? s[1] : s[3], ec = forward ? s[2] : s[0], eo = forward ? s[3] : s[1];
    var r = selectionRange;
    if (!r || r._sc !== sc || r._so !== so || r._ec !== ec || r._eo !== eo) {
      r = new Range();
      r.setStart(sc, so);
      r.setEnd(ec, eo);
      selectionRange = r;
    }
    return r;
  }
  addRange(range) {
    if (!(range instanceof Range)) throw new TypeError("Failed to execute 'addRange' on 'Selection': parameter 1 is not of type 'Range'.");
    if (this.rangeCount) return;  // (one range only, as in other browsers)
    setSelection(range.startContainer, range.startOffset, range.endContainer, range.endOffset);
    selectionRange = range;
  }
  removeRange(range) {
    if (this.rangeCount && range === this.getRangeAt(0)) this.removeAllRanges();
    else throw new DOMException("Failed to execute 'removeRange' on 'Selection': The given range isn't in document.", 'NotFoundError');
  }
  removeAllRanges() { if (this.rangeCount) setSelection(null, 0, null, 0); }
  empty() { this.removeAllRanges(); }
  collapse(node, offset) {
    if (node === null) return this.removeAllRanges();
    offset = offset === undefined ? 0 : offset >>> 0;
    checkPoint(node, offset);
    setSelection(node, offset, node, offset);
  }
  setPosition(node, offset) { this.collapse(node, offset); }
  collapseToStart() {
    if (!this.rangeCount) throw new DOMException("Failed to execute 'collapseToStart' on 'Selection': there is no selection.", 'InvalidStateError');
    var r = this.getRangeAt(0); setSelection(r.startContainer, r.startOffset, r.startContainer, r.startOffset);
  }
  collapseToEnd() {
    if (!this.rangeCount) throw new DOMException("Failed to execute 'collapseToEnd' on 'Selection': there is no selection.", 'InvalidStateError');
    var r = this.getRangeAt(0); setSelection(r.endContainer, r.endOffset, r.endContainer, r.endOffset);
  }
  extend(node, offset) {
    var s = selectionNative.get();
    if (!s) throw new DOMException("Failed to execute 'extend' on 'Selection': This Selection object doesn't have any Ranges.", 'InvalidStateError');
    offset = offset === undefined ? 0 : offset >>> 0;
    checkPoint(node, offset);
    setSelection(s[0], s[1], node, offset);
  }
  setBaseAndExtent(anchorNode, anchorOffset, focusNode, focusOffset) {
    anchorOffset = anchorOffset >>> 0; focusOffset = focusOffset >>> 0;
    checkPoint(anchorNode, anchorOffset); checkPoint(focusNode, focusOffset);
    setSelection(anchorNode, anchorOffset, focusNode, focusOffset);
  }
  selectAllChildren(node) {
    if (node.nodeType === 10) throw new DOMException("Failed to execute 'selectAllChildren' on 'Selection': The node provided is of type 'DocumentType'.", 'InvalidNodeTypeError');
    setSelection(node, 0, node, node.childNodes.length);
  }
  deleteFromDocument() { if (this.rangeCount) this.getRangeAt(0).deleteContents(); }
  containsNode(node, allowPartial) {
    if (!this.rangeCount) return false;
    var r = this.getRangeAt(0), parent = node.parentNode;
    if (!parent) return false;
    var i = indexOf(node), before = comparePoints(r.startContainer, r.startOffset, parent, i), after = comparePoints(parent, i + 1, r.endContainer, r.endOffset);
    if (allowPartial) return comparePoints(r.startContainer, r.startOffset, parent, i + 1) < 0 && comparePoints(parent, i, r.endContainer, r.endOffset) < 0;
    return before <= 0 && after <= 0;
  }
  // modify() (Selection API 2, a draft): the focus moved, or the caret, by a character, a word (as Ctrl with the arrows
  // moves it), a line (up or down at its column, as the browser lays the lines out; from the first or last line to its
  // start or end), a sentence (to the next or previous of ICU's sentence boundaries in its block), or to its line's,
  // sentence's, paragraph's or the document's start or end; left and right by the text's direction.
  modify(alter, direction, granularity) {
    alter = String(alter).toLowerCase(); direction = String(direction).toLowerCase(); granularity = String(granularity).toLowerCase();
    if (!this.rangeCount || (alter !== 'move' && alter !== 'extend')) return;
    var node = this.focusNode, offset = this.focusOffset, host = editingHost(node) || document.body;
    if (!host || !host.contains(node)) return;
    var el = node.nodeType === 1 ? node : node.parentNode, rtl = getComputedStyle(el).direction === 'rtl';
    var back = direction === 'backward' || (direction === 'left' && !rtl) || (direction === 'right' && rtl);
    if (!back && direction !== 'forward' && direction !== 'left' && direction !== 'right') return;
    var to = null;
    var shown = function (n) {  // (content: text, a <br> or a picture, not inside an element that is not rendered, as a script)
      if (n.nodeType === 1 && n.nodeName !== 'BR' && n.nodeName !== 'IMG') return false;
      for (var e = n.parentNode; e && e !== host; e = e.parentNode) if (e.nodeType === 1 && getComputedStyle(e).display === 'none') return false;
      return true;
    };
    var edge = function (box) {  // (its first or last place in text that shows, else its own start or end)
      var leaf = back ? leafAfter(box, 0, host) : leafBefore(box, box.childNodes.length, host);
      while (leaf && !shown(leaf)) leaf = back ? leafAfter(leaf, leaf.nodeType === 3 ? leaf.length : 0, host) : leafBefore(leaf, 0, host);
      if (!leaf || !box.contains(leaf)) return [box, back ? 0 : box.childNodes.length];
      if (leaf.nodeType === 3) return [leaf, back ? 0 : leaf.length];
      return [leaf.parentNode, indexOf(leaf) + (back ? 0 : 1)];
    };
    var sentence = function (inside) {  // (inside: to the current sentence's own start or end)
      var box = blockOf(node, host) || host, texts = [], all = '', here = -1, w = document.createTreeWalker(box, NodeFilter.SHOW_TEXT);
      for (var t = w.nextNode(); t; t = w.nextNode()) {
        if (!shown(t)) continue;
        if (here < 0 && (t === node || comparePoints(t, 0, node, offset) >= 0)) here = all.length + (t === node ? offset : 0);
        texts.push([t, all.length]);
        all += t.data;
      }
      if (!texts.length) return null;
      if (here < 0) here = all.length;
      var marks = [0];
      for (var seg of new Intl.Segmenter(undefined, { granularity: 'sentence' }).segment(all)) marks.push(seg.index + seg.segment.length);
      var g = back ? marks.filter(function (m) { return inside ? m <= here : m < here; }).pop()
                   : marks.filter(function (m) { return m > here; })[0];
      if (g === undefined) g = back ? 0 : all.length;
      for (var i = texts.length - 1; i >= 0; i--) if (texts[i][1] <= g) return [texts[i][0], Math.min(g - texts[i][1], texts[i][0].length)];
      return null;
    };
    if (granularity === 'character') to = editMove({ focusNode: node, focusOffset: offset }, host, back ? 'left' : 'right');
    else if (granularity === 'line' || granularity === 'lineboundary') to = lineMove(node, offset, granularity === 'line' ? (back ? 0 : 1) : (back ? 2 : 3));
    else if (granularity === 'sentence' || granularity === 'sentenceboundary') to = sentence(granularity === 'sentenceboundary');
    else if (granularity === 'word') to = wordMove([node, offset], host, back);
    else if (granularity === 'paragraphboundary') to = edge(blockOf(node, host) || host);
    else if (granularity === 'documentboundary') to = edge(host);
    if (!to) return;
    to = inText(to);
    if (alter === 'move') this.collapse(to[0], to[1]);
    else this.extend(to[0], to[1]);
  }
  // the range's text, less what cannot be selected (CSS UI 4, 6.2: user-select's used value none), as other engines
  // give it
  toString() {
    if (!this.rangeCount) return '';
    var r = this.getRangeAt(0), out = '';
    var unselectable = function (t) {
      for (var e = t.parentNode; e && e.nodeType === 1; e = e.parentNode) {
        var v = getComputedStyle(e).userSelect;
        if (v !== 'auto') return v === 'none';
      }
      return false;
    };
    var visit = function (n) {
      if (n.nodeType === 3) {
        if (!r.intersectsNode(n) || unselectable(n)) return;
        out += n.data.slice(n === r.startContainer ? r.startOffset : 0, n === r.endContainer ? r.endOffset : n.data.length);
        return;
      }
      for (var c = n.firstChild; c; c = c.nextSibling) visit(c);
    };
    visit(r.commonAncestorContainer);
    return out;
  }
}
G.Selection = Selection;
G.getSelection = Document.prototype.getSelection = function getSelection() {
  if (!documentSelection) documentSelection = new Selection(selectionKey);
  return documentSelection;
};
Document.prototype.createRange = function () { return new Range(); };
)JS"
R"JS(
// ---- Web Animations (W3C Web Animations 1): Animation, KeyframeEffect, the document timeline, element.animate().
// Each frame the animations of an element are sampled here and their values go to the animation origin of its
// cascade (__animStyle), so any property animates and getComputedStyle sees it. Values interpolate when their
// numbers line up (lengths, numbers, colours, transforms with the same functions), and flip at the midpoint otherwise.
var animStyle = G.__animStyle;
delete G.__animStyle;
var animKey = {}, liveAnimations = [], animFrame = 0;
function cssProp(name) { return name === 'cssFloat' ? 'float' : name === 'cssOffset' ? 'offset' : name.replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); }); }
function parseEasing(e) {
  e = String(e === undefined ? 'linear' : e).trim();
  var bez = function (x1, y1, x2, y2) {
    return function (t) {
      if (t <= 0 || t >= 1) return t;
      var lo = 0, hi = 1, u = t;
      for (var i = 0; i < 40; i++) {
        u = (lo + hi) / 2;
        var x = 3 * (1 - u) * (1 - u) * u * x1 + 3 * (1 - u) * u * u * x2 + u * u * u;
        if (x < t) lo = u; else hi = u;
      }
      return 3 * (1 - u) * (1 - u) * u * y1 + 3 * (1 - u) * u * u * y2 + u * u * u;
    };
  };
  var named = { linear: function (t) { return t; }, ease: bez(0.25, 0.1, 0.25, 1), 'ease-in': bez(0.42, 0, 1, 1), 'ease-out': bez(0, 0, 0.58, 1), 'ease-in-out': bez(0.42, 0, 0.58, 1),
    'step-start': function (t) { return t > 0 ? 1 : 0; }, 'step-end': function (t) { return t >= 1 ? 1 : 0; } };
  if (named[e]) return named[e];
  var m = /^cubic-bezier\(\s*([-\d.e]+)\s*,\s*([-\d.e]+)\s*,\s*([-\d.e]+)\s*,\s*([-\d.e]+)\s*\)$/.exec(e);
  if (m && +m[1] >= 0 && +m[1] <= 1 && +m[3] >= 0 && +m[3] <= 1) return bez(+m[1], +m[2], +m[3], +m[4]);
  m = /^steps\(\s*(\d+)\s*(?:,\s*(jump-start|jump-end|jump-none|jump-both|start|end)\s*)?\)$/.exec(e);
  if (m && +m[1] > 0) {
    var n = +m[1], pos = m[2] || 'end';
    if (pos === 'jump-none' && n < 2) throw new TypeError("'" + e + "' is not a valid value for easing");
    return function (t) {
      var jumps = pos === 'jump-none' ? n - 1 : pos === 'jump-both' ? n + 1 : n;
      var step = Math.floor(t * n) + (pos === 'start' || pos === 'jump-start' || pos === 'jump-both' ? 1 : 0);
      if (t >= 0 && step < 0) step = 0;
      if (t <= 1 && step > jumps) step = jumps;
      return step / jumps;
    };
  }
  throw new TypeError("'" + e + "' is not a valid value for easing");
}
// a value's numbers and what lies between them: two values interpolate when the rest is the same
function valueShape(v) {
  v = String(v);
  if (/^(#|rgb|hsl|hwb|lab|lch|oklab|oklch|color\()/i.test(v.trim()) || /^[a-z]+$/i.test(v.trim())) {
    var c = colorCanvas();
    if (c) { c.fillStyle = '#010203'; c.fillStyle = v; if (c.fillStyle !== '#010203' || /^#010203$/i.test(v.trim())) v = rgbaOf(c.fillStyle); }
  }
  var nums = [], rest = String(v).replace(/-?(\d+\.?\d*|\.\d+)(e[-+]?\d+)?/gi, function (n) { nums.push(+n); return '\u0000'; });
  return { text: v, nums: nums, rest: rest };
}
var colorCtx;
function colorCanvas() { if (colorCtx === undefined) { try { colorCtx = document.createElement('canvas').getContext('2d'); } catch (e) { colorCtx = null; } } return colorCtx; }
function rgbaOf(s) {
  if (s[0] === '#') return 'rgba(' + parseInt(s.slice(1, 3), 16) + ', ' + parseInt(s.slice(3, 5), 16) + ', ' + parseInt(s.slice(5, 7), 16) + ', 1)';
  return s.replace(/^rgb\(/, 'rgba(').replace(/\)$/, s.indexOf('rgba') === 0 ? ')' : ', 1)');
}
function interpolate(a, b, p) {
  if (a.rest !== b.rest || a.nums.length !== b.nums.length) return p < 0.5 ? a.text : b.text;
  var i = 0, colour = /^rgba\(/.test(a.rest);
  return a.rest.replace(/\u0000/g, function () {
    var v = a.nums[i] + (b.nums[i] - a.nums[i]) * p;
    if (colour && i < 3) v = Math.round(Math.min(255, Math.max(0, v)));
    if (colour && i === 3) v = Math.min(1, Math.max(0, v));
    i++;
    return String(Math.round(v * 10000) / 10000);
  });
}
// processing a keyframes argument (Web Animations 1, 5.10.3): a list of keyframes, or an object of lists
function normalizeKeyframes(input) {
  if (input === null || input === undefined) return [];
  if (typeof input !== 'object') throw new TypeError("Failed to execute 'animate' on 'Element': The provided value is not of type '(sequence<object> or object)'.");
  var frames = [];
  if (typeof input[Symbol.iterator] === 'function') {
    for (var kf of input) {
      if (kf === null || typeof kf !== 'object') throw new TypeError('Keyframes must be objects.');
      var f = { offset: kf.offset === undefined || kf.offset === null ? null : +kf.offset, easing: kf.easing === undefined ? 'linear' : String(kf.easing), composite: kf.composite || 'auto', props: {} };
      for (var k of Object.keys(kf)) if (k !== 'offset' && k !== 'easing' && k !== 'composite') f.props[k] = String(kf[k]);
      frames.push(f);
    }
  } else {
    var lists = {}, count = 0;
    for (var p of Object.keys(input)) {
      if (p === 'offset' || p === 'easing' || p === 'composite') continue;
      var vals = Array.isArray(input[p]) ? input[p] : [input[p]];
      lists[p] = vals;
      count = Math.max(count, vals.length);
    }
    for (var p2 in lists) {
      var vs = lists[p2];
      vs.forEach(function (v, i) {
        var off = vs.length === 1 ? 1 : i / (vs.length - 1);
        var fr = frames.find(function (x) { return x.computed === off; });
        if (!fr) { fr = { offset: null, computed: off, easing: 'linear', composite: 'auto', props: {} }; frames.push(fr); }
        fr.props[p2] = String(v);
      });
    }
    frames.sort(function (a, b) { return a.computed - b.computed; });
    frames.forEach(function (f) { f.offset = f.computed; delete f.computed; });
  }
  var last = -Infinity;
  for (var fr2 of frames) {
    if (fr2.offset !== null) {
      if (!(fr2.offset >= 0 && fr2.offset <= 1)) throw new TypeError('Offsets must be null or values in the range [0,1].');
      if (fr2.offset < last) throw new TypeError('Offsets must be monotonically non-decreasing.');
      last = fr2.offset;
    }
    parseEasing(fr2.easing);
  }
  return frames;
}
// computed keyframe offsets (5.4.4): the first at 0 and the last at 1 when missing, the others spaced evenly
function computedOffsets(frames) {
  var offs = frames.map(function (f) { return f.offset; });
  if (offs.length > 1 && offs[0] === null) offs[0] = 0;
  if (offs.length && offs[offs.length - 1] === null) offs[offs.length - 1] = 1;
  for (var i = 0; i < offs.length;) {
    if (offs[i] !== null) { i++; continue; }
    var j = i; while (offs[j] === null) j++;
    var a = offs[i - 1], b = offs[j];
    for (var k = i; k < j; k++) offs[k] = a + (b - a) * (k - i + 1) / (j - i + 1);
    i = j;
  }
  return offs;
}
function timingOf(options) {
  var t = { delay: 0, endDelay: 0, fill: 'auto', iterationStart: 0, iterations: 1, duration: 'auto', direction: 'normal', easing: 'linear' };
  if (typeof options === 'number') t.duration = options;
  else if (options && typeof options === 'object') for (var k in t) if (options[k] !== undefined) t[k] = options[k];
  if (typeof t.duration === 'number' && (t.duration < 0 || isNaN(t.duration))) throw new TypeError("Failed to execute 'animate' on 'Element': duration must be non-negative or auto.");
  if (t.iterations < 0 || isNaN(t.iterations)) throw new TypeError("Failed to execute 'animate' on 'Element': iterationCount must be non-negative.");
  parseEasing(t.easing);
  return t;
}
)JS"
R"JS(
class AnimationEffect {
  constructor(key) { if (key !== animKey) throw new TypeError('Illegal constructor'); }
  getTiming() { var t = this._timing; return { delay: t.delay, endDelay: t.endDelay, fill: t.fill, iterationStart: t.iterationStart, iterations: t.iterations, duration: t.duration, direction: t.direction, easing: t.easing }; }
  updateTiming(t) { var n = timingOf(Object.assign(this.getTiming(), t || {})); this._timing = n; if (this._animation) this._animation._update(); }
  // the computed timing (Web Animations 1, 4.5 and 4.8) at the local time of its animation
  getComputedTiming() {
    var t = this._timing, dur = t.duration === 'auto' ? 0 : +t.duration, iterations = t.iterations;
    var active = dur * iterations, end = Math.max(t.delay + active + t.endDelay, 0);
    var local = this._animation ? this._animation.currentTime : null;
    var out = { delay: t.delay, endDelay: t.endDelay, fill: t.fill === 'auto' ? 'none' : t.fill, iterationStart: t.iterationStart, iterations: iterations,
                duration: dur, direction: t.direction, easing: t.easing, activeDuration: active, endTime: end, localTime: local, progress: null, currentIteration: null };
    if (local === null) return out;
    var before = local < Math.min(t.delay, end), after = local >= Math.min(t.delay + active, end);
    var fill = out.fill, activeTime;
    if (before) { if (fill !== 'backwards' && fill !== 'both') return out; activeTime = 0; }
    else if (after) { if (fill !== 'forwards' && fill !== 'both') return out; activeTime = Math.max(Math.min(local - t.delay, active), 0); }
    else activeTime = local - t.delay;
    var overall = dur === 0 ? (after ? iterations + t.iterationStart : t.iterationStart) : activeTime / dur + t.iterationStart;
    var simple = (overall === Infinity ? t.iterationStart % 1 : overall % 1);
    if (simple === 0 && (after || (dur !== 0 && activeTime === active)) && iterations !== 0 && (activeTime !== 0 || dur === 0)) simple = 1;
    var iteration = after && iterations === Infinity ? Infinity : simple === 1 ? Math.floor(overall) - 1 : Math.floor(overall);
    var forwards = t.direction === 'normal' || (t.direction === 'alternate' && iteration % 2 === 0) || (t.direction === 'alternate-reverse' && iteration % 2 === 1);
    var directed = forwards ? simple : 1 - simple;
    out.progress = parseEasing(t.easing)(directed);
    out.currentIteration = iteration;
    return out;
  }
}
class KeyframeEffect extends AnimationEffect {
  constructor(target, keyframes, options) {
    super(animKey);
    if (target instanceof KeyframeEffect) { var src = target; target = src._target; keyframes = src.getKeyframes(); options = src.getTiming(); }
    if (target !== null && !(target instanceof Element)) throw new TypeError("Failed to construct 'KeyframeEffect': parameter 1 is not of type 'Element'.");
    this._target = target;
    this._frames = normalizeKeyframes(keyframes);
    this._timing = timingOf(options);
    this._animation = null;
    this.composite = options && options.composite || 'replace';
  }
  get target() { return this._target; }
  set target(t) { var a = this._animation; if (a) a._clear(); this._target = t; if (a) a._update(); }
  get pseudoElement() { return null; }
  getKeyframes() {
    var offs = computedOffsets(this._frames);
    return this._frames.map(function (f, i) { var o = { offset: f.offset, computedOffset: offs[i], easing: f.easing, composite: f.composite }; for (var k in f.props) o[k] = f.props[k]; return o; });
  }
  setKeyframes(kf) { this._frames = normalizeKeyframes(kf); if (this._animation) this._animation._update(); }
  // the values its keyframes give at a progress (5.4.4: the keyframes around it, with the first and last kept
  // apart; a missing end keyframe is the underlying value)
  _sample(progress) {
    var target = this._target, offs = computedOffsets(this._frames), out = [];
    if (!target || progress === null) return out;
    var props = new Set();
    this._frames.forEach(function (f) { for (var k in f.props) props.add(k); });
    for (var p of props) {
      var list = [];
      this._frames.forEach(function (f, i) { if (p in f.props) list.push({ off: offs[i], value: f.props[p], easing: f.easing }); });
      var name = cssProp(p), under = null;
      var underlying = function () { if (under === null) under = getComputedStyle(target).getPropertyValue(name); return under; };
      if (!list.length || list[0].off !== 0) list.unshift({ off: 0, value: underlying(), easing: 'linear' });
      if (list[list.length - 1].off !== 1) list.push({ off: 1, value: underlying(), easing: 'linear' });
      var a = list[0], b = list[list.length - 1];
      if (progress < 0) { a = list[0]; b = list[1]; }
      else if (progress >= 1) { a = list[list.length - 2]; b = list[list.length - 1]; if (progress === 1) { out.push([name, b.value]); continue; } }
      else for (var i = 0; i + 1 < list.length; i++) if (list[i].off <= progress && progress < list[i + 1].off) { a = list[i]; b = list[i + 1]; break; }
      var span = b.off - a.off, local = span === 0 ? 0 : (progress - a.off) / span;
      out.push([name, interpolate(valueShape(a.value), valueShape(b.value), parseEasing(a.easing)(local))]);
    }
    return out;
  }
}
class AnimationTimeline {
  constructor(key) { if (key !== animKey) throw new TypeError('Illegal constructor'); }
  get currentTime() { return performance.now(); }
}
class DocumentTimeline extends AnimationTimeline {
  constructor(options) { super(animKey); this._origin = options && options.originTime ? +options.originTime : 0; }
  get currentTime() { return performance.now() - this._origin; }
}
var documentTimeline = new DocumentTimeline();
class AnimationPlaybackEvent extends Event {
  constructor(type, init) {
    super(type, init);
    Object.defineProperty(this, 'currentTime', { value: init && init.currentTime !== undefined ? init.currentTime : null, enumerable: true });
    Object.defineProperty(this, 'timelineTime', { value: init && init.timelineTime !== undefined ? init.timelineTime : null, enumerable: true });
  }
}
var animationIds = 0;
class Animation extends EventTarget {
  constructor(effect, timeline) {
    super();
    this._effect = effect || null;
    if (this._effect) this._effect._animation = this;
    this._timeline = timeline === undefined ? documentTimeline : timeline;
    this._startTime = null; this._holdTime = null; this._rate = 1; this._pendingPlay = false; this._pendingPause = false;
    this._state = 'idle'; this._done = false;
    this.id = ''; this.onfinish = null; this.oncancel = null; this.onremove = null;
    this._newPromises();
    this._order = ++animationIds;
  }
  _newPromises() {
    var self = this;
    this._ready = new Promise(function (res) { self._resolveReady = res; });
    this._finished = new Promise(function (res, rej) { self._resolveFinished = res; self._rejectFinished = rej; });
    this._finished.catch(function () {});
  }
  get effect() { return this._effect; }
  set effect(e) { if (this._effect) { this._clear(); this._effect._animation = null; } this._effect = e; if (e) e._animation = this; this._update(); }
  get timeline() { return this._timeline; }
  get ready() { return this._ready; }
  get finished() { return this._finished; }
  get playbackRate() { return this._rate; }
  set playbackRate(r) { var t = this.currentTime; this._rate = +r; if (t !== null) this.currentTime = t; }
  updatePlaybackRate(r) { this.playbackRate = r; }
  get startTime() { return this._startTime; }
  set startTime(t) { this._startTime = t === null ? null : +t; if (t !== null) this._holdTime = null; this._update(); }
  get currentTime() {
    if (this._holdTime !== null) return this._holdTime;
    if (this._startTime === null || !this._timeline) return null;
    return (this._timeline.currentTime - this._startTime) * this._rate;
  }
  set currentTime(t) {
    if (t === null) { if (this._startTime !== null || this._holdTime !== null) throw new TypeError("Failed to set the 'currentTime' property on 'Animation': currentTime may not be changed from resolved to unresolved"); return; }
    t = +t;
    if (this._holdTime !== null || this._startTime === null || this._rate === 0) this._holdTime = t;
    else this._startTime = this._timeline.currentTime - t / this._rate;
    this._done = false;
    this._update();
  }
  get pending() { return this._pendingPlay || this._pendingPause; }
  get replaceState() { return 'active'; }
  _end() { return this._effect ? this._effect.getComputedTiming().endTime : 0; }
  get playState() {
    var t = this.currentTime;
    if (t === null && this._startTime === null && !this._pendingPlay) return 'idle';
    if (this._pendingPause || (this._startTime === null && !this._pendingPlay)) return 'paused';
    if (t !== null && ((this._rate > 0 && t >= this._end()) || (this._rate < 0 && t <= 0))) return 'finished';
    return 'running';
  }
  play() {
    var t = this.currentTime, end = this._end();
    if (this._rate > 0 && (t === null || t < 0 || t >= end)) this._holdTime = 0;
    else if (this._rate < 0 && (t === null || t <= 0 || t > end)) {
      if (end === Infinity) throw new DOMException("Failed to execute 'play' on 'Animation': Cannot play reversed Animation with infinite target effect end.", 'InvalidStateError');
      this._holdTime = end;
    } else if (t === null) this._holdTime = 0;
    if (this._holdTime !== null) this._startTime = null;
    this._pendingPause = false;
    this._pendingPlay = true;
    this._done = false;
    track(this);
    var self = this;
    requestAnimationFrame(function () { self._commitPending(); });
    this._update();
  }
  pause() {
    if (this.playState === 'paused' && !this._pendingPlay) return;
    var t = this.currentTime;
    if (t === null) {
      if (this._rate >= 0) this._holdTime = 0;
      else { var end = this._end(); if (end === Infinity) throw new DOMException("Failed to execute 'pause' on 'Animation': Cannot pause, Animation has infinite target effect end.", 'InvalidStateError'); this._holdTime = end; }
    }
    this._pendingPlay = false;
    this._pendingPause = true;
    track(this);
    var self = this;
    requestAnimationFrame(function () { self._commitPending(); });
    this._update();
  }
  _commitPending() {
    if (this._pendingPlay) {
      this._pendingPlay = false;
      if (this._holdTime !== null) { this._startTime = this._timeline.currentTime - this._holdTime / (this._rate || 1); if (this._rate !== 0) this._holdTime = null; }
      this._resolveReady(this);
    } else if (this._pendingPause) {
      this._pendingPause = false;
      if (this._startTime !== null && this._holdTime === null) this._holdTime = (this._timeline.currentTime - this._startTime) * this._rate;
      this._startTime = null;
      this._resolveReady(this);
    }
    this._update();
  }
  reverse() { this._rate = -this._rate; this.play(); }
  finish() {
    if (this._rate === 0 || (this._rate > 0 && this._end() === Infinity)) throw new DOMException("Failed to execute 'finish' on 'Animation': Cannot finish Animation with an infinite target effect end.", 'InvalidStateError');
    var limit = this._rate > 0 ? this._end() : 0;
    this._holdTime = limit;
    if (this._timeline) { this._startTime = this._timeline.currentTime - limit / this._rate; this._holdTime = null; }
    if (this._pendingPause && this._startTime !== null) { this._holdTime = null; this._pendingPause = false; this._resolveReady(this); }
    if (this._pendingPlay) { this._pendingPlay = false; this._resolveReady(this); }
    this._update(true);
  }
  cancel() {
    if (this.playState !== 'idle') {
      this._rejectFinished(new DOMException('The user aborted a request.', 'AbortError'));
      this._newPromises();
      var self = this;
      setTimeout(function () { var e = new AnimationPlaybackEvent('cancel', { timelineTime: self._timeline ? self._timeline.currentTime : null }); browserDispatch(self, e); }, 0);
    }
    this._holdTime = null; this._startTime = null; this._pendingPlay = this._pendingPause = false; this._done = false;
    this._clear();
    untrack(this);
  }
  persist() {}
  commitStyles() {
    var t = this._effect && this._effect._target;
    if (!t) return;
    for (var pair of this._effect._sample(this._effect.getComputedTiming().progress)) t.style.setProperty(pair[0], pair[1]);
  }
  _clear() { if (this._effect && this._effect._target) applyAnimations(this._effect._target); }
  // after a change or a frame: the values its effect gives now, and the finish steps when it reached its end
  _update(sync) {
    // updating the finished state (4.4.17): past its end, a playing animation holds there
    var now = this.currentTime, end = this._end();
    if (!this.pending && this._startTime !== null && now !== null) {
      if (this._rate > 0 && now >= end) this._holdTime = end;
      else if (this._rate < 0 && now <= 0) this._holdTime = 0;
    }
    if (this._effect && this._effect._target) applyAnimations(this._effect._target);
    var state = this.playState;
    if (state === 'finished' && !this._done && !this.pending) {
      this._done = true;
      var self = this, fire = function () {
        if (self.playState !== 'finished') { self._done = false; return; }
        self._resolveFinished(self);
        var e = new AnimationPlaybackEvent('finish', { currentTime: self.currentTime, timelineTime: self._timeline ? self._timeline.currentTime : null });
        browserDispatch(self, e);
        var fill = self._effect ? self._effect.getComputedTiming().fill : 'none';
        if (fill !== 'forwards' && fill !== 'both') untrack(self);
      };
      if (sync) fire(); else Promise.resolve().then(fire);
    } else if (state !== 'finished') this._done = false;
  }
}
// the animations of each element, in the order they were made: later ones over earlier ones (replace)
function applyAnimations(el) {
  var values = new Map();
  for (var a of liveAnimations)
    if (a._effect && a._effect._target === el && a.playState !== 'idle')
      for (var pair of a._effect._sample(a._effect.getComputedTiming().progress)) values.set(pair[0], pair[1]);
  animStyle(el, values.size ? Array.from(values) : null);
}
function track(a) { if (liveAnimations.indexOf(a) < 0) liveAnimations.push(a); scheduleAnimationFrame(); }
function untrack(a) { var i = liveAnimations.indexOf(a); if (i >= 0) liveAnimations.splice(i, 1); }
function scheduleAnimationFrame() {
  if (animFrame) return;
  animFrame = requestAnimationFrame(function tick() {
    animFrame = 0;
    var running = false;
    for (var a of liveAnimations.slice()) {
      var s = a.playState;
      if (s === 'running' || a.pending) running = true;
      a._update();
    }
    if (running) scheduleAnimationFrame();
  });
}
Element.prototype.animate = function (keyframes, options) {
  var effect = new KeyframeEffect(this, keyframes, options);
  var a = new Animation(effect, documentTimeline);
  if (options && typeof options === 'object' && options.id !== undefined) a.id = String(options.id);
  a.play();
  return a;
};
)JS"
R"JS(
// CSS animations and transitions as Animation objects (CSS Animations 2, CSS Transitions 2): the engine runs them;
// these read where one is (__cssAnims) and pause, play, seek or cancel it (__cssAnimOp). One object per running
// animation, by its id; its finished promise settles at its end event, or rejects when it is cancelled.
var cssAnims = G.__cssAnims, cssAnimOp = G.__cssAnimOp; delete G.__cssAnims; delete G.__cssAnimOp;
var cssAnimationObjects = new Map(), cssAnimKey = {};
function CSSAnimation() { throw new TypeError('Illegal constructor'); }
function CSSTransition() { throw new TypeError('Illegal constructor'); }
CSSAnimation.prototype = Object.create(Animation.prototype, { constructor: { value: CSSAnimation, writable: true, configurable: true } });
CSSTransition.prototype = Object.create(Animation.prototype, { constructor: { value: CSSTransition, writable: true, configurable: true } });
Object.setPrototypeOf(CSSAnimation, Animation); Object.setPrototypeOf(CSSTransition, Animation);
Object.defineProperty(CSSAnimation.prototype, Symbol.toStringTag, { value: 'CSSAnimation', configurable: true });
Object.defineProperty(CSSTransition.prototype, Symbol.toStringTag, { value: 'CSSTransition', configurable: true });
var cssDirections = ['normal', 'reverse', 'alternate', 'alternate-reverse'], cssFills = ['none', 'forwards', 'backwards', 'both'];
function cssAnimationObject(e) {  // e: [element, kind, id, name, current, duration, delay, iterations, direction, fill, paused, easing]
  var o = cssAnimationObjects.get(e[2]);
  if (!o) {
    o = Object.create(e[1] === 0 ? CSSAnimation.prototype : CSSTransition.prototype);
    var settle = {};
    var finished = new Promise(function (resolve, reject) { settle.resolve = resolve; settle.reject = reject; });
    finished.catch(function () {});
    Object.defineProperty(o, '_css', { value: { id: e[2], el: e[0], kind: e[1], name: e[3], finished: finished, settle: settle, idle: false, snap: e } });
    cssAnimationObjects.set(e[2], o);
  }
  o._css.snap = e;
  return o;
}
function cssNow(o) {  // the entry as it is now, or null once the engine has it no more
  var c = o._css;
  if (c.idle) return null;
  var list = cssAnims(c.el, false);
  for (var i = 0; i < list.length; i++) if (list[i][2] === c.id) return (c.snap = list[i]);
  return null;
}
function cssEnd(e) { return e[7] < 0 ? Infinity : e[6] + e[5] * e[7]; }  // (the end of its active time)
function cssRelevant(e) { return e[4] < cssEnd(e) || (e[9] & 1); }  // (current, or in effect after it through its fill)
[CSSAnimation.prototype, CSSTransition.prototype].forEach(function (proto) {
  Object.defineProperties(proto, {
    currentTime: {
      get: function () { var e = cssNow(this); return e ? e[4] : null; },
      set: function (t) { var e = cssNow(this); if (e) cssAnimOp(e[0], e[2], 3, Number(t)); }, enumerable: true, configurable: true },
    startTime: { get: function () { var e = cssNow(this); return !e || e[10] ? null : documentTimeline.currentTime - e[4]; }, enumerable: true, configurable: true },
    playState: {
      get: function () { var e = cssNow(this); return !e ? 'idle' : e[10] ? 'paused' : e[4] >= cssEnd(e) ? 'finished' : 'running'; }, enumerable: true, configurable: true },
    pending: { get: function () { return false; }, enumerable: true, configurable: true },
    ready: { get: function () { return Promise.resolve(this); }, enumerable: true, configurable: true },
    finished: { get: function () { return this._css.finished; }, enumerable: true, configurable: true },
    playbackRate: { get: function () { return 1; }, enumerable: true, configurable: true },
    timeline: { get: function () { return documentTimeline; }, enumerable: true, configurable: true },
    replaceState: { get: function () { return 'active'; }, enumerable: true, configurable: true },
    effect: {
      get: function () {
        var self = this;
        if (this._css.effect) return this._css.effect;
        var effect = Object.create(KeyframeEffect.prototype);
        Object.defineProperties(effect, {
          target: { get: function () { return self._css.el; }, enumerable: true },
          pseudoElement: { value: null },
          getTiming: { value: function () {
            var e = self._css.snap;
            return { delay: e[6], endDelay: 0, fill: cssFills[e[9]], iterationStart: 0, iterations: e[7] < 0 ? Infinity : e[7], duration: e[5], direction: cssDirections[e[8]], easing: e[11] };
          } },
          getComputedTiming: { value: function () {
            var e = cssNow(self) || self._css.snap, t = this.getTiming(), current = cssNow(self) ? e[4] : null;
            var active = e[5] * t.iterations, out = Object.assign(t, { activeDuration: active, endTime: e[6] + active, localTime: current, progress: null, currentIteration: null });
            if (current === null || e[5] <= 0) return out;
            var local = current - e[6];
            if (local < 0 && !(e[9] & 2)) return out;
            if (local >= active && !(e[9] & 1)) return out;
            var into = Math.min(Math.max(local, 0), active), iteration = Math.min(Math.floor(into / e[5]), t.iterations - 1);
            if (!isFinite(iteration)) iteration = Math.floor(into / e[5]);
            var p = (into - iteration * e[5]) / e[5];
            if (local >= active) p = t.iterations % 1 || 1;
            var reverse = e[8] === 1 || (e[8] === 2 && iteration % 2 === 1) || (e[8] === 3 && iteration % 2 === 0);
            out.progress = reverse ? 1 - p : p;
            out.currentIteration = iteration;
            return out;
          } },
          getKeyframes: { value: function () { return []; } }
        });
        return (this._css.effect = effect);
      }, enumerable: true, configurable: true }
  });
  proto.pause = function () { var e = cssNow(this); if (e) cssAnimOp(e[0], e[2], 1, 0); };
  proto.play = function () { var e = cssNow(this); if (e) cssAnimOp(e[0], e[2], 2, 0); };
  proto.finish = function () {
    var e = cssNow(this);
    if (!e) return;
    if (!isFinite(cssEnd(e))) throw new DOMException("Failed to execute 'finish' on 'Animation': Cannot finish Animation with an infinite target effect end.", 'InvalidStateError');
    cssAnimOp(e[0], e[2], 3, cssEnd(e));
  };
  proto.cancel = function () {
    var e = cssNow(this), c = this._css;
    if (!e) return;
    cssAnimOp(e[0], e[2], 0, 0);
    c.idle = true;
    c.settle.reject(new DOMException('The user aborted a request.', 'AbortError'));
    var init = { bubbles: true, elapsedTime: Math.max(0, Math.min(e[4] - e[6], cssEnd(e) - e[6])) / 1000 };
    var event = c.kind === 0 ? new AnimationEvent('animationcancel', Object.assign(init, { animationName: c.name })) : new TransitionEvent('transitioncancel', Object.assign(init, { propertyName: c.name }));
    setTimeout(function () { browserDispatch(e[0], event); }, 0);  // (sent with the next update of the animations)
  };
  proto.reverse = function () { throw new DOMException("Failed to execute 'reverse' on 'Animation': CSS animations and transitions are not reversed here.", 'NotSupportedError'); };
  proto.updatePlaybackRate = function () {};
});
Object.defineProperty(CSSAnimation.prototype, 'animationName', { get: function () { return this._css.name; }, enumerable: true, configurable: true });
Object.defineProperty(CSSTransition.prototype, 'transitionProperty', { get: function () { return this._css.name; }, enumerable: true, configurable: true });
// an end event settles the finished promise of the object for it
['animationend', 'transitionend'].forEach(function (type) {
  document.addEventListener(type, function (ev) {
    cssAnimationObjects.forEach(function (o, id) {
      var c = o._css;
      if (c.el === ev.target && c.name === (type === 'animationend' ? ev.animationName : ev.propertyName) && !c.idle) {
        c.settle.resolve(o);
        if (type === 'transitionend') { c.idle = true; cssAnimationObjects.delete(id); }
      }
    });
  }, true);
});
function cssAnimationsOf(root, subtree) {  // (transitions before animations, each kind in tree order: the composite order)
  var list = cssAnims(root, subtree).filter(cssRelevant);
  return list.filter(function (e) { return e[1] === 1; }).concat(list.filter(function (e) { return e[1] === 0; })).map(cssAnimationObject);
}
)JS"
R"JS(
// getAnimations (Web Animations 1, 5.23, with CSS Animations 2 and CSS Transitions 2): the CSS transitions, then
// the CSS animations, then the script ones
Element.prototype.getAnimations = function (options) {
  var el = this, subtree = !!(options && options.subtree);
  return cssAnimationsOf(el, subtree).concat(liveAnimations.filter(function (a) { var t = a._effect && a._effect._target; return t && a.playState !== 'idle' && (t === el || (subtree && el.contains(t))); }));
};
Document.prototype.getAnimations = function () {
  var doc = this, css = this === document && document.documentElement ? cssAnimationsOf(document.documentElement, true) : [];
  return css.concat(liveAnimations.filter(function (a) { var t = a._effect && a._effect._target; return t && t.isConnected && t.ownerDocument === doc && a.playState !== 'idle'; }));
};
Object.defineProperty(Document.prototype, 'timeline', { get: function () { return documentTimeline; }, enumerable: true, configurable: true });
G.Animation = Animation; G.AnimationEffect = AnimationEffect; G.KeyframeEffect = KeyframeEffect; G.CSSAnimation = CSSAnimation; G.CSSTransition = CSSTransition;
G.AnimationTimeline = AnimationTimeline; G.DocumentTimeline = DocumentTimeline; G.AnimationPlaybackEvent = AnimationPlaybackEvent;
)JS"
R"JS(
// ---- crypto.subtle (W3C Web Cryptography API): digests, HMAC, AES-GCM, AES-CBC, AES-CTR, AES-KW, PBKDF2 and HKDF
// with secret keys, and the public-key algorithms after them; the primitives are Windows' (__subtle), and this
// browser's own for Ed25519 and X25519.
var subtleNative = G.__subtle;
delete G.__subtle;
var cryptoKeyKey = {}, keyBytes = new WeakMap();
var algNames = ['SHA-1', 'SHA-256', 'SHA-384', 'SHA-512', 'HMAC', 'AES-GCM', 'AES-CBC', 'AES-CTR', 'AES-KW', 'PBKDF2', 'HKDF', 'RSASSA-PKCS1-v1_5', 'RSA-PSS', 'RSA-OAEP', 'ECDSA', 'ECDH', 'Ed25519', 'X25519'];
function cryptoError(name, message) { return new DOMException(message, name); }
function normalizeAlg(alg) {  // 18.4: a name or a dictionary with one, matched without regard to case
  if (typeof alg === 'string') alg = { name: alg };
  if (!alg || typeof alg !== 'object' || alg.name === undefined) throw new TypeError("Algorithm: name is missing");
  var name = String(alg.name), canon = algNames.find(function (n) { return n.toLowerCase() === name.toLowerCase(); });
  if (!canon) throw cryptoError('NotSupportedError', 'Algorithm: Unrecognized name');
  var out = Object.assign({}, alg, { name: canon });
  if (out.hash !== undefined) out.hash = normalizeAlg(out.hash);
  return out;
}
function bytesOf(data, what) {
  if (data instanceof ArrayBuffer) return new Uint8Array(data.slice(0));
  if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength));
  throw new TypeError("Failed to execute '" + what + "' on 'SubtleCrypto': The provided value is not of type '(ArrayBuffer or ArrayBufferView)'.");
}
var hashBytes = { 'SHA-1': 20, 'SHA-256': 32, 'SHA-384': 48, 'SHA-512': 64 }, blockBits = { 'SHA-1': 512, 'SHA-256': 512, 'SHA-384': 1024, 'SHA-512': 1024 };
function needHash(alg) { if (!alg.hash || !hashBytes[alg.hash.name]) throw cryptoError('NotSupportedError', 'Algorithm: hash is not supported'); return alg.hash.name; }
class CryptoKey {
  constructor(key) { if (key !== cryptoKeyKey) throw new TypeError('Illegal constructor'); }
  get type() { return this._type; }
  get extractable() { return this._extractable; }
  get algorithm() { return this._algorithm; }
  get usages() { return this._usages.slice(); }
}
Object.defineProperty(CryptoKey.prototype, Symbol.toStringTag, { value: 'CryptoKey', configurable: true });
var allowedUsages = { HMAC: ['sign', 'verify'], 'AES-GCM': ['encrypt', 'decrypt', 'wrapKey', 'unwrapKey'], 'AES-CBC': ['encrypt', 'decrypt', 'wrapKey', 'unwrapKey'],
  'AES-CTR': ['encrypt', 'decrypt', 'wrapKey', 'unwrapKey'], 'AES-KW': ['wrapKey', 'unwrapKey'], PBKDF2: ['deriveBits', 'deriveKey'],
  HKDF: ['deriveBits', 'deriveKey'] };
function makeKey(alg, bytes, extractable, usages) {
  var allowed = allowedUsages[alg.name];
  if (!allowed) throw cryptoError('NotSupportedError', 'Algorithm: ' + alg.name + ' keys are not supported here');
  usages = Array.from(usages || []).map(String);
  for (var u of usages) if (allowed.indexOf(u) < 0) throw cryptoError('SyntaxError', "Cannot create a key using the specified key usages.");
  if (!usages.length) throw cryptoError('SyntaxError', 'Usages cannot be empty when creating a key.');
  var k = new CryptoKey(cryptoKeyKey), a = { name: alg.name };
  if (alg.name === 'HMAC') { a.hash = { name: alg.hash.name }; a.length = bytes.length * 8; }
  if (/^AES/.test(alg.name)) a.length = bytes.length * 8;
  k._type = 'secret'; k._extractable = !!extractable; k._algorithm = a; k._usages = usages;
  keyBytes.set(k, bytes);
  return k;
}
function checkKey(key, alg, usage) {
  if (!(key instanceof CryptoKey)) throw new TypeError("parameter is not of type 'CryptoKey'.");
  if (key._algorithm.name !== alg.name) throw cryptoError('InvalidAccessError', 'The requested operation is not valid for the provided key');
  if (key._usages.indexOf(usage) < 0) throw cryptoError('InvalidAccessError', 'key.usages does not permit this operation');
  return keyBytes.get(key);
}
function b64url(bytes) { return bytesToBase64(bytes).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, ''); }
function fromB64url(s) { s = String(s).replace(/-/g, '+').replace(/_/g, '/'); while (s.length % 4) s += '='; return base64ToBytes(s); }
function aesCtr(key, counter, bits, data) {  // CTR mode from the block function: the counter's low `bits` bits count up
  var out = new Uint8Array(data.length), block = new Uint8Array(counter);
  for (var off = 0; off < data.length; off += 16) {
    var ks = new Uint8Array(subtleNative.aes('ECB', true, key, new Uint8Array(0), block, 0, new Uint8Array(0)));
    for (var i = 0; i < 16 && off + i < data.length; i++) out[off + i] = data[off + i] ^ ks[i];
    for (var j = 15, carry = 1, done = 0; j >= 0 && carry && done < bits; j--, done += 8) {  // increment within the low bits
      var v = block[j] + carry; block[j] = v & 255; carry = v > 255 ? 1 : 0;
    }
  }
  return out.buffer;
}
// AES key wrap (RFC 3394, 2.2), from the block function: the data in 64-bit blocks, six rounds over them, and the
// integrity check value A6A6A6A6A6A6A6A6 at the front
function aesKw(key, data, wrap) {
  if (data.length % 8 || data.length < (wrap ? 16 : 24)) throw cryptoError('OperationError', 'The data must be a multiple of 8 bytes, of 2 blocks or more');
  var n = data.length / 8 - (wrap ? 0 : 1), a = wrap ? new Uint8Array(8).fill(0xa6) : data.slice(0, 8), r = [];
  for (var i = 0; i < n; i++) r.push(data.slice((i + (wrap ? 0 : 1)) * 8, (i + (wrap ? 1 : 2)) * 8));
  var xorT = function (t) { for (var k = 7; k >= 0 && t; k--, t = Math.floor(t / 256)) a[k] ^= t & 255; };
  var block = new Uint8Array(16);
  for (var j = wrap ? 0 : 5; wrap ? j <= 5 : j >= 0; j += wrap ? 1 : -1)
    for (var s = wrap ? 1 : n; wrap ? s <= n : s >= 1; s += wrap ? 1 : -1) {
      if (!wrap) xorT(n * j + s);
      block.set(a); block.set(r[s - 1], 8);
      var b = new Uint8Array(subtleNative.aes('ECB', wrap, key, new Uint8Array(0), block, 0, new Uint8Array(0)));
      a = b.slice(0, 8);
      r[s - 1] = b.slice(8, 16);
      if (wrap) xorT(n * j + s);
    }
  if (!wrap) {
    for (var q = 0; q < 8; q++) if (a[q] !== 0xa6) throw cryptoError('OperationError', 'The wrapped key failed its integrity check');
    return concatBytes(r).buffer;
  }
  return concatBytes([a].concat(r)).buffer;
}
function hkdf(hash, ikm, salt, info, bytes) {  // RFC 5869
  var n = hashBytes[hash];
  if (bytes > 255 * n) throw cryptoError('OperationError', 'The length is too long');
  var prk = new Uint8Array(subtleNative.hmac(hash, salt.length ? salt : new Uint8Array(n), ikm)), out = new Uint8Array(bytes), t = new Uint8Array(0);
  for (var i = 0, pos = 0; pos < bytes; i++) {
    var input = new Uint8Array(t.length + info.length + 1);
    input.set(t); input.set(info, t.length); input[input.length - 1] = i + 1;
    t = new Uint8Array(subtleNative.hmac(hash, prk, input));
    out.set(t.subarray(0, Math.min(t.length, bytes - pos)), pos);
    pos += t.length;
  }
  return out.buffer;
}
)JS"
R"JS(
class SubtleCrypto {
  constructor(key) { if (key !== cryptoKeyKey) throw new TypeError('Illegal constructor'); }
  digest(algorithm, data) {
    return new Promise(function (resolve) {
      var alg = normalizeAlg(algorithm), d = bytesOf(data, 'digest');
      if (!hashBytes[alg.name]) throw cryptoError('NotSupportedError', 'Algorithm: Unrecognized name');
      resolve(subtleNative.digest(alg.name, d));
    });
  }
  generateKey(algorithm, extractable, usages) {
    return new Promise(function (resolve) {
      var alg = normalizeAlg(algorithm), bytes;
      if (pkAlgs[alg.name]) return resolve(pkGenerate(alg, extractable, usages));
      if (alg.name === 'HMAC') bytes = new Uint8Array((alg.length || blockBits[needHash(alg)]) / 8);
      else if (/^AES-(GCM|CBC|CTR|KW)$/.test(alg.name)) {
        if ([128, 192, 256].indexOf(alg.length) < 0) throw cryptoError('OperationError', 'AES key length must be 128, 192 or 256 bits');
        bytes = new Uint8Array(alg.length / 8);
      } else throw cryptoError('NotSupportedError', 'Algorithm: ' + alg.name + ' keys are not supported here');
      crypto.getRandomValues(bytes);
      resolve(makeKey(alg, bytes, extractable, usages));
    });
  }
  importKey(format, keyData, algorithm, extractable, usages) {
    return new Promise(function (resolve) {
      var alg = normalizeAlg(algorithm), bytes;
      if (pkAlgs[alg.name]) return resolve(pkImport(format, keyData, alg, extractable, usages));
      if (alg.name === 'HMAC') needHash(alg);
      if (format === 'raw') bytes = bytesOf(keyData, 'importKey');
      else if (format === 'jwk') {
        if (!keyData || typeof keyData !== 'object') throw new TypeError("Failed to execute 'importKey' on 'SubtleCrypto': The provided value is not of type 'JsonWebKey'.");
        if (keyData.kty !== 'oct' || typeof keyData.k !== 'string') throw cryptoError('DataError', 'The JWK is not a secret key');
        bytes = fromB64url(keyData.k);
        // its use, key_ops and ext must allow what is asked, and its alg must name this algorithm and length
        var aes = /^AES/.test(alg.name);
        if (keyData.use !== undefined && keyData.use !== (aes ? 'enc' : 'sig')) throw cryptoError('DataError', 'The JWK "use" member is not valid for this key');
        if (keyData.key_ops !== undefined)
          for (var u of Array.from(usages || [])) if (Array.from(keyData.key_ops).indexOf(String(u)) < 0) throw cryptoError('DataError', 'The JWK "key_ops" member does not allow the usages');
        if (keyData.ext === false && extractable) throw cryptoError('DataError', 'The JWK "ext" member says the key is not extractable');
        var want = aes ? 'A' + bytes.length * 8 + alg.name.slice(4) : 'HS' + (alg.hash ? alg.hash.name.slice(4) : '');
        if (keyData.alg !== undefined && (aes || alg.name === 'HMAC') && keyData.alg !== want) throw cryptoError('DataError', 'The JWK "alg" member was inconsistent with the algorithm');
      } else throw cryptoError('NotSupportedError', 'The key format ' + format + ' is not supported here');
      if (/^AES/.test(alg.name) && [16, 24, 32].indexOf(bytes.length) < 0) throw cryptoError('DataError', 'AES key data must be 128, 192 or 256 bits');
      if ((alg.name === 'PBKDF2' || alg.name === 'HKDF') && (extractable || format !== 'raw')) throw cryptoError('SyntaxError', 'Key derivation keys are raw and not extractable');
      resolve(makeKey(alg, bytes, extractable, usages));
    });
  }
  exportKey(format, key) {
    return new Promise(function (resolve) {
      if (!(key instanceof CryptoKey)) throw new TypeError("parameter 2 is not of type 'CryptoKey'.");
      if (!key._extractable) throw cryptoError('InvalidAccessError', 'key is not extractable');
      if (key._type !== 'secret') return resolve(pkExport(format, key));
      var bytes = keyBytes.get(key);
      if (format === 'raw') return resolve(bytes.slice().buffer);
      if (format !== 'jwk') throw cryptoError('NotSupportedError', 'The key format ' + format + ' is not supported here');
      var a = key._algorithm, jwk = { kty: 'oct', k: b64url(bytes), key_ops: key._usages.slice(), ext: true };
      if (a.name === 'HMAC') jwk.alg = 'HS' + a.hash.name.slice(4);
      else jwk.alg = 'A' + a.length + a.name.slice(4);
      resolve(jwk);
    });
  }
  sign(algorithm, key, data) {
    return new Promise(function (resolve) {
      var alg = normalizeAlg(algorithm), d = bytesOf(data, 'sign');
      if (pkAlgs[alg.name]) return resolve(pkSign(alg, key, d));
      if (alg.name !== 'HMAC') throw cryptoError('NotSupportedError', 'Algorithm: ' + alg.name + ' is not supported here');
      var k = checkKey(key, alg, 'sign');
      resolve(subtleNative.hmac(key._algorithm.hash.name, k, d));
    });
  }
  verify(algorithm, key, signature, data) {
    return new Promise(function (resolve) {
      var alg = normalizeAlg(algorithm), sig = bytesOf(signature, 'verify'), d = bytesOf(data, 'verify');
      if (pkAlgs[alg.name]) return resolve(pkVerify(alg, key, sig, d));
      if (alg.name !== 'HMAC') throw cryptoError('NotSupportedError', 'Algorithm: ' + alg.name + ' is not supported here');
      var k = checkKey(key, alg, 'verify'), mac = new Uint8Array(subtleNative.hmac(key._algorithm.hash.name, k, d)), same = mac.length === sig.length;
      for (var i = 0; i < mac.length && same; i++) same = mac[i] === sig[i];
      resolve(same);
    });
  }
  encrypt(algorithm, key, data) { return aesOp(algorithm, key, data, true); }
  decrypt(algorithm, key, data) { return aesOp(algorithm, key, data, false); }
  deriveBits(algorithm, key, length) {
    return new Promise(function (resolve) {
      var alg = normalizeAlg(algorithm), base = checkKey(key, alg, 'deriveBits');
      if (alg.name === 'ECDH') return resolve(ecdhBits(alg, key, length));
      if (alg.name === 'X25519') return resolve(x25519Bits(alg, key, length));
      if (length === null || length === undefined || length % 8) throw cryptoError('OperationError', 'The length must be a multiple of 8');
      var hash = needHash(alg);
      if (alg.name === 'PBKDF2') {
        if (!(alg.iterations > 0)) throw cryptoError('OperationError', 'iterations must be positive');
        resolve(subtleNative.pbkdf2(hash, base, bytesOf(alg.salt, 'deriveBits'), alg.iterations, length / 8));
      } else if (alg.name === 'HKDF') resolve(hkdf(hash, base, bytesOf(alg.salt, 'deriveBits'), bytesOf(alg.info, 'deriveBits'), length / 8));
      else throw cryptoError('NotSupportedError', 'Algorithm: ' + alg.name + ' is not supported here');
    });
  }
  deriveKey(algorithm, key, derivedKeyType, extractable, usages) {
    var self = this;
    return new Promise(function (resolve) {
      var alg = normalizeAlg(algorithm), target = normalizeAlg(derivedKeyType);
      checkKey(key, alg, 'deriveKey');
      var bits = target.name === 'HMAC' ? (target.length || blockBits[needHash(target)]) : target.length;
      if (!bits) throw cryptoError('OperationError', 'The derived key type has no length');
      var k2 = Object.create(CryptoKey.prototype);
      k2._algorithm = key._algorithm; k2._type = key._type; k2._usages = ['deriveBits']; keyBytes.set(k2, keyBytes.get(key));
      resolve(self.deriveBits(alg, k2, bits).then(function (raw) { return self.importKey('raw', raw, target, extractable, usages); }));
    });
  }
  // 14.3.11: the key exported (a JWK as its JSON text in UTF-8), then wrapped by AES-KW or encrypted
  wrapKey(format, key, wrappingKey, wrapAlgorithm) {
    var self = this;
    return new Promise(function (resolve) {
      var alg = cipherAlg(wrapAlgorithm, 'AES-KW');
      if (!(key instanceof CryptoKey)) throw new TypeError("Failed to execute 'wrapKey' on 'SubtleCrypto': parameter 2 is not of type 'CryptoKey'.");
      var wk = checkKey(wrappingKey, alg, 'wrapKey');
      if (key._algorithm.name === 'PBKDF2' || key._algorithm.name === 'HKDF') throw cryptoError('NotSupportedError', key._algorithm.name + ' keys cannot be exported');
      if (!key._extractable) throw cryptoError('InvalidAccessError', 'key is not extractable');
      resolve(subtleExportKey.call(self, format, key).then(function (exported) {
        var bytes = format === 'jwk' ? new TextEncoder().encode(JSON.stringify(exported)) : new Uint8Array(exported);
        if (alg.name === 'AES-KW') return aesKw(wk, bytes, true);
        return aesOp(alg, wrappingKey, bytes, true, 'wrapKey');
      }));
    });
  }
  // 14.3.12: the bytes unwrapped by AES-KW or decrypted (a JWK parsed from them), then imported
  unwrapKey(format, wrappedKey, unwrappingKey, unwrapAlgorithm, unwrappedKeyAlgorithm, extractable, usages) {
    var self = this;
    return new Promise(function (resolve) {
      var alg = cipherAlg(unwrapAlgorithm, 'AES-KW'), wrapped = bytesOf(wrappedKey, 'unwrapKey');
      normalizeAlg(unwrappedKeyAlgorithm);
      var uk = checkKey(unwrappingKey, alg, 'unwrapKey');
      var unwrapped = alg.name === 'AES-KW' ? Promise.resolve(aesKw(uk, wrapped, false)) : aesOp(alg, unwrappingKey, wrapped, false, 'unwrapKey');
      resolve(unwrapped.then(function (bytes) {
        var keyData = bytes;
        if (format === 'jwk') {
          try { keyData = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(bytes)); } catch (e) { throw cryptoError('DataError', 'The unwrapped key is not a JWK'); }
        }
        return subtleImportKey.call(self, format, keyData, unwrappedKeyAlgorithm, extractable, usages);
      }));
    });
  }
}
var subtleExportKey = SubtleCrypto.prototype.exportKey, subtleImportKey = SubtleCrypto.prototype.importKey;
// The algorithms with encrypt and decrypt operations (18.4: another one is NotSupportedError, before the key is looked at)
function cipherAlg(algorithm, also) {
  var alg = normalizeAlg(algorithm);
  if (['AES-GCM', 'AES-CBC', 'AES-CTR', 'RSA-OAEP', also].indexOf(alg.name) < 0) throw cryptoError('NotSupportedError', 'Algorithm: ' + alg.name + ' does not encrypt');
  // (the parameters' dictionaries, converted as the algorithm is normalized: a required member missing is a TypeError)
  var required = { 'AES-GCM': ['AesGcmParams', 'iv'], 'AES-CBC': ['AesCbcParams', 'iv'], 'AES-CTR': ['AesCtrParams', 'counter', 'length'] }[alg.name] || [];
  for (var i = 1; i < required.length; i++)
    if (alg[required[i]] === undefined) throw new TypeError("Failed to read the '" + required[i] + "' property from '" + required[0] + "': Required member is undefined.");
  return alg;
}
function aesOp(algorithm, key, data, encrypt, usage) {  // (usage: the one the key must allow, when not encrypt or decrypt)
  return new Promise(function (resolve) {
    var alg = cipherAlg(algorithm), what = encrypt ? 'encrypt' : 'decrypt', d = bytesOf(data, what), k = checkKey(key, alg, usage || what), r;
    if (alg.name === 'AES-GCM') {
      var iv = bytesOf(alg.iv, what), tag = alg.tagLength === undefined ? 128 : alg.tagLength;
      if ([32, 64, 96, 104, 112, 120, 128].indexOf(tag) < 0) throw cryptoError('OperationError', 'The tag length is not supported');
      r = subtleNative.aes('GCM', encrypt, k, iv, d, tag / 8, alg.additionalData === undefined ? new Uint8Array(0) : bytesOf(alg.additionalData, what));
    } else if (alg.name === 'AES-CBC') {
      var iv2 = bytesOf(alg.iv, what);
      if (iv2.length !== 16) throw cryptoError('OperationError', 'The iv must be 16 bytes');
      r = subtleNative.aes('CBC', encrypt, k, iv2, d, 0, new Uint8Array(0));
    } else if (alg.name === 'RSA-OAEP') {
      r = rsaOaep(alg, key, d, encrypt);
    } else if (alg.name === 'AES-CTR') {
      var ctr = bytesOf(alg.counter, what);
      if (ctr.length !== 16 || !(alg.length > 0 && alg.length <= 128)) throw cryptoError('OperationError', 'The counter must be 16 bytes and its length 1 to 128 bits');
      r = aesCtr(k, ctr, alg.length, d);
    } else throw cryptoError('NotSupportedError', 'Algorithm: ' + alg.name + ' is not supported here');
    if (r === null) throw cryptoError('OperationError', 'The operation failed for an operation-specific reason');
    resolve(r);
  });
}
G.SubtleCrypto = SubtleCrypto; G.CryptoKey = CryptoKey;
// the global's crypto is a Crypto (Web Cryptography API 10): its operations and subtle are on the prototype
(function () {
  var Crypto = function Crypto() { throw new TypeError('Illegal constructor'); }, subtle = new SubtleCrypto(cryptoKeyKey);
  ['getRandomValues', 'randomUUID'].forEach(function (n) {
    Object.defineProperty(Crypto.prototype, n, { value: crypto[n], writable: true, enumerable: true, configurable: true });
    delete crypto[n];
  });
  Object.defineProperty(Crypto.prototype, 'subtle', { get: function () { return subtle; }, enumerable: true, configurable: true });
  Object.setPrototypeOf(crypto, Crypto.prototype);
  Object.defineProperty(G, 'Crypto', { value: Crypto, writable: true, configurable: true });
})();
)JS"
R"JS(
// ---- public-key algorithms (Web Cryptography API 20-24): ECDSA and ECDH on P-256, P-384 and P-521, and
// RSASSA-PKCS1-v1_5, RSA-PSS and RSA-OAEP, on Windows' primitives; Ed25519 and X25519 (25, 26) on this browser's.
// A key is kept as its parts, big-endian ({curve, x, y, d} or {n, e, d, p, q, dp, dq, qi}), or for Ed25519 and
// X25519 as they are written ({okp, x, d}: the public key, and the private key or seed), which the formats below are
// made from and read into.
var pkAlgs = {
  ECDSA: { pub: ['verify'], priv: ['sign'] },
  ECDH: { pub: [], priv: ['deriveKey', 'deriveBits'] },
  'RSASSA-PKCS1-v1_5': { pub: ['verify'], priv: ['sign'] },
  'RSA-PSS': { pub: ['verify'], priv: ['sign'] },
  'RSA-OAEP': { pub: ['encrypt', 'wrapKey'], priv: ['decrypt', 'unwrapKey'] },
  Ed25519: { pub: ['verify'], priv: ['sign'] },
  X25519: { pub: [], priv: ['deriveKey', 'deriveBits'] }
};
var okpOids = { Ed25519: '2b6570', X25519: '2b656e' };  // (RFC 8410: 1.3.101.112 and 1.3.101.110)
function okpPublic(name, d) { return new Uint8Array(subtleNative[name === 'Ed25519' ? 'ed25519Public' : 'x25519Public'](d)); }
var curveSizes = { 'P-256': 32, 'P-384': 48, 'P-521': 66 };
function dataError(message) { return cryptoError('DataError', message || 'The key data is not valid'); }
function concatBytes(list) {
  var n = 0, at = 0;
  for (var b of list) n += b.length;
  var out = new Uint8Array(n);
  for (var b2 of list) { out.set(b2, at); at += b2.length; }
  return out;
}
function stripZeros(b) { var i = 0; while (i < b.length - 1 && b[i] === 0) i++; return b.slice(i); }
function padTo(b, n) { b = stripZeros(new Uint8Array(b)); if (b.length > n) throw dataError(); return concatBytes([new Uint8Array(n - b.length), b]); }
function hexOf(b) { return Array.from(b, function (x) { return (x < 16 ? '0' : '') + x.toString(16); }).join(''); }
function curveOf(alg) {
  var c = String(alg.namedCurve);
  if (!curveSizes[c]) throw cryptoError('NotSupportedError', 'Algorithm: namedCurve ' + c + ' is not supported');
  return c;
}
// DER (X.690), as much as SubjectPublicKeyInfo (RFC 5280) and PKCS #8 (RFC 5208) keys of these algorithms need
function derRead(b, at) {
  if (at + 2 > b.length) throw dataError();
  var tag = b[at], len = b[at + 1], pos = at + 2;
  if (len & 0x80) {
    var n = len & 0x7f;
    if (n < 1 || n > 3) throw dataError();
    for (len = 0; n--; ) len = len * 256 + b[pos++];
  }
  if (pos + len > b.length) throw dataError();
  return { tag: tag, start: pos, end: pos + len, bytes: b.slice(pos, pos + len) };
}
function derKids(b, node, tag) {
  if (tag !== undefined && node.tag !== tag) throw dataError();
  var out = [];
  for (var at = node.start; at < node.end; ) { var k = derRead(b, at); out.push(k); at = k.end; }
  return out;
}
function der(tag, content) {
  var body = Array.isArray(content) ? concatBytes(content) : content, n = body.length, head = [tag];
  if (n < 128) head.push(n);
  else { var lb = []; for (; n; n = Math.floor(n / 256)) lb.unshift(n & 255); head.push(0x80 | lb.length); head = head.concat(lb); }
  return concatBytes([new Uint8Array(head), body]);
}
function derInt(b) { b = stripZeros(new Uint8Array(b)); if (!b.length) b = new Uint8Array(1); return der(0x02, b[0] & 0x80 ? concatBytes([new Uint8Array(1), b]) : b); }
function fromHex(h) { return new Uint8Array(h.match(/../g).map(function (x) { return parseInt(x, 16); })); }
var oidRsa = '2a864886f70d010101', oidEc = '2a8648ce3d0201', curveOids = { 'P-256': '2a8648ce3d030107', 'P-384': '2b81040022', 'P-521': '2b81040023' };
function algId(parts) {
  return parts.curve ? der(0x30, [der(0x06, fromHex(oidEc)), der(0x06, fromHex(curveOids[parts.curve]))]) : der(0x30, [der(0x06, fromHex(oidRsa)), new Uint8Array([5, 0])]);
}
function ecPoint(parts) { var n = curveSizes[parts.curve]; return concatBytes([new Uint8Array([4]), padTo(parts.x, n), padTo(parts.y, n)]); }
function readAlgId(b, node, alg) {  // the algorithm a key says it is for, which must be the one asked for; its curve
  var ids = derKids(b, node, 0x30), oid = hexOf(ids[0].bytes);
  if (alg.name.slice(0, 3) === 'RSA') { if (oid !== oidRsa) throw dataError(); return null; }
  var curve = curveOf(alg);
  if (oid !== oidEc || !ids[1] || hexOf(ids[1].bytes) !== curveOids[curve]) throw dataError();
  return curve;
}
function pointParts(curve, point) {
  var n = curveSizes[curve];
  if (point.length !== 1 + 2 * n || point[0] !== 4) throw dataError('Only uncompressed points are supported');
  return { curve: curve, x: point.slice(1, 1 + n), y: point.slice(1 + n) };
}
var rsaNames = ['n', 'e', 'd', 'p', 'q', 'dp', 'dq', 'qi'];
function rsaParts(parts) { return rsaNames.map(function (k) { return parts[k]; }).filter(function (v) { return v; }); }
function modulusBits(n) { n = stripZeros(n); return (n.length - 1) * 8 + (32 - Math.clz32(n[0])); }
function pkKey(alg, type, parts, extractable, usages) {
  var k = new CryptoKey(cryptoKeyKey), a = { name: alg.name };
  if (parts.curve) a.namedCurve = parts.curve;
  else if (!parts.okp) { a.modulusLength = modulusBits(parts.n); a.publicExponent = stripZeros(parts.e); a.hash = { name: alg.hash.name }; }
  k._type = type; k._extractable = !!extractable; k._algorithm = a; k._usages = usages;
  keyBytes.set(k, parts);
  return k;
}
function pkUsages(alg, type, usages) {
  var allowed = pkAlgs[alg.name][type === 'public' ? 'pub' : 'priv'];
  usages = Array.from(usages || []).map(String);
  for (var u of usages) if (allowed.indexOf(u) < 0) throw cryptoError('SyntaxError', 'Cannot create a key using the specified key usages.');
  if (type === 'private' && !usages.length) throw cryptoError('SyntaxError', 'Usages cannot be empty when creating a key.');
  return usages;
}
function pkGenerate(alg, extractable, usages) {
  var spec = pkAlgs[alg.name], parts, r;
  usages = Array.from(usages || []).map(String);
  for (var u of usages) if (spec.pub.indexOf(u) < 0 && spec.priv.indexOf(u) < 0) throw cryptoError('SyntaxError', 'Cannot create a key using the specified key usages.');
  if (okpOids[alg.name]) {
    var seed = crypto.getRandomValues(new Uint8Array(32));
    parts = { okp: alg.name, x: okpPublic(alg.name, seed), d: seed };
  } else if (alg.name.slice(0, 2) === 'EC') {
    var curve = curveOf(alg);
    if (!(r = subtleNative.ecGenerate(alg.name === 'ECDH', curve))) throw cryptoError('OperationError', 'The key could not be made');
    parts = { curve: curve, x: new Uint8Array(r[0]), y: new Uint8Array(r[1]), d: new Uint8Array(r[2]) };
  } else {
    needHash(alg);
    var bits = alg.modulusLength, e = stripZeros(bytesOf(alg.publicExponent, 'generateKey'));
    if (!(bits >= 512 && bits <= 16384 && bits % 64 === 0)) throw cryptoError('OperationError', 'The modulus length must be a multiple of 64 from 512 to 16384 bits');
    if (hexOf(e) !== '010001') throw cryptoError('OperationError', 'The public exponent must be 65537');
    if (!(r = subtleNative.rsaGenerate(bits))) throw cryptoError('OperationError', 'The key could not be made');
    parts = {};
    rsaNames.forEach(function (k, i) { parts[k] = new Uint8Array(r[i]); });
  }
  var pub = usages.filter(function (u) { return spec.pub.indexOf(u) >= 0; }), priv = usages.filter(function (u) { return spec.priv.indexOf(u) >= 0; });
  if (!priv.length) throw cryptoError('SyntaxError', 'Usages cannot be empty when creating a key.');
  var pubParts = parts.okp ? { okp: parts.okp, x: parts.x } : parts.curve ? { curve: parts.curve, x: parts.x, y: parts.y } : { n: parts.n, e: parts.e };
  return { publicKey: pkKey(alg, 'public', pubParts, true, pub), privateKey: pkKey(alg, 'private', parts, extractable, priv) };
}
var jwkAlgs = { 'RSASSA-PKCS1-v1_5': 'RS', 'RSA-PSS': 'PS', 'RSA-OAEP': 'RSA-OAEP' };
function jwkAlg(a) {
  var bits = a.hash.name.slice(4);
  if (a.name === 'RSA-OAEP') return bits === '1' ? 'RSA-OAEP' : 'RSA-OAEP-' + bits;
  return jwkAlgs[a.name] + bits;
}
)JS"
R"JS(
// Ed25519 and X25519 keys (25.4, 26.4): raw public keys, SubjectPublicKeyInfo and PKCS #8 with their OID and no
// parameters (RFC 8410), and OKP JSON Web Keys (RFC 8037), whose public key must be the private key's
function okpImport(format, data, alg, extractable, usages) {
  var name = alg.name, parts, type;
  function algIdOk(b, node) {
    var ids = derKids(b, node, 0x30);
    if (ids.length !== 1 || ids[0].tag !== 6 || hexOf(ids[0].bytes) !== okpOids[name]) throw dataError();
  }
  if (format === 'raw') {
    var raw = bytesOf(data, 'importKey');
    if (raw.length !== 32) throw dataError('The key must be 32 bytes');
    parts = { okp: name, x: raw }; type = 'public';
  } else if (format === 'spki') {
    var b = bytesOf(data, 'importKey'), top = derKids(b, derRead(b, 0), 0x30);
    if (top.length !== 2 || top[1].tag !== 3 || top[1].bytes.length !== 33 || top[1].bytes[0] !== 0) throw dataError();
    algIdOk(b, top[0]);
    parts = { okp: name, x: top[1].bytes.slice(1) }; type = 'public';
  } else if (format === 'pkcs8') {
    var p8 = bytesOf(data, 'importKey'), items = derKids(p8, derRead(p8, 0), 0x30);
    if (items.length < 3 || items[0].tag !== 2 || items[2].tag !== 4) throw dataError();
    algIdOk(p8, items[1]);
    var inner = derRead(items[2].bytes, 0);
    if (inner.tag !== 4 || inner.end !== items[2].bytes.length || inner.bytes.length !== 32) throw dataError();
    parts = { okp: name, d: inner.bytes, x: okpPublic(name, inner.bytes) }; type = 'private';
  } else if (format === 'jwk') {
    if (!data || typeof data !== 'object') throw new TypeError("Failed to execute 'importKey' on 'SubtleCrypto': The provided value is not of type 'JsonWebKey'.");
    if (data.kty !== 'OKP' || data.crv !== name) throw dataError("The JWK's kty or crv is not right for " + name);
    if (name === 'Ed25519' && data.alg !== undefined && data.alg !== 'Ed25519' && data.alg !== 'EdDSA') throw dataError("The JWK's alg does not match");
    if (data.use !== undefined && data.use !== (name === 'Ed25519' ? 'sig' : 'enc')) throw dataError("The JWK's use does not match");
    if (data.key_ops !== undefined)
      for (var u of Array.from(usages || [])) if (Array.from(data.key_ops).indexOf(String(u)) < 0) throw dataError("The JWK's key_ops do not allow the usages");
    if (data.ext === false && extractable) throw dataError("The JWK's ext is false, and the key is to be extractable");
    if (typeof data.x !== 'string') throw dataError();
    var x = fromB64url(data.x);
    if (x.length !== 32) throw dataError();
    if (data.d !== undefined) {
      var d = fromB64url(data.d), derived = d.length === 32 ? okpPublic(name, d) : null;
      if (!derived || hexOf(derived) !== hexOf(x)) throw dataError('The JWK\'s x is not the public key of its d');
      parts = { okp: name, x: x, d: d }; type = 'private';
    } else { parts = { okp: name, x: x }; type = 'public'; }
  } else throw cryptoError('NotSupportedError', 'The key format ' + format + ' is not supported');
  return pkKey(alg, type, parts, extractable, pkUsages(alg, type, usages));
}
function okpExport(format, parts, key) {
  var priv = key._type === 'private', oid = der(0x30, [der(0x06, fromHex(okpOids[parts.okp]))]);
  if (format === 'raw') {
    if (priv) throw cryptoError('InvalidAccessError', 'Only a public key can be exported raw');
    return parts.x.slice().buffer;
  }
  if (format === 'spki') {
    if (priv) throw cryptoError('InvalidAccessError', 'A private key has no SubjectPublicKeyInfo');
    return der(0x30, [oid, der(0x03, concatBytes([new Uint8Array(1), parts.x]))]).buffer;
  }
  if (format === 'pkcs8') {
    if (!priv) throw cryptoError('InvalidAccessError', 'A public key has no PKCS #8 form');
    return der(0x30, [derInt([0]), oid, der(0x04, der(0x04, parts.d))]).buffer;
  }
  if (format !== 'jwk') throw cryptoError('NotSupportedError', 'The key format ' + format + ' is not supported');
  var jwk = { kty: 'OKP', crv: parts.okp, x: b64url(parts.x) };
  if (parts.okp === 'Ed25519') jwk.alg = 'Ed25519';
  if (priv) jwk.d = b64url(parts.d);
  jwk.key_ops = key._usages.slice();
  jwk.ext = true;
  return jwk;
}
function pkImport(format, data, alg, extractable, usages) {
  if (okpOids[alg.name]) return okpImport(format, data, alg, extractable, usages);
  var parts, type, curve = alg.name.slice(0, 2) === 'EC' ? curveOf(alg) : null;
  if (!curve) needHash(alg);
  if (format === 'raw') {
    if (!curve) throw cryptoError('NotSupportedError', 'The key format raw is for EC public keys');
    parts = pointParts(curve, bytesOf(data, 'importKey')); type = 'public';
  } else if (format === 'spki') {
    var b = bytesOf(data, 'importKey'), top = derKids(b, derRead(b, 0), 0x30);
    if (top.length !== 2 || top[1].tag !== 3) throw dataError();
    readAlgId(b, top[0], alg);
    var key = top[1].bytes.slice(1);
    if (curve) parts = pointParts(curve, key);
    else { var rk = derKids(key, derRead(key, 0), 0x30); parts = { n: stripZeros(rk[0].bytes), e: stripZeros(rk[1].bytes) }; }
    type = 'public';
  } else if (format === 'pkcs8') {
    var p8 = bytesOf(data, 'importKey'), items = derKids(p8, derRead(p8, 0), 0x30);
    if (items.length < 3 || items[2].tag !== 4) throw dataError();
    readAlgId(p8, items[1], alg);
    var inner = items[2].bytes, fields = derKids(inner, derRead(inner, 0), 0x30);
    if (curve) {
      var pubField = fields.filter(function (f) { return f.tag === 0xa1; })[0];
      if (!pubField) throw cryptoError('DataError', 'An EC private key without its public key is not supported here');
      var pubBits = derRead(pubField.bytes, 0);
      parts = pointParts(curve, pubBits.bytes.slice(1));
      parts.d = padTo(fields[1].bytes, curveSizes[curve]);
    } else {
      if (fields.length < 9) throw dataError();
      parts = {};
      rsaNames.forEach(function (k, i) { parts[k] = stripZeros(fields[i + 1].bytes); });
    }
    type = 'private';
  } else if (format === 'jwk') {
    if (!data || typeof data !== 'object') throw new TypeError("Failed to execute 'importKey' on 'SubtleCrypto': The provided value is not of type 'JsonWebKey'.");
    if (data.kty !== (curve ? 'EC' : 'RSA')) throw dataError("The JWK's kty is not right for " + alg.name);
    if (data.ext === false && extractable) throw dataError("The JWK's ext is false, and the key is to be extractable");
    if (curve) {
      if (data.crv !== curve) throw dataError("The JWK's crv is not the namedCurve");
      parts = { curve: curve, x: padTo(fromB64url(data.x), curveSizes[curve]), y: padTo(fromB64url(data.y), curveSizes[curve]) };
      if (data.d !== undefined) parts.d = padTo(fromB64url(data.d), curveSizes[curve]);
      type = data.d !== undefined ? 'private' : 'public';
    } else {
      if (data.alg !== undefined && data.alg !== jwkAlg({ name: alg.name, hash: alg.hash })) throw dataError("The JWK's alg does not match");
      parts = {};
      for (var name of rsaNames) if (data[name] !== undefined) parts[name] = stripZeros(fromB64url(data[name]));
      if (!parts.n || !parts.e) throw dataError();
      type = parts.d ? 'private' : 'public';
      if (type === 'private' && rsaNames.some(function (k) { return !parts[k]; })) throw cryptoError('DataError', 'An RSA private key without its CRT parts is not supported here');
    }
  } else throw cryptoError('NotSupportedError', 'The key format ' + format + ' is not supported');
  return pkKey(alg, type, parts, extractable, pkUsages(alg, type, usages));
}
function pkExport(format, key) {
  var parts = keyBytes.get(key), a = key._algorithm, priv = key._type === 'private';
  if (parts.okp) return okpExport(format, parts, key);
  if (format === 'raw') {
    if (!parts.curve || priv) throw cryptoError('InvalidAccessError', 'Only EC public keys can be exported raw');
    return ecPoint(parts).buffer;
  }
  if (format === 'spki') {
    if (priv) throw cryptoError('InvalidAccessError', 'A private key has no SubjectPublicKeyInfo');
    var key2 = parts.curve ? ecPoint(parts) : der(0x30, [derInt(parts.n), derInt(parts.e)]);
    return der(0x30, [algId(parts), der(0x03, concatBytes([new Uint8Array(1), key2]))]).buffer;
  }
  if (format === 'pkcs8') {
    if (!priv) throw cryptoError('InvalidAccessError', 'A public key has no PKCS #8 form');
    var inner = parts.curve
      ? der(0x30, [derInt([1]), der(0x04, padTo(parts.d, curveSizes[parts.curve])), der(0xa1, der(0x03, concatBytes([new Uint8Array(1), ecPoint(parts)])))])
      : der(0x30, [derInt([0])].concat(rsaNames.map(function (k) { return derInt(parts[k]); })));
    return der(0x30, [derInt([0]), algId(parts), der(0x04, inner)]).buffer;
  }
  if (format !== 'jwk') throw cryptoError('NotSupportedError', 'The key format ' + format + ' is not supported');
  var jwk;
  if (parts.curve) {
    var n = curveSizes[parts.curve];
    jwk = { kty: 'EC', crv: parts.curve, x: b64url(padTo(parts.x, n)), y: b64url(padTo(parts.y, n)) };
    if (priv) jwk.d = b64url(padTo(parts.d, n));
  } else {
    jwk = { kty: 'RSA', alg: jwkAlg(a) };
    for (var name of rsaNames) if (parts[name] && (priv || name === 'n' || name === 'e')) jwk[name] = b64url(stripZeros(parts[name]));
  }
  jwk.key_ops = key._usages.slice();
  jwk.ext = true;
  return jwk;
}
function pkCheck(key, alg, usage, type) {
  var parts = checkKey(key, alg, usage);
  if (key._type !== type) throw cryptoError('InvalidAccessError', 'The requested operation is not valid for the provided key');
  return parts;
}
function pssSalt(alg) { return alg.name === 'RSA-PSS' ? alg.saltLength >>> 0 : 0; }
function pkSign(alg, key, data) {
  var parts = pkCheck(key, alg, 'sign', 'private'), r;
  if (alg.name === 'Ed25519') r = subtleNative.ed25519Sign(parts.d, data);
  else if (alg.name === 'ECDSA') r = subtleNative.ecSign(parts.curve, needHash(alg), [parts.x, parts.y, parts.d], data);
  else r = subtleNative.rsaSign(alg.name === 'RSA-PSS' ? 'PSS' : 'PKCS1', key._algorithm.hash.name, pssSalt(alg), rsaParts(parts), data);
  if (r === null) throw cryptoError('OperationError', 'The operation failed for an operation-specific reason');
  return r;
}
function pkVerify(alg, key, signature, data) {
  var parts = pkCheck(key, alg, 'verify', 'public');
  if (alg.name === 'Ed25519') return signature.length === 64 && subtleNative.ed25519Verify(parts.x, data, signature);
  if (alg.name === 'ECDSA') return subtleNative.ecVerify(parts.curve, needHash(alg), [parts.x, parts.y], data, signature);
  return subtleNative.rsaVerify(alg.name === 'RSA-PSS' ? 'PSS' : 'PKCS1', key._algorithm.hash.name, pssSalt(alg), [parts.n, parts.e], data, signature);
}
function rsaOaep(alg, key, data, encrypt) {
  var parts = pkCheck(key, alg, encrypt ? 'encrypt' : 'decrypt', encrypt ? 'public' : 'private');
  var label = alg.label === undefined ? new Uint8Array(0) : bytesOf(alg.label, encrypt ? 'encrypt' : 'decrypt');
  return subtleNative.rsaOaep(encrypt, key._algorithm.hash.name, label, encrypt ? [parts.n, parts.e] : rsaParts(parts), data);
}
// X25519's deriveBits (26.2): the X25519 function of the private key and the peer's public key; all zeros (a peer
// key of small order) is an OperationError; the bits asked for from the front, at most 256
function x25519Bits(alg, key, length) {
  var mine = pkCheck(key, alg, 'deriveBits', 'private'), peer = alg.public;
  if (!(peer instanceof CryptoKey) || peer._type !== 'public' || peer._algorithm.name !== 'X25519') throw cryptoError('InvalidAccessError', 'The public key is not an X25519 public key');
  var secret = new Uint8Array(subtleNative.x25519(mine.d, keyBytes.get(peer).x));
  if (secret.every(function (b) { return b === 0; })) throw cryptoError('OperationError', 'The shared secret is all zeros');
  if (length === null || length === undefined) return secret.buffer;
  if (length > 256) throw cryptoError('OperationError', 'The length is longer than the secret');
  var out = secret.slice(0, Math.ceil(length / 8));
  if (length % 8) out[out.length - 1] &= (0xff << (8 - length % 8)) & 0xff;
  return out.buffer;
}
function ecdhBits(alg, key, length) {
  var mine = pkCheck(key, alg, 'deriveBits', 'private'), peer = alg.public;
  if (!(peer instanceof CryptoKey) || peer._type !== 'public' || peer._algorithm.name !== 'ECDH') throw cryptoError('InvalidAccessError', 'The public key is not an ECDH public key');
  if (peer._algorithm.namedCurve !== key._algorithm.namedCurve) throw cryptoError('InvalidAccessError', 'The keys are on different curves');
  var theirs = keyBytes.get(peer), secret = subtleNative.ecdh(mine.curve, [mine.x, mine.y, mine.d], [theirs.x, theirs.y]);
  if (secret === null) throw cryptoError('OperationError', 'The operation failed for an operation-specific reason');
  if (length === null || length === undefined) return secret;
  if (length > secret.byteLength * 8) throw cryptoError('OperationError', 'The length is longer than the secret');
  var out = new Uint8Array(secret.slice(0, Math.ceil(length / 8)));
  if (length % 8) out[out.length - 1] &= (0xff << (8 - length % 8)) & 0xff;
  return out.buffer;
}

)JS"
R"JS(
// ---- User Timing (User Timing 3) and the performance timeline of its entries (Performance Timeline 2): marks and
// measures kept in the order made, read back by start time, and PerformanceObservers told of them in a task
var entryKey = {}, entryState = new WeakMap(), perfEntries = [], perfObservers = [], perfTaskQueued = false;
var timingNames = ['navigationStart', 'unloadEventStart', 'unloadEventEnd', 'redirectStart', 'redirectEnd', 'fetchStart', 'domainLookupStart',
  'domainLookupEnd', 'connectStart', 'connectEnd', 'secureConnectionStart', 'requestStart', 'responseStart', 'responseEnd', 'domLoading',
  'domInteractive', 'domContentLoadedEventStart', 'domContentLoadedEventEnd', 'domComplete', 'loadEventStart', 'loadEventEnd'];
class PerformanceEntry {
  constructor(key) { if (key !== entryKey) throw new TypeError('Illegal constructor'); }
  get name() { return entryState.get(this).name; }
  get entryType() { return entryState.get(this).type; }
  get startTime() { return entryState.get(this).start; }
  get duration() { return entryState.get(this).duration; }
  toJSON() { return { name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration }; }  // (WebIDL's default: this interface's)
}
function entryTime(v, what) {  // (a DOMHighResTimeStamp: not negative)
  v = Number(v);
  if (!(v >= 0)) throw new TypeError("Failed to execute '" + what + "': '" + v + "' is a negative time stamp.");
  return v;
}
class PerformanceMark extends PerformanceEntry {
  constructor(name, options) {
    super(entryKey);
    if (arguments.length < 1) throw new TypeError("Failed to construct 'PerformanceMark': 1 argument required, but only 0 present.");
    name = String(name);
    if (timingNames.indexOf(name) >= 0) throw new DOMException("Failed to construct 'PerformanceMark': '" + name + "' is part of the PerformanceTiming interface, and cannot be used as a mark name.", 'SyntaxError');
    options = options || {};
    var start = options.startTime === undefined ? performance.now() : entryTime(options.startTime, 'mark');
    entryState.set(this, { name: name, type: 'mark', start: start, duration: 0, detail: structuredClone(options.detail === undefined ? null : options.detail) });
  }
  get detail() { return entryState.get(this).detail; }
}
class PerformanceMeasure extends PerformanceEntry {
  constructor(key) { if (key !== entryKey) throw new TypeError('Illegal constructor'); super(entryKey); }
  get detail() { return entryState.get(this).detail; }
}
function markTime(v) {  // (convert a mark to a timestamp: a mark's name, the last one made of it, or a time)
  if (typeof v === 'string') {
    if (v === 'navigationStart') return 0;
    if (timingNames.indexOf(v) >= 0) throw new DOMException("Failed to execute 'measure' on 'Performance': '" + v + "' is not available here (no Navigation Timing).", 'InvalidAccessError');
    for (var i = perfEntries.length - 1; i >= 0; i--) { var s = entryState.get(perfEntries[i]); if (s.type === 'mark' && s.name === v) return s.start; }
    throw new DOMException("Failed to execute 'measure' on 'Performance': The mark '" + v + "' does not exist.", 'SyntaxError');
  }
  return entryTime(v, 'measure');
}
function queueEntry(e) {
  perfEntries.push(e);
  notifyObservers(e);
}
function notifyObservers(e) {  // (Performance Timeline 2, queue a PerformanceEntry: its observers, in a task)
  var type = entryState.get(e).type, told = false;
  perfObservers.forEach(function (o) { var s = entryState.get(o); if (s.types.indexOf(type) >= 0) { s.buffer.push(e); told = true; } });
  if (told && !perfTaskQueued) { perfTaskQueued = true; setTimeout(deliverPerformance, 0); }
}
function deliverPerformance() {
  perfTaskQueued = false;
  perfObservers.slice().forEach(function (o) {
    var s = entryState.get(o);
    if (!s.buffer.length) return;
    var list = s.buffer;
    s.buffer = [];
    try { s.callback.call(o, new PerformanceObserverEntryList(entryKey, list), o); } catch (x) { reportException(x); }
  });
}
function byTime(list) { return list.slice().sort(function (a, b) { return a.startTime - b.startTime; }); }
function entriesOf(list, name, type) { return byTime(list).filter(function (e) { return (name === undefined || e.name === String(name)) && (type === undefined || e.entryType === String(type)); }); }
performance.mark = function mark(name, options) {
  if (arguments.length < 1) throw new TypeError("Failed to execute 'mark' on 'Performance': 1 argument required, but only 0 present.");
  var m = new PerformanceMark(name, options);
  queueEntry(m);
  return m;
};
performance.measure = function measure(name, startOrOptions, endMark) {
  if (arguments.length < 1) throw new TypeError("Failed to execute 'measure' on 'Performance': 1 argument required, but only 0 present.");
  name = String(name);
  var o = startOrOptions !== null && typeof startOrOptions === 'object' && ['start', 'end', 'duration', 'detail'].some(function (k) { return startOrOptions[k] !== undefined; }) ? startOrOptions : null;
  if (o) {
    if (endMark !== undefined) throw new TypeError("Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object was passed, |end_mark| must not be passed.");
    if (o.start === undefined && o.end === undefined) throw new TypeError("Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object was passed, at least one of its 'start' or 'end' properties must be present.");
    if (o.start !== undefined && o.end !== undefined && o.duration !== undefined) throw new TypeError("Failed to execute 'measure' on 'Performance': If a non-empty PerformanceMeasureOptions object was passed, it must not have all of its 'start', 'duration', and 'end' properties defined");
  }
  var end = endMark !== undefined ? markTime(endMark)
          : o && o.end !== undefined ? markTime(o.end)
          : o && o.start !== undefined && o.duration !== undefined ? markTime(o.start) + entryTime(o.duration, 'measure')
          : performance.now();
  var start = o && o.start !== undefined ? markTime(o.start)
            : o && o.duration !== undefined && o.end !== undefined ? end - entryTime(o.duration, 'measure')
            : !o && startOrOptions !== undefined && startOrOptions !== null && typeof startOrOptions !== 'object' ? markTime(String(startOrOptions))
            : 0;
  var m = new PerformanceMeasure(entryKey);
  entryState.set(m, { name: name, type: 'measure', start: start, duration: end - start, detail: structuredClone(o && o.detail !== undefined ? o.detail : null) });
  queueEntry(m);
  return m;
};
performance.getEntries = function getEntries() { return byTime(perfEntries); };
performance.getEntriesByType = function getEntriesByType(type) { return entriesOf(perfEntries, undefined, type); };
performance.getEntriesByName = function getEntriesByName(name, type) { return entriesOf(perfEntries, name, type); };
function clearEntries(type) {
  return function (name) { perfEntries = perfEntries.filter(function (e) { var s = entryState.get(e); return s.type !== type || (name !== undefined && s.name !== String(name)); }); };
}
performance.clearMarks = clearEntries('mark');
performance.clearMeasures = clearEntries('measure');
class PerformanceObserverEntryList {
  constructor(key, list) { if (key !== entryKey) throw new TypeError('Illegal constructor'); entryState.set(this, list); }
  getEntries() { return byTime(entryState.get(this)); }
  getEntriesByType(type) { return entriesOf(entryState.get(this), undefined, type); }
  getEntriesByName(name, type) { return entriesOf(entryState.get(this), name, type); }
}
var supportedTypes = Object.freeze(['mark', 'measure']);
class PerformanceObserver {
  constructor(callback) {
    if (typeof callback !== 'function') throw new TypeError("Failed to construct 'PerformanceObserver': The callback provided as parameter 1 is not a function.");
    entryState.set(this, { callback: callback, types: [], buffer: [], mode: null });
  }
  observe(options) {
    var s = entryState.get(this), fail = function (m) { throw new TypeError("Failed to execute 'observe' on 'PerformanceObserver': " + m); };
    options = options || {};
    var multiple = options.entryTypes !== undefined, single = options.type !== undefined;
    if (!multiple && !single) fail("either an 'entryTypes' or 'type' member must be present.");
    if (multiple && (single || options.buffered !== undefined)) fail("An observe() call must not include both entryTypes and type arguments.");
    var mode = multiple ? 'multiple' : 'single';
    if (s.mode && s.mode !== mode) throw new DOMException("Failed to execute 'observe' on 'PerformanceObserver': This observer has already been registered with a different type of observation.", 'InvalidModificationError');
    s.mode = mode;
    var types = multiple ? Array.from(options.entryTypes, String).filter(function (t) { return supportedTypes.indexOf(t) >= 0; }) : [String(options.type)].filter(function (t) { return supportedTypes.indexOf(t) >= 0; });
    if (!types.length) return;
    s.types = multiple ? types : s.types.concat(types.filter(function (t) { return s.types.indexOf(t) < 0; }));
    if (perfObservers.indexOf(this) < 0) perfObservers.push(this);
    if (single && options.buffered) {
      var had = perfEntries.filter(function (e) { return entryState.get(e).type === types[0]; });
      if (had.length) { s.buffer = s.buffer.concat(had); if (!perfTaskQueued) { perfTaskQueued = true; setTimeout(deliverPerformance, 0); } }
    }
  }
  disconnect() { var s = entryState.get(this); s.buffer = []; s.types = []; s.mode = null; perfObservers = perfObservers.filter(function (o) { return o !== this; }, this); }
  takeRecords() { var s = entryState.get(this), r = s.buffer; s.buffer = []; return r; }
  static get supportedEntryTypes() { return supportedTypes; }
}
[['PerformanceEntry', PerformanceEntry], ['PerformanceMark', PerformanceMark], ['PerformanceMeasure', PerformanceMeasure], ['PerformanceObserver', PerformanceObserver],
 ['PerformanceObserverEntryList', PerformanceObserverEntryList]].forEach(function (c) {
  Object.defineProperty(c[1].prototype, Symbol.toStringTag, { value: c[0], configurable: true });
  Object.defineProperty(G, c[0], { value: c[1], writable: true, configurable: true });
});
)JS"
R"JS(
// ---- Navigation Timing 2: the document's navigation as a PerformanceNavigationTiming entry (from the time origin,
// where the navigation started; its fetch at once, the response at its end), and the legacy performance.timing (on
// the epoch's clock, 0 for what has not happened) and performance.navigation
var navTimes = G.__navTimes;
delete G.__navTimes;
function navTime(i) { var t = navTimes()[i]; return t < 0 ? 0 : t; }
// (a resource's entry keeps its attributes as `rt`: see the Resource Timing block)
var resourceNames = ['initiatorType', 'deliveryType', 'nextHopProtocol', 'workerStart', 'redirectStart', 'redirectEnd', 'fetchStart', 'domainLookupStart',
  'domainLookupEnd', 'connectStart', 'connectEnd', 'secureConnectionStart', 'requestStart', 'firstInterimResponseStart', 'finalResponseHeadersStart',
  'responseStart', 'responseEnd', 'transferSize', 'encodedBodySize', 'decodedBodySize', 'responseStatus', 'renderBlockingStatus', 'contentType'];
class PerformanceResourceTiming extends PerformanceEntry {
  constructor(key) { if (key !== entryKey) throw new TypeError('Illegal constructor'); super(entryKey); }
  toJSON() {
    var j = PerformanceEntry.prototype.toJSON.call(this), self = this;
    resourceNames.forEach(function (k) { j[k] = self[k]; });
    j.serverTiming = this.serverTiming;  // (Server Timing's partial interface)
    return j;
  }
}
resourceNames.forEach(function (k) {
  Object.defineProperty(PerformanceResourceTiming.prototype, k, { get: function () { return entryState.get(this).rt[k]; }, enumerable: true, configurable: true });
});
class PerformanceNavigationTiming extends PerformanceResourceTiming {
  constructor(key) { if (key !== entryKey) throw new TypeError('Illegal constructor'); super(entryKey); }
  get initiatorType() { return 'navigation'; }
  get nextHopProtocol() { return 'http/1.1'; }
  get workerStart() { return 0; }
  get redirectStart() { return 0; }
  get redirectEnd() { return 0; }
  get fetchStart() { return 0; }
  get domainLookupStart() { return 0; }
  get domainLookupEnd() { return 0; }
  get connectStart() { return 0; }
  get connectEnd() { return 0; }
  get secureConnectionStart() { return 0; }
  get requestStart() { return 0; }
  get responseStart() { return navTime(0); }
  get responseEnd() { return navTime(0); }
  get transferSize() { return 0; }
  get encodedBodySize() { return 0; }
  get decodedBodySize() { return 0; }
  get unloadEventStart() { return navTime(9); }
  get unloadEventEnd() { return navTime(10); }
  get domInteractive() { return navTime(3); }
  get domContentLoadedEventStart() { return navTime(4); }
  get domContentLoadedEventEnd() { return navTime(5); }
  get domComplete() { return navTime(6); }
  get loadEventStart() { return navTime(7); }
  get loadEventEnd() { return navTime(8); }
  get type() { return ['navigate', 'reload', 'back_forward'][navTimes()[1]] || 'navigate'; }
  get redirectCount() { return navTimes()[2]; }
  get deliveryType() { return ''; }
  get firstInterimResponseStart() { return 0; }
  get finalResponseHeadersStart() { return navTime(0); }
  get responseStatus() { return navTimes()[11]; }
  get renderBlockingStatus() { return 'non-blocking'; }
  get contentType() { return document.contentType; }
  toJSON() {
    var j = PerformanceResourceTiming.prototype.toJSON.call(this), self = this;
    ['unloadEventStart', 'unloadEventEnd', 'domInteractive', 'domContentLoadedEventStart', 'domContentLoadedEventEnd', 'domComplete', 'loadEventStart',
     'loadEventEnd', 'type', 'redirectCount'].forEach(function (k) { j[k] = self[k]; });
    return j;
  }
}
var navEntry = new PerformanceNavigationTiming(entryKey);
entryState.set(navEntry, { name: location.href, type: 'navigation', start: 0, duration: 0, detail: null });
Object.defineProperty(navEntry, 'duration', { get: function () { return navTime(8); }, configurable: true });
perfEntries.push(navEntry);
addEventListener('load', function () { setTimeout(function () {  // (once the load event is over: told to observers)
  perfObservers.forEach(function (o) { var s = entryState.get(o); if (s.types.indexOf('navigation') >= 0) s.buffer.push(navEntry); });
  if (!perfTaskQueued) { perfTaskQueued = true; setTimeout(deliverPerformance, 0); }
}, 0); });
class PerformanceTiming {
  constructor(key) { if (key !== entryKey) throw new TypeError('Illegal constructor'); }
  toJSON() { var j = {}, self = this; timingNames.forEach(function (k) { j[k] = self[k]; }); return j; }
}
timingNames.forEach(function (k) {
  var at = { navigationStart: 'start', fetchStart: 'start', domainLookupStart: 'start', domainLookupEnd: 'start', connectStart: 'start', connectEnd: 'start',
    requestStart: 'start', responseStart: 0, responseEnd: 0, domLoading: 0, domInteractive: 3, domContentLoadedEventStart: 4, domContentLoadedEventEnd: 5,
    domComplete: 6, loadEventStart: 7, loadEventEnd: 8, unloadEventStart: 9, unloadEventEnd: 10 }[k];
  Object.defineProperty(PerformanceTiming.prototype, k, { get: function () {
    if (at === undefined) return 0;
    // (an unsigned long long: WebIDL 3.2.? converts the time by truncating it)
    if (at === 'start') return Math.floor(performance.timeOrigin);
    var t = navTimes()[at];
    return t < 0 ? 0 : Math.floor(performance.timeOrigin + t);
  }, enumerable: true, configurable: true });
});
class PerformanceNavigation {
  constructor(key) { if (key !== entryKey) throw new TypeError('Illegal constructor'); }
  get type() { var t = navTimes()[1]; return t === 2 ? 2 : t === 1 ? 1 : 0; }
  get redirectCount() { return navTimes()[2]; }
  toJSON() { return { type: this.type, redirectCount: this.redirectCount }; }
}
[['TYPE_NAVIGATE', 0], ['TYPE_RELOAD', 1], ['TYPE_BACK_FORWARD', 2], ['TYPE_RESERVED', 255]].forEach(function (c) {
  Object.defineProperty(PerformanceNavigation, c[0], { value: c[1], enumerable: true });
  Object.defineProperty(PerformanceNavigation.prototype, c[0], { value: c[1], enumerable: true });
});
var timingObject = new PerformanceTiming(entryKey), navigationObject = new PerformanceNavigation(entryKey);
Object.defineProperty(performance, 'timing', { get: function () { return timingObject; }, enumerable: true, configurable: true });
Object.defineProperty(performance, 'navigation', { get: function () { return navigationObject; }, enumerable: true, configurable: true });
[['PerformanceResourceTiming', PerformanceResourceTiming], ['PerformanceNavigationTiming', PerformanceNavigationTiming], ['PerformanceTiming', PerformanceTiming],
 ['PerformanceNavigation', PerformanceNavigation]].forEach(function (c) {
  Object.defineProperty(c[1].prototype, Symbol.toStringTag, { value: c[0], configurable: true });
  Object.defineProperty(G, c[0], { value: c[1], writable: true, configurable: true });
});
)JS"
R"JS(
// ---- User activation (HTML 6.4.3): navigator.userActivation tells whether the window has had a user's activation
// (hasBeenActive: sticky) and has one now (isActive: transient)
var activationNative = G.__userActivation;
delete G.__userActivation;
var activationKey = {};
class UserActivation {
  constructor(key) { if (key !== activationKey) throw new TypeError('Illegal constructor'); }
  get hasBeenActive() { return activationNative(true); }
  get isActive() { return activationNative(false); }
}
Object.defineProperty(UserActivation.prototype, Symbol.toStringTag, { value: 'UserActivation', configurable: true });
Object.defineProperty(G, 'UserActivation', { value: UserActivation, writable: true, configurable: true });
var userActivationObject = new UserActivation(activationKey);
Object.defineProperty(navigator, 'userActivation', { get: function () { return userActivationObject; }, enumerable: true, configurable: true });
// The legacy returnValue of an event (DOM 2.2): true until it is canceled, and set to false it cancels it. A
// BeforeUnloadEvent's (HTML 7.4.?) is a string instead, '' at first: any other asks the user to confirm leaving the
// page. BeforeUnloadEvent has no constructor.
Object.defineProperty(Event.prototype, 'returnValue', {
  get: function () { return !this.defaultPrevented; },
  set: function (v) { if (!v) this.preventDefault(); },
  enumerable: true, configurable: true
});
var unloadReturns = new WeakMap(), beforeUnloadProto = G.BeforeUnloadEvent.prototype;
var BeforeUnloadEventCtor = function BeforeUnloadEvent() { throw new TypeError("Failed to construct 'BeforeUnloadEvent': Illegal constructor"); };
Object.setPrototypeOf(BeforeUnloadEventCtor, Event);
Object.defineProperty(BeforeUnloadEventCtor, 'prototype', { value: beforeUnloadProto, writable: false, enumerable: false, configurable: false });
Object.defineProperty(beforeUnloadProto, 'constructor', { value: BeforeUnloadEventCtor, writable: true, configurable: true });
Object.defineProperty(beforeUnloadProto, 'returnValue', {
  get: function () { return unloadReturns.has(this) ? unloadReturns.get(this) : ''; },
  set: function (v) { unloadReturns.set(this, String(v)); },
  enumerable: true, configurable: true
});
Object.defineProperty(G, 'BeforeUnloadEvent', { value: BeforeUnloadEventCtor, writable: true, configurable: true });
)JS"
R"JS(
// ---- Server Timing: a resource's and a navigation's entry have serverTiming, the metrics of its response's
// Server-Timing headers (a combined string, '' when the timing info has none), a new frozen array of new
// PerformanceServerTiming objects each time it is read (its getter steps parse the headers again).
// Fetch's "get, decode, and split" splits the headers at the commas outside quoted strings. A field is then read as
// the spec's tests and browsers read it: a token for the metric name, then parameters after each ";", a token name
// (ASCII case-insensitive: the first of each counts, one without "=" too) and a token or quoted-string value,
// anything else up to the next ";" ignored. (The prose of "parse a server-timing header field" lets a name run to the
// next ";" and a parameter's name to the next "=", past a ";", and compares names case-sensitively.) A field without a
// name is dropped: Chrome drops the fields after it too.
var serverTimingKey = {}, serverTimingState = new WeakMap();
class PerformanceServerTiming {
  constructor(key) { if (key !== serverTimingKey) throw new TypeError('Illegal constructor'); }
  get name() { return serverTimingState.get(this).name; }
  get duration() { return serverTimingState.get(this).duration; }
  get description() { return serverTimingState.get(this).description; }
  toJSON() { return { name: this.name, duration: this.duration, description: this.description }; }
}
// Fetch 2.2, collect an HTTP quoted string from s at i (a '"'), its value extracted: [the value, where it ends]
function httpQuotedString(s, i) {
  var v = '';
  for (i++; ;) {
    var j = i;
    while (j < s.length && s[j] !== '"' && s[j] !== '\\') j++;
    v += s.slice(i, j);
    i = j;
    if (i >= s.length) break;
    if (s[i++] !== '\\') break;
    if (i >= s.length) { v += '\\'; break; }
    v += s[i++];
  }
  return [v, i];
}
// Fetch 2.2, split: a header's values, at the commas outside quoted strings, without the tabs and spaces around them
function splitHeaderValues(s) {
  var values = [], cur = '', i = 0;
  for (;;) {
    var j = i;
    while (j < s.length && s[j] !== '"' && s[j] !== ',') j++;
    cur += s.slice(i, j);
    i = j;
    if (i < s.length && s[i] === '"') {
      j = httpQuotedString(s, i)[1];
      cur += s.slice(i, j);
      i = j;
      if (i < s.length) continue;
    }
    values.push(cur.replace(/^[\t ]+|[\t ]+$/g, ''));
    cur = '';
    if (i >= s.length) return values;
    i++;
  }
}
// HTML 2.3.4.3, the rules for parsing floating-point number values: null for an error (as for a value that rounds
// past the largest double), and never -0
function htmlFloat(s) {
  var m = /^[\t\n\f\r ]*([-+]?)(\d+|(?=\.\d))(?:\.(\d*))?(?:[eE]([-+]?\d+))?/.exec(s);
  if (!m) return null;
  var v = Number(m[1] + (m[2] || '0') + '.' + (m[3] || '0') + 'e' + (m[4] || '0'));
  return isFinite(v) ? v + 0 : null;
}
function serverTimingMetric(field) {
  var i = 0;
  var take = function (re) { var m = re.exec(field.slice(i)); i += m ? m[0].length : 0; return m ? m[0] : ''; };
  var token = /^[!#$%&'*+\-.^_`|~0-9A-Za-z]+/, ows = /^[\t ]*/;
  var toNextParameter = function () { var j = field.indexOf(';', i); i = j < 0 ? field.length : j; };
  take(ows);
  var name = take(token);
  if (!name) return null;
  toNextParameter();
  var params = new Map();
  while (i < field.length) {
    i++;
    take(ows);
    var param = take(token).toLowerCase(), value = '';
    take(ows);
    if (field[i] === '=') {
      i++;
      take(ows);
      if (field[i] === '"') { var q = httpQuotedString(field, i); value = q[0]; i = q[1]; }
      else value = take(token);
    }
    toNextParameter();
    if (param && !params.has(param)) params.set(param, value);
  }
  var metric = new PerformanceServerTiming(serverTimingKey), dur = params.has('dur') ? htmlFloat(params.get('dur')) : 0;
  serverTimingState.set(metric, { name: name, duration: dur === null ? 0 : dur, description: params.has('desc') ? params.get('desc') : '' });
  return metric;
}
function serverTimingList(headers) {
  var list = [];
  if (headers) splitHeaderValues(headers).forEach(function (field) { var m = serverTimingMetric(field); if (m) list.push(m); });
  return Object.freeze(list);
}
Object.defineProperty(PerformanceResourceTiming.prototype, 'serverTiming', {
  get: function () { return serverTimingList(entryState.get(this).rt.serverTiming); }, enumerable: true, configurable: true
});
Object.defineProperty(PerformanceNavigationTiming.prototype, 'serverTiming', {
  get: function () { return serverTimingList(navTimes()[12]); }, enumerable: true, configurable: true
});
Object.defineProperty(PerformanceServerTiming.prototype, Symbol.toStringTag, { value: 'PerformanceServerTiming', configurable: true });
Object.defineProperty(G, 'PerformanceServerTiming', { value: PerformanceServerTiming, writable: true, configurable: true });
)JS"
R"JS(
// ---- Resource Timing (Resource Timing 3, 4): an entry for each resource fetched, as the browser tells
// __resourceHook (its times from the time origin; what a failed TAO check or a response that is not CORS-same-origin
// hides already 0 or ''). Its observers are told of it; it joins the buffer while there is room for it (250 resource
// entries at first), else waits in a secondary buffer for a resourcetimingbufferfull event at the performance object,
// whose listeners may make room, after which what still does not fit is dropped. (The transfer size is the encoded
// body's plus 300 for the headers: nothing is cached.)
var resourceLimit = 250, resourceCount = 0, resourceSecondary = [], resourceFullPending = false;
G.__resourceHook(function (a) {
  var e = new PerformanceResourceTiming(entryKey), fetchStart = a[5], allowed = a[14];
  var rt = { initiatorType: a[1], deliveryType: '', nextHopProtocol: a[12], workerStart: 0, redirectStart: a[3], redirectEnd: a[4], fetchStart: fetchStart,
    domainLookupStart: allowed ? fetchStart : 0, domainLookupEnd: allowed ? fetchStart : 0, connectStart: allowed ? fetchStart : 0,
    connectEnd: allowed ? fetchStart : 0, secureConnectionStart: allowed && a[15] ? fetchStart : 0, requestStart: allowed ? fetchStart : 0,
    firstInterimResponseStart: 0, finalResponseHeadersStart: a[6], responseStart: a[6], responseEnd: a[7], transferSize: a[8] + 300,
    encodedBodySize: a[8], decodedBodySize: a[9], responseStatus: a[10], renderBlockingStatus: a[13] ? 'blocking' : 'non-blocking', contentType: a[11],
    serverTiming: a[16] };
  entryState.set(e, { name: a[0], type: 'resource', start: a[2], duration: a[7] ? a[7] - a[2] : 0, detail: null, rt: rt });
  notifyObservers(e);
  if (resourceCount < resourceLimit && !resourceFullPending) { perfEntries.push(e); resourceCount++; return; }
  if (!resourceFullPending) { resourceFullPending = true; setTimeout(resourceBufferFull, 0); }
  resourceSecondary.push(e);
});
delete G.__resourceHook;
function copySecondaryBuffer() {
  while (resourceSecondary.length && resourceCount < resourceLimit) { perfEntries.push(resourceSecondary.shift()); resourceCount++; }
}
function resourceBufferFull() {
  while (resourceSecondary.length) {
    var before = resourceSecondary.length;
    if (resourceCount >= resourceLimit) browserDispatch(performance, new Event('resourcetimingbufferfull'));
    copySecondaryBuffer();
    if (resourceSecondary.length >= before) resourceSecondary = [];  // (no room was made: the rest are dropped)
  }
  resourceFullPending = false;
}
performance.clearResourceTimings = function clearResourceTimings() {
  perfEntries = perfEntries.filter(function (e) { return entryState.get(e).type !== 'resource'; });
  resourceCount = 0;
};
performance.setResourceTimingBufferSize = function setResourceTimingBufferSize(maxSize) {
  if (arguments.length < 1) throw new TypeError("Failed to execute 'setResourceTimingBufferSize' on 'Performance': 1 argument required, but only 0 present.");
  resourceLimit = Number(maxSize) >>> 0;  // (an unsigned long; entries already in the buffer stay)
};
)JS"
R"JS(
// ---- Paint Timing (Paint Timing 5): first-paint and first-contentful-paint, each once, as the browser marks them at a
// rendering update (__paintHook(name, time)). Without a presentation time (presentationTime null) startTime is
// paintTime, the rendering update's end time; duration 0.
class PerformancePaintTiming extends PerformanceEntry {
  constructor(key) { if (key !== entryKey) throw new TypeError('Illegal constructor'); super(entryKey); }
  toJSON() {
    var j = PerformanceEntry.prototype.toJSON.call(this);
    j.paintTime = this.paintTime;
    j.presentationTime = this.presentationTime;
    return j;
  }
}
Object.defineProperty(PerformancePaintTiming.prototype, 'paintTime', { get: function () { return entryState.get(this).paintTime; }, enumerable: true, configurable: true });
Object.defineProperty(PerformancePaintTiming.prototype, 'presentationTime', { get: function () { return null; }, enumerable: true, configurable: true });
Object.defineProperty(PerformancePaintTiming.prototype, Symbol.toStringTag, { value: 'PerformancePaintTiming', configurable: true });
Object.defineProperty(G, 'PerformancePaintTiming', { value: PerformancePaintTiming, writable: true, configurable: true });
G.__paintHook(function (name, time) {
  var e = new PerformancePaintTiming(entryKey);
  entryState.set(e, { name: name, type: 'paint', start: time, duration: 0, detail: null, paintTime: time });
  queueEntry(e);
});
delete G.__paintHook;
supportedTypes = Object.freeze(['mark', 'measure', 'navigation', 'paint', 'resource']);  // (every entry type there is now)
)JS"
R"JS(
// ---- CompressionStream and DecompressionStream (WHATWG Compression): transform streams of bytes in the deflate,
// deflate-raw and gzip formats. What comes in is gathered and handed on at the end of the stream (__compression).
var compressionNative = G.__compression;
delete G.__compression;
var compressionFormats = { 'deflate-raw': 0, deflate: 1, gzip: 2 };
function compressionTransform(what, format, compress) {
  if (!(format in compressionFormats)) throw new TypeError("Failed to construct '" + what + "': Unsupported compression format: '" + format + "'");
  var chunks = [], size = 0;
  return new TransformStream({
    transform: function (chunk) {
      if (!(chunk instanceof ArrayBuffer) && !ArrayBuffer.isView(chunk)) throw new TypeError("The provided value is not of type '(ArrayBuffer or ArrayBufferView)'");
      var b = chunk instanceof ArrayBuffer ? new Uint8Array(chunk) : new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength);
      chunks.push(b.slice());
      size += b.length;
    },
    flush: function (controller) {
      var all = new Uint8Array(size), at = 0;
      for (var c of chunks) { all.set(c, at); at += c.length; }
      var out = compressionNative(compress, compressionFormats[format], all);
      if (out === null) throw new TypeError('The compressed data was not valid.');
      if (out.byteLength) controller.enqueue(new Uint8Array(out));
    }
  });
}
class CompressionStream {
  constructor(format) {
    if (arguments.length < 1) throw new TypeError("Failed to construct 'CompressionStream': 1 argument required, but only 0 present.");
    var ts = compressionTransform('CompressionStream', String(format), true);
    Object.defineProperty(this, 'readable', { value: ts.readable, enumerable: true });
    Object.defineProperty(this, 'writable', { value: ts.writable, enumerable: true });
  }
}
class DecompressionStream {
  constructor(format) {
    if (arguments.length < 1) throw new TypeError("Failed to construct 'DecompressionStream': 1 argument required, but only 0 present.");
    var ts = compressionTransform('DecompressionStream', String(format), false);
    Object.defineProperty(this, 'readable', { value: ts.readable, enumerable: true });
    Object.defineProperty(this, 'writable', { value: ts.writable, enumerable: true });
  }
}
G.CompressionStream = CompressionStream; G.DecompressionStream = DecompressionStream;
)JS"
R"JS(
// ---- dialogs (HTML 4.11.4) and popovers (6.12): the top layer is native (__topLayer: TL_ bits 1 in it, 2 modal,
// 4 a popover showing); the rest is here
var topLayer = G.__topLayer, TL_IN = 1, TL_MODAL = 2, TL_POPOVER = 4;
delete G.__topLayer;
var returnValues = new WeakMap(), dialogOpeners = new WeakMap();
function flagsOf(el) { return topLayer(el); }
function setFlags(el, f) { topLayer(el, f); }
prop(HTMLDialogElement, 'returnValue', function () { return returnValues.get(this) || ''; }, function (v) { returnValues.set(this, String(v)); });
function focusDialog(d) {  // the dialog focusing steps: its autofocus element, else the dialog
  var target = d.querySelector('[autofocus]') || d;
  dialogOpeners.set(d, document.activeElement);
  try { target.focus(); } catch (e) {}
}
HTMLDialogElement.prototype.show = function () {
  if (this.hasAttribute('open')) {
    if (!(flagsOf(this) & TL_MODAL)) return;
    throw domError('InvalidStateError', "The dialog is already open as a modal dialog.");
  }
  if (flagsOf(this) & TL_POPOVER) throw domError('InvalidStateError', 'The dialog is already open as a popover.');
  this.setAttribute('open', '');
  focusDialog(this);
};
HTMLDialogElement.prototype.showModal = function () {
  if (this.hasAttribute('open')) {
    if (flagsOf(this) & TL_MODAL) return;
    throw domError('InvalidStateError', 'The dialog is already open as a non-modal dialog.');
  }
  if (!this.isConnected) throw domError('InvalidStateError', 'The dialog is not in a document.');
  if (flagsOf(this) & TL_POPOVER) throw domError('InvalidStateError', 'The dialog is already open as a popover.');
  this.setAttribute('open', '');
  setFlags(this, TL_IN | TL_MODAL);
  focusDialog(this);
};
function closeDialog(d, result) {  // close the dialog (4.11.4): the close event follows in a task
  if (!d.hasAttribute('open')) return;
  d.removeAttribute('open');
  if (flagsOf(d) & TL_MODAL) setFlags(d, flagsOf(d) & ~(TL_IN | TL_MODAL));
  if (result !== undefined && result !== null) returnValues.set(d, String(result));
  var opener = dialogOpeners.get(d);
  dialogOpeners.delete(d);
  if (opener && opener.isConnected && d.contains(document.activeElement)) try { opener.focus(); } catch (e) {}
  setTimeout(function () { browserDispatch(d, new Event('close')); }, 0);
}
HTMLDialogElement.prototype.close = function (result) { closeDialog(this, result); };
HTMLDialogElement.prototype.requestClose = function (result) {
  if (!this.hasAttribute('open')) return;
  if (browserDispatch(this, new Event('cancel', { cancelable: true }))) closeDialog(this, result);
};
// popovers: the attribute's state (auto, manual, hint), and the ones showing, the auto ones in a stack
function popoverState(el) {
  var v = el.getAttribute('popover');
  if (v === null) return null;
  v = v.toLowerCase();
  return v === '' || v === 'auto' ? 'auto' : v === 'hint' ? 'hint' : 'manual';
}
prop(HTMLElement, 'popover', function () { return popoverState(this); }, function (v) { if (v === null) this.removeAttribute('popover'); else this.setAttribute('popover', v); });
var autoPopovers = [];  // showing, in the order they were shown
function checkPopover(el, showing) {  // check popover validity (6.12.1): false when it is already as wanted
  if (popoverState(el) === null) throw domError('NotSupportedError', 'The element is not a popover.');
  if (!!(flagsOf(el) & TL_POPOVER) === showing) return false;
  if (!el.isConnected) throw domError('InvalidStateError', 'The popover is not in a document.');
  if (el instanceof HTMLDialogElement && el.hasAttribute('open') && !(flagsOf(el) & TL_POPOVER)) throw domError('InvalidStateError', 'The popover is an open dialog.');
  if (document.fullscreenElement === el) throw domError('InvalidStateError', 'The popover is fullscreen.');
  return true;
}
function toggleEvent(type, el, oldState, newState, cancelable) {
  var e = new Event(type, { cancelable: !!cancelable });
  Object.defineProperty(e, 'oldState', { value: oldState, enumerable: true });
  Object.defineProperty(e, 'newState', { value: newState, enumerable: true });
  Object.setPrototypeOf(e, ToggleEvent.prototype);
  return browserDispatch(el, e);
}
var toggleTasks = new WeakMap();  // a pending toggle event, which a quick change back coalesces with (6.12.1)
function queueToggle(el, oldState, newState) {
  var pending = toggleTasks.get(el);
  if (pending) { pending.newState = newState; return; }
  var task = { oldState: oldState, newState: newState };
  toggleTasks.set(el, task);
  setTimeout(function () { toggleTasks.delete(el); if (task.oldState !== task.newState) toggleEvent('toggle', el, task.oldState, task.newState, false); }, 0);
}
// the popover an element sits in, or the one it invokes from (its nearest inclusive ancestor that is a showing popover)
function popoverOf(node) {
  for (var n = node; n; n = n.parentNode || n.host) if (n.nodeType === 1 && (flagsOf(n) & TL_POPOVER)) return n;
  return null;
}
function hideAbove(keep) {  // hide all popovers until: those over `keep`, or every auto popover when it is null
  for (var i = autoPopovers.length - 1; i >= 0; i--) {
    var p = autoPopovers[i];
    if (p === keep) break;
    if (keep && p.contains(keep)) break;
    hidePopover(p, true);
  }
}
function showPopover(el, source) {
  if (!checkPopover(el, true)) return;
  if (!toggleEvent('beforetoggle', el, 'closed', 'open', true)) return;
  if (!checkPopover(el, true)) return;
  if (popoverState(el) !== 'manual') {
    hideAbove(popoverOf(source) || popoverOf(el.parentNode));
    autoPopovers.push(el);
  }
  setFlags(el, flagsOf(el) | TL_IN | TL_POPOVER);
  queueToggle(el, 'closed', 'open');
}
function hidePopover(el, fireEvents) {
  if (!(flagsOf(el) & TL_POPOVER)) return;
  var i = autoPopovers.indexOf(el);
  if (i >= 0) { hideAbove(el); autoPopovers.splice(autoPopovers.indexOf(el), 1); }
  if (fireEvents) toggleEvent('beforetoggle', el, 'open', 'closed', false);
  setFlags(el, flagsOf(el) & ~(TL_IN | TL_POPOVER));
  if (fireEvents) queueToggle(el, 'open', 'closed');
}
HTMLElement.prototype.showPopover = function (options) { showPopover(this, options && options.source); };
HTMLElement.prototype.hidePopover = function () { if (checkPopover(this, false)) hidePopover(this, true); };
HTMLElement.prototype.togglePopover = function (options) {
  var force = typeof options === 'boolean' ? options : options && 'force' in options ? !!options.force : undefined;
  var showing = !!(flagsOf(this) & TL_POPOVER);
  if (showing && force !== true) this.hidePopover();
  else if (!showing && force !== false) showPopover(this, options && options.source);
  else checkPopover(this, showing);
  return !!(flagsOf(this) & TL_POPOVER);
};
// popovertarget (6.12.3): the element it names, which its activation shows, hides or toggles
var explicitTargets = new WeakMap();  // a popoverTargetElement set by a script (an attr-associated element, 2.6.1)
[HTMLButtonElement, HTMLInputElement].forEach(function (c) {
  prop(c, 'popoverTargetElement', function () {
    var set = explicitTargets.get(this);
    if (set && set.isConnected && set.getRootNode() === this.getRootNode()) return set;
    var id = this.getAttribute('popovertarget');
    if (!id) return null;
    for (var e of this.getRootNode().querySelectorAll('*')) if (e.id === id) return popoverState(e) !== null ? e : null;
    return null;
  }, function (el) {
    if (el === null) { explicitTargets.delete(this); this.removeAttribute('popovertarget'); return; }
    if (!(el instanceof Element)) throw new TypeError("Failed to set the 'popoverTargetElement' property: The value is not an Element.");
    explicitTargets.set(this, el);
    this.setAttribute('popovertarget', '');
  });
  prop(c, 'popoverTargetAction', function () { var a = (this.getAttribute('popovertargetaction') || '').toLowerCase(); return a === 'show' || a === 'hide' ? a : 'toggle'; },
    function (v) { this.setAttribute('popovertargetaction', v); });
});
// close requests (6.8.2), light dismiss (6.12.2), the dialog method and button activation: what the browser asks for
G.__overlayHooks({
  closeRequest: function () {  // Esc: the topmost of the top layer that a close request closes
    var top = autoPopovers[autoPopovers.length - 1];
    if (top) { hidePopover(top, true); return true; }
    var modal = Array.prototype.filter.call(document.querySelectorAll('dialog'), function (d) { return flagsOf(d) & TL_MODAL; }).pop();
    if (modal) { modal.requestClose(); return true; }
    return false;
  },
  activated: function (button) {
    var type = button.type;
    if (button.disabled) return;
    if (type === 'reset') { if (button.form) button.form.reset(); return; }
    var target = button.popoverTargetElement;
    if (!target || (button.form && type === 'submit')) return;
    var action = button.popoverTargetAction, showing = !!(flagsOf(target) & TL_POPOVER);
    if (showing && action !== 'show') target.hidePopover();
    else if (!showing && action !== 'hide') showPopover(target, button);
  },
  closeDialog: function (dialog, result) { closeDialog(dialog, result === null ? undefined : result); }
});
delete G.__overlayHooks;
addEventListener('pointerdown', function (e) {  // a press outside the auto popovers closes those it is not in
  if (!autoPopovers.length) return;
  var t = e.target, invoked = t && t.closest && t.closest('[popovertarget]');
  hideAbove(popoverOf(t) || (invoked && invoked.popoverTargetElement && (flagsOf(invoked.popoverTargetElement) & TL_POPOVER) ? invoked.popoverTargetElement : null));
}, true);
)JS"
R"JS(

// ---- the text control selection APIs (HTML 4.10.20.8): for a textarea, and an input of the types they apply to
// (4.10.5.1.2: text, search, url, tel and password; select() also email, number and the date and time types).
// Windows has no "none" direction: it reads as "forward". A change of the selection queues select at the control
// and schedules a selectionchange there (Selection API 2, 3), both bubbling.
var textSelection = G.__textSelection;
delete G.__textSelection;
var selectionTypes = ['text', 'search', 'url', 'tel', 'password'], selectTypes = selectionTypes.concat(['email', 'number', 'date', 'month', 'week', 'time', 'datetime-local']);
function selectionApplies(el, what, write) {
  if (el instanceof HTMLTextAreaElement || selectionTypes.indexOf(el.type) >= 0) return true;
  if (write) throw new DOMException("Failed to " + (what.slice(-2) === '()' ? "execute '" + what.slice(0, -2) + "' on" : "set the '" + what + "' property on") + " 'HTMLInputElement': The input element's type ('" + el.type + "') does not support selection.", 'InvalidStateError');
  return false;
}
var directions = ['none', 'forward', 'backward'], scheduledSelectionChange = new WeakSet();
function setSelectionRange(el, start, end, direction) {  // set the selection range
  var before = textSelection.get(el), len = el.value.length;
  start = start === null ? 0 : start; end = end === null ? 0 : end;
  if (end > len) end = len;
  if (start > end) start = end;
  var d = direction === 'forward' ? 1 : direction === 'backward' ? 2 : 1;  // (no "none" here: forward)
  textSelection.set(el, start, end, d);
  var after = textSelection.get(el);
  if (after[0] === before[0] && after[1] === before[1] && after[2] === before[2]) return;
  setTimeout(function () { browserDispatch(el, new Event('select', { bubbles: true })); }, 0);
  if (scheduledSelectionChange.has(el)) return;
  scheduledSelectionChange.add(el);
  setTimeout(function () { scheduledSelectionChange.delete(el); browserDispatch(el, new Event('selectionchange', { bubbles: true })); }, 0);
}
function offsetArg(v) { return v === null ? 0 : v >>> 0; }  // (WebIDL unsigned long: ToUint32)
[HTMLInputElement, HTMLTextAreaElement].forEach(function (c) {
  prop(c, 'selectionStart', function () { return selectionApplies(this, 'selectionStart') ? textSelection.get(this)[0] : null; }, function (v) {
    selectionApplies(this, 'selectionStart', true);
    v = offsetArg(v);
    var end = textSelection.get(this)[1];
    setSelectionRange(this, v, end < v ? v : end, this.selectionDirection);
  });
  prop(c, 'selectionEnd', function () { return selectionApplies(this, 'selectionEnd') ? textSelection.get(this)[1] : null; }, function (v) {
    selectionApplies(this, 'selectionEnd', true);
    setSelectionRange(this, textSelection.get(this)[0], offsetArg(v), this.selectionDirection);
  });
  prop(c, 'selectionDirection', function () { return selectionApplies(this, 'selectionDirection') ? directions[textSelection.get(this)[2] || 1] : null; }, function (v) {
    selectionApplies(this, 'selectionDirection', true);
    var s = textSelection.get(this);
    setSelectionRange(this, s[0], s[1], String(v));
  });
  c.prototype.setSelectionRange = function setSelectionRange_(start, end, direction) {
    selectionApplies(this, 'setSelectionRange()', true);
    setSelectionRange(this, offsetArg(start), offsetArg(end), direction === undefined ? undefined : String(direction));
  };
  c.prototype.select = function select() {
    if (this instanceof HTMLInputElement && selectTypes.indexOf(this.type) < 0) return;
    if (!selectionApplies(this, 'select()')) return;  // (the other types it applies to have no selectable text here)
    setSelectionRange(this, 0, Infinity);
  };
  c.prototype.setRangeText = function setRangeText(replacement, start, end, selectMode) {
    selectionApplies(this, 'setRangeText()', true);
    if (arguments.length < 1) throw new TypeError("Failed to execute 'setRangeText' on '" + (this instanceof HTMLInputElement ? 'HTMLInputElement' : 'HTMLTextAreaElement') + "': 1 argument required, but only 0 present.");
    replacement = String(replacement);
    var sel = textSelection.get(this), only = arguments.length === 1;
    if (!only && arguments.length < 3) throw new TypeError("Failed to execute 'setRangeText' on '" + (this instanceof HTMLInputElement ? 'HTMLInputElement' : 'HTMLTextAreaElement') + "': 3 arguments required, but only 2 present.");
    if (only) { start = sel[0]; end = sel[1]; } else { start = offsetArg(start); end = offsetArg(end); }
    if (start > end) throw new DOMException("Failed to execute 'setRangeText' on '" + (this instanceof HTMLInputElement ? 'HTMLInputElement' : 'HTMLTextAreaElement') + "': The provided start value (" + start + ") is larger than the provided end value (" + end + ").", 'IndexSizeError');
    var mode = selectMode === undefined ? 'preserve' : String(selectMode);
    if (['select', 'start', 'end', 'preserve'].indexOf(mode) < 0) throw new TypeError("Failed to execute 'setRangeText' on '" + (this instanceof HTMLInputElement ? 'HTMLInputElement' : 'HTMLTextAreaElement') + "': The provided value '" + mode + "' is not a valid enum value of type SelectionMode.");
    var value = this.value, len = value.length;
    if (start > len) start = len;
    if (end > len) end = len;
    var selStart = sel[0], selEnd = sel[1], newEnd = start + replacement.length;
    // (setting the value would move the cursor: the selection is set after it)
    this.value = value.slice(0, start) + replacement + value.slice(end);
    if (mode === 'select') { selStart = start; selEnd = newEnd; }
    else if (mode === 'start') selStart = selEnd = start;
    else if (mode === 'end') selStart = selEnd = newEnd;
    else {
      var delta = replacement.length - (end - start);
      if (selStart > end) selStart += delta; else if (selStart > start) selStart = start;
      if (selEnd > end) selEnd += delta; else if (selEnd > start) selEnd = newEnd;
    }
    setSelectionRange(this, selStart, selEnd);
  };
});
// img width and height (HTML 4.8.3): the rendered size of an image being rendered, or else its natural size
['width', 'height'].forEach(function (d) {
  var natural = d === 'width' ? 'naturalWidth' : 'naturalHeight';
  Object.defineProperty(HTMLImageElement.prototype, d, {
    get: function () {
      if (this.isConnected && this.getClientRects().length) { var v = parseFloat(getComputedStyle(this)[d]); if (v >= 0) return Math.trunc(v); }
      return this[natural];
    },
    set: function (v) { this.setAttribute(d, String(v >>> 0)); }, enumerable: true, configurable: true
  });
});
// decode() (HTML 4.8.4.?): resolved once the picture is all there, rejected (EncodingError) when it is broken, has no
// source, or its source changes before then
HTMLImageElement.prototype.decode = function decode() {
  var img = this, src = img.currentSrc || img.getAttribute('src');
  return new Promise(function (resolve, reject) {
    var fail = function () { reject(new DOMException('The source image cannot be decoded.', 'EncodingError')); };
    var settle = function () {
      if ((img.currentSrc || img.getAttribute('src')) !== src) return fail();
      if (img.complete) return img.naturalWidth > 0 ? resolve() : fail();
      var done = function (ok) { img.removeEventListener('load', onLoad); img.removeEventListener('error', onError); ok && (img.currentSrc || img.getAttribute('src')) === src ? resolve() : fail(); };
      var onLoad = function () { done(true); }, onError = function () { done(false); };
      img.addEventListener('load', onLoad);
      img.addEventListener('error', onError);
    };
    if (!img.getAttribute('src') && !img.getAttribute('srcset')) return fail();
    queueMicrotask(settle);
  });
};
var E = Element.prototype;
E.hasAttributes = function () { return attrInfo(this, -1) > 0; };
// the namespaced attribute methods (DOM 4.9): by namespace and local name, setAttributeNS by qualified name
var attrNS = G.__attrNS; delete G.__attrNS;
E.getAttributeNS = function (ns, n) { return attrNS(this, 0, ns, String(n)); };
E.setAttributeNS = function (ns, n, v) { attrNS(this, 3, ns, String(n), String(v)); };
E.removeAttributeNS = function (ns, n) { attrNS(this, 2, ns, String(n)); };
E.hasAttributeNS = function (ns, n) { return attrNS(this, 1, ns, String(n)); };
E.scrollIntoViewIfNeeded = E.scrollIntoView;
Node.prototype.isSameNode = function (o) { return this === o; };
)JS"
R"JS(
// Attr nodes and NamedNodeMap (DOM 4.9.1, 4.9.2). An attribute has one Attr node while it is on its element (made
// when first asked for, kept per element by namespace and local name); when the element loses it, the node keeps its
// last value and has no element. An Attr made by createAttribute() has none until setAttributeNode() gives it one.
// attrInfo(element, i): the i-th attribute as [namespace, prefix, local name, qualified name, value]; -1 the count;
// -2 marks the element, so that the engine tells attrDetached() when it loses an attribute.
var attrInfo = G.__attrInfo, attrHookSet = G.__attrHook, markXmlDocument = G.__xmlDocument;
delete G.__attrInfo; delete G.__attrHook; delete G.__xmlDocument;
var attrState = new WeakMap(), attrNodesOf = new WeakMap(), attrsKey = {}, emptyNodeList = document.createDocumentFragment().childNodes;
function attrKey(ns, local) { return (ns === null ? '' : ns) + '\u0000' + local; }
function namesInLowerCase(el) { return el.namespaceURI === 'http://www.w3.org/1999/xhtml' && !xmlDocumentTypes.has(el.ownerDocument); }
function makeAttr(doc, ns, prefix, local, value, el) {
  var a = Object.create(Attr.prototype);
  attrState.set(a, { doc: doc, ns: ns, prefix: prefix, local: local, value: value, el: el });
  return a;
}
function qualifiedAttrName(s) { return s.prefix === null ? s.local : s.prefix + ':' + s.local; }
// the Attr node of an element's attribute, by its [namespace, prefix, local name, ...]
function attrNodeFor(el, info) {
  var map = attrNodesOf.get(el);
  if (!map) { attrNodesOf.set(el, map = new Map()); attrInfo(el, -2); }
  var key = attrKey(info[0], info[2]), a = map.get(key);
  if (!a) map.set(key, a = makeAttr(el.ownerDocument, info[0], info[1], info[2], info[4], el));
  return a;
}
function attrAt(el, i) { var info = attrInfo(el, i); return info ? attrNodeFor(el, info) : null; }
// get an attribute by name (DOM 4.9): in lower case for an HTML element in an HTML document
function attrByName(el, name) {
  name = String(name);
  if (namesInLowerCase(el)) name = name.toLowerCase();
  for (var i = 0, info; (info = attrInfo(el, i)); i++) if (info[3] === name) return attrNodeFor(el, info);
  return null;
}
function attrByNS(el, ns, local) {
  ns = ns === undefined || ns === null || ns === '' ? null : String(ns);
  local = String(local);
  for (var i = 0, info; (info = attrInfo(el, i)); i++) if (info[0] === ns && info[2] === local) return attrNodeFor(el, info);
  return null;
}
attrHookSet(function attrDetached(el, ns, local, value) {
  var map = attrNodesOf.get(el), key = attrKey(ns, local), a = map && map.get(key);
  if (!a) return;
  var s = attrState.get(a);
  s.el = null;
  s.value = value;
  map.delete(key);
});
function stateOf(a, what) {
  var s = a instanceof Object ? attrState.get(a) : undefined;
  if (!s) throw new TypeError("Failed to execute '" + what + "' on 'Element': parameter 1 is not of type 'Attr'.");
  return s;
}
// set an attribute (DOM 4.9): an Attr of another element is in use; one of this namespace and local name is
// replaced (in its place, and it is returned); else it is appended
function setAttrNode(el, attr, what) {
  var s = stateOf(attr, what);
  if (s.el !== null && s.el !== el) throw new DOMException("Failed to execute '" + what + "' on 'Element': The node provided is an attribute node that is already an attribute of another Element; attribute nodes must be explicitly cloned.", 'InUseAttributeError');
  var old = attrByNS(el, s.ns, s.local);
  if (old === attr) return attr;
  var oldValue = old ? el.getAttributeNS(s.ns, s.local) : null;
  attrNS(el, 5, s.ns, qualifiedAttrName(s), s.value);
  var map = attrNodesOf.get(el);
  if (!map) { attrNodesOf.set(el, map = new Map()); attrInfo(el, -2); }
  if (old) { var os = attrState.get(old); os.el = null; os.value = oldValue; }
  map.set(attrKey(s.ns, s.local), attr);
  s.el = el;
  s.doc = el.ownerDocument;
  return old;
}
E.getAttributeNode = function getAttributeNode(name) { return attrByName(this, name); };
E.getAttributeNodeNS = function getAttributeNodeNS(ns, local) { return attrByNS(this, ns, local); };
E.setAttributeNode = function setAttributeNode(attr) { return setAttrNode(this, attr, 'setAttributeNode'); };
E.setAttributeNodeNS = function setAttributeNodeNS(attr) { return setAttrNode(this, attr, 'setAttributeNodeNS'); };
E.removeAttributeNode = function removeAttributeNode(attr) {
  var s = stateOf(attr, 'removeAttributeNode');
  if (s.el !== this) throw new DOMException("Failed to execute 'removeAttributeNode' on 'Element': The node provided is owned by another element.", 'NotFoundError');
  attrNS(this, 2, s.ns, s.local);
  return attr;
};
class Attr extends Node {
  constructor() { throw new TypeError('Illegal constructor'); }
  get namespaceURI() { return attrState.get(this).ns; }
  get prefix() { return attrState.get(this).prefix; }
  get localName() { return attrState.get(this).local; }
  get name() { return qualifiedAttrName(attrState.get(this)); }
  get value() {
    var s = attrState.get(this);
    return s.el ? attrNS(s.el, 0, s.ns, s.local) : s.value;
  }
  set value(v) {  // (set an existing attribute value)
    var s = attrState.get(this);
    v = String(v);
    if (s.el) attrNS(s.el, 5, s.ns, qualifiedAttrName(s), v);
    else s.value = v;
  }
  get ownerElement() { return attrState.get(this).el; }
  get specified() { return true; }
  // as a node (DOM 4.4): no parent and no children, its value its node value and text content
  get nodeType() { return 2; }
  get nodeName() { return this.name; }
  get nodeValue() { return this.value; }
  set nodeValue(v) { this.value = v === null ? '' : v; }
  get textContent() { return this.value; }
  set textContent(v) { this.value = v === null ? '' : v; }
  get ownerDocument() { return attrState.get(this).doc; }
  get parentNode() { return null; }
  get parentElement() { return null; }
  get childNodes() { return emptyNodeList; }
  get firstChild() { return null; }
  get lastChild() { return null; }
  get previousSibling() { return null; }
  get nextSibling() { return null; }
  get isConnected() { return false; }
  get baseURI() { return this.ownerDocument.baseURI; }
  hasChildNodes() { return false; }
  getRootNode() { return this; }
  contains(o) { return o === this; }
  normalize() {}
  cloneNode() { var s = attrState.get(this); return makeAttr(s.doc, s.ns, s.prefix, s.local, this.value, null); }
  appendChild() { throw new DOMException("Failed to execute 'appendChild' on 'Node': This node type does not support this method.", 'HierarchyRequestError'); }
  insertBefore() { throw new DOMException("Failed to execute 'insertBefore' on 'Node': This node type does not support this method.", 'HierarchyRequestError'); }
  replaceChild() { throw new DOMException("Failed to execute 'replaceChild' on 'Node': This node type does not support this method.", 'HierarchyRequestError'); }
  removeChild() { throw new DOMException("Failed to execute 'removeChild' on 'Node': The node to be removed is not a child of this node.", 'NotFoundError'); }
}
Object.defineProperty(Attr.prototype, Symbol.toStringTag, { value: 'Attr', configurable: true });
Object.defineProperty(G, 'Attr', { value: Attr, writable: true, configurable: true });
// createAttribute() and createAttributeNS() (DOM 4.5): a valid attribute local name, in lower case in an HTML
// document; or a qualified name validated and extracted in a namespace
var XML_NS = 'http://www.w3.org/XML/1998/namespace', XMLNS_URI = 'http://www.w3.org/2000/xmlns/';
function validAttrLocal(s) { return s !== '' && !/[\t\n\f\r \u0000\/=>]/.test(s); }
Document.prototype.createAttribute = function createAttribute(localName) {
  localName = String(localName);
  if (!validAttrLocal(localName)) throw new DOMException("Failed to execute 'createAttribute' on 'Document': The localName provided ('" + localName + "') contains an invalid character.", 'InvalidCharacterError');
  return makeAttr(this, null, null, xmlDocumentTypes.has(this) ? localName : localName.toLowerCase(), '', null);
};
Document.prototype.createAttributeNS = function createAttributeNS(ns, qualifiedName) {
  ns = ns === null || ns === undefined || ns === '' ? null : String(ns);
  qualifiedName = String(qualifiedName);
  var colon = qualifiedName.indexOf(':'), prefix = colon < 0 ? null : qualifiedName.slice(0, colon), local = colon < 0 ? qualifiedName : qualifiedName.slice(colon + 1);
  var fail = function (name, message) { throw new DOMException("Failed to execute 'createAttributeNS' on 'Document': " + message, name); };
  if ((prefix !== null && (prefix === '' || /[\t\n\f\r \u0000\/>]/.test(prefix))) || !validAttrLocal(local)) fail('InvalidCharacterError', "The qualified name provided ('" + qualifiedName + "') contains an invalid character.");
  if (prefix !== null && ns === null) fail('NamespaceError', "The namespace URI provided ('') is not valid for the qualified name provided ('" + qualifiedName + "').");
  if (prefix === 'xml' && ns !== XML_NS) fail('NamespaceError', "The namespace URI provided ('" + ns + "') is not valid for the qualified name provided ('" + qualifiedName + "').");
  if ((qualifiedName === 'xmlns' || prefix === 'xmlns') !== (ns === XMLNS_URI)) fail('NamespaceError', "The namespace URI provided ('" + ns + "') is not valid for the qualified name provided ('" + qualifiedName + "').");
  return makeAttr(this, ns, prefix, local, '', null);
};
// importNode() and adoptNode() of an Attr (DOM 4.5): a copy in this document; or it, off its element, now this one's
var nativeImport = Document.prototype.importNode, nativeAdopt = Document.prototype.adoptNode;
Document.prototype.importNode = function importNode(node, deep) {
  if (!(node instanceof Attr)) return nativeImport.apply(this, arguments);
  var copy = node.cloneNode();
  attrState.get(copy).doc = this;
  return copy;
};
Document.prototype.adoptNode = function adoptNode(node) {
  if (!(node instanceof Attr)) return nativeAdopt.apply(this, arguments);
  var s = attrState.get(node);
  if (s.el) s.el.removeAttributeNode(node);
  s.doc = this;
  return node;
};
)JS"
R"JS(
// NamedNodeMap (4.9.1): an element's attributes, live, by index and by qualified name (indexed properties, and named
// ones that are not enumerable: an HTML element's in an HTML document only those without capitals)
var mapElement = new WeakMap(), targetProxy = new WeakMap();  // (the map of a proxy, and the proxy of its target)
class NamedNodeMap {
  constructor() { throw new TypeError('Illegal constructor'); }
  get length() { return attrInfo(mapElement.get(this), -1); }
  item(i) { return attrAt(mapElement.get(this), Number(i) >>> 0); }
  getNamedItem(name) { return attrByName(mapElement.get(this), name); }
  getNamedItemNS(ns, local) { return attrByNS(mapElement.get(this), ns, local); }
  setNamedItem(attr) { return setAttrNode(mapElement.get(this), attr, 'setNamedItem'); }
  setNamedItemNS(attr) { return setAttrNode(mapElement.get(this), attr, 'setNamedItemNS'); }
  removeNamedItem(name) {
    var el = mapElement.get(this), a = attrByName(el, name);
    if (!a) throw new DOMException("Failed to execute 'removeNamedItem' on 'NamedNodeMap': No item with name '" + name + "' was found.", 'NotFoundError');
    return el.removeAttributeNode(a);
  }
  removeNamedItemNS(ns, local) {
    var el = mapElement.get(this), a = attrByNS(el, ns, local);
    if (!a) throw new DOMException("Failed to execute 'removeNamedItemNS' on 'NamedNodeMap': No item with name '" + ns + "', '" + local + "' was found.", 'NotFoundError');
    return el.removeAttributeNode(a);
  }
}
Object.defineProperty(NamedNodeMap.prototype, Symbol.iterator, { value: Array.prototype.values, writable: true, configurable: true });
Object.defineProperty(NamedNodeMap.prototype, Symbol.toStringTag, { value: 'NamedNodeMap', configurable: true });
Object.defineProperty(G, 'NamedNodeMap', { value: NamedNodeMap, writable: true, configurable: true });
function arrayIndex(k) { return typeof k === 'string' && /^(0|[1-9][0-9]*)$/.test(k) && +k < 4294967295 ? +k : -1; }
function mapNames(el) {  // (the supported property names, in order, once each)
  var out = [], lowerOnly = namesInLowerCase(el);
  for (var i = 0, info; (info = attrInfo(el, i)); i++) if (out.indexOf(info[3]) < 0 && !(lowerOnly && /[A-Z]/.test(info[3]))) out.push(info[3]);
  return out;
}
var mapHandler = {
  get: function (t, k, receiver) {
    var el = mapElement.get(receiver), i = arrayIndex(k);
    if (i >= 0) { var a = attrAt(el, i); if (a) return a; }
    else if (typeof k === 'string' && !(k in t) && mapNames(el).indexOf(k) >= 0) return attrByName(el, k);
    return Reflect.get(t, k, receiver);
  },
  has: function (t, k) {
    var el = mapElement.get(targetProxy.get(t)), i = arrayIndex(k);
    if (i >= 0) return i < attrInfo(el, -1) || Reflect.has(t, k);
    return (typeof k === 'string' && !(k in t) && mapNames(el).indexOf(k) >= 0) || Reflect.has(t, k);
  },
  getOwnPropertyDescriptor: function (t, k) {
    var el = mapElement.get(targetProxy.get(t)), i = arrayIndex(k);
    if (i >= 0) { var a = attrAt(el, i); return a ? { value: a, writable: false, enumerable: true, configurable: true } : undefined; }
    if (typeof k === 'string' && !(k in t) && mapNames(el).indexOf(k) >= 0) return { value: attrByName(el, k), writable: false, enumerable: false, configurable: true };
    return Reflect.getOwnPropertyDescriptor(t, k);
  },
  ownKeys: function (t) {
    var el = mapElement.get(targetProxy.get(t)), keys = [];
    for (var i = 0, n = attrInfo(el, -1); i < n; i++) keys.push(String(i));
    mapNames(el).forEach(function (k) { if (!(k in t)) keys.push(k); });
    return keys.concat(Reflect.ownKeys(t));
  },
  set: function (t, k, v, receiver) {
    var el = mapElement.get(receiver);
    if (arrayIndex(k) >= 0 || (typeof k === 'string' && !(k in t) && mapNames(el).indexOf(k) >= 0)) return false;
    return Reflect.set(t, k, v, receiver);
  },
  defineProperty: function (t, k, desc) {
    var el = mapElement.get(targetProxy.get(t));
    if (arrayIndex(k) >= 0 || (typeof k === 'string' && mapNames(el).indexOf(k) >= 0)) return false;
    return Reflect.defineProperty(t, k, desc);
  },
  deleteProperty: function (t, k) {
    var el = mapElement.get(targetProxy.get(t)), i = arrayIndex(k);
    if (i >= 0) return i >= attrInfo(el, -1);
    if (typeof k === 'string' && !Object.prototype.hasOwnProperty.call(t, k) && mapNames(el).indexOf(k) >= 0) return false;
    return Reflect.deleteProperty(t, k);
  }
};
var elementMaps = new WeakMap();
Object.defineProperty(E, 'attributes', { get: function attributes() {  // ([SameObject])
  var m = elementMaps.get(this);
  if (!m) {
    if (!(this instanceof Element)) throw new TypeError('Illegal invocation');
    var target = Object.create(NamedNodeMap.prototype);
    m = new Proxy(target, mapHandler);
    targetProxy.set(target, m);
    mapElement.set(m, this);
    elementMaps.set(this, m);
  }
  return m;
}, configurable: true, enumerable: true });
)JS"
R"JS(
// compareDocumentPosition() with attributes (DOM 4.4): an attribute is after its element and before what the element
// holds; two of one element are in the order of its attributes
var nativeCompare = Node.prototype.compareDocumentPosition, nativeContains = Node.prototype.contains, attrSerial = new WeakMap(), nextAttrSerial = 0;
Node.prototype.compareDocumentPosition = function compareDocumentPosition(other) {
  if (!(this instanceof Attr) && !(other instanceof Attr)) return nativeCompare.call(this, other);
  if (this === other) return 0;
  var node1 = other, node2 = this, attr1 = null, attr2 = null;
  if (node1 instanceof Attr) { attr1 = node1; node1 = attr1.ownerElement; }
  if (node2 instanceof Attr) {
    attr2 = node2; node2 = attr2.ownerElement;
    if (attr1 && node1 && node2 === node1)
      for (var i = 0, a; (a = attrAt(node2, i)); i++) {
        if (a === attr1) return Node.DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC | Node.DOCUMENT_POSITION_PRECEDING;
        if (a === attr2) return Node.DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC | Node.DOCUMENT_POSITION_FOLLOWING;
      }
  }
  if (!node1 || !node2) {  // (disconnected: in some order that stays the same)
    var serial = function (n) { if (!attrSerial.has(n)) attrSerial.set(n, ++nextAttrSerial); return attrSerial.get(n); };
    return Node.DOCUMENT_POSITION_DISCONNECTED | Node.DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC |
      (serial(other) < serial(this) ? Node.DOCUMENT_POSITION_PRECEDING : Node.DOCUMENT_POSITION_FOLLOWING);
  }
  if (node1 === node2) return attr2 ? Node.DOCUMENT_POSITION_CONTAINS | Node.DOCUMENT_POSITION_PRECEDING : Node.DOCUMENT_POSITION_CONTAINED_BY | Node.DOCUMENT_POSITION_FOLLOWING;
  var p = nativeCompare.call(node2, node1);
  if (p & Node.DOCUMENT_POSITION_CONTAINS) return attr1 ? Node.DOCUMENT_POSITION_PRECEDING : p;
  if (p & Node.DOCUMENT_POSITION_CONTAINED_BY) return attr2 ? Node.DOCUMENT_POSITION_FOLLOWING : p;
  return p;
};
Node.prototype.contains = function contains(other) { return other instanceof Attr ? this === other : nativeContains.call(this, other); };
// locate a namespace and locate a namespace prefix (DOM 4.4): from the element, its xmlns attributes, its ancestors
var XHTML_NS = 'http://www.w3.org/1999/xhtml';
function namespaceHolder(node) {  // (the element whose namespaces a node's are)
  switch (node.nodeType) {
    case 1: return node;
    case 9: return node.documentElement;
    case 10: case 11: return null;
    case 2: return node.ownerElement;
    default: return node.parentElement;
  }
}
function locateNamespace(el, prefix) {
  for (; el; el = el.parentElement) {
    if (prefix === 'xml') return XML_NS;
    if (prefix === 'xmlns') return XMLNS_URI;
    if (el.namespaceURI !== null && el.prefix === prefix) return el.namespaceURI;
    var decl = prefix === null ? el.getAttributeNodeNS(XMLNS_URI, 'xmlns') : el.getAttributeNodeNS(XMLNS_URI, prefix);
    if (decl && (prefix === null ? decl.prefix === null : decl.prefix === 'xmlns')) return decl.value || null;
  }
  return null;
}
function locatePrefix(el, ns) {
  for (; el; el = el.parentElement) {
    if (el.namespaceURI === ns && el.prefix !== null) return el.prefix;
    for (var i = 0, info; (info = attrInfo(el, i)); i++) if (info[1] === 'xmlns' && info[4] === ns) return info[2];
  }
  return null;
}
Node.prototype.lookupNamespaceURI = function lookupNamespaceURI(prefix) {
  prefix = prefix === undefined || prefix === null || prefix === '' ? null : String(prefix);
  return locateNamespace(namespaceHolder(this), prefix);
};
Node.prototype.lookupPrefix = function lookupPrefix(ns) {
  if (ns === undefined || ns === null || ns === '') return null;
  return locatePrefix(namespaceHolder(this), String(ns));
};
Node.prototype.isDefaultNamespace = function isDefaultNamespace(ns) {
  ns = ns === undefined || ns === null || ns === '' ? null : String(ns);
  return locateNamespace(namespaceHolder(this), null) === ns;
};
// DOM 4.4: equal nodes have the same type, names, attributes (in any order), data, and equal children in order
Node.prototype.isEqualNode = function isEqualNode(o) {
  var a = this;
  if (!o || a.nodeType !== o.nodeType) return false;
  switch (a.nodeType) {
    case 10: if (a.name !== o.name || a.publicId !== o.publicId || a.systemId !== o.systemId) return false; break;
    case 1:
      if (a.namespaceURI !== o.namespaceURI || a.prefix !== o.prefix || a.localName !== o.localName || attrInfo(a, -1) !== attrInfo(o, -1)) return false;
      for (var i = 0, at; (at = attrInfo(a, i)); i++)
        if (!o.hasAttributeNS(at[0], at[2]) || o.getAttributeNS(at[0], at[2]) !== at[4]) return false;
      break;
    case 2: if (a.namespaceURI !== o.namespaceURI || a.localName !== o.localName || a.value !== o.value) return false; break;
    case 7: if (a.target !== o.target || a.data !== o.data) return false; break;
    case 3: case 4: case 8: if (a.data !== o.data) return false; break;
  }
  var x = a.childNodes, y = o.childNodes;
  if (x.length !== y.length) return false;
  for (var k = 0; k < x.length; k++) if (!x[k].isEqualNode(y[k])) return false;
  return true;
};
// DOM 4.4: empty Text descendants go, and each run of adjacent Text nodes becomes its first, with all their data
Node.prototype.normalize = function normalize() {
  var root = this;
  function following(n) {  // the next node in tree order inside root
    if (n.firstChild) return n.firstChild;
    for (; n && n !== root; n = n.parentNode) if (n.nextSibling) return n.nextSibling;
    return null;
  }
  for (var node = root.firstChild; node; ) {
    if (node.nodeType !== 3) { node = following(node); continue; }
    var length = node.data.length;
    if (length === 0) { var after = following(node); node.remove(); node = after; continue; }
    var data = '', cur;
    for (cur = node.nextSibling; cur && cur.nodeType === 3; cur = cur.nextSibling) data += cur.data;
    if (data) replaceData(node, length, 0, data, 'normalize');
    // live ranges in the Text nodes that follow, or between them, move into this one
    for (cur = node.nextSibling; cur && cur.nodeType === 3; cur = cur.nextSibling) {
      var parent = cur.parentNode, index = indexOf(cur), at = length, gone = cur, into = node;
      selectionNative.merge(gone, into, at);
      eachLiveRange(function (r) {
        if (r._sc === gone) { r._sc = into; r._so += at; }
        if (r._ec === gone) { r._ec = into; r._eo += at; }
        if (r._sc === parent && r._so === index) { r._sc = into; r._so = at; }
        if (r._ec === parent && r._eo === index) { r._ec = into; r._eo = at; }
      });
      length += cur.data.length;
    }
    while (node.nextSibling && node.nextSibling.nodeType === 3) node.nextSibling.remove();
    node = following(node);
  }
};
prop(HTMLLabelElement, 'control', function () { var id = this.htmlFor; return id ? document.getElementById(id) : this.querySelector('input, select, textarea, button'); });
['protocol', 'username', 'password', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin'].forEach(function (part) {
  prop(HTMLAnchorElement, part, function () { try { return new URL(this.href)[part]; } catch (e) { return part === 'protocol' ? ':' : ''; } }, function (v) { try { var u = new URL(this.href); u[part] = v; this.href = u.href; } catch (e) {} });
});
prop(CharacterData, 'length', function () { return this.data.length; });
// "replace data" (DOM 4.10): offset and count are unsigned longs, and an offset past the end is an IndexSizeError
function dataRange(node, offset, count, what) {
  offset = offset >>> 0; count = count >>> 0;
  if (offset > node.data.length) throw new DOMException("Failed to execute '" + what + "' on 'CharacterData': The offset " + offset + " is greater than the node's length (" + node.data.length + ").", 'IndexSizeError');
  return [offset, Math.min(count, node.data.length - offset)];
}
function replaceData(node, offset, count, data, what) {
  var r = dataRange(node, offset, count, what), old = node.data;
  data = String(data);
  selectionNative.data(node, r[0], r[1], data.length);  // (the selection is a live range too)
  rangeDataMuted = true;
  try { node.data = old.slice(0, r[0]) + data + old.slice(r[0] + r[1]); } finally { rangeDataMuted = false; }
  rangesReplaceData(node, r[0], r[1], data.length);
}
Object.assign(CharacterData.prototype, {
  appendData(data) { replaceData(this, this.data.length, 0, data, 'appendData'); },
  insertData(offset, data) { replaceData(this, offset, 0, data, 'insertData'); },
  deleteData(offset, count) { replaceData(this, offset, count, '', 'deleteData'); },
  replaceData(offset, count, data) { replaceData(this, offset, count, data, 'replaceData'); },
  substringData(offset, count) { var r = dataRange(this, offset, count, 'substringData'); return this.data.slice(r[0], r[0] + r[1]); }
});
// split a Text node (DOM 4.11): the rest goes after it, and live ranges in that part go with it
Text.prototype.splitText = function (at) {
  var self = this, offset = dataRange(this, at, 0, 'splitText')[0], count = this.data.length - offset;
  var rest = document.createTextNode(this.data.slice(offset)), parent = this.parentNode;
  if (parent) {
    parent.insertBefore(rest, this.nextSibling);
    selectionNative.split(this, rest, offset);
    var index = indexOf(this);
    eachLiveRange(function (r) {
      if (r._sc === self && r._so > offset) { r._sc = rest; r._so -= offset; }
      if (r._ec === self && r._eo > offset) { r._ec = rest; r._eo -= offset; }
      if (r._sc === parent && r._so === index + 1) r._so++;
      if (r._ec === parent && r._eo === index + 1) r._eo++;
    });
  }
  replaceData(this, offset, count, '', 'splitText');
  return rest;
};
// the data of the contiguous Text nodes around this one, in tree order
prop(Text, 'wholeText', function () {
  var first = this, last = this, text = '';
  while (first.previousSibling && first.previousSibling.nodeType === 3) first = first.previousSibling;
  while (last.nextSibling && last.nextSibling.nodeType === 3) last = last.nextSibling;
  for (var n = first; ; n = n.nextSibling) { text += n.data; if (n === last) return text; }
});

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
Object.setPrototypeOf(Performance.prototype, EventTarget.prototype);  // (HR Time 3: Performance is an EventTarget)
eventHandler(Performance.prototype, 'onresourcetimingbufferfull');
named('Window').prototype = windowProto;
Object.defineProperty(windowProto, 'constructor', { value: Window, writable: true, configurable: true });
// The window's legacy members (HTML 7.2.2, 7.2.6, 8.1.3 and 16.3.4; CSSOM View 4): the bars of a browsing context
// that is no popup, all shown; status, which shows nothing; external, whose search provider operations, like
// captureEvents() and releaseEvents(), do nothing; clientInformation, the navigator by another name; moveTo() and
// the others, which move or size only a popup that a script opened, so here nothing; whether the agent cluster is
// origin-keyed, as it is here (document.domain cannot be set), and cross-origin isolated, as it is not.
(function () {
  function replaceable(name, get) {  // ([Replaceable]: a value set takes the attribute's place, WebIDL 3.7.6)
    Object.defineProperty(G, name, { get: get, set: function (v) { Object.defineProperty(G, name, { value: v, writable: true, enumerable: true, configurable: true }); },
                                     enumerable: true, configurable: true });
  }
  var BarProp = function BarProp() { throw new TypeError('Illegal constructor'); };
  Object.defineProperty(BarProp.prototype, 'visible', { get: function () { return true; }, enumerable: true, configurable: true });
  Object.defineProperty(G, 'BarProp', { value: BarProp, writable: true, configurable: true });
  ['locationbar', 'menubar', 'personalbar', 'scrollbars', 'statusbar', 'toolbar'].forEach(function (n) {
    var bar = Object.create(BarProp.prototype);
    replaceable(n, function () { return bar; });
  });
  var External = function External() { throw new TypeError('Illegal constructor'); }, external = Object.create(External.prototype);
  var nothing = { AddSearchProvider() {}, IsSearchProviderInstalled() {}, captureEvents() {}, releaseEvents() {} };
  ['AddSearchProvider', 'IsSearchProviderInstalled'].forEach(function (n) {
    Object.defineProperty(External.prototype, n, { value: nothing[n], writable: true, enumerable: true, configurable: true });
  });
  Object.defineProperty(G, 'External', { value: External, writable: true, configurable: true });
  replaceable('external', function () { return external; });
  ['captureEvents', 'releaseEvents'].forEach(function (n) {
    Object.defineProperty(G, n, { value: nothing[n], writable: true, enumerable: true, configurable: true });
    Object.defineProperty(Document.prototype, n, { value: ({ captureEvents() {}, releaseEvents() {} })[n], writable: true, enumerable: true, configurable: true });
  });
  var status = '', nav = navigator;
  Object.defineProperty(G, 'status', { get: function () { return status; }, set: function (v) { status = String(v); }, enumerable: true, configurable: true });
  replaceable('clientInformation', function () { return nav; });
  var moves = {
    moveTo(x, y) { if (arguments.length < 2) throw new TypeError("Failed to execute 'moveTo' on 'Window': 2 arguments required, but only " + arguments.length + ' present.'); },
    moveBy(x, y) { if (arguments.length < 2) throw new TypeError("Failed to execute 'moveBy' on 'Window': 2 arguments required, but only " + arguments.length + ' present.'); },
    resizeTo(width, height) { if (arguments.length < 2) throw new TypeError("Failed to execute 'resizeTo' on 'Window': 2 arguments required, but only " + arguments.length + ' present.'); },
    resizeBy(x, y) { if (arguments.length < 2) throw new TypeError("Failed to execute 'resizeBy' on 'Window': 2 arguments required, but only " + arguments.length + ' present.'); }
  };
  for (var n in moves) Object.defineProperty(G, n, { value: moves[n], writable: true, enumerable: true, configurable: true });
  Object.defineProperty(G, 'originAgentCluster', { get: function () { return true; }, enumerable: true, configurable: true });
  Object.defineProperty(G, 'crossOriginIsolated', { get: function () { return false; }, enumerable: true, configurable: true });
  var crypto = G.crypto;  // ([SameObject] readonly attribute Crypto crypto)
  Object.defineProperty(G, 'crypto', { get: function () { return crypto; }, enumerable: true, configurable: true });
})();
Object.defineProperty(windowNamesObject, Symbol.toStringTag, { value: 'WindowProperties', configurable: true });  // (WebIDL 3.7.4)
['XMLDocument',
 'CSSRuleList', 'StyleSheetList', 'MutationRecord', 'Touch',
 'DOMStringMap', 'Plugin', 'MimeType', 'PluginArray', 'MimeTypeArray'].forEach(function (n) { named(n); });
G.__datasetProto(DOMStringMap.prototype);  // (an element's dataset is a DOMStringMap)
delete G.__datasetProto;
// ---- matchMedia (CSSOM View 4.2): a MediaQueryList says whether its media query list matches the viewport now. At a
// rendering update where the viewport has another size (__mediaHook), the document's lists are evaluated again in
// the order they were made, and each whose answer is not what it was then gets a change event. They are held weakly,
// and strongly while they have listeners, since that event can come at any time.
var mediaKey = {}, mediaLists = [], mediaListData = new WeakMap(), mediaEventData = new WeakMap();
var mediaMatches = G.__mediaMatches, mediaSerialize = G.__mediaSerialize, mediaHook = G.__mediaHook;
delete G.__mediaMatches; delete G.__mediaSerialize; delete G.__mediaHook;
var addListenerTo = EventTarget.prototype.addEventListener, removeListenerFrom = EventTarget.prototype.removeEventListener;
function mediaData(o, data) { var d = data.get(o); if (!d) throw new TypeError('Illegal invocation'); return d; }
// addListener() and removeListener() take an EventListener? (WebIDL: null and undefined are null, other non-objects fail)
function mediaListener(method, args) {
  if (args.length < 1) throw new TypeError("Failed to execute '" + method + "' on 'MediaQueryList': 1 argument required, but only 0 present.");
  var callback = args[0];
  if (callback === undefined || callback === null) return null;
  if (Object(callback) !== callback) throw new TypeError("Failed to execute '" + method + "' on 'MediaQueryList': parameter 1 is not of type 'Object'.");
  return callback;
}
class MediaQueryList extends EventTarget {
  constructor() {  // (length 0: an interface object without a constructor)
    if (arguments[0] !== mediaKey) throw new TypeError('Illegal constructor');
    super();
    var query = arguments[1];
    mediaListData.set(this, { query: query, media: mediaSerialize(query), matches: mediaMatches(query) });
    keptWhileListened.add(this);
  }
  get media() { return mediaData(this, mediaListData).media; }
  get matches() { return mediaMatches(mediaData(this, mediaListData).query); }
  // the legacy aliases of add and remove an event listener for change (not through addEventListener, which a page
  // may have replaced)
  addListener(callback) {
    mediaData(this, mediaListData);
    callback = mediaListener('addListener', arguments);
    if (callback !== null) Reflect.apply(addListenerTo, this, ['change', callback]);
  }
  removeListener(callback) {
    mediaData(this, mediaListData);
    callback = mediaListener('removeListener', arguments);
    if (callback !== null) Reflect.apply(removeListenerFrom, this, ['change', callback]);
  }
}
enumerableMembers(MediaQueryList);
eventHandler(MediaQueryList.prototype, 'onchange');
class MediaQueryListEvent extends Event {
  constructor(type) {
    var init = arguments[1], fail = "Failed to construct 'MediaQueryListEvent': ";
    if (arguments.length < 1) throw new TypeError(fail + '1 argument required, but only 0 present.');
    if (init !== undefined && init !== null && Object(init) !== init) throw new TypeError(fail + "The provided value is not of type 'MediaQueryListEventInit'.");
    super(type, init);
    delete this.matches;  // (the engine's Event leaves its init's members on the event: these two are the prototype's)
    delete this.media;
    var matches = false, media = '';  // (MediaQueryListEventInit's members after EventInit's, in order: matches, media)
    if (init !== undefined && init !== null) {
      matches = !!init.matches;
      var given = init.media;
      if (given !== undefined) media = domString(given);
    }
    mediaEventData.set(this, { media: media, matches: matches });
  }
  get media() { return mediaData(this, mediaEventData).media; }
  get matches() { return mediaData(this, mediaEventData).matches; }
}
enumerableMembers(MediaQueryListEvent);
Object.defineProperty(G, 'matchMedia', {
  value: function matchMedia(query) {
    if (arguments.length < 1) throw new TypeError("Failed to execute 'matchMedia' on 'Window': 1 argument required, but only 0 present.");
    var list = new MediaQueryList(mediaKey, domString(query));
    mediaLists.push(new WeakRef(list));
    return list;
  },
  writable: true, enumerable: true, configurable: true
});
mediaHook(function () {  // evaluate media queries and report changes (HTML 8.1.7.3)
  var lists = [], kept = 0;
  for (var i = 0; i < mediaLists.length; i++) { var held = mediaLists[i].deref(); if (held) { mediaLists[kept++] = mediaLists[i]; lists.push(held); } }
  mediaLists.length = kept;
  for (var list of lists) {
    var d = mediaListData.get(list), now = mediaMatches(d.query);
    if (now === d.matches) continue;
    d.matches = now;
    var e = trustedEvent('change', false, false);
    Object.setPrototypeOf(e, MediaQueryListEvent.prototype);
    mediaEventData.set(e, { media: d.media, matches: now });
    browserDispatch(list, e);
  }
});
for (var mediaName of ['MediaQueryList', 'MediaQueryListEvent'])
  Object.defineProperty(G, mediaName, { value: mediaName === 'MediaQueryList' ? MediaQueryList : MediaQueryListEvent, writable: true, configurable: true });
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
// DOMRectList (Geometry 1, 5): what getClientRects() gives, its rectangles by index (and length and item())
var rectListKey = {}, rectListLengths = new WeakMap();
class DOMRectList {
  constructor(key, rects) {
    if (key !== rectListKey) throw new TypeError('Illegal constructor');
    for (var i = 0; i < rects.length; i++) Object.defineProperty(this, i, { value: rects[i], enumerable: true, configurable: true });
    rectListLengths.set(this, rects.length);
  }
  get length() { var n = rectListLengths.get(this); if (n === undefined) throw new TypeError('Illegal invocation'); return n; }
  item(index) { argsNeeded(arguments, 1, "Failed to execute 'item' on 'DOMRectList': "); var i = index >>> 0; return i < this.length ? this[i] : null; }
}
Object.defineProperty(DOMRectList.prototype, Symbol.iterator, { value: Array.prototype.values, writable: true, configurable: true });
// (the engine gives each box's x, y, width and height; CSSOM View 6 and SVG 2's getBBox() give DOMRects)
function rectOfBox(box) { return makeRect(box.x, box.y, box.width, box.height); }
[Element.prototype, Range.prototype].forEach(function (proto) {
  var rects = proto.getClientRects;
  Object.defineProperty(proto, 'getClientRects', { value: { getClientRects() { return new DOMRectList(rectListKey, Array.prototype.map.call(rects.call(this), rectOfBox)); } }.getClientRects, writable: true, enumerable: true, configurable: true });
});
[[Element.prototype, 'getBoundingClientRect'], [SVGElement.prototype, 'getBBox']].forEach(function (e) {
  var d = Object.getOwnPropertyDescriptor(e[0], e[1]), box = d.value;
  d.value = { [e[1]]() { return rectOfBox(box.call(this)); } }[e[1]];
  Object.defineProperty(e[0], e[1], d);
});
if (windowGlobal) Object.defineProperty(G, 'DOMRectList', { value: DOMRectList, writable: true, configurable: true });  // ([Exposed=Window])
)JS"
R"JS(
// FileReader (File API 6.2): a read takes the Blob's stream chunk by chunk, its events each in a task of its own
// (loadstart at the first chunk, progress every 50ms or so from the start and once all is read, then load or error
// and loadend). abort() or a new read started by a handler ends the read in progress: its tasks not yet run are
// dropped. The events' loaded and total, which the File API leaves open, are as Chromium gives them: the bytes read
// and the Blob's size, none for abort.
var readerStates = new WeakMap();
function readerOf(fr) {
  var st = readerStates.get(fr);
  if (!st) throw new TypeError('Illegal invocation');
  return st;
}
function blobArgument(args, fail) {  // (a read method's Blob argument)
  argsNeeded(args, 1, fail);
  if (!blobState.has(args[0])) throw new TypeError(fail + "parameter 1 is not of type 'Blob'.");
  return args[0];
}
// package data (File API 6.3) of the bytes read, as `type`: the Blob's type gives a data: URL its media type, and text
// its encoding (after the label given, before UTF-8); a byte order mark wins
function packageData(bytes, type, mimeType, label) {
  if (type === 'ArrayBuffer') return bytes.slice().buffer;
  if (type === 'DataURL') return 'data:' + mimeType + ';base64,' + bytesToBase64(bytes);
  if (type === 'BinaryString') {
    var s = '';
    for (var i = 0; i < bytes.length; i += 32768) s += String.fromCharCode.apply(null, bytes.subarray(i, i + 32768));
    return s;
  }
  var encoding = label === undefined ? null : encodingOf(label), mime;
  if (!encoding && (mime = parseMime(mimeType)) && mime.params.has('charset')) encoding = encodingOf(mime.params.get('charset'));
  return decodeBytes(bytes, encoding || 'utf-8');
}
function readOperation(fr, blob, type, label) {
  var st = readerOf(fr);
  if (st.state === 'loading') throw new DOMException("Failed to execute 'read' on 'FileReader': The object is already busy reading Blobs.", 'InvalidStateError');
  st.state = 'loading';
  st.result = null;
  st.error = null;
  var run = st.run = {}, reader = blobStream(blob).getReader(), chunks = [], length = 0, total = blobOf(blob).size, first = true;
  var lastProgress = performance.now(), reported = 0;  // (when progress last fired, and the bytes it told of)
  run.reader = reader;
  var task = function (steps) { xhrSetTimeout(function () { if (st.run === run) steps(); }, 0); };
  var ended = function (failed) {  // (the last task: load or error, and loadend unless a handler started another read)
    st.state = 'done';
    if (failed) { st.error = failed; fireProgress(fr, 'error', length, total, true); }
    else {
      var bytes = new Uint8Array(length), at = 0;
      for (var c of chunks) { bytes.set(c, at); at += c.length; }
      try { st.result = packageData(bytes, type, blobOf(blob).type, label); } catch (e) { st.error = e; fireProgress(fr, 'error', length, total, true); failed = true; }
      if (!failed) fireProgress(fr, 'load', length, total, true);
    }
    if (st.state !== 'loading') fireProgress(fr, 'loadend', length, total, true);
  };
  (function next() {
    reader.read().then(function (r) {
      if (st.run !== run) return;  // (aborted)
      if (first) { first = false; task(function () { fireProgress(fr, 'loadstart', 0, total, true); }); }
      if (r.done) {
        if (reported < length) task(function () { fireProgress(fr, 'progress', length, total, true); });  // (all of it read)
        task(function () { ended(null); });
        return;
      }
      chunks.push(r.value);
      length += r.value.length;
      var now = performance.now(), loaded = length;
      if (now - lastProgress >= 50) { lastProgress = now; reported = loaded; task(function () { fireProgress(fr, 'progress', loaded, total, true); }); }
      next();
    }, function (e) { if (st.run === run) task(function () { ended(e); }); });
  })();
}
function startRead(fr, args, what, type) {  // (WebIDL: the brand check, then the arguments)
  readerOf(fr);
  var blob = blobArgument(args, "Failed to execute '" + what + "' on 'FileReader': ");
  readOperation(fr, blob, type, type === 'Text' && args[1] !== undefined ? domString(args[1]) : undefined);
}
class FileReader extends EventTarget {
  constructor() {
    super();
    readerStates.set(this, { state: 'empty', result: null, error: null, run: null });
  }
  readAsArrayBuffer(blob) { startRead(this, arguments, 'readAsArrayBuffer', 'ArrayBuffer'); }
  readAsBinaryString(blob) { startRead(this, arguments, 'readAsBinaryString', 'BinaryString'); }
  readAsText(blob) { startRead(this, arguments, 'readAsText', 'Text'); }
  readAsDataURL(blob) { startRead(this, arguments, 'readAsDataURL', 'DataURL'); }
  abort() {
    var st = readerOf(this);
    if (st.state !== 'loading') { st.result = null; return; }
    st.state = 'done';
    st.result = null;
    if (st.run) handled(st.run.reader.cancel());
    st.run = null;
    fireProgress(this, 'abort', 0, 0, false);
    if (st.state !== 'loading') fireProgress(this, 'loadend', 0, 0, false);
  }
  get readyState() { var s = readerOf(this).state; return s === 'empty' ? 0 : s === 'loading' ? 1 : 2; }
  get result() { return readerOf(this).result; }
  get error() { return readerOf(this).error; }
}
enumerableMembers(FileReader);
['onloadstart', 'onprogress', 'onload', 'onabort', 'onerror', 'onloadend'].forEach(function (n) { eventHandler(FileReader.prototype, n); });
['EMPTY', 'LOADING', 'DONE'].forEach(function (name, i) {
  Object.defineProperty(FileReader, name, { value: i, enumerable: true });
  Object.defineProperty(FileReader.prototype, name, { value: i, enumerable: true });
});
// FileReaderSync (File API 6.5.1), in workers: the same reads, done at once
var readerSyncs = new WeakSet();
class FileReaderSync {
  constructor() { readerSyncs.add(this); }
  readAsArrayBuffer(blob) { return readSync(this, arguments, 'readAsArrayBuffer', 'ArrayBuffer'); }
  readAsBinaryString(blob) { return readSync(this, arguments, 'readAsBinaryString', 'BinaryString'); }
  readAsText(blob) { return readSync(this, arguments, 'readAsText', 'Text'); }
  readAsDataURL(blob) { return readSync(this, arguments, 'readAsDataURL', 'DataURL'); }
}
enumerableMembers(FileReaderSync);
function readSync(reader, args, what, type) {
  if (!readerSyncs.has(reader)) throw new TypeError('Illegal invocation');
  var blob = blobArgument(args, "Failed to execute '" + what + "' on 'FileReaderSync': "), label = type === 'Text' && args[1] !== undefined ? domString(args[1]) : undefined;
  return packageData(blobBytes(blob), type, blobOf(blob).type, label);
}
// Connections that are not supported yet fail the way a refused connection would, instead of throwing.
class WebSocket extends EventTarget {
  constructor(url) { super(); this.url = String(url); this.readyState = 0; this.protocol = ''; this.extensions = ''; this.bufferedAmount = 0; this.binaryType = 'blob'; var self = this; setTimeout(function () { self.readyState = 3; browserDispatch(self, new Event('error')); var e = new Event('close'); e.code = 1006; e.reason = ''; e.wasClean = false; browserDispatch(self, e); }, 0); }
  send() { throw new DOMException('WebSocket is not open', 'InvalidStateError'); }
  close() { this.readyState = 3; }
}
WebSocket.CONNECTING = 0; WebSocket.OPEN = 1; WebSocket.CLOSING = 2; WebSocket.CLOSED = 3;
class Notification { constructor() { throw new TypeError('Notifications are not supported'); } static requestPermission() { return Promise.resolve('denied'); } }
Notification.permission = 'denied';
var more = { ImageData: ImageData, ImageBitmap: ImageBitmap, createImageBitmap: createImageBitmap, OffscreenCanvas: OffscreenCanvas,
             OffscreenCanvasRenderingContext2D: OffscreenCanvasRenderingContext2D, FileReader: FileReader, WebSocket: WebSocket, Notification: Notification };
if (!windowGlobal) more.FileReaderSync = FileReaderSync;  // ([Exposed=(DedicatedWorker,SharedWorker)])
for (var key of Object.keys(more)) Object.defineProperty(G, key, { value: more[key], writable: true, configurable: true });

)JS"
R"JS(
G.Image = function Image(w, h) { var i = document.createElement('img'); if (w !== undefined) i.width = w; if (h !== undefined) i.height = h; return i; };
G.Audio = function Audio(src) { var a = document.createElement('audio'); if (src) a.src = src; return a; };
G.Image.prototype = HTMLImageElement.prototype; G.Audio.prototype = HTMLAudioElement.prototype;

function emptyList() { var a = []; a.item = function () { return null; }; a.namedItem = function () { return null; }; a.refresh = function () {}; return a; }
navigator.plugins = emptyList(); navigator.mimeTypes = emptyList();
navigator.permissions = { query: function () { return Promise.resolve({ state: 'prompt', addEventListener: function () {}, removeEventListener: function () {} }); } };
navigator.storage = { estimate: function () { return Promise.resolve({ quota: 0, usage: 0 }); }, persist: function () { return Promise.resolve(false); }, persisted: function () { return Promise.resolve(false); } };
navigator.connection = { effectiveType: '4g', downlink: 10, rtt: 50, saveData: false, addEventListener: function () {}, removeEventListener: function () {} };
navigator.clipboard = { writeText: function () { return Promise.reject(new DOMException('Clipboard access is not available', 'NotAllowedError')); }, readText: function () { return Promise.reject(new DOMException('Clipboard access is not available', 'NotAllowedError')); } };
navigator.webdriver = false; navigator.pdfViewerEnabled = false; navigator.deviceMemory = 8;

performance.memory = { usedJSHeapSize: 0, totalJSHeapSize: 0, jsHeapSizeLimit: 0 };

G.requestIdleCallback = function (cb) { return setTimeout(function () { cb({ didTimeout: false, timeRemaining: function () { return 10; } }); }, 1); };
G.reportError = function (e) { console.error(e); };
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
)JS"
R"JS(
// ---- The Fetch API (Fetch Standard 5): Headers, the Body mixin, Request and Response, and fetch() (5.6), which reads
// the network's response as it comes (__netStream)
var signalAny = AbortSignal.any, jsonStringify = JSON.stringify;
var byteClose = ReadableByteStreamController.prototype.close, byteError = ReadableByteStreamController.prototype.error;
var defaultError = ReadableStreamDefaultController.prototype.error;
var headersState = new WeakMap(), headersIterators = new WeakMap(), requestState = new WeakMap(), responseState = new WeakMap();
function argsNeeded(args, n, fail) {
  if (args.length < n) throw new TypeError(fail + n + ' argument' + (n > 1 ? 's' : '') + ' required, but only ' + args.length + ' present.');
}
function internalState(states, o) {  // (an interface's brand check: its internal state, or a TypeError)
  var st = states.get(o);
  if (!st) throw new TypeError('Illegal invocation');
  return st;
}
function isNullBodyStatus(s) { return s === 101 || s === 103 || s === 204 || s === 205 || s === 304; }
function isRedirectStatus(s) { return s === 301 || s === 302 || s === 303 || s === 307 || s === 308; }
function utf8Encode(s) { return new TextEncoder().encode(s); }
function unsignedShort(v) {  // WebIDL: ToNumber, then modulo 2^16 (NaN and the infinities are 0)
  var x = +v;
  if (!isFinite(x)) return 0;
  x = Math.trunc(x) % 65536;
  return x < 0 ? x + 65536 : x + 0;
}
function enumValue(v, values, type, fail) {
  v = domString(v);
  if (values.indexOf(v) < 0) throw new TypeError(fail + "The provided value '" + v + "' is not a valid enum value of type " + type + '.');
  return v;
}
// WebIDL: a sequence from an iterable, each item converted as it comes
function sequenceFrom(object, method, convert) {
  var it = method.call(object), out = [];
  if (it === null || (typeof it !== 'object' && typeof it !== 'function')) throw new TypeError('The iterator is not an object.');
  for (var next = it.next; ;) {
    var r = next.call(it);
    if (r === null || (typeof r !== 'object' && typeof r !== 'function')) throw new TypeError('The iterator result is not an object.');
    if (r.done) return out;
    out.push(convert(r.value));
  }
}

// -- header lists (Fetch 2.2.2): [name, value] pairs, a name keeping its case
function headerListContains(list, name) {
  var lower = asciiLower(name);
  return list.some(function (h) { return asciiLower(h[0]) === lower; });
}
function headerListAppend(list, name, value) {  // (in the case of a name already there)
  var lower = asciiLower(name);
  for (var h of list) if (asciiLower(h[0]) === lower) { name = h[0]; break; }
  list.push([name, value]);
}
function headerListDelete(list, name) {
  var lower = asciiLower(name);
  for (var i = list.length - 1; i >= 0; i--) if (asciiLower(list[i][0]) === lower) list.splice(i, 1);
}
function sortAndCombine(list) {  // names lowercased and sorted, values combined (but each Set-Cookie's)
  var names = [], out = [];
  for (var h of list) { var lower = asciiLower(h[0]); if (names.indexOf(lower) < 0) names.push(lower); }
  names.sort();
  for (var name of names) {
    if (name !== 'set-cookie') out.push([name, headerGet(list, name)]);
    else for (var c of list) if (asciiLower(c[0]) === name) out.push([name, c[1]]);
  }
  return out;
}
function headerLines(lines) {  // the header lines the network gave, as a header list
  var list = [];
  for (var line of String(lines).split('\r\n')) {
    var colon = line.indexOf(':');
    if (colon > 0) list.push([line.slice(0, colon).replace(/[\t ]+$/, ''), line.slice(colon + 1).replace(/^[\t ]+|[\t ]+$/g, '')]);
  }
  return list;
}
function corsUnsafeBytes(v) { return /[\0-\x08\n-\x1f"():<>?@[\\\]{}\x7f]/.test(v); }
function corsSafelistedRequestHeader(name, value) {
  if (value.length > 128) return false;
  switch (asciiLower(name)) {
    case 'accept': return !corsUnsafeBytes(value);
    case 'accept-language': case 'content-language': return /^[0-9A-Za-z *,\-.;=]*$/.test(value);
    case 'content-type':
      var mime = !corsUnsafeBytes(value) && parseMime(value);
      return !!mime && /^(application\/x-www-form-urlencoded|multipart\/form-data|text\/plain)$/.test(mimeEssence(mime));
    case 'range':  // (a single range with its start, the form browsers send)
      var range = /^bytes=([0-9]+)-([0-9]*)$/.exec(value);
      return !!range && (range[2] === '' || BigInt(range[1]) <= BigInt(range[2]));
  }
  return false;
}
function noCorsSafelistedRequestHeader(name, value) {
  return /^(accept|accept-language|content-language|content-type)$/i.test(name) && corsSafelistedRequestHeader(name, value);
}

// -- Headers (Fetch 5.1): a header list, maybe a request's or a response's, and a guard on what may change it
function validateHeader(st, name, value, fail) {  // (false: the guard keeps it out quietly)
  if (!httpToken.test(name)) throw new TypeError(fail + 'Invalid name');
  if (/^[\t ]|[\t ]$|[\0\n\r]/.test(value)) throw new TypeError(fail + 'Invalid value');
  if (st.guard === 'immutable') throw new TypeError(fail + 'Headers are immutable');
  if (st.guard === 'request' && forbiddenRequestHeader(name, value)) return false;
  if (st.guard === 'response' && /^set-cookie2?$/i.test(name)) return false;
  return true;
}
function normalizeHeaderValue(v) { return v.replace(/^[\t\n\r ]+|[\t\n\r ]+$/g, ''); }
function appendHeader(st, name, value, fail) {
  value = normalizeHeaderValue(value);
  if (!validateHeader(st, name, value, fail)) return;
  if (st.guard === 'request-no-cors') {
    var temporary = headerGet(st.list, name);
    if (!noCorsSafelistedRequestHeader(name, temporary === null ? value : temporary + ', ' + value)) return;
  }
  headerListAppend(st.list, name, value);
  if (st.guard === 'request-no-cors') headerListDelete(st.list, 'Range');  // (the privileged no-CORS request-headers)
}
// WebIDL: HeadersInit, (sequence<sequence<ByteString>> or record<ByteString, ByteString>): { pairs } or { record }
function headersInit(v, fail) {
  if (v === null || (typeof v !== 'object' && typeof v !== 'function'))
    throw new TypeError(fail + "The provided value is not of type '(record<ByteString, ByteString> or sequence<sequence<ByteString>>)'.");
  var method = v[Symbol.iterator];
  if (method !== undefined && method !== null) {
    if (typeof method !== 'function') throw new TypeError(fail + 'The object\'s [Symbol.iterator] is not a function.');
    return { pairs: sequenceFrom(v, method, function (item) {
      var inner = item !== null && (typeof item === 'object' || typeof item === 'function') ? item[Symbol.iterator] : undefined;
      if (typeof inner !== 'function') throw new TypeError(fail + 'The provided value cannot be converted to a sequence.');
      return sequenceFrom(item, inner, function (s) { return byteString(s, fail); });
    }) };
  }
  var record = [];
  for (var key of Reflect.ownKeys(v)) {
    var d = Reflect.getOwnPropertyDescriptor(v, key);
    if (d && d.enumerable) record.push([byteString(key, fail), byteString(v[key], fail)]);
  }
  return { record: record };
}
function fillHeaders(st, init, fail) {
  if (init.record) for (var r of init.record) appendHeader(st, r[0], r[1], fail);
  else for (var h of init.pairs) {
    if (h.length !== 2) throw new TypeError(fail + 'Invalid value');
    appendHeader(st, h[0], h[1], fail);
  }
}
function makeHeaders(list, guard) {
  var headers = Object.create(Headers.prototype);
  headersState.set(headers, { list: list, guard: guard });
  return headers;
}
class Headers {
  constructor() {
    var fail = "Failed to construct 'Headers': ", init = arguments[0], st = { list: [], guard: 'none' };
    init = init === undefined ? null : headersInit(init, fail);
    headersState.set(this, st);
    if (init) fillHeaders(st, init, fail);
  }
  append(name, value) {
    var st = internalState(headersState, this), fail = "Failed to execute 'append' on 'Headers': ";
    argsNeeded(arguments, 2, fail);
    appendHeader(st, byteString(name, fail), byteString(value, fail), fail);
  }
  delete(name) {
    var st = internalState(headersState, this), fail = "Failed to execute 'delete' on 'Headers': ";
    argsNeeded(arguments, 1, fail);
    name = byteString(name, fail);
    if (!validateHeader(st, name, '', fail)) return;
    if (st.guard === 'request-no-cors' && !/^(accept|accept-language|content-language|content-type|range)$/i.test(name)) return;
    if (!headerListContains(st.list, name)) return;
    headerListDelete(st.list, name);
    if (st.guard === 'request-no-cors') headerListDelete(st.list, 'Range');
  }
  get(name) {
    var st = internalState(headersState, this), fail = "Failed to execute 'get' on 'Headers': ";
    argsNeeded(arguments, 1, fail);
    name = byteString(name, fail);
    if (!httpToken.test(name)) throw new TypeError(fail + 'Invalid name');
    return headerGet(st.list, name);
  }
  getSetCookie() {
    return internalState(headersState, this).list.filter(function (h) { return /^set-cookie$/i.test(h[0]); }).map(function (h) { return h[1]; });
  }
  has(name) {
    var st = internalState(headersState, this), fail = "Failed to execute 'has' on 'Headers': ";
    argsNeeded(arguments, 1, fail);
    name = byteString(name, fail);
    if (!httpToken.test(name)) throw new TypeError(fail + 'Invalid name');
    return headerListContains(st.list, name);
  }
  set(name, value) {
    var st = internalState(headersState, this), fail = "Failed to execute 'set' on 'Headers': ";
    argsNeeded(arguments, 2, fail);
    name = byteString(name, fail);
    value = normalizeHeaderValue(byteString(value, fail));
    if (!validateHeader(st, name, value, fail)) return;
    if (st.guard === 'request-no-cors' && !noCorsSafelistedRequestHeader(name, value)) return;
    headerSet(st.list, name, value);
    if (st.guard === 'request-no-cors') headerListDelete(st.list, 'Range');
  }
  // iterable<ByteString, ByteString> (WebIDL 3.7.9): over the list sorted and combined, as it is at each step
  entries() { return headersIterator(this, 'key+value'); }
  forEach(callback) {
    var st = internalState(headersState, this), fail = "Failed to execute 'forEach' on 'Headers': ", thisArg = arguments[1];
    argsNeeded(arguments, 1, fail);
    if (typeof callback !== 'function') throw new TypeError(fail + "The callback provided as parameter 1 is not a function.");
    for (var i = 0, pairs = sortAndCombine(st.list); i < pairs.length; i++, pairs = sortAndCombine(st.list))
      Reflect.apply(callback, thisArg, [pairs[i][1], pairs[i][0], this]);
  }
  keys() { return headersIterator(this, 'key'); }
  values() { return headersIterator(this, 'value'); }
}
enumerableMembers(Headers);
Object.defineProperty(Headers.prototype, Symbol.iterator, { value: Headers.prototype.entries, writable: true, configurable: true });
var headersIteratorPrototype = Object.create(Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]())));
Object.defineProperty(headersIteratorPrototype, 'next', { value: function next() {
  var it = internalState(headersIterators, this), pairs = sortAndCombine(headersState.get(it.target).list);
  if (it.index >= pairs.length) return { value: undefined, done: true };
  var pair = pairs[it.index++];
  return { value: it.kind === 'key' ? pair[0] : it.kind === 'value' ? pair[1] : [pair[0], pair[1]], done: false };
}, writable: true, enumerable: true, configurable: true });
Object.defineProperty(headersIteratorPrototype, Symbol.toStringTag, { value: 'Headers Iterator', configurable: true });
function headersIterator(target, kind) {
  internalState(headersState, target);
  var it = Object.create(headersIteratorPrototype);
  headersIterators.set(it, { target: target, kind: kind, index: 0 });
  return it;
}
)JS"
R"JS(
// -- bodies (Fetch 2.2.9). A body made from bytes keeps them (its source) and makes its stream only when it is
// wanted; until then `read` stands for the stream being read to its end. A stream's body has no bytes.
function bytesBody(bytes) { return { stream: null, bytes: bytes, read: false }; }
function bodyStream(b) {
  if (!b.stream) {
    if (!b.read) b.stream = bytesStream(b.bytes);
    else {  // (read already: a stream that was)
      var controller;
      b.stream = new ReadableStream({ type: 'bytes', start: function (c) { controller = c; } });
      byteClose.call(controller);
      b.stream[$].disturbed = true;
    }
  }
  return b.stream;
}
function bodyUsed(b) { return b !== null && (b.stream ? b.stream[$].disturbed : b.read); }
function bodyUnusable(b) { return b !== null && (b.stream ? b.stream[$].disturbed || b.stream[$].reader !== undefined : b.read); }
function cloneBody(b) {  // (a stream is teed, the original keeping one branch)
  if (b === null) return null;
  if (!b.stream) return bytesBody(b.bytes);
  var two = teeStream(b.stream);
  b.stream = two[0];
  return { stream: two[1], bytes: b.bytes, read: false };
}
function proxyBody(b) {  // (Streams: create a proxy: the body's stream piped into a new one)
  var identity = new TransformStream();
  handled(pipe(bodyStream(b), identity.writable, {}));
  return { stream: identity.readable, bytes: b.bytes, read: false };
}
function errorStream(s, e) {
  if (s[$].state !== 'readable') return;
  var c = s[$].controller;
  (c instanceof ReadableByteStreamController ? byteError : defaultError).call(c, e);
}
// WebIDL: BodyInit, (ReadableStream or Blob or BufferSource or FormData or URLSearchParams or USVString)
function bodyInit(v) {
  if (v instanceof ReadableStream || v instanceof Blob || v instanceof FormData || v instanceof URLSearchParams) return v;
  if (brand(abLength, v) || ArrayBuffer.isView(v)) {
    if ((ArrayBuffer.isView(v) ? v.buffer : v).resizable) throw new TypeError('A resizable ArrayBuffer cannot be a body.');
    return v;
  }
  return usv(v);
}
function bufferSourceBytes(v) {  // a copy of the bytes it holds (none, once its buffer is detached)
  var view = ArrayBuffer.isView(v), buffer = view ? v.buffer : v;
  if (buffer.detached) return new Uint8Array(0);
  return new Uint8Array(view ? buffer.slice(v.byteOffset, v.byteOffset + v.byteLength) : buffer.slice(0));
}
function extractBody(v, keepalive, fail) {  // Fetch 5.2, extract a body with type: { body, type }
  if (v instanceof ReadableStream) {
    if (keepalive) throw new TypeError(fail + 'A keepalive request cannot have a ReadableStream body.');
    if (v[$].disturbed || v[$].reader !== undefined) throw new TypeError(fail + 'The ReadableStream is disturbed or locked.');
    return { body: { stream: v, bytes: null, read: false }, type: null };
  }
  if (blobState.has(v)) return { body: bytesBody(blobBytes(v)), type: blobOf(v).type === '' ? null : blobOf(v).type };
  if (v instanceof FormData) {
    var m = multipart(v._l.map(engineEntry));
    return { body: bytesBody(new Uint8Array(m[0])), type: 'multipart/form-data; boundary=' + m[1] };
  }
  if (v instanceof URLSearchParams) {
    var query = v._l.map(function (p) { return formEncode(p[0]) + '=' + formEncode(p[1]); }).join('&');
    return { body: bytesBody(utf8Encode(query)), type: 'application/x-www-form-urlencoded;charset=UTF-8' };
  }
  if (typeof v !== 'string') return { body: bytesBody(bufferSourceBytes(v)), type: null };
  return { body: bytesBody(utf8Encode(v)), type: 'text/plain;charset=UTF-8' };
}
// multipart/form-data (RFC 7578) for formData(): a part whose Content-Disposition has a filename is a File (of the
// part's Content-Type, else text/plain), any other UTF-8 text. Names are as written (the %22, %0D and %0A an encoder
// writes for ", CR and LF stay, as in Chromium). What is not well-formed is a TypeError.
function multipartEntries(bytes, boundary) {
  var fail = new TypeError('Failed to parse the body as multipart/form-data.'), text = '', entries = [];
  for (var i = 0; i < bytes.length; i += 8192) text += String.fromCharCode.apply(null, bytes.subarray(i, i + 8192));  // (a code unit a byte)
  var utf8 = function (b) { return new TextDecoder('utf-8', { ignoreBOM: true }).decode(b); };
  var decode = function (s) { return utf8(Uint8Array.from(s, function (ch) { return ch.charCodeAt(0); })); };
  var delimiter = '--' + boundary, at = text.startsWith(delimiter) ? 0 : text.indexOf('\r\n' + delimiter);  // (after any preamble)
  if (boundary === '' || at < 0) throw fail;
  at += at === 0 ? delimiter.length : delimiter.length + 2;
  for (;;) {
    if (text.startsWith('--', at)) return entries;  // (the close delimiter)
    while (text[at] === ' ' || text[at] === '\t') at++;
    if (!text.startsWith('\r\n', at)) throw fail;
    var headersEnd = text.indexOf('\r\n\r\n', at), name = null, filename = null, type = null;
    if (headersEnd < 0) throw fail;
    for (var line of text.slice(at + 2, headersEnd).split('\r\n')) {
      var colon = line.indexOf(':');
      if (colon <= 0) throw fail;
      var field = asciiLower(line.slice(0, colon).trim()), value = line.slice(colon + 1).trim();
      if (field === 'content-type') type = value;
      if (field !== 'content-disposition') continue;
      var parts = value.split(';');
      if (asciiLower(parts[0].trim()) !== 'form-data') throw fail;
      for (var p = { i: parts[0].length }; p.i < value.length;) {  // its parameters
        p.i++;
        while (value[p.i] === ' ' || value[p.i] === '\t') p.i++;
        var eq = value.indexOf('=', p.i), semicolon = value.indexOf(';', p.i);
        if (eq < 0 || (semicolon >= 0 && semicolon < eq)) { p.i = semicolon < 0 ? value.length : semicolon; continue; }  // (one with no value)
        var key = asciiLower(value.slice(p.i, eq).trim()), v;
        p.i = eq + 1;
        if (value[p.i] === '"') { v = quotedString(value, p, true); }
        else { var end = value.indexOf(';', p.i); v = value.slice(p.i, end < 0 ? value.length : end).trim(); p.i = end < 0 ? value.length : end; }
        while (p.i < value.length && value[p.i] !== ';') p.i++;
        if (key === 'name') name = v;
        else if (key === 'filename') filename = v;
      }
    }
    if (name === null) throw fail;
    var contentEnd = text.indexOf('\r\n' + delimiter, headersEnd + 4);
    if (contentEnd < 0) throw fail;
    var content = bytes.slice(headersEnd + 4, contentEnd);
    entries.push([decode(name), filename === null ? utf8(content) : makeBlob(content, type === null ? 'text/plain' : type, { name: decode(filename), lastModified: dateNow() })]);
    at = contentEnd + 2 + delimiter.length;
  }
}
function consumeBody(b, convert) {  // Fetch 5.3, consume body
  if (bodyUnusable(b)) return Promise.reject(new TypeError('Body is unusable: Body has already been read'));
  var bytes;
  if (b === null) bytes = Promise.resolve(new Uint8Array(0));
  else if (!b.stream) { b.read = true; bytes = Promise.resolve(b.bytes); }
  else bytes = readAllBytes(b.stream);
  return bytes.then(convert);
}
// The Body mixin's members on C's prototype: bodyOf(o) is o's body and headersOf(o) its header list, after C's brand check
function includeBody(C, bodyOf, headersOf) {
  function consume(o, convert) {
    var b;
    try { b = bodyOf(o); } catch (e) { return Promise.reject(e); }
    return consumeBody(b, function (bytes) { return convert(bytes, headersOf(o)); });
  }
  var members = {
    get body() { var b = bodyOf(this); return b === null ? null : bodyStream(b); },
    get bodyUsed() { return bodyUsed(bodyOf(this)); },
    arrayBuffer() { return consume(this, function (bytes) { return bytes.slice().buffer; }); },
    blob() {
      return consume(this, function (bytes, headers) {
        var mime = extractMime(headers);
        return makeBlob(bytes, mime ? serializeMime(mime) : '', null);
      });
    },
    bytes() { return consume(this, function (bytes) { return bytes.slice(); }); },
    formData() {
      return consume(this, function (bytes, headers) {
        var mime = extractMime(headers), essence = mime && mimeEssence(mime), data = new FormData();
        if (essence === 'multipart/form-data' && mime.params.has('boundary')) data._l = multipartEntries(bytes, mime.params.get('boundary'));
        else if (essence === 'application/x-www-form-urlencoded') data._l = formParse(new TextDecoder('utf-8', { ignoreBOM: true }).decode(bytes));
        else throw new TypeError('Failed to parse the body as FormData: its MIME type is neither multipart/form-data nor application/x-www-form-urlencoded.');
        return data;
      });
    },
    json() { return consume(this, function (bytes) { return parseJSON(new TextDecoder().decode(bytes)); }); },
    text() { return consume(this, function (bytes) { return new TextDecoder().decode(bytes); }); },
    textStream() {
      var b = bodyOf(this);
      if (bodyUnusable(b)) throw new TypeError('Body is unusable: Body has already been read');
      if (b === null) return new ReadableStream({ start: function (c) { c.close(); } });
      var decoder = new TextDecoderStream();
      handled(pipe(bodyStream(b), decoder.writable, {}));
      return decoder.readable;
    }
  };
  for (var k of Object.getOwnPropertyNames(members)) {
    var d = Object.getOwnPropertyDescriptor(members, k);
    d.enumerable = true;
    Object.defineProperty(C.prototype, k, d);
  }
}
)JS"
R"JS(
// -- Request (Fetch 5.4)
function newRequest(url) {
  return { method: 'GET', url: url, headers: [], body: null, mode: 'no-cors', credentials: 'same-origin', cache: 'default', redirect: 'follow',
           referrer: 'client', referrerPolicy: '', integrity: '', keepalive: false, priority: 'auto', reloadNavigation: false,
           historyNavigation: false, useCorsPreflight: false };
}
function copyRequest(r) {  // (but its body)
  var c = Object.assign({}, r);
  c.headers = r.headers.map(function (h) { return [h[0], h[1]]; });
  c.body = null;
  return c;
}
function makeRequestObject(request, guard, signal) {
  var o = Object.create(Request.prototype);
  requestState.set(o, { request: request, headers: makeHeaders(request.headers, guard), signal: signal });
  return o;
}
// WebIDL: the RequestInit dictionary, its members read in order; those not given are not there
function requestInit(v, fail) {
  var init = Object.create(null), x;
  if (v === undefined || v === null) return init;
  if (typeof v !== 'object' && typeof v !== 'function') throw new TypeError(fail + "The provided value is not of type 'RequestInit'.");
  if ((x = v.body) !== undefined) init.body = x === null ? null : bodyInit(x);
  if ((x = v.cache) !== undefined) init.cache = enumValue(x, ['default', 'no-store', 'reload', 'no-cache', 'force-cache', 'only-if-cached'], 'RequestCache', fail);
  if ((x = v.credentials) !== undefined) init.credentials = enumValue(x, ['omit', 'same-origin', 'include'], 'RequestCredentials', fail);
  if ((x = v.duplex) !== undefined) init.duplex = enumValue(x, ['half'], 'RequestDuplex', fail);
  if ((x = v.headers) !== undefined) init.headers = headersInit(x, fail);
  if ((x = v.integrity) !== undefined) init.integrity = domString(x);
  if ((x = v.keepalive) !== undefined) init.keepalive = !!x;
  if ((x = v.method) !== undefined) init.method = byteString(x, fail);
  if ((x = v.mode) !== undefined) init.mode = enumValue(x, ['navigate', 'same-origin', 'no-cors', 'cors'], 'RequestMode', fail);
  if ((x = v.priority) !== undefined) init.priority = enumValue(x, ['high', 'low', 'auto'], 'RequestPriority', fail);
  if ((x = v.redirect) !== undefined) init.redirect = enumValue(x, ['follow', 'error', 'manual'], 'RequestRedirect', fail);
  if ((x = v.referrer) !== undefined) init.referrer = usv(x);
  if ((x = v.referrerPolicy) !== undefined)
    init.referrerPolicy = enumValue(x, ['', 'no-referrer', 'no-referrer-when-downgrade', 'same-origin', 'origin', 'strict-origin', 'origin-when-cross-origin',
                                        'strict-origin-when-cross-origin', 'unsafe-url'], 'ReferrerPolicy', fail);
  if ((x = v.signal) !== undefined) {
    if (x !== null && !(x instanceof AbortSignal)) throw new TypeError(fail + "Failed to read the 'signal' property from 'RequestInit': Failed to convert value to 'AbortSignal'.");
    init.signal = x;
  }
  if ((x = v.window) !== undefined) init.window = x;
  return init;
}
class Request {
  constructor(input) {
    var fail = "Failed to construct 'Request': ";
    argsNeeded(arguments, 1, fail);
    if (!requestState.has(input)) input = usv(input);  // (RequestInfo: a Request, or a USVString)
    var init = requestInit(arguments[1], fail), initGiven = Object.keys(init).length > 0;
    var request, fallbackMode = null, baseURL = document.baseURI, signal = null, inputBody = null;
    if (typeof input === 'string') {
      var parsed;
      try { parsed = new URL(input, baseURL); } catch (e) { throw new TypeError(fail + 'Failed to parse URL from ' + input); }
      if (parsed.username !== '' || parsed.password !== '') throw new TypeError(fail + 'Request cannot be constructed from a URL that includes credentials: ' + input);
      request = newRequest(parsed.href);
      fallbackMode = 'cors';
    } else {
      var given = requestState.get(input);
      request = given.request;
      signal = given.signal;
      inputBody = request.body;
    }
    if ('window' in init && init.window !== null) throw new TypeError(fail + "'window' can only be null.");
    request = copyRequest(request);
    if (initGiven) {
      if (request.mode === 'navigate') request.mode = 'same-origin';
      request.reloadNavigation = request.historyNavigation = false;
      request.referrer = 'client';
      request.referrerPolicy = '';
    }
    if ('referrer' in init) {
      if (init.referrer === '') request.referrer = 'no-referrer';
      else {
        var referrer;
        try { referrer = new URL(init.referrer, baseURL); } catch (e) { throw new TypeError(fail + "Referrer '" + init.referrer + "' is not a valid URL."); }
        var client = (referrer.protocol === 'about:' && referrer.pathname === 'client') || documentOrigin === 'null' || referrer.origin !== documentOrigin;
        request.referrer = client ? 'client' : referrer.href;
      }
    }
    if ('referrerPolicy' in init) request.referrerPolicy = init.referrerPolicy;
    var mode = 'mode' in init ? init.mode : fallbackMode;
    if (mode === 'navigate') throw new TypeError(fail + "Cannot construct a Request with a RequestInit whose mode member is set as 'navigate'.");
    if (mode !== null) request.mode = mode;
    if ('credentials' in init) request.credentials = init.credentials;
    if ('cache' in init) request.cache = init.cache;
    if (request.cache === 'only-if-cached' && request.mode !== 'same-origin') throw new TypeError(fail + "'only-if-cached' can be set only with 'same-origin' mode");
    if ('redirect' in init) request.redirect = init.redirect;
    if ('integrity' in init) request.integrity = init.integrity;
    if ('keepalive' in init) request.keepalive = init.keepalive;
    if ('method' in init) {
      if (!httpToken.test(init.method)) throw new TypeError(fail + "'" + init.method + "' is not a valid HTTP method.");
      if (forbiddenMethod(init.method)) throw new TypeError(fail + "'" + init.method + "' HTTP method is unsupported.");
      request.method = normalizeMethod(init.method);
    }
    if ('signal' in init) signal = init.signal;
    if ('priority' in init) request.priority = init.priority;
    var st = { request: request, headers: makeHeaders(request.headers, 'request'), signal: signalAny.call(AbortSignal, signal ? [signal] : []) };
    var hs = headersState.get(st.headers);
    requestState.set(this, st);
    if (request.mode === 'no-cors') {
      if (!/^(GET|HEAD|POST)$/.test(request.method)) throw new TypeError(fail + "'" + request.method + "' is unsupported in no-cors mode.");
      hs.guard = 'request-no-cors';
    }
    if (initGiven) {  // (the headers again, through the guard)
      var copy = hs.list.slice();
      hs.list.length = 0;
      if ('headers' in init) fillHeaders(hs, init.headers, fail);
      else for (var h of copy) appendHeader(hs, h[0], h[1], fail);
    }
    if (((init.body !== undefined && init.body !== null) || inputBody !== null) && (request.method === 'GET' || request.method === 'HEAD'))
      throw new TypeError(fail + 'Request with GET/HEAD method cannot have body.');
    var initBody = null;
    if (init.body !== undefined && init.body !== null) {
      var withType = extractBody(init.body, request.keepalive, fail);
      initBody = withType.body;
      if (withType.type !== null && !headerListContains(hs.list, 'Content-Type')) appendHeader(hs, 'Content-Type', withType.type, fail);
    }
    var inputOrInitBody = initBody !== null ? initBody : inputBody;
    if (inputOrInitBody !== null && inputOrInitBody.bytes === null) {  // (a stream's)
      if (initBody !== null && !('duplex' in init)) throw new TypeError(fail + 'The duplex member must be specified for a request with a streaming body.');
      if (request.mode !== 'same-origin' && request.mode !== 'cors') throw new TypeError(fail + "A request with a streaming body must have mode 'same-origin' or 'cors'.");
      request.useCorsPreflight = true;
    }
    if (initBody === null && inputBody !== null) {
      if (bodyUnusable(inputBody)) throw new TypeError(fail + 'Cannot construct a Request with a Request object that has already been used.');
      inputOrInitBody = proxyBody(inputBody);
    }
    request.body = inputOrInitBody;
  }
  get method() { return internalState(requestState, this).request.method; }
  get url() { return internalState(requestState, this).request.url; }
  get headers() { return internalState(requestState, this).headers; }
  get destination() { internalState(requestState, this); return ''; }
  get referrer() { var r = internalState(requestState, this).request.referrer; return r === 'no-referrer' ? '' : r === 'client' ? 'about:client' : r; }
  get referrerPolicy() { return internalState(requestState, this).request.referrerPolicy; }
  get mode() { return internalState(requestState, this).request.mode; }
  get credentials() { return internalState(requestState, this).request.credentials; }
  get cache() { return internalState(requestState, this).request.cache; }
  get redirect() { return internalState(requestState, this).request.redirect; }
  get integrity() { return internalState(requestState, this).request.integrity; }
  get keepalive() { return internalState(requestState, this).request.keepalive; }
  get isReloadNavigation() { return internalState(requestState, this).request.reloadNavigation; }
  get isHistoryNavigation() { return internalState(requestState, this).request.historyNavigation; }
  get signal() { return internalState(requestState, this).signal; }
  get duplex() { internalState(requestState, this); return 'half'; }
  clone() {
    var st = internalState(requestState, this);
    if (bodyUnusable(st.request.body)) throw new TypeError("Failed to execute 'clone' on 'Request': Request body is already used");
    var cloned = copyRequest(st.request);
    cloned.body = cloneBody(st.request.body);
    return makeRequestObject(cloned, headersState.get(st.headers).guard, signalAny.call(AbortSignal, [st.signal]));
  }
}
enumerableMembers(Request);
includeBody(Request, function (o) { return internalState(requestState, o).request.body; }, function (o) { return requestState.get(o).request.headers; });

// -- Response (Fetch 5.5)
function newResponse() { return { type: 'default', status: 200, statusText: '', headers: [], body: null, urlList: [] }; }
function makeResponseObject(response, guard) {
  var o = Object.create(Response.prototype);
  responseState.set(o, { response: response, headers: makeHeaders(response.headers, guard) });
  return o;
}
function responseInit(v, fail) {  // WebIDL: the ResponseInit dictionary
  var init = Object.create(null), x;
  init.status = 200;
  init.statusText = '';
  if (v === undefined || v === null) return init;
  if (typeof v !== 'object' && typeof v !== 'function') throw new TypeError(fail + "The provided value is not of type 'ResponseInit'.");
  if ((x = v.headers) !== undefined) init.headers = headersInit(x, fail);
  if ((x = v.status) !== undefined) init.status = unsignedShort(x);
  if ((x = v.statusText) !== undefined) init.statusText = byteString(x, fail);
  return init;
}
function initializeResponse(o, init, withType, fail) {
  var st = responseState.get(o), r = st.response;
  if (init.status < 200 || init.status > 599) throw new RangeError(fail + 'The status provided (' + init.status + ') is outside the range [200, 599].');
  if (!/^[\t\x20-\x7e\x80-\xff]*$/.test(init.statusText)) throw new TypeError(fail + 'Invalid statusText');  // (an HTTP reason-phrase)
  r.status = init.status;
  r.statusText = init.statusText;
  if (init.headers !== undefined) fillHeaders(headersState.get(st.headers), init.headers, fail);
  if (withType !== null) {
    if (isNullBodyStatus(r.status)) throw new TypeError(fail + 'Response with null body status cannot have body');
    r.body = withType.body;
    if (withType.type !== null && !headerListContains(r.headers, 'Content-Type')) headerListAppend(r.headers, 'Content-Type', withType.type);
  }
}
class Response {
  constructor() {
    var fail = "Failed to construct 'Response': ", body = arguments[0];
    body = body === undefined || body === null ? null : bodyInit(body);
    var init = responseInit(arguments[1], fail), response = newResponse();
    responseState.set(this, { response: response, headers: makeHeaders(response.headers, 'response') });
    initializeResponse(this, init, body === null ? null : extractBody(body, false, fail), fail);
  }
  static error() { return makeResponseObject({ type: 'error', status: 0, statusText: '', headers: [], body: null, urlList: [] }, 'immutable'); }
  static redirect(url) {
    var fail = "Failed to execute 'redirect' on 'Response': ", status = arguments[1], parsed;
    argsNeeded(arguments, 1, fail);
    url = usv(url);
    status = status === undefined ? 302 : unsignedShort(status);
    try { parsed = new URL(url, document.baseURI); } catch (e) { throw new TypeError(fail + 'Failed to parse URL from ' + url); }
    if (!isRedirectStatus(status)) throw new RangeError(fail + 'Invalid status code');
    var response = newResponse();
    response.status = status;
    headerListAppend(response.headers, 'Location', parsed.href);
    return makeResponseObject(response, 'immutable');
  }
  static json(data) {
    var fail = "Failed to execute 'json' on 'Response': ";
    argsNeeded(arguments, 1, fail);
    var init = responseInit(arguments[1], fail), text = jsonStringify(data);
    if (text === undefined) throw new TypeError(fail + 'The data is not JSON serializable');
    var o = makeResponseObject(newResponse(), 'response');
    initializeResponse(o, init, { body: bytesBody(utf8Encode(text)), type: 'application/json' }, fail);
    return o;
  }
  get type() { return internalState(responseState, this).response.type; }
  get url() { var list = internalState(responseState, this).response.urlList; return list.length ? list[list.length - 1].replace(/#[^]*$/, '') : ''; }
  get redirected() { return internalState(responseState, this).response.urlList.length > 1; }
  get status() { return internalState(responseState, this).response.status; }
  get ok() { var s = internalState(responseState, this).response.status; return s >= 200 && s <= 299; }
  get statusText() { return internalState(responseState, this).response.statusText; }
  get headers() { return internalState(responseState, this).headers; }
  clone() {
    var st = internalState(responseState, this), r = st.response;
    if (bodyUnusable(r.body)) throw new TypeError("Failed to execute 'clone' on 'Response': Response body is already used");
    var cloned = Object.assign({}, r);
    cloned.headers = r.headers.map(function (h) { return [h[0], h[1]]; });
    cloned.urlList = r.urlList.slice();
    cloned.body = cloneBody(r.body);
    return makeResponseObject(cloned, headersState.get(st.headers).guard);
  }
}
enumerableMembers(Response);
for (var staticName of ['error', 'redirect', 'json']) {
  var staticMember = Object.getOwnPropertyDescriptor(Response, staticName);
  staticMember.enumerable = true;
  Object.defineProperty(Response, staticName, staticMember);
}
includeBody(Response, function (o) { return internalState(responseState, o).response.body; }, function (o) { return responseState.get(o).response.headers; });
)JS"
R"JS(
// -- fetch() (Fetch 5.6), on the network's streams (__netStream): its promise settles once the response's head has
// come, and the body's stream gets each piece as it arrives. The request's body is read whole before it is sent.
// The initiatorType of the Resource Timing entry of the next fetch() (bits 3-5 of __netStream's flags): 1 fetch,
// 2 beacon, 3 script (a module, a module worker's script), 4 other (a classic worker's script, a FontFace's font);
// fetch() takes it and puts back 1
var fetchInitiator = 1;
function fetchAs(code, input, init) { fetchInitiator = code; return fetch(input, init); }
function fetch(input) {
  var initiator = fetchInitiator, requestObject;
  fetchInitiator = 1;
  try {
    argsNeeded(arguments, 1, "Failed to execute 'fetch' on '" + (windowGlobal ? 'Window' : 'WorkerGlobalScope') + "': ");
    requestObject = new Request(input, arguments[1]);
  } catch (e) { return Promise.reject(e); }
  var st = requestState.get(requestObject), request = st.request, signal = st.signal, done = newDeferred();
  var call = { id: 0, response: null, controller: null, aborted: false };
  if (signal.aborted) {
    abortFetchCall(done, request, call, signal.reason);
    return done.promise;
  }
  signal.addEventListener('abort', function () {
    call.aborted = true;
    if (call.id) netAbort(call.id);
    call.id = 0;
    abortFetchCall(done, request, call, signal.reason);
  });
  var b = request.body;
  var sent = b === null ? Promise.resolve(null) : b.stream ? readAllBytes(b.stream) : (b.read = true, Promise.resolve(b.bytes));
  sent.then(function (bytes) { if (!call.aborted) startFetch(request, bytes, initiator, call, done); },
            function () { if (!call.aborted) done.reject(new TypeError('Failed to fetch')); });
  return done.promise;
}
function abortFetchCall(done, request, call, error) {  // abort the fetch() call
  done.reject(error);
  var b = request.body;
  if (b !== null && b.stream && b.stream[$].state === 'readable') handled(rsCancel(b.stream, error));
  if (call.response) {
    var body = responseState.get(call.response).response.body;
    if (body !== null && body.stream) errorStream(body.stream, error);
  }
  if (call.controller) errorStream(call.controller[$].stream, error);  // (the network's stream, which a clone's body reads too)
}
function startFetch(request, bytes, initiator, call, done) {
  if (/^blob:/i.test(request.url)) {  // (Fetch 4.3, scheme fetch: a blob URL's blob, all of it)
    var blob = objectURLs.get(request.url.replace(/#[^]*$/, ''));
    if (request.method !== 'GET' || !blobState.has(blob)) { done.reject(new TypeError('Failed to fetch')); return; }
    var body = bytesBody(blobBytes(blob));
    bodyStream(body);  // (made now, so that an abort can error it)
    call.response = makeResponseObject({ type: 'basic', status: 200, statusText: 'OK', headers: [['Content-Length', String(blobOf(blob).size)], ['Content-Type', blobOf(blob).type]],
                                         body: body, urlList: [request.url] }, 'immutable');
    done.resolve(call.response);
    return;
  }
  // (main fetch: a no-cors request to another origin must follow redirects; one to its own origin or to data: need not)
  var crossOriginURL = !/^data:/i.test(request.url) && (documentOrigin === 'null' || new URL(request.url).origin !== documentOrigin);
  if (request.mode === 'no-cors' && request.redirect !== 'follow' && crossOriginURL) { done.reject(new TypeError('Failed to fetch')); return; }
  var flags = (request.credentials === 'include' ? 1 : request.credentials === 'omit' ? 4 : 0) | initiator << 3 | (request.useCorsPreflight ? 256 : 0) | 512 |
              (request.mode === 'no-cors' ? 1024 : request.mode === 'same-origin' ? 2048 : 0) | (request.redirect === 'follow' ? 0 : 4096);
  call.id = netStream(request.method, request.url, request.headers, bytes, flags, function (kind, a, b, url, statusText, lines, redirected, crossOrigin) {
    if (call.aborted) return;
    var c = call.controller;
    if (kind === 1) {
      if (c && canCloseOrEnqueue(c)) bcEnqueue(c, new Uint8Array(a));
    } else if (kind === 2) {
      call.id = 0;
      if (a !== null) {  // (a network error, before the response or while its body came)
        if (!call.response) done.reject(new TypeError('Failed to fetch'));
        else if (c) errorStream(c[$].stream, new TypeError('network error'));
      } else if (c && canCloseOrEnqueue(c)) {
        try { byteClose.call(c); } catch (e) {}  // (a BYOB read it cannot fill errors the stream)
      }
    } else if (request.redirect !== 'follow' && isRedirectStatus(a)) {  // (a redirect the network did not follow)
      if (request.redirect === 'error') {
        netAbort(call.id);
        call.id = 0;
        done.reject(new TypeError('Failed to fetch'));
        return;
      }
      call.response = makeResponseObject({ type: 'opaqueredirect', status: 0, statusText: '', headers: [], body: null, urlList: [url] }, 'immutable');
      done.resolve(call.response);
    } else {
      // A response from another origin on the way is "cors", or for no-cors, an opaque one: none of it can be read
      var urlList = redirected ? [request.url, url] : [url], record;
      if (crossOrigin && request.mode === 'no-cors') record = { type: 'opaque', status: 0, statusText: '', headers: [], body: null, urlList: [] };
      else {
        record = { type: crossOrigin ? 'cors' : 'basic', status: a, statusText: statusText, headers: headerLines(lines), body: null, urlList: urlList };
        if (request.method !== 'HEAD' && !isNullBodyStatus(a)) {
          var stream = new ReadableStream({ type: 'bytes', start: function (k) { call.controller = k; },
                                            cancel: function () { if (call.id) netAbort(call.id); call.id = 0; } });
          record.body = { stream: stream, bytes: null, read: false };
        }
      }
      call.response = makeResponseObject(record, 'immutable');
      done.resolve(call.response);
    }
  });
}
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
    } else if (blobState.has(v)) {  // (File API 3, 4: its serialization and deserialization steps)
      var bs = blobOf(v);
      out = makeBlob(blobBytes(v), bs.type, bs.name === undefined ? null : { name: bs.name, lastModified: bs.lastModified });
    }
    else if (v instanceof ImageData) out = new ImageData(new Uint8ClampedArray(v.data), v.width, v.height);
    else if (geometryState.has(v)) {  // (Geometry 1: a quad's points are sub-serialized, so they keep their identity)
      var gs = geometryState.get(v);
      out = gs.kind === 'quad' ? makeQuad(gs.points.map(function (point) { return copy(point); })) : geometryFromValues(gs.kind, gs.writable, geometryValues(gs));
    }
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
// window.postMessage's arguments, by its two overloads (HTML 9.3.3) as WebIDL resolves them (3.6, overload
// resolution): with three, or a second that is not an object, undefined or null, they are (message, targetOrigin,
// transfer); otherwise (message, options), a WindowPostMessageOptions dictionary, which an array is too (its transfer
// and targetOrigin members: none). Returns { targetOrigin, list }.
function windowPostArgs(args) {
  var second = args[1], fail = "Failed to execute 'postMessage' on 'Window': ";
  var objects = function (v) {  // sequence<object>
    if (v === null || (typeof v !== 'object' && typeof v !== 'function')) throw new TypeError(fail + 'The provided value cannot be converted to a sequence.');
    var method = v[Symbol.iterator];
    if (typeof method !== 'function') throw new TypeError(fail + 'The object must have a callable @@iterator property.');
    return sequenceFrom(v, method, function (x) {
      if (x === null || (typeof x !== 'object' && typeof x !== 'function')) throw new TypeError(fail + 'The provided value is not an object.');
      return x;
    });
  };
  if (args.length >= 3 || (args.length === 2 && second !== undefined && second !== null && typeof second !== 'object' && typeof second !== 'function'))
    return { targetOrigin: usv(second), list: args[2] === undefined ? [] : objects(args[2]) };
  var transfer = second == null ? undefined : second.transfer, targetOrigin = second == null ? undefined : second.targetOrigin;
  return { list: transfer === undefined ? [] : objects(transfer), targetOrigin: targetOrigin === undefined ? '/' : usv(targetOrigin) };
}
function messageEvent(init) {  // (one the browser fires)
  return trustEvent(new MessageEvent('message', Object.assign({ data: null, origin: '', lastEventId: '', source: null, ports: [] }, init)));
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
    if (st.remote && !st.closed) { portsNative.post(st.remote.id, st.remote.side, wireEncode(message, list)); return; }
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
    browserDispatch(port, messageEvent({ data: m.data, ports: m.ports }));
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
  var args = windowPostArgs(arguments), list = args.list;
  targetOrigin = args.targetOrigin;
  var callerId = framesNative ? framesNative.incumbent() : 0, postFrom;
  if (callerId && callerId !== framesNative.self() && (postFrom = engineShared.postFrom.get(framesNative.windowOf(callerId))))
    return void postFrom(framesNative.self(), message, targetOrigin, list);  // called by another window of this engine
  targetOrigin = String(targetOrigin);
  if (targetOrigin === '/') targetOrigin = G.origin;
  else if (targetOrigin !== '*') {
    try { targetOrigin = new URL(targetOrigin).origin; } catch (e) { throw new DOMException("Invalid target origin '" + targetOrigin + "' in a call to 'postMessage'.", 'SyntaxError'); }
  }
  var ports = list.filter(function (p) { return p instanceof MessagePort; });
  var caller = framesNative ? proxyFor(callerId) || G : G, origin = caller.origin;
  var data = structuredCopy(message, list), moved = ports.map(movePort);
  setTimeout(function () {
    if (targetOrigin !== '*' && targetOrigin !== G.origin) return;
    browserDispatch(G, messageEvent({ data: data, origin: origin, source: caller, ports: moved }));
  }, 0);
};

)JS"
R"JS(
// ---- XPath 1.0 (W3C XPath 1.0; DOM Level 3 XPath and the DOM standard's XPathEvaluator): document.evaluate(),
// XPathExpression and XPathResult. In an HTML document a name test without a prefix matches an HTML element by its
// name in lower case (HTML 2.1.? "Interactions with XPath and XSLT"); attributes come as their Attr nodes.
function xpathAttrs(el) {  // (its attributes but namespace declarations)
  var out = [];
  for (var i = 0, info; (info = attrInfo(el, i)); i++) if (!/^xmlns(:|$)/.test(info[3])) out.push(attrNodeFor(el, info));
  return out;
}
function xpathError(message) { return new DOMException("Failed to execute 'evaluate' on 'Document': " + message, 'SyntaxError'); }
// -- the tokens (3.7): numbers, literals, names, operators, with the rules that tell an operator name from a name
var XP_AXES = ['ancestor', 'ancestor-or-self', 'attribute', 'child', 'descendant', 'descendant-or-self', 'following', 'following-sibling',
               'namespace', 'parent', 'preceding', 'preceding-sibling', 'self'];
function xpathTokens(src) {
  var out = [], i = 0;
  var nameStart = /[A-Za-z_]|[^\x00-\xbf]/, nameChar = /[-.\w\xb7]|[^\x00-\xbf]/;
  while (i < src.length) {
    var c = src[i];
    if (/\s/.test(c)) { i++; continue; }
    var two = src.substr(i, 2);
    if (two === '//' || two === '::' || two === '..' || two === '!=' || two === '<=' || two === '>=') { out.push({ t: 'op', v: two }); i += 2; continue; }
    if ('()[]@,|+-=<>/*'.indexOf(c) >= 0 || (c === '.' && !/\d/.test(src[i + 1] || ''))) { out.push({ t: 'op', v: c }); i++; continue; }
    if (c === '$') { i++; var vs = i; while (i < src.length && nameChar.test(src[i])) i++; out.push({ t: 'var', v: src.slice(vs, i) }); continue; }
    if (c === '"' || c === "'") {
      var end = src.indexOf(c, i + 1);
      if (end < 0) throw xpathError('The string is not closed.');
      out.push({ t: 'lit', v: src.slice(i + 1, end) }); i = end + 1; continue;
    }
    if (/[\d.]/.test(c)) { var ns = i; while (i < src.length && /\d/.test(src[i])) i++; if (src[i] === '.') { i++; while (i < src.length && /\d/.test(src[i])) i++; } out.push({ t: 'num', v: +src.slice(ns, i) }); continue; }
    if (nameStart.test(c)) {
      var s = i;
      while (i < src.length && nameChar.test(src[i])) i++;
      if (src[i] === ':' && src[i + 1] !== ':') {  // a QName, or prefix:*
        if (src[i + 1] === '*') { out.push({ t: 'name', v: src.slice(s, i + 2) }); i += 2; continue; }
        if (nameStart.test(src[i + 1] || '')) { i++; while (i < src.length && nameChar.test(src[i])) i++; }
      }
      out.push({ t: 'name', v: src.slice(s, i) });
      continue;
    }
    throw xpathError("'" + c + "' is not allowed here.");
  }
  // (3.7: after a token that is not @, ::, (, [, , or an operator, * and the operator names are operators)
  for (var k = 0; k < out.length; k++) {
    var prev = out[k - 1], tok = out[k];
    var afterOperand = prev && !(prev.t === 'op' && ['@', '::', '(', '[', ',', '/', '//', '|', '+', '-', '=', '!=', '<', '<=', '>', '>=', '*'].indexOf(prev.v) >= 0) && !(prev.t === 'name' && prev.op);
    if (afterOperand && tok.t === 'op' && tok.v === '*') tok.mul = true;
    if (afterOperand && tok.t === 'name' && ['and', 'or', 'mod', 'div'].indexOf(tok.v) >= 0) { tok.t = 'op'; tok.op = true; }
  }
  return out;
}
// -- the grammar (3.1-3.5), as a tree of plain objects
function xpathParse(src) {
  var toks = xpathTokens(src), at = 0;
  var peek = function (o) { var t = toks[at + (o || 0)]; return t; };
  var isOp = function (v, o) { var t = peek(o); return t && t.t === 'op' && t.v === v && (v !== '*' || t.mul); };
  var take = function (v) { if (!isOp(v)) throw xpathError("'" + v + "' was expected."); at++; };
  function binary(next, ops) {
    return function () {
      var left = next();
      for (;;) {
        var t = peek();
        if (!t || t.t !== 'op' || ops.indexOf(t.v) < 0 || (t.v === '*' && !t.mul)) return left;
        at++;
        left = { k: 'bin', op: t.v, a: left, b: next() };
      }
    };
  }
  function unary() { if (isOp('-')) { at++; return { k: 'neg', a: unary() }; } return union(); }
  function union() {
    var left = path();
    while (isOp('|')) { at++; left = { k: 'union', a: left, b: path() }; }
    return left;
  }
  var mult = binary(unary, ['*', 'div', 'mod']), add = binary(mult, ['+', '-']), rel = binary(add, ['<', '<=', '>', '>=']);
  var eq = binary(rel, ['=', '!=']), and = binary(eq, ['and']), or = binary(and, ['or']);
  function primaryStart() {
    var t = peek();
    if (!t) return false;
    if (t.t === 'var' || t.t === 'lit' || t.t === 'num' || (t.t === 'op' && t.v === '(')) return true;
    var n = peek(1);
    return t.t === 'name' && n && n.t === 'op' && n.v === '(' && ['node', 'text', 'comment', 'processing-instruction'].indexOf(t.v) < 0;
  }
  function path() {
    if (primaryStart()) {
      var e = filter();
      if (isOp('/') || isOp('//')) return { k: 'path', from: e, steps: relSteps([]) };
      return e;
    }
    var steps = [], absolute = false;
    if (isOp('/')) {
      at++; absolute = true;
      var t = peek();
      if (!t || (t.t === 'op' && !(t.v === '.' || t.v === '..' || t.v === '@' || t.v === '*'))) return { k: 'path', absolute: true, steps: [] };
    } else if (isOp('//')) {
      at++; absolute = true;
      steps.push({ axis: 'descendant-or-self', test: { type: 'node' }, preds: [] });
    }
    steps.push(step());
    return { k: 'path', absolute: absolute, steps: relSteps(steps) };
  }
  function relSteps(steps) {
    for (;;) {
      if (isOp('/')) { at++; steps.push(step()); }
      else if (isOp('//')) { at++; steps.push({ axis: 'descendant-or-self', test: { type: 'node' }, preds: [] }, step()); }
      else return steps;
    }
  }
  function filter() {
    var t = peek(), e;
    at++;
    if (t.t === 'var') throw xpathError('Variables are not supported.');
    if (t.t === 'lit') e = { k: 'lit', v: t.v };
    else if (t.t === 'num') e = { k: 'num', v: t.v };
    else if (t.t === 'op') { e = or(); take(')'); }
    else {  // a function call
      take('(');
      var args = [];
      if (!isOp(')')) { args.push(or()); while (isOp(',')) { at++; args.push(or()); } }
      take(')');
      e = { k: 'call', name: t.v, args: args };
    }
    var preds = [];
    while (isOp('[')) { at++; preds.push(or()); take(']'); }
    return preds.length ? { k: 'filter', e: e, preds: preds } : e;
  }
  function step() {
    if (isOp('.')) { at++; return { axis: 'self', test: { type: 'node' }, preds: [] }; }
    if (isOp('..')) { at++; return { axis: 'parent', test: { type: 'node' }, preds: [] }; }
    var axis = 'child', t = peek();
    if (isOp('@')) { at++; axis = 'attribute'; }
    else if (t && t.t === 'name' && isOp('::', 1)) {
      if (XP_AXES.indexOf(t.v) < 0) throw xpathError("'" + t.v + "' is not an axis.");
      axis = t.v; at += 2;
    }
    t = peek();
    var test;
    if (!t) throw xpathError('A step is missing.');
    if (t.t === 'op' && t.v === '*') { at++; test = { type: 'name', prefix: null, local: '*' }; }
    else if (t.t === 'name' || (t.t === 'op' && t.op)) {
      at++;
      if (isOp('(') && ['node', 'text', 'comment', 'processing-instruction'].indexOf(t.v) >= 0) {
        at++;
        var target = null;
        if (t.v === 'processing-instruction' && peek() && peek().t === 'lit') { target = peek().v; at++; }
        take(')');
        test = { type: t.v, target: target };
      } else {
        var colon = t.v.indexOf(':');
        test = { type: 'name', prefix: colon >= 0 ? t.v.slice(0, colon) : null, local: colon >= 0 ? t.v.slice(colon + 1) : t.v };
      }
    } else throw xpathError("'" + (t.v === undefined ? '' : t.v) + "' cannot begin a step.");
    var preds = [];
    while (isOp('[')) { at++; preds.push(or()); take(']'); }
    return { axis: axis, test: test, preds: preds };
  }
  var tree = or();
  if (at < toks.length) throw xpathError('The expression has more after its end.');
  return tree;
}
)JS"
R"JS(
// -- evaluation (2-4): values are node-sets (arrays in document order), strings, numbers and booleans
function xpathOrder(a, b) {
  if (a === b) return 0;
  var na = a.nodeType === 2 ? a.ownerElement : a, nb = b.nodeType === 2 ? b.ownerElement : b;
  if (na === nb) return a.nodeType === 2 ? (b.nodeType === 2 ? (a.name < b.name ? -1 : 1) : 1) : -1;  // (an element's attributes after it)
  var p = na.compareDocumentPosition(nb);
  return p & Node.DOCUMENT_POSITION_FOLLOWING || p & Node.DOCUMENT_POSITION_CONTAINED_BY ? -1 : 1;
}
function xpathUnique(nodes) {
  var out = [], seen = new Set();
  for (var n of nodes) if (!seen.has(n)) { seen.add(n); out.push(n); }
  return out.sort(xpathOrder);
}
function xpathStringOf(n) {
  if (n.nodeType === 2) return n.value;
  if (n.nodeType === 1 || n.nodeType === 9 || n.nodeType === 11) {  // (its text descendants, in order)
    var out = '';
    (function walk(x) { for (var c = x.firstChild; c; c = c.nextSibling) { if (c.nodeType === 3 || c.nodeType === 4) out += c.data; else if (c.nodeType === 1) walk(c); } })(n);
    return out;
  }
  return n.nodeValue || '';
}
function xpathString(v) {
  if (Array.isArray(v)) return v.length ? xpathStringOf(v[0]) : '';
  if (typeof v === 'number') return v !== v ? 'NaN' : v === Infinity ? 'Infinity' : v === -Infinity ? '-Infinity' : Object.is(v, -0) ? '0' : String(+v.toFixed(15)).indexOf('e') >= 0 ? v.toFixed(20).replace(/\.?0+$/, '') : String(v);
  return String(v);
}
function xpathNumber(v) {
  if (typeof v === 'number') return v;
  if (typeof v === 'boolean') return v ? 1 : 0;
  var s = xpathString(v).trim();
  return /^-?(\d+(\.\d*)?|\.\d+)$/.test(s) ? +s : NaN;
}
function xpathBoolean(v) { return Array.isArray(v) ? v.length > 0 : typeof v === 'number' ? v !== 0 && v === v : typeof v === 'string' ? v.length > 0 : !!v; }
function xpathHTML(doc) { return !!doc && doc.contentType !== 'application/xhtml+xml' && !(typeof XMLDocument === 'function' && doc instanceof XMLDocument); }
function xpathTest(test, n, axis, ctx) {
  if (test.type === 'node') return true;
  if (test.type === 'text') return n.nodeType === 3 || n.nodeType === 4;
  if (test.type === 'comment') return n.nodeType === 8;
  if (test.type === 'processing-instruction') return n.nodeType === 7 && (test.target === null || n.target === test.target);
  var principal = axis === 'attribute' ? 2 : 1;  // (the axis' principal node type)
  if (n.nodeType !== principal) return false;
  var ns = test.prefix === null ? null : ctx.resolve(test.prefix);
  if (test.local === '*') return test.prefix === null || (n.namespaceURI || null) === ns;
  if (principal === 2) return test.prefix === null && n.localName === test.local;
  if (test.prefix === null && xpathHTML(ctx.doc) && n.namespaceURI === 'http://www.w3.org/1999/xhtml') return n.localName === test.local.toLowerCase();
  return n.localName === test.local && (n.namespaceURI || null) === ns;
}
function xpathAxis(axis, n) {
  var out = [], k;
  var kids = function (x) { return x.nodeType === 2 ? [] : Array.from(x.childNodes); };
  var descend = function (x) { for (var c of kids(x)) { out.push(c); descend(c); } };
  var parentOf = function (x) { return x.nodeType === 2 ? x.ownerElement : x.parentNode; };
  switch (axis) {
    case 'self': return [n];
    case 'child': return kids(n);
    case 'descendant': descend(n); return out;
    case 'descendant-or-self': out.push(n); descend(n); return out;
    case 'parent': return parentOf(n) ? [parentOf(n)] : [];
    case 'ancestor': case 'ancestor-or-self':
      if (axis === 'ancestor-or-self') out.push(n);
      for (k = parentOf(n); k; k = parentOf(k)) out.push(k);
      return out;  // (reverse document order)
    case 'following-sibling': if (n.nodeType !== 2) for (k = n.nextSibling; k; k = k.nextSibling) out.push(k); return out;
    case 'preceding-sibling': if (n.nodeType !== 2) for (k = n.previousSibling; k; k = k.previousSibling) out.push(k); return out;
    case 'following':  // (an attribute's are its element's descendants, then what follows the element)
      var from = n;
      if (n.nodeType === 2) { descend(n.ownerElement); from = n.ownerElement; }
      for (k = from; k; k = parentOf(k)) for (var s = k.nextSibling; s; s = s.nextSibling) { out.push(s); descend(s); }
      return out;
    case 'preceding':
      var anc = new Set();
      for (k = parentOf(n); k; k = parentOf(k)) anc.add(k);
      var all = [], root = n;
      while (parentOf(root)) root = parentOf(root);
      (function walk(x) { for (var c of kids(x)) { all.push(c); walk(c); } })(root);
      var me = n.nodeType === 2 ? n.ownerElement : n;
      for (var i = 0; i < all.length && all[i] !== me; i++) if (!anc.has(all[i])) out.push(all[i]);
      return out.reverse();
    case 'attribute':
      if (n.nodeType === 1) out.push.apply(out, xpathAttrs(n));
      return out;
    case 'namespace': return [];
  }
  return [];
}
var XP_REVERSE = { ancestor: 1, 'ancestor-or-self': 1, preceding: 1, 'preceding-sibling': 1 };
function xpathStep(step, nodes, ctx) {
  var result = [];
  for (var n of nodes) {
    var found = xpathAxis(step.axis, n).filter(function (x) { return xpathTest(step.test, x, step.axis, ctx); });
    for (var p of step.preds) found = xpathPredicate(p, found, ctx);  // (positions along the axis' own direction)
    result = result.concat(found);
  }
  return xpathUnique(result);
}
function xpathPredicate(pred, nodes, ctx) {
  return nodes.filter(function (n, i) {
    var v = xpathEval(pred, { node: n, position: i + 1, size: nodes.length, doc: ctx.doc, resolve: ctx.resolve });
    return typeof v === 'number' ? v === i + 1 : xpathBoolean(v);
  });
}
function xpathCompare(op, a, b) {
  var test = function (x, y) {
    if (op === '=' || op === '!=') {
      var eqv = typeof x === 'boolean' || typeof y === 'boolean' ? xpathBoolean(x) === xpathBoolean(y)
              : typeof x === 'number' || typeof y === 'number' ? xpathNumber(x) === xpathNumber(y) : xpathString(x) === xpathString(y);
      return op === '=' ? eqv : !eqv;
    }
    var l = xpathNumber(x), r = xpathNumber(y);
    return op === '<' ? l < r : op === '<=' ? l <= r : op === '>' ? l > r : l >= r;
  };
  var aSet = Array.isArray(a), bSet = Array.isArray(b);
  if (aSet && bSet) return a.some(function (x) { var sx = xpathStringOf(x); return b.some(function (y) { return test(sx, xpathStringOf(y)); }); });
  if (aSet) return typeof b === 'boolean' ? test(xpathBoolean(a), b) : a.some(function (x) { return test(typeof b === 'number' ? xpathNumber(xpathStringOf(x)) : xpathStringOf(x), b); });
  if (bSet) return typeof a === 'boolean' ? test(a, xpathBoolean(b)) : b.some(function (y) { return test(a, typeof a === 'number' ? xpathNumber(xpathStringOf(y)) : xpathStringOf(y)); });
  return test(a, b);
}
)JS"
R"JS(
function xpathEval(e, ctx) {
  switch (e.k) {
    case 'lit': return e.v;
    case 'num': return e.v;
    case 'neg': return -xpathNumber(xpathEval(e.a, ctx));
    case 'union': {
      var a = xpathEval(e.a, ctx), b = xpathEval(e.b, ctx);
      if (!Array.isArray(a) || !Array.isArray(b)) throw new TypeError('The operands of | must be node-sets.');
      return xpathUnique(a.concat(b));
    }
    case 'bin': {
      if (e.op === 'or') return xpathBoolean(xpathEval(e.a, ctx)) || xpathBoolean(xpathEval(e.b, ctx));
      if (e.op === 'and') return xpathBoolean(xpathEval(e.a, ctx)) && xpathBoolean(xpathEval(e.b, ctx));
      var l = xpathEval(e.a, ctx), r = xpathEval(e.b, ctx);
      if (['=', '!=', '<', '<=', '>', '>='].indexOf(e.op) >= 0) return xpathCompare(e.op, l, r);
      var x = xpathNumber(l), y = xpathNumber(r);
      return e.op === '+' ? x + y : e.op === '-' ? x - y : e.op === '*' ? x * y : e.op === 'div' ? x / y : x % y;
    }
    case 'filter': {
      var v = xpathEval(e.e, ctx);
      if (!Array.isArray(v)) throw new TypeError('A predicate filters a node-set.');
      for (var p of e.preds) v = xpathPredicate(p, v, ctx);
      return v;
    }
    case 'path': {
      var nodes;
      if (e.from) { nodes = xpathEval(e.from, ctx); if (!Array.isArray(nodes)) throw new TypeError('A path goes on from a node-set.'); }
      else if (e.absolute) { var root = ctx.node; while (root.nodeType === 2 ? root.ownerElement : root.parentNode) root = root.nodeType === 2 ? root.ownerElement : root.parentNode; nodes = [root]; }
      else nodes = [ctx.node];
      for (var s of e.steps) nodes = xpathStep(s, nodes, ctx);
      return nodes;
    }
    case 'call': return xpathCall(e, ctx);
  }
}
function xpathCall(e, ctx) {
  var args = e.args, n = args.length;
  var arg = function (i) { return xpathEval(args[i], ctx); };
  var str = function (i) { return i < n ? xpathString(arg(i)) : xpathStringOf(ctx.node); };
  var nodesArg = function (i) { var v = arg(i); if (!Array.isArray(v)) throw new TypeError('The argument of ' + e.name + '() must be a node-set.'); return v; };
  var want = function (lo, hi) { if (n < lo || n > hi) throw xpathError(e.name + '() takes ' + (lo === hi ? lo : lo + ' to ' + hi) + ' arguments.'); };
  switch (e.name) {
    case 'last': want(0, 0); return ctx.size;
    case 'position': want(0, 0); return ctx.position;
    case 'count': want(1, 1); return nodesArg(0).length;
    case 'id': {
      want(1, 1);
      var v = arg(0), ids = (Array.isArray(v) ? v.map(xpathStringOf).join(' ') : xpathString(v)).split(/\s+/).filter(Boolean), out = [];
      var doc = ctx.node.nodeType === 9 ? ctx.node : ctx.node.ownerDocument || ctx.doc;
      for (var id of ids) { var found = doc.getElementById(id); if (found) out.push(found); }
      return xpathUnique(out);
    }
    case 'local-name': case 'namespace-uri': case 'name': {
      want(0, 1);
      var set = n ? nodesArg(0) : [ctx.node], node = set[0];
      if (!node) return '';
      if (e.name === 'namespace-uri') return node.namespaceURI || '';
      var local = node.nodeType === 1 || node.nodeType === 2 ? node.localName : node.nodeType === 7 ? node.target : '';
      return e.name === 'name' && node.prefix ? node.prefix + ':' + local : local;
    }
    case 'string': want(0, 1); return str(0);
    case 'concat': if (n < 2) throw xpathError('concat() takes 2 or more arguments.'); return args.map(function (a, i) { return xpathString(arg(i)); }).join('');
    case 'starts-with': want(2, 2); return str(0).startsWith(str(1));
    case 'contains': want(2, 2); return str(0).indexOf(str(1)) >= 0;
    case 'substring-before': { want(2, 2); var s1 = str(0), s2 = str(1), at = s1.indexOf(s2); return at < 0 ? '' : s1.slice(0, at); }
    case 'substring-after': { want(2, 2); var t1 = str(0), t2 = str(1), at2 = t1.indexOf(t2); return at2 < 0 ? '' : t1.slice(at2 + t2.length); }
    case 'substring': {
      want(2, 3);
      var whole = Array.from(str(0)), start = Math.round(xpathNumber(arg(1))), len = n > 2 ? Math.round(xpathNumber(arg(2))) : Infinity;
      // (characters at positions p with p >= start and p < start + len, rounded as round() does)
      return whole.filter(function (c, i) { return i + 1 >= start && i + 1 < start + len; }).join('');
    }
    case 'string-length': want(0, 1); return Array.from(str(0)).length;
    case 'normalize-space': want(0, 1); return str(0).replace(/[ \t\n\r]+/g, ' ').replace(/^ | $/g, '');
    case 'translate': {
      want(3, 3);
      var from = Array.from(str(1)), to = Array.from(str(2));
      return Array.from(str(0)).map(function (c) { var i = from.indexOf(c); return i < 0 ? c : i < to.length ? to[i] : ''; }).join('');
    }
    case 'boolean': want(1, 1); return xpathBoolean(arg(0));
    case 'not': want(1, 1); return !xpathBoolean(arg(0));
    case 'true': want(0, 0); return true;
    case 'false': want(0, 0); return false;
    case 'lang': {  // (the xml:lang attribute: an HTML document's elements have none in the XML namespace)
      want(1, 1);
      var lang = str(0).toLowerCase();
      if (xpathHTML(ctx.doc)) return false;
      for (var x = ctx.node.nodeType === 2 ? ctx.node.ownerElement : ctx.node; x; x = x.parentNode)
        if (x.nodeType === 1 && x.hasAttribute('xml:lang')) { var l = x.getAttribute('xml:lang').toLowerCase(); return l === lang || l.startsWith(lang + '-'); }
      return false;
    }
    case 'number': want(0, 1); return n ? xpathNumber(arg(0)) : xpathNumber(xpathStringOf(ctx.node));
    case 'sum': want(1, 1); return nodesArg(0).reduce(function (s, x) { return s + xpathNumber(xpathStringOf(x)); }, 0);
    case 'floor': want(1, 1); return Math.floor(xpathNumber(arg(0)));
    case 'ceiling': want(1, 1); return Math.ceil(xpathNumber(arg(0)));
    case 'round': { want(1, 1); var r = xpathNumber(arg(0)); return r !== r || !isFinite(r) ? r : r < 0 && r >= -0.5 ? -0 : Math.floor(r + 0.5); }
  }
  throw xpathError("'" + e.name + "' is not a function.");
}
)JS"
R"JS(
// -- the DOM interfaces
var xpathKey = {}, treeVersion = G.__treeVersion; delete G.__treeVersion;
// (an iterator stops working once a node of the document changes: its children, attributes or text)
class XPathResult {
  constructor(key) { if (key !== xpathKey) throw new TypeError('Illegal constructor'); }
  get resultType() { return this._type; }
  get numberValue() { if (this._type !== 1) throw new TypeError("The result type is not 'NUMBER_TYPE'."); return this._v; }
  get stringValue() { if (this._type !== 2) throw new TypeError("The result type is not 'STRING_TYPE'."); return this._v; }
  get booleanValue() { if (this._type !== 3) throw new TypeError("The result type is not 'BOOLEAN_TYPE'."); return this._v; }
  get singleNodeValue() { if (this._type !== 8 && this._type !== 9) throw new TypeError("The result type is not a single node."); return this._v[0] || null; }
  get invalidIteratorState() { return (this._type === 4 || this._type === 5) && treeVersion() !== this._version; }
  get snapshotLength() { if (this._type !== 6 && this._type !== 7) throw new TypeError("The result type is not a snapshot."); return this._v.length; }
  iterateNext() {
    if (this._type !== 4 && this._type !== 5) throw new TypeError("The result type is not an iterator.");
    if (this.invalidIteratorState) throw new DOMException('The document has mutated since the result was returned.', 'InvalidStateError');
    return this._v[this._at++] || null;
  }
  snapshotItem(i) { if (this._type !== 6 && this._type !== 7) throw new TypeError("The result type is not a snapshot."); return this._v[i >>> 0] || null; }
}
['ANY_TYPE', 'NUMBER_TYPE', 'STRING_TYPE', 'BOOLEAN_TYPE', 'UNORDERED_NODE_ITERATOR_TYPE', 'ORDERED_NODE_ITERATOR_TYPE', 'UNORDERED_NODE_SNAPSHOT_TYPE',
 'ORDERED_NODE_SNAPSHOT_TYPE', 'ANY_UNORDERED_NODE_TYPE', 'FIRST_ORDERED_NODE_TYPE'].forEach(function (name, i) {
  Object.defineProperty(XPathResult, name, { value: i, enumerable: true });
  Object.defineProperty(XPathResult.prototype, name, { value: i, enumerable: true });
});
function xpathResult(value, type) {
  var r = new XPathResult(xpathKey);
  type = type >>> 0;
  if (type > 9) throw new DOMException("The result type " + type + " is not one XPathResult knows.", 'NotSupportedError');
  if (type === 0) type = Array.isArray(value) ? 4 : typeof value === 'number' ? 1 : typeof value === 'string' ? 2 : 3;
  if (type >= 4 && !Array.isArray(value)) throw new TypeError('The value of the expression is not a node-set.');
  r._type = type; r._at = 0; r._version = treeVersion();
  r._v = type === 1 ? xpathNumber(value) : type === 2 ? xpathString(value) : type === 3 ? xpathBoolean(value) : value;
  return r;
}
class XPathExpression {
  constructor(key, tree, resolver) { if (key !== xpathKey) throw new TypeError('Illegal constructor'); this._tree = tree; this._resolver = resolver; }
  evaluate(contextNode, type, result) {
    if (!(contextNode instanceof Node) && !(contextNode && contextNode.nodeType === 2)) throw new TypeError("Failed to execute 'evaluate' on 'XPathExpression': parameter 1 is not of type 'Node'.");
    var resolver = this._resolver, doc = contextNode.nodeType === 9 ? contextNode : contextNode.ownerDocument || (contextNode.ownerElement && contextNode.ownerElement.ownerDocument);
    var resolve = function (prefix) {
      var ns = resolver ? (typeof resolver === 'function' ? resolver(prefix) : resolver.lookupNamespaceURI(prefix)) : null;
      if (ns === null || ns === undefined) throw new DOMException("The prefix '" + prefix + "' has no namespace.", 'NamespaceError');
      return String(ns);
    };
    return xpathResult(xpathEval(this._tree, { node: contextNode, position: 1, size: 1, doc: doc, resolve: resolve }), type === undefined ? 0 : type);
  }
}
class XPathEvaluator {
  createExpression(expression, resolver) { return new XPathExpression(xpathKey, xpathParse(String(expression)), resolver || null); }
  createNSResolver(node) { return node; }
  evaluate(expression, contextNode, resolver, type, result) { return this.createExpression(expression, resolver).evaluate(contextNode, type, result); }
}
[Document.prototype].forEach(function (proto) {
  proto.createExpression = XPathEvaluator.prototype.createExpression;
  proto.createNSResolver = XPathEvaluator.prototype.createNSResolver;
  proto.evaluate = XPathEvaluator.prototype.evaluate;
});
G.XPathEvaluator = XPathEvaluator; G.XPathExpression = XPathExpression; G.XPathResult = XPathResult;
)JS"
R"JS(
// ---- URLPattern (WHATWG URL Pattern Standard): a pattern for each URL component, compiled to a regular expression
// (2: tokenizing, parsing a pattern string, generating its regular expression and its normalized pattern string),
// made from a constructor string (1.6) or a URLPatternInit (1.4), and matched against URLs with test() and exec()
var UP_COMPONENTS = ['protocol', 'username', 'password', 'hostname', 'port', 'pathname', 'search', 'hash'];
var upNameStart = /[A-Za-z_$]|[^\x00-\x7f]/, upNamePart = /[A-Za-z0-9_$]|[^\x00-\x7f]/;
function upTypeError(m) { return new TypeError("Failed to construct 'URLPattern': " + m); }
// 2.1: the tokens, strict (an invalid one is a TypeError) or lenient (an invalid-char token)
function upTokenize(input, lenient) {
  var out = [], i = 0, cp = Array.from(input);
  var bad = function (from, to, why) { if (!lenient) throw upTypeError(why); out.push({ type: 'invalid-char', index: from, value: cp.slice(from, to).join('') }); };
  while (i < cp.length) {
    var c = cp[i];
    if (c === '*') { out.push({ type: 'asterisk', index: i, value: c }); i++; continue; }
    if (c === '+' || c === '?') { out.push({ type: 'other-modifier', index: i, value: c }); i++; continue; }
    if (c === '\\') {
      if (i === cp.length - 1) { bad(i, i + 1, 'A trailing backslash escapes nothing.'); i++; continue; }
      out.push({ type: 'escaped-char', index: i, value: cp[i + 1] }); i += 2; continue;
    }
    if (c === '{') { out.push({ type: 'open', index: i, value: c }); i++; continue; }
    if (c === '}') { out.push({ type: 'close', index: i, value: c }); i++; continue; }
    if (c === ':') {
      var j = i + 1;
      while (j < cp.length && (j === i + 1 ? upNameStart : upNamePart).test(cp[j])) j++;
      if (j === i + 1) { bad(i, j, 'A name is missing after ":".'); i = j; continue; }
      out.push({ type: 'name', index: i, value: cp.slice(i + 1, j).join('') }); i = j; continue;
    }
    if (c === '(') {
      var depth = 1, k = i + 1, ok = true, rx = '';
      while (k < cp.length) {
        var d = cp[k];
        if (!/^[\x00-\x7f]$/.test(d)) { bad(i, k, 'A regular expression may hold only ASCII.'); ok = false; break; }
        if (k === i + 1 && d === '?') { bad(i, k, 'A regular expression group may not start with "?".'); ok = false; break; }
        if (d === '\\') {
          if (k === cp.length - 1 || !/^[\x00-\x7f]$/.test(cp[k + 1])) { bad(i, k, 'A bad escape in a regular expression.'); ok = false; break; }
          rx += d + cp[k + 1]; k += 2; continue;
        }
        if (d === ')') { if (--depth === 0) { k++; break; } }
        else if (d === '(') {
          depth++;
          if (k === cp.length - 1 || cp[k + 1] !== '?') { bad(i, k, 'A capturing group inside a regular expression.'); ok = false; break; }
        }
        rx += d; k++;
      }
      if (!ok) { i = k; continue; }
      if (depth !== 0) { bad(i, k, 'A regular expression is not closed.'); i = k; continue; }
      if (!rx) { bad(i, k, 'A regular expression is empty.'); i = k; continue; }
      out.push({ type: 'regexp', index: i, value: rx }); i = k; continue;
    }
    out.push({ type: 'char', index: i, value: c }); i++;
  }
  out.push({ type: 'end', index: cp.length, value: '' });
  return out;
}
function upEscapeRegexp(s) { return s.replace(/[.+*?^${}()[\]|/\\]/g, '\\$&'); }
function upEscapePattern(s) { return s.replace(/[+*?:{}()\\]/g, '\\$&'); }
function upSegmentWildcard(opts) { return opts.delimiter ? '[^' + upEscapeRegexp(opts.delimiter) + ']+?' : '.+?'; }
var upModifiers = { '?': 'optional', '*': 'zero-or-more', '+': 'one-or-more' }, upModifierText = { none: '', optional: '?', 'zero-or-more': '*', 'one-or-more': '+' };
// 2.2: a pattern string as a list of parts
function upParse(input, opts, encode) {
  var tokens = upTokenize(input, false), at = 0, parts = [], pending = '', nextName = 0;
  var tryTake = function (type) { var t = tokens[at]; if (t.type !== type) return null; at++; return t; };
  var mustTake = function (type) { var t = tryTake(type); if (!t) throw upTypeError("'" + tokens[at].value + "' is not expected here."); return t; };
  var regexpOrWildcard = function (name) { var t = tryTake('regexp'); if (!name && !t) t = tryTake('asterisk'); return t; };
  var modifierToken = function () { return tryTake('other-modifier') || tryTake('asterisk'); };
  var takeText = function () { var s = ''; for (var t; (t = tryTake('char') || tryTake('escaped-char')); ) s += t.value; return s; };
  var flush = function () {
    if (!pending) return;
    var encoded = encode(pending);
    pending = '';
    if (encoded) parts.push({ type: 'fixed-text', value: encoded, modifier: 'none', name: '', prefix: '', suffix: '' });
  };
  var addPart = function (prefix, nameTok, rxTok, suffix, modTok) {
    var modifier = modTok ? upModifiers[modTok.value] : 'none';
    if (!nameTok && !rxTok && modifier === 'none') { pending += prefix; return; }
    flush();
    if (!nameTok && !rxTok) {
      if (!prefix) return;
      parts.push({ type: 'fixed-text', value: encode(prefix), modifier: modifier, name: '', prefix: '', suffix: '' });
      return;
    }
    var value = !rxTok ? upSegmentWildcard(opts) : rxTok.type === 'asterisk' ? '.*' : rxTok.value, type = 'regexp';
    if (value === upSegmentWildcard(opts)) { type = 'segment-wildcard'; value = ''; }
    else if (value === '.*') { type = 'full-wildcard'; value = ''; }
    var name = nameTok ? nameTok.value : String(nextName++);
    if (parts.some(function (p) { return p.name === name; })) throw upTypeError("The name '" + name + "' is used twice.");
    parts.push({ type: type, value: value, modifier: modifier, name: name, prefix: encode(prefix), suffix: encode(suffix) });
  };
  while (at < tokens.length) {
    var charTok = tryTake('char'), nameTok = tryTake('name'), rxTok = regexpOrWildcard(nameTok);
    if (nameTok || rxTok) {
      var prefix = charTok ? charTok.value : '';
      if (prefix && prefix !== opts.prefix) { pending += prefix; prefix = ''; }
      flush();
      addPart(prefix, nameTok, rxTok, '', modifierToken());
      continue;
    }
    var fixed = charTok || tryTake('escaped-char');
    if (fixed) { pending += fixed.value; continue; }
    if (tryTake('open')) {
      var pre = takeText(), n2 = tryTake('name'), r2 = regexpOrWildcard(n2), suf = takeText();
      mustTake('close');
      addPart(pre, n2, r2, suf, modifierToken());
      continue;
    }
    flush();
    mustTake('end');
  }
  return parts;
}
)JS"
R"JS(
// 2.3: the regular expression of a part list, and the names of its groups
function upRegexp(parts, opts) {
  var out = '^', names = [];
  for (var p of parts) {
    var mod = upModifierText[p.modifier];
    if (p.type === 'fixed-text') { out += p.modifier === 'none' ? upEscapeRegexp(p.value) : '(?:' + upEscapeRegexp(p.value) + ')' + mod; continue; }
    names.push(p.name);
    var v = p.type === 'segment-wildcard' ? upSegmentWildcard(opts) : p.type === 'full-wildcard' ? '.*' : p.value;
    if (!p.prefix && !p.suffix) { out += p.modifier === 'none' || p.modifier === 'optional' ? '(' + v + ')' + mod : '((?:' + v + ')' + mod + ')'; continue; }
    var pre = upEscapeRegexp(p.prefix), suf = upEscapeRegexp(p.suffix);
    if (p.modifier === 'none' || p.modifier === 'optional') { out += '(?:' + pre + '(' + v + ')' + suf + ')' + mod; continue; }
    out += '(?:' + pre + '((?:' + v + ')(?:' + suf + pre + '(?:' + v + '))*)' + suf + ')' + (p.modifier === 'zero-or-more' ? '?' : '');
  }
  return { source: out + '$', names: names };
}
// 2.4: the pattern string a part list normalizes to
function upPatternString(parts, opts) {
  var out = '';
  for (var i = 0; i < parts.length; i++) {
    var p = parts[i], prev = parts[i - 1], next = parts[i + 1], mod = upModifierText[p.modifier];
    if (p.type === 'fixed-text') { out += p.modifier === 'none' ? upEscapePattern(p.value) : '{' + upEscapePattern(p.value) + '}' + mod; continue; }
    var custom = !/^\d/.test(p.name);
    var group = p.suffix !== '' || (p.prefix !== '' && p.prefix !== opts.prefix);
    if (!group && custom && p.type === 'segment-wildcard' && p.modifier === 'none' && next && !next.prefix && !next.suffix)
      group = next.type === 'fixed-text' ? upNamePart.test(Array.from(next.value)[0] || '') : /^\d/.test(next.name);
    if (!group && !p.prefix && prev && prev.type === 'fixed-text' && prev.value.slice(-1) === opts.prefix && opts.prefix) group = true;
    if (group) out += '{';
    out += upEscapePattern(p.prefix);
    if (custom) out += ':' + p.name;
    if (p.type === 'regexp') out += '(' + p.value + ')';
    else if (p.type === 'segment-wildcard' && !custom) out += '(' + upSegmentWildcard(opts) + ')';
    else if (p.type === 'full-wildcard')
      out += !custom && (!prev || prev.type === 'fixed-text' || prev.modifier !== 'none' || group || p.prefix !== '') ? '*' : '(.*)';
    if (p.type === 'segment-wildcard' && custom && p.suffix && upNamePart.test(Array.from(p.suffix)[0])) out += '\\';
    out += upEscapePattern(p.suffix);
    if (group) out += '}';
    out += mod;
  }
  return out;
}
// 1.7: the canonical forms the components' fixed text is encoded to
var upDefaultPorts = { 'http:': '80', 'https:': '443', 'ws:': '80', 'wss:': '443', 'ftp:': '21' };
var upSpecial = ['ftp', 'file', 'http', 'https', 'ws', 'wss'];
function upURL(s, base) { try { return base === undefined ? new URL(s) : new URL(s, base); } catch (e) { throw upTypeError("'" + s + "' is not valid here."); } }
// UTF-8 percent-encoding (URL 1.3) of C0 controls, what is past ~, and the characters `set` holds
function upPercentEncode(s, set) {
  var out = '';
  for (var ch of s) {
    var c = ch.codePointAt(0);
    if (c < 0x20 || c > 0x7e || set.indexOf(ch) >= 0) {
      try { out += encodeURIComponent(ch); } catch (e) { out += '%EF%BF%BD'; }  // (a lone surrogate is U+FFFD)
    } else out += ch;
  }
  return out;
}
var upUserinfoSet = ' "#<>?`{}/:;=@[\\]^|', upSpecialQuerySet = ' "#<>\'', upFragmentSet = ' "<>`';
var upEncoders = {
  protocol: function (v) { if (!v) return v; if (!/^[A-Za-z][A-Za-z0-9+.-]*$/.test(v)) throw upTypeError('Invalid protocol.'); return v.toLowerCase(); },
  username: function (v) { return upPercentEncode(v, upUserinfoSet); },
  password: function (v) { return upPercentEncode(v, upUserinfoSet); },
  hostname: function (v) {
    if (!v) return v;
    if (/[\s#%/:<>?@[\\\]^|]/.test(v) && !/^\[[0-9A-Fa-f:.]*\]?$/.test(v)) throw upTypeError("Invalid hostname '" + v + "'.");
    return /^\[/.test(v) ? v.toLowerCase() : upURL('https://' + v + '/').hostname;
  },
  port: function (v, protocol) {
    if (!v) return v;
    if (!/^\d+$/.test(v) || +v > 65535) throw upTypeError("Invalid port '" + v + "'.");
    var p = String(+v);
    return protocol !== undefined && upDefaultPorts[protocol + ':'] === p ? '' : p;
  },
  pathname: function (v) {
    if (!v) return v;
    var lead = v[0] === '/', path = upURL((lead ? '' : '/-') + v, 'https://dummy.test').pathname;
    return lead ? path : path.slice(2);
  },
  opaquePathname: function (v) { return v ? upURL('a:' + v).pathname : v; },
  search: function (v) { return upPercentEncode(v, upSpecialQuerySet); },
  hash: function (v) { return upPercentEncode(v, upFragmentSet); }
};
)JS"
R"JS(
// 1.4: a URLPatternInit made complete: from a base URL the components before the first given one, and the given ones
// stripped of their separators (and for a URL, canonical)
function upProcessInit(init, type) {
  var r = {};
  var baseOf = function (s) { return type === 'pattern' ? upEscapePattern(s) : s; };
  var has = function (names) { return names.some(function (n) { return init[n] !== undefined; }); };
  var base = null;
  if (init.baseURL !== undefined) {
    base = upURL(String(init.baseURL));
    if (!has(['protocol'])) r.protocol = baseOf(base.protocol.slice(0, -1));
    if (type !== 'pattern' && !has(['protocol', 'hostname', 'port', 'username'])) r.username = baseOf(base.username);
    if (type !== 'pattern' && !has(['protocol', 'hostname', 'port', 'username', 'password'])) r.password = baseOf(base.password);
    if (!has(['protocol', 'hostname'])) r.hostname = baseOf(base.hostname);
    if (!has(['protocol', 'hostname', 'port'])) r.port = baseOf(base.port);
    if (!has(['protocol', 'hostname', 'port', 'pathname'])) r.pathname = baseOf(base.pathname);
    if (!has(['protocol', 'hostname', 'port', 'pathname', 'search'])) r.search = baseOf(base.search.slice(1));
    if (!has(['protocol', 'hostname', 'port', 'pathname', 'search', 'hash'])) r.hash = baseOf(base.hash.slice(1));
  }
  var given = function (name, strip) { var v = String(init[name]); return strip && v[0] === strip ? v.slice(1) : v; };
  if (init.protocol !== undefined) { var pr = given('protocol'); if (pr.slice(-1) === ':') pr = pr.slice(0, -1); r.protocol = type === 'pattern' ? pr : upEncoders.protocol(pr); }
  if (init.username !== undefined) r.username = type === 'pattern' ? given('username') : upEncoders.username(given('username'));
  if (init.password !== undefined) r.password = type === 'pattern' ? given('password') : upEncoders.password(given('password'));
  if (init.hostname !== undefined) r.hostname = type === 'pattern' ? given('hostname') : upEncoders.hostname(given('hostname'));
  if (init.port !== undefined) r.port = type === 'pattern' ? given('port') : upEncoders.port(given('port'), r.protocol);
  if (init.pathname !== undefined) {
    var path = given('pathname');
    // (a relative path goes on from the base URL's directory, when there is one)
    if (base && !/^\//.test(path) && !(type === 'pattern' && /^(\\\/|\{\/)/.test(path)) && base.pathname[0] === '/') {
      var dir = base.pathname.slice(0, base.pathname.lastIndexOf('/') + 1);
      path = baseOf(dir) + path;
    }
    var hierarchical = r.protocol === undefined || r.protocol === '' || upSpecial.indexOf(r.protocol) >= 0;
    r.pathname = type === 'pattern' ? path : hierarchical ? upEncoders.pathname(path) : upEncoders.opaquePathname(path);
  }
  if (init.search !== undefined) r.search = type === 'pattern' ? given('search', '?') : upEncoders.search(given('search', '?'));
  if (init.hash !== undefined) r.hash = type === 'pattern' ? given('hash', '#') : upEncoders.hash(given('hash', '#'));
  return r;
}
// 1.6: a constructor string, split into its components by a lenient tokenizing and a walk through its states
function upParseConstructorString(input) {
  var tokens = upTokenize(input, true), cps = Array.from(input);
  var p = { result: {}, start: 0, index: 0, inc: 1, group: 0, ipv6: 0, special: false, state: 'init' };
  var tokAt = function (i) { return tokens[Math.min(i, tokens.length - 1)]; };
  var plain = function (i, v) { var t = tokAt(i); return t.value === v && (t.type === 'char' || t.type === 'escaped-char' || t.type === 'invalid-char'); };
  var searchPrefix = function (i) {  // (a ? after a name, a group, a regexp or * is their modifier)
    if (plain(i, '?')) return true;
    if (tokAt(i).value !== '?') return false;
    if (i < 1) return true;
    var prev = tokAt(i - 1).type;
    return !(prev === 'name' || prev === 'regexp' || prev === 'close' || prev === 'asterisk');
  };
  var text = function () { return cps.slice(tokAt(p.start).index, tokAt(p.index).index).join(''); };
  var among = function (s, list) { return list.indexOf(s) >= 0; };
  var change = function (next, skip) {
    var s = p.state, r = p.result;
    if (s !== 'init' && s !== 'authority' && s !== 'done') r[s] = text();
    if (s !== 'init' && next !== 'done') {  // (what was skipped over is empty)
      if (among(s, ['protocol', 'authority', 'username', 'password']) && among(next, ['port', 'pathname', 'search', 'hash']) && r.hostname === undefined) r.hostname = '';
      if (among(s, ['protocol', 'authority', 'username', 'password', 'hostname', 'port']) && among(next, ['search', 'hash']) && r.pathname === undefined) r.pathname = p.special ? '/' : '';
      if (among(s, ['protocol', 'authority', 'username', 'password', 'hostname', 'port', 'pathname']) && next === 'hash' && r.search === undefined) r.search = '';
    }
    p.state = next; p.index += skip; p.start = p.index; p.inc = 0;
  };
  var rewind = function () { p.index = p.start; p.inc = 0; };
  for (;;) {
    p.inc = 1;
    var t = tokAt(p.index), i = p.index;
    if (t.type === 'end') {
      if (p.state === 'init') {
        rewind();
        if (plain(p.index, '#')) change('hash', 1);
        else if (searchPrefix(p.index)) change('search', 1);
        else change('pathname', 0);
        p.index += p.inc;
        continue;
      }
      if (p.state === 'authority') { rewind(); p.state = 'hostname'; p.index += p.inc; continue; }
      change('done', 0);
      break;
    }
    if (t.type === 'open') { p.group++; p.index += p.inc; continue; }
    if (p.group > 0) {
      if (t.type === 'close') p.group--;
      else { p.index += p.inc; continue; }
    }
    switch (p.state) {
      case 'init': if (plain(i, ':')) { rewind(); p.state = 'protocol'; } break;
      case 'protocol':
        if (plain(i, ':')) {
          var proto = text(), none = { delimiter: '', prefix: '' };
          var re = new RegExp(upRegexp(upParse(proto, none, upEncoders.protocol), none).source, 'u');
          p.special = upSpecial.some(function (s) { return re.test(s); });
          var next = 'pathname', skip = 1;
          if (plain(i + 1, '/') && plain(i + 2, '/')) { next = 'authority'; skip = 3; }
          else if (p.special) next = 'authority';
          change(next, skip);
        }
        break;
      case 'authority':
        if (plain(i, '@')) { rewind(); p.state = 'username'; }
        else if (plain(i, '/') || searchPrefix(i) || plain(i, '#')) { rewind(); p.state = 'hostname'; }
        break;
      case 'username':
        if (plain(i, ':')) change('password', 1);
        else if (plain(i, '@')) change('hostname', 1);
        break;
      case 'password': if (plain(i, '@')) change('hostname', 1); break;
      case 'hostname':
        if (plain(i, '[')) p.ipv6++;
        else if (plain(i, ']')) p.ipv6--;
        else if (plain(i, ':') && !p.ipv6) change('port', 1);
        else if (plain(i, '/')) change('pathname', 0);
        else if (searchPrefix(i)) change('search', 1);
        else if (plain(i, '#')) change('hash', 1);
        break;
      case 'port':
        if (plain(i, '/')) change('pathname', 0);
        else if (searchPrefix(i)) change('search', 1);
        else if (plain(i, '#')) change('hash', 1);
        break;
      case 'pathname':
        if (searchPrefix(i)) change('search', 1);
        else if (plain(i, '#')) change('hash', 1);
        break;
      case 'search': if (plain(i, '#')) change('hash', 1); break;
    }
    p.index += p.inc;
  }
  if (p.result.hostname !== undefined && p.result.port === undefined) p.result.port = '';
  return p.result;
}
)JS"
R"JS(
var upKey = {}, upState = new WeakMap();
class URLPattern {
  constructor(input, baseURL, options) {
    // (WebIDL overloads: (input, baseURL, options) with three arguments or a second that is not a dictionary, else
    // (input, options))
    var n = arguments.length;
    if (n >= 3 || (n === 2 && baseURL !== undefined && (baseURL === null || typeof baseURL !== 'object'))) baseURL = String(baseURL);
    else { options = baseURL; baseURL = undefined; }
    if (options !== undefined && options !== null && typeof options !== 'object') throw upTypeError('The options are not a URLPatternOptions dictionary.');
    if (input === undefined) input = {};
    if (typeof input !== 'string' && (input === null || typeof input !== 'object')) throw upTypeError('The input is not a string or a URLPatternInit.');
    if (typeof input === 'object' && baseURL !== undefined) throw upTypeError('A base URL goes in the URLPatternInit.');
    var ignoreCase = !!(options && options.ignoreCase), init;
    if (typeof input === 'string') {
      init = upParseConstructorString(input);
      if (baseURL === undefined && init.protocol === undefined) throw upTypeError('A relative constructor string needs a base URL.');
      if (baseURL !== undefined) init.baseURL = String(baseURL);
    } else init = input;
    var processed = upProcessInit(init, 'pattern'), comps = {}, hasGroups = false;
    for (var name of UP_COMPONENTS) if (processed[name] === undefined) processed[name] = '*';
    if (upSpecial.indexOf(processed.protocol) >= 0 && processed.port === upDefaultPorts[processed.protocol + ':']) processed.port = '';
    var self = this;
    var compile = function (name, opts, encode) {
      var parts = upParse(processed[name], opts, encode), rx = upRegexp(parts, opts), re;
      try { re = new RegExp(rx.source, ignoreCase ? 'ui' : 'u'); } catch (e) { throw upTypeError("The pattern for the " + name + " is not a valid regular expression."); }
      if (parts.some(function (p) { return p.type === 'regexp'; })) hasGroups = true;
      comps[name] = { pattern: upPatternString(parts, opts), re: re, names: rx.names };
    };
    var none = { delimiter: '', prefix: '' };
    compile('protocol', none, upEncoders.protocol);
    compile('username', none, upEncoders.username);
    compile('password', none, upEncoders.password);
    compile('hostname', { delimiter: '.', prefix: '' }, processed.hostname[0] === '[' ? function (v) { return v.toLowerCase(); } : upEncoders.hostname);
    compile('port', none, function (v) { return upEncoders.port(v); });
    var special = upSpecial.some(function (s) { return comps.protocol.re.test(s); });
    compile('pathname', special ? { delimiter: '/', prefix: '/' } : none, special ? upEncoders.pathname : upEncoders.opaquePathname);
    compile('search', none, upEncoders.search);
    compile('hash', none, upEncoders.hash);
    upState.set(this, { comps: comps, hasGroups: hasGroups });
  }
  test(input, baseURL) { return !!upMatch(this, input, baseURL); }
  exec(input, baseURL) { return upMatch(this, input, baseURL); }
  get hasRegExpGroups() { return upState.get(this).hasGroups; }
}
UP_COMPONENTS.forEach(function (name) {
  Object.defineProperty(URLPattern.prototype, name, { get: function () { return upState.get(this).comps[name].pattern; }, enumerable: true, configurable: true });
});
// 1.3 match: the input as components (a URL that does not parse matches nothing), each against its expression
function upMatch(pattern, input, baseURL) {
  var st = upState.get(pattern);
  if (!st) throw new TypeError('Illegal invocation');
  var values, inputs = [input];
  if (typeof input === 'object' && input !== null && !(input instanceof URL)) {
    if (baseURL !== undefined) throw new TypeError("Failed to execute 'exec' on 'URLPattern': A base URL goes in the URLPatternInit.");
    try { values = upProcessInit(input, 'url'); } catch (e) { return null; }
  } else {
    if (baseURL !== undefined) inputs.push(String(baseURL));
    var url;
    try { url = baseURL !== undefined ? new URL(String(input), String(baseURL)) : new URL(String(input)); } catch (e) { return null; }
    values = { protocol: url.protocol.slice(0, -1), username: url.username, password: url.password, hostname: url.hostname, port: url.port,
               pathname: url.pathname, search: url.search.slice(1), hash: url.hash.slice(1) };
  }
  var found = {};
  for (var name of UP_COMPONENTS) {
    var c = st.comps[name], v = values[name] === undefined ? '' : values[name], m = c.re.exec(v);
    if (!m) return null;
    var groups = {};
    c.names.forEach(function (n, i) { groups[n] = m[i + 1]; });
    found[name] = { groups: groups, input: v };
  }
  // (a dictionary's members come in lexicographic order)
  return { hash: found.hash, hostname: found.hostname, inputs: inputs, password: found.password, pathname: found.pathname, port: found.port,
           protocol: found.protocol, search: found.search, username: found.username };
}
Object.defineProperty(URLPattern.prototype, Symbol.toStringTag, { value: 'URLPattern', configurable: true });
G.URLPattern = URLPattern;
)JS"
R"JS(
// ---- the visual viewport (CSSOM View, 7.1). With no pinch zoom it is the layout viewport, at no offset and scale 1:
// it gets a resize event after the window's (the resize steps) and never scrolls apart from the page
var vvKey = {};
class VisualViewport extends EventTarget {
  constructor(key) { if (key !== vvKey) throw new TypeError('Illegal constructor'); super(); }
  get offsetLeft() { return 0; }
  get offsetTop() { return 0; }
  get pageLeft() { return G.scrollX; }
  get pageTop() { return G.scrollY; }
  get width() { return document.documentElement ? document.documentElement.clientWidth : G.innerWidth; }
  get height() { return document.documentElement ? document.documentElement.clientHeight : G.innerHeight; }
  get scale() { return 1; }
}
['onresize', 'onscroll', 'onscrollend'].forEach(function (name) { eventHandler(VisualViewport.prototype, name); });
Object.defineProperty(VisualViewport.prototype, Symbol.toStringTag, { value: 'VisualViewport', configurable: true });
G.VisualViewport = VisualViewport;
var theVisualViewport = new VisualViewport(vvKey);
Object.defineProperty(G, 'visualViewport', {  // ([Replaceable]: an assignment puts a property of the window's own in its place)
  get: function () { return theVisualViewport; },
  set: function (v) { Object.defineProperty(G, 'visualViewport', { value: v, writable: true, enumerable: true, configurable: true }); },
  enumerable: true, configurable: true
});
)JS"
R"JS(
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
    var data = structuredCopy(message), origin = G.origin, self = this;
    for (var other of channelsByName.get(st.name) || []) {
      if (other === self) continue;
      (function (dest) {
        setTimeout(function () { if (!channelState.get(dest).closed) browserDispatch(dest, messageEvent({ data: structuredCopy(data), origin: origin })); }, 0);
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
var registerNative = G.__registerProperty; delete G.__registerProperty;
)JS"
R"JS(
// ---- the CSS Custom Highlight API (1): a Highlight is a set of ranges with a priority and a type; CSS.highlights,
// a map from names to them, is what ::highlight(name) styles. The browser reads the ranges each time it paints.
var highlightHook = G.__highlightHook, highlightsNative = G.__highlightsChanged, highlightKey = {}, highlightRegistry;
delete G.__highlightHook; delete G.__highlightsChanged;
function highlightsChanged() {
  var any = false;
  if (highlightRegistry) highlightRegistry._map.forEach(function (h) { any = any || h._set.size > 0; });
  highlightsNative(any);
}
class Highlight {
  constructor() {
    Object.defineProperty(this, '_set', { value: new Set() });
    this._priority = 0; this._type = 'highlight';
    for (var i = 0; i < arguments.length; i++) this.add(arguments[i]);
  }
  get priority() { return this._priority; }
  set priority(v) { this._priority = Number(v) | 0; highlightsChanged(); }
  get type() { return this._type; }
  set type(v) { v = String(v); if (v === 'highlight' || v === 'spelling-error' || v === 'grammar-error') this._type = v; }
  get size() { return this._set.size; }
  add(range) {
    if (!(range instanceof AbstractRange)) throw new TypeError("Failed to execute 'add' on 'Highlight': parameter 1 is not of type 'AbstractRange'.");
    this._set.add(range); highlightsChanged(); return this;
  }
  delete(range) { var gone = this._set.delete(range); if (gone) highlightsChanged(); return gone; }
  has(range) { return this._set.has(range); }
  clear() { this._set.clear(); highlightsChanged(); }
  forEach(callback, thisArg) { var self = this; this._set.forEach(function (r) { callback.call(thisArg, r, r, self); }); }
  values() { return this._set.values(); }
  keys() { return this._set.values(); }
  entries() { return this._set.entries(); }
}
Highlight.prototype[Symbol.iterator] = Highlight.prototype.values;
Object.defineProperty(Highlight.prototype, Symbol.toStringTag, { value: 'Highlight', configurable: true });
class HighlightRegistry {
  constructor(key) { if (key !== highlightKey) throw new TypeError('Illegal constructor'); Object.defineProperty(this, '_map', { value: new Map() }); }
  get size() { return this._map.size; }
  set(name, highlight) {
    if (!(highlight instanceof Highlight)) throw new TypeError("Failed to execute 'set' on 'HighlightRegistry': parameter 2 is not of type 'Highlight'.");
    this._map.set(String(name), highlight); highlightsChanged(); return this;
  }
  get(name) { return this._map.get(String(name)); }
  has(name) { return this._map.has(String(name)); }
  delete(name) { var gone = this._map.delete(String(name)); if (gone) highlightsChanged(); return gone; }
  clear() { this._map.clear(); highlightsChanged(); }
  forEach(callback, thisArg) { var self = this; this._map.forEach(function (h, name) { callback.call(thisArg, h, name, self); }); }
  // highlightsFromPoint() (5.3): the highlights with a range whose text's boxes hold the point (in the viewport), each
  // with those ranges, the one painted on top first (by priority, then the later registered)
  highlightsFromPoint(x, y) {
    if (arguments.length < 2) throw new TypeError("Failed to execute 'highlightsFromPoint' on 'HighlightRegistry': 2 arguments required, but only " + arguments.length + ' present.');
    x = Number(x); y = Number(y);
    var hits = [], order = 0;
    if (!(x >= 0 && y >= 0 && x <= innerWidth && y <= innerHeight)) return hits;
    this._map.forEach(function (h) {
      var ranges = [];
      h._set.forEach(function (r) {
        var live = r;
        if (!(r instanceof Range)) { live = new Range(); try { live.setStart(r.startContainer, r.startOffset); live.setEnd(r.endContainer, r.endOffset); } catch (e) { return; } }
        if (Array.from(live.getClientRects()).some(function (b) { return x >= b.left && x < b.right && y >= b.top && y < b.bottom; })) ranges.push(r);
      });
      if (ranges.length) hits.push({ highlight: h, ranges: ranges, order: order });
      order++;
    });
    hits.sort(function (a, b) { return b.highlight._priority - a.highlight._priority || b.order - a.order; });
    return hits.map(function (hit) { return { highlight: hit.highlight, ranges: hit.ranges }; });
  }
  keys() { return this._map.keys(); }
  values() { return this._map.values(); }
  entries() { return this._map.entries(); }
}
HighlightRegistry.prototype[Symbol.iterator] = HighlightRegistry.prototype.entries;
Object.defineProperty(HighlightRegistry.prototype, Symbol.toStringTag, { value: 'HighlightRegistry', configurable: true });
highlightRegistry = new HighlightRegistry(highlightKey);
G.Highlight = Highlight; G.HighlightRegistry = HighlightRegistry;
// document.fragmentDirective (URL Fragment Text Directives 3.6): an object with nothing to it yet
class FragmentDirective { constructor() { throw new TypeError('Illegal constructor'); } }
Object.defineProperty(FragmentDirective.prototype, Symbol.toStringTag, { value: 'FragmentDirective', configurable: true });
var fragmentDirectives = new WeakMap();
Object.defineProperty(Document.prototype, 'fragmentDirective', { configurable: true, enumerable: true, get: function () {
  if (!fragmentDirectives.has(this)) fragmentDirectives.set(this, Object.create(FragmentDirective.prototype));
  return fragmentDirectives.get(this);
} });
G.FragmentDirective = FragmentDirective;
highlightHook(function () {  // (each range: its name, its highlight's priority and its boundary points)
  var out = [];
  highlightRegistry._map.forEach(function (h, name) {
    h._set.forEach(function (r) { out.push(name, h._priority, r.startContainer, r.startOffset, r.endContainer, r.endOffset); });
  });
  return out;
});
G.CSS = {
  // CSS Properties and Values API 1, 3.1. The PropertyDefinition dictionary's members are read in order (inherits,
  // initialValue, name, syntax), name and inherits being required
  registerProperty: function (definition) {
    if (definition !== undefined && definition !== null && typeof definition !== 'object' && typeof definition !== 'function')
      throw new TypeError("Failed to execute 'registerProperty' on 'CSS': The provided value is not of type 'PropertyDefinition'.");
    var d = definition || {}, inherits = d.inherits, initialValue = d.initialValue, name = d.name, syntax = d.syntax;
    if (inherits === undefined) throw new TypeError("Failed to execute 'registerProperty' on 'CSS': Failed to read the 'inherits' property from 'PropertyDefinition': Required member is undefined.");
    inherits = !!inherits;
    initialValue = initialValue === undefined ? null : String(initialValue);
    if (name === undefined) throw new TypeError("Failed to execute 'registerProperty' on 'CSS': Failed to read the 'name' property from 'PropertyDefinition': Required member is undefined.");
    name = String(name);
    syntax = syntax === undefined ? '*' : String(syntax);
    var r = registerNative(name, syntax, inherits, initialValue);
    if (r === 1) throw new DOMException("Failed to execute 'registerProperty' on 'CSS': The name, syntax or initial value is not valid.", 'SyntaxError');
    if (r === 2) throw new DOMException("Failed to execute 'registerProperty' on 'CSS': The name provided has already been registered.", 'InvalidModificationError');
  },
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
G.CSS.highlights = highlightRegistry;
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
    for (var y of list) y.addEventListener('abort', function () { if (!s.aborted) { s.aborted = true; s.reason = this.reason; browserDispatch(s, new Event('abort')); } });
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
    try { browserDispatch(s, new TaskPriorityChangeEvent('prioritychange', { previousPriority: was })); } finally { s._changing = false; }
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
var docProto = Document.prototype;
function docGetter(name, get) { Object.defineProperty(docProto, name, { get: get, enumerable: true, configurable: true }); }
var nativeContentType = Object.getOwnPropertyDescriptor(docProto, 'contentType').get;
docGetter('contentType', function () {  // (DOM 4.5: an XML document's its type's; an XMLHttpRequest response's its final MIME type)
  var made = responseDocuments.get(this);
  return made ? made.type : xmlDocumentTypes.get(this) || nativeContentType.call(this);
});
[['URL', 'url'], ['documentURI', 'url'], ['characterSet', 'encoding'], ['charset', 'encoding'], ['inputEncoding', 'encoding']].forEach(function (pair) {
  var native = Object.getOwnPropertyDescriptor(docProto, pair[0]).get;
  docGetter(pair[0], function () { var made = responseDocuments.get(this); return made ? made[pair[1]] : native.call(this); });
});
// createCDATASection() and createProcessingInstruction() (DOM 4.5)
var specialNode = G.__specialNode;
delete G.__specialNode;
Document.prototype.createCDATASection = function createCDATASection(data) {
  data = String(data);
  if (!xmlDocumentTypes.has(this)) throw new DOMException("Failed to execute 'createCDATASection' on 'Document': This operation is not supported for HTML documents.", 'NotSupportedError');
  if (data.indexOf(']]>') >= 0) throw new DOMException("Failed to execute 'createCDATASection' on 'Document': String cannot contain ']]>' since that is the end delimiter of a CData section.", 'InvalidCharacterError');
  return this.adoptNode(specialNode(0, data, ''));
};
Document.prototype.createProcessingInstruction = function createProcessingInstruction(target, data) {
  target = String(target); data = String(data);
  if (!/^[A-Za-z_:\u00C0-\uFFFF][A-Za-z0-9_:.\-\u00B7\u00C0-\uFFFF]*$/.test(target)) throw new DOMException("Failed to execute 'createProcessingInstruction' on 'Document': The target provided ('" + target + "') is not a valid name.", 'InvalidCharacterError');
  if (data.indexOf('?>') >= 0) throw new DOMException("Failed to execute 'createProcessingInstruction' on 'Document': The data provided ('" + data + "') contains '?>'.", 'InvalidCharacterError');
  return this.adoptNode(specialNode(1, data, target));
};
Object.setPrototypeOf(XMLDocument.prototype, Document.prototype);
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
Object.defineProperty(G, 'origin', { get: function () { return documentOrigin; }, enumerable: true, configurable: true });
Object.defineProperty(G, 'frameElement', { get: function () { return null; }, enumerable: true, configurable: true });
Object.defineProperty(screen, 'availLeft', { value: 0, enumerable: true, configurable: true });
Object.defineProperty(screen, 'availTop', { value: 0, enumerable: true, configurable: true });
)JS"
R"JS(
// ---- XML (XML 1.0 fifth edition, Namespaces in XML 1.0): a well-formed document parsed into a document's tree. A
// well-formedness or namespace error throws an Error whose message says what and where (line and column). CDATA
// sections become text, and processing instructions (other than the XML declaration) are passed over: this DOM has
// no nodes of those types. The document type declaration's internal subset is read for internal general entities
// with literal values, which references in text and attribute values then expand; the rest of it is skipped.
var XML_NS = 'http://www.w3.org/XML/1998/namespace', XMLNS_NS = 'http://www.w3.org/2000/xmlns/';
var xmlNameStart = 'A-Z_a-z\\u00C0-\\u00D6\\u00D8-\\u00F6\\u00F8-\\u02FF\\u0370-\\u037D\\u037F-\\u1FFF\\u200C\\u200D\\u2070-\\u218F\\u2C00-\\u2FEF\\u3001-\\uD7FF\\uF900-\\uFDCF\\uFDF0-\\uFFFD\\u{10000}-\\u{EFFFF}';
var xmlNameRe = new RegExp('[:' + xmlNameStart + '][:' + xmlNameStart + '\\-.0-9\\u00B7\\u0300-\\u036F\\u203F\\u2040]*', 'uy');
function parseXML(source, doc) {
  var s = String(source).replace(/\r\n?/g, '\n'), i = 0, n = s.length, entities = Object.create(null);
  var bad = /[\0-\x08\x0B\x0C\x0E-\x1F￾￿]|[\uD800-\uDBFF](?![\uDC00-\uDFFF])|(?:[^\uD800-\uDBFF]|^)[\uDC00-\uDFFF]/.exec(s);
  function fail(what, at) {
    at = at === undefined ? i : at;
    var before = s.slice(0, at), line = before.split('\n').length, col = at - before.lastIndexOf('\n');
    throw new Error('error on line ' + line + ' at column ' + col + ': ' + what);
  }
  if (bad) fail('Char 0x' + bad[0].charCodeAt(bad[0].length - 1).toString(16).toUpperCase() + ' out of allowed range', bad.index);
  function ws() { var st = i; while (i < n && (s[i] === ' ' || s[i] === '\t' || s[i] === '\n')) i++; return i > st; }
  function at(t) { return s.startsWith(t, i); }
  function expect(t, what) { if (!at(t)) fail(what || "'" + t + "' expected"); i += t.length; }
  function name() {
    xmlNameRe.lastIndex = i;
    var m = xmlNameRe.exec(s);
    if (!m) fail('Name expected');
    i += m[0].length;
    return m[0];
  }
  function quoted() {
    var q = s[i];
    if (q !== '"' && q !== "'") fail('String expected');
    var end = s.indexOf(q, i + 1);
    if (end < 0) fail('Unterminated string');
    var v = s.slice(i + 1, end);
    i = end + 1;
    return v;
  }
  var predefined = { lt: '<', gt: '>', amp: '&', apos: "'", quot: '"' };
  function reference() {  // at '&': a character reference or an entity's replacement text
    var st = i++;
    if (s[i] === '#') {
      var hex = s[++i] === 'x';
      if (hex) i++;
      var from = i;
      while (i < n && (hex ? /[0-9a-fA-F]/ : /[0-9]/).test(s[i])) i++;
      if (i === from || s[i] !== ';') fail('CharRef: invalid character value', st);
      var cp = parseInt(s.slice(from, i), hex ? 16 : 10);
      i++;
      if (!(cp === 9 || cp === 10 || cp === 13 || (cp >= 0x20 && cp <= 0xD7FF) || (cp >= 0xE000 && cp <= 0xFFFD) || (cp >= 0x10000 && cp <= 0x10FFFF)))
        fail('xmlParseCharRef: invalid xmlChar value ' + cp, st);
      return String.fromCodePoint(cp);
    }
    var nm = name();
    if (s[i] !== ';') fail("EntityRef: expecting ';'");
    i++;
    if (nm in predefined) return predefined[nm];
    if (nm in entities) return entities[nm];
    fail("Entity '" + nm + "' not defined", st);
  }
  function attrValue() {  // (normalized: references expanded, white space characters made spaces; no '<')
    var raw = quoted(), out = '', k = 0, save = i, base = save - raw.length - 1;
    while (k < raw.length) {
      var c = raw[k];
      if (c === '<') fail("Unescaped '<' not allowed in attributes values", base + k);
      if (c === '&') { i = base + k; out += reference(); k = i - base; continue; }
      out += c === '\t' || c === '\n' ? ' ' : c;
      k++;
    }
    i = save;
    return out;
  }
  function doctype() {  // <!DOCTYPE name ExternalID? [internal subset]? >
    i += 9;
    if (!ws()) fail('Space required after DOCTYPE');
    var nm = name(), publicId = '', systemId = '';
    ws();
    if (at('PUBLIC')) { i += 6; ws(); publicId = quoted(); ws(); if (s[i] === '"' || s[i] === "'") systemId = quoted(); }
    else if (at('SYSTEM')) { i += 6; ws(); systemId = quoted(); }
    ws();
    if (s[i] === '[') {
      i++;
      while (i < n && s[i] !== ']') {
        if (ws()) continue;
        if (at('<!ENTITY')) {
          i += 8; ws();
          var parameter = s[i] === '%';
          if (parameter) { i++; ws(); }
          var en = name(); ws();
          if (s[i] === '"' || s[i] === "'") {
            var v = quoted();
            if (!parameter && !(en in entities)) entities[en] = v.replace(/&#x([0-9a-fA-F]+);|&#([0-9]+);/g, function (m, h, d) { return String.fromCodePoint(parseInt(h || d, h ? 16 : 10)); });
          }
          var close = s.indexOf('>', i);
          if (close < 0) fail('EntityDecl: entity ' + en + ' not terminated');
          i = close + 1;
        } else if (at('<!--')) comment(null);
        else if (at('<?')) pi(null);
        else if (at('<!')) {  // (another declaration: passed over, with its quoted strings)
          while (i < n && s[i] !== '>') { if (s[i] === '"' || s[i] === "'") quoted(); else i++; }
          i++;
        } else if (s[i] === '%') { i++; name(); expect(';'); }
        else fail('DOCTYPE improperly terminated');
      }
      expect(']');
      ws();
    }
    expect('>', 'DOCTYPE improperly terminated');
    doc.appendChild(createDocumentType(nm, publicId, systemId));
  }
  function comment(parent) {
    i += 4;
    var end = s.indexOf('--', i);
    if (end < 0) fail('Comment not terminated');
    if (s[end + 2] !== '>') fail("Double hyphen within comment", end);
    var data = s.slice(i, end);
    i = end + 3;
    if (parent) parent.appendChild(doc.createComment(data));
  }
  function pi(parent) {  // (a processing instruction node; those in the document type declaration are passed over)
    i += 2;
    var target = name();
    if (/^xml$/i.test(target)) fail('XML declaration allowed only at the start of the document');
    var end = s.indexOf('?>', i);
    if (end < 0) fail('PI ' + target + ' never end ...');
    if (end > i && !/[ \t\n]/.test(s[i])) fail('ParsePI: PI ' + target + ' space expected');
    var data = s.slice(i, end).replace(/^[ \t\r\n]+/, '');
    i = end + 2;
    if (parent) parent.appendChild(doc.createProcessingInstruction(target, data));
  }
  function element(parent, scope) {  // at '<' followed by a name
    var start = i++;
    var qname = name(), attrs = [], seen = Object.create(null);
    for (;;) {
      var spaced = ws();
      if (at('/>') || s[i] === '>') break;
      if (!spaced) fail('attributes construct error');
      var an = name();
      ws(); expect('=', "Specification mandates value for attribute " + an); ws();
      if (seen[an]) fail('Attribute ' + an + ' redefined');
      seen[an] = true;
      attrs.push([an, attrValue()]);
    }
    // the namespaces in scope: the parent's, with this element's declarations over them
    var mine = Object.create(scope);
    attrs.forEach(function (a) {
      if (a[0] === 'xmlns') mine[''] = a[1];
      else if (a[0].startsWith('xmlns:')) {
        var p = a[0].slice(6);
        if (a[1] === '') fail('xmlns:' + p + ': Empty XML namespace is not allowed', start);
        if ((p === 'xml') !== (a[1] === XML_NS) || p === 'xmlns' || a[1] === XMLNS_NS) fail('xmlns:' + p + ': reserved prefix or namespace', start);
        mine[p] = a[1];
      }
    });
    function resolve(q, isElement) {
      var colon = q.indexOf(':');
      if (colon < 0) return isElement ? (mine[''] || null) : null;
      if (colon === 0 || colon === q.length - 1 || q.indexOf(':', colon + 1) >= 0) fail('Failed to parse QName \'' + q + '\'', start);
      var p = q.slice(0, colon);
      if (!(p in mine) || mine[p] === undefined) fail('Namespace prefix ' + p + ' on ' + q.slice(colon + 1) + ' is not defined', start);
      return mine[p];
    }
    var el = doc.createElementNS(resolve(qname, true), qname), expanded = Object.create(null);
    attrs.forEach(function (a) {
      var ns = a[0] === 'xmlns' || a[0].startsWith('xmlns:') ? XMLNS_NS : resolve(a[0], false), local = a[0].slice(a[0].indexOf(':') + 1);
      var key = ns + '|' + local;
      if (expanded[key]) fail('Namespaced Attribute ' + local + ' in \'' + ns + '\' redefined', start);
      expanded[key] = true;
      el.setAttributeNS(ns, a[0], a[1]);
    });
    parent.appendChild(el);
    if (at('/>')) { i += 2; return; }
    i++;
    content(el, mine);
    expect('</', 'Premature end of data in tag ' + qname);
    var end = name();
    if (end !== qname) fail('Opening and ending tag mismatch: ' + qname + ' and ' + end);
    ws();
    expect('>');
  }
  function content(parent, scope) {
    var text = '';
    var flush = function () { if (text) { parent.appendChild(doc.createTextNode(text)); text = ''; } };
    while (i < n) {
      var c = s[i];
      if (c === '<') {
        if (at('</')) break;
        if (at('<!--')) { flush(); comment(parent); continue; }
        if (at('<![CDATA[')) {  // (a CDATA section node of its own)
          var end = s.indexOf(']]>', i + 9);
          if (end < 0) fail('CData section not finished');
          flush();
          parent.appendChild(doc.createCDATASection(s.slice(i + 9, end)));
          i = end + 3;
          continue;
        }
        if (at('<?')) { flush(); pi(parent); continue; }
        flush();
        element(parent, scope);
        continue;
      }
      if (c === '&') { text += reference(); continue; }
      if (c === ']' && at(']]>')) fail("Sequence ']]>' not allowed in content");
      var next = i + 1;
      while (next < n && s[next] !== '<' && s[next] !== '&' && s[next] !== ']') next++;
      text += s.slice(i, next);
      i = next;
    }
    flush();
  }
  // the prolog: the XML declaration (only first), comments, processing instructions, one document type declaration
  if (at('<?xml') && /[ \t\n?]/.test(s[i + 5] || '')) {
    var decl = s.indexOf('?>', i);
    if (decl < 0) fail('parsing XML declaration: \'?>\' expected');
    if (!/^<\?xml\s+version\s*=\s*(["'])1\.[0-9]+\1/.test(s.slice(0, decl))) fail('Malformed declaration expecting version');
    i = decl + 2;
  }
  var root = false, doctyped = false, scope = Object.create(null);
  scope.xml = XML_NS;
  for (;;) {
    ws();
    if (i >= n) break;
    if (at('<!--')) comment(doc);
    else if (at('<?')) pi(doc);
    else if (at('<!DOCTYPE')) {
      if (doctyped || root) fail('Extra content at the end of the document');
      doctyped = true;
      doctype();
    } else if (s[i] === '<' && !root) { root = true; element(doc, scope); }
    else fail(root ? 'Extra content at the end of the document' : 'Start tag expected, \'<\' not found');
  }
  if (!root) fail('Document is empty');
}
// The MIME type of a document made for one of the XML types, and its interface (DOM 4.5: XMLDocument)
var xmlDocumentTypes = new WeakMap();
function xmlDocument(doc, type) {
  xmlDocumentTypes.set(doc, type);
  markXmlDocument(doc);
  Object.setPrototypeOf(doc, XMLDocument.prototype);
  return doc;
}
)JS"
R"JS(
// DOMParser (HTML 8.5.1): a document of its own, its scripts not run. HTML is parsed as HTML, the XML types as XML
// into an XMLDocument, which for markup that is not well-formed holds a parsererror element in Mozilla's namespace
// and what went wrong (other browsers put theirs elsewhere in what they did parse)
class DOMParser {
  parseFromString(string, type) {
    if (arguments.length < 2) throw new TypeError("Failed to execute 'parseFromString' on 'DOMParser': 2 arguments required, but only " + arguments.length + ' present.');
    type = String(type);
    if (['text/html', 'text/xml', 'application/xml', 'application/xhtml+xml', 'image/svg+xml'].indexOf(type) < 0)
      throw new TypeError("Failed to execute 'parseFromString' on 'DOMParser': The provided value '" + type + "' is not a valid enum value of type DOMParserSupportedType.");
    if (type === 'text/html') return newDocument(0, String(string));
    var d = xmlDocument(newDocument(2), type);
    try {
      parseXML(string, d);
    } catch (e) {
      while (d.firstChild) d.removeChild(d.firstChild);
      var root = d.createElementNS('http://www.mozilla.org/newlayout/xml/parsererror.xml', 'parsererror');
      root.textContent = e.message;
      d.appendChild(root);
    }
    return d;
  }
}
class XMLSerializer {
  serializeToString(n) {
    if (!(n instanceof Node)) throw new TypeError("Failed to execute 'serializeToString' on 'XMLSerializer': parameter 1 is not of type 'Node'.");
    return xmlSerialize(n);
  }
}
)JS"
R"JS(
// The XML serialization of a node (DOM Parsing 3.2, its well-formedness not required): elements with the prefixes
// and namespace declarations their namespaces need (a namespace prefix map, prefixes ns1, ns2... made where none is
// declared), an element with no children closed in its start tag ("<br />" for an HTML void element), text with &,
// < and > escaped, attribute values with &, ", < and > too
function xmlSerialize(root) {
  var XHTML = 'http://www.w3.org/1999/xhtml', voids = /^(area|base|basefont|bgsound|br|col|embed|frame|hr|img|input|keygen|link|menuitem|meta|param|source|track|wbr)$/;
  var index = { n: 1 };
  var escText = function (v) { return v.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;'); };
  var escAttr = function (v) { return v.replace(/&/g, '&amp;').replace(/"/g, '&quot;').replace(/</g, '&lt;').replace(/>/g, '&gt;'); };
  var copyMap = function (m) { var c = new Map(); m.forEach(function (v, k) { c.set(k, v.slice()); }); return c; };
  var add = function (m, ns, p) { var l = m.get(ns); if (l) l.push(p); else m.set(ns, [p]); };
  var preferred = function (m, ns, p) {
    var l = m.get(ns);
    if (!l) return null;
    return l.indexOf(p) >= 0 ? p : l[l.length - 1];
  };
  function node(n, ns, map) {
    switch (n.nodeType) {
      case 1: return element(n, ns, map);
      case 3: return escText(n.data);
      case 4: return '<![CDATA[' + n.data + ']]>';
      case 7: return '<?' + n.target + ' ' + n.data + '?>';
      case 8: return '<!--' + n.data + '-->';
      case 9: case 11: { var out = ''; for (var k = n.firstChild; k; k = k.nextSibling) out += node(k, ns, map); return out; }
      case 10: return '<!DOCTYPE ' + n.name + (n.publicId ? ' PUBLIC "' + n.publicId + '"' : n.systemId ? ' SYSTEM' : '') + (n.systemId ? ' "' + n.systemId + '"' : '') + '>';
    }
    return '';
  }
  function element(el, inherited, map) {
    map = copyMap(map);
    var local = Object.create(null), localDefault = null, ignoreDefault = false, attrs = Array.from(el.attributes);
    attrs.forEach(function (a) {  // (the namespaces it declares itself)
      if (a.namespaceURI !== XMLNS_NS) return;
      if (a.prefix === null) { localDefault = a.value; return; }
      var def = a.value === '' ? null : a.value;
      if (def === XML_NS) return;
      var l = map.get(def);
      if (l && l.indexOf(a.localName) >= 0) return;
      add(map, def, a.localName);
      local[a.localName] = a.value;
    });
    var ns = el.namespaceURI, name = el.localName, qname, out = '<';
    if (inherited === ns) {
      if (localDefault !== null) ignoreDefault = true;
      qname = ns === XML_NS ? 'xml:' + name : name;
      out += qname;
    } else {
      var prefix = el.prefix, candidate = preferred(map, ns, prefix);
      if (candidate !== null) {
        qname = candidate + ':' + name;
        if (localDefault !== null && localDefault !== XML_NS) inherited = localDefault === '' ? null : localDefault;
        out += qname;
      } else if (prefix !== null) {
        if (prefix in local) prefix = 'ns' + index.n++;
        add(map, ns, prefix);
        qname = prefix + ':' + name;
        out += qname + ' xmlns:' + prefix + '="' + escAttr(ns || '') + '"';
        if (localDefault !== null) inherited = localDefault === '' ? null : localDefault;
      } else if (localDefault === null || localDefault !== ns) {
        ignoreDefault = true;
        qname = name;
        inherited = ns;
        out += qname + ' xmlns="' + escAttr(ns || '') + '"';
      } else {
        qname = name;
        inherited = ns;
        out += qname;
      }
    }
    attrs.forEach(function (a) {
      var candidate = null;
      if (ignoreDefault && a.namespaceURI === XMLNS_NS && a.prefix === null) return;
      if (a.namespaceURI !== null) {
        candidate = preferred(map, a.namespaceURI, a.prefix);
        if (a.namespaceURI === XMLNS_NS) {
          if (a.value === XML_NS || (a.prefix === null && ignoreDefault) || (a.prefix !== null && local[a.localName] !== a.value)) return;
          if (a.prefix === 'xmlns') candidate = 'xmlns';  // (a default namespace's declaration stays xmlns="...")
        } else if (candidate === null) {
          // (its own prefix where that names no other namespace here, as other browsers keep it; else one made)
          var taken = a.prefix === null || a.prefix in local;
          map.forEach(function (l) { taken = taken || l.indexOf(a.prefix) >= 0; });
          candidate = taken ? 'ns' + index.n++ : a.prefix;
          add(map, a.namespaceURI, candidate);
          out += ' xmlns:' + candidate + '="' + escAttr(a.namespaceURI) + '"';
        }
      }
      out += ' ' + (candidate !== null ? candidate + ':' : '') + a.localName + '="' + escAttr(a.value) + '"';
    });
    var kids = ns === XHTML && name === 'template' && el.content ? el.content : el;
    if (!kids.firstChild && (ns !== XHTML || voids.test(name))) return out + (ns === XHTML ? ' />' : '/>');
    out += '>';
    for (var k = kids.firstChild; k; k = k.nextSibling) out += node(k, inherited, map);
    return out + '</' + qname + '>';
  }
  var start = new Map();
  start.set(XML_NS, ['xml']);
  return node(root, null, start);
}
// innerHTML and outerHTML of what is in an XML document read as XML (HTML 8.5.2: its fragment serializing algorithm);
// set there they parse XML (the XML fragment parsing algorithm: the markup inside a start tag that declares the
// namespaces in scope of the context element; not well-formed, a SyntaxError)
function xmlNodes(el, markup, what) {
  var decls = Object.create(null), def;
  for (var e = el; e && e.nodeType === 1; e = e.parentNode) {
    for (var a of Array.from(e.attributes)) {
      if (a.namespaceURI !== XMLNS_NS) continue;
      if (a.prefix === null) { if (def === undefined) def = a.value; }
      else if (!(a.localName in decls)) decls[a.localName] = a.value;
    }
    if (e.prefix === null) { if (def === undefined) def = e.namespaceURI || ''; }
    else if (!(e.prefix in decls)) decls[e.prefix] = e.namespaceURI;
  }
  var start = '<w' + (def ? ' xmlns="' + def.replace(/&/g, '&amp;').replace(/"/g, '&quot;').replace(/</g, '&lt;') + '"' : '');
  for (var p in decls) if (p !== 'xml') start += ' xmlns:' + p + '="' + String(decls[p]).replace(/&/g, '&amp;').replace(/"/g, '&quot;').replace(/</g, '&lt;') + '"';
  var holder = newDocument(2);
  try { parseXML(start + '>' + markup + '</w>', holder); } catch (x) {
    throw new DOMException("Failed to set the '" + what + "' property on 'Element': The provided markup is invalid XML, and therefore cannot be inserted into an XML document.", 'SyntaxError');
  }
  return Array.from(holder.documentElement.childNodes).map(function (k) { return el.ownerDocument.adoptNode(k); });
}
function xmlFragment(el, markup) {
  var nodes = xmlNodes(el, markup, 'innerHTML');
  while (el.firstChild) el.removeChild(el.firstChild);
  nodes.forEach(function (k) { el.appendChild(k); });
}
// outerHTML set (HTML 8.5, the outerHTML setter): parsed in its parent's context (a body for a fragment), in its
// place; nothing without a parent; under the document, NoModificationAllowedError
function xmlOuter(el, markup) {
  var parent = el.parentNode;
  if (!parent) return;
  if (parent.nodeType === 9) throw new DOMException("Failed to set the 'outerHTML' property on 'Element': This element's parent is of type '#document', which is not an element node.", 'NoModificationAllowedError');
  var context = parent.nodeType === 11 ? el.ownerDocument.createElementNS('http://www.w3.org/1999/xhtml', 'body') : parent;
  var frag = el.ownerDocument.createDocumentFragment();
  xmlNodes(context, markup, 'outerHTML').forEach(function (k) { frag.appendChild(k); });
  parent.replaceChild(frag, el);
}
['innerHTML', 'outerHTML'].forEach(function (name) {
  var was = Object.getOwnPropertyDescriptor(Element.prototype, name);
  if (!was || !was.get) return;
  Object.defineProperty(Element.prototype, name, {
    get: function () {
      if (!xmlDocumentTypes.has(this.ownerDocument)) return was.get.call(this);
      if (name === 'outerHTML') return xmlSerialize(this);
      var out = '';
      for (var k = this.firstChild; k; k = k.nextSibling) out += xmlSerialize(k);
      return out;
    },
    set: function (v) {
      if (!xmlDocumentTypes.has(this.ownerDocument)) return was.set.call(this, v);
      (name === 'innerHTML' ? xmlFragment : xmlOuter)(this, v === null ? '' : String(v));
    },
    enumerable: was.enumerable, configurable: true
  });
});

)JS"
R"JS(
// ---- module scripts: how specifiers become URLs (import maps), how module text is fetched, and the order in
// which a page's deferred scripts and modules run
var modules = G.__modules, reportError = G.__reportError, printError = G.__printError;
delete G.__modules; delete G.__reportError; delete G.__printError;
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
  return fetchAs(3, url, { credentials: 'same-origin' }).then(function (r) {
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
function signal(el, type) { if (el) { try { browserDispatch(el, new Event(type)); } catch (e) { reportError(e); } } }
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
var ceObserved = G.__ceObserved;  // ceObserved(name, attributes): the engine notes changes of only these
delete G.__ceHook; delete G.__ceState; delete G.__isConstructor; delete G.__ceObserved;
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
  if (def.formAssociated) internalsNative(el, 0, true);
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
  if (def.formAssociated) {  // (step 11: its form owner, then its disabled state, as an upgrade finds them)
    var owner = formOwnerOf(el);
    if (owner) react(7, el, '', null, null, owner);
    if (el.matches(':disabled')) react(6, el, '', null, 'true');
  }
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
    if (def.formAssociated) internalsNative(el, 0, true);
    return el;
  }
  el = def.stack[def.stack.length - 1];
  if (el === CONSTRUCTED) throw new TypeError("The constructor of <" + def.name + "> made its element twice");
  setPrototypeOf(el, proto);
  def.stack[def.stack.length - 1] = CONSTRUCTED;
  return el;
}
// One reaction (4.13.6). kind: 0 connected, 1 disconnected, 2 attribute changed, 3 an element that may be waiting
// for its definition, 4 the HTMLElement constructor (el is then new.target); for a form-associated element 5 its form
// was reset, 6 its disabled state changed (newValue), 7 its form owner changed (form)
function react(kind, el, name, oldValue, newValue, form) {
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
    else if (kind === 5) { if (def.formResetCallback) reflectApply(def.formResetCallback, el, []); }
    else if (kind === 6) { if (def.formDisabledCallback) reflectApply(def.formDisabledCallback, el, [newValue === 'true']); }
    else if (kind === 7) { if (def.formAssociatedCallback) reflectApply(def.formAssociatedCallback, el, [form || null]); }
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
)JS"
R"JS(
// ---- style sheets (CSSOM 6): those of <style> and <link rel=stylesheet>, and those scripts make (new
// CSSStyleSheet(), adoptedStyleSheets), as lists of rules that scripts read and change. The text of a changed sheet
// goes to the engine, which styles the page with it. Values are kept as written rather than in the canonical forms
// of CSSOM 6.7.2, and shorthands are not expanded into their longhands.
var adopt = G.__adopt, sheetSet = G.__sheetSet, sheetSource = G.__sheetSource, sheetsDirty = G.__sheetsDirty;
G.__sheetHook(function () { flushSheets(); });
delete G.__adopt; delete G.__sheetSet; delete G.__sheetSource; delete G.__sheetsDirty; delete G.__sheetHook;

// CSS text, split as CSS Syntax 3 consumes it (roughly): comments, strings and nested blocks are kept whole
function cssSkipComment(t, i) { var e = t.indexOf('*/', i + 2); return e < 0 ? t.length : e + 2; }
function cssSkipString(t, i) {  // from the quote at i to just past its closing quote
  var q = t[i++];
  while (i < t.length && t[i] !== q && t[i] !== '\n') i += t[i] === '\\' ? 2 : 1;
  return i + 1;
}
function cssStripComments(t) {
  if (t.indexOf('/*') < 0) return t;
  var out = '', i = 0;
  while (i < t.length) {
    var c = t[i];
    if (c === '/' && t[i + 1] === '*') { i = cssSkipComment(t, i); continue; }
    if (c === '"' || c === "'") { var e = cssSkipString(t, i); out += t.slice(i, e); i = e; continue; }
    out += c; i++;
  }
  return out;
}
function cssBlockEnd(t, i) {  // the closing brace of the block that opens at i
  for (var depth = 0; i < t.length; i++) {
    var c = t[i];
    if (c === '/' && t[i + 1] === '*') i = cssSkipComment(t, i) - 1;
    else if (c === '"' || c === "'") i = cssSkipString(t, i) - 1;
    else if (c === '\\') i++;
    else if (c === '{') depth++;
    else if (c === '}' && --depth === 0) return i;
  }
  return t.length;
}
// A list of rules (CSS Syntax 3, 5.4.1): each one's prelude and block, the block null for a statement at-rule
function cssSplitRules(t) {
  var out = [], i = 0, n = t.length;
  while (i < n) {
    var c = t[i];
    if (c === ' ' || c === '\n' || c === '\t' || c === '\r' || c === '\f') { i++; continue; }
    if (c === '/' && t[i + 1] === '*') { i = cssSkipComment(t, i); continue; }
    if (t.startsWith('<!--', i)) { i += 4; continue; }
    if (t.startsWith('-->', i)) { i += 3; continue; }
    var start = i, paren = 0, ended = false;
    for (; i < n; i++) {
      c = t[i];
      if (c === '/' && t[i + 1] === '*') { i = cssSkipComment(t, i) - 1; continue; }
      if (c === '"' || c === "'") { i = cssSkipString(t, i) - 1; continue; }
      if (c === '\\') { i++; continue; }
      if (c === '(' || c === '[') paren++;
      else if ((c === ')' || c === ']') && paren > 0) paren--;
      else if (c === '{') {
        var end = cssBlockEnd(t, i);
        out.push([cssStripComments(t.slice(start, i)).trim(), t.slice(i + 1, end)]);
        i = end + 1; ended = true; break;
      } else if (c === ';' && !paren && t[start] === '@') {
        out.push([cssStripComments(t.slice(start, i)).trim(), null]);
        i++; ended = true; break;
      } else if (c === '}') { i++; ended = true; break; }  // a stray closing brace ends what came before it
    }
    if (!ended && t[start] === '@') out.push([cssStripComments(t.slice(start)).trim(), null]);
  }
  return out;
}
// A block's declarations and the rules nested in it (CSS Syntax 3, 5.4.4)
function cssSplitBlock(t) {
  var decls = [], nested = [], start = 0, paren = 0, n = t.length;
  function take(end) {
    var d = cssStripComments(t.slice(start, end)).trim(), colon = d.indexOf(':');
    start = end + 1;
    if (colon <= 0) return;
    var name = d.slice(0, colon).trim(), value = d.slice(colon + 1).trim(), important = /!\s*important\s*$/i.exec(value);
    if (important) value = value.slice(0, important.index).trim();
    decls.push([name.startsWith('--') ? name : name.toLowerCase(), value, !!important]);
  }
  for (var i = 0; i < n; i++) {
    var c = t[i];
    if (c === '/' && t[i + 1] === '*') i = cssSkipComment(t, i) - 1;
    else if (c === '"' || c === "'") i = cssSkipString(t, i) - 1;
    else if (c === '\\') i++;
    else if (c === '(' || c === '[') paren++;
    else if ((c === ')' || c === ']') && paren > 0) paren--;
    else if (c === ';' && !paren) take(i);
    else if (c === '{') {
      var end = cssBlockEnd(t, i);
      nested.push(cssStripComments(t.slice(start, end + 1)).trim());
      i = end; start = end + 1;
    }
  }
  take(n);
  return { decls: decls, nested: nested };
}
function cssCamelToProperty(k) { return k === 'cssFloat' ? 'float' : k.replace(/^webkit/, '-webkit').replace(/[A-Z]/g, function (m) { return '-' + m.toLowerCase(); }); }

// The declarations of a rule (CSSOM 6.6): its style, read back serialized (6.7.2); a change marks the sheet changed
// (read as the block CSSOM keeps, 6.7: a shorthand's longhands, a shorthand from them, as element.style is)
var cssBlock = G.__cssBlock;
delete G.__cssBlock;
class RuleStyleDeclaration {
  constructor(decls, owner) { Object.defineProperty(this, '_d', { value: decls, writable: true }); Object.defineProperty(this, '_owner', { value: owner }); }
  _text() { return this._d.map(function (d) { return d[0] + ': ' + d[1] + (d[2] ? ' !important' : '') + ';'; }).join(' '); }
  get length() { return cssBlock(3, this._text()).length; }
  item(i) { var names = cssBlock(3, this._text()); return names[i] === undefined ? '' : names[i]; }
  getPropertyValue(name) { name = String(name); return cssBlock(0, this._text(), name.startsWith('--') ? name : name.toLowerCase()); }
  getPropertyPriority(name) { name = String(name); return cssBlock(1, this._text(), name.startsWith('--') ? name : name.toLowerCase()) ? 'important' : ''; }
  setProperty(name, value, priority) {
    name = String(name);
    if (!name.startsWith('--')) name = name.toLowerCase();
    value = value == null ? '' : String(value).trim();
    if (value === '') return this.removeProperty(name);
    if (!cssBlock(4, value, name)) return;  // (an unknown property, or a value it does not take: CSSOM 6.7.3)
    var d = this._find(name), important = String(priority || '').toLowerCase() === 'important';
    if (d) { d[1] = value; d[2] = important; } else this._d.push([name, value, important]);
    this._owner._changed();
  }
  removeProperty(name) {
    var d = this._find(name);
    if (!d) return '';
    this._d.splice(this._d.indexOf(d), 1);
    this._owner._changed();
    return d[1];
  }
  get cssText() { return cssBlock(2, this._text()); }
  set cssText(v) { this._d = cssSplitBlock(String(v)).decls; this._owner._changed(); }
  get parentRule() { return this._owner instanceof CSSRule ? this._owner : null; }
  _find(name) { name = String(name); if (!name.startsWith('--')) name = name.toLowerCase(); for (var d of this._d) if (d[0] === name) return d; return null; }
}
Object.setPrototypeOf(RuleStyleDeclaration.prototype, CSSStyleDeclaration.prototype);  // (a CSSStyleDeclaration, as element.style is)
function cssStyleFor(decls, owner) {  // with camelCase properties as well, as element.style has
  return new Proxy(new RuleStyleDeclaration(decls, owner), {
    get: function (t, k) {
      if (typeof k !== 'string' || k in t) { var v = t[k]; return typeof v === 'function' ? v.bind(t) : v; }
      if (/^\d+$/.test(k)) return t.item(+k);
      var name = cssCamelToProperty(k);
      return cssBlock(5, '', name) ? t.getPropertyValue(name) : undefined;  // (only the CSS properties are a style's)
    },
    set: function (t, k, v) {
      if (typeof k !== 'string' || k in t || !cssBlock(5, '', cssCamelToProperty(k))) { t[k] = v; return true; }
      t.setProperty(cssCamelToProperty(k), v);
      return true;
    },
    has: function (t, k) { return k in t || (typeof k === 'string' && cssBlock(5, '', cssCamelToProperty(k))); }
  });
}

)JS"
R"JS(
class CSSRule {
  constructor() { throw new TypeError('Illegal constructor'); }
  get type() { return 0; }  // (the rules that came after CSSOM's numbered ones have no number: CSSOM 6.4.1)
  get cssText() { return this._text; }
  set cssText(v) {}
  _changed() { this._text = undefined; if (this.parentRule) this.parentRule._changed(); else if (this.parentStyleSheet) this.parentStyleSheet._changed(); }
}
[['STYLE_RULE', 1], ['CHARSET_RULE', 2], ['IMPORT_RULE', 3], ['MEDIA_RULE', 4], ['FONT_FACE_RULE', 5], ['PAGE_RULE', 6], ['KEYFRAMES_RULE', 7],
 ['KEYFRAME_RULE', 8], ['MARGIN_RULE', 9], ['NAMESPACE_RULE', 10], ['COUNTER_STYLE_RULE', 11], ['SUPPORTS_RULE', 12], ['FONT_FEATURE_VALUES_RULE', 14]].forEach(function (c) {
  Object.defineProperty(CSSRule, c[0], { value: c[1], enumerable: true });
  Object.defineProperty(CSSRule.prototype, c[0], { value: c[1], enumerable: true });
});
function cssMakeRule(cls, sheet, parent, props) {
  var r = Object.create(cls.prototype);
  Object.defineProperty(r, '_text', { value: undefined, writable: true });
  r.parentStyleSheet = sheet; r.parentRule = parent;
  return Object.assign(r, props);
}
class CSSStyleRule extends CSSRule {
  get type() { return 1; }
  get selectorText() { return this._selector; }
  set selectorText(v) { v = String(v).trim(); if (v) { this._selector = v; this._changed(); } }
  get style() { return this._style; }
  set style(v) { this._style.cssText = v; }
  get cssRules() { return this._nested; }
  get cssText() {
    if (this._text === undefined) {
      var body = this._style.cssText;
      for (var r of this._nested) body += (body ? ' ' : '') + r.cssText;
      this._text = this._selector + ' { ' + body + (body ? ' ' : '') + '}';
    }
    return this._text;
  }
}
class CSSGroupingRule extends CSSRule {
  get cssRules() { return this._rules; }
  insertRule(rule, index) { return cssInsert(this._rules, rule, index, this.parentStyleSheet, this); }
  deleteRule(index) { cssDelete(this._rules, index); this._changed(); }
  get cssText() {
    if (this._text === undefined) this._text = this._prelude + ' {' + this._rules.map(function (r) { return '\n  ' + r.cssText; }).join('') + '\n}';
    return this._text;
  }
}
class CSSConditionRule extends CSSGroupingRule { get conditionText() { return this._condition; } }
class CSSMediaRule extends CSSConditionRule { get type() { return 4; } get media() { return this._media; } }
class CSSSupportsRule extends CSSConditionRule { get type() { return 12; } }
class CSSContainerRule extends CSSConditionRule {}
class CSSLayerBlockRule extends CSSGroupingRule { get name() { return this._name; } }
class CSSLayerStatementRule extends CSSRule { get nameList() { return this._names; } }
class CSSImportRule extends CSSRule { get type() { return 3; } get href() { return this._href; } get media() { return this._media; } get layerName() { return this._layer; } get styleSheet() { return null; } }
class CSSNamespaceRule extends CSSRule { get type() { return 10; } get namespaceURI() { return this._uri; } get prefix() { return this._prefix; } }
class CSSFontFaceRule extends CSSRule { get type() { return 5; } get style() { return this._style; } }
class CSSPageRule extends CSSRule { get type() { return 6; } get style() { return this._style; } get selectorText() { return this._selector; } }
// a keyframe selector as CSSOM gives it (CSS Animations 1, 6.1): percentages, from 0% and to 100%, joined by ", "
function keyframeKey(text) {
  return String(text).split(',').map(function (k) {
    k = k.trim().toLowerCase();
    return k === 'from' ? '0%' : k === 'to' ? '100%' : /%$/.test(k) && !isNaN(parseFloat(k)) ? parseFloat(k) + '%' : k;
  }).join(', ');
}
class CSSKeyframeRule extends CSSRule {
  get type() { return 8; }
  get keyText() { return keyframeKey(this._key); }
  set keyText(v) { this._key = String(v).trim(); this._changed(); }
  get style() { return this._style; }
  get cssText() { if (this._text === undefined) { var b = this._style.cssText; this._text = this.keyText + ' { ' + b + (b ? ' ' : '') + '}'; } return this._text; }
}
class CSSKeyframesRule extends CSSRule {
  get type() { return 7; }
  get name() { return this._name; }
  set name(v) { this._name = String(v); this._changed(); }
  get cssRules() { return this._rules; }
  get length() { return this._rules.length; }
  appendRule(text) { var r = cssKeyframe(String(text), this); if (r) { this._rules.push(r); this._changed(); } }
  deleteRule(key) { var r = this.findRule(key); if (r) { this._rules.splice(this._rules.indexOf(r), 1); this._changed(); } }
  findRule(key) { key = keyframeKey(key); for (var i = this._rules.length - 1; i >= 0; i--) if (this._rules[i].keyText === key) return this._rules[i]; return null; }
  get cssText() {
    if (this._text === undefined) this._text = '@keyframes ' + this._name + ' {' + this._rules.map(function (r) { return '\n  ' + r.cssText; }).join('') + '\n}';
    return this._text;
  }
}
class CSSOtherRule extends CSSRule {}  // an at-rule kept as written
// @property (CSS Properties and Values API 1, 5.1): its descriptors, the initial value as written
class CSSPropertyRule extends CSSRule {
  get name() { return this._name; }
  get syntax() { return this._syntax; }
  get inherits() { return this._inherits; }
  get initialValue() { return this._initial; }
}
var propertyRule = G.__propertyRule; delete G.__propertyRule;
// A CSS string (CSSOM 2.1, serialize a string): in double quotes, with " and \ escaped and control characters as
// hex escapes
function cssSerializeString(s) {
  return '"' + s.replace(/[\x00-\x1f\x7f"\\]/g, function (c) {
    var n = c.charCodeAt(0);
    return n === 0 ? '\ufffd' : n < 0x20 || n === 0x7f ? '\\' + n.toString(16) + ' ' : '\\' + c;
  }) + '"';
}
function cssKeyframe(text, parent) {
  var parts = cssSplitRules(text)[0];
  if (!parts || parts[1] === null) return null;
  var r = cssMakeRule(CSSKeyframeRule, parent.parentStyleSheet, parent, { _key: parts[0] });
  r._style = cssStyleFor(cssSplitBlock(parts[1]).decls, r);
  return r;
}
function cssMediaList(text, owner) {  // MediaList (CSSOM 4.1)
  var list = [];
  function set(t) { list.length = 0; String(t).split(',').forEach(function (q) { q = q.trim(); if (q) list.push(q); }); }
  set(text || '');
  return Object.defineProperties({}, {
    mediaText: { get: function () { return list.join(', '); }, set: function (t) { set(t); if (owner) owner._changed(); }, enumerable: true },
    length: { get: function () { return list.length; }, enumerable: true },
    item: { value: function (i) { return list[i] === undefined ? null : list[i]; } },
    appendMedium: { value: function (m) { if (list.indexOf(m) < 0) { list.push(String(m)); if (owner) owner._changed(); } } },
    deleteMedium: { value: function (m) { var i = list.indexOf(m); if (i >= 0) { list.splice(i, 1); if (owner) owner._changed(); } } },
    toString: { value: function () { return list.join(', '); } }
  });
}
// One rule from its prelude and block (null for a statement), or null when it is not one this keeps
function cssRuleFrom(prelude, block, sheet, parent) {
  if (!prelude) return null;
  if (prelude[0] !== '@') {
    if (block === null) return null;
    var r = cssMakeRule(CSSStyleRule, sheet, parent, { _selector: prelude });
    var split = cssSplitBlock(block);
    r._style = cssStyleFor(split.decls, r);
    r._nested = [];
    split.nested.forEach(function (text) { var p = cssSplitRules(text)[0]; var k = p && cssRuleFrom(p[0], p[1], sheet, r); if (k) r._nested.push(k); });
    return r;
  }
  var m = /^@([-\w]+)\s*/.exec(prelude), name = m ? m[1].toLowerCase() : '', rest = prelude.slice(m ? m[0].length : 1).trim();
  function grouping(cls, props) {
    var g = cssMakeRule(cls, sheet, parent, Object.assign({ _prelude: prelude, _rules: [] }, props));
    cssSplitRules(block).forEach(function (p) { var k = cssRuleFrom(p[0], p[1], sheet, g); if (k) g._rules.push(k); });
    return g;
  }
  if (block !== null && name === 'media') {
    var g = grouping(CSSMediaRule, { _condition: rest });
    g._media = cssMediaList(rest, g);
    return g;
  }
  if (block !== null && name === 'supports') return grouping(CSSSupportsRule, { _condition: rest });
  if (block !== null && name === 'container') return grouping(CSSContainerRule, { _condition: rest });
  if (block !== null && name === 'layer') return grouping(CSSLayerBlockRule, { _name: rest });
  if (block !== null && (name === 'keyframes' || name === '-webkit-keyframes')) {
    var kf = cssMakeRule(CSSKeyframesRule, sheet, parent, { _name: rest.replace(/^["']|["']$/g, ''), _rules: [] });
    cssSplitRules(block).forEach(function (p) {
      if (p[1] === null) return;
      var k = cssMakeRule(CSSKeyframeRule, sheet, kf, { _key: p[0] });
      k._style = cssStyleFor(cssSplitBlock(p[1]).decls, k);
      kf._rules.push(k);
    });
    if (name !== 'keyframes') kf._text = prelude + ' {' + kf._rules.map(function (r) { return '\n  ' + r.cssText; }).join('') + '\n}';
    return kf;
  }
  if (block !== null && (name === 'font-face' || name === 'page')) {
    var f = cssMakeRule(name === 'page' ? CSSPageRule : CSSFontFaceRule, sheet, parent, { _selector: rest });
    f._style = cssStyleFor(cssSplitBlock(block).decls, f);
    f._text = undefined;
    Object.defineProperty(f, 'cssText', { get: function () { var b = f._style.cssText; return prelude + ' { ' + b + (b ? ' ' : '') + '}'; } });
    return f;
  }
  if (block === null && name === 'import') {
    var im = /^(?:url\(\s*(["']?)(.*?)\1\s*\)|(["'])(.*?)\3)\s*(.*)$/i.exec(rest);
    if (!im) return null;
    var after = im[5], layer = null, lm = /^layer(?:\(([^)]*)\))?\s*/i.exec(after);
    if (lm) { layer = (lm[1] || '').trim(); after = after.slice(lm[0].length); }
    var ir = cssMakeRule(CSSImportRule, sheet, parent, { _href: im[2] !== undefined ? im[2] : im[4], _layer: layer });
    ir._media = cssMediaList(after.replace(/^supports\([^)]*\)\s*/i, ''), null);
    ir._text = prelude + ';';
    return ir;
  }
  if (block === null && name === 'namespace') {
    var nm = /^(?:([-\w]+)\s+)?(?:url\(\s*(["']?)(.*?)\2\s*\)|(["'])(.*?)\4)$/i.exec(rest);
    var ns = cssMakeRule(CSSNamespaceRule, sheet, parent, { _prefix: nm && nm[1] || '', _uri: nm ? (nm[3] !== undefined ? nm[3] : nm[5]) : '' });
    ns._text = prelude + ';';
    return ns;
  }
  if (block === null && name === 'layer') {
    var ls = cssMakeRule(CSSLayerStatementRule, sheet, parent, { _names: rest.split(',').map(function (s) { return s.trim(); }).filter(Boolean) });
    ls._text = prelude + ';';
    return ls;
  }
  if (block !== null && name === 'property') {  // (an invalid one is not in the CSSOM)
    var d = propertyRule(rest, block);
    if (!d) return null;
    var pr = cssMakeRule(CSSPropertyRule, sheet, parent, { _name: d[0], _syntax: d[1], _inherits: d[2], _initial: d[3] });
    pr._text = '@property ' + d[0] + ' { syntax: ' + cssSerializeString(d[1]) + '; inherits: ' + d[2] + ';' + (d[3] === null ? '' : ' initial-value: ' + d[3] + ';') + ' }';
    return pr;
  }
  var other = cssMakeRule(CSSOtherRule, sheet, parent, {});  // @charset, @counter-style, @font-feature-values...
  other._text = block === null ? prelude + ';' : prelude + ' {' + block + '}';
  if (name === 'charset') return null;  // not kept in the CSSOM (CSS Syntax 3, 8.2)
  return other;
}
function cssParseOne(text, sheet, parent) {  // insertRule's argument: exactly one rule (CSSOM 6.1.2: parse a rule)
  var list = cssSplitRules(String(text));
  var r = list.length === 1 ? cssRuleFrom(list[0][0], list[0][1], sheet, parent) : null;
  if (!r) throw new DOMException("Failed to parse the rule '" + text + "'.", 'SyntaxError');
  return r;
}
function cssInsert(list, text, index, sheet, parent) {  // insert a CSS rule (CSSOM 6.5)
  index = index === undefined ? 0 : index >>> 0;
  if (index > list.length) throw new DOMException('The index provided (' + index + ') is larger than the maximum index (' + list.length + ').', 'IndexSizeError');
  var r = cssParseOne(text, sheet, parent);
  var isImport = r instanceof CSSImportRule;
  if (isImport && list.slice(0, index).some(function (k) { return !(k instanceof CSSImportRule) && !(k instanceof CSSLayerStatementRule); }) ||
      !isImport && list.slice(index).some(function (k) { return k instanceof CSSImportRule; }))
    throw new DOMException('Failed to insert the rule.', 'HierarchyRequestError');
  list.splice(index, 0, r);
  (parent || sheet)._changed();
  return index;
}
function cssDelete(list, index) {
  index = index >>> 0;
  if (index >= list.length) throw new DOMException('The index provided (' + index + ') is outside the range [0, ' + list.length + ').', 'IndexSizeError');
  list.splice(index, 1);
}
function cssRuleList(rules) { rules.item = function (i) { return this[i] || null; }; return rules; }

)JS"
R"JS(
class StyleSheet {
  constructor() { throw new TypeError('Illegal constructor'); }
  get type() { return 'text/css'; }
  get href() { return this._href; }
  get ownerNode() { return this._owner; }
  get parentStyleSheet() { return null; }
  get title() { return this._owner && this._owner.getAttribute('title') || null; }
  get media() { return this._media; }
  get disabled() { return this._disabled; }
  set disabled(v) { v = !!v; if (v !== this._disabled) { this._disabled = v; this._changed(); } }
}
var dirtySheets = new Set(), sheetFlushQueued = false;
class CSSStyleSheet extends StyleSheet {
  constructor(options) {
    // a constructed sheet (CSSOM 6.1.2)
    var s = Object.create(new.target.prototype);
    cssInitSheet(s, null, '', null, null);
    s._constructed = true;
    s._disabled = !!(options && options.disabled);
    s._media = cssMediaList(options && options.media || '', null);
    return s;
  }
  get cssRules() {
    if (this._crossOrigin) throw new DOMException("Failed to read the 'cssRules' property from 'CSSStyleSheet': Cannot access rules", 'SecurityError');
    return this._rules;
  }
  get rules() { return this.cssRules; }
  get ownerRule() { return null; }
  insertRule(rule, index) {
    if (this._crossOrigin) throw new DOMException("Failed to execute 'insertRule' on 'CSSStyleSheet': Cannot access StyleSheet to insertRule", 'SecurityError');
    return cssInsert(this._rules, rule, index, this, null);
  }
  deleteRule(index) {
    if (this._crossOrigin) throw new DOMException("Failed to execute 'deleteRule' on 'CSSStyleSheet': Cannot access StyleSheet to deleteRule", 'SecurityError');
    cssDelete(this._rules, index);
    this._changed();
  }
  addRule(selector, style, index) {  // the legacy methods (CSSOM 6.1.3)
    var at = index === undefined ? this._rules.length : index;
    this.insertRule(selector + ' { ' + (style || '') + ' }', at);
    return -1;
  }
  removeRule(index) { this.deleteRule(index === undefined ? 0 : index); }
  replaceSync(text) {
    if (!this._constructed) throw new DOMException("Failed to execute 'replaceSync' on 'CSSStyleSheet': Can't call replaceSync on non-constructed CSSStyleSheets.", 'NotAllowedError');
    var self = this;
    this._rules.length = 0;
    cssSplitRules(String(text)).forEach(function (p) {
      var r = cssRuleFrom(p[0], p[1], self, null);
      if (r && !(r instanceof CSSImportRule)) self._rules.push(r);  // imports are not allowed here, and dropped
    });
    this._changed();
  }
  replace(text) {
    try { this.replaceSync(text); } catch (e) { return Promise.reject(e); }
    return Promise.resolve(this);
  }
  get _text() {
    if (this._disabled) return '';
    if (this._joined === null) this._joined = this._rules.map(function (r) { return r.cssText; }).join('\n');  // (kept until a change)
    return this._joined;
  }
  _changed() {
    this._joined = null;
    if (this._constructed) { this._roots.forEach(syncAdopted); return; }
    dirtySheets.add(this);
    sheetsDirty();
    if (!sheetFlushQueued) { sheetFlushQueued = true; queueMicrotask(flushSheets); }
  }
}
function cssInitSheet(s, owner, text, href, media) {
  Object.defineProperty(s, '_rules', { value: cssRuleList([]) });
  Object.defineProperty(s, '_roots', { value: new Set() });
  for (var k of ['_owner', '_href', '_media', '_disabled', '_source', '_constructed', '_crossOrigin', '_joined']) Object.defineProperty(s, k, { value: null, writable: true });
  s._owner = owner; s._href = href; s._source = text; s._disabled = false;
  s._media = cssMediaList(media || '', null);
  cssSplitRules(text).forEach(function (p) { var r = cssRuleFrom(p[0], p[1], s, null); if (r) s._rules.push(r); });
}
// The changed sheets of <style> and <link> elements go to the engine, before it styles the page or a script reads
// its layout, and at the next microtask checkpoint
function flushSheets() {
  sheetFlushQueued = false;
  var list = Array.from(dirtySheets);
  dirtySheets.clear();
  list.forEach(function (s) { if (s._owner) sheetSet(s._owner, s._source, s._text); });
}

// The sheet of a <style> or <link> element (CSSOM 6.3): made from its text again when that changes
var ownedSheets = new WeakMap();
function isStylesheetLink(el) { return /(^|\s)stylesheet(\s|$)/i.test(el.getAttribute('rel') || ''); }
function sheetOfElement() {
  var el = this, isLink = el.localName === 'link';
  if (!el.isConnected || (isLink && !isStylesheetLink(el))) return null;
  var source, crossOrigin = false, href = null;
  if (isLink) {
    href = el.href;
    try { crossOrigin = new URL(href).origin !== G.origin && !el.hasAttribute('crossorigin'); } catch (e) {}
    source = crossOrigin ? '' : sheetSource(el);
    if (source === null) return null;  // not loaded yet
  } else source = el.textContent;
  var s = ownedSheets.get(el);
  if (s && s._source === source && s._href === href) return s;
  if (s && dirtySheets.has(s)) dirtySheets.delete(s);
  s = Object.create(CSSStyleSheet.prototype);
  cssInitSheet(s, el, source, href, el.getAttribute('media'));
  s._crossOrigin = crossOrigin;
  ownedSheets.set(el, s);
  return s;
}
prop(HTMLStyleElement, 'sheet', sheetOfElement);
prop(HTMLLinkElement, 'sheet', sheetOfElement);
// document.styleSheets and a shadow root's (CSSOM 6.2): the sheets of its <style> and <link> elements in tree order
function styleSheetsOf(root) {
  var list = [];
  root.querySelectorAll('style, link').forEach(function (el) { var s = sheetOfElement.call(el); if (s) list.push(s); });
  list.item = function (i) { return this[i] || null; };
  return list;
}
Object.defineProperty(Document.prototype, 'styleSheets', { get: function () { return styleSheetsOf(this); }, configurable: true, enumerable: true });
Object.defineProperty(ShadowRoot.prototype, 'styleSheets', { get: function () { return styleSheetsOf(this); }, configurable: true, enumerable: true });

// adoptedStyleSheets (CSSOM 6.2): the engine gets the text of what each document or shadow root has adopted, again
// whenever that changes
var adoptedBy = new WeakMap();  // document or shadow root -> its list of sheets
function syncAdopted(root) {
  var texts = [], list = adoptedBy.get(root) || [];
  for (var i = 0; i < list.length; i++) texts.push(list[i]._text);
  adopt(root, texts);
}
)JS"
R"JS(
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
)JS"
R"JS(
// ---- CSS Font Loading 3: FontFace and the document's FontFaceSet. A face of the set that has loaded gives its bytes
// to the page's text at once (__fontFace). The faces of the document's @font-face rules are not in the set, and one
// deleted from it stays in use. Only the family descriptor picks a face: weight and style are the font's own.
var fontFaceKey = {}, fontFaceState = new WeakMap(), giveFontFace = G.__fontFace;
delete G.__fontFace;
function fontSyntaxError(what) { return new DOMException('Failed to set the \'' + what + '\' property on \'FontFace\': The value is not valid.', 'SyntaxError'); }
var fontDescriptors = {  // each descriptor's check and canonical form (CSS Fonts 4, 4.2-4.9; Fonts 5 for the overrides)
  style: function (v) {
    var m = /^(normal|italic|oblique)(?:\s+(-?[\d.]+)deg(?:\s+(-?[\d.]+)deg)?)?$/i.exec(v);
    if (!m || (m[1].toLowerCase() !== 'oblique' && m[2] !== undefined)) return null;
    for (var a of [m[2], m[3]]) if (a !== undefined && !(Math.abs(+a) <= 90)) return null;
    return m[1].toLowerCase() + (m[2] !== undefined ? ' ' + +m[2] + 'deg' : '') + (m[3] !== undefined ? ' ' + +m[3] + 'deg' : '');
  },
  weight: function (v) {
    var l = v.toLowerCase();
    if (l === 'normal' || l === 'bold') return l;
    var parts = l.split(/\s+/);
    if (parts.length > 2 || !parts.every(function (p) { return /^[\d.]+$/.test(p) && +p >= 1 && +p <= 1000; })) return null;
    return parts.map(Number).join(' ');
  },
  stretch: function (v) {
    var l = v.toLowerCase(), kw = ['normal', 'ultra-condensed', 'extra-condensed', 'condensed', 'semi-condensed', 'semi-expanded', 'expanded', 'extra-expanded', 'ultra-expanded'];
    if (kw.indexOf(l) >= 0) return l;
    var parts = l.split(/\s+/);
    return parts.length <= 2 && parts.every(function (p) { return /^[\d.]+%$/.test(p); }) ? parts.map(function (p) { return +p.slice(0, -1) + '%'; }).join(' ') : null;
  },
  unicodeRange: function (v) {
    var out = [];
    for (var r of v.split(',')) {
      var m = /^\s*u\+([0-9a-f?]{1,6})(?:-([0-9a-f]{1,6}))?\s*$/i.exec(r);
      if (!m || (m[2] !== undefined && m[1].indexOf('?') >= 0)) return null;
      var lo = parseInt(m[1].replace(/\?/g, '0'), 16), hi = m[2] !== undefined ? parseInt(m[2], 16) : m[1].indexOf('?') >= 0 ? parseInt(m[1].replace(/\?/g, 'f'), 16) : lo;
      if (hi > 0x10ffff || lo > hi) return null;
      out.push('U+' + lo.toString(16).toUpperCase() + (hi !== lo ? '-' + hi.toString(16).toUpperCase() : ''));
    }
    return out.join(', ');
  },
  featureSettings: function (v) { return /^(normal|(["'][\x20-\x7e]{4}["'](\s+(on|off|\d+))?\s*(,\s*|$))+)$/i.test(v.trim()) ? v.trim() : null; },
  variationSettings: function (v) { return /^(normal|(["'][\x20-\x7e]{4}["']\s+-?[\d.]+\s*(,\s*|$))+)$/i.test(v.trim()) ? v.trim() : null; },
  display: function (v) { var l = v.toLowerCase(); return ['auto', 'block', 'swap', 'fallback', 'optional'].indexOf(l) >= 0 ? l : null; },
  ascentOverride: function (v) { return /^(normal|[\d.]+%)$/i.test(v) ? v.toLowerCase() : null; },
  descentOverride: function (v) { return /^(normal|[\d.]+%)$/i.test(v) ? v.toLowerCase() : null; },
  lineGapOverride: function (v) { return /^(normal|[\d.]+%)$/i.test(v) ? v.toLowerCase() : null; },
  sizeAdjust: function (v) { return /^[\d.]+%$/.test(v) ? v : null; }
};
var fontDefaults = { style: 'normal', weight: 'normal', stretch: 'normal', unicodeRange: 'U+0-10FFFF', featureSettings: 'normal', variationSettings: 'normal',
                     display: 'auto', ascentOverride: 'normal', descentOverride: 'normal', lineGapOverride: 'normal', sizeAdjust: '100%' };
// A family name as CSS writes it: as is when it is one identifier, else a string
function familyText(name) { return /^-?(?:[_a-zA-Z]|[^\x00-\x7f])(?:[-\w]|[^\x00-\x7f])*$/.test(name) ? name : JSON.stringify(name); }
function fontSignature(b) {  // TrueType, OpenType, a collection, WOFF or WOFF2
  if (b.length < 12) return false;
  var tag = String.fromCharCode(b[0], b[1], b[2], b[3]);
  return (b[0] === 0 && b[1] === 1 && b[2] === 0 && b[3] === 0) || ['OTTO', 'true', 'ttcf', 'wOFF', 'wOF2'].indexOf(tag) >= 0;
}
class FontFace {
  constructor(family, source, descriptors) {
    var st = { family: String(family), status: 'unloaded', source: null, bytes: null, settle: null };
    fontFaceState.set(this, st);
    st.loaded = new Promise(function (resolve, reject) { st.settle = { resolve: resolve, reject: reject }; });
    st.loaded.catch(function () {});
    var d = descriptors === undefined || descriptors === null ? {} : descriptors, bad = false;
    for (var k of Object.keys(fontDefaults)) {
      var v = d[k] === undefined ? fontDefaults[k] : fontDescriptors[k](String(d[k]));
      if (v === null) bad = true;
      st[k] = v === null ? fontDefaults[k] : v;
    }
    var self = this;
    if (bad) { fontFaceFailed(this, new DOMException('A descriptor of the font face is not valid.', 'SyntaxError')); return; }
    if (source instanceof ArrayBuffer || ArrayBuffer.isView(source)) {  // binary data: loading, and parsed after this task
      st.bytes = source instanceof ArrayBuffer ? new Uint8Array(source.slice(0)) : new Uint8Array(source.buffer.slice(source.byteOffset, source.byteOffset + source.byteLength));
      st.status = 'loading';
      queueMicrotask(function () { fontSignature(st.bytes) ? fontFaceLoaded(self) : fontFaceFailed(self, new DOMException('The font data is not a font.', 'SyntaxError')); });
    } else {
      st.source = String(source);
      if (!/url\(|local\(/i.test(st.source)) fontFaceFailed(this, new DOMException('The source is not a list of url() and local() sources.', 'SyntaxError'));
    }
  }
  get family() { return familyText(fontFaceState.get(this).family); }
  set family(v) { fontFaceState.get(this).family = String(v); fontFacesChanged(); }
  get status() { return fontFaceState.get(this).status; }
  get loaded() { return fontFaceState.get(this).loaded; }
  load() {
    var st = fontFaceState.get(this), self = this;
    if (st.status !== 'unloaded') return st.loaded;
    st.status = 'loading';
    fontSetLoading(this);
    // the first source this engine can read: a url() of a font format, its bytes checked
    var srcs = st.source.split(/,(?![^(]*\))/), url = null;
    for (var s of srcs) {
      var m = /url\(\s*(['"]?)(.*?)\1\s*\)\s*(?:format\(\s*['"]?([^'")]+)['"]?\s*\))?/i.exec(s);
      if (m && (!m[3] || /^(woff2?|truetype|opentype|collection)(-variations)?$/i.test(m[3]))) { url = new URL(m[2], document.baseURI).href; break; }
    }
    if (!url) { fontFaceFailed(this, new DOMException('No source of the font face could be loaded.', 'NetworkError')); return st.loaded; }
    fetchAs(4, url).then(function (r) { if (!r.ok) throw new Error(); return r.arrayBuffer(); }).then(function (buf) {
      var b = new Uint8Array(buf);
      if (!fontSignature(b)) throw new Error();
      st.bytes = b;
      fontFaceLoaded(self);
    }).catch(function () { fontFaceFailed(self, new DOMException('A network error occurred.', 'NetworkError')); });
    return st.loaded;
  }
}
Object.keys(fontDefaults).forEach(function (k) {
  Object.defineProperty(FontFace.prototype, k, {
    get: function () { return fontFaceState.get(this)[k]; },
    set: function (v) { var c = fontDescriptors[k](String(v)); if (c === null) throw fontSyntaxError(k); fontFaceState.get(this)[k] = c; fontFacesChanged(); },
    enumerable: true, configurable: true
  });
});
function fontFaceLoaded(face) {
  var st = fontFaceState.get(face);
  st.status = 'loaded';
  st.settle.resolve(face);
  fontFacesChanged();
  fontSetSettled(face);
}
function fontFaceFailed(face, error) {
  var st = fontFaceState.get(face);
  st.status = 'error';
  st.settle.reject(error);
  fontSetSettled(face);
}
// The document's FontFaceSet (2.4): a set of faces, loading while any of them loads
var fontSetKey = {}, documentFonts = null;
class FontFaceSetLoadEvent extends Event {
  constructor(type, init) { super(type, init); this.fontfaces = Object.freeze(init && init.fontfaces ? Array.from(init.fontfaces) : []); }
}
class FontFaceSet extends EventTarget {
  constructor(key) {
    if (key !== fontSetKey) throw new TypeError('Illegal constructor');
    super();
    this._faces = new Set(); this._loading = new Set(); this._loaded = []; this._failed = [];
    this._ready = Promise.resolve(this); this._readySettle = null;
  }
  get size() { return this._faces.size; }
  get status() { return this._loading.size ? 'loading' : 'loaded'; }
  get ready() { return this._ready; }
  add(face) {
    if (!(face instanceof FontFace)) throw new TypeError("Failed to execute 'add' on 'FontFaceSet': parameter 1 is not of type 'FontFace'.");
    if (!this._faces.has(face)) { this._faces.add(face); if (face.status === 'loading') fontSetLoading(face); fontFacesChanged(); }
    return this;
  }
  delete(face) { var had = this._faces.delete(face); this._loading.delete(face); if (had) fontFacesChanged(); return had; }
  clear() { this._faces.clear(); this._loading.clear(); fontFacesChanged(); }
  has(face) { return this._faces.has(face); }
  forEach(fn, thisArg) { for (var f of Array.from(this._faces)) fn.call(thisArg, f, f, this); }
  values() { return this._faces.values(); }
  keys() { return this._faces.values(); }
  entries() { return this._faces.entries(); }
  check(font, text) { return fontSetMatching(this, font).every(function (f) { return f.status === 'loaded'; }); }
  load(font, text) {
    var self = this;
    return new Promise(function (resolve) { resolve(Promise.all(fontSetMatching(self, font).map(function (f) { return f.load(); }))); });
  }
}
// the faces of a set that a font shorthand's families name (2.5.1); SyntaxError for one that does not parse
function fontSetMatching(set, font) {
    var m = /^\s*(?:(?:normal|italic|oblique|small-caps|bold|bolder|lighter|\d{3}|[\w-]+)\s+)*(?:[\d.]+(?:px|pt|em|rem|%|ex|ch|vw|vh)|xx-small|x-small|small|medium|large|x-large|xx-large|smaller|larger)(?:\s*\/\s*\S+)?\s+(.+)$/i.exec(String(font));
    if (!m) throw new DOMException("Failed to execute on 'FontFaceSet': Could not resolve '" + font + "' as a font.", 'SyntaxError');
    var families = m[1].split(',').map(function (f) { return f.trim().replace(/^(['"])(.*)\1$/, '$2').toLowerCase(); });
    return Array.from(set._faces).filter(function (f) { return families.indexOf(fontFaceState.get(f).family.toLowerCase()) >= 0; });
}
eventHandler(FontFaceSet.prototype, 'onloading');
eventHandler(FontFaceSet.prototype, 'onloadingdone');
eventHandler(FontFaceSet.prototype, 'onloadingerror');
FontFaceSet.prototype[Symbol.iterator] = FontFaceSet.prototype.values;
Object.defineProperty(FontFaceSet.prototype, Symbol.toStringTag, { value: 'FontFaceSet', configurable: true });
Object.defineProperty(FontFace.prototype, Symbol.toStringTag, { value: 'FontFace', configurable: true });
function fontSetLoading(face) {  // (2.4: a face of the set started loading; the set is loading, with a new ready promise)
  var set = documentFonts;
  if (!set || !set._faces.has(face) || set._loading.has(face)) return;
  var was = set._loading.size;
  set._loading.add(face);
  if (!was) {
    set._ready = new Promise(function (resolve) { set._readySettle = resolve; });
    setTimeout(function () { browserDispatch(set, new FontFaceSetLoadEvent('loading', { fontfaces: [] })); }, 0);
  }
}
function fontSetSettled(face) {  // (one done: when none is left, loadingdone or loadingerror, and ready resolves)
  var set = documentFonts;
  if (!set || !set._loading.delete(face)) return;
  (face.status === 'loaded' ? set._loaded : set._failed).push(face);
  if (set._loading.size) return;
  var loaded = set._loaded, failed = set._failed, settle = set._readySettle;
  set._loaded = []; set._failed = []; set._readySettle = null;
  setTimeout(function () {
    browserDispatch(set, new FontFaceSetLoadEvent('loadingdone', { fontfaces: loaded }));
    if (failed.length) browserDispatch(set, new FontFaceSetLoadEvent('loadingerror', { fontfaces: failed }));
    if (settle) settle(set);
  }, 0);
}
// the loaded faces of the set that the page's text has not got yet, given to it under their family
function fontFacesChanged() {
  if (!documentFonts) return;
  documentFonts._faces.forEach(function (f) {
    var st = fontFaceState.get(f);
    if (st.status !== 'loaded' || st.given === st.family) return;
    st.given = st.family;
    giveFontFace(st.family, st.bytes);
  });
}
documentFonts = new FontFaceSet(fontSetKey);
Object.defineProperty(Document.prototype, 'fonts', {
  get: function () { return this === document ? documentFonts : null; }, enumerable: true, configurable: true
});
G.FontFace = FontFace; G.FontFaceSet = FontFaceSet; G.FontFaceSetLoadEvent = FontFaceSetLoadEvent;
)JS"
R"JS(
)JS"
R"JS(
// ---- ElementInternals (HTML 4.13.7): a custom element's own handle on what the platform gives built-in elements:
// its shadow root, its custom states (:state()), ARIA, and for a form-associated one its value in forms and its
// validity. The engine sees what bears on styling and forms (__internals), and queues the form-associated callbacks.
// Not here: formStateRestoreCallback (no state is restored), and the form owner following a form attribute's target
// that comes or goes, or the disabled state a fieldset's legend change makes.
var internalsNative = G.__internals; delete G.__internals;
var internalsKey = {}, internalsOf = new WeakMap(), internalsState = new WeakMap(), shadowOfElement = new WeakMap();
function faceDefinition(el) { var def = definitionOf.get(el); return def && def.formAssociated ? def : null; }
class CustomStateSet {
  constructor(key, el) { if (key !== internalsKey) throw new TypeError('Illegal constructor'); this._set = new Set(); this._el = el; }
  get size() { return this._set.size; }
  add(v) { this._set.add(String(v)); internalsNative(this._el, 2, Array.from(this._set)); return this; }
  delete(v) { var had = this._set.delete(String(v)); if (had) internalsNative(this._el, 2, Array.from(this._set)); return had; }
  clear() { this._set.clear(); internalsNative(this._el, 2, []); }
  has(v) { return this._set.has(String(v)); }
  forEach(fn, thisArg) { for (var v of Array.from(this._set)) fn.call(thisArg, v, v, this); }
  values() { return this._set.values(); }
  keys() { return this._set.values(); }
  entries() { return this._set.entries(); }
}
CustomStateSet.prototype[Symbol.iterator] = CustomStateSet.prototype.values;
Object.defineProperty(CustomStateSet.prototype, Symbol.toStringTag, { value: 'CustomStateSet', configurable: true });
class ElementInternals {
  constructor(key, el) {
    if (key !== internalsKey) throw new TypeError('Illegal constructor');
    internalsState.set(this, { el: el, value: null, state: null, message: '', anchor: null, states: new CustomStateSet(internalsKey, el), aria: {} });
  }
  get shadowRoot() { var el = internalsState.get(this).el, root = shadowOfElement.get(el); return root || null; }
  get states() { return internalsState.get(this).states; }
  // the form-associated members: NotSupportedError for another custom element
  setFormValue(value, state) {
    var st = faceState(this, 'setFormValue');
    var copy = function (v) {
      if (v === null || v === undefined) return null;
      if (v instanceof FormData) { var d = new FormData(); d._l = v._l.map(function (p) { return [p[0], p[1]]; }); return d; }
      return v instanceof File ? v : String(v);
    };
    st.value = copy(value);
    st.state = arguments.length > 1 ? copy(state) : st.value;
  }
  get form() { faceState(this, 'form'); return formOwnerOf(internalsState.get(this).el); }
  setValidity(flags, message, anchor) {
    var st = faceState(this, 'setValidity'), f = flags === undefined || flags === null ? {} : flags, bits = 0;
    validityFlags.forEach(function (k, i) { if (f[k]) bits |= 1 << i; });
    if (bits && (message === undefined || String(message) === ''))
      throw new TypeError("Failed to execute 'setValidity' on 'ElementInternals': The second argument should not be empty if one or more flags in the first argument are true.");
    if (anchor !== undefined && anchor !== null) {
      if (!(anchor instanceof HTMLElement)) throw new TypeError("Failed to execute 'setValidity' on 'ElementInternals': parameter 3 is not of type 'HTMLElement'.");
      var inside = false;
      for (var n = anchor.parentNode || anchor.host; n && !inside; n = n.parentNode || n.host) inside = n === st.el;  // (shadow-including)
      if (!inside) throw new DOMException("Failed to execute 'setValidity' on 'ElementInternals': The anchor element is not a shadow-including descendant of the element.", 'NotFoundError');
    }
    st.message = bits ? String(message) : '';
    st.anchor = anchor || null;
    internalsNative(st.el, 1, bits);
  }
  get willValidate() { return !barred(faceState(this, 'willValidate').el); }
  get validity() {
    var el = faceState(this, 'validity').el, v = validityObjects.get(el);
    if (!v) validityObjects.set(el, v = new ValidityState(validityKey, el));
    return v;
  }
  get validationMessage() { var st = faceState(this, 'validationMessage'); return barred(st.el) || validityOf(st.el).valid ? '' : st.message; }
  checkValidity() { return checkOne(faceState(this, 'checkValidity').el); }
  reportValidity() { return checkOne(faceState(this, 'reportValidity').el); }
  get labels() { return labelsOf(faceState(this, 'labels').el); }
}
function faceState(internals, what) {
  var st = internalsState.get(internals);
  if (!st) throw new TypeError('Illegal invocation');
  if (!faceDefinition(st.el)) throw new DOMException("Failed to execute '" + what + "' on 'ElementInternals': The target element is not a form-associated custom element.", 'NotSupportedError');
  return st;
}
// a form-associated element's form owner (4.10.17.3): the form its form attribute names, else its nearest form
function formOwnerOf(el) {
  if (el.hasAttribute('form')) {
    var named = el.getRootNode().getElementById ? el.getRootNode().getElementById(el.getAttribute('form')) : null;
    return named instanceof HTMLFormElement ? named : null;
  }
  return el.parentElement ? el.parentElement.closest('form') : null;
}
// the labels of a labelable element (4.10.4): a label whose for names its id, or that holds it with no for
function labelsOf(el) {
  var root = el.getRootNode(), list = [];
  if (root.querySelectorAll)
    root.querySelectorAll('label').forEach(function (label) {
      var target = label.hasAttribute('for') ? (el.id && label.getAttribute('for') === el.id ? el : null) : label.contains(el) ? el : null;
      if (target === el) list.push(label);
    });
  list.item = function (i) { return this[i] || null; };
  return list;
}
// ARIAMixin (WAI-ARIA 1.2, 10.1): the internals' default semantics, kept as strings
['role', 'ariaAtomic', 'ariaAutoComplete', 'ariaBrailleLabel', 'ariaBrailleRoleDescription', 'ariaBusy', 'ariaChecked', 'ariaColCount',
 'ariaColIndex', 'ariaColIndexText', 'ariaColSpan', 'ariaCurrent', 'ariaDescription', 'ariaDisabled', 'ariaExpanded', 'ariaHasPopup',
 'ariaHidden', 'ariaInvalid', 'ariaKeyShortcuts', 'ariaLabel', 'ariaLevel', 'ariaLive', 'ariaModal', 'ariaMultiLine', 'ariaMultiSelectable',
 'ariaOrientation', 'ariaPlaceholder', 'ariaPosInSet', 'ariaPressed', 'ariaReadOnly', 'ariaRequired', 'ariaRoleDescription', 'ariaRowCount',
 'ariaRowIndex', 'ariaRowIndexText', 'ariaRowSpan', 'ariaSelected', 'ariaSetSize', 'ariaSort', 'ariaValueMax', 'ariaValueMin', 'ariaValueNow',
 'ariaValueText'].forEach(function (name) {
  Object.defineProperty(ElementInternals.prototype, name, {
    get: function () { var a = internalsState.get(this).aria; return name in a ? a[name] : null; },
    set: function (v) { internalsState.get(this).aria[name] = v === null ? null : String(v); },
    enumerable: true, configurable: true
  });
});
Object.defineProperty(ElementInternals.prototype, Symbol.toStringTag, { value: 'ElementInternals', configurable: true });
G.ElementInternals = ElementInternals; G.CustomStateSet = CustomStateSet;
HTMLElement.prototype.attachInternals = function attachInternals() {
  var def = definitionOf.get(this), why = null;
  if (!def) why = 'Unable to attach ElementInternals to non-custom elements.';
  else if (def.noInternals) why = 'ElementInternals is disabled by disabledFeature static field.';
  else if (internalsOf.has(this)) why = 'ElementInternals for the specified element was already attached.';
  else if (ceState(this) !== 1 && !(ceState(this) === 2 && def.stack.length)) why = 'The custom element is not precustomized or custom.';
  if (why) throw new DOMException("Failed to execute 'attachInternals' on 'HTMLElement': " + why, 'NotSupportedError');
  var internals = new ElementInternals(internalsKey, this);
  internalsOf.set(this, internals);
  return internals;
};
// a form-associated custom element's entries in its form's entry list (4.10.21.4): its submission value
function faceEntries(el, data) {
  var internals = internalsOf.get(el), value = internals ? internalsState.get(internals).value : null;
  if (value === null) return;
  if (value instanceof FormData) { value._l.forEach(function (p) { data._l.push([p[0], p[1]]); }); return; }
  var name = el.getAttribute('name');
  if (name) data._l.push([name, value]);
}
)JS"
R"JS(
// attachShadow: the engine's refusals become DOMExceptions, and a custom element may have opted out of shadow trees
var nativeAttachShadow = Element.prototype.attachShadow;
Element.prototype.attachShadow = function attachShadow(init) {
  var def = definitionOf.get(this);
  if (def && def.noShadow) throw new DOMException('This custom element does not take a shadow root', 'NotSupportedError');
  try { var root = reflectApply(nativeAttachShadow, this, [init]); shadowOfElement.set(this, root); return root; } catch (e) {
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
      if (disabled !== undefined)
        for (var feature of disabled) {
          if (String(feature) === 'shadow') def.noShadow = true;
          if (String(feature) === 'internals') def.noInternals = true;
        }
      def.formAssociated = !!ctor.formAssociated;
      if (def.formAssociated) {
        def.formAssociatedCallback = callbackOf(proto, 'formAssociatedCallback');
        def.formResetCallback = callbackOf(proto, 'formResetCallback');
        def.formDisabledCallback = callbackOf(proto, 'formDisabledCallback');
        def.formStateRestoreCallback = callbackOf(proto, 'formStateRestoreCallback');
      }
    } finally { defining = false; }
    if (def.attributeChanged) ceObserved(name, Array.from(def.observed));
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
// document.createElement of a defined name runs the constructor at once (DOM 4.9, "create an element", synchronously);
// a document that script made has no custom element registry, so it makes plain elements
Document.prototype.createElement = function createElement(name) {
  var def = definitions.size && this === document ? definitions.get(String(name).toLowerCase()) : undefined;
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
// ---- IntersectionObserver. It looks at its targets on a timer for as long as there is something to watch, rather than
// at each update of the rendering.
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
function rectOf(left, top, width, height) { return makeRect(left, top, width, height, true); }  // (a DOMRectReadOnly)
function hidden(object, name, value) { Object.defineProperty(object, name, { value: value, writable: true }); }
function IntersectionObserverEntry() { throw new TypeError('Illegal constructor'); }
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
// ---- ResizeObserver (Resize Observer 1, W3C). Each observation keeps the size of its box it last reported, at first
// -1 by -1 so that the first is always reported (3.3). The resize observer steps run at each update of the rendering
// (HTML 8.1.7.3, the shell's frame steps): the observations whose box changed are broadcast to their observers in the
// order these were made; then those deeper in the flat tree than the shallowest just broadcast, which a callback
// changed, in the same update, and so on; what changed no deeper is left for the next update, and reported as a loop
// error (3.4). __boxSizes(element) gives [the depth, the border box's inline and block size, the content box's, the
// content box's in device pixels, and contentRect's x, y, width and height].
var boxSizesOf = G.__boxSizes, setResizeHook = G.__resizeHook;
delete G.__boxSizes; delete G.__resizeHook;
var resizeObserverState = new WeakMap(), resizeEntryState = new WeakMap(), resizeSizeState = new WeakMap();
var resizeObservers = [], resizeObserversMade = 0;  // (those that observe something, in the order they were made)
var resizeBoxes = ['border-box', 'content-box', 'device-pixel-content-box'];  // (and where __boxSizes has each: 1, 3, 5)
function boxAt(box) { return 1 + 2 * resizeBoxes.indexOf(box); }
function ResizeObserverEntry() { throw new TypeError('Illegal constructor'); }
function ResizeObserverSize() { throw new TypeError('Illegal constructor'); }
function resizeGetters(Interface, states, names) {  // readonly attributes, kept in each object's state
  names.forEach(function (name) {
    Object.defineProperty(Interface.prototype, name, { get: function () { return internalState(states, this)[name]; }, enumerable: true, configurable: true });
  });
  Object.defineProperty(Interface.prototype, Symbol.toStringTag, { value: Interface.name, configurable: true });
}
resizeGetters(ResizeObserverEntry, resizeEntryState, ['target', 'contentRect', 'borderBoxSize', 'contentBoxSize', 'devicePixelContentBoxSize']);
resizeGetters(ResizeObserverSize, resizeSizeState, ['inlineSize', 'blockSize']);
function resizeSizes(inline, block) {  // a FrozenArray<ResizeObserverSize>: one size, as there are no fragments here
  var size = Object.create(ResizeObserverSize.prototype);
  resizeSizeState.set(size, { inlineSize: inline, blockSize: block });
  return Object.freeze([size]);
}
function resizeEntry(target, s) {  // create and populate a ResizeObserverEntry (3.4.6), from target's __boxSizes
  var entry = Object.create(ResizeObserverEntry.prototype);
  resizeEntryState.set(entry, { target: target, contentRect: rectOf(s[7], s[8], s[9], s[10]), borderBoxSize: resizeSizes(s[1], s[2]),
    contentBoxSize: resizeSizes(s[3], s[4]), devicePixelContentBoxSize: resizeSizes(s[5], s[6]) });
  return entry;
}
function resizeObserving(observer, state) {  // it observes something: it takes its place in the list
  if (resizeObservers.indexOf(observer) >= 0) return;
  var at = 0;
  while (at < resizeObservers.length && resizeObserverState.get(resizeObservers[at]).made < state.made) at++;
  resizeObservers.splice(at, 0, observer);
  if (resizeObservers.length === 1) setResizeHook(resizeObserverSteps);
}
function resizeIdle(observer) {  // it observes nothing
  var at = resizeObservers.indexOf(observer);
  if (at < 0) return;
  resizeObservers.splice(at, 1);
  if (!resizeObservers.length) setResizeHook(null);
}
function gatherResizeObservations(depth) {  // 3.4.1
  resizeObservers.forEach(function (observer) {
    var state = resizeObserverState.get(observer);
    state.active = []; state.skipped = [];
    state.targets.forEach(function (observation) {
      var s = boxSizesOf(observation.target), at = boxAt(observation.box);
      if (s[at] === observation.inlineSize && s[at + 1] === observation.blockSize) return;
      (s[0] > depth ? state.active : state.skipped).push(observation);
    });
  });
}
function hasResizeObservations(list) { return resizeObservers.some(function (o) { return resizeObserverState.get(o)[list].length > 0; }); }
function broadcastResizeObservations() {  // 3.4.4: the depth of the shallowest observation broadcast
  var shallowest = Infinity;
  resizeObservers.slice().forEach(function (observer) {
    var state = resizeObserverState.get(observer);
    if (!state.active.length) return;
    var entries = state.active.map(function (observation) {
      var s = boxSizesOf(observation.target), at = boxAt(observation.box);
      observation.inlineSize = s[at]; observation.blockSize = s[at + 1];
      if (s[0] < shallowest) shallowest = s[0];
      return resizeEntry(observation.target, s);
    });
    try { reflectApply(state.callback, observer, [entries, observer]); } catch (e) { reportError(e); }
    state.active = [];
  });
  return shallowest;
}
// The resize observer steps (HTML 8.1.7.3; the layout they read is brought up to date first): whether a script was
// called. A loop error is reported as an exception is (HTML 8.1.4.6): an ErrorEvent at the window, then, unless that
// was canceled, the console; its filename, which is up to the browser, is the document's address, as in Chromium.
function resizeObserverSteps() {
  var depth = 0, called = false;
  for (;;) {
    gatherResizeObservations(depth);
    if (!hasResizeObservations('active')) break;
    depth = broadcastResizeObservations();
    called = true;
  }
  if (!hasResizeObservations('skipped')) return called;
  var message = 'ResizeObserver loop completed with undelivered notifications.';
  if (browserDispatch(G, trustedErrorEvent(message, document.URL, 0, 0, null))) printError(message);
  return true;
}
class ResizeObserver {
  constructor(callback) {
    if (typeof callback !== 'function') throw new TypeError("Failed to construct 'ResizeObserver': parameter 1 is not of type 'ResizeObserverCallback'.");
    resizeObserverState.set(this, { callback: callback, made: ++resizeObserversMade, targets: [], active: [], skipped: [] });
  }
  observe(target) {
    var state = internalState(resizeObserverState, this), options = arguments[1], box = 'content-box';
    if (!(target instanceof Element)) throw new TypeError("Failed to execute 'observe' on 'ResizeObserver': parameter 1 is not of type 'Element'.");
    if (options !== undefined && options !== null) {
      if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError("Failed to execute 'observe' on 'ResizeObserver': The provided value is not of type 'ResizeObserverOptions'.");
      if (options.box !== undefined) box = String(options.box);
      if (resizeBoxes.indexOf(box) < 0) throw new TypeError("Failed to execute 'observe' on 'ResizeObserver': The provided value '" + box + "' is not a valid enum value of type ResizeObserverBoxOptions.");
    }
    // (observed already: it is let go and observed anew, so that it is reported again; Chromium keeps the observation
    // when the box is the same)
    state.targets = state.targets.filter(function (o) { return o.target !== target; });
    state.targets.push({ target: target, box: box, inlineSize: -1, blockSize: -1 });
    resizeObserving(this, state);
  }
  unobserve(target) {
    var state = internalState(resizeObserverState, this);
    if (!(target instanceof Element)) throw new TypeError("Failed to execute 'unobserve' on 'ResizeObserver': parameter 1 is not of type 'Element'.");
    state.targets = state.targets.filter(function (o) { return o.target !== target; });
    if (!state.targets.length) resizeIdle(this);
  }
  disconnect() {
    var state = internalState(resizeObserverState, this);
    state.targets = []; state.active = [];
    resizeIdle(this);
  }
}
Object.defineProperty(ResizeObserver.prototype, Symbol.toStringTag, { value: 'ResizeObserver', configurable: true });

// ---- scrollTop (CSSOM View): the scroll event is not fired from inside the setter but in a task of its own, once
// for however many times the element scrolled until then
var scrollTopOf = G.__scrollTop, scrollLeftOf = G.__scrollLeft;  // (element[, offset]): reads, or scrolls and says whether it moved
delete G.__scrollTop; delete G.__scrollLeft;
var scrollEventsOwed = new Set();
function scrolled(target) {
  if (scrollEventsOwed.has(target)) return;
  scrollEventsOwed.add(target);
  setTimeout(function () { scrollEventsOwed.delete(target); browserDispatch(target, new Event('scroll')); }, 0);
}
function finiteOr0(v) { v = +v; return isFinite(v) ? v : 0; }  // (CSSOM View: normalize non-finite values)
Object.defineProperty(Element.prototype, 'scrollTop', {
  get: function () { return scrollTopOf(this); },
  set: function (y) { if (scrollTopOf(this, finiteOr0(y))) scrolled(this); },
  enumerable: true, configurable: true
});
Object.defineProperty(Element.prototype, 'scrollLeft', {
  get: function () { return scrollLeftOf(this); },
  set: function (x) { if (scrollLeftOf(this, finiteOr0(x))) scrolled(this); },
  enumerable: true, configurable: true
});
// scroll(), scrollTo() and scrollBy() of an element (CSSOM View 7): ScrollToOptions or two numbers; the behavior is
// always instant here
function elementScroll(el, args, by, what) {
  var left, top;
  if (args.length >= 2) { left = finiteOr0(args[0]); top = finiteOr0(args[1]); }
  else {
    var o = args[0];
    if (o !== undefined && o !== null && typeof o !== 'object' && typeof o !== 'function')
      throw new TypeError("Failed to execute '" + what + "' on 'Element': The provided value is not of type 'ScrollToOptions'.");
    if (args.length === 1 && typeof o === 'object' && o !== null && o.behavior !== undefined && ['auto', 'instant', 'smooth'].indexOf(String(o.behavior)) < 0)
      throw new TypeError("Failed to execute '" + what + "' on 'Element': The provided value '" + o.behavior + "' is not a valid enum value of type ScrollBehavior.");
    left = o && o.left !== undefined ? finiteOr0(o.left) : undefined;
    top = o && o.top !== undefined ? finiteOr0(o.top) : undefined;
  }
  if (by) { if (left !== undefined) left += el.scrollLeft; if (top !== undefined) top += el.scrollTop; }
  var moved = false;
  if (left !== undefined) moved = scrollLeftOf(el, left) || moved;
  if (top !== undefined) moved = scrollTopOf(el, top) || moved;
  if (moved) scrolled(el);
}
Element.prototype.scroll = function scroll() { elementScroll(this, arguments, false, 'scroll'); };
Element.prototype.scrollTo = function scrollTo() { elementScroll(this, arguments, false, 'scrollTo'); };
Element.prototype.scrollBy = function scrollBy() { elementScroll(this, arguments, true, 'scrollBy'); };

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
    browserDispatch(navigation, new NavigationCurrentEntryChangeEvent('currententrychange', { navigationType: null, from: from }));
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
  browserDispatch(navigation, ev);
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
  var go = browserDispatch(navigation, ev);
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
  browserDispatch(navigation, new NavigationCurrentEntryChangeEvent('currententrychange', { navigationType: type, from: from }));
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
      browserDispatch(navigation, new Event('navigatesuccess'));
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
// ---- IndexedDB (W3C Indexed Database API 3.0). An origin's databases are kept here, in memory, for as long as the
// document lives: they are not written to disk yet. Requests run as tasks in the order they were made; transactions
// whose scopes overlap run one at a time when either one writes; a transaction is active while the task that made it,
// or the event of one of its requests, and the microtasks after them run, and it commits once it is inactive with no
// requests left. A transaction that writes keeps a copy of its stores to go back to if it aborts.
var idbKey = {};
function idbError(name, message) { return new DOMException(message, name); }
function idbFail(what, iface, message, name) { return idbError(name, "Failed to execute '" + what + "' on '" + iface + "': " + message); }

// -- keys (2.2): numbers, dates, strings, binary and arrays of keys, compared in that order of types
class KDate { constructor(ms) { this.ms = ms; } }
class KBin { constructor(bytes) { this.bytes = bytes; } }
var NOKEY = {};
function keyRank(k) { return typeof k === 'number' ? 1 : k instanceof KDate ? 2 : typeof k === 'string' ? 3 : k instanceof KBin ? 4 : 5; }
function compareKeys(a, b) {
  var ra = keyRank(a), rb = keyRank(b);
  if (ra !== rb) return ra < rb ? -1 : 1;
  if (ra === 1 || ra === 3) return a < b ? -1 : a > b ? 1 : 0;
  if (ra === 2) return a.ms < b.ms ? -1 : a.ms > b.ms ? 1 : 0;
  var x = ra === 4 ? a.bytes : a, y = ra === 4 ? b.bytes : b;
  for (var i = 0; i < Math.min(x.length, y.length); i++) {
    var c = ra === 4 ? (x[i] < y[i] ? -1 : x[i] > y[i] ? 1 : 0) : compareKeys(x[i], y[i]);
    if (c) return c;
  }
  return x.length < y.length ? -1 : x.length > y.length ? 1 : 0;
}
// convert a value to a key (2.2), NOKEY when it is not one
function toKey(v, seen) {
  if (typeof v === 'number') return isNaN(v) ? NOKEY : v;
  if (typeof v === 'string') return v;
  if (v === null || typeof v !== 'object') return NOKEY;
  if (brand(Date.prototype.getTime, v)) { var ms = Date.prototype.getTime.call(v); return isNaN(ms) ? NOKEY : new KDate(ms); }
  if (brand(abLength, v)) return v.detached ? NOKEY : new KBin(new Uint8Array(v.slice(0)));
  if (ArrayBuffer.isView(v)) return v.buffer.detached ? NOKEY : new KBin(new Uint8Array(v.buffer.slice(v.byteOffset, v.byteOffset + v.byteLength)));
  if (!Array.isArray(v)) return NOKEY;
  seen = seen || [];
  if (seen.indexOf(v) >= 0) return NOKEY;
  seen.push(v);
  var out = [];
  for (var i = 0; i < v.length; i++) {
    if (!Object.prototype.hasOwnProperty.call(v, i)) return NOKEY;
    var k = toKey(v[i], seen);
    if (k === NOKEY) return NOKEY;
    out.push(k);
  }
  return out;
}
function fromKey(k) {
  if (typeof k !== 'object') return k;
  if (k instanceof KDate) return new Date(k.ms);
  if (k instanceof KBin) return k.bytes.slice().buffer;
  return k.map(fromKey);
}
function requireKey(v, what, iface) {
  var k = toKey(v);
  if (k === NOKEY) throw idbFail(what, iface, 'The parameter is not a valid key.', 'DataError');
  return k;
}

// -- key ranges (2.9)
class IDBKeyRange {
  constructor(key, lower, upper, lowerOpen, upperOpen) {
    if (key !== idbKey) throw new TypeError('Illegal constructor');
    Object.defineProperties(this, { _l: { value: lower }, _u: { value: upper }, _lo: { value: lowerOpen }, _uo: { value: upperOpen } });
  }
  get lower() { return this._l === undefined ? undefined : fromKey(this._l); }
  get upper() { return this._u === undefined ? undefined : fromKey(this._u); }
  get lowerOpen() { return this._lo; }
  get upperOpen() { return this._uo; }
  includes(key) { return rangeHas(this, requireKey(key, 'includes', 'IDBKeyRange')); }
  static only(value) { var k = requireKey(value, 'only', 'IDBKeyRange'); return new IDBKeyRange(idbKey, k, k, false, false); }
  static lowerBound(lower, open) { return new IDBKeyRange(idbKey, requireKey(lower, 'lowerBound', 'IDBKeyRange'), undefined, !!open, true); }
  static upperBound(upper, open) { return new IDBKeyRange(idbKey, undefined, requireKey(upper, 'upperBound', 'IDBKeyRange'), true, !!open); }
  static bound(lower, upper, lowerOpen, upperOpen) {
    var l = requireKey(lower, 'bound', 'IDBKeyRange'), u = requireKey(upper, 'bound', 'IDBKeyRange'), c = compareKeys(l, u);
    if (c > 0 || (c === 0 && (lowerOpen || upperOpen))) throw idbFail('bound', 'IDBKeyRange', 'The lower key is greater than the upper key.', 'DataError');
    return new IDBKeyRange(idbKey, l, u, !!lowerOpen, !!upperOpen);
  }
}
var unbounded = new IDBKeyRange(idbKey, undefined, undefined, false, false);
function rangeHas(r, k) {
  if (r._l !== undefined) { var c = compareKeys(r._l, k); if (c > 0 || (c === 0 && r._lo)) return false; }
  if (r._u !== undefined) { var d = compareKeys(r._u, k); if (d < 0 || (d === 0 && r._uo)) return false; }
  return true;
}
// convert a value to a key range (2.9): null and undefined are every key when nullOk
function toRange(v, nullOk, what, iface) {
  if (v instanceof IDBKeyRange) return v;
  if (v === undefined || v === null) {
    if (nullOk) return unbounded;
    throw idbFail(what, iface, 'No key or key range specified.', 'DataError');
  }
  var k = requireKey(v, what, iface);
  return new IDBKeyRange(idbKey, k, k, false, false);
}

// -- key paths (2.5): '' is the value itself; identifiers joined by dots; or a list of those
var identifierPart = /^[$_\p{ID_Start}][$‌‍\p{ID_Continue}]*$/u;
function validKeyPath(p) {
  if (typeof p === 'string') return p === '' || p.split('.').every(function (s) { return identifierPart.test(s); });
  return Array.isArray(p) && p.length > 0 && p.every(function (s) { return typeof s === 'string' && validKeyPath(s); });
}
function keyPathOption(p) { return p === undefined || p === null ? null : Array.isArray(p) ? p.map(String) : String(p); }
// evaluate a key path on a value (2.5.1): what it names, or NOKEY
function evaluateKeyPath(value, path) {
  if (Array.isArray(path)) {
    var list = [];
    for (var p of path) {
      var k = toKey(evaluateKeyPath(value, p));
      if (k === NOKEY) return NOKEY;
      list.push(fromKey(k));
    }
    return list;
  }
  if (path === '') return value;
  var v = value;
  for (var id of path.split('.')) {
    if (typeof v === 'string' && id === 'length') v = v.length;
    else if (Array.isArray(v) && id === 'length') v = v.length;
    else if (v instanceof Blob && (id === 'size' || id === 'type')) v = v[id];
    else if (typeof File === 'function' && v instanceof File && (id === 'name' || id === 'lastModified')) v = v[id];
    else if (v === null || typeof v !== 'object' || !Object.prototype.hasOwnProperty.call(v, id)) return NOKEY;
    else v = v[id];
  }
  return v;
}
function keyFromPath(value, path) { var v = evaluateKeyPath(value, path); return v === NOKEY ? NOKEY : toKey(v); }
// the keys a record has in an index (2.6): none, one, or for a multiEntry index each valid key of an array, once
function indexKeys(ix, value) {
  var v = evaluateKeyPath(value, ix.keyPath);
  if (v === NOKEY) return [];
  if (!ix.multiEntry || !Array.isArray(v)) { var k = toKey(v); return k === NOKEY ? [] : [k]; }
  var keys = [];
  for (var i = 0; i < v.length; i++) {
    var sub = toKey(v[i]);
    if (sub !== NOKEY && !keys.some(function (x) { return compareKeys(x, sub) === 0; })) keys.push(sub);
  }
  return keys;
}
// check that a key could be injected into a value (2.5.3), and inject it
function canInject(value, path) {
  var ids = path.split('.'), v = value;
  for (var i = 0; i < ids.length - 1; i++) {
    if (v === null || typeof v !== 'object') return false;
    if (!Object.prototype.hasOwnProperty.call(v, ids[i])) return true;
    v = v[ids[i]];
  }
  return v !== null && typeof v === 'object';
}
function injectKey(value, path, key) {
  var ids = path.split('.'), v = value;
  for (var i = 0; i < ids.length - 1; i++) {
    if (!Object.prototype.hasOwnProperty.call(v, ids[i])) v[ids[i]] = {};
    v = v[ids[i]];
  }
  v[ids[ids.length - 1]] = fromKey(key);
}

// -- what a database holds: object stores of records sorted by key, and their indexes of [index key, primary key]
function storeData(name, keyPath, autoIncrement) { return { name: name, keyPath: keyPath, autoIncrement: autoIncrement, generator: 1, records: [], indexes: new Map() }; }
function indexData(name, keyPath, unique, multiEntry) { return { name: name, keyPath: keyPath, unique: unique, multiEntry: multiEntry, entries: [] }; }
// the first position whose element is not below the probe (before(element) says whether it is below)
function lowerPos(list, before) {
  var lo = 0, hi = list.length;
  while (lo < hi) { var mid = (lo + hi) >> 1; if (before(list[mid])) lo = mid + 1; else hi = mid; }
  return lo;
}
function recordPos(sd, k) { return lowerPos(sd.records, function (r) { return compareKeys(r.k, k) < 0; }); }
function findRecord(sd, k) { var i = recordPos(sd, k); return i < sd.records.length && compareKeys(sd.records[i].k, k) === 0 ? i : -1; }
function entryCompare(a, k, p) { return compareKeys(a.k, k) || compareKeys(a.p, p); }
function addIndexEntries(ix, keys, p) {
  for (var k of keys) ix.entries.splice(lowerPos(ix.entries, function (e) { return entryCompare(e, k, p) < 0; }), 0, { k: k, p: p });
}
function removeEntries(ix, p) { ix.entries = ix.entries.filter(function (e) { return compareKeys(e.p, p) !== 0; }); }
// what a store holds, to put back in place if a transaction aborts (handles keep the same objects)
function snapshotStore(sd) {
  var ixs = Array.from(sd.indexes.values());
  return { sd: sd, name: sd.name, records: sd.records.slice(), generator: sd.generator, indexes: new Map(sd.indexes),
    entries: ixs.map(function (ix) { return [ix, ix.name, ix.entries.slice()]; }) };
}
function restoreStore(s) {
  Object.assign(s.sd, { name: s.name, records: s.records, generator: s.generator, indexes: s.indexes });
  for (var e of s.entries) { e[0].name = e[1]; e[0].entries = e[2]; }
}
// store a record (5.? "store a record into an object store"); the value is already a clone
function storeRecord(sd, value, key, noOverwrite) {
  if (key === undefined) {
    if (sd.generator > 9007199254740992) throw idbError('ConstraintError', 'The key generator has reached its maximum value.');
    key = sd.generator++;
    if (sd.keyPath !== null) injectKey(value, sd.keyPath, key);
  } else if (sd.autoIncrement && typeof key === 'number' && key >= sd.generator) {
    sd.generator = Math.floor(Math.min(key, 9007199254740992)) + 1;
  }
  var at = findRecord(sd, key);
  if (at >= 0 && noOverwrite) throw idbError('ConstraintError', 'Key already exists in the object store.');
  var keysOf = new Map();
  for (var ix of sd.indexes.values()) {
    var keys = indexKeys(ix, value);
    if (ix.unique)
      for (var k of keys) {
        var i = lowerPos(ix.entries, function (e) { return compareKeys(e.k, k) < 0; });
        if (i < ix.entries.length && compareKeys(ix.entries[i].k, k) === 0 && compareKeys(ix.entries[i].p, key) !== 0)
          throw idbError('ConstraintError', "Unable to add key to index '" + ix.name + "': at least one key does not satisfy the uniqueness requirements.");
      }
    keysOf.set(ix, keys);
  }
  if (at >= 0) {
    sd.records[at] = { k: key, v: value };
    for (var ix2 of sd.indexes.values()) removeEntries(ix2, key);
  } else {
    sd.records.splice(recordPos(sd, key), 0, { k: key, v: value });
  }
  for (var [ix3, ks] of keysOf) addIndexEntries(ix3, ks, key);
  return key;
}
function deleteRange(sd, range) {
  var gone = sd.records.filter(function (r) { return rangeHas(range, r.k); });
  if (!gone.length) return;
  sd.records = sd.records.filter(function (r) { return !rangeHas(range, r.k); });
  for (var ix of sd.indexes.values()) ix.entries = ix.entries.filter(function (e) { return !rangeHas(range, e.p); });
}
)JS"
R"JS(
// -- requests (4.1), and events at them that go on to their transaction and its connection
class IDBRequest extends EventTarget {
  constructor(key, source, tx) {
    if (key !== idbKey) throw new TypeError('Illegal constructor');
    super();
    Object.defineProperties(this, { _source: { value: source, writable: true }, _tx: { value: tx, writable: true }, _done: { value: false, writable: true },
      _result: { value: undefined, writable: true }, _error: { value: null, writable: true } });
    this.onsuccess = null; this.onerror = null;
  }
  get result() { if (!this._done) throw idbError('InvalidStateError', "Failed to read the 'result' property from 'IDBRequest': The request has not finished."); return this._result; }
  get error() { if (!this._done) throw idbError('InvalidStateError', "Failed to read the 'error' property from 'IDBRequest': The request has not finished."); return this._error; }
  get source() { return this._source; }
  get transaction() { return this._tx; }
  get readyState() { return this._done ? 'done' : 'pending'; }
  _parentFor() { return this._tx; }
}
class IDBOpenDBRequest extends IDBRequest {
  constructor(key) { super(key, null, null); this.onblocked = null; this.onupgradeneeded = null; }
}
class IDBVersionChangeEvent extends Event {
  constructor(type, init) {
    super(type, init);
    var o = init && init.oldVersion !== undefined ? Number(init.oldVersion) : 0, n = init && init.newVersion !== undefined && init.newVersion !== null ? Number(init.newVersion) : null;
    Object.defineProperty(this, 'oldVersion', { value: o, enumerable: true });
    Object.defineProperty(this, 'newVersion', { value: n, enumerable: true });
  }
}
function settleRequest(req, result, error) { req._done = true; req._result = error ? undefined : result; req._error = error || null; }
// success or error at a request, its transaction active meanwhile (5.? "fire a success event", "fire an error event")
function fireAtRequest(tx, req) {
  var failed = req._error !== null, e = new Event(failed ? 'error' : 'success', { bubbles: failed, cancelable: failed });
  if (tx) activate(tx);
  var notCanceled = browserDispatch(req, e);
  if (!tx || tx._state === 'finished') return;
  if (listenerThrew.has(e)) abortTx(tx, idbError('AbortError', 'Uncaught exception in an event handler.'));
  else if (failed && notCanceled) abortTx(tx, req._error);
}

// -- transactions (2.7)
class IDBTransaction extends EventTarget {
  constructor(key, db, scope, mode, durability) {
    if (key !== idbKey) throw new TypeError('Illegal constructor');
    super();
    Object.defineProperties(this, { _db: { value: db }, _scope: { value: scope }, _mode: { value: mode }, _durability: { value: durability || 'default' },
      _state: { value: 'active', writable: true }, _active: { value: true, writable: true }, _started: { value: false, writable: true },
      _busy: { value: false, writable: true }, _queue: { value: [] }, _stores: { value: new Map() }, _error: { value: null, writable: true },
      _saved: { value: null, writable: true }, _onFinish: { value: null, writable: true }, _commitAsked: { value: false, writable: true },
      _deactivating: { value: false, writable: true } });
    this.onabort = null; this.oncomplete = null; this.onerror = null;
  }
  get db() { return this._db; }
  get mode() { return this._mode; }
  get durability() { return this._durability; }
  get error() { return this._error; }
  get objectStoreNames() { return stringList(this._mode === 'versionchange' ? Array.from(this._db._data.stores.keys()) : this._scope); }
  objectStore(name) {
    if (this._state === 'finished') throw idbFail('objectStore', 'IDBTransaction', 'The transaction has finished.', 'InvalidStateError');
    name = String(name);
    var sd = this._db._data.stores.get(name);
    if (!sd || (this._mode !== 'versionchange' && this._scope.indexOf(name) < 0)) throw idbFail('objectStore', 'IDBTransaction', 'The specified object store was not found.', 'NotFoundError');
    if (!this._stores.has(sd)) this._stores.set(sd, new IDBObjectStore(idbKey, this, sd));
    return this._stores.get(sd);
  }
  abort() {
    if (this._state === 'finished') throw idbFail('abort', 'IDBTransaction', 'The transaction has finished.', 'InvalidStateError');
    abortTx(this, null);
  }
  commit() {
    if (this._state === 'finished') throw idbFail('commit', 'IDBTransaction', 'The transaction has finished.', 'InvalidStateError');
    if (!this._active) throw idbFail('commit', 'IDBTransaction', 'The transaction is not active.', 'InvalidStateError');
    this._commitAsked = true;
    pumpTx(this);
  }
  _parentFor() { return this._db; }
}
// active now, and until the task after the microtasks that follow
function activate(tx) {
  tx._active = true;
  if (tx._deactivating) return;
  tx._deactivating = true;
  setTimeout(function () { tx._deactivating = false; tx._active = false; pumpTx(tx); }, 0);
}
function checkWritable(store, what) {
  checkUsable(store, what);
  if (store._tx._mode === 'readonly') throw idbFail(what, 'IDBObjectStore', 'The transaction is read-only.', 'ReadOnlyError');
}
function checkUsable(handle, what) {  // a store or index handle: not deleted, its transaction active
  var iface = handle instanceof IDBIndex ? 'IDBIndex' : 'IDBObjectStore', tx = handle instanceof IDBIndex ? handle._store._tx : handle._tx;
  if (handle._deleted || (handle instanceof IDBIndex && handle._store._deleted)) throw idbFail(what, iface, 'The ' + (iface === 'IDBIndex' ? 'index' : 'object store') + ' has been deleted.', 'InvalidStateError');
  if (tx._state === 'finished' || !tx._active) throw idbFail(what, iface, 'The transaction is not active.', 'TransactionInactiveError');
}
// asynchronously execute a request (5.6): op runs in its turn and gives the result or throws its error
function txRequest(tx, source, op, req) {
  req = req || new IDBRequest(idbKey, source, tx);
  tx._queue.push({ req: req, op: op });
  pumpTx(tx);
  return req;
}
function pumpTx(tx) {
  if (tx._state === 'finished' || !tx._started || tx._busy) return;
  if (!tx._queue.length) {
    if (!tx._active || tx._commitAsked) commitTx(tx);
    return;
  }
  tx._busy = true;
  setTimeout(function () {
    tx._busy = false;
    if (tx._state === 'finished') return;
    var item = tx._queue.shift(), result, error = null;
    try { result = item.op(); } catch (e) { error = e; }
    settleRequest(item.req, result, error);
    fireAtRequest(tx, item.req);
    pumpTx(tx);
  }, 0);
}
function commitTx(tx) {
  tx._state = 'finished';
  tx._saved = null;
  browserDispatch(tx, new Event('complete'));
  if (tx._onFinish) tx._onFinish(false);
  txDone(tx);
}
function abortTx(tx, error) {
  if (tx._state === 'finished') return;
  tx._state = 'finished';
  tx._error = error;
  var data = tx._db._data;
  if (tx._saved) {  // the stores as they were (and for a version change, which stores there were)
    if (tx._mode === 'versionchange') data.stores = tx._saved.stores;
    (tx._saved.snaps || tx._saved).forEach(restoreStore);
    tx._saved = null;
  }
  var pending = tx._queue.splice(0);
  setTimeout(function () {
    for (var item of pending) {
      settleRequest(item.req, undefined, idbError('AbortError', 'The transaction was aborted, so the request cannot be fulfilled.'));
      browserDispatch(item.req, new Event('error', { bubbles: true, cancelable: true }));
    }
    browserDispatch(tx, new Event('abort', { bubbles: true }));
    if (tx._onFinish) tx._onFinish(true);
    txDone(tx);
  }, 0);
}
// scheduling (2.7.2): a transaction starts when no earlier unfinished one overlaps it where either writes
function canStart(tx) {
  for (var other of tx._db._data.txs) {
    if (other === tx) return true;
    if (other._state === 'finished') continue;
    if (other._mode === 'versionchange' || tx._mode === 'versionchange') return false;
    if ((other._mode === 'readwrite' || tx._mode === 'readwrite') && other._scope.some(function (n) { return tx._scope.indexOf(n) >= 0; })) return false;
  }
  return true;
}
function startTransactions(data) {
  data.txs = data.txs.filter(function (t) { return t._state !== 'finished'; });
  for (var tx of data.txs) {
    if (tx._started || !canStart(tx)) continue;
    tx._started = true;
    if (tx._mode === 'readwrite') tx._saved = tx._scope.map(function (n) { return snapshotStore(data.stores.get(n)); });
    pumpTx(tx);
  }
}
function txDone(tx) {
  var data = tx._db._data;
  startTransactions(data);
  closeIfDone(tx._db);
}

// -- connections (2.1)
function stringList(names) {
  var list = names.slice().sort(), out = Object.create(DOMStringList.prototype);
  Object.defineProperty(out, '_list', { value: list });
  list.forEach(function (n, i) { Object.defineProperty(out, i, { value: n, enumerable: true }); });
  return out;
}
class DOMStringList {
  constructor() { throw new TypeError('Illegal constructor'); }
  get length() { return this._list.length; }
  item(i) { i = i >>> 0; return i < this._list.length ? this._list[i] : null; }
  contains(s) { return this._list.indexOf(String(s)) >= 0; }
  [Symbol.iterator]() { return this._list[Symbol.iterator](); }
}
var idbDatabases = new Map();  // name: { name, version, stores, connections, txs, queue }
class IDBDatabase extends EventTarget {
  constructor(key, data) {
    if (key !== idbKey) throw new TypeError('Illegal constructor');
    super();
    Object.defineProperties(this, { _data: { value: data }, _version: { value: data.version, writable: true }, _closePending: { value: false, writable: true },
      _closed: { value: false, writable: true }, _upgradeTx: { value: null, writable: true } });
    this.onabort = null; this.onclose = null; this.onerror = null; this.onversionchange = null;
    data.connections.push(this);
  }
  get name() { return this._data.name; }
  get version() { return this._version; }
  get objectStoreNames() { return stringList(Array.from(this._data.stores.keys())); }
  createObjectStore(name, options) {
    var tx = upgradeOf(this, 'createObjectStore');
    name = String(name);
    var keyPath = keyPathOption(options && options.keyPath), auto = !!(options && options.autoIncrement);
    if (keyPath !== null && !validKeyPath(keyPath)) throw idbFail('createObjectStore', 'IDBDatabase', 'The keyPath option is not a valid key path.', 'SyntaxError');
    if (this._data.stores.has(name)) throw idbFail('createObjectStore', 'IDBDatabase', 'An object store with the specified name already exists.', 'ConstraintError');
    if (auto && (keyPath === '' || Array.isArray(keyPath))) throw idbFail('createObjectStore', 'IDBDatabase', 'The autoIncrement option was set but the keyPath option was empty or an array.', 'InvalidAccessError');
    var sd = storeData(name, keyPath, auto);
    this._data.stores.set(name, sd);
    return tx.objectStore(name);
  }
  deleteObjectStore(name) {
    var tx = upgradeOf(this, 'deleteObjectStore');
    name = String(name);
    var sd = this._data.stores.get(name);
    if (!sd) throw idbFail('deleteObjectStore', 'IDBDatabase', 'The specified object store was not found.', 'NotFoundError');
    this._data.stores.delete(name);
    var handle = tx._stores.get(sd);
    if (handle) { handle._deleted = true; for (var ix of handle._indexes.values()) ix._deleted = true; }
  }
  transaction(storeNames, mode, options) {
    if (this._upgradeTx && this._upgradeTx._state !== 'finished') throw idbFail('transaction', 'IDBDatabase', 'A version change transaction is running.', 'InvalidStateError');
    if (this._closePending) throw idbFail('transaction', 'IDBDatabase', 'The database connection is closing.', 'InvalidStateError');
    var names = typeof storeNames === 'string' ? [storeNames] : Array.from(storeNames, String);
    names = names.filter(function (n, i) { return names.indexOf(n) === i; }).sort();
    for (var n of names) if (!this._data.stores.has(n)) throw idbFail('transaction', 'IDBDatabase', 'One of the specified object stores was not found.', 'NotFoundError');
    if (!names.length) throw idbFail('transaction', 'IDBDatabase', 'The storeNames parameter was empty.', 'InvalidAccessError');
    mode = mode === undefined ? 'readonly' : String(mode);
    if (mode !== 'readonly' && mode !== 'readwrite') throw new TypeError("Failed to execute 'transaction' on 'IDBDatabase': The provided value '" + mode + "' is not a valid enum value of type IDBTransactionMode.");
    var durability = options && options.durability !== undefined ? String(options.durability) : 'default';
    if (['default', 'strict', 'relaxed'].indexOf(durability) < 0) throw new TypeError("Failed to execute 'transaction' on 'IDBDatabase': The provided value '" + durability + "' is not a valid enum value of type IDBTransactionDurability.");
    var tx = new IDBTransaction(idbKey, this, names, mode, durability);
    activate(tx);
    this._data.txs.push(tx);
    startTransactions(this._data);
    return tx;
  }
  close() { this._closePending = true; closeIfDone(this); }
  _parentFor() { return null; }
}
function upgradeOf(db, what) {
  var tx = db._upgradeTx;
  if (!tx || tx._state === 'finished') throw idbFail(what, 'IDBDatabase', 'The database is not running a version change transaction.', 'InvalidStateError');
  if (!tx._active) throw idbFail(what, 'IDBDatabase', 'The transaction is not active.', 'TransactionInactiveError');
  return tx;
}
// a connection closes once asked to and its transactions are done; an upgrade or a deletion may be waiting for that
function closeIfDone(db) {
  if (db._closed || !db._closePending) return;
  if (db._data.txs.some(function (t) { return t._db === db && t._state !== 'finished'; })) return;
  db._closed = true;
  db._data.connections = db._data.connections.filter(function (c) { return c !== db; });
  var waiting = db._data.waitingForClose;
  if (waiting && !db._data.connections.length) { db._data.waitingForClose = null; waiting(); }
}
)JS"
R"JS(
// -- object stores (4.5) and indexes (4.6)
function countArg(count, what, iface) {
  if (count === undefined) return 0;
  count = Number(count);
  if (!isFinite(count) || count < 0 || count > 4294967295) throw new TypeError("Failed to execute '" + what + "' on '" + iface + "': Value is outside the 'unsigned long' value range.");
  return Math.floor(count);
}
function directionArg(d, what, iface) {
  d = d === undefined ? 'next' : String(d);
  if (['next', 'nextunique', 'prev', 'prevunique'].indexOf(d) < 0) throw new TypeError("Failed to execute '" + what + "' on '" + iface + "': The provided value '" + d + "' is not a valid enum value of type IDBCursorDirection.");
  return d;
}
// what get, getAll, count and the cursors read: the records of a store, or an index's [index key, primary key, record]
function storeRows(sd, range) { return sd.records.filter(function (r) { return rangeHas(range, r.k); }).map(function (r) { return { k: r.k, p: r.k, r: r }; }); }
function indexRows(sd, ix, range) {
  return ix.entries.filter(function (e) { return rangeHas(range, e.k); }).map(function (e) { return { k: e.k, p: e.p, r: sd.records[findRecord(sd, e.p)] }; });
}
class IDBObjectStore {
  constructor(key, tx, data) {
    if (key !== idbKey) throw new TypeError('Illegal constructor');
    Object.defineProperties(this, { _tx: { value: tx }, _data: { value: data }, _deleted: { value: false, writable: true }, _indexes: { value: new Map() } });
  }
  get name() { return this._data.name; }
  set name(v) {
    v = String(v);
    var tx = this._tx;
    if (tx._mode !== 'versionchange' || this._deleted) throw idbError('InvalidStateError', "Failed to set the 'name' property on 'IDBObjectStore': The object store cannot be renamed now.");
    if (!tx._active) throw idbError('TransactionInactiveError', "Failed to set the 'name' property on 'IDBObjectStore': The transaction is not active.");
    if (v === this._data.name) return;
    var stores = tx._db._data.stores;
    if (stores.has(v)) throw idbError('ConstraintError', "Failed to set the 'name' property on 'IDBObjectStore': An object store with the specified name already exists.");
    stores.delete(this._data.name);
    this._data.name = v;
    stores.set(v, this._data);
  }
  get keyPath() { var p = this._data.keyPath; return Array.isArray(p) ? p.slice() : p; }
  get indexNames() { return stringList(Array.from(this._data.indexes.keys())); }
  get transaction() { return this._tx; }
  get autoIncrement() { return this._data.autoIncrement; }
  put(value, key) { return writeRecord(this, value, key, key !== undefined, false, 'put'); }
  add(value, key) { return writeRecord(this, value, key, key !== undefined, true, 'add'); }
  delete(query) {
    checkWritable(this, 'delete');
    var range = toRange(query, false, 'delete', 'IDBObjectStore'), sd = this._data;
    return txRequest(this._tx, this, function () { deleteRange(sd, range); return undefined; });
  }
  clear() {
    checkWritable(this, 'clear');
    var sd = this._data;
    return txRequest(this._tx, this, function () { sd.records = []; for (var ix of sd.indexes.values()) ix.entries = []; return undefined; });
  }
  get(query) { checkUsable(this, 'get'); return readRows(this, toRange(query, false, 'get', 'IDBObjectStore'), 'value'); }
  getKey(query) { checkUsable(this, 'getKey'); return readRows(this, toRange(query, false, 'getKey', 'IDBObjectStore'), 'key'); }
  getAll(query, count) { checkUsable(this, 'getAll'); return readRows(this, toRange(query, true, 'getAll', 'IDBObjectStore'), 'values', countArg(count, 'getAll', 'IDBObjectStore')); }
  getAllKeys(query, count) { checkUsable(this, 'getAllKeys'); return readRows(this, toRange(query, true, 'getAllKeys', 'IDBObjectStore'), 'keys', countArg(count, 'getAllKeys', 'IDBObjectStore')); }
  count(query) { checkUsable(this, 'count'); return readRows(this, toRange(query, true, 'count', 'IDBObjectStore'), 'count'); }
  openCursor(query, direction) { return openCursor(this, query, direction, false, 'openCursor'); }
  openKeyCursor(query, direction) { return openCursor(this, query, direction, true, 'openKeyCursor'); }
  createIndex(name, keyPath, options) {
    var tx = this._tx;
    if (tx._mode !== 'versionchange') throw idbFail('createIndex', 'IDBObjectStore', 'The database is not running a version change transaction.', 'InvalidStateError');
    if (this._deleted) throw idbFail('createIndex', 'IDBObjectStore', 'The object store has been deleted.', 'InvalidStateError');
    if (!tx._active) throw idbFail('createIndex', 'IDBObjectStore', 'The transaction is not active.', 'TransactionInactiveError');
    name = String(name);
    var sd = this._data;
    if (sd.indexes.has(name)) throw idbFail('createIndex', 'IDBObjectStore', "An index with the specified name already exists.", 'ConstraintError');
    keyPath = keyPathOption(keyPath);
    if (keyPath === null || !validKeyPath(keyPath)) throw idbFail('createIndex', 'IDBObjectStore', 'The keyPath argument contains an invalid key path.', 'SyntaxError');
    var unique = !!(options && options.unique), multiEntry = !!(options && options.multiEntry);
    if (multiEntry && Array.isArray(keyPath)) throw idbFail('createIndex', 'IDBObjectStore', 'The keyPath argument was an array and the multiEntry option is true.', 'InvalidAccessError');
    var ix = indexData(name, keyPath, unique, multiEntry), clash = false;
    for (var r of sd.records) {
      var keys = indexKeys(ix, r.v);
      if (unique && keys.some(function (k) { return ix.entries.some(function (e) { return compareKeys(e.k, k) === 0; }); })) clash = true;
      addIndexEntries(ix, keys, r.k);
    }
    sd.indexes.set(name, ix);
    if (clash) setTimeout(function () { abortTx(tx, idbError('ConstraintError', "Unable to add key to index '" + name + "': at least one key does not satisfy the uniqueness requirements.")); }, 0);
    return this.index(name);
  }
  index(name) {
    if (this._deleted) throw idbFail('index', 'IDBObjectStore', 'The object store has been deleted.', 'InvalidStateError');
    if (this._tx._state === 'finished') throw idbFail('index', 'IDBObjectStore', 'The transaction has finished.', 'InvalidStateError');
    var ix = this._data.indexes.get(String(name));
    if (!ix) throw idbFail('index', 'IDBObjectStore', 'The specified index was not found.', 'NotFoundError');
    if (!this._indexes.has(ix)) this._indexes.set(ix, new IDBIndex(idbKey, this, ix));
    return this._indexes.get(ix);
  }
  deleteIndex(name) {
    var tx = this._tx;
    if (tx._mode !== 'versionchange') throw idbFail('deleteIndex', 'IDBObjectStore', 'The database is not running a version change transaction.', 'InvalidStateError');
    if (this._deleted) throw idbFail('deleteIndex', 'IDBObjectStore', 'The object store has been deleted.', 'InvalidStateError');
    if (!tx._active) throw idbFail('deleteIndex', 'IDBObjectStore', 'The transaction is not active.', 'TransactionInactiveError');
    var ix = this._data.indexes.get(String(name));
    if (!ix) throw idbFail('deleteIndex', 'IDBObjectStore', 'The specified index was not found.', 'NotFoundError');
    this._data.indexes.delete(ix.name);
    var handle = this._indexes.get(ix);
    if (handle) handle._deleted = true;
  }
}
function writeRecord(store, value, key, keyGiven, noOverwrite, what) {
  checkWritable(store, what);
  var sd = store._data, k;
  if (sd.keyPath !== null && keyGiven) throw idbFail(what, 'IDBObjectStore', 'The object store uses in-line keys and the key parameter was provided.', 'DataError');
  if (sd.keyPath === null && !sd.autoIncrement && !keyGiven) throw idbFail(what, 'IDBObjectStore', 'The object store uses out-of-line keys and has no key generator and the key parameter was not provided.', 'DataError');
  if (keyGiven) k = requireKey(key, what, 'IDBObjectStore');
  var tx = store._tx, clone;
  tx._active = false;  // (cloning runs no script of the page against the transaction)
  try { clone = structuredCopy(value, []); } finally { tx._active = true; }
  if (sd.keyPath !== null) {
    var v = evaluateKeyPath(clone, sd.keyPath);
    if (v !== NOKEY) {
      k = toKey(v);
      if (k === NOKEY) throw idbFail(what, 'IDBObjectStore', "Evaluating the object store's key path yielded a value that is not a valid key.", 'DataError');
    } else if (!sd.autoIncrement) {
      throw idbFail(what, 'IDBObjectStore', "Evaluating the object store's key path did not yield a value.", 'DataError');
    } else if (!canInject(clone, sd.keyPath)) {
      throw idbFail(what, 'IDBObjectStore', "A generated key could not be inserted into the value.", 'DataError');
    }
  }
  return txRequest(tx, store, function () { return fromKey(storeRecord(sd, clone, k, noOverwrite)); });
}
function readRows(handle, range, want, count) {
  var isIndex = handle instanceof IDBIndex, sd = isIndex ? handle._store._data : handle._data, ix = isIndex ? handle._data : null;
  var tx = isIndex ? handle._store._tx : handle._tx;
  return txRequest(tx, handle, function () {
    var rows = isIndex ? indexRows(sd, ix, range) : storeRows(sd, range);
    if (want === 'count') return rows.length;
    if (want === 'value') return rows.length ? structuredCopy(rows[0].r.v, []) : undefined;
    if (want === 'key') return rows.length ? fromKey(rows[0].p) : undefined;
    if (count) rows = rows.slice(0, count);
    return rows.map(function (row) { return want === 'values' ? structuredCopy(row.r.v, []) : fromKey(row.p); });
  });
}
class IDBIndex {
  constructor(key, store, data) {
    if (key !== idbKey) throw new TypeError('Illegal constructor');
    Object.defineProperties(this, { _store: { value: store }, _data: { value: data }, _deleted: { value: false, writable: true } });
  }
  get name() { return this._data.name; }
  set name(v) {
    v = String(v);
    var tx = this._store._tx, ixs = this._store._data.indexes;
    if (tx._mode !== 'versionchange' || this._deleted) throw idbError('InvalidStateError', "Failed to set the 'name' property on 'IDBIndex': The index cannot be renamed now.");
    if (!tx._active) throw idbError('TransactionInactiveError', "Failed to set the 'name' property on 'IDBIndex': The transaction is not active.");
    if (v === this._data.name) return;
    if (ixs.has(v)) throw idbError('ConstraintError', "Failed to set the 'name' property on 'IDBIndex': An index with the specified name already exists.");
    ixs.delete(this._data.name);
    this._data.name = v;
    ixs.set(v, this._data);
  }
  get objectStore() { return this._store; }
  get keyPath() { var p = this._data.keyPath; return Array.isArray(p) ? p.slice() : p; }
  get multiEntry() { return this._data.multiEntry; }
  get unique() { return this._data.unique; }
  get(query) { checkUsable(this, 'get'); return readRows(this, toRange(query, false, 'get', 'IDBIndex'), 'value'); }
  getKey(query) { checkUsable(this, 'getKey'); return readRows(this, toRange(query, false, 'getKey', 'IDBIndex'), 'key'); }
  getAll(query, count) { checkUsable(this, 'getAll'); return readRows(this, toRange(query, true, 'getAll', 'IDBIndex'), 'values', countArg(count, 'getAll', 'IDBIndex')); }
  getAllKeys(query, count) { checkUsable(this, 'getAllKeys'); return readRows(this, toRange(query, true, 'getAllKeys', 'IDBIndex'), 'keys', countArg(count, 'getAllKeys', 'IDBIndex')); }
  count(query) { checkUsable(this, 'count'); return readRows(this, toRange(query, true, 'count', 'IDBIndex'), 'count'); }
  openCursor(query, direction) { return openCursor(this, query, direction, false, 'openCursor'); }
  openKeyCursor(query, direction) { return openCursor(this, query, direction, true, 'openKeyCursor'); }
}
)JS"
R"JS(
// -- cursors (4.7): a position in a store or an index, moved by iterating (5.? "iterate a cursor")
class IDBCursor {
  constructor(key, source, direction, keyOnly, range, req) {
    if (key !== idbKey) throw new TypeError('Illegal constructor');
    Object.defineProperties(this, { _source: { value: source }, _direction: { value: direction }, _keyOnly: { value: keyOnly }, _range: { value: range },
      _req: { value: req }, _key: { value: undefined, writable: true }, _pk: { value: undefined, writable: true }, _value: { value: undefined, writable: true },
      _got: { value: false, writable: true } });
  }
  get source() { return this._source; }
  get direction() { return this._direction; }
  get key() { return this._key === undefined ? undefined : fromKey(this._key); }
  get primaryKey() { return this._pk === undefined ? undefined : fromKey(this._pk); }
  get request() { return this._req; }
  advance(count) {
    count = Number(count);
    if (!isFinite(count) || count < 0 || count > 4294967295) throw new TypeError("Failed to execute 'advance' on 'IDBCursor': Value is outside the 'unsigned long' value range.");
    count = Math.floor(count);
    if (count === 0) throw new TypeError("Failed to execute 'advance' on 'IDBCursor': A count argument with value 0 (zero) was supplied, must be greater than 0.");
    cursorCheck(this, 'advance');
    cursorMove(this, count, undefined, undefined);
  }
  continue(key) {
    cursorCheck(this, 'continue');
    var k;
    if (key !== undefined) {
      k = requireKey(key, 'continue', 'IDBCursor');
      var c = compareKeys(k, this._key), fwd = this._direction === 'next' || this._direction === 'nextunique';
      if (fwd ? c <= 0 : c >= 0) throw idbFail('continue', 'IDBCursor', 'The parameter is ' + (fwd ? 'less' : 'greater') + ' than or equal to this cursor’s position.', 'DataError');
    }
    cursorMove(this, 1, k, undefined);
  }
  continuePrimaryKey(key, primaryKey) {
    cursorCheck(this, 'continuePrimaryKey');
    if (!(this._source instanceof IDBIndex)) throw idbFail('continuePrimaryKey', 'IDBCursor', "The cursor's source is not an index.", 'InvalidAccessError');
    if (this._direction !== 'next' && this._direction !== 'prev') throw idbFail('continuePrimaryKey', 'IDBCursor', "The cursor's direction is not 'next' or 'prev'.", 'InvalidAccessError');
    var k = requireKey(key, 'continuePrimaryKey', 'IDBCursor'), p = requireKey(primaryKey, 'continuePrimaryKey', 'IDBCursor');
    var c = compareKeys(k, this._key), fwd = this._direction === 'next';
    if (fwd ? c < 0 || (c === 0 && compareKeys(p, this._pk) <= 0) : c > 0 || (c === 0 && compareKeys(p, this._pk) >= 0))
      throw idbFail('continuePrimaryKey', 'IDBCursor', "The parameter is not beyond this cursor's position.", 'DataError');
    cursorMove(this, 1, k, p);
  }
  update(value) {
    var store = cursorStore(this);
    cursorWriteCheck(this, 'update');
    var sd = store._data, clone, pk = this._pk, tx = store._tx;
    tx._active = false;
    try { clone = structuredCopy(value, []); } finally { tx._active = true; }
    if (sd.keyPath !== null) {
      var k = keyFromPath(clone, sd.keyPath);
      if (k === NOKEY || compareKeys(k, pk) !== 0) throw idbFail('update', 'IDBCursor', "The effective object store of this cursor uses in-line keys and evaluating the key path of the value parameter results in a different value than the cursor's effective key.", 'DataError');
    }
    return txRequest(tx, this, function () { return fromKey(storeRecord(sd, clone, pk, false)); });
  }
  delete() {
    var store = cursorStore(this);
    cursorWriteCheck(this, 'delete');
    var sd = store._data, pk = this._pk;
    return txRequest(store._tx, this, function () { deleteRange(sd, new IDBKeyRange(idbKey, pk, pk, false, false)); return undefined; });
  }
}
class IDBCursorWithValue extends IDBCursor {
  get value() { return this._value; }
}
function cursorStore(cursor) { return cursor._source instanceof IDBIndex ? cursor._source._store : cursor._source; }
function cursorCheck(cursor, what) {
  var store = cursorStore(cursor), tx = store._tx;
  if (tx._state === 'finished' || !tx._active) throw idbFail(what, 'IDBCursor', 'The transaction is not active.', 'TransactionInactiveError');
  if (store._deleted || cursor._source._deleted) throw idbFail(what, 'IDBCursor', "The cursor's source or effective object store has been deleted.", 'InvalidStateError');
  if (!cursor._got) throw idbFail(what, 'IDBCursor', 'The cursor is being iterated or has iterated past its end.', 'InvalidStateError');
}
function cursorWriteCheck(cursor, what) {
  var store = cursorStore(cursor), tx = store._tx;
  if (tx._state === 'finished' || !tx._active) throw idbFail(what, 'IDBCursor', 'The transaction is not active.', 'TransactionInactiveError');
  if (tx._mode === 'readonly') throw idbFail(what, 'IDBCursor', 'The record may not be ' + (what === 'update' ? 'updated' : 'deleted') + ' inside a read-only transaction.', 'ReadOnlyError');
  if (store._deleted || cursor._source._deleted) throw idbFail(what, 'IDBCursor', "The cursor's source or effective object store has been deleted.", 'InvalidStateError');
  if (!cursor._got || cursor._keyOnly) throw idbFail(what, 'IDBCursor', "The cursor is being iterated or has iterated past its end, or it is a key cursor.", 'InvalidStateError');
}
function cursorMove(cursor, count, key, primaryKey) {
  cursor._got = false;
  cursor._req._done = false;
  txRequest(cursorStore(cursor)._tx, cursor._source, function () { return iterate(cursor, count, key, primaryKey); }, cursor._req);
}
// iterate a cursor: the next row in its direction past its position (and at or past key, [key, primaryKey]), count times
function iterate(cursor, count, key, primaryKey) {
  var src = cursor._source, isIndex = src instanceof IDBIndex, sd = cursorStore(cursor)._data;
  var rows = isIndex ? indexRows(sd, src._data, cursor._range) : storeRows(sd, cursor._range);
  var dir = cursor._direction, fwd = dir === 'next' || dir === 'nextunique', unique = dir === 'nextunique' || dir === 'prevunique';
  var pos = cursor._key, opos = cursor._pk, found = null;
  for (var step = 0; step < count; step++) {
    found = null;
    var ordered = fwd ? rows : rows.slice().reverse();
    for (var i = 0; i < ordered.length; i++) {
      var row = ordered[i];
      if (key !== undefined) {
        var ck = compareKeys(row.k, key);
        if (fwd ? ck < 0 : ck > 0) continue;
        if (primaryKey !== undefined && ck === 0 && (fwd ? compareKeys(row.p, primaryKey) < 0 : compareKeys(row.p, primaryKey) > 0)) continue;
      }
      if (pos !== undefined) {
        var c = compareKeys(row.k, pos);
        if (unique || !isIndex ? (fwd ? c <= 0 : c >= 0) : (fwd ? c < 0 || (c === 0 && compareKeys(row.p, opos) <= 0) : c > 0 || (c === 0 && compareKeys(row.p, opos) >= 0))) continue;
      }
      found = row;
      if (dir === 'prevunique') {  // the first record of that key, the one with the lowest primary key
        var j = rows.indexOf(row);
        while (j > 0 && compareKeys(rows[j - 1].k, row.k) === 0) j--;
        found = rows[j];
      }
      break;
    }
    if (!found) break;
    pos = found.k;
    opos = found.p;
    key = primaryKey = undefined;
  }
  if (!found) { cursor._key = cursor._pk = cursor._value = undefined; return null; }
  cursor._key = found.k;
  cursor._pk = found.p;
  cursor._value = cursor._keyOnly ? undefined : structuredCopy(found.r.v, []);
  cursor._got = true;
  return cursor;
}
function openCursor(handle, query, direction, keyOnly, what) {
  var iface = handle instanceof IDBIndex ? 'IDBIndex' : 'IDBObjectStore';
  checkUsable(handle, what);
  var range = toRange(query, true, what, iface);
  direction = directionArg(direction, what, iface);
  var tx = handle instanceof IDBIndex ? handle._store._tx : handle._tx, req = new IDBRequest(idbKey, handle, tx);
  var cursor = new (keyOnly ? IDBCursor : IDBCursorWithValue)(idbKey, handle, direction, keyOnly, range, req);
  return txRequest(tx, handle, function () { return iterate(cursor, 1, undefined, undefined); }, req);
}

// -- the factory (4.4): opening (5.1), upgrading (5.4) and deleting (5.2) databases, one request at a time per name
function databaseNamed(name) {
  var data = idbDatabases.get(name);
  if (!data) idbDatabases.set(name, data = { name: name, version: 0, stores: new Map(), connections: [], txs: [], queue: [], waitingForClose: null });
  return data;
}
function enqueueForName(name, run) {  // the connection queue: run(done) when the requests before it are done
  var data = databaseNamed(name);
  data.queue.push(run);
  if (data.queue.length === 1) setTimeout(function () { run(nextInQueue.bind(null, data)); }, 0);
}
function nextInQueue(data) {
  data.queue.shift();
  if (data.queue.length) { var run = data.queue[0]; setTimeout(function () { run(nextInQueue.bind(null, data)); }, 0); }
}
// fire versionchange at the open connections, then blocked at the request if any stay open; go on once they close
function closeOthers(data, req, oldVersion, newVersion, then) {
  for (var c of data.connections.slice()) if (!c._closePending) browserDispatch(c, new IDBVersionChangeEvent('versionchange', { oldVersion: oldVersion, newVersion: newVersion }));
  if (!data.connections.length) { then(); return; }
  if (data.connections.some(function (c) { return !c._closePending; })) browserDispatch(req, new IDBVersionChangeEvent('blocked', { oldVersion: oldVersion, newVersion: newVersion }));
  data.waitingForClose = then;
}
function openDatabase(req, name, version, done) {
  var data = databaseNamed(name), created = data.version === 0;
  if (version === undefined) version = data.version || 1;
  if (data.version > version) {
    settleRequest(req, undefined, idbError('VersionError', 'The requested version (' + version + ') is less than the existing version (' + data.version + ').'));
    browserDispatch(req, new Event('error', { bubbles: true, cancelable: true }));
    done();
    return;
  }
  if (data.version === version) {
    settleRequest(req, new IDBDatabase(idbKey, data), null);
    browserDispatch(req, new Event('success'));
    done();
    return;
  }
  closeOthers(data, req, data.version, version, function () {
    var conn = new IDBDatabase(idbKey, data), old = data.version, tx = new IDBTransaction(idbKey, conn, [], 'versionchange');
    tx._saved = { stores: new Map(data.stores), snaps: Array.from(data.stores.values(), snapshotStore) };
    tx._started = true;
    conn._upgradeTx = tx;
    conn._version = data.version = version;
    data.txs.push(tx);
    settleRequest(req, conn, null);
    req._tx = tx;
    tx._onFinish = function (aborted) {
      conn._upgradeTx = null;
      req._tx = null;
      if (aborted) {
        data.version = old;
        conn._version = old;
        conn._closePending = conn._closed = true;
        data.connections = data.connections.filter(function (c) { return c !== conn; });
        if (created) idbDatabases.delete(name);
        settleRequest(req, undefined, idbError('AbortError', 'Version change transaction was aborted in upgradeneeded event handler.'));
        browserDispatch(req, new Event('error', { bubbles: true, cancelable: true }));
      } else {
        browserDispatch(req, new Event('success'));
      }
      done();
    };
    var e = new IDBVersionChangeEvent('upgradeneeded', { oldVersion: old, newVersion: version });
    activate(tx);
    browserDispatch(req, e);
    if (listenerThrew.has(e)) abortTx(tx, idbError('AbortError', 'Uncaught exception in an event handler.'));
    pumpTx(tx);
  });
}
function idbAllowed(what) {
  if (location.protocol === 'data:' || opaqueOrigin || location.origin === 'null' && location.protocol !== 'file:')
    throw idbFail(what, 'IDBFactory', 'access to the Indexed Database API is denied in this context.', 'SecurityError');
}
class IDBFactory {
  constructor(key) { if (key !== idbKey) throw new TypeError('Illegal constructor'); }
  open(name, version) {
    if (arguments.length < 1) throw new TypeError("Failed to execute 'open' on 'IDBFactory': 1 argument required, but only 0 present.");
    name = String(name);
    if (version !== undefined) {
      version = Number(version);
      if (!isFinite(version) || version < 0 || version > 9007199254740991) throw new TypeError("Failed to execute 'open' on 'IDBFactory': Value is outside the 'unsigned long long' value range.");
      version = Math.floor(version);
      if (version === 0) throw new TypeError("Failed to execute 'open' on 'IDBFactory': The version provided must not be 0.");
    }
    idbAllowed('open');
    var req = new IDBOpenDBRequest(idbKey);
    enqueueForName(name, function (done) { openDatabase(req, name, version, done); });
    return req;
  }
  deleteDatabase(name) {
    if (arguments.length < 1) throw new TypeError("Failed to execute 'deleteDatabase' on 'IDBFactory': 1 argument required, but only 0 present.");
    name = String(name);
    idbAllowed('deleteDatabase');
    var req = new IDBOpenDBRequest(idbKey);
    enqueueForName(name, function (done) {
      var data = databaseNamed(name), old = data.version;
      closeOthers(data, req, old, null, function () {
        idbDatabases.delete(name);
        settleRequest(req, undefined, null);
        browserDispatch(req, new IDBVersionChangeEvent('success', { oldVersion: old, newVersion: null }));
        done();
      });
    });
    return req;
  }
  databases() {
    try { idbAllowed('databases'); } catch (e) { return Promise.reject(e); }
    var list = [];
    for (var d of idbDatabases.values()) if (d.version > 0) list.push({ name: d.name, version: d.version });
    return Promise.resolve(list);
  }
  cmp(first, second) {
    if (arguments.length < 2) throw new TypeError("Failed to execute 'cmp' on 'IDBFactory': 2 arguments required, but only " + arguments.length + ' present.');
    return compareKeys(requireKey(first, 'cmp', 'IDBFactory'), requireKey(second, 'cmp', 'IDBFactory'));
  }
}
var indexedDBFactory = new IDBFactory(idbKey);
Object.defineProperty(G, 'indexedDB', { get: function () { return indexedDBFactory; }, enumerable: true, configurable: true });
[['IDBFactory', IDBFactory], ['IDBDatabase', IDBDatabase], ['IDBTransaction', IDBTransaction], ['IDBObjectStore', IDBObjectStore], ['IDBIndex', IDBIndex],
 ['IDBCursor', IDBCursor], ['IDBCursorWithValue', IDBCursorWithValue], ['IDBKeyRange', IDBKeyRange], ['IDBRequest', IDBRequest],
 ['IDBOpenDBRequest', IDBOpenDBRequest], ['IDBVersionChangeEvent', IDBVersionChangeEvent], ['DOMStringList', DOMStringList]].forEach(function (e) {
  Object.defineProperty(e[1].prototype, Symbol.toStringTag, { value: e[0], configurable: true });
  Object.defineProperty(G, e[0], { value: e[1], writable: true, configurable: true });
});
)JS"
R"JS(
// ---- The details element (HTML 4.11.1): when its open attribute comes or goes, a toggle event in a task, one for a run
// of changes, which keeps the first old state; opening one of a name group closes the others in its tree
var detailsToggles = new Map();
G.__detailsHook(function (el, wasOpen) {
  var newState = wasOpen ? 'closed' : 'open', task = detailsToggles.get(el);
  if (task) task.newState = newState;
  else {
    task = { oldState: wasOpen ? 'open' : 'closed', newState: newState };
    detailsToggles.set(el, task);
    setTimeout(function () {
      detailsToggles.delete(el);
      browserDispatch(el, new ToggleEvent('toggle', { oldState: task.oldState, newState: task.newState }));
    }, 0);
  }
  var name = el.getAttribute('name');
  if (wasOpen || !name) return;
  var root = el.getRootNode(), others = root.querySelectorAll ? root.querySelectorAll('details[open]') : [];
  for (var i = 0; i < others.length; i++)
    if (others[i] !== el && others[i].getAttribute('name') === name) others[i].removeAttribute('open');
});
delete G.__detailsHook;
// ---- Fullscreen (WHATWG Fullscreen): one element at a time, which the page then shows alone over a black backdrop
// while the window covers the screen. (No user activation is asked for: nothing records it yet.)
var fullscreenEl = null, fullscreenNative = G.__fullscreen;
G.__fullscreenHook(function () { leaveFullscreen(); });  // the user left (Esc), or the element left the tree
delete G.__fullscreen; delete G.__fullscreenHook;
var featureAllowed = G.__featureAllowed; delete G.__featureAllowed;
function fullscreenEvent(target, type) { browserDispatch(target, new Event(type, { bubbles: true, composed: true })); }
// fully exit fullscreen: the element is no longer shown alone; fullscreenchange at it, or at the document when it
// left the tree, in a task
function leaveFullscreen(then) {
  var el = fullscreenEl;
  if (!el) return false;
  fullscreenEl = null;
  fullscreenNative(null);
  setTimeout(function () { fullscreenEvent(el.isConnected ? el : document, 'fullscreenchange'); if (then) then(); }, 0);
  return true;
}
Element.prototype.requestFullscreen = function requestFullscreen(options) {
  var el = this;
  return new Promise(function (resolve, reject) {
    var ui = options && options.navigationUI !== undefined ? String(options.navigationUI) : 'auto';
    if (['auto', 'show', 'hide'].indexOf(ui) < 0) throw new TypeError("Failed to execute 'requestFullscreen' on 'Element': The provided value '" + ui + "' is not a valid enum value of type FullscreenNavigationUI.");
    // the fullscreen element ready check: in this document, an HTML element (or svg, or math), not a dialog
    var ready = el.isConnected && el.ownerDocument === document && el.localName !== 'dialog' && featureAllowed('fullscreen') &&
                (el.namespaceURI === 'http://www.w3.org/1999/xhtml' || el.localName === 'svg' || el.localName === 'math');
    setTimeout(function () {
      if (!ready) {
        fullscreenEvent(el.isConnected ? el : document, 'fullscreenerror');
        reject(new TypeError("Failed to execute 'requestFullscreen' on 'Element': Fullscreen request denied."));
        return;
      }
      if (fullscreenEl !== el) {
        fullscreenEl = el;
        fullscreenNative(el);
        fullscreenEvent(el, 'fullscreenchange');
      }
      resolve();
    }, 0);
  });
};
Document.prototype.exitFullscreen = function exitFullscreen() {
  return new Promise(function (resolve, reject) {
    if (!leaveFullscreen(resolve)) reject(new TypeError("Failed to execute 'exitFullscreen' on 'Document': Document not active"));
  });
};
// what a document or shadow root reports: the fullscreen element, or the shadow host in its tree that holds it
function fullscreenIn(root) {
  for (var el = fullscreenEl; el; el = el.getRootNode().host) if (el.getRootNode() === root) return el;
  return null;
}
Object.defineProperty(Document.prototype, 'fullscreenElement', { get: function () { return fullscreenIn(this); }, enumerable: true, configurable: true });
Object.defineProperty(ShadowRoot.prototype, 'fullscreenElement', { get: function () { return fullscreenIn(this); }, enumerable: true, configurable: true });
// (the permissions policy lets it: the frames it is in allow fullscreen)
Object.defineProperty(Document.prototype, 'fullscreenEnabled', { get: function () { return featureAllowed('fullscreen'); }, enumerable: true, configurable: true });
Object.defineProperty(Document.prototype, 'fullscreen', { get: function () { return fullscreenEl !== null; }, enumerable: true, configurable: true });
)JS"
R"JS(
// ---- Media Capabilities (W3C): whether a configuration can be decoded, from what the players take. Encoding (no
// MediaRecorder or WebRTC here) never can.
var capsKey = {};
function capsMime(contentType, kind) {  // a valid audio or video MIME type (2.1.4): one codec, named when not implied
  var parts = String(contentType).split(';').map(function (x) { return x.trim(); }), essence = parts[0].toLowerCase(), m = /^([a-z]+)\/[a-z0-9.+-]+$/.exec(essence);
  if (!m || (m[1] !== kind && m[1] !== 'application')) return false;
  var params = parts.slice(1).filter(function (x) { return x; });
  if (params.length !== 1) return false;
  var eq = params[0].indexOf('='), name = params[0].slice(0, eq).trim().toLowerCase(), value = params[0].slice(eq + 1).trim().replace(/^"|"$/g, '');
  return eq > 0 && name === 'codecs' && value !== '' && value.indexOf(',') < 0;
}
function capsCheck(config, what, types) {
  var fail = function (m) { throw new TypeError("Failed to execute '" + what + "' on 'MediaCapabilities': " + m); };
  if (!config || typeof config !== 'object') fail('parameter 1 is not of type \'' + (what === 'decodingInfo' ? 'MediaDecodingConfiguration' : 'MediaEncodingConfiguration') + "'.");
  if (config.type === undefined) fail("required member type is undefined.");
  if (types.indexOf(String(config.type)) < 0) fail("The provided value '" + config.type + "' is not a valid enum value of type " + (what === 'decodingInfo' ? 'MediaDecodingType' : 'MediaEncodingType') + '.');
  if (!config.video && !config.audio) fail('The configuration dictionary has neither audio nor video config specified.');
  if (config.video) {
    ['contentType', 'width', 'height', 'bitrate', 'framerate'].forEach(function (k) { if (config.video[k] === undefined) fail('required member ' + k + ' is undefined.'); });
    var fr = Number(config.video.framerate);
    if (!isFinite(fr) || fr <= 0) fail('The framerate is not a positive finite number.');
    if (!capsMime(config.video.contentType, 'video')) fail("The provided value '" + config.video.contentType + "' is not a valid video MIME type.");
  }
  if (config.audio) {
    if (config.audio.contentType === undefined) fail('required member contentType is undefined.');
    if (!capsMime(config.audio.contentType, 'audio')) fail("The provided value '" + config.audio.contentType + "' is not a valid audio MIME type.");
  }
}
class MediaCapabilities {
  constructor(key) { if (key !== capsKey) throw new TypeError('Illegal constructor'); }
  decodingInfo(config) {
    try { capsCheck(config, 'decodingInfo', ['file', 'media-source', 'webrtc']); } catch (e) { return Promise.reject(e); }
    var type = String(config.type), can = function (c) {
      if (!c) return true;
      if (type === 'media-source') return MediaSource.isTypeSupported(c.contentType);
      return type === 'file' && document.createElement('video').canPlayType(c.contentType) !== '';
    };
    var supported = !config.keySystemConfiguration && can(config.video) && can(config.audio);
    return Promise.resolve({ supported: supported, smooth: supported, powerEfficient: supported, keySystemAccess: null });
  }
  encodingInfo(config) {
    try { capsCheck(config, 'encodingInfo', ['record', 'webrtc']); } catch (e) { return Promise.reject(e); }
    return Promise.resolve({ supported: false, smooth: false, powerEfficient: false });
  }
}
var mediaCapabilities = new MediaCapabilities(capsKey);
Object.defineProperty(navigator, 'mediaCapabilities', { get: function () { return mediaCapabilities; }, enumerable: true, configurable: true });

// ---- User-Agent Client Hints (WICG): what navigator.userAgent says, as data; in secure contexts only
var uaKey = {}, uaBrands = Object.freeze([Object.freeze({ brand: 'Not.A/Brand', version: '99' }), Object.freeze({ brand: 'TinyBrowser', version: '0' })]);
class NavigatorUAData {
  constructor(key) { if (key !== uaKey) throw new TypeError('Illegal constructor'); }
  get brands() { return uaBrands; }
  get mobile() { return false; }
  get platform() { return 'Windows'; }
  getHighEntropyValues(hints) {
    var all = { architecture: 'x86', bitness: '64', formFactors: ['Desktop'], model: '', platformVersion: '10.0.0', uaFullVersion: '0.3.0', wow64: false,
      fullVersionList: [{ brand: 'Not.A/Brand', version: '99.0.0.0' }, { brand: 'TinyBrowser', version: '0.3.0' }] };
    var out = { brands: uaBrands, mobile: false, platform: 'Windows' };
    try { for (var h of hints) if (Object.prototype.hasOwnProperty.call(all, h)) out[h] = all[h]; } catch (e) { return Promise.reject(new TypeError("Failed to execute 'getHighEntropyValues' on 'NavigatorUAData': The provided value cannot be converted to a sequence.")); }
    return Promise.resolve(out);
  }
  toJSON() { return { brands: uaBrands, mobile: false, platform: 'Windows' }; }
}
var uaData = new NavigatorUAData(uaKey);
if (G.isSecureContext) Object.defineProperty(navigator, 'userAgentData', { get: function () { return uaData; }, enumerable: true, configurable: true });
[['MediaCapabilities', MediaCapabilities], ['NavigatorUAData', NavigatorUAData]].forEach(function (e) {
  Object.defineProperty(e[1].prototype, Symbol.toStringTag, { value: e[0], configurable: true });
  if (e[0] !== 'NavigatorUAData' || G.isSecureContext) Object.defineProperty(G, e[0], { value: e[1], writable: true, configurable: true });
});
)JS"
R"JS(
// ---- structured serialization across agents (HTML 2.7.3 StructuredSerialize, 2.7.5 StructuredDeserialize): what a
// worker and its page post each other, as text, since they do not share objects. Objects are numbered in the order
// they are met, so shared and cyclic references come back as such.
function bytesToBase64(u8) { var s = ''; for (var i = 0; i < u8.length; i += 32768) s += String.fromCharCode.apply(null, u8.subarray(i, i + 32768)); return btoa(s); }
function base64ToBytes(b) { var s = atob(b), u8 = new Uint8Array(s.length); for (var i = 0; i < s.length; i++) u8[i] = s.charCodeAt(i); return u8; }
// MessagePorts sent to another environment (HTML 9.4.4): the port becomes one end of a bridge whose other end is
// made there, and the port it was entangled with here sends across the bridge from now on
var portsNative = G.__ports, remotePorts = new Map();  // 'id:side' -> the port here at that end
delete G.__ports;
function bridgePort(p) {
  var st = portState.get(p);
  if (st.closed) throw new DOMException('A MessagePort could not be cloned because it was detached.', 'DataCloneError');
  var id = portsNative.bridge(), peer = st.peer;
  if (peer) { portState.get(peer).remote = { id: id, side: 0 }; portState.get(peer).peer = null; remotePorts.set(id + ':0', peer); }
  for (var m of st.queue) portsNative.post(id, 0, wireEncode(m.data, []));  // what was waiting for it goes with it
  st.peer = null; st.queue = []; st.closed = true;
  return id;
}
function claimPort(id) {
  var p = newPort();
  portState.get(p).remote = { id: id, side: 1 };
  remotePorts.set(id + ':1', p);
  portsNative.claim(id, 1);
  return p;
}
portsNative.hook(function (id, side, text) {
  var p = remotePorts.get(id + ':' + side);
  if (!p) return;
  var got;
  try { got = wireDecodeFull(text); } catch (e) { browserDispatch(p, trustEvent(new MessageEvent('messageerror'))); return; }
  portState.get(p).queue.push({ data: got.value, ports: got.ports });
  deliver(p);
});
function wireEncode(value, transfer) {
  var ids = new Map(), moved = [], ports = [];
  for (var t of transfer || []) {
    if (t instanceof MessagePort) { if (ports.indexOf(t) < 0) ports.push(t); continue; }
    if (!brand(abLength, t)) throw new DOMException('Only ArrayBuffers and MessagePorts can be transferred.', 'DataCloneError');
    if (moved.indexOf(t) >= 0) throw new DOMException('ArrayBuffer at index ' + moved.length + ' is a duplicate of an earlier ArrayBuffer.', 'DataCloneError');
    if (t.detached) throw new DOMException('An ArrayBuffer is detached and could not be cloned.', 'DataCloneError');
    moved.push(t);
  }
  function enc(v) {
    if (v === undefined) return { u: 1 };
    if (v === null || typeof v === 'boolean' || typeof v === 'string') return v;
    if (typeof v === 'number') return isFinite(v) && !Object.is(v, -0) ? v : { n: Object.is(v, -0) ? '-0' : String(v) };
    if (typeof v === 'bigint') return { bi: String(v) };
    if (typeof v === 'symbol') throw cloneError('Symbol()');
    if (typeof v === 'function') throw cloneError(String(v).slice(0, 60));
    if (ids.has(v)) return { ref: ids.get(v) };
    if (v === G || (typeof Node === 'function' && v instanceof Node) || v instanceof EventTarget || v instanceof Event || v instanceof Promise ||
        brand(WeakMap.prototype.has, v) || brand(WeakSet.prototype.has, v) || (typeof WeakRef === 'function' && brand(WeakRef.prototype.deref, v)))
      throw cloneError(Object.prototype.toString.call(v));
    ids.set(v, ids.size);
    var entries = function (keys, get) { return keys.map(function (k) { return [k, enc(get(k))]; }); };
    if (brand(Boolean.prototype.valueOf, v)) return { W: 'B', v: Boolean.prototype.valueOf.call(v) };
    if (brand(Number.prototype.valueOf, v)) return { W: 'N', v: enc(Number.prototype.valueOf.call(v)) };
    if (brand(String.prototype.valueOf, v)) return { W: 'S', v: String.prototype.valueOf.call(v) };
    if (typeof BigInt === 'function' && brand(BigInt.prototype.valueOf, v)) return { W: 'I', v: String(BigInt.prototype.valueOf.call(v)) };
    if (brand(Date.prototype.getTime, v)) return { D: enc(Date.prototype.getTime.call(v)) };
    if (v instanceof RegExp) return { R: v.source, f: v.flags };
    if (brand(abLength, v)) {
      if (v.detached) throw new DOMException('An ArrayBuffer is detached and could not be cloned.', 'DataCloneError');
      return { AB: bytesToBase64(new Uint8Array(v)) };
    }
    if (taTag.call(v) !== undefined) return { V: taTag.call(v), b: enc(v.buffer), o: v.byteOffset, l: v.length };
    if (brand(dvLength, v)) return { V: 'DataView', b: enc(v.buffer), o: v.byteOffset, l: v.byteLength };
    if (brand(Map.prototype.has, v)) return { M: Array.from(Map.prototype.entries.call(v), function (e) { return [enc(e[0]), enc(e[1])]; }) };
    if (brand(Set.prototype.has, v)) return { St: Array.from(Set.prototype.values.call(v), enc) };
    if (v instanceof Error) return { E: errorNames.indexOf(v.name) >= 0 ? v.name : 'Error', m: Object.prototype.hasOwnProperty.call(v, 'message') ? String(v.message) : undefined, s: typeof v.stack === 'string' ? v.stack : undefined };
    if (blobState.has(v)) { var bs = blobOf(v); return { BL: bytesToBase64(blobBytes(v)), t: bs.type, n: bs.name, lm: bs.lastModified }; }
    if (geometryState.has(v)) {
      var gs = geometryState.get(v);
      return gs.kind === 'quad' ? { GQ: gs.points.map(function (point) { return enc(point); }) } : { GK: gs.kind, w: gs.writable, v: geometryValues(gs).map(function (n) { return enc(n); }) };
    }
    if (v instanceof ImageData) return { ID: bytesToBase64(new Uint8Array(v.data.buffer, v.data.byteOffset, v.data.byteLength)), w: v.width, h: v.height };
    if (Array.isArray(v)) return { A: v.length, p: entries(Object.keys(v), function (k) { return v[k]; }) };
    return { O: entries(Object.keys(v), function (k) { return v[k]; }) };
  }
  var encoded = enc(value);
  var text = JSON.stringify(ports.length ? { XP: ports.map(bridgePort), XV: encoded } : encoded);
  for (var m of moved) m.transfer();  // what was transferred is detached here
  return text;
}
function wireDecodeFull(text) {  // the value and the ports that came with it
  var x = JSON.parse(text);
  if (x && typeof x === 'object' && 'XP' in x) return { value: wireDecode(JSON.stringify(x.XV)), ports: x.XP.map(claimPort) };
  return { value: wireDecode(text), ports: [] };
}
function wireDecode(text) {
  var objs = [];
  function dec(x) {
    if (x === null || typeof x !== 'object') return x;
    if (x.u) return undefined;
    if ('n' in x) return Number(x.n);
    if ('bi' in x) return BigInt(x.bi);
    if ('ref' in x) return objs[x.ref];
    var id = objs.length, out;
    objs.push(undefined);
    var fill = function (o, list) { for (var e of list) o[e[0]] = dec(e[1]); return o; };
    if ('W' in x) out = Object(x.W === 'N' ? dec(x.v) : x.W === 'I' ? BigInt(x.v) : x.v);
    else if ('D' in x) out = new Date(dec(x.D));
    else if ('R' in x) out = new RegExp(x.R, x.f);
    else if ('AB' in x) out = base64ToBytes(x.AB).buffer;
    else if ('V' in x) { objs[id] = null; var buf = dec(x.b); out = new G[x.V](buf, x.o, x.l); }
    else if ('M' in x) { out = objs[id] = new Map(); for (var e of x.M) out.set(dec(e[0]), dec(e[1])); return out; }
    else if ('St' in x) { out = objs[id] = new Set(); for (var s of x.St) out.add(dec(s)); return out; }
    else if ('E' in x) { out = x.m === undefined ? new G[x.E]() : new G[x.E](x.m); if (x.s !== undefined) Object.defineProperty(out, 'stack', { value: x.s, writable: true, configurable: true }); }
    else if ('BL' in x) out = makeBlob(base64ToBytes(x.BL), x.t, x.n === undefined ? null : { name: x.n, lastModified: x.lm });
    else if ('GQ' in x) out = makeQuad(x.GQ.map(function (point) { return dec(point); }));
    else if ('GK' in x) out = geometryFromValues(x.GK, x.w, x.v.map(function (n) { return dec(n); }));
    else if ('ID' in x) out = new ImageData(new Uint8ClampedArray(base64ToBytes(x.ID).buffer), x.w, x.h);
    else if ('A' in x) { out = objs[id] = new Array(x.A); return fill(out, x.p); }
    else { out = objs[id] = {}; return fill(out, x.O); }
    objs[id] = out;
    return out;
  }
  return dec(JSON.parse(text));
}

// ---- dedicated workers (HTML 10.2): a Worker here runs its script in a global scope of its own, which this page's
// event loop serves; they talk by posting serialized messages
if (G.__workers) (function () {
  var native = G.__workers, workerObjects = new Map();
  delete G.__workers;
  class Worker extends EventTarget {
    constructor(scriptURL, options) {
      if (arguments.length < 1) throw new TypeError("Failed to construct 'Worker': 1 argument required, but only 0 present.");
      super();
      var type = options && options.type !== undefined ? String(options.type) : 'classic';
      if (type !== 'classic' && type !== 'module') throw new TypeError("Failed to construct 'Worker': The provided value '" + type + "' is not a valid enum value of type WorkerType.");
      var name = options && options.name !== undefined ? String(options.name) : '', url;
      try { url = new URL(String(scriptURL), document.baseURI); } catch (e) { throw new DOMException("Failed to construct 'Worker': The URL '" + scriptURL + "' is invalid.", 'SyntaxError'); }
      if (url.protocol !== 'blob:' && url.protocol !== 'data:' && url.origin !== G.origin)
        throw new DOMException("Failed to construct 'Worker': Script at '" + url.href + "' cannot be accessed from origin '" + G.origin + "'.", 'SecurityError');
      var id = native.create(name), self = this;
      Object.defineProperty(this, '_id', { value: id });
      workerObjects.set(id, this);
      this.onmessage = null; this.onmessageerror = null; this.onerror = null;
      var blob = objectURLs.get(url.href);
      var load = blob instanceof Blob ? blob.text() : fetchAs(type === 'module' ? 3 : 4, url.href).then(function (r) { if (!r.ok) throw new Error(); return r.text(); });
      load.then(function (code) { native.start(id, url.href, code, type === 'module'); }, function () { browserDispatch(self, new Event('error')); });
    }
    postMessage(message, options) { native.post(this._id, wireEncode(message, transferList(options))); }
    terminate() { native.terminate(this._id); workerObjects.delete(this._id); }
  }
  native.hooks(function (id, kind, data) {
    var w = workerObjects.get(id);
    if (!w) return;
    if (kind === 1) {  // an exception the worker did not handle: at the Worker object, then at the window (HTML 8.1.4.6)
      var at = data.indexOf('\n'), at2 = data.indexOf('\n', at + 1), at3 = data.indexOf('\n', at2 + 1);
      var report = [data.slice(at3 + 1), data.slice(0, at), +data.slice(at + 1, at2), +data.slice(at2 + 1, at3), null];
      if (browserDispatch(w, trustedErrorEvent.apply(null, report))) browserDispatch(G, trustedErrorEvent.apply(null, report));
      return;
    }
    var got;
    try { got = wireDecodeFull(data); } catch (e) { browserDispatch(w, trustEvent(new MessageEvent('messageerror'))); return; }
    browserDispatch(w, messageEvent({ data: got.value, ports: got.ports }));
  });
  Object.defineProperty(Worker.prototype, Symbol.toStringTag, { value: 'Worker', configurable: true });
  Object.defineProperty(G, 'Worker', { value: Worker, writable: true, configurable: true });
})();
)JS"
R"JS(
// ---- other windows (HTML 7.2.3, 7.3): the windows of frames and of the parent are in script environments of their
// own. Each is reached through a proxy that has what HTML lets any origin use (7.2.3.1 CrossOriginProperties):
// postMessage, location's href and replace, parent, top, frames, length, closed, window and self. Messages are
// structured clones, serialized between the two (9.3.3).
var framesNative = G.__frames;
delete G.__frames;
var proxies = new Map();
// The WindowProxy of window `id` as this window sees it (HTML 7.2.3): one object for the life of its browsing
// context, whatever document it shows. Behind it is the window itself when it is of this origin and in this engine,
// else what any origin may use (RemoteWindow). A top-level window of this engine is its own global object.
var boundNatives = new WeakMap();  // a window's own functions, bound to it: called through the proxy they still act on it
function proxyFor(id) {
  if (!id) return null;
  if (id === framesNative.self()) return G;
  var p = proxies.get(id);
  if (p) return p;
  if (!framesNative.parentOf(id)) { var top = framesNative.windowOf(id); if (top) return top; }
  var remote = new RemoteWindow(proxyKey, id);
  // the window it reaches: the frame's, when it is in this engine; once the frame is discarded (gone), the last one
  // it had (a WindowProxy keeps its Window when its browsing context goes: its built-ins and globals stay there,
  // HTML 7.2.3); else the remote stand-in
  var last = null, gone = false;
  var current = function () {
    var w = framesNative.windowOf(id);
    gone = !w && !framesNative.alive(id);
    if (w) return (last = w);
    if (!gone) last = null;  // (it went to another origin)
    return last || remote;
  };
  var child = function (key) {  // its child windows by index and by name (HTML 7.2.3.3)
    if (typeof key !== 'string') return undefined;
    var c = framesNative.childOf(id, /^(0|[1-9][0-9]*)$/.test(key) ? +key : key);
    return c ? proxyFor(c) : undefined;
  };
  p = new Proxy({}, {
    get: function (t, key) {
      var w = current();
      if (key === 'postMessage') return remote.postMessage;  // (messages are always serialized, ports bridged, from here)
      if (gone) {  // (a window without a navigable, HTML 7.2.2; what needs its document went with it)
        switch (key) {
          case 'closed': return true;
          case 'length': return 0;
          case 'name': return '';
          case 'parent': case 'top': case 'opener': case 'frameElement': return null;
          case 'self': case 'window': case 'frames': return p;
        }
        if (w === remote) return Reflect.get(remote, key, remote);
        try { return w[key]; } catch (e) { return undefined; }
      }
      if (w === remote) { if (!(key in remote)) { var c = child(key); if (c) return c; } return Reflect.get(remote, key, remote); }
      if (typeof key === 'string' && !(key in w)) { var c2 = child(key); if (c2) return c2; }
      var v = w[key];
      if (v === w) return p;  // (self, window, frames: the WindowProxy, HTML 7.2.3)
      // (a method called on the proxy acts on the window, as WebIDL takes a WindowProxy for its Window: the
      // natives, and the event target methods, whose listeners must be the window's own to hear its events)
      if (typeof v === 'function' && /^[a-z]/.test(v.name || '') && (key === 'addEventListener' || key === 'removeEventListener' || key === 'dispatchEvent' ||
          /\{\s*\[native code\]\s*\}\s*$/.test(Function.prototype.toString.call(v)))) {
        var forWindow = boundNatives.get(w);
        if (!forWindow) boundNatives.set(w, forWindow = new Map());
        if (!forWindow.has(v)) forWindow.set(v, v.bind(w));
        return forWindow.get(v);
      }
      return v;
    },
    set: function (t, key, v) { var w = current(); if (w === remote) return Reflect.set(remote, key, v, remote); w[key] = v; return true; },
    has: function (t, key) { return key in current() || child(key) !== undefined; },
    deleteProperty: function (t, key) { var w = current(); return w === remote ? false : delete w[key]; },
    ownKeys: function () { var w = current(); return w === remote ? [] : Reflect.ownKeys(w); },
    getOwnPropertyDescriptor: function (t, key) {  // (7.2.3.5: every property shows as configurable)
      var w = current(), d = w === remote ? undefined : Reflect.getOwnPropertyDescriptor(w, key);
      if (d) d.configurable = true;
      return d;
    },
    defineProperty: function (t, key, d) { var w = current(); if (w === remote) return false; Object.defineProperty(w, key, d); return true; },
    getPrototypeOf: function () { var w = current(); return w === remote ? RemoteWindow.prototype : Object.getPrototypeOf(w); }
  });
  remoteIds.set(p, id);
  proxies.set(id, p);
  return p;
}
// A script of another window of this engine that calls this window's own postMessage (a top-level window is reached
// as itself) posts as it would through a proxy: serialized from its own window, so that what it moves (ports,
// buffers) is moved from there
var engineShared = framesNative.shared();
if (!engineShared.postFrom) engineShared.postFrom = new WeakMap();
engineShared.postFrom.set(G, function (id, message, targetOrigin, list) {
  framesNative.post(id, wireEncode(message, list), checkTargetOrigin(targetOrigin));
});
// window.open, opener and close (HTML 7.2.2.1): a new window is a top-level one of its own, reached through a proxy
G.open = function open(url, target, features) {
  url = url === undefined || url === '' ? '' : String(url);
  if (url !== '') {
    try { url = new URL(url, document.baseURI).href; } catch (e) { throw new DOMException("Failed to execute 'open' on 'Window': Unable to open a window with invalid URL '" + url + "'.", 'SyntaxError'); }
  }
  target = target === undefined || target === '' ? '_blank' : String(target);
  var tokens = String(features === undefined ? '' : features).toLowerCase().split(/[\s,]+/).map(function (f) { return f.split('=')[0]; });
  var noopener = tokens.indexOf('noopener') >= 0 || tokens.indexOf('noreferrer') >= 0;
  var id = framesNative.open(url, target, noopener);
  return id && !noopener ? proxyFor(id) : null;
};
Object.defineProperty(G, 'opener', {
  get: function () { return proxyFor(framesNative.opener()); },
  set: function (v) {
    if (v === null) framesNative.disown();
    else Object.defineProperty(G, 'opener', { value: v, writable: true, enumerable: true, configurable: true });
  },
  enumerable: true, configurable: true
});
G.close = function close() { framesNative.close(framesNative.self()); };
function checkTargetOrigin(targetOrigin) {
  targetOrigin = String(targetOrigin);
  if (targetOrigin === '/') return G.origin;
  if (targetOrigin === '*') return '*';
  try { return new URL(targetOrigin).origin; } catch (e) { throw new DOMException("Invalid target origin '" + targetOrigin + "' in a call to 'postMessage'.", 'SyntaxError'); }
}
var proxyKey = {}, remoteIds = new WeakMap();
function remoteNavigate(id, url, replace) {  // false from the shell: this window's sandboxing does not allow it (HTML 7.4.2.1)
  var href = new URL(String(url), document.baseURI).href;
  if (!framesNative.navigate(id, href, replace))
    throw new DOMException((replace ? "Failed to execute 'replace' on 'Location'" : "Failed to set the 'href' property on 'Location'") +
      ": The current window does not have permission to navigate the target frame to '" + href + "'.", 'SecurityError');
}
class RemoteLocation {
  constructor(id) { remoteIds.set(this, id); }
  set href(url) { remoteNavigate(remoteIds.get(this), url, false); }
  replace(url) { remoteNavigate(remoteIds.get(this), url, true); }
  get href() { throw new DOMException("Blocked a frame from accessing a cross-origin frame's location.", 'SecurityError'); }
}
class RemoteWindow {
  constructor(key, id) {
    if (key !== proxyKey) throw new TypeError('Illegal constructor');
    remoteIds.set(this, id);
    Object.defineProperty(this, 'location', { value: new RemoteLocation(id), enumerable: true });
  }
  postMessage(message, targetOrigin, transfer) {
    if (arguments.length < 1) throw new TypeError("Failed to execute 'postMessage' on 'Window': 1 argument required, but only 0 present.");
    var args = windowPostArgs(arguments);
    framesNative.post(remoteIds.get(this), wireEncode(message, args.list), checkTargetOrigin(args.targetOrigin));
  }
  get window() { return proxyFor(remoteIds.get(this)); }
  get self() { return proxyFor(remoteIds.get(this)); }
  get frames() { return proxyFor(remoteIds.get(this)); }
  get closed() { return !framesNative.alive(remoteIds.get(this)); }
  // what the other window's parent, top and frames are, as this window sees them (asked of the shell by id)
  get parent() { return proxyFor(framesNative.parentOf(remoteIds.get(this)) || remoteIds.get(this)); }
  get top() { return proxyFor(framesNative.top()); }
  get length() { return framesNative.lengthOf(remoteIds.get(this)); }
  get opener() { return null; }
  focus() {}
  blur() {}
  close() { framesNative.close(remoteIds.get(this)); }
  close() {}
}
Object.defineProperty(RemoteWindow.prototype, Symbol.toStringTag, { value: 'Window', configurable: true });
// this window's own parent (null once its frame is discarded: HTML 7.2.2), frames and their number; an iframe's window
Object.defineProperty(G, 'parent', { get: function () { return framesNative.alive(framesNative.self()) ? proxyFor(framesNative.parent()) || G : null; }, set: function (v) { Object.defineProperty(G, 'parent', { value: v, writable: true, configurable: true, enumerable: true }); }, enumerable: true, configurable: true });
Object.defineProperty(G, 'length', { get: function () { return framesNative.children().length; }, set: function (v) { Object.defineProperty(G, 'length', { value: v, writable: true, configurable: true, enumerable: true }); }, enumerable: true, configurable: true });
// an iframe whose document is about:blank has a window of this origin: a realm with its own built-ins, which pages
// take pristine ones from (its document is not reachable from here yet); other frames are reached by proxy
function blankFrame(el) {
  if (el.hasAttribute('srcdoc')) return false;
  var src = el.getAttribute('src');
  return src === null || src.trim() === '' || /^about:blank$/i.test(src.trim());
}
prop(HTMLIFrameElement, 'contentWindow', function () {
  if (!this.isConnected) return null;
  var id = framesNative.ofElement(this);
  if (blankFrame(this)) framesNative.frameWindow(this, true);  // an about:blank frame has its document at once
  return proxyFor(id);
});
// a window of another origin has no document to give (the windows here are always in environments of their own)
prop(HTMLIFrameElement, 'contentDocument', function () { return this.isConnected ? framesNative.frameDocument(this) : null; });
Object.defineProperty(G, 'frameElement', { get: function () { return framesNative.frameElement(); }, enumerable: true, configurable: true });
// a window whose document went away (its iframe was removed) is closed (HTML 7.2.2.1)
Object.defineProperty(G, 'closed', { get: function () { try { return !framesNative.alive(framesNative.self()); } catch (e) { return true; } }, enumerable: true, configurable: true });
// an object's nested document (HTML 4.8.7): its window and, of the same origin, its document; none without data.
// getSVGDocument() (on iframe, object and embed) gives that document when it is an SVG one
prop(HTMLObjectElement, 'contentWindow', function () {
  var id = this.isConnected ? framesNative.ofElement(this) : 0;
  return id ? proxyFor(id) : null;
});
prop(HTMLObjectElement, 'contentDocument', function () { return this.isConnected && framesNative.ofElement(this) ? framesNative.frameDocument(this) : null; });
[HTMLIFrameElement, HTMLObjectElement, HTMLEmbedElement].forEach(function (c) {
  c.prototype.getSVGDocument = function getSVGDocument() {
    var d = this.isConnected && framesNative.ofElement(this) ? framesNative.frameDocument(this) : null;
    return d && d.contentType === 'image/svg+xml' ? d : null;
  };
});
framesNative.hook({
  proxy: proxyFor,
  child: function (key) {  // this window's child window by index or name, or undefined (iframes, objects and embeds that show a document)
    var frames = Array.from(document.querySelectorAll('iframe, object, embed')).filter(function (f) { return f.localName === 'iframe' || framesNative.ofElement(f); });
    if (typeof key === 'number') return key < frames.length ? frames[key].contentWindow : undefined;
    for (var f of frames) if (f.getAttribute('name') === key) return f.contentWindow;
    return undefined;
  },
  message: function (data, origin, source) {
    var got;
    try { got = wireDecodeFull(data); } catch (e) { browserDispatch(G, trustEvent(new MessageEvent('messageerror', { origin: origin, source: proxyFor(source) }))); return; }
    browserDispatch(G, messageEvent({ data: got.value, origin: origin, source: proxyFor(source), ports: got.ports }));
  }
});
)JS"
R"JS(
var exported = { IntersectionObserver: IntersectionObserver, IntersectionObserverEntry: IntersectionObserverEntry, ResizeObserver: ResizeObserver,
  ResizeObserverEntry: ResizeObserverEntry, ResizeObserverSize: ResizeObserverSize, CSSStyleSheet: CSSStyleSheet, StyleSheet: StyleSheet, CSSRule: CSSRule,
  CSSStyleRule: CSSStyleRule, CSSGroupingRule: CSSGroupingRule, CSSConditionRule: CSSConditionRule, CSSMediaRule: CSSMediaRule,
  CSSSupportsRule: CSSSupportsRule, CSSContainerRule: CSSContainerRule, CSSLayerBlockRule: CSSLayerBlockRule, CSSLayerStatementRule: CSSLayerStatementRule, CSSPropertyRule: CSSPropertyRule,
  CSSImportRule: CSSImportRule, CSSNamespaceRule: CSSNamespaceRule, CSSFontFaceRule: CSSFontFaceRule, CSSPageRule: CSSPageRule,
  CSSKeyframeRule: CSSKeyframeRule, CSSKeyframesRule: CSSKeyframesRule, DOMException: DOMException, EventTarget: EventTarget, AbortController: AbortController, AbortSignal: AbortSignal, URL: URL, URLSearchParams: URLSearchParams,
  Blob: Blob, File: File, FileList: FileList, FormData: FormData, DataTransfer: DataTransfer, DataTransferItemList: DataTransferItemList, DataTransferItem: DataTransferItem, Headers: Headers, Request: Request, Response: Response, fetch: fetch, XMLHttpRequest: XMLHttpRequest, XMLHttpRequestEventTarget: XMLHttpRequestEventTarget, XMLHttpRequestUpload: XMLHttpRequestUpload,
  ProgressEvent: ProgressEvent, EventSource: EventSource,
  NodeFilter: NodeFilter, NodeIterator: NodeIterator, TreeWalker: TreeWalker, MessageChannel: MessageChannel, DOMParser: DOMParser, XMLSerializer: XMLSerializer,
  Navigation: Navigation, NavigateEvent: NavigateEvent, NavigationHistoryEntry: NavigationHistoryEntry, NavigationDestination: NavigationDestination,
  NavigationTransition: NavigationTransition, NavigationCurrentEntryChangeEvent: NavigationCurrentEntryChangeEvent };
for (var name of Object.keys(exported)) Object.defineProperty(G, name, { value: exported[name], writable: true, configurable: true, enumerable: false });
G.webkitURL = URL;
// A dedicated worker's global scope (HTML 10.2.1): no window or document for its scripts (this prelude keeps its own
// references to them), and postMessage, close, importScripts and name; messages from the page arrive here
if (G.__workerScope) (function () {
  var scope = G.__workerScope;
  delete G.__workerScope;
  for (var n of ['window', 'document', 'parent', 'top', 'frames', 'opener', 'frameElement', 'alert', 'confirm', 'prompt', 'print', 'localStorage', 'sessionStorage', 'history', 'matchMedia', 'MediaQueryList', 'MediaQueryListEvent'])
    if (Object.getOwnPropertyDescriptor(G, n) && Object.getOwnPropertyDescriptor(G, n).configurable) delete G[n];
  class WorkerGlobalScope extends EventTarget { constructor() { throw new TypeError('Illegal constructor'); } static [Symbol.hasInstance](v) { return v === G; } }
  class DedicatedWorkerGlobalScope extends WorkerGlobalScope { static [Symbol.hasInstance](v) { return v === G; } }
  Object.defineProperty(G, 'WorkerGlobalScope', { value: WorkerGlobalScope, writable: true, configurable: true });
  Object.defineProperty(G, 'DedicatedWorkerGlobalScope', { value: DedicatedWorkerGlobalScope, writable: true, configurable: true });
  Object.defineProperty(G, 'name', { value: scope.name, writable: false, configurable: true, enumerable: true });
  G.postMessage = function postMessage(message, options) { scope.post(wireEncode(message, transferList(options))); };
  G.close = function close() { scope.close(); };
  G.importScripts = function importScripts() {
    for (var u of arguments) {
      var url = new URL(String(u), location.href).href, x = new XMLHttpRequest();
      x.open('GET', url, false);
      x.send();
      if (x.status < 200 || x.status >= 300) throw new DOMException("Failed to execute 'importScripts' on 'WorkerGlobalScope': The script at '" + url + "' failed to load.", 'NetworkError');
      (0, eval)(x.responseText);
    }
  };
  G.onmessage = null;
  G.onmessageerror = null;
  scope.hooks(function (data) {
    var got;
    try { got = wireDecodeFull(data); } catch (e) { browserDispatch(G, trustEvent(new MessageEvent('messageerror'))); return; }
    browserDispatch(G, messageEvent({ data: got.value, ports: got.ports }));
  });
})();
// WebIDL 3.7.3: an interface prototype object's class string is its interface's name (its @@toStringTag), which
// Object.prototype.toString shows (a Blob is "[object Blob]"). The interfaces above that set none get theirs here:
// each global interface object (not an alias or a legacy factory function) that is not of the language itself.
(function () {
  var language = /^(Object|Function|Array|Number|Boolean|String|Symbol|BigInt|Date|RegExp|Promise|Proxy|Map|Set|WeakMap|WeakSet|WeakRef|FinalizationRegistry|ArrayBuffer|SharedArrayBuffer|DataView|Iterator|AsyncIterator|DisposableStack|AsyncDisposableStack|ShadowRealm|(Aggregate|Eval|Range|Reference|Syntax|Type|URI|Suppressed)?Error|(Big)?(Int|Uint|Float)[0-9]+(Clamped)?Array)$/;
  Object.getOwnPropertyNames(G).forEach(function (name) {
    if (!/^[A-Z]/.test(name) || language.test(name)) return;
    var d = Object.getOwnPropertyDescriptor(G, name), f = d && d.value;
    if (typeof f !== 'function' || f.name !== name) return;
    var p = Object.getOwnPropertyDescriptor(f, 'prototype');
    p = p && p.value;
    if (!p || typeof p !== 'object' || Object.getOwnPropertyDescriptor(p, Symbol.toStringTag)) return;
    var c = Object.getOwnPropertyDescriptor(p, 'constructor');
    if (c && c.value === f) Object.defineProperty(p, Symbol.toStringTag, { value: name, configurable: true });
  });
  ['CSS', 'console', 'WebAssembly'].forEach(function (name) {  // (and a namespace object's is its name: WebIDL 3.13)
    var d = Object.getOwnPropertyDescriptor(G, name), o = d && d.value;
    if (o && typeof o === 'object' && !Object.getOwnPropertyDescriptor(o, Symbol.toStringTag)) Object.defineProperty(o, Symbol.toStringTag, { value: name, configurable: true });
  });
})();
})();
)JS";

}  // namespace tb
