# Roadmap

Where Tiny Browser stands against each milestone, what the latest standards pass changed, and what is still missing.
The tests named here are described in [TESTING.md](TESTING.md).

## Milestone 1 (done)

static HTML/CSS rendering on the GPU, tabs, history, bookmarks, DPAPI vault, devtools.

## Milestone 2 (mostly done)

flexbox, inline-block, positioning, overflow clipping, rounded corners (CSS Backgrounds 3, 5: each corner its own
radii, elliptical ones, the overlap scaling, the background, overflow and pictures clipped to the curve of their box,
shadows and outlines following it, and border sides of different colours divided on the corners' diagonals, square
corners mitred; `tests/pages/radius.html`), border and outline styles (CSS Backgrounds 3, 4.2, which leaves their look to
the browser: dashed, dotted, double, groove, ridge, inset and outset drawn as Chrome draws them, round rounded corners
too; widths snapped to whole pixels, an animated one as well; `tests/pages/borders.html`), interactive forms with
GET/POST, own cookie jar, password save + autofill, meta refresh, `::before` and `::after` with `content` (strings, escapes,
`attr()`, quotes; `tests/pages/generated.html`), background images and gradients in layers (linear, radial, conic and
repeating; position, size, repeat, origin, clip, the colour clipped as the bottom layer is; mixed with premultiplied alpha, in the colour space of `in <space>`
(sRGB for legacy colours, else Oklab), with transition hints; `tests/pages/backgrounds.html` is checked by eye,
`tests/pages/gradients.html` checks parsing and serialization), floats with
`clear` and block formatting contexts, and floats among a line's text, which go on that line when they fit beside
what is on it and below it when not (CSS 2 9.5; `tests/pages/floats.html`, `tests/pages/floats-inline.html`), the Selectors 4 pseudo-classes: `:is()`,
`:where()`, `:not()` and `:has()` with selector lists, the of-type ones, `:hover`, `:active`, `:focus`,
`:focus-within`, `:focus-visible`, `:target`, `:lang()` and the form states (`tests/pages/selectors.html`); a page is
styled again only when a state its rules look at changes; counters (CSS Lists 3: `counter-reset`, `counter-increment`,
`counter-set`, `counter()` and `counters()` in `content`, and the `list-item` counter that list markers show, with
`<ol start>` and `<li value>` as the HTML hints; `tests/pages/counters.html`), and grid layout (CSS Grid 1: track lists with `fr`, `minmax()`, `fit-content()`,
`repeat()` including `auto-fill` and `auto-fit`, named lines and areas, the `grid-template` and `grid` shorthands,
line, span and area placement, auto-placement by rows or columns, sparse or dense, implicit tracks, the track
sizing algorithm, and box alignment of tracks and items; `tests/pages/grid.html`). `clip-path` with the basic shapes (`inset()`, `circle()`, `ellipse()`, `polygon()`) in a reference box
(SVG's `fill-box` the content box, `stroke-box` and `view-box` the border box; `tests/pages/clippath.html`, checked by
eye; computed values as Chrome serializes them, `tests/pages/clip-values.html`), `@supports` conditions evaluated (CSS Conditional 3 and
`selector()`), nested style rules (CSS Nesting 1), cascade layers
(`@layer`, CSS Cascade 5) and `@import` with `layer()`, `supports()` and media; the window's load event now waits
for style sheets, their imports and pictures (`tests/pages/cascade.html`), and media queries evaluated by the
Media Queries 4 grammar (types, `not`/`only`, `and`/`or`/`not` conditions, ranges, the viewport, resolution and
preference features) in `@media`, `@import`, the `media` attribute and `matchMedia()` (`tests/pages/media.html`),
`box-shadow` (outer and inset), `text-shadow` and `outline` (`tests/pages/shadows.html`,
checked by eye), `letter-spacing`, `word-spacing`, `text-indent`, `overflow-wrap`, `word-break: break-all`,
`text-overflow: ellipsis`, `aspect-ratio` and `object-fit`/`object-position` (`tests/pages/text.html`), words whose
pieces are in different elements wrapping as one, the white space of the element holding both sides of a break
deciding it (CSS Text 3, 3 and 5.1; `tests/pages/wrap-words.html`), and the colours of CSS Color 4 and 5
(`lab()`, `lch()`, `oklab()`, `oklch()`, `hwb()`, `color()` in sRGB, linear sRGB, Display P3 and its linear form,
A98 RGB, ProPhoto RGB, Rec. 2020 and XYZ, `color-mix()` with or without a method, a grey's hue taken as missing,
system colours, hue units; `tests/pages/colors.html`), and the math functions of CSS Values 4
(`calc()` with proper precedence, `min()`, `max()`, `clamp()`, `round()`, `mod()`, `rem()`, `abs()`, `sign()`, the
trigonometric and exponential ones; percentages resolved when the basis is known; `tests/pages/values.html`), and web fonts (`@font-face`
with TrueType, OpenType, WOFF and WOFF2 files unpacked by DirectWrite, variable fonts at each weight, the faces
whose `unicode-range` covers Latin; `tests/pages/fonts.html` uses a Windows font by its file URL), and
`position: sticky` against the viewport (`tests/pages/sticky.html`), the flow-relative properties of CSS Logical
Properties 1 (`margin-inline`, `inset-inline-start`, `padding-block`, `border-inline-start`, `max-inline-size`...)
mapped by the writing mode and direction, their computed values read through the physical ones, margins of a parent and its first or last child collapsing (CSS 2 8.3.1;
`tests/pages/logical.html`), padding, borders, backgrounds and shadows
around pictures and canvases, whose rounded corners trim the picture (`tests/pages/replaced.html`), and CSS Animations and Transitions of
`opacity` and `transform` (`@keyframes`, the `animation-*` and `transition-*` properties, timing functions, fill
modes, directions, the four events; run when painting, as a compositor would; `tests/pages/animations.html`), and the colour functions of
`filter` (grayscale, sepia, saturate, hue-rotate, invert, brightness, contrast, opacity; pictures through a colour
matrix effect; `tests/pages/filters.html`, checked by eye; blur() and drop-shadow() came later). Still open: subgrid, SVG text, `clip-path: url()` and SVG `<mask>` references, find-in-page, zoom, downloads.

## Milestone 3 - JavaScript engine (built)

lexer, parser, bytecode compiler, register VM, garbage collector, rope
strings; classes, generators, async/await, Promises, destructuring, the core standard library, typed arrays, own RegExp
engine, ES modules (`import`, `export`, `import()`, top-level await, cycles, import attributes with JSON modules),
devtools Console. Behavior follows the ECMAScript specification (ECMA-262) and is checked against the test262
conformance suite: see "Conformance" below. Temporal (every CLDR calendar, every IANA time zone) and Intl (ECMA-402,
every service) are there too.

## Milestone 4 - DOM + Web APIs (in progress; required by Google results, YouTube and Reddit)

done so far: DOM
bindings and events, classic and module scripts (import maps, `defer`, `nomodule`), timers + event loop, `fetch`/XHR with
CORS, storage, cookies, MutationObserver, template contents, custom elements (their callbacks run on the custom element
reactions stack: each `[CEReactions]` operation runs the reactions it caused, others wait for a microtask, and only
observed attributes queue `attributeChangedCallback`), shadow DOM (slots and `slotchange`, scoped styles with
`:host` and `::slotted()`, declarative shadow roots, style sheets made by script and adopted). The interfaces are laid out
as WebIDL says: each member is on its own interface's prototype (`style`, `focus()` and the `on*` handlers on
`HTMLElement` and `SVGElement`, `EventTarget`'s operations inherited by nodes and the window, `CharacterData` apart from
`Text` and `Comment`), and interface objects inherit from their parents (`tests/pages/dom.html`). Event handler
attributes run on pages that have no `<script>` (`tests/pages/handlers.html`). These are checked by
`tests/pages/components.html`, whose expectations were compared with a reference browser. Style sheets and pictures
that a script adds after the page was loaded are fetched in the background and applied when they arrive, with `load`
and `error` events for every stylesheet link, also when its sheet was already loaded for another; sheets and fonts are
fetched before pictures (`tests/pages/late.html`, served by `tests/server.py`), and IntersectionObserver reports for
real. ResizeObserver follows Resize Observer 1: at each update of the rendering, after the frame's other steps, the
observations whose box (border, content, or content in device pixels) changed are broadcast, deeper and deeper in the
flat tree, and what had to wait for the next update is reported as a loop error, an ErrorEvent at the window whose
`onerror` takes five arguments (`tests/pages/resizeobserver.html`). An exception nothing catches is reported as HTML
8.1.4.6 says (`tests/pages/errorevents.html`, which a reference browser passes too): an ErrorEvent at the window, or
a worker's global, before the console has it, with Chromium's message ("Uncaught " and the value, described without
running the page's code), the address, line and column where it was thrown in the page's own code (a browser API that
throws is placed where the page called it, a script inside a page counts its lines from the top of the page, and an
exception a `finally` block held back keeps its place) and the exception itself. `onerror` is given five arguments
and cancels it by giving back true; an exception in an error listener is not reported to it again; exceptions in
callbacks, jobs and listeners are reported too, and `reportError()` reports where it was called. A script from
another origin fetched without CORS gives away nothing of its errors ("Script error.", HTML 8.1.3.2); its
`crossorigin` attribute makes its request a CORS one. A worker's goes to its global, then its Worker object, then
the window. An event handler is called in its place among the target's listeners, where it was first set
(`tests/pages/dom.html`). The Navigation API (`window.navigation`: entries, keys and ids, its own state,
`navigate()`, `reload()`, `traverseTo()`, `back()`, `forward()`, `updateCurrentEntry()`, the navigate event with
`intercept()` for links, location changes, `pushState` and fragments, `currententrychange`, `navigatesuccess`,
`navigateerror`; `tests/pages/navigation.html`, served by `tests/server.py`) lists this document's entries only.
Other Web APIs, each per its standard and checked against a reference browser in `tests/pages/apis.html`:
structured cloning (HTML 2.7: dates, regexps, maps, sets, buffers and views, errors, cycles, transfer), `postMessage`,
`MessageChannel`/`MessagePort`, `BroadcastChannel` (within the document), `CSS.supports()` and `CSS.escape()`,
`EventTarget` with `once`, `signal` and `handleEvent`, `AbortSignal.any()`, the task scheduler (`scheduler.postTask()`,
`scheduler.yield()`, `TaskController`), `elementFromPoint()` and `elementsFromPoint()` by paint order (CSSOM View 5),
mouse and pointer events as UI Events and Pointer Events order them (over, enter, move, down, up, click, out, leave,
with coordinates, buttons and keys; `pointer-events: none` and `visibility: hidden` are not hit), Web Locks (within the document), Trusted Types (policies; nothing requires
them, as no Content-Security-Policy is enforced), view transitions (the update runs; the transition is skipped),
the media session, and `isSecureContext` for https, file and loopback hosts.
Media elements (HTML 4.8.11, `tests/pages/video.html`): `<video>` and `<audio>` load, play, pause and seek on Media
Foundation's media engine, with the events in the standard's order, `buffered`, `seekable`, volume, muting, rate
and looping; a video's current frame is its picture (a replaced element as big as the video). Media Source
Extensions (W3C MSE): `MediaSource` and `SourceBuffer` with their states and events, `appendBuffer`, `remove`,
`abort`, `timestampOffset`, append windows, `segments` and `sequence` modes and the end of stream, for MP4 byte
streams with H.264 and AAC (`isTypeSupported` says which). The bytes are parsed here (initialization segments,
then moof and mdat), go through the spec's coded frame processing into track buffers, and play through a media
source of our own that hands the media engine its samples, waiting for data where the buffered ranges end. A
MediaSource element's `readyState` follows what is buffered at the current position (MSE's SourceBuffer
monitoring): playback stalls where the data runs out, with `waiting`, and goes on with `canplay` and `playing`
when it comes. YouTube's watch page plays its videos this way (H.264 and AAC), in its two-column layout.
Not there yet: WebM (VP9, Opus) and AV1, encrypted media (EME), text tracks, `audioTracks`/`videoTracks`.
IndexedDB (W3C Indexed Database API 3.0, `tests/pages/indexeddb.html`, which a reference browser passes too):
databases and their versions with `upgradeneeded`, `versionchange` and `blocked`, object stores with key paths and
key generators, unique and multiEntry indexes, key ranges and the key order, cursors in every direction with
`continue`, `advance`, `continuePrimaryKey`, `update` and `delete`, and transactions as the spec runs them: active
while their task, request events and the microtasks after them run, committed once inactive with nothing left,
scheduled so that overlapping ones run in turn when one writes, rolled back when aborted, with error events that go
from the request to the transaction and the connection. Values are stored and read back as structured clones.
Not there yet: the databases live only as long as the document (nothing is written to disk), and they are not
shared with other documents of the same origin.
Fullscreen (WHATWG Fullscreen, `tests/pages/fullscreen.html`): `requestFullscreen()`, `exitFullscreen()`,
`fullscreenElement` (retargeted out of shadow trees), `:fullscreen` and the events; the fullscreen element is laid
out alone as the top layer over a black backdrop (the root element, which YouTube's player asks for, keeps the
page's own background), the window covers its monitor without the tabs and toolbar, and Esc leaves. YouTube's
fullscreen button works. No user activation is asked for yet. Media Capabilities (`navigator.mediaCapabilities.decodingInfo()`,
answered from what the players and Media Source Extensions take) and User-Agent Client Hints
(`navigator.userAgentData`, with this browser's own brand) are there too.
Dedicated workers (HTML 10.2, `tests/pages/workers.html`, which a reference browser passes too): classic and module
workers from same-origin, blob: and data: URLs, each in a script environment of its own (no window or document;
`postMessage`, `close`, `importScripts`, `name`, timers, fetch and the rest of the non-DOM APIs), messages in both
directions as structured clones serialized between the two (ArrayBuffers can be transferred), `terminate()`, and
uncaught errors as error events at the worker's global, then at the Worker, then at the window. A worker's messages wait until its script, or module graph, has run.
Not there yet: workers run on the page's thread (one busy worker slows its page), shared and service workers, and
MessagePorts sent to a worker.
Streams (WHATWG Streams, `tests/pages/streams.html`): readable streams with default and byte controllers, BYOB
readers and `byobRequest`, writable and transform streams with backpressure, `pipeTo`/`pipeThrough`, `tee`, async
iteration and `ReadableStream.from`, `TextEncoderStream`/`TextDecoderStream`, and bodies as streams (`Response.body`,
`Request.body`, `Blob.stream()`, responses and requests made from streams). `TextDecoder` takes every label of the
Encoding standard (legacy encodings through the Windows code pages), streams, `fatal` and `ignoreBOM`;
`TextEncoder.encodeInto` is there. Not there yet: `CompressionStream`/`DecompressionStream`.
WebGL 1 (`canvas.getContext("webgl")`, Khronos WebGL 1.0) draws on the GPU's own OpenGL driver: each context renders
into a framebuffer object of the canvas's size, GLSL ES 1.00 shaders are given to the driver as GLSL 1.20, and what a
script drew is read back when it returns and shown as the canvas's picture (a canvas is a replaced element as big as
its bitmap). Buffers, textures (from arrays, `ImageData`, `<img>` and other canvases, with `UNPACK_FLIP_Y_WEBGL` and
premultiplying), framebuffers, renderbuffers, uniforms, the WebGL errors and the extensions OES_vertex_array_object,
ANGLE_instanced_arrays, OES_element_index_uint, OES_standard_derivatives, OES_texture_(half_)float(_linear),
EXT_blend_minmax, WEBGL_debug_renderer_info and WEBGL_lose_context (a stub) are there. The checks WebGL makes so
that the driver never reads past what a script gave it are made: draws are checked against the buffers they read,
pixel arrays against the sizes they must hold, new buffers, textures and renderbuffers hold zeros, and a picture from
another origin cannot become a texture (pictures are not fetched with CORS yet, so that means any).
`tests/pages/webgl.html` (41 checks, compared with a reference browser). Not there yet: WebGL 2, context loss,
antialiasing. The 2D context (`getContext("2d")`, HTML 4.12.5.1) draws with Direct2D on a Direct3D 11 device of
its own: paths (arcs, arcTo, ellipses, roundRect, Path2D with SVG path data), fill rules, strokes with caps,
joins, miter limits and dashes, transforms, save/restore, clipping, every composite operation and blend mode,
shadows, linear and radial gradients, patterns, text with alignment, baselines and `measureText`, `drawImage` of
pictures and canvases, `getImageData`/`putImageData`, and `toDataURL`/`toBlob` (PNG, JPEG). Pictures from another
origin can be drawn but make the canvas unreadable, as the standard says. `tests/pages/canvas.html` (41 checks,
compared with a reference browser); Chart.js charts render. Not there yet: conic gradients (drawn in their first
colour), `filter`, text direction from the element. CSS follows the W3C specifications, as JavaScript follows ECMA-262:
`getComputedStyle` returns resolved values (CSSOM) for every element, those inside `display: none` too, insets of
positioned boxes as used values, shorthands such as `margin`, `border`, `border-radius` and `flex`
serialized from their longhands (`tests/pages/cascade.html`), style sheets are open to scripts (CSSOM 6:
`document.styleSheets`, `cssRules` with style, media, supports, layer, keyframes, font-face and import rules,
`insertRule` and `deleteRule`, a rule's `style`, `disabled`, constructed and adopted sheets), so pages styled by
CSS-in-JS libraries through `insertRule` get their styles (`tests/pages/cssom.html`; values are kept as written,
not in canonical form), masks (CSS Masking 1: `mask-image` with url() and gradient layers sized, placed and repeated
like background ones, the `mask` shorthand and the `-webkit-` forms; `tests/pages/masks.html`), custom properties in
a cycle are invalid and a value that `var()` makes invalid is unset (CSS Variables 1), `vertical-align` places images, inline-blocks and
inline boxes (top, bottom, middle, text-top, text-bottom, lengths; CSS 2 10.8), `overflow: clip` clips without
making a formatting context and the two overflow axes compute against each other (CSS Overflow 3), margins collapse
through an inline that holds a block, `<details>` shows only its summary until opened, the summary toggles it and
carries a disclosure triangle, and `toggle` events and name groups follow HTML 4.11 (`tests/pages/details.html`),
percentage heights are of a containing block whose height does
not depend on its content (CSS 2 section 10.5), the legacy `-webkit-box` properties map onto flexbox as the
Compatibility Standard says and `-webkit-line-clamp` shows a vertical `-webkit-box`'s first lines (CSS Overflow 4;
no ellipsis yet), `max-height` and `min-height` bound a box as CSS 2 section 10.7
says, a column flex container of automatic height is as tall as its items' contents (Flexbox 9.9.1), a stretched flex
item is laid out again with its stretched height, so positioned boxes and percentage heights inside follow it
(Flexbox 9.4 step 11), column flex containers shrink their items and flex containers size themselves to their items (Flexbox 9.7
and 9.9), `overflow: auto` boxes scroll with the wheel and `scrollTop`, fixed boxes stay in the viewport, and
scrolling fires `scroll` events at the element or the document (`tests/pages/layout.html`). Known gaps there:
margins and paddings read as computed values (a percentage or `auto` is not turned into px), a box's scroll thumb
cannot be dragged, and there is no `scrollend` event. Styling after a change is incremental: a script's change to an element or its text, and the pointer moving between elements, style again only the subtree of that element's parent; an element that comes is styled on its own, and its siblings again only where a rule has looked at their places among each other (structural pseudo-classes, `+`, `~`) or where the parent became `:empty` or stopped being so, so that adding to `<body>` and taking away again, as scripts do to measure, does not style the page; counters shown by `counter()` and in list markers are counted again across the page afterwards. A `<style>` or `<link>` coming or going still restyles the page, and so do children changing under a form control, a slot, a shadow host or `dir=auto`, or anywhere when `::first-letter` or `::first-line` rules are in force. The rule index is kept while the sheets stay the same. A task that keeps asking for layout gets that time on top of its 8 seconds, but no more than four times them in all. With `:has()` rules, styling notes the `:has()` matches it tries, and after a change it tries again those of the elements the change can reach (its ancestors, and with `+` or `~` their earlier siblings): only an element whose match changed is styled again, with its subtree and later siblings. A shadow root adopting sheets has the rules gathered and indexed again and its host styled again, not the page. Transitions and animations of properties painting does not run style their elements again once per frame, not at each layout read of a task. A sheet is indexed once however many shadow trees adopt it (a page of web components shares a few sheets among hundreds of shadow roots), each tree listing the sheets that style it. Still open: incremental relayout, per-site controls (JavaScript, cookies, images), the security baseline
(script time and memory limits, certificate and mixed-content warnings, per-site exceptions), content blocker
(EasyList-format lists), tab sleeping.


## Milestone 4: the standards pass of November 2026

A pass over HTML, the DOM and CSS for behavior that was guessed rather than specified. Each item has page tests,
and the new pages pass in a reference browser too.

- **Collections and named access.** `getElementsByTagName/ClassName/Name`, `childNodes`, `children`,
  `document.forms` and the other document collections, `form.elements`, `select.options` (an
  `HTMLOptionsCollection`), `selectedOptions`, `table.rows` and `tBodies`, `tr.cells`, `map.areas`,
  `fieldset.elements`, `datalist.options` and `labels` are live (DOM 4.2.10, HTML 2.6). Names on the window, the
  document and forms (HTML 7.2.2.3, 3.1.6, 4.10.3) and `RadioNodeList`. Form owners follow the `form` attribute.
- **Element interfaces and reflection.** Every element of HTML's index has its interface, unknown names are
  `HTMLUnknownElement` (HTML 3.2.2), and IDL attributes reflect their content attributes by type (HTML 2.6.1):
  integers with their defaults, limits and clamps, enumerated attributes limited to their keywords, URLs, `tabIndex`.
  `DOMTokenList` serves `classList`, `relList`, `htmlFor`, `sandbox`, `sizes` and `blocking`, with `supports()`.
- **Form controls.** Values, the dirty value flag, checkedness and selectedness live on the element (HTML 4.10.17),
  so controls outside a document behave, values are sanitized by type, and `reset()` restores the attributes.
  Constraint validation (HTML 4.10.20) with `ValidityState`, the `invalid` event and interactive validation before
  submission; `valueAsNumber`, `valueAsDate`, `stepUp` and `stepDown`; select `add`, `remove` and `length`; the
  `Option` constructor; table `insertRow`, `createTHead` and the rest; progress and meter.
- **Text and ranges.** `innerText` by the rendered text collection steps (HTML 3.2.7), `outerText`,
  `compareDocumentPosition` in tree order, `Range` and `StaticRange` (DOM 5), `contentEditable`,
  `isContentEditable`, `translate`, `draggable`, `checkVisibility`, `getHTML`.
- **The top layer.** Modal dialogs, popovers and `::backdrop` (HTML 4.11.4 and 6.12, CSS Position 4): over every
  z-index and outside their ancestors' clips, with close requests (Esc), light dismiss and `popovertarget`.
  `width` and `height` take `min-content`, `max-content` and `fit-content`.
- **Selectors.** `::marker`, `::placeholder`, `:modal`, `:popover-open`, `:open`, `:valid`, `:invalid`, `:in-range`,
  `:out-of-range`, `:indeterminate`, `:dir()` and `:scope` match as Selectors 4 says (they matched always or never
  before). An unknown pseudo-class makes a selector invalid.
- **UA style sheet.** HTML's rendering rules for `[hidden]`, `slot`, quotes, links, focus outlines, lists, tables and
  form controls, where the sheet had guesses.

## Milestone 4: frames (November 2026)

- **Iframes are nested browsing contexts** (HTML 4.8.5, 7.3): each loads its `src`, `srcdoc` or `about:blank`, runs
  its scripts, is laid out in the iframe's content box and painted there, clipped and scrolled, nested as deep as
  pages make them. The iframe's `load` event fires when its document is in.
- **Windows talk across frames**: proxies with what HTML lets any origin use (7.2.3.1), `postMessage` with
  structured clones, target origins and transferred `MessagePort`s (also to workers), `parent`, `top`, `frames`,
  `length`, child windows by index and by name, `closed`, and `location.href` and `replace()`.
- **Input goes into frames**: clicks, pointer moves, the wheel and typing reach the frame under the pointer or with
  the focus.
- **Same-origin frames share their parent's engine** as realms of their own: `contentWindow` (a stable
  WindowProxy), `contentDocument`, `parent`, `top` and `frameElement` are the objects themselves, messages carry
  their real source, and an about:blank frame has its document at once.
