# Conformance

How the parser and the JavaScript engine are checked against their standards' own test suites.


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
and later ship as `icu.dll`; `src/js/icu.cpp` is the bridge. So do `toUpperCase` and `toLowerCase` (the root locale's
mappings, which are Unicode's default case conversion) and the canonical forms the regular expression `i` flag
compares; this ICU knows Unicode 15.0, so the case pairs Unicode 16 and 17 added (Garay, some Latin and Cyrillic
letters) are not mapped yet. Temporal's calendars follow the Intl era and month code
proposal: the Hebrew, tabular Islamic, Coptic, Ethiopic, Indian and ISO-month calendars are computed in JavaScript
(`src/js/temporal/3b_calendars.js`), the Chinese, Korean, Persian and Umm al-Qura ones are read from ICU.
`intl402` test262, 2026-11-28: 3,349 of 3,394. What fails needs locale or calendar data newer than the ICU 72 of this
Windows: a few Chinese new years a day off, the `gara` digits, `und-150` as `en-Latn-150`, the 2024 zone links.

`Date.parse` (and `new Date(string)`) reads the Date Time String Format as 21.4.1.32 has it. Other strings are left to
each implementation (21.4.3.2); they are read by the rules of Chrome's parser, since pages pass whatever Chrome takes:
`2024/01/15` and `1/15/24`, month names (`Jan 15, 2024`, `15-Jan-2024`), `AM` and `PM`, zone names and offsets
(`GMT+0100`, `PST`, `-05:00`), text in parentheses skipped, and a date with a space before its time (`2024-01-15 10:00`)
read as local time. The cases in `tests/js/builtins.js` give Edge's values, taken in two time zones.

What still fails are proposals only, largest first: `import defer` and source-phase imports (about
260), decorators (22).

The Unicode tables are generated: `tools/gen_unicode.py` reads the test262 clone, and
`tools/gen_emoji.py` reads Unicode's `emoji-sequences.txt` and `emoji-zwj-sequences.txt`, downloaded into the
git-ignored `third_party/unicode-emoji`.
