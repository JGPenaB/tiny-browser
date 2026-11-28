"""Runs the html5lib tests against our HTML parser (src/html_parser.cpp).

    python tests/run_html5lib.py <html5lib-tests checkout> [-v] [file filter]

The checkout is https://github.com/html5lib/html5lib-tests; its tree-construction tests moved to web-platform-tests
in 2026, so for those check out commit 9329e64 there (`git checkout 9329e64 -- tree-construction`). TB_EXE names the
browser executable (default: out/devbuild/Release/tinybrowser.exe). Prints the pass count per file and, with -v, each
failing case with the tree we made and the expected one. Parse errors are not compared: browsers do not report them.
"""
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.environ.get('TB_EXE', os.path.join(ROOT, 'out', 'devbuild', 'Release', 'tinybrowser.exe'))
args = [a for a in sys.argv[1:] if not a.startswith('-')]
verbose = '-v' in sys.argv
suite = args[0]
only = args[1] if len(args) > 1 else ''


def run_batch(mode, records):
    with tempfile.TemporaryDirectory() as tmp:
        inp, out = os.path.join(tmp, 'in.txt'), os.path.join(tmp, 'out.txt')
        with open(inp, 'wb') as f:  # each field as its length in bytes, ':' and the bytes
            for r in records:
                for field in r:
                    b = field.encode('utf-8', 'surrogatepass')
                    f.write(str(len(b)).encode() + b':' + b)
        subprocess.run([EXE, mode, inp, out], check=True, timeout=600)
        data = open(out, 'rb').read()
    results, i = [], 0
    while i < len(data):
        colon = data.index(b':', i)
        n = int(data[i:colon])
        results.append(data[colon + 1:colon + 1 + n].decode('utf-8', 'replace'))
        i = colon + 1 + n
    return results


def tree_tests():
    folder = os.path.join(suite, 'tree-construction')
    if not os.path.isdir(folder):
        return 0, 0
    total = passed = 0
    for name in sorted(os.listdir(folder)):
        if not name.endswith('.dat') or only not in name:
            continue
        text = open(os.path.join(folder, name), encoding='utf-8', newline='').read()  # a CR in a test is data
        cases = []
        for block in re.split(r'\n\n(?=#data\n)', '\n' + text.strip('\n') + '\n'):
            block = block.lstrip('\n')
            if not block.startswith('#data\n'):
                continue
            sections, cur = {}, None
            for line in block.split('\n'):
                if line.startswith('#') and line[1:].split(' ')[0] in ('data', 'errors', 'new-errors', 'document-fragment', 'document', 'script-off', 'script-on'):
                    cur = line[1:]
                    sections[cur] = []
                elif cur is not None:
                    sections[cur].append(line)
            data = '\n'.join(sections.get('data', []))
            expected = '\n'.join(sections.get('document', [])).rstrip('\n') + '\n'
            context = '\n'.join(sections.get('document-fragment', [])).strip()
            scripting = 'off' if 'script-off' in sections else 'on'
            cases.append((data, context, scripting, expected))
        if not cases:
            continue
        got = run_batch('--html5lib-tree', [(c[0], c[1], c[2]) for c in cases])
        ok = 0
        for c, g in zip(cases, got):
            if g == c[3]:
                ok += 1
            elif verbose:
                print('FAIL %s %s\n  input: %r\n  got:\n%s  want:\n%s' % (name, ('context ' + c[1]) if c[1] else '', c[0], g, c[3]))
        print('%-45s %4d / %4d' % ('tree-construction/' + name, ok, len(cases)))
        total += len(cases)
        passed += ok
    return passed, total


def unescape(s):  # the doubleEscaped tests write \\uXXXX
    return re.sub(r'\\u([0-9A-Fa-f]{4})', lambda m: chr(int(m.group(1), 16)), s)


def unescape_all(v):
    if isinstance(v, str):
        return unescape(v)
    if isinstance(v, list):
        return [unescape_all(x) for x in v]
    if isinstance(v, dict):
        return {unescape(k): unescape_all(x) for k, x in v.items()}
    return v


def merge_chars(tokens):
    out = []
    for t in tokens:
        if t[0] == 'Character' and out and out[-1][0] == 'Character':
            out[-1] = ['Character', out[-1][1] + t[1]]
        else:
            out.append(list(t))
    return out


def token_tests():
    folder = os.path.join(suite, 'tokenizer')
    if not os.path.isdir(folder):
        return 0, 0
    total = passed = 0
    for name in sorted(os.listdir(folder)):
        if not name.endswith('.test') or only not in name:
            continue
        tests = json.load(open(os.path.join(folder, name), encoding='utf-8')).get('tests', [])
        records, expected = [], []
        for t in tests:
            inp, out = t['input'], t['output']
            if t.get('doubleEscaped'):
                inp = unescape(inp)
                out = unescape_all(out)
            if any(0xD800 <= ord(ch) <= 0xDFFF for ch in inp):
                continue  # lone surrogates cannot be written as UTF-8
            for state in t.get('initialStates', ['Data state']):
                records.append((state, t.get('lastStartTag', ''), inp))
                expected.append((t['description'], merge_chars(out)))
        if not records:
            continue
        got = run_batch('--html5lib-tokens', records)
        ok = 0
        for r, (desc, want), g in zip(records, expected, got):
            try:
                mine = merge_chars(json.loads(g))
            except ValueError:
                mine = None
            want = [w[:4] if w[0] == 'StartTag' and len(w) > 3 and w[3] else (w[:3] if w[0] == 'StartTag' else w) for w in want]
            if mine == want:
                ok += 1
            elif verbose:
                print('FAIL %s %r (%s)\n  input: %r\n  got:  %s\n  want: %s' % (name, desc, r[0], r[2], mine, want))
        print('%-45s %4d / %4d' % ('tokenizer/' + name, ok, len(records)))
        total += len(records)
        passed += ok
    return passed, total


tp, tt = tree_tests()
kp, kt = token_tests()
print('tree construction: %d / %d passed; tokenizer: %d / %d passed' % (tp, tt, kp, kt))
sys.exit(0 if tp == tt and kp == kt else 1)
