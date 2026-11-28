# Tiny Browser

A from-scratch web browser for Windows in C++20. No Chromium, WebKit, Gecko, Electron, or third-party
JavaScript engine. The only dependencies are Windows system APIs:

| Concern | Implementation |
|---|---|
| HTML | The HTML Standard's parser: tokenizer state machine, tree construction with every insertion mode, the adoption agency, foster parenting, foreign content, the fragment algorithm for `innerHTML`, the full named character reference table (`src/html_parser.cpp`); tree helpers in `src/html.cpp` |
| CSS | Own parser, selectors, specificity, cascade, inheritance, media queries, custom properties (`src/css.cpp`) |
| Layout | Own block / inline / table / flexbox layout, inline-block, absolute / relative / fixed positioning, overflow clipping, boxes that scroll, CSS transforms (`src/layout_engine.cpp`) |
| SVG | Inline SVG: paths, basic shapes, groups, `use` and symbols, transforms, fill and stroke, viewBox fitting, drawn as Direct2D geometry; shapes have client rects where they are drawn and `getBBox()` (`src/svg.cpp`, `tests/pages/svg.html`) |
| Rendering | Display list painted on the GPU with Direct2D 1.1 on a Direct3D 11 flip-model swap chain (`src/gpu.cpp`, `src/render.cpp`) |
| Canvas | The 2D context with Direct2D on its own Direct3D 11 device (`src/canvas2d.cpp`); WebGL 1 on the GPU's OpenGL driver (opengl32 ships with Windows), GLSL ES shaders given to it as desktop GLSL (`src/webgl.cpp`) |
| Media | `<video>` and `<audio>` on Media Foundation's media engine (MP4 with H.264 and AAC, MP3, WAV and the other formats Windows plays), frames copied out for the page's painter (`src/media.cpp`); Media Source Extensions with our own fragmented-MP4 parser and track buffers, given to the media engine as a media source of our own (`src/mse.cpp`) |
| Text | DirectWrite (shaping, font fallback, color emoji) with word-width caches (`src/text.cpp`) |
| Networking | WinHTTP transport (HTTPS via SChannel, HTTP/2, gzip/deflate/brotli); our own redirect handling, GET/POST, Referer/Origin policy; plus `file:` and `data:` (`src/http.cpp`) |
| Cookies | Own cookie jar: third-party cookies blocked, SameSite enforced, persistent cookies DPAPI-encrypted on disk (`src/http.cpp`) |
| Forms | Text fields, passwords, checkboxes, radios, dropdowns, textareas, buttons; GET and POST submission; `<meta refresh>` (`src/shell.cpp`) |
| Images | Windows Imaging Component: PNG, JPEG, GIF, BMP, ICO, WebP (`src/http.cpp`); SVG files are parsed, styled with their own style sheets and drawn by the SVG painter at their natural size (`src/shell.cpp`, `tests/pages/svgimg.html`) |
| Passwords | Save prompt after sign-in, autofill on return; DPAPI-encrypted vault that is only decrypted while in use (`src/storage.cpp`, `src/shell.cpp`) |
| JavaScript | Own engine in `src/js/`: parser, bytecode compiler, register VM, mark-and-sweep garbage collector, standard library, and a backtracking regular expression engine. Pages reach it through the DOM bindings in `src/script.cpp` |
| Shell | Tabs, address bar, menu bar, history, bookmarks bar (rows the user can rearrange), devtools with Elements, Network, Performance and a JavaScript Console (`src/shell.cpp`) |

Release build is ~1.5 MB with no DLLs beyond what ships with Windows.

## Build

Requires Visual Studio 2022 (Desktop C++ workload) and CMake.

```powershell
.\build.ps1
.\build\Release\tinybrowser.exe https://news.ycombinator.com/
```

## Command line

```text
tinybrowser.exe [url]
tinybrowser.exe --selftest [results.txt]          # engine unit tests, exit code 0 = pass
tinybrowser.exe --js <script.js> [output.txt]     # run a script in the JavaScript engine (console, timers, agents)
tinybrowser.exe --screenshot <url> <out.png> [--size 1280x860] [--devtools elements|network|perf|console] [--scroll N]
                [--do "click:x,y;move:x,y;wheel:x,y,delta;type:text;key:enter;key:tab;key:save"] [--vault test-vault.dat]
                [--rows tabs,address,menu,bookmarks]
```

