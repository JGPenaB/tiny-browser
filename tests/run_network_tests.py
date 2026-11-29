"""Exercise fetch/XHR security through two local origins; no external services or dependencies."""
import json
import gzip
import os
from pathlib import Path
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit


PAGE = r"""<!doctype html><meta charset="utf-8"><title>Network regression tests</title>
<script>
const other = OTHER_ORIGIN;
let passed = 0, failed = 0;
function check(name, ok) {
  if (ok) passed++; else failed++;
  console.log((ok ? 'PASS ' : 'FAIL ') + name);
}
async function blocked(name, url, options) {
  try { await fetch(url, options); check(name, false); }
  catch (e) { check(name, e instanceof TypeError); }
}
const redirect = (target, status = 302) => '/redirect?status=' + status + '&to=' + encodeURIComponent(target);
(async function () {
  document.cookie = 'existing=yes; Path=/';
  let r = await fetch('/echo');
  check('same-origin credentials are sent', (await r.json()).cookie.includes('existing=yes'));
  r = await fetch('/echo?set=omitted', { credentials: 'omit' });
  check('omit sends no cookies', (await r.json()).cookie === '');
  check('omit ignores Set-Cookie', !(await (await fetch('/echo')).json()).cookie.includes('omitted='));
  r = await fetch(other + '/echo?cors=origin&set=cross');
  check('same-origin mode sends no cross-origin cookies', (await r.json()).cookie === '');
  check('same-origin mode ignores cross-origin Set-Cookie', !(await (await fetch('/echo')).json()).cookie.includes('cross='));
  await blocked('include requires Allow-Credentials', other + '/echo?cors=origin', { credentials: 'include' });
  await blocked('include rejects wildcard origin', other + '/echo?cors=*&credentials=1', { credentials: 'include' });
  r = await fetch(other + '/echo?cors=origin&credentials=1', { credentials: 'include' });
  check('explicit credential permission works', (await r.json()).cookie.includes('existing=yes'));
  r = await fetch('/echo?set=secret');
  check('fetch hides Set-Cookie', r.headers.get('set-cookie') === null);
  const xhr = new XMLHttpRequest();
  xhr.open('GET', '/echo?set=xhrsecret', false); xhr.send();
  check('XHR hides Set-Cookie', xhr.getResponseHeader('set-cookie') === null);
  r = await fetch(other + '/echo?cors=origin');
  check('CORS hides unexposed response headers', r.headers.get('x-private') === null);
  r = await fetch(other + '/echo?cors=origin&expose=x-private');
  check('CORS exposes named response headers', r.headers.get('x-private') === 'private');
  await blocked('same-origin redirect cannot bypass CORS', redirect(other + '/echo'));
  r = await fetch(redirect(other + '/echo?cors=origin'));
  check('redirect sends Origin and omits same-origin cookies', (await r.json()).cookie === '');
  r = await fetch(redirect('/echo'), { headers: { Authorization: 'Bearer test' } });
  check('same-origin redirect keeps Authorization', (await r.json()).authorization === 'Bearer test');
  r = await fetch(redirect(other + '/echo?cors=origin'), { headers: { Authorization: 'Bearer test' } });
  check('cross-origin redirect removes Authorization', (await r.json()).authorization === '');
  const back = other + '/redirect?cors=origin&to=' + encodeURIComponent(location.origin + '/echo?cors=origin');
  r = await fetch(redirect(back), { headers: { Authorization: 'Bearer test' } });
  const returned = await r.json();
  check('returning to original origin does not restore credentials', returned.authorization === '' && returned.cookie === '');
  check('cross-origin redirect chain has opaque Origin', returned.origin === 'null');
  await blocked('preflight checks redirect destination', redirect(other + '/echo?cors=origin&id=denied-redirect'),
                { method: 'PUT', headers: { 'X-Test': 'yes' }, body: 'data' });
  await blocked('credentialed preflight needs permission', other + '/echo?cors=origin&id=denied-credentials',
                { method: 'PUT', credentials: 'include', body: 'data' });
  await blocked('wildcard does not allow Authorization', other + '/echo?cors=origin&headers=*&id=denied-auth',
                { headers: { Authorization: 'Bearer test' } });
  r = await fetch(other + '/echo?cors=origin&credentials=1&headers=x-test',
                  { method: 'PUT', credentials: 'include', headers: { 'X-Test': 'yes' }, body: 'data' });
  check('credentialed preflight succeeds with explicit permission', (await r.json()).body === 'data');
  r = await fetch(redirect('/echo', 302), { method: 'PUT', body: 'payload' });
  const put = await r.json();
  check('302 preserves PUT and its body', put.method === 'PUT' && put.body === 'payload');
  r = await fetch(redirect('/echo', 303), { method: 'HEAD' });
  check('303 preserves HEAD', r.headers.get('x-method') === 'HEAD');
  r = await fetch(redirect('/echo', 302), { method: 'POST', body: 'payload', headers: { 'Content-Language': 'en' } });
  const post = await r.json();
  check('POST to GET redirect removes body headers', post.method === 'GET' && post.body === '' && post.contentType === '' && post.contentLanguage === '');
  await blocked('truncated response is a network error', '/truncated');
  check('compressed responses use their decoded length', await (await fetch('/gzip')).text() === 'decoded response');
  for (const method of ['CONNECT', 'TRACE', 'TRACK'])
    await blocked('forbidden method ' + method, '/echo?id=denied-method', { method });
})().catch(e => { failed++; console.log('FAIL unexpected error ' + e); }).finally(() => {
  console.log('SUMMARY ' + passed + ' passed, ' + failed + ' failed');
});
</script>"""


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def handle_request(self):
        url = urlsplit(self.path)
        query = parse_qs(url.query)
        get = lambda name, default='': query.get(name, [default])[0]
        body = self.rfile.read(int(self.headers.get('Content-Length', '0'))).decode('utf-8')
        self.server.requests.append((self.command, get('id'), self.headers.get('Cookie', '')))
        headers = []
        cors = get('cors')
        if cors:
            headers.append(('Access-Control-Allow-Origin', self.headers.get('Origin', '') if cors == 'origin' else cors))
        if get('credentials'):
            headers.append(('Access-Control-Allow-Credentials', 'true'))
        if get('expose'):
            headers.append(('Access-Control-Expose-Headers', get('expose')))
        status = 200
        content_type = 'application/json'
        if url.path == '/page':
            data = PAGE.replace('OTHER_ORIGIN', json.dumps(self.server.other)).encode()
            content_type = 'text/html'
        elif url.path == '/truncated':
            self.send_response(200)
            self.send_header('Content-Length', '100')
            self.end_headers()
            self.wfile.write(b'short')
            self.close_connection = True
            return
        elif url.path == '/gzip':
            data = gzip.compress(b'decoded response')
            headers.append(('Content-Encoding', 'gzip'))
        elif self.command == 'OPTIONS':
            status, data = 204, b''
            headers += [('Access-Control-Allow-Methods', 'GET, POST, HEAD, PUT'),
                        ('Access-Control-Allow-Headers', get('headers'))]
        elif url.path == '/redirect':
            status, data = int(get('status', '302')), b''
            headers.append(('Location', get('to')))
        else:
            data = json.dumps({'method': self.command, 'body': body,
                               'cookie': self.headers.get('Cookie', ''),
                               'authorization': self.headers.get('Authorization', ''),
                               'origin': self.headers.get('Origin', ''),
                               'contentType': self.headers.get('Content-Type', ''),
                               'contentLanguage': self.headers.get('Content-Language', '')}).encode()
            headers += [('X-Private', 'private'), ('X-Method', self.command)]
            if get('set'):
                headers.append(('Set-Cookie', get('set') + '=hidden; HttpOnly; Path=/'))
        self.send_response(status)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(data)))
        for name, value in headers:
            self.send_header(name, value)
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(data)

    do_GET = do_POST = do_HEAD = do_PUT = do_OPTIONS = handle_request


