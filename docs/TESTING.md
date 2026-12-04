# Testing

## Page tests

The page tests are in `tests/pages/`. Each one prints `PASS` and `FAIL` lines and a `SUMMARY` line to the console,
which `--screenshot` writes into `<out.png>.txt`:

```powershell
.\build\Release\tinybrowser.exe --screenshot "file:///E:/tiny browser/tests/pages/dom.html" out\dom.png
```

Most of them also pass in a reference browser, which is how their expectations were checked.

Opened as `file:` URLs: `dom.html`, `components.html`, `layout.html`, `svg.html`, `generated.html`, `floats.html`,
`selectors.html`, `counters.html`, `grid.html`, `cascade.html`, `media.html`, `text.html`, `colors.html`,
`gradients.html` (parsing and serialization; its bands are checked by eye or against a reference screenshot), `radius.html` (border-radius parsing, computed values and transitions; its shapes are checked by eye or against a reference screenshot), `borders.html` (border and outline styles: their keywords, the widths of none and hidden, widths snapped to whole pixels; how each style is drawn is checked by eye or against a reference screenshot), `clip-values.html` (computed `clip-path` values, from style sheets too; the background colour clipped as the bottom layer is, checked by eye or against a reference screenshot), `floats-inline.html` (floats among a line's text: on that line when they fit beside what is on it, below it when not, the text moving aside; what counts toward the room a float needs; each float's and word's place from a reference browser), `wrap-words.html` (words whose pieces are in different elements wrap as one, the starts of their boxes and the first line's styles going with them; each word's place from a reference browser), `kept-values.html` (computed values of the properties kept for scripts: initial values, inheritance, computed forms, their grammars, the shorthands that set them, CSS-wide keywords and the logical corner shapes; from a reference browser, but where it departs from the specifications, as the page says), `inline-boxes.html` (the boxes of inline elements: each one's box with its padding and borders, on one line and over several, and the height of its block; each from a reference browser, within a pixel), `flex-sizing.html` (percentage flex bases in columns, growing with minimums, items with `aspect-ratio`; each item's place and size from a reference browser), `table-layout.html` (table column widths: `table-layout: fixed`, `col` and `colgroup`, tables narrower than their columns; each table's and cell's place and width from a reference browser), `transforms3d.html` (3D transforms and the translate, rotate and scale properties: parsing, specified and computed values from a reference browser, transitions; its boxes are checked against a reference screenshot), `values.html`,
`fonts.html`, `sticky.html`, `animations.html`, `webgl.html`, `canvas.html`, `replaced.html`, `apis.html`,
`streams.html`, `logical.html`, `video.html`, `fullscreen.html`, `handlers.html`, `parser.html`, `cssom.html`,
`forms.html` (constraint validation, input values as numbers and dates, select, tables, progress and meter),
`rendered-text.html` (innerText, Range, compareDocumentPosition), `webanimations.html`, `containers.html`,
`firstline.html` (`::first-line`), `multicol.html` (multi-column layout), `mediadocs.html` (pictures and videos
opened as pages; needs the generated test clip), `selection.html` (Selection API, and selecting with the mouse), `focus.html` (focus events, focusable elements,
change on blur, `:user-invalid`), `selector-parsing.html` (invalid selectors, attribute case flags),
`textselection.html` (the text control selection APIs), `scope.html` (`@scope`), `fontloading.html` (`FontFace` and `document.fonts`, loading
a font of Windows by its file URL), `hscroll.html` (scrolling across, element scroll methods,
the client metrics), `mediastates.html` (`:playing`, `:paused` and the other media states; needs the clip of
`video.html`), `viewport.html` (the visual viewport, the resize steps, the root's and body's metrics),
`validation.html` (what each property's grammar takes, in style sheets, `CSS.supports()` and
script setters), `order.html` (flex and grid items by `order`), `cursor.html` (the `cursor` property), `pointer.html` and
`details.html`.

Served by the test server (`python tests/server.py`, then `http://localhost:8765/pages/...`): `net.html`,
`modules.html`, `late.html`, `history.html`, `svgimg.html`, `masks.html`, `navigation.html` (the Navigation API),
`indexeddb.html`, `workers.html`, `eventsource.html` (server-sent events from `/sse`), `xhr.html` (XMLHttpRequest against `/xhr`, which answers as its query asks; with `wait:12000`), `fetchapi.html` (Headers, Request, Response and fetch() against `/xhr` and `/res/redirect`; with `wait:15000`), `fileapi.html` (Blob, File, FileReader, FileReaderSync in a worker, blob: URLs; with `wait:6000`), `geometry.html` (DOMPoint, DOMRect, DOMQuad and DOMMatrix, matrices from strings, their serialization and the DOMRects elements give; with `wait:3000`), `tables.html` (the anonymous table boxes: content in a table or row that is not part of a table, rows and cells outside one; with blockified cells, forms in tables, trailing spaces in shrink-to-fit widths and overflow on inline boxes), `restyle.html` (styles after a script's changes, where only part of the page is styled again: `:has()` matches that change, the top of a shadow tree, shadow roots adopting sheets, elements in slots), `restylechildren.html` (styles after children come, go and move, where only part of the page is styled again: structural pseudo-classes, `+` and `~`, `:empty` and what follows it, an element coming into `<body>`, counters in generated content and list markers), `servertiming.html` (the Server-Timing headers on the performance entries, from `/xhr`), `eventtrust.html` (which events are trusted, and that a script cannot make one so; it loads `/sse`, opens an IndexedDB database and deletes it), `windowmembers.html` (what the window has, as WebIDL and HTML define it: which properties are enumerable, `window.event` while listeners run, the bars, `status`, `external` and the other legacy members), `resizeobserver.html` (ResizeObserver: each kind of box, the changes reported and not, the depth loop and its loop error, `window.onerror`'s five arguments; with `wait:3500`), `errorevents.html` (uncaught exceptions as error events: the message for each kind of value, the place of each, syntax errors, scripts of another origin with and without CORS, workers, `onerror`, `reportError()`; with `wait:3500`), `errorstack.html` (where errors are, as V8 has them: each frame of a stack with its name, line and column, the names V8 infers for functions with none, the columns of uncaught exceptions; from a reference browser; with `wait:3500`), `errormessages.html` (how TypeErrors name the code that failed, as V8 words them: callees, iterables and object patterns, literals folded as V8 folds them, values described by their type; values written into messages, and failed writes, defines, deletes, prototype changes and private members; what `JSON.parse` expected and where; from a reference browser; with `wait:1500`), `resourcetiming.html` (with `wait:14000`: Windows takes about 8 seconds to give up on the closed port it loads from), `toplayer.html` (dialogs, popovers, `::backdrop`), `pseudo.html` (`:valid`,
`:invalid`, `:in-range`, `:indeterminate`, `:dir()`, `:scope`, `::marker`), `frames.html` (nested browsing contexts and
messages between windows, and a removed frame's proxy), `frames-same.html` (same-origin frames reached as themselves, the event loop they share with the page, and a removed or moved one destroyed: in headless Chromium its focus check needs focus emulation, and its unload check fails, as Chrome fires `pagehide` at a removed frame), `frames-input.html` (input into a frame), `docwrite.html` (document.write() and document.open(): writes while the page is parsed, written scripts, and a script-created parser in a frame), `ports.html` (ports sent to workers and frames, and the two forms of a window's `postMessage`),
`sandbox.html` (sandboxed frames, link targets), `windows.html` (window.open and javascript: URLs; the reference
browser's pane does not block popups, so its first check differs there), `webcrypto.html` (crypto.subtle with the standard test vectors, and
public keys, signatures and ciphertexts a reference browser made), `formdata.html` (form entry lists, FormData,
the formdata event, a submission into a frame), `xpath.html` (XPath 1.0), `urlpattern.html` (URLPattern), `url.html` (URL parsing, setters, URLSearchParams), `ranges.html` (live ranges), `liveselection.html` (the selection moving with the tree), `doctype.html` (DocumentType, insertion validity), `documents.html` (DOMParser, createHTMLDocument, adoption), `imagebitmap.html` (createImageBitmap, pixel-exact), `offscreen.html` (OffscreenCanvas), `files.html` (file inputs, FileList, DataTransfer, multipart and text/plain bodies), `colorinput.html` (color inputs, showPicker), `namespaces.html` (createElementNS, the *AttributeNS methods), `dateinput.html` (the calendar of date inputs), `timeinput.html` (time inputs, date and time sanitization), `firstletter.html` (::first-letter in descendants), `frameallow.html` (iframe allow; with `wait:2500`), `lazy.html` (lazy loading; with `wait:3000`), `objectembed.html` (object and embed documents; with `wait:2500`), `keyboard.html` (keyboard events), `bidi.html` (right-to-left text and layout), `writing.html` (vertical writing), `svgtext.html` (SVG text and images), `subgrid.html` (subgrids; the reference browser differs on an automatic span, see
the page), `editing.html`, `editlines.html`, `editclick.html` and `designmode.html` (editing,
key by key as a reference browser has it), `transitions.html` (transitions of lengths and colours), `keyframes.html` (keyframe animations of lengths and colours), `cssanimations.html` (CSSAnimation and CSSTransition objects, seeking), `internals.html` (ElementInternals, custom states, form-associated
custom elements), `properties.html` (`@property` and
`CSS.registerProperty()`), `compression.html` and `filter-syntax.html` (the
`filter` and `backdrop-filter` grammar, their computed values, and the containing block they make; `filters.html`
beside it shows them painted and is checked by eye, and so are `svgfilters.html`, `svgfilters2.html` (lighting and
feImage), `svgshapefilters.html` (filters on shapes inside an svg), `cliptext.html` (clipPath text and clip rules), `opacitygroup.html` (opacity groups and backdrop roots) and `clipurl.html`, whose text says what each box shows).

Some want scripted input with `--do`:

| Page | `--do` |
|---|---|
| `layout.html` | `wheel:300,300,-120;click:300,300;click:300,122;click:620,124` |
| `selectors.html` | `move:150,200;down:150,200;move:150,60` |
| `pointer.html` | `move:200,262;click:200,262;move:600,262` |
| `details.html` | `click:30,122` |
| `animations.html` | `wait:900` |
| `masks.html` | `wait:1000` |
| `indexeddb.html` | `wait:1500` |
| `workers.html` | `wait:3000` |
| `frames.html`, `ports.html` | `wait:3000` |
| `frames-same.html` | `wait:2000` |
| `docwrite.html` (served) | `wait:3000` |
| `webanimations.html` | `wait:1000` |
| `webcrypto.html` | `wait:1500` |
| `compression.html` | `wait:500` |
| `sandbox.html` | `wait:2500` |
| `windows.html` | `wait:2000` |
| `mediadocs.html` | `wait:2500` |
| `selection.html` | `wait:200;down:20,142;move:110,142;up:110,142;wait:100;click:40,172;click:40,172;wait:100` |
| `focus.html` | `wait:200;click:60,144;type:ab;click:700,600;wait:100` |
| `textselection.html` | `wait:300` |
| `mediastates.html` | `wait:4000` |
| `fontloading.html` | `wait:1500` |
| `formdata.html` | `wait:4000` |
| `viewport.html` | `wait:200;size:1000,700;wait:300` |
| `hscroll.html` | `wait:300;hwheel:100,250,120;hwheel:100,160,120;wait:400` |
| `cursor.html` | `wait:200;cursor:70,147;cursor:190,147;cursor:290,147;cursor:430,147;cursor:70,207;cursor:150,207;cursor:270,207;cursor:400,207;cursor:520,207` |
| `frames-input.html` | `wait:1500;click:150,234;type:abc;click:140,274;wheel:200,350,-120;wait:500` |
| `inputediting.html` | `wait:300;type:x;key:backspace;key:ctrl+right;key:ctrl+right;key:ctrl+left;key:ctrl+shift+right;key:ctrl+backspace;key:ctrl+delete;key:ctrl+z;key:ctrl+z;key:ctrl+z;key:ctrl+y;key:up;key:shift+down;key:delete;key:backspace;type:ab;key:shift+home;key:ctrl+z;click:39,193;key:home;key:end;key:up;key:up;key:down;key:down;key:shift+up;key:ctrl+home;key:ctrl+shift+end;key:right;key:enter;type:z;key:ctrl+z;key:ctrl+left;wait:600;click:39,134;key:shift;wait:600;down:39,134;move:100,134;move:145,134;up:145,134;key:shift;wait:600;click:88,134;click:88,134;key:shift;click:88,134;key:shift;wait:600;click:70,193;click:70,193;key:shift;click:70,193;key:shift;wait:600;down:39,174;move:50,200;move:57,212;up:57,212;key:shift;wait:600;click:66,304;key:shift;key:ctrl+left;key:ctrl+right;key:ctrl+backspace;key:ctrl+z;wait:600;click:40,304;click:40,304;key:shift;wait:600;click:39,344;key:shift;type:x;key:backspace;key:delete;key:shift+end;wait:600;click:280,384;key:shift;type:xyz;key:shift+left;key:shift+left;type:q;key:escape;wait:300` |
| `inputclipboard.html` | `wait:300;key:ctrl+c;key:end;key:ctrl+v;key:ctrl+z;key:ctrl+a;key:ctrl+x;key:ctrl+v;key:ctrl+v;key:ctrl+a;key:ctrl+c;key:ctrl+x;key:end;key:ctrl+v;click:100,174;key:ctrl+v;click:100,254;key:ctrl+a;key:ctrl+c;key:ctrl+x;key:escape;wait:300` |
| `video.html` | `wait:14000` |
| `files.html?pick=1` (served) | `wait:3000;files:E:/tiny browser/tests/pages/upload/note.txt\|E:/tiny browser/tests/pages/upload/data.json;click:90,137;wait:1500;files:;click:90,137;wait:2000` |
| `colorinput.html?pick=1` (served) | `wait:800;color:#12AB34;click:30,132;wait:700;color:#12ab34;click:30,132;wait:300;color:;click:30,132;wait:1500` |
| `dateinput.html?pick=1` (served) | `wait:300;date:2026-12-25;click:155,132;date:2026-12-25;click:155,167;date:2026-12-25;click:155,202;date:2026-12-25;click:155,237;wait:3500` |
| `timeinput.html?pick=1` (served) | `wait:300;time:13:45;click:155,132;time:07:05:30;click:155,167;wait:2500` |
| `keyboard.html` | `wait:200;type:aB1;key:enter;key:backspace;type:xx;wait:300` |
| `editing.html` | `wait:200;type:x;key:right;key:backspace;key:enter;key:end;key:up;key:delete;key:delete;type: ;type: ;type:z;key:home;key:shift+enter;key:left;type:q;type:c;key:escape;wait:300` |
| `editlines.html` | `wait:200;key:backspace;key:enter;key:enter;key:up;type:e;key:down;key:end;key:shift+left;key:shift+left;type:f;key:down;key:tab;key:end;key:enter;type:g;key:backspace;key:backspace;key:escape;wait:300` |
| `editwords.html` | `wait:200;key:ctrl+right;key:ctrl+right;key:ctrl+right;key:ctrl+shift+right;key:ctrl+shift+left;key:right;key:ctrl+backspace;key:ctrl+delete;key:end;key:ctrl+right;key:ctrl+left;key:ctrl+left;key:ctrl+a;key:escape;wait:300` |
| `editformat.html` | `wait:200;key:ctrl+b;wait:300` |
| `copypage.html` | `wait:200;key:ctrl+c;click:60,184;key:ctrl+v;key:ctrl+c;click:60,184;key:ctrl+v;key:escape;wait:300` |
| `editplain.html` | `wait:200;key:enter;key:shift+enter;key:ctrl+a;key:ctrl+b;key:escape;wait:300` |
| `editscroll.html` | `wait:200;key:end;key:enter;key:enter;key:enter;key:enter;key:enter;type:x;key:tab;key:end;key:left;key:down;key:down;key:escape;wait:300` |
| `editclipboard.html` | `wait:200;key:ctrl+c;key:end;key:ctrl+v;key:ctrl+a;key:ctrl+c;key:end;key:ctrl+v;key:shift+home;key:ctrl+x;key:ctrl+v;key:escape;wait:300` |
| `editclick.html` | `wait:200;click:20,132;type:a;key:backspace;key:backspace;click:250,192;key:right;key:right;key:left;type:b;key:escape;wait:300` |
| `designmode.html` | `wait:200;type:k;key:enter;type:x;key:backspace;key:backspace;key:escape;wait:300` |
| `urlbar.html` (served) | `wait:300;key:ctrl+l;key:end;key:ctrl+shift+left;key:ctrl+c;click:100,130;key:ctrl+v;click:150,60;click:150,60;key:ctrl+c;click:100,130;key:ctrl+v;down:1000,60;move:132,60;up:132,60;key:ctrl+c;click:100,130;key:ctrl+v;key:ctrl+l;type:x;key:backspace;key:ctrl+v;type:#ab;key:backspace;key:left;key:shift+right;type:q;key:shift+home;key:ctrl+x;key:ctrl+v;key:end;key:shift+left;key:delete;type:qzz;key:ctrl+backspace;type:done;key:enter;wait:300` |

The `type:text` op presses the key of each character (keydown, the character, keyup); `key:name` presses enter,
backspace, delete, tab, escape, shift, left, right, up, down, home, end or a letter, and `key:shift+name` and
`key:ctrl+name` the same with shift or Ctrl held (Ctrl with a letter types its control character, as Ctrl+C does).
A headless run's clipboard is its own, so the clipboard pages leave the user's alone. A headless run's `AudioContext` is rendered in real time to nothing and its audio and video elements play muted underneath (scripts still see their own `muted`), so no sound plays; `TB_AUDIO_DEVICE=1` sends both to the default output device instead (`webaudio-live.html` plays only silence, to try the device path). In the reference browser the editing pages are run with the same keys pressed one by one. The `color:#rrggbb` op answers the next colour picker the same way. The `date:yyyy-mm-dd` op answers the next calendar. The `files:path|path` op gives the next file picker those files instead of opening the Windows dialog (`files:` with none
cancels it); `files.html` checks the rest against a reference browser through `DataTransfer`. The `size:w,h` op resizes the window, as a user would. The `cursor` op moves the pointer and logs the cursor shown there; `cursor.html` must log `CURSOR` move, crosshair,
wait, none, default, text, pointer, text and default, in that order.
`urlbar.html` checks the browser's own address bar (so it has no reference browser): what is copied from it reaches the page as paste events, and the address it is left with is gone to.