- **Google's reCAPTCHA** widget renders and runs in its frames (the demo at google.com/recaptcha/api2/demo).
- On the way: `border-spacing` as a real property, tables that give rows their extra height, and opacity 0 kept
  invisible under animations of other properties.

## Milestone 4: APIs and CSS from the known gaps (November 2026)

- **Web Animations**: `element.animate()`, `Animation`, `KeyframeEffect`, the document timeline and
  `getAnimations()`. Values go to the animation origin of the cascade, so any property animates and
  `getComputedStyle` sees it.
- **crypto.subtle** on Windows' CNG: digests, HMAC, AES-GCM, AES-CBC and AES-CTR, PBKDF2 and HKDF, with raw and JWK
  keys. **CompressionStream / DecompressionStream** in gzip, deflate and deflate-raw, on a DEFLATE codec of our own.
- **Container queries**: `@container` with `container-type`, `container-name` and size conditions. Before this,
  their rules applied everywhere.
- **::first-letter**, drop caps included.
- `window.name` is the browsing context's name, kept across navigations.
- **Sandboxed frames**: an iframe's `sandbox` applies to its documents and their frames. Without `allow-same-origin`
  a document has an opaque origin of its own (`self.origin` "null", no cookies or storage); without `allow-scripts`
  it is parsed and loaded with scripting off (no scripts, handlers or meta refresh, `<noscript>` shown); forms,
  dialogs, new windows and navigating other windows need their keywords. Navigations between windows check what
  the source may navigate, with the user's transient activation.
- **Link targets**: `_self`, `_parent`, `_top`, `_blank`, a window by name, and `<base target>`.
- **Ports from frames**: a `MessagePort` (or a buffer) sent from a same-origin frame to its top-level parent arrives.
- **::first-line**: the first formatted line takes its styles and is laid out with them, also in a first child block.
- **Public-key crypto.subtle**: ECDSA and ECDH (P-256, P-384, P-521), RSASSA-PKCS1-v1_5, RSA-PSS and RSA-OAEP, with
  raw, SPKI, PKCS #8 and JWK keys.
- **Multi-column layout**: `column-count`, `column-width`, `columns`, `column-gap`, `column-rule` and `column-fill`;
  content is broken between lines and balanced.
- **Animated GIFs** play (frames composed per their disposal, with their delays and loop count).
- **Pictures, videos and audio opened as pages** get documents of their own, centred on a dark page; media elements
  with `controls` get a control bar (play/pause, time, seeking), and videos play on pages without scripts.
- **window.open** (named windows; new ones only for a user action), `opener`, `close()`, and **javascript: URLs**.
- **Text selection**: drag, double and triple click, Ctrl+A and Ctrl+C, painted in the system highlight colours, and
  a real `getSelection()` (Selection API) with `selectionchange`.
- `normalize()` and `isEqualNode()` as DOM 4.4 says; `vh` units and `innerHeight` in frames are the frame's.
- **Focus** as HTML 6.6 says: focus, blur, focusin and focusout from clicks, the Tab key and scripts; change when
  leaving a changed text field; links, tabindex elements and the other focusable areas; Tab order by tabindex;
  Enter and Space activate. `:user-valid` and `:user-invalid` by user validity.
- **::selection**, **container query units** (`cqw`, `cqh`, `cqi`, `cqb`, `cqmin`, `cqmax`) and **column-span: all**.
- **Text control selection APIs** (HTML 4.10.20.8): `selectionStart`, `selectionEnd`, `selectionDirection`,
  `setSelectionRange()`, `setRangeText()` and `select()`, with the `select` event, on the input types they apply to.
- **Scrolling across**: boxes scroll horizontally (shift+wheel or a tilting wheel), `scrollLeft`, `scroll()`,
  `scrollTo()` and `scrollBy()` on elements, and `clientWidth`, `clientHeight`, `clientLeft`, `clientTop` and
  `scrollWidth` as CSSOM View says.
- **filter: blur() and drop-shadow()** (Filter Effects 1), with every function applied in order and clamped after
  each step, nested filters inside out, the root's filter (on the canvas's background too), the containing block a
  filter makes, and the grammar checked strictly; `getComputedStyle` gives the computed value. CSS numbers are read
  by the CSS Syntax grammar, and `<style>` sheets resolve their URLs against the document.
- **backdrop-filter** (Filter Effects 2): what lies behind the box, from its backdrop root (the document or a
  filtered ancestor), painted again, its edges mirrored, filtered and shown in the box with its rounded corners.
- **Declarations checked against their property's grammar**: sizes, margins, paddings, insets, gaps, `flex-basis`,
  colours, `display`, `position`, the filters, the keyword properties (`visibility`, `float`, `clear`, `overflow`,
  `box-sizing`, `white-space`, `text-align`, `flex-direction`...), `opacity`, `z-index`, `order`, `font-weight`,
  `font-style`, `line-height`, `outline` and its longhands, `aspect-ratio`, the shadows, `letter-spacing`,
  `text-indent`, `border-spacing`, `cursor` and the container properties. An invalid value is ignored in style
  sheets and `style` attributes (CSS 2, 4.2), refused by `CSS.supports()`, and dropped by `el.style.x = ...` and
  `setProperty()` (CSSOM 6.7.3), so negative paddings and widths, `width: none`, `float: center` or `z-index: 1.5`
  no longer take effect. `CSS.supports()` and `@supports` now know every property this engine applies (container
  queries, `aspect-ratio`, the shadows and outlines were missing). `overflow: overlay` computes to `auto`, and
  `letter-spacing` takes a percentage of the font size.
- **order** (Flexbox 5.4): flex items are laid out, and grid items auto-placed, in order-modified document order. It
  was kept for `getComputedStyle` but not used.
- **cursor** (CSS UI 4, 6.1): the pointer takes the element's cursor (Windows' own shapes; a `url()` image's
  fallback keyword), and `auto` is the text cursor over text and in text fields, the arrow elsewhere and on buttons.
- **user-select: none** (CSS UI 4, 6.2): such text is not highlighted, not copied, a press on it starts no
  selection, and `getSelection().toString()` leaves it out.
- **Media state pseudo-classes** (Selectors 4, 11; HTML 4.16.3): `:playing`, `:paused`, `:seeking`, `:buffering`,
  `:stalled` and `:muted` (`:volume-locked` never matches); `seeking` is true from a seek's start until `seeked`.