`--screenshot` renders headlessly (same drawing code, offscreen target) and writes `<out.png>.txt` with timings and the
position of every form control. `--do` scripts clicks, pointer moves (`move:x,y`), the mouse wheel (`delta` as the mouse reports it: -120 is one
notch down) and typing, so pages can be tested without a window; cookies stay in memory in this mode. `--rows` sets
the rows at the top of the window for the run (headless runs read no settings: the default is `tabs,address,bookmarks`).
`python tests/server.py` runs a local test site on http://localhost:8765 with GET/POST forms, cookies, a redirect and
layout samples.

Debugging aids, as environment variables: `TB_INJECT_JS` (a script run before the page's own), `TB_TRACE_THROWS=1`
(every exception, with its stack, in the console), `TB_SCRIPT_DEADLINE_MS` (more than the 8 seconds a script task may
run), `TB_SLOW_TASK_MS=N` (tasks that take N ms or more are named in the console), and with it `TB_PROFILE=1` (where
the page's scripts spent the time: 1 ms samples of the script position, and the time of every native call) and
`TB_NATIVE_PROFILE=1` (1 ms samples of the browser's own call stacks, named from the program database beside the exe).
A script stopped for running too long leaves its stack in the console.

The page tests are in `tests/pages/`. Each prints `PASS` and `FAIL` lines and a `SUMMARY` into `<out.png>.txt`.
`dom.html`, `components.html`, `layout.html`, `svg.html`, `generated.html`, `floats.html`, `selectors.html`, `counters.html`, `grid.html`, `cascade.html`, `media.html`, `text.html`, `colors.html`, `values.html`, `fonts.html`, `sticky.html`, `animations.html`, `webgl.html`, `canvas.html`, `replaced.html`, `apis.html`, `streams.html`, `logical.html`, `video.html`, `fullscreen.html`, `handlers.html`, `parser.html`, `pointer.html` (`--do "move:200,262;click:200,262;move:600,262"`), `details.html` (`--do "click:30,122"`) and `cssom.html` are opened as `file:` URLs; `net.html`, `modules.html`, `late.html`, `history.html`, `svgimg.html` and `masks.html` (`--do "wait:1000"`)
come from the test server (`http://localhost:8765/pages/...`), as do `navigation.html` (the Navigation API),
`indexeddb.html` (`--do "wait:1500"`) and `workers.html` (`--do "wait:3000"`). `layout.html` also wants
`--do "wheel:300,300,-120;click:300,300;click:300,122;click:620,124"`: the wheel must log `WHEEL 100 of 100`, the
first click `CLICK wheel 6`, the second click, which lands on a row that was scrolled out of view, nothing, and the
third, on a span inside a button, `BUTTON submitted by iconButton`. `animations.html` wants `--do "wait:900"`. `video.html` wants `--do "wait:14000"` and the clips that
`tinybrowser.exe --make-test-video tests/pages/media/clip.mp4` and `... tests/pages/media/clip-frag.mp4 --fragmented` write. `selectors.html` also wants
`--do "move:150,200;down:150,200;move:150,60"` (`down` holds the button, `click` presses and releases), after which its `HOVER` lines go from grey to green with a blue
child (hovered), then a red text (pressed), then grey with the red text (pressed, no longer hovered).

`python tests/run_js_tests.py` runs the JavaScript suites in `tests/js/` (language, built-ins, async, garbage collection,
regular expressions). In the browser, F12 then Console gives a prompt for the same engine; a script that runs longer than
five seconds there is stopped.

## Keyboard

Ctrl+L address bar · Ctrl+T / Ctrl+W tabs · Ctrl+Tab cycle · Ctrl+D bookmark · Ctrl+O open a file · F12 devtools ·
Alt+Left/Right history · F5 reload · Alt+F/E/V/B/T/H open a menu when the menu bar is shown.
Internal pages: `about:home`, `about:bookmarks`, `about:passwords`, `about:settings`. Their links (Remove, Move up...)
only act when clicked on an internal page: a web page that links to them only gets the page shown.

## Window layout

The top of the window is a stack of rows: the tab strip, the address bar (back, forward, reload, the address, bookmark,
library and devtools buttons), the menu bar (File, Edit, View, Bookmarks, Tools, Help) and the bookmarks bar. Their
order is the user's: `about:settings` (also Tools > Settings, View > Arrange the rows) moves each row up or down and
shows or hides the menu bar and the bookmarks bar, and View has quick toggles. Two presets: tabs on top (the default:
tabs, address bar, bookmarks bar) and classic (address bar on top, then the menu bar, tabs last). The tab strip and the
address bar are always there.

Data lives in `%APPDATA%\TinyBrowser\` (`bookmarks.tsv`, `passwords.dat`, `cookies.dat`, `settings.txt`).

## Roadmap

1. **Milestone 1 (done):** static HTML/CSS rendering on the GPU, tabs, history, bookmarks, DPAPI vault, devtools.
2. **Milestone 2 (mostly done):** flexbox, inline-block, positioning, overflow clipping, rounded corners, interactive forms with
   GET/POST, own cookie jar, password save + autofill, meta refresh, `::before` and `::after` with `content` (strings, escapes,
   `attr()`, quotes; `tests/pages/generated.html`), background images and gradients in layers (linear, radial, conic and
   repeating; position, size, repeat, origin, clip; `tests/pages/backgrounds.html` is checked by eye), floats with
   `clear` and block formatting contexts (CSS 2 9.5; `tests/pages/floats.html`), the Selectors 4 pseudo-classes: `:is()`,
   `:where()`, `:not()` and `:has()` with selector lists, the of-type ones, `:hover`, `:active`, `:focus`,
   `:focus-within`, `:focus-visible`, `:target`, `:lang()` and the form states (`tests/pages/selectors.html`); a page is
   styled again only when a state its rules look at changes; counters (CSS Lists 3: `counter-reset`, `counter-increment`,
   `counter-set`, `counter()` and `counters()` in `content`, and the `list-item` counter that list markers show, with
   `<ol start>` and `<li value>` as the HTML hints; `tests/pages/counters.html`), and grid layout (CSS Grid 1: track lists with `fr`, `minmax()`, `fit-content()`,
   `repeat()` including `auto-fill` and `auto-fit`, named lines and areas, the `grid-template` and `grid` shorthands,
   line, span and area placement, auto-placement by rows or columns, sparse or dense, implicit tracks, the track
   sizing algorithm, and box alignment of tracks and items; `tests/pages/grid.html`). `clip-path` with the basic shapes (`inset()`, `circle()`, `ellipse()`, `polygon()`) in a reference box
   (`tests/pages/clippath.html`, checked by eye), `@supports` conditions evaluated (CSS Conditional 3 and
   `selector()`), nested style rules (CSS Nesting 1), cascade layers
   (`@layer`, CSS Cascade 5) and `@import` with `layer()`, `supports()` and media; the window's load event now waits
   for style sheets, their imports and pictures (`tests/pages/cascade.html`), and media queries evaluated by the
   Media Queries 4 grammar (types, `not`/`only`, `and`/`or`/`not` conditions, ranges, the viewport, resolution and
   preference features) in `@media`, `@import`, the `media` attribute and `matchMedia()` (`tests/pages/media.html`),
   `box-shadow` (outer and inset, blur approximated by layers), `text-shadow` and `outline` (`tests/pages/shadows.html`,
   checked by eye), `letter-spacing`, `word-spacing`, `text-indent`, `overflow-wrap`, `word-break: break-all`,
   `text-overflow: ellipsis`, `aspect-ratio` and `object-fit`/`object-position` (`tests/pages/text.html`), and the colours of CSS Color 4 and 5
   (`lab()`, `lch()`, `oklab()`, `oklch()`, `hwb()`, `color()` in sRGB, linear sRGB, Display P3, Rec. 2020 and XYZ,
   `color-mix()`, system colours, hue units; `tests/pages/colors.html`), and the math functions of CSS Values 4
   (`calc()` with proper precedence, `min()`, `max()`, `clamp()`, `round()`, `mod()`, `rem()`, `abs()`, `sign()`, the
   trigonometric and exponential ones; percentages resolved when the basis is known; `tests/pages/values.html`), and web fonts (`@font-face`
   with TrueType, OpenType, WOFF and WOFF2 files unpacked by DirectWrite, variable fonts at each weight, the faces
   whose `unicode-range` covers Latin; `tests/pages/fonts.html` uses a Windows font by its file URL), and
   `position: sticky` against the viewport (`tests/pages/sticky.html`), the flow-relative properties of CSS Logical
   Properties 1 (`margin-inline`, `inset-inline-start`, `padding-block`, `border-inline-start`, `max-inline-size`...)
   for left-to-right horizontal writing, margins of a parent and its first or last child collapsing (CSS 2 8.3.1;
   `tests/pages/logical.html`), padding, borders, backgrounds and shadows
   around pictures and canvases, whose rounded corners trim the picture (`tests/pages/replaced.html`), and CSS Animations and Transitions of
   `opacity` and `transform` (`@keyframes`, the `animation-*` and `transition-*` properties, timing functions, fill
   modes, directions, the four events; run when painting, as a compositor would; `tests/pages/animations.html`), and the colour functions of
   `filter` (grayscale, sepia, saturate, hue-rotate, invert, brightness, contrast, opacity; pictures through a colour
   matrix effect; `tests/pages/filters.html`, checked by eye; blur() and drop-shadow() still do nothing). Still open: subgrid, filter blur() and drop-shadow(), SVG text, `clip-path: url()` and SVG `<mask>` references, find-in-page, zoom, downloads, text selection.
3. **Milestone 3 - JavaScript engine (built):** lexer, parser, bytecode compiler, register VM, garbage collector, rope
   strings; classes, generators, async/await, Promises, destructuring, the core standard library, typed arrays, own RegExp
   engine, ES modules (`import`, `export`, `import()`, top-level await, cycles, import attributes with JSON modules),
   devtools Console. Behavior follows the ECMAScript specification (ECMA-262) and is checked against the test262
   conformance suite: see "Conformance" below. Temporal (every CLDR calendar, every IANA time zone) and Intl (ECMA-402,
   every service) are there too.
4. **Milestone 4 - DOM + Web APIs (in progress; required by Google results, YouTube and Reddit):** done so far: DOM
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
   fetched before pictures (`tests/pages/late.html`, served by `tests/server.py`), and IntersectionObserver and
   ResizeObserver report for real. The Navigation API (`window.navigation`: entries, keys and ids, its own state,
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
   uncaught errors as error events at the Worker. A worker's messages wait until its script, or module graph, has run.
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
   margins and paddings read as computed values (a percentage or `auto` is not turned into px), boxes scroll
   only vertically and their thumb cannot be dragged, and there is no `scrollend` event. Styling after a change is incremental: a script's change to an element, its children or its text, and the pointer moving between elements, style again only the subtree of that element's parent (a `<style>` or `<link>` coming or going, `:has()` rules and counters in generated content still restyle the page), and the rule index is kept while the sheets stay the same. Still open: incremental relayout, per-site controls (JavaScript, cookies, images), the security baseline
   (script time and memory limits, certificate and mixed-content warnings, per-site exceptions), content blocker
   (EasyList-format lists), tab sleeping.
5. **Milestone 5 - performance, security, graphics:** GPU layer compositor, off-thread layout, HTTP cache, process isolation,
   CSP and sandboxed frames, WebM (VP9, Opus) playback, WebGL 2, 3D page view (page layers as a movable
   parallax), save as PDF.

## Conformance

`python tests/run_html5lib.py <html5lib-tests checkout>` runs the html5lib parser tests against `src/html_parser.cpp`
(their tree-construction tests moved to web-platform-tests in 2026; check out commit 9329e64 of html5lib-tests for
them, as the script's header says). 2026-11-28: all 1,792 tree-construction cases pass, and 7,014 of 7,042 tokenizer
cases: the 28 left are processing instructions (`<?target data?>`), which the standard added in 2026 and this parser
still reads as comments. `tests/pages/parser.html` checks `innerHTML` against a reference browser.
`python tools/gen_entities.py entities.json` writes `src/html_entities.inc` from the standard's entity table.

`python tests/run_test262.py [path filter ...] [--jobs N] [--save name]` runs the ECMAScript conformance suite (test262,
cloned into the git-ignored `third_party/test262`; the script's header has the command) and writes the failures to
`out/test262-<name>.txt`. Seventeenth full run, 2026-11-28: 48,522 of 48,803 tests pass (99.4%), Temporal's 4,616
included. Every test of ECMA-262 itself passes.

What the engine covers: the whole core language with its early errors (classes with private members and static
blocks, generators and async generators, destructuring, modules, direct and indirect `eval`, `with`, Annex B, proper
tail calls, `using` and `await using`), Proxy and Reflect, BigInt, typed arrays with resizable and shared buffers,
Atomics (with waiting and notifying between agents: threads that have an engine each and share memory), RegExp (named groups, lookbehind, Unicode properties, the `v` flag with set operations and the emoji sequence properties), Promise combinators,
iterator helpers (including `concat`, `zip`, `chunks`, `windows`), Set methods, `Array.fromAsync`,
`Error.prototype.stack`, `JSON.rawJSON`, `Math.sumPrecise`, DisposableStack, mapped `arguments` objects, import
attributes with JSON modules, and several realms in one engine (each with its own global object and built-ins, which
is what frames in a page will use). Of the proposals: Temporal, ShadowRealm, and importing bytes.

Temporal and Intl are written in JavaScript (`src/js/temporal/*.js`, `src/js/intl/*.js` and the time zone table both
use, `src/js/shared/*.js`), following their specifications' algorithms step by step. Each is compiled the first time a
script reads its global (or calls a method that needs it, such as `Date.prototype.toLocaleString`), so pages that never
use them pay nothing. After changing those files, run `python tools/gen_js_parts.py` to regenerate
`src/js/temporal_js.h` and `src/js/intl_js.h`. They take the built-ins they use from a snapshot made when the realm is
set up (`prelude.cpp snapshotIntrinsics`), so a page that replaced `Array.prototype.sort` cannot change them.

Locale data, time zone rules and the formatters themselves come from ICU, the Unicode library that Windows 10 (1903)
and later ship as `icu.dll`; `src/js/icu.cpp` is the bridge. Temporal's calendars follow the Intl era and month code
proposal: the Hebrew, tabular Islamic, Coptic, Ethiopic, Indian and ISO-month calendars are computed in JavaScript
(`src/js/temporal/3b_calendars.js`), the Chinese, Korean, Persian and Umm al-Qura ones are read from ICU.
`intl402` test262, 2026-11-28: 3,349 of 3,394. What fails needs locale or calendar data newer than the ICU 72 of this
Windows: a few Chinese new years a day off, the `gara` digits, `und-150` as `en-Latn-150`, the 2024 zone links.

What still fails are proposals only, largest first: `import defer` and source-phase imports (about
260), decorators (22).

The Unicode tables are generated: `tools/gen_unicode.py` and `tools/gen_casing.py` read the test262 clone, and
`tools/gen_emoji.py` reads Unicode's `emoji-sequences.txt` and `emoji-zwj-sequences.txt`, downloaded into the
git-ignored `third_party/unicode-emoji`.

## Engine speed

JavaScript engine speed, after the spec-compliance work and without a JIT: hidden classes (shapes) with inline caches,
lazy function parsing plus an on-disk bytecode cache, computed-goto style dispatch. Values are already NaN-boxed. Later
candidates: generational GC, superinstructions, background parsing.

WebAssembly: an engine written from scratch (an interpreter, no JIT), reached through the JavaScript `WebAssembly`
API, with a global switch and a per-site switch to turn it off, the same way JavaScript can be turned off.

Small features slotted between the engine steps: resource monitor (CPU, RAM, GPU, VRAM, GPU temperature, plus a network
monitor), private windows, reader mode, page screenshots, RSS reader, translate selection, a frameless window with the tabs
in the title strip, and a headless mode driven by JSON commands for automated scripts and AI agents.
