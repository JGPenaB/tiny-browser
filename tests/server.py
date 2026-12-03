"""Tiny local test site for the browser's forms, cookies, redirects and layout. Run: python tests/server.py"""
import html
import json
import os
import struct
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

STYLE = """<style>
body{font-family:Segoe UI,Arial,sans-serif;margin:0;background:#f4f5f7;color:#222}
header{display:flex;align-items:center;justify-content:space-between;background:#243447;color:#fff;padding:10px 24px}
header nav{display:flex;gap:18px}
header a{color:#cfe3ff;text-decoration:none}
main{max-width:720px;margin:24px auto;padding:0 16px}
.card{background:#fff;border:1px solid #d9dde3;border-radius:12px;padding:18px 22px;margin-bottom:18px;position:relative}
.badge{position:absolute;top:12px;right:14px;background:#e8f0fe;color:#1a56c4;border-radius:10px;padding:2px 10px;font-size:12px}
.row{display:flex;gap:10px;align-items:center;margin:10px 0}
.row label{width:90px;color:#555}
.row input[type=text],.row input[type=password],.row select{flex:1;padding:7px 10px;border:1px solid #b8c0cc;border-radius:6px;font-size:14px}
button,input[type=submit]{background:#1a73e8;color:#fff;border:1px solid #1a73e8;border-radius:6px;padding:7px 16px;font-size:14px}
.tags span{display:inline-block;background:#eef1f5;border-radius:12px;padding:3px 12px;margin:2px 4px 2px 0;font-size:13px}
pre{background:#f0f2f5;padding:10px;border-radius:6px;white-space:pre-wrap}
.clip{width:180px;height:22px;overflow:hidden;border:1px dashed #999}
</style>"""

def page(title, body):
    return f"<!doctype html><html><head><meta charset=utf-8><title>{title}</title>{STYLE}</head><body>" \
           f"<header><b>Test Site</b><nav><a href='/'>Home</a><a href='/echo'>Cookies</a></nav></header><main>{body}</main></body></html>"

def png(w, h, rgb=(200, 30, 30)):
    """A PNG file of one colour."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
    rows = b"".join(b"\x00" + bytes(rgb) * w for _ in range(h))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def send(self, body, status=200, headers=()):
        data = body.encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        for k, v in headers:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        u = urlparse(self.path)
        q = parse_qs(u.query)
        cookies = self.headers.get("Cookie", "")
        if u.path == "/":
            self.send(page("Forms test", """