- **The resize steps and the visual viewport** (CSSOM View 13.1, 7.1): `resize` at the window when the viewport
  changes size (it was never fired), then at `window.visualViewport`. The root's metrics are the viewport's and the
  body is measured like any element (it reported the viewport's size); `offsetLeft` of the body is 0. Event handler
  attributes of interfaces made in script run in their place among the listeners (HTML 8.1.8.1).
- **Registered custom properties** (CSS Properties and Values API 1): `@property` and `CSS.registerProperty()`, with
  the syntaxes' data types, lists and keywords; a registered property's value is checked and computed (lengths in
  px, colours as `rgb()`), is inherited or not as registered, and falls back to its initial value. A valid
  `@property` is a `CSSPropertyRule` in `cssRules` (an invalid one is left out, and `insertRule` refuses it). Not yet:
  animating them.
- **crypto.subtle**: AES-KW (RFC 3394) and `wrapKey`/`unwrapKey` with it, AES-GCM, AES-CBC, AES-CTR and RSA-OAEP
  (they always failed); errors in the standard's order; JWK imports of secret keys check `use`, `key_ops`, `ext`
  and `alg`.
- **CSS Font Loading** (`FontFace`, `document.fonts`): faces from URLs or bytes, their descriptors checked, their
  status and promises, the set's `add`, `delete`, `check`, `load`, `ready` and its events; a loaded face of the set
  is used by the page's text at once. Not yet: the faces of `@font-face` rules in the set, and weight and style
  descriptors choosing between faces (the font's own are used).
- **Form entry lists** (HTML 4.10.21.4): one construction for `FormData` and for submissions (disabled fieldsets,
  datalists, the submitter, image buttons, file inputs, `dirname`, `_charset_`), the `formdata` event with
  `FormDataEvent`, `new FormData(form, submitter)` and its errors; line breaks sent as CR LF; a submission goes to
  the window its `formtarget`, `target` or base target names (it went to the form's own window). A link or form
  that targets another window sends that window the request of its own document (its Referer and Origin; it sent
  the target's, `Origin: null` from a frame showing about:blank), and a frame's navigation takes the place of the
  load of its src still to come (that load could follow and replace a form's response). `formnavigate.html`
  passes in Chrome too. So does a script that navigates another window or sets its location, and a new window's
  first page; `document.referrer` is the referrer the document's request carried (it was always ""), and a script
  element's code runs in its own document's realm as the entry and incumbent one, whoever inserted it.
  `referrer.html` passes in Chrome too.
- **Document state** (DOM 4.5, HTML 13.2.3.2, WHATWG Encoding, Beacon): `document.characterSet` (with `charset` and
  `inputEncoding`) is the encoding the document was decoded as (it was always UTF-8): a BOM, the type's charset, a
  `<meta>`, else a same-origin parent's encoding, else the locale's default (windows-1252, or UTF-8 when the bytes
  are); named UTF-8 that is not valid decodes its bad bytes as U+FFFD (it fell back to windows-1252), and a label
  names its encoding (iso-8859-9 is windows-1254). A `blob:` URL's Blob can be navigated to, in a frame or a
  window, with its maker's origin (it could not be loaded). `navigator.sendBeacon` POSTs its data with keepalive
  (it sent nothing) and `hardwareConcurrency` is the real count. `documentstate.html` passes in Chrome too.
  `document.hasFocus()` is true when the window has the system focus, the tab is in front and the focused element
  is in the document or a frame inside it (it was always true); `visibilityState` and `hidden` follow whether the
  tab is in front in a window that is not minimized, with `visibilitychange` when that changes (it was always
  visible). Documents of their own are hidden, without focus. `focusstate.html` passes in Chrome too (its tab switch
  is run here only). `HTMLImageElement.decode()` resolves once the picture is all there and rejects (EncodingError)
  when it is broken, has no source or its source changes first (it resolved at once); `imagedecode.html` passes
  in Chrome too.
- **Pointer capture** (Pointer Events 3, 10): `setPointerCapture`, `releasePointerCapture` and `hasPointerCapture`
  (they did nothing): the capturing element gets the pointer's events and their compatibility mouse events, with
  gotpointercapture and lostpointercapture; other elements' boundary events are held back and go out once the capture
  is let go after the release's mouseup; an unknown pointer is a NotFoundError, an element out of the document an
  InvalidStateError, and with no button pressed nothing is done. `pointercapture.html` passes in Chrome too, the
  same drag made there. Pointer and mouse events' `screenX` and `screenY` are on the screen (they were the client
  point) and a move's `movementX` and `movementY` are how far it is from the last one of its kind (they were 0);
  `pointermovement.html` passes in Chrome too.
- **User Timing** (User Timing 3, Performance Timeline 2): `performance.mark()` and `measure()` make
  `PerformanceMark` and `PerformanceMeasure` entries (between marks by name, times, or start, end, duration and
  detail), read back by start time, type and name and cleared by name, with their errors; `PerformanceObserver` is
  told of them in a task, buffered ones too, and lists `mark` and `measure` as its supported types (they were no-ops,
  and `getEntries()` always empty). `usertiming.html` passes in Chrome too.
- **Window geometry** (CSSOM View 4, 5): `screenX`, `screenY`, `screenLeft` and `screenTop` are the window's place on
  the screen (they were not there), `outerWidth` and `outerHeight` its frame (they were its viewport),
  `devicePixelRatio` the display's scale (it was 1), and the screen's sizes are in CSS pixels, `availWidth` and
  `availHeight` its work area without the taskbar (they were the whole screen). `windowgeometry.html`.
- **Navigation Timing** (Navigation Timing 2, HR Time 3): the time origin is where the navigation started, on the
  epoch's clock (`performance.timeOrigin` was the script host's start); a `PerformanceNavigationTiming` entry (a
  `PerformanceResourceTiming`) has the navigation's type (`reload`, `back_forward`), the response's end, the
  document's interactive, DOMContentLoaded, complete and load times and the unload event of the document before when
  it was of the same origin, and observers are told of it after the load event; the legacy `performance.timing` (epoch
  milliseconds, truncated, 0 for what has not happened) and `performance.navigation` follow it (they were static).
  `navtiming.html` passes in Chrome too.
- **Web Storage** (HTML 12.2): `localStorage` is shared by all the origin's documents and kept on disk (not in a
  headless run), `sessionStorage` by the tab's documents of the origin, survives its reloads and is copied to a
  window it opens (each document had areas of its own that went with it); a change fires `storage` events, as tasks,
  in the other documents that have the area (they were not fired), setting the same value, removing what is not there
  or clearing an empty area change nothing, and past 5 MiB `setItem` throws a QuotaExceededError. `webstorage.html`;
  Chrome fires session storage events ahead of local ones made earlier, and the pane allows over 40 MiB.
- **Page lifecycle** (HTML 13.2.7, 7.4.?): after the window's load event comes `pageshow`, and a document that goes (it
  navigates, its frame does, its tab or the window closes) is unloaded after the documents of its frames: `pagehide`,
  its visibility then hidden, and `unload` (none of them were fired). Load, unload and the page transition events have
  the document as their target; while a document unloads `window.open` gives null and its navigations are dropped.
  A removed frame's document is destroyed without unloading. `pagelifecycle.html`; Chrome unloads a document before
  its frames' documents, and unloads a removed frame's.
- **beforeunload** (HTML 7.4.?, checking if unloading is canceled): before a navigation, reload, traversal to another
  document or closing a tab or the window, the documents there get a `BeforeUnloadEvent` (a string `returnValue`; an
  event handler's value given back cancels it and becomes it; no constructor). When one cancels it or sets its
  `returnValue`, has had a user's activation and is not sandboxed without `allow-modals`, the user is asked whether to
  leave ("Leave site?"), and staying cancels the navigation; a scripted run answers what its `leave:` step says. User
  activation (HTML 6.4.1) now reaches the frames of the document's origin, is consumed in the whole tab, starts anew
  with each document and stays sticky, which `navigator.userActivation` tells (`hasBeenActive`, `isActive`); events
  have the legacy `returnValue`. `beforeunload.html` (Chrome targets the document, not the window) and
  `beforeunloadprompt.html` (scripted run only).
- **Resource Timing** (Resource Timing 3; Fetch, fetch response handover and the TAO check): each HTTP(S) resource a
  document fetches, its network errors too, is a `PerformanceResourceTiming` entry named by the URL asked for, with its
  `initiatorType` (`link`, `script`, `img`, `css` for pictures and fonts of style sheets, `fetch`, `xmlhttprequest`,
  `beacon`, `iframe`, `frame`, `other`), render-blocking status, redirect, response and end times, protocol, status,
  type and sizes (`transferSize`: the encoded body plus 300, nothing being cached). Another origin's response hides
  its detailed times unless its `Timing-Allow-Origin` (every one of a redirect chain) names `*` or the origin, and one
  that is not CORS-same-origin hides its status, type and sizes. A frame's document is its parent's resource only when
  the container navigated it; an iframe whose document made no entry (another origin's, a srcdoc) gets the iframe
  load event steps' entry, which tells only when it began and ended. The buffer holds 250 resource entries unless
  `setResourceTimingBufferSize()` says otherwise, past which `resourcetimingbufferfull` at `performance` (now an
  `EventTarget`) may make room before what does not fit is dropped; `clearResourceTimings()` empties it (both did
  nothing). `resourcetiming.html`; Chrome hides a CORS response's sizes without `Timing-Allow-Origin` and shows an
  opaque image's with it, gives 0 for `transferSize` without it, an opaque entry for another origin's frame and none
  for a srcdoc, and "other" for a module worker's script.
- **Server Timing** (Server Timing; Fetch, fetch response handover): a resource's and a navigation's entry have
  `serverTiming`, the metrics of the final response's `Server-Timing` headers, each a `PerformanceServerTiming` (no
  constructor) with its `name`, `duration` (`dur`, an HTML floating-point number, else 0) and `description` (`desc`,
  else ""), in a frozen array made anew each time it is read. They are there for a secure context's fetches, and a
  resource's only when its TAO check passed (an opaque timing info has none); a navigation's whatever it said. The
  headers are split at the commas outside quoted strings (Fetch: get, decode, and split), and each field read as the
  spec's tests and browsers read it: a token for the name, then after each `;` a token parameter name (ASCII
  case-insensitive, the first of each counting) with a token or quoted-string value, anything else up to the next `;`
  ignored, where the prose of "parse a server-timing header field" lets a name run to the next `;` and a parameter's
  name to the next `=` (past a `;`) and compares names case-sensitively. A navigation from the browser has no client,
  so its document's own secure context counts; and a frame's document has its full timing info, as a top-level one,
  where Fetch keeps it only for a "document" destination. `servertiming.html`; Chrome 156 reads `dur=+.5x` as 0 and
  `dur=1e999` as Infinity, and drops the metrics after one without a name.
- **Paint Timing** (Paint Timing; HTML 8.1.7.3, update the rendering): at each rendering update (a window's paint; in a
  scripted run, about 60 a second, also while it waits for a timer) the documents of the tab in front that have a
  rendering opportunity, its own and those of its frames that are laid out, mark paint timing: `first-paint` once
  one has a paintable element (being rendered, visible, it and its ancestors not fully transparent, its box in the
  scrolling area) and `first-contentful-paint` once one is also contentful (non-empty text, a picture that has come,
  a background picture that has come and is not sized to nothing, a canvas with a context, an svg with graphics, an
  input with a value attribute, a pseudo-element's text). Each is a `PerformancePaintTiming` (`paintTime`, and a
  `presentationTime` of null: the spec lets it be unknown, startTime is then the paint time), reported once to the
  document's own timeline and its observers (a frame's document without scripts gets its window's entries when it is
  reached), and `paint` is a supported entry type. An iframe's load event now waits until its document has completely
  loaded, its pictures, sheets and frames too, and comes after that document's own load event (it came as soon as
  the document was there). `painttiming.html`, `frameload.html`; Chromium marks first paint only once something other
  than the default background is painted, takes a canvas whose context drew nothing as not contentful, and has
  presentation times.
- **Class strings** (WebIDL 3.7.3, 3.13): every interface prototype object has its interface's name as its own
  `@@toStringTag` (147 had none, so a `Blob`, a `FormData` or the window showed as `[object Object]` to
  `Object.prototype.toString`, which libraries tell types apart by), and so do the `CSS` and `console` namespaces. An
  HTML document is an `HTMLDocument`, whose prototype is over `Document`'s (they were one object, so `Document`'s
  class string was "HTMLDocument"); the window's prototype is `Window`'s (`window.constructor` is `Window`), over
  `WindowProperties`; `crypto` is a `Crypto` with its operations on the prototype; `document.implementation` is one
  `DOMImplementation` for each document, which makes doctypes of that document (it was a new plain object each
  time); an element's `dataset` is a `DOMStringMap` and `getClientRects()` gives a `DOMRectList` (it gave an array).
  `classstrings.html` passes in Chromium too.
- **The window's members as WebIDL and HTML have them** (WebIDL 3.7.6, 3.7.7 and 3.13): operations and attributes
  are enumerable, on the window (`Object.keys(window)` lists `setTimeout`, `fetch`, `document`...), on interface
  prototypes, as statics and on namespaces, but an interface prototype's `constructor`; interface objects, legacy
  factory functions (`Image`, `Option`, `Audio`), aliases (`webkitURL`) and namespaces (`CSS`, `console`) are not.
  The classes written in JavaScript had theirs the language's way (none enumerable) and some globals went on the
  window by assignment (enumerable); a native pass after setup sets them (the same pass in JavaScript took about 6 ms
  for each window). `window.event` is the event while the listeners of any target run (DOM 2.10, inner invoke), undefined for those
  of a node in a shadow tree and after, the one before coming back after a nested dispatch, and can be replaced. The
  legacy members are there (HTML 7.2.6, 8.1.3, 16.3.4; CSSOM View 4): the six `BarProp` bars (shown), `status`,
  `external` with its two operations, `captureEvents()` and `releaseEvents()` (also on the document),
  `clientInformation`; `moveTo()`, `moveBy()`, `resizeTo()` and `resizeBy()` move and size only windows a script
  opened, so none here; `originAgentCluster` is true (`document.domain` cannot be set) and `crossOriginIsolated`
  false; `crypto` is an attribute. `oncopy`, `oncut` and `onpaste` are no longer the window's
  (DocumentAndElementEventHandlers), and `onbeforematch`, `oncommand` and `onpointerrawupdate` are there. Against
  Edge the window lacks only the members of APIs not here yet and Chrome's own. `windowmembers.html` passes in
  Chromium too.
