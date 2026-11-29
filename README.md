# Tiny Browser

A from-scratch web browser for Windows in C++20. No Chromium, WebKit, Gecko, Electron, or third-party
JavaScript engine. The only dependencies are Windows system APIs:

| Concern | Implementation |
|---|---|
| HTML | The HTML Standard's parser: tokenizer state machine, tree construction with every insertion mode, the adoption agency, foster parenting, foreign content, the fragment algorithm for `innerHTML`, the full named character reference table (`src/html_parser.cpp`); tree helpers in `src/html.cpp` |
| CSS | Own parser, Selectors 4 with the pseudo-elements `::before`, `::after`, `::marker`, `::placeholder`, `::backdrop`, `::first-letter` and `::first-line`, specificity, cascade layers, inheritance, media queries, custom properties, CSSOM (`src/css.cpp`) |
| Layout | Own block / inline / table / flexbox / grid / multi-column layout, inline-block, absolute / relative / fixed positioning, overflow clipping, boxes that scroll, CSS transforms (`src/layout_engine.cpp`) |
| SVG | Inline SVG: paths, basic shapes, groups, `use` and symbols, transforms, fill and stroke, viewBox fitting, drawn as Direct2D geometry; shapes have client rects where they are drawn and `getBBox()` (`src/svg.cpp`, `tests/pages/svg.html`) |
| Rendering | Display list painted on the GPU with Direct2D 1.1 on a Direct3D 11 flip-model swap chain (`src/gpu.cpp`, `src/render.cpp`) |
| Canvas | The 2D context with Direct2D on its own Direct3D 11 device (`src/canvas2d.cpp`); WebGL 1 on the GPU's OpenGL driver (opengl32 ships with Windows), GLSL ES shaders given to it as desktop GLSL (`src/webgl.cpp`) |
| Media | `<video>` and `<audio>` on Media Foundation's media engine (MP4 with H.264 and AAC, MP3, WAV and the other formats Windows plays), frames copied out for the page's painter (`src/media.cpp`); Media Source Extensions with our own fragmented-MP4 parser and track buffers, given to the media engine as a media source of our own (`src/mse.cpp`) |
| Text | DirectWrite (shaping, font fallback, color emoji) with word-width caches (`src/text.cpp`) |
| Networking | WinHTTP transport (HTTPS via SChannel, HTTP/2, gzip/deflate/brotli); our own redirect handling, GET/POST, Referer/Origin policy; plus `file:` and `data:` (`src/http.cpp`) |
| Cookies | Own cookie jar: third-party cookies blocked, SameSite enforced, persistent cookies DPAPI-encrypted on disk (`src/http.cpp`) |
| Forms | Text fields, passwords, checkboxes, radios, dropdowns, textareas, buttons, with their state on the element; constraint validation; GET, POST and dialog submission; `<meta refresh>` (`src/html.cpp`, `src/shell.cpp`) |
| Frames | Each iframe a nested page with its own scripts, laid out and painted in its box, with messages, ports and input between windows, and sandboxing (`src/shell.cpp`, `src/script.cpp`) |
| Top layer | Modal dialogs and popovers over the page with their `::backdrop`, Esc and light dismiss (`src/layout_engine.cpp`, `src/script_prelude.h`) |
| Images | Windows Imaging Component: PNG, JPEG, GIF, BMP, ICO, WebP (`src/http.cpp`); SVG files are parsed, styled with their own style sheets and drawn by the SVG painter at their natural size (`src/shell.cpp`, `tests/pages/svgimg.html`) |
| Passwords | Save prompt after sign-in, autofill on return; DPAPI-encrypted vault that is only decrypted while in use (`src/storage.cpp`, `src/shell.cpp`) |
| JavaScript | Own engine in `src/js/`: parser, bytecode compiler, register VM, mark-and-sweep garbage collector, standard library, and a backtracking regular expression engine. Pages reach it through the DOM bindings in `src/script.cpp` |
| Shell | Tabs, address bar, menu bar, history, bookmarks bar (rows the user can rearrange), devtools with Elements, Network, Performance and a JavaScript Console (`src/shell.cpp`) |

Release build is ~1.5 MB with no DLLs beyond what ships with Windows. Where it stands and what is missing: [docs/ROADMAP.md](docs/ROADMAP.md).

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

Testing, the page tests and the debugging aids are described in [docs/TESTING.md](docs/TESTING.md).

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

## Documentation

- [Roadmap](docs/ROADMAP.md): the milestones, the latest standards pass and the known gaps.
- [Testing](docs/TESTING.md): the page tests, the other suites and the debugging aids.
- [Conformance](docs/CONFORMANCE.md): the html5lib and test262 results.