def main():
    root = Path(__file__).resolve().parent.parent
    exe = os.environ.get('TB_EXE', str(root / 'build/Release/tinybrowser.exe'))
    servers = [ThreadingHTTPServer(('127.0.0.1', 0), Handler) for _ in range(2)]
    try:
        for server, other in zip(servers, reversed(servers)):
            server.other = 'http://127.0.0.1:' + str(other.server_port)
            server.requests = []
            threading.Thread(target=server.serve_forever, daemon=True).start()
        with tempfile.TemporaryDirectory() as temp:
            shot = Path(temp) / 'network.png'
            result = subprocess.run([exe, '--screenshot', 'http://127.0.0.1:' + str(servers[0].server_port) + '/page',
                                     str(shot), '--do', 'wait:5000'], timeout=60)
            log = Path(str(shot) + '.txt').read_text(encoding='utf-8', errors='replace')
            for line in log.splitlines():
                if any(word in line for word in ('PASS ', 'FAIL ', 'SUMMARY ')):
                    print(line)
            ok = result.returncode == 0 and 'SUMMARY ' in log and 'FAIL ' not in log and '0 failed' in log
            if 'SUMMARY ' not in log:
                print('Missing summary, browser exit:', result.returncode)
                print(log)
        for server in servers:
            forbidden = [r for r in server.requests if r[1].startswith('denied-') and r[0] != 'OPTIONS']
            credentialed_preflight = [r for r in server.requests if r[0] == 'OPTIONS' and r[2]]
            if forbidden or credentialed_preflight:
                print('FAIL requests reached the server without permission:', forbidden, credentialed_preflight)
                ok = False
        return 0 if ok else 1
    finally:
        for server in servers:
            server.shutdown()
            server.server_close()


if __name__ == '__main__':
    raise SystemExit(main())