- **Trusted events** (DOM 2.2; WebIDL 3.7.7): `isTrusted` is `[LegacyUnforgeable]`, an own accessor of each event
  (enumerable, not configurable, a getter of its own, no setter), so a script can no longer make an event trusted
  by its init dictionary, by assigning it or by `defineProperty`. The events the browser fires are trusted, those
  made in JavaScript with their constructors too (messages from `postMessage` to a window of any origin, a
  `MessagePort`, a `BroadcastChannel` or a worker, server-sent events, abort, dialog, form, media, animation,
  IndexedDB, navigation and font loading events, among others): they are dispatched past whatever the page did to
  `dispatchEvent`, which makes an event untrusted (DOM 2.9) and throws `InvalidStateError` for one being dispatched.
  `createEvent()` and `click()` (a synthetic event with the not trusted flag) make untrusted ones. Cloudflare's
  Turnstile drops a message that is not trusted, so its widget never finished; with its test sitekey it now shows
  "Success!" and hands the page its token, as in Chrome. `eventtrust.html` passes in Chromium too (whose window
  `load` event stays "being dispatched" after it is over, so the page re-dispatches an image's `error` event).
- **One event loop with same-origin frames** (HTML 8.1.2, 8.1.7.3): a same-origin frame shares its parent's engine,
  and now its event loop too. Events its document gets while a script of the parent runs (focus moved into it, say)
  are part of that script's task: promise callbacks wait until the script ends, the time limit is the script's own
  (the frame's events ending had lifted it, so a script that went on running was never stopped), and the slow task
  report covers the whole task. `frames-same.html` passes in Chromium too (headless, it fires focus events only
  when it emulates having focus).
- **document.write() and document.open()** (HTML 8.4): what a script writes while the page is parsed goes right
  after that script, as one input with its other writes (a table written in three calls is one table). A written
  inline script runs at once, and one with `src` is fetched and run before the page's next script; what they write
  goes after them. Without an insertion point (an external script that runs once the page is parsed), `write()` does
  nothing. `open()` makes the document anew: its nodes and the window lose their listeners, and a script-created
  parser builds it from what is written, in no-quirks mode unless the doctype says otherwise, waiting for each
  written external script; `close()` ends it with `DOMContentLoaded` and the window's `load`. A `write()` once that
  parser is through opens the document anew. `docwrite.html` passes 11/11 here and in Chromium.
- **Baselines of inline-blocks** (CSS Align 3, 4.2 and 9.1): an inline-block sits on its last baseline, from its last
  line box or the last block in it that has one, as other browsers place it (it sat on its first line, so a two-line
  button or label stood a line too low beside text). A block-level picture (an image or `<svg>` with `display:
  block`) gives its container no baseline, a table gives an inline-block none, and a block that is a scroll container
  has its last baseline at its bottom margin edge (the legacy rule). hCaptcha's widget, whose logo stood a line too
  low over its links, now lays out as in Chrome. `layout.html` checks it, in Chromium too.
- **An iframe's `frameborder`** (HTML 15.4.3): zero, or a value that is not an integer, takes its border away, as a
  presentational hint an author's rule overrides. reCAPTCHA's frames were 4 pixels too big on each side.
- **A removed frame's built-ins**: once a same-origin frame is removed, the browser's own methods of its window stop
  working, but the language's built-ins (`Array`, `JSON`, `Function.prototype[Symbol.hasInstance]`...) go on working,
  as in other browsers. Pages take them from a frame they make and remove, as ones no script has changed;
  reCAPTCHA's checks with them threw. `frames-same.html` checks it, in Chromium too.
- **A removed frame is destroyed** (HTML 4.8.5, destroy a child navigable; 7.2.2): when its iframe leaves the
  document, the frame goes at once: its timers, animation frames and messages are dropped (they ran until the next
  layout), its old window is closed with no `parent`, `top`, `frameElement`, `opener` or name, its document's
  `defaultView` is null, and no unload events fire, as the spec says (Chrome fires `pagehide` and
  `visibilitychange`). An iframe that is moved gets a new frame, which loads its page again. From the parent, a
  frame's `self`, `window` and `frames` are its `contentWindow`, of any origin. `frames-same.html` and `frames.html`
  check it, in Chromium too (save the unload events).
- **A window's `postMessage` forms** (HTML 9.3.3; WebIDL 3.6, overload resolution): a string second argument is the
  target origin, with the transfer list third; anything else is the options dictionary, an array too, so
  `postMessage(message, [port])` moves no port. A lone message goes to this origin, a list must hold objects, and
  three arguments always take the second as the origin. reCAPTCHA posts that way to itself: the port it moved by
  mistake crossed its channels, and its frames reported two `reCAPTCHA null` errors that Chrome's do not.
  `ports.html` checks it, in Chromium too.
- **Traversal** (DOM 6): `NodeIterator` and `TreeWalker` follow the spec's algorithms. They cannot be constructed,
  their members are on the prototype, and the filter is a function or an object whose `acceptNode` is looked up
  for each node. The filter's answer is an unsigned short, and a filter that runs its own walker throws
  InvalidStateError. A `NodeIterator`'s reference, and the node it is looking at, move when a node is removed (the
  pre-remove steps). Before this, `createNodeIterator()` gave a `TreeWalker`, which never moved, and `NodeFilter`
  was a plain object. When replace all removes the children (`innerHTML`, `textContent`), each child counts as
  removed in turn, as the spec says. Chromium tells its iterators about all of them first, so its reference can end
  up in a removed subtree. Also fixed: a page that replaced a DOM method used by these steps (or the live-range
  steps) could change the tree in the middle of a removal and crash the browser. Changing the tree while they run
  now throws. `traversal.html`.
- **matchMedia** (CSSOM View 4.2; HTML 8.1.7.3, evaluate media queries and report changes): `matchMedia()` gives a
  `MediaQueryList`, an `EventTarget` whose `matches` is evaluated each time it is read and whose `media` is the query
  list serialized (keywords and units in lowercase, `: ` after a feature, spaces around comparisons and ratios,
  numbers as CSSOM writes them). At each frame, after the resize and scroll steps, the lists of each document whose
  viewport has another size are evaluated again in the order they were made, and each whose answer changed gets a
  trusted `MediaQueryListEvent` named change. A list is held weakly, and strongly while it has listeners, so
  `matchMedia(q).addListener(f)` keeps working. `addListener()`, `removeListener()` and `onchange` work, and
  `MediaQueryListEvent` can be constructed. Before this, a list was a plain object with a frozen `matches` and
  listener methods that did nothing. Headless runs now run the resize steps at each frame too, as a window does.
  `matchmedia.html` passes in Chromium too (viewport narrowed over CDP). Not yet: `calc()` in a query is kept as
  written in `media` (Chromium simplifies it), and the features that are fixed here (color scheme, pointer) never
  change, so only the viewport's size brings change events.
- **XMLHttpRequest** (XHR Standard): rewritten to follow the standard's algorithms. `open()` checks and normalizes
  the method (a method other than the usual ones is sent as written, `patch` too) and throws InvalidAccessError for a
  synchronous request in a window with a timeout or response type. `setRequestHeader()` combines repeated headers and
  drops the forbidden ones. `send()` gives the body its Content-Type as the standard says: a charset the page set is
  made UTF-8 in the parsed and serialized type. The events come in the standard's order: readystatechange as the
  state changes, progress as the body comes (at most every 50ms, measured from the last one fired) and once more at
  its end, the upload object's events when a body is sent and something listens, and error, abort and timeout with
  their readystatechange. An upload listener makes a cross-origin request one that is preflighted. `timeout` counts
  from `send()`, even when set later. Response headers are the ones CORS lets the page read, sorted and combined.
  Text is decoded by the final MIME type's charset, else a byte order mark, else an XML declaration (for an XML type),
  else UTF-8; `json` is parsed once, `blob` takes the final MIME type serialized, and `document` parses HTML (its
  encoding from the charset given, else a `<meta>` prescan) or XML, with the response's URL, content type and
  character set. `ProgressEvent`, `XMLHttpRequestEventTarget` and `XMLHttpRequestUpload` are real interfaces. Before
  this, XHR was a thin layer over fetch: no upload object, one progress event, headers neither filtered nor sorted,
  no `overrideMimeType()` decoding and an HTML document never made. `xhr.html`; Chromium fails 13 of its 50 checks,
  each a Chromium difference: it fires progress only once (none for an empty body), rewrites a request Content-Type's
  charset where it stands (even one already UTF-8, or in a type that does not parse), sends no upload progress for an
  empty string body, parses `json` anew each read, drops a `blob` type's parameters, and does not sniff XML as UTF-16
  without a byte order mark. It also holds back the first bytes, fewer than three, of a body to sniff an encoding.
- **The Fetch API** (Fetch Standard 5): `Headers`, the Body mixin, `Request`, `Response` and `fetch()` rewritten to
  follow the standard's algorithms and WebIDL conversions. `Headers` keeps the names' case and its guards (a request's
  drops forbidden headers, a no-cors request's keeps only the safelisted ones, a response's drops `Set-Cookie`, an
  immutable one throws) and iterates sorted and combined, each `Set-Cookie` on its own, over the list as it is at each
  step; `getSetCookie()` too. `Request` and `Response` check what the standard checks (methods, modes, a stream body's
  `duplex`, statuses, a status text, null body statuses) and keep their state internal, with brand checks. Bodies are
  streams made only when wanted: `body`, `bodyUsed`, `arrayBuffer`, `blob` (the Content-Type parsed and serialized),
  `bytes`, `formData` (multipart and urlencoded), `json`, `text` and `textStream`; `clone()` tees a stream, and a
  Request made from another takes its body through a proxy. `fetch()` settles once the response's head has come and
  its body is a byte stream that gets each piece as it arrives; aborting rejects it, or errors a body still coming
  (a clone's too). Request modes: `cors` (CORS checks and preflights), `same-origin` (another origin is a network
  error, at any redirect), `no-cors` (another origin's response is opaque, and must come by following redirects).
  Redirect modes: `follow`, `manual` (an `opaqueredirect` response) and `error`. Responses are `basic`, `cors` (only
  the headers CORS exposes) or `opaque`, `redirected` and `url` (no fragment) as the standard says, with no body for
  HEAD or a null body status. `data:` and `blob:` URLs answer `200 OK`. Before this, `fetch()` resolved only once the
  whole body had come, and `Headers`, `Request` and `Response` were plain objects that checked almost nothing (no
  modes, redirect modes, response types or guards). `fetchapi.html`; Chromium fails 5 of its 48 checks, each a
  Chromium difference: it ignores a non-null `window`, gives `blob()` the Content-Type lowercased as written instead
  of parsed and serialized, refuses a stream body over HTTP/1.1, and gives HEAD and 204 responses an empty body stream
  instead of none.
- **The File API** (W3C File API): `Blob` and `File` keep their bytes, type, name and time internal (no own
  properties), with the constructors' WebIDL conversions (the parts as a sequence of strings, BufferSources and
  Blobs, then the options in order; a resizable buffer refused), the type lowercased or emptied when not printable
  ASCII, `endings: "native"` (CR LF here), `lastModified` as a long long, and `slice()` with [Clamp] positions from
  the end. `stream()` is a byte stream fed in a task, and `text()`, `arrayBuffer()`, `bytes()` and `textStream()`
  read it. `FileReader` follows the read operation: `readyState` and the constants, `loadstart`, `progress` (every 50ms
  or so, and once all is read), `load` or `error`, `loadend`, each in a task, with `InvalidStateError` for a second
  read, `abort()` dropping what is queued, and a new read from a handler ending the old one without its `loadend`.
  `readAsText` takes the label given, else the Blob type's charset, else UTF-8 (a byte order mark wins);
  `readAsDataURL` uses the type, or none; `readAsBinaryString` too. `FileReaderSync` in workers.
  `URL.createObjectURL()` and `revokeObjectURL()` check their arguments, and the latter parses its URL. Responses'
  and XHR's Blobs keep the type they were given. Before this, Blob and File were plain objects with own `type`,
  `size` and `_d`, `slice()` took no negative positions or type rules, and FileReader had only `load` and `loadend`,
  no constants, `abort()`, binary strings or encodings. `fileapi.html`; Chromium fails 4 of its 31 checks, each a
  Chromium difference: `readAsText` ignores the Blob type's charset and does not trim the label, `readAsDataURL`
  writes `application/octet-stream` for no type, and `abort()` after a read keeps the result.
- **ElementInternals** (HTML 4.13.7): `attachInternals()` with its checks, the internals' shadow root, custom
  states and `:state()`, ARIA, and form-associated custom elements: their value in entry lists, `setValidity()` and
  the validity API (`:invalid` and the form's checks see it), `form`, `labels`, `form.elements` and `:disabled`,
  and the callbacks `formAssociatedCallback`, `formResetCallback` and `formDisabledCallback` in the DOM's order.
  Not yet: `formStateRestoreCallback` (no state is restored), and the owner a form attribute's target coming or
  going gives.
- **@scope** (CSS Cascading 6, 2.5): its rules apply only in the subtrees of their scoping roots, down to and not
  into their limits; `:scope` is the root, relative selectors and `&` start from it, scopes nest, and one with no
  start is the `<style>`'s parent. Its rules applied everywhere before. Scope proximity
  is in the cascade (after specificity, before order of appearance: the nearer scoping root wins).
- **XPath 1.0** (`document.evaluate`, `XPathEvaluator`, `XPathExpression`, `XPathResult`): every axis, node test,
  operator and function, the four value types and their conversions, the ten result types, HTML's lower-case names.
  An iterator stops (InvalidStateError) once a node of the document changes. A variable reference is an error:
  DOM XPath has no way to bind one, and XPath 1.0 makes an unbound one an error (Chrome lets them through).
- **Live ranges** (DOM 5.5): a `Range` moves with the tree as insert, remove, replace data, `splitText` and
  `normalize` say, also for the changes ranges make themselves. Ranges are held weakly; while any is alive each
  change to a child list or to text is told to script (about 9 microseconds a change with 20 ranges).
- **DocumentType nodes** (DOM 4.6): the parser's DOCTYPE is a node in the document, `document.doctype`,
  `createDocumentType()`, serializing one. Inserting checks the DOM's pre-insert and replace validity (one doctype
  before one element in a document, no text there; HierarchyRequestError, NotFoundError as DOMExceptions), and
  `before`/`after`/`replaceWith` go by the viable sibling. Every DOM interface's prototype has its class string
  (`[object Text]`, WebIDL 3.7.6).
- **Documents made by script** (DOM 4.5, HTML 8.5.1): `DOMParser`, `createHTMLDocument()` and `createDocument()`
  give real Document nodes with trees of their own (head, doctype and quirks mode kept), whose scripts do not run
  and whose custom elements are not upgraded; `ownerDocument` follows creation, insertion, `adoptNode` and
  `importNode`; `defaultView` is null and `title` reads their own title element.
- **ImageBitmap** (HTML 8.10.6): `createImageBitmap()` from a canvas, image, video, ImageData, Blob or another
  bitmap, with a source rectangle (past the edges, negative sizes), resizing (`pixelated` or smooth), `flipY`, and
  `close()`; `drawImage`, `createPattern` and WebGL's `texImage2D`/`texSubImage2D` take a bitmap. Failures reject.
- **OffscreenCanvas** (HTML 4.12.5.3), in windows: 2D and WebGL contexts (the 2D one an
  `OffscreenCanvasRenderingContext2D` of its own), `transferToImageBitmap()`, `convertToBlob()`, drawing one, and
  `transferControlToOffscreen()` (the placeholder shows what is drawn at once, where browsers wait for the next
  frame). Not in workers yet: they have no canvas.
- **File inputs** (HTML 4.10.5.1.18): activating one opens the Windows file dialog (several files with `multiple`, the
  `accept` types first; a script's `click()` needs a user's activation), then input and change events, or cancel.
  `files` is a `FileList` of `File` objects read from disk when their bytes are wanted, shared as the spec says with
  a `DataTransfer` it was set from; `value` is `C:\fakepath\` and the name; required, reset. Forms submit
  `multipart/form-data` and `text/plain` as well as urlencoded, and `fetch()` sends a `FormData` body as multipart
  (it was urlencoded, without its files). FormData makes a Blob entry a File (`blob` or the name given).
- **Color inputs** (HTML 4.10.5.1.16): a swatch of the colour that opens the Windows colour dialog (a new colour is the
  value, with input and change events); the value takes any CSS colour as `#rrggbb` (it took only `#rrggbb`).
  `showPicker()` (4.10.5.4) opens a file or color input's picker with a user's activation (NotAllowedError without,
  InvalidStateError on a control that cannot change).
- **A calendar for date inputs** (HTML 4.10.5.1.7-.12): date, month, week and datetime-local fields have a ▾ that
  opens the Windows month calendar (so does `showPicker()`); the day chosen is the value as the type writes it (the
  ISO week for week, the time kept for datetime-local), with input and change events. Typing still works.
- **Keyboard events** (UI Events 5.2): pages get keydown, keypress and keyup (they got none) at the focused element or
  the body, with key (the character typed with shift, or the key's name), code (the physical key), keyCode,
  charCode, which, location, repeat and the modifiers; a cancelled keydown or keypress types nothing and runs no
  shortcut but the browser's own (new tab, close tab, next tab).
- **Editing** (HTML 6.8, Input Events 2): `contenteditable` elements and `designMode` documents can be typed in (they
  were only reported editable). Typing, Backspace, Delete, Enter (a new paragraph: the block split, or a `<div>` in a
  host of plain text) and Shift+Enter (a `<br>`) each come with a trusted, cancelable `beforeinput` and an `input`
  with `inputType` and `data` at the editing host (the body in designMode). The results match Chrome's DOM key by
  key: blocks join across their edge as one text, the white space formatting the source between them is passed over
  and removed, an emptied block or host keeps a `<br>` to hold its line, typed spaces alternate no-break and normal
  ones where they would collapse, and the caret goes into text where text is either side. Left and Right move by a
  character (Shift extends the selection), Up, Down, Home and End by the lines laid out; a press in a host puts the
  caret at the nearest place in it, and focusing a host puts it at its start. The caret is drawn in the text's colour,
  also on an empty line. A `<br>` now has a box (where it ends its line), as in Chrome.
- **Editing by words and the clipboard** (Input Events 2, Clipboard API 5): in an editing host, Ctrl+Right and
  Ctrl+Left move by words as Chrome does on Windows (to the start of the next word, over the space after it; back to a
  word's start, stopping at the end of the line before), with Shift extending the selection; Ctrl+Backspace and
  Ctrl+Delete delete as far (`deleteWordBackward`, `deleteWordForward`). Ctrl+A selects all of the host, from its
  first text to its last. Copy, cut and paste fire cancelable `ClipboardEvent`s at the host with a `clipboardData`: a
  cancelled copy or cut puts what script set there on the clipboard; a cut deletes the selection (`deleteByCut`); a
  paste inserts the clipboard's text (`insertFromPaste`, the text in `dataTransfer`), each line after the first a new
  paragraph. `editwords.html` matches Chrome step by step. A text control now gets an `input` event only when a key
  changed its value (Ctrl+A no longer fires one), and an editing host gets none from the browser beyond its own.
  Headless runs keep a clipboard of their own.
- **Editing commands** (Editing APIs draft, Input Events 2): `document.execCommand` does bold, italic, underline,
  strikeThrough, insertText, delete, forwardDelete, insertParagraph, insertLineBreak and selectAll where the selection
  is in an editing host (else it returns false), with `input` events and no `beforeinput`; Ctrl+B, Ctrl+I and Ctrl+U
  format with both. Formatting wraps the selected text in `<b>`, `<i>`, `<u>` or `<strike>`, joining a neighbour, or,
  when all of it has the style, splits the elements that give it round the text. `queryCommandSupported`, `Enabled`,
  `State` and `Value` answer for them. A new paragraph or line break makes the spaces either side of it show, as
  typing does. `insertHTML` puts its markup where the selection was (spaces next to it kept from collapsing, text
  either side joined), `createLink` wraps the selection in a link or puts one of the URL at the caret, and `unlink`
  takes the selection out of links, splitting them, with Chrome's input types ("", insertLink, ""). `foreColor`,
  `backColor`, `hiliteColor`, `fontName` and `fontSize` put the selection in a `<font>` (color as #rrggbb, a legacy
  size 1 to 7) or a `<span>` with a background colour, setting one round just it again; `removeFormat` takes it out of
  the inline formatting elements (formatRemove); `insertHorizontalRule` splits its block round a rule.
  `editformat.html` matches Chrome in all 35 cases. `queryCommandValue` is "" for all but the justify commands, as the
  draft has it (Chrome gives bold's and the lists' state as "true" or "false"). `styleWithCSS` (and `useCSS`) makes
  the format and value commands put the text in a `<span>` with a style instead (font-weight, font-style,
  text-decoration-line, color, font-family, a font-size keyword), a span round just the text taking another line,
  and taking a style off takes the property out of a span's style, with or without it; `defaultParagraphSeparator`
  (div or p) is what a new paragraph out of no block and an aligned loose line are made of. `editcss.html` matches
  Chrome but for a separator it does not take, for which Chrome gives true (the draft: false). Making a list takes
  what an indentation holds as the paragraphs, so it gets its list inside it, and the first thing in a simple
  indentation after a list of the kind joins that list as a list of its own (the indentation going once empty):
  `editlistindent.html` passes the 18 web-platform-tests cases with a blockquote (Chrome 11: it flattens where the
  draft nests).
- **Typing style** (Editing APIs draft 2.2, state and value overrides): bold, italic, underline, strikethrough and the
  value commands with nothing selected (`execCommand`, or Ctrl+B, Ctrl+I and Ctrl+U, which fire `beforeinput` and no
  `input`) change nothing yet, but `queryCommandState` answers as they will be and the text typed next gets them,
  nested as Chrome nests them (`font` and the background `span` outside, then `b`, `i`, `u`, `strike`); a second
  bold cancels the first and moving the caret drops them. As the draft's tests have it they last through a delete, a
  new paragraph or line and the block commands, where Chrome drops them on a delete and a block command.
  `edittyping.html` passes 15/15 (Chrome fails the 2 cases where it drops them, and puts one text in a node of its own).
- **Lists, indenting and alignment** (Editing APIs draft 7): `insertOrderedList` and `insertUnorderedList` make each
  selected paragraph (a block, or a run of text up to a `<br>`, cut out of a block that holds more) an item of a list,
  a `p` or `div` becoming the `li`, joining a list of the kind next to it; when all are in such a list they come out
  of it as `div`s (an item of a nested list goes up a level), and items of the other kind move into one of their
  own. `indent` puts a paragraph in a blockquote styled as an indentation (`margin: 0 0 0 40px; border: none;
  padding: 0px`), or a list item into a list of its own inside its list; `outdent` takes it out of the nearest
  indentation or list. The justify commands put paragraphs in a `div` with `text-align`, after taking off the
  alignment set on what is all selected. Each takes the outermost element that holds only selected paragraphs, as
  the draft's block-extended range does, and a `<br>` left ending a line before a block goes. `editblocks.html` has
  the results of the draft's own tests (web-platform-tests editing/data) for the same markup; Chrome differs from
  them in 25 of its 42 cases (it puts a list inside the paragraph, an item inside an item when outdenting,
  `text-align` on the paragraph itself, and merges or nests what insertHTML puts in).
- **insertHTML's disallowed ancestors** (Editing APIs draft 7.20): what `insertHTML` (and a paste) puts in is taken
  out of an element that may not hold it, which is split round it: a block out of a paragraph, heading, `pre` or
  inline element, an item, term or heading out of one of its kind, a link out of a link; then an item outside a list
  becomes a `div`, a term or description outside a `dl` goes into one, table parts outside a table give their content,
  and a `pre` inside a `pre` its text.
- **Specified values read back serialized** (CSSOM 6.7.2, CSS Color 4 15, CSS Values 4 10.10): `element.style` and a
  rule's style give their values as other engines serialize them, not as written: colours of the legacy forms as
  `rgb()` or `rgba()` (alpha in the fewest digits that keep its 8-bit value, as computed colours now too), numbers
  shortest, units and keywords lower case (font, animation, counter and grid line names as written), `url()` and
  strings double-quoted, commas and slashes spaced, `calc()` simplified, a 0 length `0px`, the box-side shorthands
  shortest, `flex` in three parts, shadows colour first and `inset` last, `transition` without its initial values;
  custom properties and values with `var()` as written. `cssText` drops invalid values, and a change through the
  CSSOM rewrites the attribute serialized.
- **Declaration blocks** (CSSOM 6.7): a style holds longhands. `margin`, `padding`, `inset`, `border` (with its
  `border-image` reset) and its width, style, colour and side shorthands, `border-radius`, `flex`, `overflow`, `gap`,
  `place-*`, `transition`, `background` (its layers' image, position, size, repeat, attachment and boxes, and a
  colour), `font` (with the longhands it resets), `animation`, `outline`, `list-style`, `text-decoration`, `columns`,
  `flex-flow`, the logical pairs (`margin-block`, `padding-inline`, `inset-block`, `scroll-margin-*`,
  `border-block-width` and the like), `border-block` and `border-inline` and their sides, `column-rule`, `grid-row`,
  `grid-column` and `grid-area` (a line left out repeats a line name, else is auto), `grid-template` (with its area
  strings and line names), `grid` (a template, or auto-flow on one side), `container`, `overscroll-behavior`,
  `text-emphasis` and `mask` (its layers' image, position, size, repeat, origin and clip, composite and mode) set theirs, those left out to their initial values (CSS Cascade 4, 3; Chrome gives some as
  `initial`), a later declaration of a property goes last, `setProperty()` changes one in
  place, and a shorthand reads back from its longhands when they are all there with one priority. `cssText` writes
  the shorthand with the most longhands whose value can be said, where the first of them is, else the longhands.
  `length`, `item()`, `style[i]` and `getPropertyPriority()` list and answer for the longhands, on elements and on
  rules. A keyframe's `keyText` is in percentages. `cssomvalues.html` passes 119/119 (Chrome all but the two cases
  of left-out longhands); `cssomshorthands.html` passes 17/17 (Chrome all but three: left-out parts of a logical
  border side and of `text-emphasis` given as `initial`, and `border-block: none`, which it reads back as "").
  A block and a style take only CSS properties (those of the specifications and the Compatibility Standard's
  `-webkit-` aliases) and custom ones: a declaration of another name is dropped and `setProperty()` ignores it,
  and it is no property of the style (`'foo' in el.style` is false; assigning it makes an ordinary property). A
  rule's `setProperty()` with a value the property does not take keeps the one it had (it dropped it), and
  `element.style` and `dataset` are the same object each time. `cssomproperties.html` passes in Chrome too, but for
  the order of a computed style's longhands (below).
- **Text fragments** (URL Fragment Text Directives; CSS Pseudo 4, 3.5): a link ending in
  `#:~:text=[prefix-,]start[,end][,-suffix]` (several joined by `&`) finds that text in the page, case aside, at word
  boundaries, white space collapsed, a start and end spanning blocks; the first match is scrolled to the middle of
  the view and every match is painted as `::target-text` (by default in the Mark colours, as the spec has it; Chrome
  paints it light purple) until the user clicks. The directive is no part of the document's URL (`location.hash` and
  `href` leave it out), and there is a `document.fragmentDirective`. Not in frames. `textfragment.html` passes here
  and in Chrome, which finds the same matches.
- **Web Audio, offline** (Web Audio API 1.1): `OfflineAudioContext` renders a graph of `GainNode`, `OscillatorNode`
  (sine exact, the others band-limited from their Fourier series, as `PeriodicWave`s are), `AudioBufferSourceNode`
  (linear interpolation, loops, offset and duration), `ConstantSourceNode` and the destination, a render quantum of
  128 frames at a time, with channel up- and down-mixing (speakers and discrete), every `AudioParam` automation
  (`setValueAtTime`, linear and exponential ramps, `setTargetAtTime`, `setValueCurveAtTime`, cancelling) and
  parameters driven by nodes; `AudioBuffer`, start and stop to the frame, `ended`, `complete` and `statechange` in the
  spec's order (Chrome fires `complete` before the promise's callbacks). The graph is rendered in C++
  (`webaudio.cpp`). `decodeAudioData()` decodes what Media Foundation's source reader can (WAV, MP3, AAC, FLAC
  and the rest Windows has codecs for) to float samples, resampled to the context's rate by a windowed sinc, in a
  task of its own, detaching the ArrayBuffer (`EncodingError` when there is no audio). `webaudio.html` passes 21/21.