<div class=card><span class=badge>GET</span><h2>Search</h2>
<form action="/search" method="get"><div class=row><label>Query</label><input type=text name=q placeholder="Type and press Enter"><input type=submit value="Go"></div></form></div>
<div class=card><span class=badge>POST</span><h2>Sign in</h2>
<form action="/login" method="post">
<input type=hidden name=csrf value="tok123">
<div class=row><label>User</label><input type=text name=username></div>
<div class=row><label>Password</label><input type=password name=password></div>
<div class=row><label>Plan</label><select name=plan><option value=free>Free</option><option value=pro selected>Pro</option><option value=team>Team</option></select></div>
<div class=row><label></label><input type=checkbox name=remember value=yes checked> Remember me &nbsp; <input type=radio name=mode value=a checked> A <input type=radio name=mode value=b> B</div>
<div class=row><label>Notes</label><textarea name=notes rows=2 cols=30>hello</textarea></div>
<div class=row><label></label><button type=submit name=go value=1>Sign in</button></div>
</form></div>
<div class=card><h2>Layout bits</h2><p class=tags><span>inline-block</span><span>pills</span><span>wrap nicely</span></p>
<div class=clip>This long sentence is clipped by overflow hidden and must not spill out of its dashed box.</div></div>"""))
        elif u.path == "/search":
            self.send(page("Search results", f"<div class=card><h2>Results for: {html.escape(q.get('q', [''])[0])}</h2><p>Query string: <code>{html.escape(u.query)}</code></p></div>"))
        elif u.path == "/welcome":
            self.send(page("Welcome", f"<div class=card><h2>Signed in</h2><p>Cookie header received by server:</p><pre>{html.escape(cookies) or '(none)'}</pre></div>"))
        elif u.path == "/echo":
            self.send(page("Cookies", f"<div class=card><h2>Cookies</h2><pre>{html.escape(cookies) or '(none)'}</pre><p>Referer: {html.escape(self.headers.get('Referer', '(none)'))}</p></div>"))
        elif u.path == "/refresh":
            self.send("<!doctype html><html><head><meta http-equiv=refresh content='0; url=/echo'><title>Refreshing</title></head><body>Redirecting</body></html>")
        elif u.path.startswith("/pages/"):  # the script test pages in tests/pages, served so they have an http origin
            root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "pages")
            path = os.path.normpath(os.path.join(root, *u.path[len("/pages/"):].split("/")))
            binary = {".gif": "image/gif", ".png": "image/png", ".jpg": "image/jpeg", ".mp4": "video/mp4", ".xml": "application/xml"}.get(os.path.splitext(path)[1])
            try:
                if not path.startswith(root + os.sep):
                    raise OSError("outside the pages folder")
                if binary:  # pictures and media, as they are
                    data = open(path, "rb").read()
                    self.send_response(200)
                    self.send_header("Content-Type", binary)
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return
                body = open(path, encoding="utf-8").read()
            except OSError:
                self.send(page("Not found", ""), 404)
                return
            q = parse_qs(u.query)
            if "delay" in q:
                time.sleep(int(q["delay"][0]) / 1000)
            if path.endswith(".svg"):
                self.send_raw(body, "image/svg+xml")
                return
            if path.endswith((".js", ".mjs")):  # module files: ?type= overrides the content type, ?cors=1 allows other origins
                headers = [("Access-Control-Allow-Origin", "*")] if "cors" in q else []
                self.send_raw(body, q.get("type", ["text/javascript"])[0], headers)
                return
            self.send(body, headers=[("Set-Cookie", "visible=1; Path=/"), ("Set-Cookie", "secret=hidden; Path=/; HttpOnly")])
        elif u.path == "/res/dot.png":  # a plain picture of the size asked for, after ?delay= milliseconds
            if "delay" in q:
                time.sleep(int(q["delay"][0]) / 1000)
            data = png(int(q.get("w", ["4"])[0]), int(q.get("h", ["3"])[0]))
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(data)))
            if "tao" in q:  # ?tao= its Timing-Allow-Origin header (Resource Timing)
                self.send_header("Timing-Allow-Origin", q["tao"][0])
            self.end_headers()
            self.wfile.write(data)
        elif u.path == "/res/late.css":  # a style sheet with the text given in ?css=, after ?delay= milliseconds
            if "delay" in q:
                time.sleep(int(q["delay"][0]) / 1000)
            self.send_raw(q.get("css", [""])[0], "text/css")
        elif u.path == "/res/redirect":  # a redirect (302) to ?to=
            self.send_response(302)
            self.send_header("Location", q.get("to", ["/"])[0])
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif u.path == "/sse":
            self.sse(q)
        elif u.path == "/xhr":
            self.xhr("GET", q, b"")
        elif u.path.startswith("/api/"):
            self.api("GET", u, "")
        else:
            self.send(page("Not found", "<div class=card><h2>404</h2></div>"), 404)

    def send_raw(self, body, ctype, headers=(), status=200):
        data = body.encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        for k, v in headers:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(data)

    # Server-sent events for the EventSource test, written in pieces that split lines, a CRLF and a UTF-8 sequence.
    # ?case=status answers 404 and ?case=type text/plain; ?cors=1 lets other origins read it. The stream ends (and the
    # client reconnects) after an event left unfinished; a reconnection gets its Last-Event-ID back and an "end" event.
    def sse(self, q):
        case = q.get("case", [""])[0]
        self.send_response(404 if case == "status" else 200)
        self.send_header("Content-Type", "text/plain" if case == "type" else "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        if "cors" in q:
            self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        last = self.headers.get("Last-Event-ID")
        if last is not None:
            pieces = [b"data: again " + last.encode() + b"\n\n", b"event: end\ndata: x\n\n"]
        else:
            pieces = [b"\xef\xbb\xbfretry: 50\n: a comment\n", b"data: one\n\n", b"data: two\r", b"\ndata:lines\r\n\r", b"\n",
                      b"event: custom\ndata: x\nid: 7\n\n", b"data\n\n", b"id: 8\n\n", b"data: \xc3", b"\xa9t\xc3\xa9\rfoo: bar\r\r",
                      b"data: unfinished"]
        try:
            for p in pieces:
                self.wfile.write(p)
                self.wfile.flush()
                time.sleep(0.03)
            if last is not None:
                time.sleep(5)  # (held open: the page closes it)
        except (BrokenPipeError, ConnectionResetError):
            pass

    # A response made to order for the XMLHttpRequest test, after ?delay= ms: ?status= and ?reason= its status line,
    # ?type= its Content-Type (none: no header), its body ?body= as UTF-8 or ?hex= bytes, written in ?chunks= pieces
    # ?gap= ms apart (then with no Content-Length unless ?length= gives one; none: no header), ?h= extra header lines,
    # ?cors=1 and ?expose= for other origins (?preflight=fail: an OPTIONS request is refused). ?echo=1: the body is the
    # request (method, headers in order, body) as JSON.
    def xhr(self, method, q, raw):
        one = lambda k, d="": q.get(k, [d])[0]
        if method == "OPTIONS" and one("preflight") == "fail":  # (a CORS preflight refused)
            self.send_raw("", "text/plain", status=403)
            return
        if one("delay"):
            time.sleep(int(one("delay")) / 1000)
        if one("echo"):
            data = json.dumps({"method": method, "headers": [[k, v] for k, v in self.headers.items()],
                               "body": raw.decode("latin-1")}).encode("utf-8")
        else:
            data = bytes.fromhex(one("hex")) if "hex" in q else one("body").encode("utf-8")
        chunks = max(1, int(one("chunks", "1")))
        try:
            self.send_response(int(one("status", "200")), one("reason") or None)
            if one("type", "text/plain") != "none":
                self.send_header("Content-Type", one("type", "application/json" if one("echo") else "text/plain"))
            length = one("length", str(len(data)) if chunks == 1 else "none")
            if length != "none":
                self.send_header("Content-Length", length)
            for line in q.get("h", []):
                name, _, value = line.partition(":")
                self.send_header(name.strip(), value.strip())
            if one("cors"):
                self.send_header("Access-Control-Allow-Origin", "*")
            if one("expose"):
                self.send_header("Access-Control-Expose-Headers", one("expose"))
            self.end_headers()
            size = -(-len(data) // chunks)
            for i in range(chunks if method != "HEAD" else 0):
                if i:
                    time.sleep(int(one("gap", "100")) / 1000)
                self.wfile.write(data[i * size:(i + 1) * size])
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass

    # JSON endpoints for fetch/XMLHttpRequest tests. /api/cors allows any origin, /api/preflight allows custom
    # methods and headers, everything else is same-origin only.
    def api(self, method, u, raw):
        origin = self.headers.get("Origin", "")
        info = {"method": method, "path": u.path, "query": u.query, "body": raw, "origin": origin,
                "cookie": self.headers.get("Cookie", ""), "contentType": self.headers.get("Content-Type", ""),
                "custom": self.headers.get("X-Test", "")}
        hdrs = [("X-Reply", "yes")]
        if u.path == "/api/cors":
            hdrs.append(("Access-Control-Allow-Origin", "*"))
        if u.path == "/api/preflight":
            hdrs += [("Access-Control-Allow-Origin", origin or "*"), ("Access-Control-Allow-Headers", "x-test, content-type"),
                     ("Access-Control-Allow-Methods", "GET, POST, PUT, DELETE")]
        if u.path == "/api/script.js":
            self.send_raw("window.loadedByScript = (window.loadedByScript || 0) + 1;", "text/javascript", hdrs)
        elif u.path == "/api/missing":
            self.send_raw("{}", "application/json", hdrs, 404)
        elif method == "OPTIONS":
            self.send_raw("", "text/plain", hdrs, 204)
        else:
            self.send_raw(json.dumps(info), "application/json", hdrs)

    def do_OPTIONS(self):
        if urlparse(self.path).path == "/xhr":
            self.xhr_with_body()
            return
        self.api("OPTIONS", urlparse(self.path), "")

    def xhr_with_body(self):  # (the other methods, which only /xhr answers)
        if urlparse(self.path).path != "/xhr":
            self.send_error(501)
            return
        n = int(self.headers.get("Content-Length", "0"))
        self.xhr(self.command, parse_qs(urlparse(self.path).query), self.rfile.read(n))

    do_DELETE = do_patch = do_PATCH = do_HEAD = xhr_with_body

    def do_PUT(self):
        if urlparse(self.path).path == "/xhr":
            self.xhr_with_body()
            return
        n = int(self.headers.get("Content-Length", "0"))
        self.api("PUT", urlparse(self.path), self.rfile.read(n).decode("utf-8", "replace"))

    def do_POST(self):
        if urlparse(self.path).path == "/xhr":
            self.xhr_with_body()
            return
        n = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(n).decode("utf-8", "replace")
        f = parse_qs(raw)
        if self.path.startswith("/api/"):
            self.api("POST", urlparse(self.path), raw)
            return
        if self.path == "/login":
            user = f.get("username", [""])[0]
            ok = f.get("csrf", [""])[0] == "tok123" and self.headers.get("Origin", "") == "http://localhost:8765"
            fields = ",".join(sorted(f.keys()))
            self.send("", 303, [("Location", "/welcome"),
                                ("Set-Cookie", f"session=user-{user}-ok{int(ok)}; Path=/; Max-Age=3600; HttpOnly; SameSite=Lax"),
                                ("Set-Cookie", f"fields={fields.replace(',', '+')}; Path=/"),
                                ("Set-Cookie", f"plan={f.get('plan', [''])[0]}-{f.get('mode', [''])[0]}-{f.get('remember', ['no'])[0]}; Path=/")])
        else:
            self.send(page("Not found", ""), 404)

ThreadingHTTPServer(("127.0.0.1", 8765), H).serve_forever()