`--do` coordinates are in the window, so a page point is about 112 px lower with the default rows. In `layout.html`
the wheel must log `WHEEL 100 of 100`, the first click `CLICK wheel 6`, the second click, which lands on a row that
was scrolled out of view, nothing, and the third, on a span inside a button, `BUTTON submitted by iconButton`. In
`selectors.html` the `HOVER` lines go from grey to green with a blue child (hovered), then a red text (pressed), then
grey with the red text (pressed, no longer hovered). `video.html` needs the clips that
`tinybrowser.exe --make-test-video tests/pages/media/clip.mp4` and `... tests/pages/media/clip-frag.mp4 --fragmented`
write. `modules.html` prints its result inside the page, not as a `SUMMARY` line.

## Other suites

- `tinybrowser.exe --selftest out\selftest.txt`: the engine's unit tests (exit code 0 when they pass).
- `python tests/run_js_tests.py`: the JavaScript suites in `tests/js/` (language, built-ins, async, garbage
  collection, regular expressions). In the browser, F12 then Console gives a prompt for the same engine; a script that
  runs longer than five seconds there is stopped.
- The parser and engine conformance suites are in [CONFORMANCE.md](CONFORMANCE.md).

## Debugging aids

Environment variables:

- `TB_INJECT_JS`: a script run before the page's own.
- `TB_TRACE_THROWS=1`: every exception, with its stack, in the console.
- `TB_SCRIPT_DEADLINE_MS`: more than the 8 seconds a script task may run.
- `TB_SLOW_TASK_MS=N`: tasks that take N ms or more are named in the console. With it, `TB_PROFILE=1` shows where the
  page's scripts spent the time (1 ms samples of the script position, and the time of every native call), and
  `TB_NATIVE_PROFILE=1` takes 1 ms samples of the browser's own call stacks, named from the program database beside
  the exe.
- `TB_NATIVE_PROFILE_STALL_MS` with `TB_NATIVE_PROFILE_STALL_FILE`: the profile of any task that runs longer, written
  to that file.

- `TB_CRASH_FILE`: a crash writes the call stack, with source lines, to that file.

A script stopped for running too long leaves its stack in the console.