- **Web Audio's other nodes** (1.8 to 1.31): `BiquadFilterNode` (the eight types from the spec's cookbook formulas,
  `getFrequencyResponse()`), `IIRFilterNode`, `DelayNode` (in a feedback cycle at least a render quantum, as the spec
  has it; Chrome adds a quantum), `StereoPannerNode` (equal power), `AnalyserNode` (time-domain data, and frequency
  data through a Blackman window, an FFT and smoothing; it takes in its input whether or not it is connected on),
  `DynamicsCompressorNode` (the spec's 6 ms look-ahead, envelope follower and make-up gain; `reduction` is the gain
  it applies in dB, which Chrome gives without the make-up gain), `WaveShaperNode`, `ChannelSplitterNode` and
  `ChannelMergerNode` (connections by output and input index), with their factory methods, constraints and errors.
  `webaudio-nodes.html` passes 23/23 (Chrome all but those three). `PannerNode` and the context's `AudioListener`
  (6): the source's azimuth round the listener, equal-power panning, the inverse, linear and exponential distance
  models and the sound cone, from a-rate positions and orientations; `webaudio-panner.html` passes 11/11 here and
  in Chrome. `ConvolverNode` (1.17): mono or stereo input with a response of 1, 2 or 4 channels (true stereo),
  normalized by its RMS power as the spec computes it, by uniformly partitioned overlap-save FFT convolution in
  128-frame parts, so long reverbs stay cheap; its five cases in `webaudio-nodes.html` match Chrome.
- **Web Audio, live** (1.2): `AudioContext` renders to the default output device in shared mode (WASAPI), on a
  thread of its own, at the device's rate unless it is given one (then resampled); it starts at once (no user
  activation is recorded here; Chrome waits for a gesture), with `statechange`, `suspend()`, `resume()`, `close()`,
  `currentTime`, `baseLatency` and `getOutputTimestamp()`, and the `ended` events of its sources. `webaudio-live.html`
  passes 6/6.
- **Selection.modify() by lines and sentences**: a line up or down keeps the caret's column, as the browser lays the
  lines out (from the first or last line, to its start or end), `lineboundary` goes to the line's start or end, and
  a sentence to the next or previous of ICU's sentence boundaries in the block (`sentenceboundary` to the current
  one's start or end). `selmodlines.html` passes 14/14 here and in Chrome.
- **CDATA sections and processing instructions** (DOM 4.12, 4.13): an XML document's are nodes of their own (types
  4 and 7, `CDATASection` a `Text`, `ProcessingInstruction` with its `target`), cloned, compared and serialized back
  as they were; `createCDATASection()` is for XML documents only and refuses `]]>`, `createProcessingInstruction()`
  wants a name and refuses `?>`; in an HTML document a processing instruction serializes as `<?target data>` (Chrome
  writes `<?target data?>`). `cdatapi.html` passes 8/8.
- **The selection's range** (Selection API 2): `getRangeAt()` gives one live Range while it spans the selection, after
  changes to the tree too; a change to that Range (`setStart()`, `selectNodeContents()`, `collapse()`...) moves the
  selection, forward; a Range given to `addRange()` becomes the selection's; the Selection's own methods give it a new
  one. `selrange.html` passes here and in Chrome.
- **Copying and pasting markup** (Clipboard API 5 and 7, Input Events 2): copying a selection puts its markup on the
  clipboard next to its text (Windows' "HTML Format"), in the inline elements round it up to its block, and a copy
  handler's `text/html` goes there too; pasting into editable content gives the paste event's `clipboardData` and
  beforeinput's `dataTransfer` both kinds and puts the markup in, as insertHTML does, without scripts, styles, frames,
  plugins, event handler attributes, `javascript:` URLs or comments. `editpaste.html` checks it on the test runner's
  own clipboard (headless only, so it never touches the user's).
- **Undo and redo** (Editing APIs 8, Input Events 2): Ctrl+Z undoes the last edit in an editing host, Ctrl+Y and
  Ctrl+Shift+Z redo it, and `execCommand('undo'/'redo')` too, with historyUndo and historyRedo events; the selection goes
  back where it was. Each edit keeps the mutations it made and undoing makes their inverse, so nodes keep their
  identity; typing runs on in one step. `editundo.html` matches Chrome step by step.
- **Mutation records** (DOM 4.3): records now carry the old value of an attribute or of character data when the
  observer asked for it, and a childList record the added or removed node's siblings; a node moved elsewhere is first
  removed from where it was, in a record of its own (it was not reported). `mutationrecords.html` passes in Chrome
  too. innerHTML, textContent, innerText and replaceChildren replace all in one record, and a fragment's children
  (as `append` and the like make of the nodes they are given) come in one record and leave the fragment in another,
  as the standard has it.
- **The caret in view and its column**: after typing, deleting or moving the caret in editable content, each scroll
  container round it (innermost first) and then the page scroll as little as shows it, to whole pixels, the caret
  measured from its line's top as tall as its font, as Chrome measures it. Up and Down keep the column a run of them
  began in, across shorter lines. `editscroll.html` matches Chrome's scroll offsets and caret places step by step.
- **plaintext-only** (HTML 6.8.1): in a `contenteditable="plaintext-only"` host, Enter and Shift+Enter insert a newline
  in the text (`insertLineBreak`), and formatting is not enabled (no Ctrl+B, `execCommand('bold')` false), as in
  Chrome; `editplain.html` passes in both.
- **Right-to-left scroll containers and static positions** (CSSOM View 7, CSS 2 10.3.7): content overflows a
  right-to-left scroll container to the left, where it starts at its right edge; `scrollLeft` runs from 0 down to minus
  the range, clamped there by scripts and the wheel, and the thumb is on the left. An absolutely positioned box with
  `left` and `right` auto in a right-to-left block, flex or grid container goes at the right of its static position.
  `rtlscroll.html` passes in Chrome too. Multi-column columns run from the right in right-to-left content (CSS
  Multicol 1, 4.1), the column rules between them; `multicolrtl.html` passes in Chrome too.
- **An XML parser** (XML 1.0, Namespaces in XML 1.0): DOMParser's XML types, `XMLHttpRequest.responseXML` (and the
  "document" response type) and `createDocument` give XMLDocuments of their type, the markup parsed as XML: names as
  written, elements and attributes in the namespaces their prefixes and defaults name, attribute values normalized,
  character references and internal general entities expanded, the doctype made; markup that is not well-formed
  (mismatched tags, an undefined entity or prefix, two roots, `]]>` in text, a doubled attribute, `--` in a comment,
  forbidden characters) gives a document holding a parsererror element, as the HTML standard has it (Chrome puts its
  own inside what it did parse). `xmlparse.html` passes in Chrome too. The test server now serves `.xml` as
  application/xml.
- **XML serialization** (DOM Parsing 3.2): XMLSerializer, and innerHTML and outerHTML in XML documents, write XML:
  namespace declarations where a namespace needs one (an attribute's prefix kept where free, as browsers keep it,
  else ns1, ns2...; the standard makes one every time), childless elements closed in their start tag (" />" for an
  HTML void element), text and attribute values escaped. Setting innerHTML or outerHTML in an XML document parses
  XML in the namespaces in scope (a SyntaxError when not well-formed; outerHTML in its parent's, and a
  NoModificationAllowedError under the document). `xmlserialize.html` passes in Chrome too.
- **Computed styles of pseudo-elements** (CSSOM 9): `getComputedStyle(element, pseudo)` gives the pseudo-element's
  style (it gave the element's): ::before, ::after, ::marker, ::first-letter, ::first-line, ::selection,
  ::placeholder, ::backdrop and ::file-selector-button, named with their colons (one for the four of CSS 2) in any
  case, whether or not they have a box (their rules are kept, or what they inherit made when asked); an unknown name
  gives an empty style, and one without a colon the element's, as the standard reads it (Chrome takes "before" alone
  for ::before). `pseudocomputed.html`.
- **Computed style objects** (CSSOM 9 and 6.7): `getComputedStyle` gives a `CSSStyleDeclaration`, of the prototype
  `element.style` has, with its readonly flag set: `setProperty`, `removeProperty`, setting `cssText` and assigning a
  CSS property throw a NoModificationAllowedError, `cssText` is empty and `parentRule` null. It lists the longhands
  (`length`, `item()` and the indices; the set Chrome 156 lists) in code-unit order (Chrome lists its `-webkit-` ones
  last), and is live: each read takes the styles as they are then. Out of the document it has no declarations and
  every value is empty. A custom property is read with `getPropertyValue()` only, not as a property of the object, and
  `content: normal` reads `none` on ::before and ::after (CSS Content 3). The operations of any declaration take a
  property's CSS name in any ASCII case and no camel-cased one, and ignore a priority other than `important` (6.7.3); a
  rule's style is a `CSSStyleDeclaration` too. `Object.keys` gives the indices (WebIDL; Chrome lists every property
  name as well). `cssomproperties.html`.
- **Computed values kept for scripts** (CSS Cascade 4, 4.4; CSSOM 9): about 290 properties the engine has no field
  for (the animation, transition, grid, counter, `font-variant`, scroll, SVG paint and text decoration longhands among
  them) keep their computed values from style sheets as from style attributes: initial values, inheritance, `inherit`,
  `initial` and `unset`, lengths absolute, times in seconds, angles in degrees, colours as `rgb()` (and `currentcolor`
  read as each element's colour), opacities clamped, counters with their numbers, `font-stretch` as a percentage,
  corner shapes as `superellipse()`, components in their canonical order. Their grammars are checked, so an invalid
  declaration does not override a valid one (the grid ones as strictly as Chrome: no adjacent line names, fixed tracks
  only beside an automatic repeat, a grid line's integer not 0), and the shorthands that set them do (`font`,
  `font-variant`, `white-space`, `text-wrap`, `animation`, `transition`, `text-decoration`, `scroll-margin`,
  `scroll-padding`, `contain-intrinsic-size` and others). `white-space` is a shorthand of `white-space-collapse` and
  `text-wrap-mode` (CSS Text 4), which lay text out. `kept-values.html`; Chrome differs where the specifications say
  otherwise:
  `speak` takes CSS Speech 1's `auto`, `never` and `always` (Chrome its older keywords), `resize` takes no `auto`,
  `ruby-overhang: none` stays `none`, `offset-rotate`'s initial value is `auto` (Chrome writes `auto 0deg`),
  `animation-duration: auto` and `text-size-adjust: none` stay as they are (Chrome writes `0s` and `100%`),
  `-webkit-text-stroke-width`'s `thin`, `medium` and `thick` are 1px, 3px and 5px (Chrome makes them 1/48, 3/48 and
  5/48 of the font size), and counter-reset takes `reversed()`.
- **File inputs and ::file-selector-button** (HTML 15.5.9, CSS Pseudo 4 4.4): a file input shows its button ("Choose
  File") and then what was chosen ("No file chosen", the file's name, or how many), the button drawn in its
  `::file-selector-button` style (background, border, radius, padding, colour and font; display none hides it), with
  its margin-inline-end before the text. It is as wide as 34 digits or as its button and text, whichever is wider (the
  standard says nothing; Chrome makes it wider by its button's width less about 2.5em, 307px by default against 253).
  `filebutton.html` passes in Chrome too.
- **Custom highlights** (CSS Custom Highlight API 1, CSS Pseudo 4 3.1): `Highlight` (a set of ranges, live or
  static, with a priority and a type) and `CSS.highlights` (a `HighlightRegistry` naming them), with their setlike and
  maplike methods and errors; `::highlight(name)` rules give each name a colour and background, by highlight
  inheritance, and what the ranges cover is painted with them (by priority, then as registered; under the
  selection). The ranges are read each time the page is painted. `highlights.html` passes in Chrome too, and its
  painted boxes match Chrome's to a pixel.
- **An object's document** (HTML 4.8.7): an `<object>` showing a document has its `contentDocument` (same origin) and
  `contentWindow`, and `getSVGDocument()` on iframe, object and embed gives an SVG document. Objects and embeds that
  show a document are among the window's frames (`window[i]`, by name too), in the order of their elements, as the
  standard has it (Chrome lists an object's after an embed's whose document came first). In `objectembed.html`.
- **Selection.modify()** (Selection API 2, a draft): moves or extends by characters, words (as Ctrl with the arrows),
  and to a paragraph's or the document's start or end (in content that shows), left and right by the text's direction.
  `selmodify.html` passes in Chrome too. Moving forward by a word now stops at the end of a line after a word, as in
  Chrome.
- **Copy events for the page's selection** (Clipboard API 5.2): Ctrl+C outside editable content fires a cancelable
  `copy` at the element the selection ends in; cancelled, what script set on `clipboardData` goes on the clipboard.
  `copypage.html` checks it (the clipboard pages are not run in the reference browser, which would use the user's
  clipboard).
- **The caret blinks** at the system's rate (not at all when Windows is set not to), in text fields and editable
  content, shown again at each key and press; headless runs always draw it.
- **Subgrid** (CSS Grid 2, 9): `grid-template-columns` and `-rows` take `subgrid` with a line-name list
  (`repeat()` and `repeat(auto-fill)` of names). A grid item that is a grid takes the tracks it spans in its parent:
  its items size the parent's tracks in its place, its margin, border and padding are extra margin for the items at
  its edges, half the difference between its gap and the parent's is extra margin for the others, its lines have the
  parent's names and the areas' `-start`/`-end` names besides its own, items placed past its span are put into it, and
  it is stretched. Subgrids nest and work in both axes; an absolutely positioned one is not a subgrid. Laid out as
  Chrome lays them out, but for an automatic span, which comes from the line names as the standard says (Chrome spans
  one track). `getComputedStyle` gives a subgrid's own line names and, for any grid, its tracks as laid out in pixels
  with their line names (it gave nothing); `row-gap` reads `normal` only when it is.
- **Right-to-left text** (CSS Writing Modes 4, 2; HTML 15.3.5; the Unicode Bidirectional Algorithm through ICU):
  `direction` and `unicode-bidi` lay text out (they were only reported). The `dir` attribute, `bdi` and `bdo` get the
  standard's styles. Each line shows its words in the order the bidi algorithm gives: right-to-left runs reversed,
  numbers and left-to-right words kept, isolated or embedded inline elements, and overrides. A right-to-left line
  starts at the right, `text-align` start and end follow it, and so does `text-indent`. In a right-to-left container,
  an over-constrained block goes to the right, list markers go right, and flex rows and grid and table columns run
  from the right. Flow-relative margins, padding, borders, insets, corners, floats and clears map by the direction.
  The positions match Chrome's. Lists and `dd` now indent with `padding-inline-start`/`margin-inline-start`, as in
  Chrome.
- **SVG text and images** (SVG 2, 11 and 12.3): `<text>` and `<tspan>` are drawn in their fonts and fills from x and
  y (each list's first value) with dx and dy. White space is collapsed, `text-anchor` moves each chunk by its length,
  and `dominant-baseline` sets where the baseline sits. getBBox() and the client rects cover what they draw. `<image>`
  draws its picture in its box as `preserveAspectRatio` says. The font, `text-anchor` and `dominant-baseline`
  presentation attributes count, and a unitless `font-size` is in px. Boxes match Chrome's within a pixel (Chrome
  rounds the font's ascent and descent).
- **iframe allow** (Permissions Policy, 9.8): a frame's document may use fullscreen only when its frames' container
  policies allow its origin. The default is 'self'; `allow` can say '*', 'src', 'self', 'none' or origins, and
  `allowfullscreen` counts too. `document.fullscreenEnabled` and `requestFullscreen()` follow it, as in Chrome.
- **object and embed documents** (HTML 4.8.6, 4.8.7): an object with `data` and an embed with `src` show their
  document in a nested browsing context (300 by 150 unless sized), and its scripts run. An object without data shows
  its fallback children. They count in `window.length`, as in Chrome.
- **Lazy loading** (HTML 2.5.7): with scripting enabled in its document (unless sandboxed or turned off, whether or
  not it has scripts), a picture or frame with `loading=lazy` is fetched only within 1250px of the view. It is checked again when the page is scrolled or laid out, and it doesn't hold up the
  window's load event.
- **::first-letter in descendants** (CSS Pseudo 4, 2.2): the letter is also found in the element's inline children and
  block children, taking the styles of the element round it with its own over them; an inline-block, a picture or
  generated content first means none. An inline element's box is now as tall as its own font, not its larger
  descendants', as in Chrome.
- **Time inputs** (HTML 4.10.5.1.10): a clock picker (the Windows time picker) from the field's end or `showPicker()`;
  Enter chooses, and the value has seconds when the step is not whole minutes. Date, month, week, time and local
  date-time values are now sanitized as their types say (invalid ones become empty, local date-times normalized), as
  in Chrome.
- **A live selection** (Selection API 2; DOM 5.5): the selection moves with changes to the tree as a Range does. That
  covers insertions and removals round it, data changes in its text, splitText() and normalize(), and replaced
  content (it stayed on the child indexes it had). Every case in `liveselection.html` matches Chrome.
- **clip-path: url()** (CSS Masking 1, 6): a reference to a `<clipPath>` clips to its shapes. Their transforms and the
  clipPath's own transform apply, in the border box's user space or, with `clipPathUnits="objectBoundingBox"`, in
  its units. An empty clipPath shows nothing, and a url() to no clipPath clips nothing, as in Chrome (it was ignored).
- **Vertical writing** (CSS Writing Modes 4): `writing-mode` vertical-rl, vertical-lr, sideways-rl and sideways-lr
  lay content out (they were only reported). Such an element in horizontal content is an orthogonal flow. Its height
  is the one it has, or else as much as its content wants within the viewport's height (fit-content). Its lines become
  columns, from the right or from the left, and its blocks stack across. Physical margins, borders, padding and
  backgrounds stay on their sides. Text runs down (up for sideways-lr). CJK characters, pictures, controls and
  inline-blocks stay upright on the central baseline. In flex and other containers it is measured by laying it out.
  This works by laying the content out as if horizontal, with each box's sides and sizes exchanged, and then turning
  what it painted into place (text a quarter turn). Positions match Chrome's along the columns; across them, a run of
  text's box is the font's ascent and descent, which can differ from Chrome's by a pixel.
- **SVG filters** (Filter Effects 1, 9-15): `filter: url(#id)` applies the `<filter>` element it refers to (it was
  passed over). The filter region and primitive subregions work in both kinds of units (objectBoundingBox and
  userSpaceOnUse). Named results and the SourceGraphic and SourceAlpha inputs work, and so does
  `color-interpolation-filters` (linear light unless sRGB). The primitives are feGaussianBlur, feOffset, feFlood,
  feColorMatrix, feComposite (arithmetic too), feMerge, feBlend, feDropShadow, feMorphology, feComponentTransfer,
  feTurbulence, feTile, feDisplacementMap and feConvolveMatrix, each drawn as Direct2D effects. Colours match
  Chrome's within one level in every case of `svgfilters.html`. A url() to no `<filter>` element still drops the
  whole filter, as the standard says, where Chrome applies the rest of it.
- **Computed url()s** (CSSOM 6.7.2): a computed `<url>` is absolute and quoted, a `style` attribute's too (they
  stayed as written); a fragment alone stays a local reference (CSS Values 4, 4.5.1). `cssurls.html` passes in Chrome too.
- **A Range's client rects** (CSSOM View 10): `getClientRects()` and `getBoundingClientRect()` of a Range give, for
  its text, the boxes of the part it holds, one for each line (they gave the boxes of the elements round it), and for
  an element it holds whole, that element's; a collapsed range in text, the caret's place. `rangerects.html` passes
  in Chrome too. With them, `CSS.highlights.highlightsFromPoint()` (CSS Custom Highlight API 1, 5.3) gives the
  highlights whose ranges' text holds a point, top first, with those ranges (Chrome gives none in `highlights.html`).
- **Opacity as a group, and backdrop roots** (CSS Color 4 14.1, Filter Effects 2 3.1): an element that is a box with
  opacity below 1 (not inline, not the root) is painted as a group, all it holds in one layer made see-through (each
  thing it painted was faded on its own, so overlapping children showed through each other), and it makes a stacking
  context as the standard has it; such a group and a mask are backdrop roots for the backdrop filters inside them.
  `opacitygroup.html` matches Chrome's colours to a level or two.
- **list-style-image** (CSS Lists 3, 3.2): a list item's marker is the picture it names (also from the `list-style`
  shorthand, and with `list-style-type: none`), once it has loaded: outside, ending a little before the first line on
  its baseline, which a taller picture pushes down as in Chrome; inside, the picture and a space. One that does not
  load leaves the type's marker. Its computed value is the absolute url() or none. `listimage.html` matches Chrome's
  marker and text places to a pixel (an inside marker's text is 2px nearer).
- **clipPath text and clip rules** (CSS Masking 1, 6.1): a `<clipPath>` clips with its text too (the glyphs'
  outlines), and with the union of its shapes each by its own `clip-rule` (one evenodd shape filled by one rule for
  all before). `cliptext.html` matches Chrome's clipped areas to a pixel.
- **SVG text content methods** (SVG 2, 11.13): `text` and `tspan` are `SVGTextContentElement`s with
  `getComputedTextLength()` (the advance of what they draw, dx not counted), `getNumberOfChars()` (white space
  collapsed) and `getSubStringLength()` (IndexSizeError past the end). Checked in `svgtext.html`, which passes in Chrome
  too.
- **SVG images of their own size** (SVG 2, 12.3): an `<image>` without a width or a height (auto) takes its picture's
  size, or one side from the other by the picture's ratio, for drawing and for getBBox() (it was not drawn); a zero
  width or height still draws nothing. Checked in `svgtext.html` against Chrome.
- **Filters on SVG shapes** (Filter Effects 1, 5): a shape or group inside an `<svg>` with `filter` (the property or
  the presentation attribute) is drawn through it, with all it holds, in its own user space: the filter's user units
  are its coordinates as the viewBox and transforms scale them, and its objectBoundingBox is its geometry's box. CSS
  filter functions' lengths are in user units too. `svgshapefilters.html` matches Chrome's geometry pixel for pixel.
- **SVG lighting and feImage** (Filter Effects 1, 9.10, 9.15, 9.19): feDiffuseLighting and feSpecularLighting light
  their input's alpha with their first light source (feDistantLight, fePointLight or feSpotLight; none gives
  transparent black), with `lighting-color` in the filter's colour space, through Direct2D's lighting effects. The
  specular result is premultiplied as the standard has it (Direct2D's multiplies by its alpha once more, which is
  undone). Light positions in objectBoundingBox units take z as a fraction of the box's diagonal over the square root
  of 2, as Chrome does. feImage draws the picture its `href` (or `xlink:href`) names into its subregion as its
  `preserveAspectRatio` says, and transparent black when there is none or it does not load. An `href` to an element
  of the page draws that element as `<use>` would, from the subregion's corner (where Chrome puts it). In
  `svgfilters2.html` the flat parts match Chrome's to a level or two (pixel by pixel), and edges differ only where
  the two browsers antialias a shape's alpha differently. Two differences: `kernelUnitLength` is honoured, as the
  standard defines it, where Chrome ignores it; and a spot light's cone is smoothed across its edge (light reaches
  about half a degree past it), where Chrome smooths inside it.
- **Namespaces** (DOM 1.5, 4.9): `createElementNS` in any namespace keeps the prefix and the name's case (another
  namespace's element is an `Element`), with validate and extract's errors (`createElement` checks the name the same
  way: a valid element local name); `getAttributeNS`, `setAttributeNS`,
  `hasAttributeNS` and `removeAttributeNS` go by namespace and local name (they ignored it), Attr objects have theirs,
  and an SVG element's parsed `xlink:`, `xml:` and `xmlns` attributes are in their namespaces.
- **Transitions of the other properties** (CSS Transitions 1): colours, lengths (widths and heights, margins, padding,
  insets, border widths, each corner's radii, font size, spacing, text-indent) transition as well as opacity and
  transform: from where the value is shown (so a reversed one starts where it got to) to the new value, styled again
  each frame while it runs, with transitionend. A value that does not interpolate (`auto`, another unit) changes at
  once. A shorthand in `transition-property` (`margin`, `border-radius`, `border`) covers its longhands, each a
  transition of its own, which scripts see by property name.
- **3D transforms and the translate, rotate and scale properties** (CSS Transforms 2): every 3D transform function
  (`translate3d()`, `translateZ()`, `scale3d()`, `scaleZ()`, `rotate3d()`, `rotateX()`/`Y()`/`Z()`, `perspective()`,
  `matrix3d()`), `translate`, `rotate` and `scale` (applied before `transform`, in that order), a third
  `transform-origin` length, `perspective` and `perspective-origin` on the parent, `transform-style`,
  `backface-visibility: hidden` (an element turned away is not drawn) and `transform-box` as a keyword, with the
  `-webkit-` aliases. A transform is a 4x4 matrix, drawn as an affine map when it keeps the page flat and otherwise
  through a picture of the element projected by Direct2D. Computed values are `matrix()` or `matrix3d()`, and the
  new properties' shortest forms; perspective, transform, translate and the origins make a containing block for
  fixed descendants and a stacking context. `translate`, `rotate` and `scale` transition and animate (a length and a
  percentage meet in `calc()`, two rotation axes by the shortest arc), and so do 3D functions in `transform` lists
  (`perspective()` by its reciprocal). `tests/pages/transforms3d.html`; its boxes are checked against a reference
  screenshot.
- **Keyframe animations of the other properties** (CSS Animations 1): each property a keyframe sets is sampled
  between the keyframes that set it (the element's own value for a missing 0% or 100%), with each segment's timing
  function, a shorthand's longhands (margin, padding, inset, border, background), directions, iterations and fill
  modes; script animations of the same property win, and transitions go over them.
- **CSS animations and transitions in `getAnimations()`** (CSS Animations 2, CSS Transitions 2): `CSSAnimation` and
  `CSSTransition` with their names, timing, computed timing, `currentTime` (seeking samples there), `pause()`,
  `play()`, `finish()`, `cancel()` (with its event at the next update) and `finished`; transitions are listed before
  animations. `animation-play-state: paused` now holds an animation where it is (it showed the element's own value).
  Animation time stays the same through a task and moves on with each task and frame, as the document timeline's.
- **URLPattern** (URL Pattern Standard): constructor strings and `URLPatternInit` with a base URL, each component
  normalized the way the URL parser would, named and regexp groups, wildcards and modifiers, `exec()` and `test()`,
  `ignoreCase`, `hasRegExpGroups`.
- **URLs** (URL Standard): one parser for the whole browser, the basic URL parser with its state overrides:
  credentials, the percent-encode sets, dot segments, IPv4 (hex, octal, short forms) and IPv6 hosts, IDNA through
  UTS #46 (Windows' ICU), opaque hosts and paths, file URLs and drive letters, origins (blob: included). The `URL`
  class has every setter, `URL.parse` and `URL.canParse`; `URLSearchParams` parses and serializes
  application/x-www-form-urlencoded as the standard does. Where Chrome departs from the standard (`localhost` as a
  file host, a space in a host, the protocol setter across special schemes) we follow the standard. A query is always
  encoded as UTF-8, also in a document with a legacy encoding.
- **EventSource** (HTML 9.2): server-sent events read as they arrive (a request can now stream its body to script),
  the event stream parsed as the standard says (BOM, CR/LF/CRLF split anywhere, comments, `event`, `data`, `id`,
  `retry`), reconnection after the reconnection time with `Last-Event-ID`, failure on a status other than 200 or a
  type other than `text/event-stream`, CORS with and without credentials. Each stream's last event ID buffer starts
  empty as the standard says (Chrome carries the previous one). A stream silent for 30 seconds is reconnected (the
  network layer's receive timeout).
- **Frames delay the load event** (HTML 4.8.5): a document's `load` waits for its iframes (it fired before them):
  each frame's document, its iframe's load event, and the frame's own load event, which waits for its sheets,
  pictures and frames in turn; lazy frames far from the view do not delay it. The document made to show a text,
  JSON, picture or media file has the file's type as its `contentType` (it said text/html). `filedocuments.html`
  passes in Chrome too.
- **Attributes** (DOM 4.9): `attributes` is a live `NamedNodeMap`, the same object each time, by index and by
  qualified name (it was a new array of plain objects), and an attribute has one `Attr` node while it is on its
  element; afterwards the node keeps its last value and has no element. `createAttribute(NS)`,
  `setAttributeNode(NS)`, `removeAttributeNode`, `getAttributeNodeNS` and the map's methods, with their errors;
  `Attr` nodes as nodes (compareDocumentPosition, contains, cloneNode, isEqualNode, importNode, adoptNode), and XPath
  gives them. Names go in lower case only for an HTML element in an HTML document: an SVG element's keep their case
  (`viewBox`, which read as viewbox) and so do an XML document's (`getAttribute('viewBox')` on an SVG from DOMParser
  gave null). Attribute names are checked (empty, or with whitespace, `/`, `=` or `>`, is an
  InvalidCharacterError). Mutation records give an attribute's local name and namespace, and an attribute filter
  takes no namespaced one. `lookupNamespaceURI` and `isDefaultNamespace` locate namespaces (they gave null and true),
  and `lookupPrefix` is there. `attrnodes.html` passes in Chrome too but for one case where Chrome departs from the
  standard: it matches a prefixed name in any case (`getAttribute('p:Ab')` finds p:Ab on an HTML element; the
  standard looks for p:ab).
- **Ed25519 and X25519 in crypto.subtle** (Web Cryptography API 25, 26), on this browser's own Curve25519 code
  (Windows' CNG has neither): keys made, imported and exported raw, as SPKI and PKCS #8 (RFC 8410) and as OKP JWKs
  (RFC 8037, the public key checked against the private one), deterministic signatures (RFC 8032) and their
  verification with the cofactorless equation, rejecting a public key or R that is not canonical or is of small
  order and an S of L or more, and X25519's deriveBits and deriveKey (an all-zero secret is an OperationError).
  `cryptocurves.html` checks the RFC 8032 and RFC 7748 test vectors and passes in Chrome too but for one case where
  Chrome departs from the standard: it takes a signature by a public key of small order.
- **Elements by name** (DOM 4.4): `getElementsByTagNameNS` goes by namespace and local name, each may be `*` (it
  ignored the namespace), and `getElementsByTagName` by the whole qualified name, prefix included, in lower case only
  for HTML elements of an HTML document. `tagcollections.html` passes in Chrome too.
- **Geometry Interfaces** (W3C Geometry Interfaces 1): `DOMPoint`, `DOMRect` and `DOMMatrix` with their read-only
  forms, and `DOMQuad`, keep their values internal, check what they are called on and convert their arguments as
  WebIDL says (they were plain objects, and `DOMMatrix` was 2D only). A matrix is 4x4 and knows whether it is 2D:
  every method of the specification (translate, scale about an origin, scale3d, rotations about the axes, from a
  vector and about an axis, skews, multiply on either side, flips, and inverse, which is NaN throughout and 3D when
  there is none), `m11` to `m44` (setting a 3D element to other than the identity's value makes it 3D),
  `fromMatrix()` with its validation and fix-up, the Float32Array and Float64Array forms and `toJSON()`. In a window
  a string is parsed as the transform property: CSS tokens, every 2D and 3D transform function in absolute lengths
  and angles, and math functions (`calc()`, `min()`, `max()`, `clamp()`, `round()`, `mod()`, `rem()`, the
  trigonometric and exponential ones, `abs()`, `sign()` and the constants); the stringifier gives `matrix()` or
  `matrix3d()`. A quad's points are DOMPoints that can be changed. Each serializes as its own interface, a quad's points
  as values of their own, through `structuredClone()` and messages to workers. `getBoundingClientRect()`,
  `getClientRects()` (a `DOMRectList`, in windows only), a Range's rectangles and `getBBox()` give DOMRects and the
  observers DOMRectReadOnly; `SVGPoint`, `SVGRect`, `SVGMatrix` and `WebKitCSSMatrix` are the window's legacy aliases. A
  canvas's `setTransform()`, a pattern's and `addPath()` read a DOMMatrix2DInit in order and throw when `a` and `m11`
  (and so on) differ. `geometry.html` passes in Chrome too but for where Chrome departs from the standard: SVGPoint,
  SVGRect and SVGMatrix are interfaces of their own; an optional argument given as undefined is NaN, not missing;
  `rotateFromVector(-0, -0)` turns by 180 degrees; `rotateZ()` in a string makes a 2D matrix (CSS Transforms 2 lists it
  among the 3D functions); lengths in a string are single precision; a math function that makes a percentage in
  `scale()` is a SyntaxError; a quad's points lose their identity when it is serialized; `getBBox()` gives an SVGRect;
  `setTransform()` reads a whole DOMMatrixInit; and `perspective(none)` in a string hangs the page.
- **Anonymous table boxes** (CSS 2 17.2.1, CSS Tables 3 3.2): what a table holds that is not part of a table (text,
  inline and block boxes, another table) goes in an anonymous row and cell, what a row holds that is not a cell in an
  anonymous cell, and rows and cells outside a table in an anonymous table, side by side; white space between them
  makes no cell, and an anonymous box takes only the inherited properties. Before, a table's other content was not
  shown at all (4chan's replies, which are `display: table`, were empty boxes). With it: rows and cells that float,
  are positioned or are flex or grid items are blockified (CSS Display 3, 2.7); a form in a table, row group or row
  is not rendered (HTML 15.3.8); a space at the end of a line no longer adds to a shrink-to-fit width (CSS Text 3,
  4.1.3); and `overflow` does not apply to an inline box (CSS Overflow 3), so one holding a float neither clips it nor
  keeps it from what follows. `tables.html` passes in Chrome too but for where Chrome departs from the standard: it
  drops a text node of white space alone in a table or a row, even between two inline boxes.
- **Table column widths** (CSS 2 17.5.2, CSS Tables 3 3.8): `table-layout: fixed` on a table with a width sets
  its columns from the `col` elements' widths, else from the cells of the first row (a spanning cell's divided among
  its columns), and shares what is left evenly among the others; what the cells hold counts for nothing. `col` and
  `colgroup` (with `span`) give their columns widths in the automatic layout too, and a table with a width is never
  narrower than its columns need (it overflowed its width before). `tests/pages/table-layout.html` matches Edge.
- **Flexible lengths in columns** (Flexbox 9.2 and 9.7): a percentage `flex-basis` is of a column container's
  definite height (`flex: 1` is `0%`, so such items share the column whatever they hold); an item starts from its
  basis but not below its minimum (its `min-height`, nothing for a scroll container, else its content's height),
  and growing shares the space the bases leave, holding an item at its minimum and sharing the rest again.
  **`aspect-ratio` with a height** (CSS Sizing 4, 5): an item, inline-block or float with a height and no width takes
  its width through the ratio, and a stretched flex item through its line's height. `tests/pages/flex-sizing.html`
  matches Edge.
- **Inline boxes** (CSS 2 10.6.1 and 10.8.1; CSS Break 3, 5.4): an inline element's background colour and images,
  borders, rounded corners and shadow are drawn round each of its pieces, as tall as its font with its padding and
  borders over and under that; the left side shows on the line that has its start and the right on the line that has
  its end (`box-decoration-break: slice`), and its box (`getBoundingClientRect()`) takes them in. The start of a box
  that does not fit goes to the next line with its first word, spaces at the end of a line inside a box are not part
  of it, and `sub` and `super` sit where Chrome puts them (a fifth of the parent's font size and a pixel lower, a third
  and a pixel higher). `tests/pages/inline-boxes.html` matches Edge.
- **Blurred shadows** (CSS Backgrounds 3, 7.1.1; CSS Text Decoration 3, 4): a `box-shadow` or `text-shadow` blur is a
  Gaussian blur with a standard deviation of half the blur radius, a Direct2D effect on a picture of the shadow (made
  at a lower resolution when larger than 2048 pixels on a side), where it was stacked layers that came out darker,
  wider and in steps. Outer and inset shadows match Edge's within a few levels of each colour channel.
- **Transitions start from the before-change style** (CSS Transitions 1, 3; CSS Transitions 2, 3): a change starts a
  transition when the style that brings the new value names it too (a class that sets both, or both set together by
  script); it was missed when no transition was named at the element's last styling. None starts on an element that
  was not rendered then or is not now (`display: none`, or inside such an element), nor on one that has left the
  document since, and one that stops being rendered or leaves the document ends those running on it.
  `tests/pages/transitions.html` matches Edge.
- **The address bar's text field** has a selection of its own (it had all or nothing): a press puts the caret there
  and a drag selects, a press that focuses the bar without a drag selects all of it, a double press a word and a
  triple press all; Shift with the arrows, Home and End extends the selection and Ctrl moves by words; typing and
  pasting replace the selection, Backspace and Delete remove it (with Ctrl, a word), and Ctrl+C and Ctrl+X copy and
  cut the selection rather than the whole address.
- **Editing text controls** (HTML 4.10.5, Input Events 2, Clipboard API 5) as Chrome does it on Windows: a press puts
  the caret where it was and focuses the control at the press (not at the release), a drag selects, a double press
  the word there and the white space after it, a triple press all of an input or the line of a textarea, and Shift
  extends the selection. Ctrl+Left and Ctrl+Right move by words, Ctrl+Backspace and Ctrl+Delete delete by them (the
  same rules as the address bar and editing hosts now; a password has no words, so they go to its ends). In a
  textarea, Home and End go to the ends of the line as laid out, Up and Down move a line at the x where the first of
  them started, Ctrl+Home and Ctrl+End to the ends of the text; in an input, Up and Down go to its start and end.
  Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z undo and redo, typing joined into one step while the caret stays as Chrome joins it.
  Each edit fires a cancelable `beforeinput` and then an `input` event, `InputEvent`s with their `inputType` and data
  (`insertText`, `insertLineBreak`, `insertFromPaste`, `deleteContentBackward`, `deleteWordForward`, `deleteByCut`,
  `historyUndo`, and so on); copy, cut and paste fire `ClipboardEvent`s at the control first, which can cancel them.
  A paste's line breaks become spaces in an input and newlines in a textarea; `maxlength` (0 included) cuts what is
  typed or pasted; a read-only control is not edited. A textarea paints its selection and scrolls to keep the caret
  in view; Backspace and the arrows step over both halves of a character outside the BMP. Escape no longer blurs a
  text control. `inputediting.html` matches Chrome step by step but where noted below.
- **Error stacks with columns**, as V8 writes them (the stack is no part of ECMA-262): each frame of an error's `stack`
  is "at name (file:line:column)", the place alone for code with no name, `new` before a constructor and the type of
  the receiver before a method's name (`Object.m`, `K.st`, `HTMLButtonElement.<anonymous>`), with " [as key]" when it
  was called by another key. A function with no name of its own is named as V8 infers it, from the property it was
  assigned to (`a.b.c`, `X.foo`, `a.<computed>`), and field initializers and static blocks as V8 names them. A call
  is placed at the callee's name, or at its `(` when it ends in none, a property access at the property, a keyed one
  at its `[` and `new` at itself. An uncaught exception's error event has its column (`colno`), from a worker too; an
  inline script's first line counts its columns from the start of that line of the page, in UTF-16 units.
  `errorstack.html` matches Edge.
- **Error messages that name the code**, as V8 words them (ECMA-262 leaves their text to implementations): what is not
  a function, not a constructor or not iterable is named as written (`o.a.b is not a function`, `one is not a function
  or its return value is not iterable`), with what V8 does not spell out as "(intermediate value)" and literals folded
  as its parser folds them. Where V8 names no code the value is described by its type (`number 5 is not iterable
  (cannot read property Symbol(Symbol.iterator))`, `object null is not a function` for a built-in's callback). An
  object pattern given null or undefined names its first property and the code of the value (`Cannot destructure
  property 'a' of 'o.m' as it is undefined.`), and a keyed read or write of null names the key. Spreading an array
  now goes through its iterator, so a replaced `Array.prototype[Symbol.iterator]`, an own one, getters and holes
  filled from the prototype are seen, as they are by `for...of`, destructuring and the `Map`, `Set` and `WeakSet`
  constructors. `JSON.parse` names what it expected and where, with the line and column (`Expected ',' or '}' after
  property value in JSON at position 6 (line 1 column 7)`), or quotes a character that cannot be where it is with
  the text around it (`Unexpected token 'x', ..."5,6,7,8,9,x]" is not valid JSON`). Values are written into messages
  as V8 writes them (`#<Named>`, `[object Array]`, a function's source, `Error: boom`), and failed writes, defines,
  deletes, prototype changes, `in` and private members say what failed (`Cannot assign to read only property 'x' of
  object '#<Object>'`, `Receiver must be an instance of class K`, `Cannot initialize #f twice on the same object`).
  Deleting a string's index or `length` fails, as the spec's String exotic objects have it. `errormessages.html`
  matches Edge.

## Known gaps

What the audit found still missing or approximate, roughly by how often pages meet it.

- **Colours and gradients.** A colour is kept as sRGB, so a computed value writes `lab()`, `oklch()`, `color()` and
  what `color-mix()` makes as `rgb()` (other browsers keep their form), and a colour outside sRGB is clipped channel
  by channel rather than gamut mapped. A gradient stop of `currentcolor` is not taken, and a conic gradient's stops
  at angles come back as percentages. Two differences from Chrome follow the standards: a transition hint follows
  the curve of CSS Images 4 exactly (Chrome approximates it with nine stops), and mixing in a polar space gives a
  grey the other colour's hue, as CSS Color 4 says (Chrome's `color-mix()` does, its gradients do not: white to blue
  in `oklch` goes through cyan there).
- **3D transforms.** `transform-style: preserve-3d` is kept but each element is drawn flat into its parent (no
  shared 3D space, no depth sorting between siblings), the same as `flat`. Transform lists with different functions,
  and two `matrix3d()`s, interpolate entry by entry rather than by decomposing the matrices. `getBoundingClientRect()`,
  hit testing and scrolling ignore every transform but a translation. A transform in vertical writing keeps its
  horizontal sense.
- **Borders and shadows.** Dashes and dots round a rounded border are laid out from the other end than Chrome's, and
  border widths snap to whole CSS pixels rather than device pixels (styles are computed at a pixel ratio of 1).
  `background-clip: text` clips to the border box, not to the text. `-webkit-background-size` is not applied (Chrome
  takes one length as both). A style declaration keeps `-webkit-border-radius` under its own name (Chrome keeps the
  `border-radius` it stands for), `background-repeat` as written (Chrome writes `repeat no-repeat` as `repeat-x`) and
  a `background-position` that is no position (Chrome drops it). `clip-path` has no `path()`, `xywh()`, `rect()` or
  `shape()`.
- **Computed values kept as text.** About 75 of the properties kept for scripts have grammars this engine does not
  check (`grid-auto-flow`, `align-content`, `justify-items`, `justify-self`, the timing functions, `contain-intrinsic-*`,
  `offset-*`, `scroll-snap-type`, `quotes` and others): any value is taken, and computed only as far as its tokens say
  (lengths, times, angles, colours). `path()` is kept as written (Chrome writes it in canonical form), a `<position>`
  of one value stays one (Chrome: `20px 50%`), and `-webkit-border-image`, `-webkit-mask-box-image` and
  `-webkit-box-reflect` are not written out in full. A declaration block (`element.style`) keeps `font-variant`,
  `white-space`, `text-wrap` and `contain-intrinsic-size` as written, not as their longhands. `white-space-collapse:
  preserve-breaks` without wrapping, `preserve-spaces` and `discard` are laid out as `pre-line`, `pre-wrap` and
  `normal`. `-webkit-text-decorations-in-effect` gives nothing.
- **Frames.** Of the permissions policy only fullscreen is applied. A frame's `contentWindow` is a proxy, not the
  `defaultView` of its `contentDocument` (they are the same window in other browsers), so inside the frame
  `parent.frames[0] === window` is false. An iframe with a `src` has no window until its page loads (others give it
  an initial `about:blank` one at once, so its `location` reads `about:blank` rather than throwing). Once the next
  layout frees a removed same-origin frame, its document, location and the browser's own methods of its old window
  can no longer be reached from that window (browsers keep them while referenced; its built-ins and globals work).
  A window opened by `window.open` is a tab with an engine of its own, so even one of the same origin is reached
  through a proxy. Setting a frame's `location.hash` from its parent fires no `navigate` event in it, and `storage`
  events do not reach a same-origin `about:blank` frame.
- **document.write().** Since the page is parsed whole before its scripts run, what a head script writes that
  belongs in the body goes at the start of the body, and the head's later elements stay in the head (in other
  browsers the parser stopped at that script puts them in the body after it). A written
  script with `defer` runs as an `async` one. `open()` does not change the document's URL to the calling one's,
  and documents with no window (`DOMParser`'s, `createHTMLDocument()`'s) ignore `write()`.
- **Pseudo-elements.** `::spelling-error` and `::grammar-error` are not there (no spell checking), and of custom
  highlights and `::target-text` only their colour and background are painted. Text directives do not yet skip text
  that is hidden other than by `display: none`, nor follow the spec's word segmentation beyond letters and digits.
- **DOM.** On an SVG or MathML element, an attribute named in lower case where the SVG name has capitals (`viewbox`) is the same attribute as
  `viewBox` (the standard keeps them apart). Documents of an XML type opened in a window or frame are parsed as HTML.
  The SVG elements other than text share one prototype (`SVGSVGElement`, `SVGGraphicsElement` and `SVGPathElement`
  are other names for `SVGElement`). An event's attributes but `isTrusted` are own data properties of each event,
  not accessors on its interface's prototype; whether one is being dispatched is read from its `eventPhase`.
- **Editing.** Of `execCommand` only the commands above (pasting does not take the typing style), copied markup carries no computed styles (Chrome writes them inline) and pasted style sheets
  are dropped, no IME composition.
- **Forms.** A chosen file is not restored on history traversal. Date and time fields show their value as written,
  not in the user's locale. In text controls: no drag and drop of selected text, no `select` or `selectionchange`
  events when the user moves the selection, the wheel does not scroll a textarea, Up and Down do not step a number
  input (they go to its start and end, as in a text input), and the undo history goes when the
  focus moves (Chrome keeps one for the document). Two choices differ from Chrome on purpose: typing in a read-only
  control fires no `beforeinput` (Chrome fires one for a character, though nothing can change), and an `input`
  event's `inputType` is always its `beforeinput`'s (after Ctrl+Delete, Chrome gives a Delete's `input` event the
  `deleteWordForward` of the undo step it joins).
- **CSSOM.** Values are checked against their grammar only for the properties listed under "Declarations checked"
  above; other properties take what their parsers understand, and a script setter keeps even an invalid value.
  The shorthands not named under "Declaration blocks" above
  (a system `font`, the `-webkit-` ones) are kept as given, and not split into longhands. A font family named by
  identifiers is serialized as written (CSSOM 6.7.2 makes every family name a string; Chrome quotes those with
  spaces). Of the 479 longhands a computed style lists, about 350 read as empty where Chrome gives a value (among
  them the transition and animation lists, `transform-origin`, the logical properties, the `font-variant` ones and
  those kept for no rendering).
- **Transitions.** There is no `@starting-style`, so an element that appears or is inserted starts no transition, and
  of the transition events only `transitionend` is fired (no `transitionrun`, `transitionstart` or
  `transitioncancel`): a transition that the element's leaving or `display: none` ends goes without one.
- **Page lifecycle.** No document is kept in a back/forward cache (`persisted` is always false).
- **Resource Timing.** No DNS, connection, TLS or request times are measured (they equal `fetchStart`), and
  a script's request that mixed content stops before it is made has no entry.
- **Paint Timing.** No presentation times (`presentationTime` is null), border images and outside list markers are not
  looked at, a pseudo-element's picture does not count as contentful, an svg counts as having rendered descendants
  when it has a graphics element outside `defs` and the like, and a text's font block period is not waited out.
  `PerformanceEntry` has no `navigationId` (at risk in the Performance Timeline draft). A srcdoc frame has no initial
  `about:blank` document before its own arrives, so its window is not there in between.
- **APIs not there yet.** Service and shared workers, Web Audio's HRTF panning
  (it pans as "equalpower"), `MediaElementAudioSourceNode`, `ScriptProcessorNode` and `AudioWorklet`, `OffscreenCanvas` in
  workers, the Reporting API.
- **CSS not there yet.** The `all` shorthand (CSS Cascade 4, 3.2) sets nothing. A spanner deeper than a
  multi-column container's child. A flex or grid container's last baseline is taken to be its first (for an
  inline-block that holds one). In vertical writing: a vertical
  root element (the whole page), horizontal content inside vertical content, `text-orientation`,
  `text-combine-upright`, and moving the caret by lines; CSS transforms inside it keep their horizontal sense. A
  filter on an element inside another filtered element of an `<svg>` is not drawn (the outer one is). In right-to-left
  content an absolutely positioned box standing in a line keeps its static position on the left. An inline box's
  opacity fades each thing it paints on its own (not as a group); its background images are placed in each line's
  piece of it rather than across the pieces as if they were one box, `getClientRects()` gives one rectangle round all
  its pieces, and percentage padding and margins on it count as 0. Table captions are not shown, a row group has no box
  of its own (its `getBoundingClientRect()` is all zeros), and a positioned child of a table or a row is left out.
  `line-height: normal` is 1.2 times the font size whatever the font (other browsers take the font's ascent, descent
  and line gap, 15px rather than 16px for 13px Arial). Text is shaped a word at a time, so there is no kerning between
  the pieces of a word in different elements (Chrome kerns `<span>r</span>,` as it does `r,`: a fraction of a pixel).
- **XMLHttpRequest.** The upload object's events all come when the response's head arrives, not as the body is
  sent. `blob:` URLs cannot be requested. A document response takes the page's base URL. In a worker a synchronous
  request ignores `timeout`, and `open()` does not check that the document is fully active.
- **Fetch API.** A request's body is read whole before it is sent (no streaming upload). `integrity` is not checked,
  `cache`, `keepalive` and `priority` are kept but change nothing, and the transport sends the page's URL by the
  default policy (strict-origin-when-cross-origin) whatever `referrer` and `referrerPolicy` say. A response's URL
  list holds only the first and the last URL. `blob:` URLs take no Range header. `Request.destination` is always the
  empty string.
- **File API.** Each window and worker has a blob URL store of its own, so a worker cannot fetch its page's `blob:`
  URLs or the page a worker's. A file chosen in a picker that changed on disk since is read as it is now, not failed
  with NotReadableError. `stream()` enqueues all of a Blob's chunks in one task.
- **ResizeObserver.** Observing an element that is observed already starts its observation over (Resize Observer 1,
  3.2), so it is reported again at the next update; Chromium keeps the observation when the box is the same, and
  reports nothing. Animation frame callbacks run as timers rather than in the update of the rendering, so they are
  not sure to come before the resize observer steps of the same frame.
- **Errors.** A stack does not list the frames of built-in functions (V8's "at Array.map (<anonymous>)" and "at
  JSON.parse (<anonymous>)") or of the async functions waiting on the one that threw (V8's "at async f"). A frame of
  code from `eval()` is at `<eval>:line:column` (V8: "eval at caller (place), <anonymous>:line:column"). A method
  whose receiver's prototype was replaced by a plain object (`F.prototype = {...}`) is named after `Object`, where V8
  names it after the constructor that made the receiver (`F.fm`). A SyntaxError's message is this engine's, with its place in brackets, not V8's.
  V8's messages let out the names of its internal variables in for-of heads (".for is not iterable") and give `yield*`
  and a parameter's default object pattern texts of their own: these are not followed. An exception in a handler
  from an attribute is placed in a file named after the handler (`onclick`), at a line of the handler's own text, and
  one in code from `eval()` in the caller's file at a line of the evaluated text. A promise rejection that nothing
  handles is printed, but there are no `unhandledrejection` and `rejectionhandled` events yet.
- **Shadow DOM.** What is assigned to a slot inherits from the element round the slot rather than from the slot
  itself (CSS Scoping 1, 3.3: the slot is its parent in the flat tree), so a style on a `<slot>` does not reach it.
- **Rendering.** SVG text has no `textPath`, per-character positions or stroke, and of its DOM methods only
  `getComputedTextLength()`, `getNumberOfChars()` and `getSubStringLength()`.

## Milestone 5 - performance, security, graphics

GPU layer compositor, off-thread layout, HTTP cache, process isolation,
CSP, WebM (VP9, Opus) playback, WebGL 2, 3D page view (page layers as a movable
parallax), save as PDF.

## Later: engine speed and extras

JavaScript engine speed, after the spec-compliance work and without a JIT: hidden classes (shapes) with inline caches,
lazy function parsing plus an on-disk bytecode cache, computed-goto style dispatch. Values are already NaN-boxed. Later
candidates: generational GC, superinstructions, background parsing.

WebAssembly: an engine written from scratch (an interpreter, no JIT), reached through the JavaScript `WebAssembly`
API, with a global switch and a per-site switch to turn it off, the same way JavaScript can be turned off.

Small features slotted between the engine steps: resource monitor (CPU, RAM, GPU, VRAM, GPU temperature, plus a network
monitor), private windows, reader mode, page screenshots, RSS reader, translate selection, a frameless window with the tabs
in the title strip, and a headless mode driven by JSON commands for automated scripts and AI agents.
