// Engine self-tests: `tinybrowser.exe --selftest [out.txt]`. Exit code 0 when all pass.
#include <windows.h>

#include <cstdio>
#include <string>

#include "css.h"
#include "deflate.h"
#include "layout.h"
#include "net.h"
#include "html.h"
#include "storage.h"
#include "url.h"

namespace tb {

namespace {
struct T {
    int pass = 0, fail = 0;
    std::string log;
    void check(bool ok, const std::string& what) {
        (ok ? pass : fail)++;
        log += (ok ? "PASS  " : "FAIL  ") + what + "\n";
    }
};

Node* find(Node* n, const std::string& tag, int nth = 0) {
    std::vector<Node*> st{n};
    while (!st.empty()) {
        Node* x = st.back();
        st.pop_back();
        if (x->is(tag) && nth-- == 0) return x;
        for (auto it = x->kids.rbegin(); it != x->kids.rend(); ++it) st.push_back(it->get());
    }
    return nullptr;
}
}  // namespace

int run_selftest(const std::wstring& outPath) {
    T t;
    // URL resolution (RFC 3986 examples).
    const char* base = "http://a/b/c/d;p?q";
    const char* cases[][2] = {{"g", "http://a/b/c/g"},       {"./g", "http://a/b/c/g"},   {"g/", "http://a/b/c/g/"},
                              {"/g", "http://a/g"},          {"//g", "http://g/"},        {"?y", "http://a/b/c/d;p?y"},
                              {"g?y", "http://a/b/c/g?y"},   {"#s", "http://a/b/c/d;p?q#s"}, {"../g", "http://a/b/g"},
                              {"../../g", "http://a/g"},     {"../../../g", "http://a/g"}, {".", "http://a/b/c/"},
                              {"https://x.org:443/a", "https://x.org/a"}};
    for (auto& c : cases) {
        std::string got = resolve_url(base, c[0]);
        t.check(got == c[1], std::string("resolve ") + c[0] + " -> " + got);
    }
    for (const char* segment : {"..", ".%2e", "%2E.", "%2e%2E"})
        t.check(resolve_url(base, std::string(segment) + "/g") == "http://a/b/g", std::string("double-dot segment ") + segment);
    t.check(resolve_url(base, "%2E/g") == "http://a/b/c/g", "case-insensitive encoded single dot");
    for (const char* url : {"http://a:65536/", "https://a:99999999999999999999/", "x://a:65536/"})
        t.check(!Url::parse(url).valid, std::string("reject port outside 16-bit range: ") + url);
    t.check(Url::parse("http://a:00080/").origin() == "http://a", "normalize default port before origin comparison");
    t.check(Url::parse("https://a:008080/").port == "8080" && Url::parse("http://a:65535/").valid, "normalize non-default port");
    t.check(Url::parse("ws://a:80/").port.empty() && Url::parse("wss://a:443/").port.empty() &&
            Url::parse("ftp://a:21/").port.empty(), "default ports of all network schemes");
    t.check(form_encode("a b*~+") == "a+b*%7E%2B", "form URL encoding preserves star and escapes tilde");
    t.check(resolve_url("app://host", "child") == "app://host/child", "relative URL against an empty authority path");
    t.check(!Url::parse(resolve_url(base, "https://host:65536/path")).valid, "invalid absolute URL stays invalid");
    t.check(!Url::parse(resolve_url(base, "//host:65536/path")).valid, "invalid authority reference stays invalid");
    t.check(fetch("data:text/plain,hello%23world#fragment").body == "hello#world", "data URL excludes fragment from payload");
    t.check(fetch("data:text/plain;base64,QQ==#AAAA").body == "A", "base64 data URL excludes fragment from payload");

    // Compression wrappers must validate header fields as well as payload checksums.
    {
        std::vector<uint8_t> out;
        auto unpack = [&](const std::vector<uint8_t>& bytes, int format) {
            return inflate_data(bytes.data(), bytes.size(), format, out);
        };
        const uint8_t text[] = {'h', 'e', 'l', 'l', 'o'};
        for (int format : {kDeflateRaw, kDeflate, kGzip}) {
            auto packed = deflate_data(text, sizeof text, format);
            t.check(unpack(packed, format) && out == std::vector<uint8_t>(text, text + sizeof text), "compression round trip " + std::to_string(format));
            packed.pop_back();
            t.check(!unpack(packed, format), "reject truncated compressed stream " + std::to_string(format));
        }
        auto zlib = deflate_data(text, sizeof text, kDeflate);
        zlib[0] = 0x88;  // CINFO=8 advertises a window larger than DEFLATE permits.
        zlib[1] = (uint8_t)((31 - ((unsigned)zlib[0] << 8) % 31) % 31);
        t.check(!unpack(zlib, kDeflate), "reject invalid zlib window size");
        auto gzip = deflate_data(text, sizeof text, kGzip);
        for (uint8_t flag : {0x20, 0x40, 0x80}) {
            gzip[3] = flag;
            t.check(!unpack(gzip, kGzip), "reject reserved gzip flag " + std::to_string(flag));
        }
        gzip[3] = 2;
        gzip.insert(gzip.begin() + 10, {0, 0});
        t.check(!unpack(gzip, kGzip), "reject incorrect gzip header CRC");
        // CRC32 of 1f8b08020000000000ff, truncated to its low 16 bits.
        gzip[10] = 0x90;
        gzip[11] = 0xc9;
        t.check(unpack(gzip, kGzip), "accept valid gzip header CRC");
        const char* malformed[] = {
            // Incomplete code lengths, reserved HLIT, incomplete literal tree, incomplete distance tree.
            "05e0010800000000200000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000028",
            "fde00104000000001000000000000000000000000000000000000000000000000000000000000000000400000000",
            "05e001040000004000000000000000000000000000000000000000000000000000000000000000000004",
            "05e1010400000080200000000000000000000000000000000000000000000000000000000000000000f400"
        };
        auto unhex = [](const char* hex) {
            std::vector<uint8_t> bytes;
            for (size_t i = 0; hex[i]; i += 2) bytes.push_back((uint8_t)std::stoi(std::string(hex + i, 2), nullptr, 16));
            return bytes;
        };
        for (const char* hex : malformed)
            t.check(!unpack(unhex(hex), kDeflateRaw), "reject invalid dynamic Huffman tree " + std::string(hex, 8));
        t.check(unpack(unhex("05e001040000000010000000000000000000000000000000000000000000000000000000000000000004"), kDeflateRaw) && out.empty(),
                "accept single end-of-block code with no distances");
    }

    // Script-supplied tabindex cannot make disabled or hidden controls focusable.
    {
        auto d = parse_html("<input disabled tabindex=0><input type=hidden tabindex=0>"
                            "<fieldset disabled><button tabindex=0>x</button></fieldset><input tabindex=0>", "about:test");
        StyleEngine se;
        se.compute(*d, 800, 600);
        t.check(!focusable(find(d->root.get(), "input", 0)), "disabled input with tabindex is not focusable");
        t.check(!focusable(find(d->root.get(), "input", 1)), "hidden input with tabindex is not focusable");
        t.check(!focusable(find(d->root.get(), "button")), "disabled fieldset control with tabindex is not focusable");
        t.check(focusable(find(d->root.get(), "input", 2)), "enabled input with tabindex remains focusable");
        auto n = parse_html("<input type=number value=1e999><input type=range min=1e999 max=1e999>"
                            "<input type=range min=-1e308 max=1e308>", "about:test");
        Node* number = find(n->root.get(), "input");
        t.check(control_value(number).empty() && std::isnan(input_number(number, "1e999")), "non-finite input numbers are invalid");
        t.check(control_value(find(n->root.get(), "input", 1)) == L"50", "invalid range bounds use defaults");
        t.check(control_value(find(n->root.get(), "input", 2)) == L"0", "range midpoint does not overflow for finite bounds");
    }

    // HTML tree construction.
    {
        auto d = parse_html("<p>a<p>b<ul><li>1<li>2</ul><table><tr><td>x<td>y</table>", "about:test");
        Node* body = d->body;
        t.check(body && body->kids.size() == 4, "implied </p>, body has p,p,ul,table (" + std::to_string(body ? body->kids.size() : 0) + ")");
        Node* ul = find(d->root.get(), "ul");
        t.check(ul && ul->kids.size() == 2, "implied </li>");
        Node* tr = find(d->root.get(), "tr");
        t.check(tr && tr->kids.size() == 2, "implied </td>");
        t.check(d->head != nullptr && d->html != nullptr, "implied html/head/body");
    }
    {
        auto d = parse_html("<title>T &amp; &lt;x&gt; &#x41;&eacute;&copy2024</title><script>if(a<b){}</script>", "about:test");
        t.check(d->title == "T & <x> A\xC3\xA9\xC2\xA9" "2024", "entities + rcdata title: " + d->title);
        Node* s = find(d->root.get(), "script");
        t.check(s && !s->kids.empty() && s->kids[0]->text == "if(a<b){}", "script is raw text");
    }
    {
        auto d = parse_html("<div id=a class='x  y' data-v=\"1\">t</div><img src=a.png><br/>", "about:test");
        Node* div = find(d->root.get(), "div");
        t.check(div && div->id == "a" && div->classes.size() == 2, "id + class parsing");
        Node* img = find(d->root.get(), "img");
        t.check(img && img->kids.empty() && img->parent == d->body, "void element");
    }

    // CSS parsing + cascade.
    {
        auto d = parse_html(
            "<style>p{color:red} #x{color:#00f} .c{color:green!important} div>p{margin:1em 2px} "
            ":root{--k:5px} span{padding:var(--k)} @media (max-width:100px){p{color:yellow}} li:nth-child(2n){font-weight:bold}</style>"
            "<div><p id=x>t</p><p class=c id=x2 style='color:black'>u</p><span>s</span></div><ul><li>a<li>b</ul>",
            "about:test");
        Sheet sh = parse_sheet(text_content(find(d->root.get(), "style")));
        StyleEngine se;
        se.add(&sh, false);
        se.compute(*d, 800, 600);
        Node* p1 = find(d->root.get(), "p", 0);
        Node* p2 = find(d->root.get(), "p", 1);
        Node* sp = find(d->root.get(), "span");
        Node* li2 = find(d->root.get(), "li", 1);
        auto approx = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
        t.check(p1 && p1->style && approx(p1->style->color.b, 1) && approx(p1->style->color.r, 0), "id beats type selector");
        t.check(p2 && p2->style && approx(p2->style->color.g, 128 / 255.f), "!important beats inline style");
        t.check(p1 && approx(p1->style->margin[0].v, 16) && approx(p1->style->margin[1].v, 2), "child combinator + em units");
        t.check(sp && sp->style && approx(sp->style->padding[0].v, 5), "custom property var()");
        t.check(li2 && li2->style && li2->style->weight == 700, ":nth-child(2n)");
        Color c;
        t.check(parse_color("rgb(10 20 30 / 50%)", c) && approx(c.a, 0.5f) && approx(c.r, 10 / 255.f), "modern rgb() syntax");
        t.check(parse_color("hsl(120, 100%, 50%)", c) && approx(c.g, 1) && approx(c.r, 0), "hsl()");
    }

    // Cookies must not let an insecure response replace or shadow a secure session.
    {
        auto& jar = CookieJar::get();
        Url secure = Url::parse("https://example.com/login"), plain = Url::parse("http://example.com/login");
        jar.clear();
        jar.store(secure, "session=trusted; Secure; Path=/login");
        jar.store(plain, "session=attacker; Path=/login");
        t.check(jar.header(secure, false, false) == "session=trusted", "HTTP cannot replace a Secure cookie");
        jar.store(plain, "session=deleted; Path=/login; Max-Age=0");
        t.check(jar.header(secure, false, false) == "session=trusted", "HTTP cannot delete a Secure cookie");
        jar.store(Url::parse("http://sub.example.com/login/en"), "session=shadow; Path=/login/en");
        t.check(jar.count() == 1, "HTTP subdomain cannot shadow a Secure cookie with a narrower path");
        jar.store(plain, "session=other; Path=/");
        t.check(jar.count() == 2, "a wider path does not shadow a Secure cookie");
        jar.clear();
        jar.store(plain, "none=bad; SameSite=None");
        t.check(jar.count() == 0, "SameSite=None requires Secure");
        jar.clear();
        jar.store(secure, "secret=server; HttpOnly; Path=/");
        jar.store(secure, "secret=script; Path=/", true);
        t.check(jar.header(secure, false, false) == "secret=server" && jar.header(secure, false, false, true).empty(),
                "scripts cannot read or overwrite HttpOnly cookies");
        jar.clear();
        jar.store(secure, "age=kept; Max-Age=9223372036854775807");
        t.check(jar.header(secure, false, false) == "age=kept", "large Max-Age does not overflow into expiry");
        jar.clear();
        jar.store(secure, "age=kept; Max-Age=nonsense");
        t.check(jar.header(secure, false, false) == "age=kept", "invalid Max-Age is ignored");
        jar.clear();
        jar.store(secure, "age=gone; Expires=Thu, 01 Jan 1970 00:00:01 GMT; Max-Age=10x");
        t.check(jar.count() == 0, "invalid Max-Age does not override Expires");
        jar.clear();
    }

    // File reads fail instead of silently returning a prefix; malformed vaults expose no partial entries.
    {
        wchar_t tmp[MAX_PATH], name[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        bool made = GetTempFileNameW(tmp, L"tba", 0, name) != 0;
        t.check(made, "create isolated storage fixture");
        if (made) {
            std::wstring path(name);
            std::string bytes = "old";
            t.check(read_file(path, bytes) && bytes.empty(), "read empty file");
            HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            t.check(h != INVALID_HANDLE_VALUE, "open oversized file fixture");
            if (h != INVALID_HANDLE_VALUE) {
                PasswordVault locked(path);
                t.check(!locked.load() && locked.all().empty(), "unreadable vault is an error, not a missing vault");
                LARGE_INTEGER size;
                size.QuadPart = (64ll << 20) + 1;
                bool sized = SetFilePointerEx(h, size, nullptr, FILE_BEGIN) && SetEndOfFile(h);
                CloseHandle(h);
                t.check(sized, "set oversized file fixture length");
                if (sized) t.check(!read_file(path, bytes) && bytes.empty(), "oversized file read fails without partial data");
            }
            // A valid encrypted envelope containing one complete entry and a truncated second one.
            std::string plain("TBV1", 4), blob;
            auto put32 = [&](uint32_t n) { plain.append((const char*)&n, sizeof n); };
            auto putString = [&](const std::string& s) { put32((uint32_t)s.size()); plain += s; };
            put32(2);
            putString("https://example.com"); putString("test-user"); putString("test-password");
            bool written = dpapi_protect(plain, blob, "TinyBrowser.vault.v1") && write_file_atomic(path, blob.data(), blob.size());
            t.check(written, "write truncated vault fixture");
            PasswordVault vault(path);
            if (written) t.check(!vault.load() && vault.all().empty(), "failed vault load discards partial credentials");
            plain[4] = 1;
            plain += 'x';
            written = dpapi_protect(plain, blob, "TinyBrowser.vault.v1") && write_file_atomic(path, blob.data(), blob.size());
            t.check(written, "write vault with trailing data");
            if (written) t.check(!vault.load() && vault.all().empty(), "vault rejects trailing data");
            secure_wipe(plain);
            DeleteFileW(path.c_str());
        }
    }

    // DPAPI password vault round trip.
    {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::wstring path = std::wstring(tmp) + L"tinybrowser_selftest_vault.dat";
        DeleteFileW(path.c_str());
        {
            PasswordVault v(path);
            v.load();
            v.put("https://example.com", "alice", "s3cret-P4ss!");
            v.put("https://example.org", "bob", "hunter2");
            t.check(v.save(), "vault save");
        }
        std::string raw;
        if (FILE* f = _wfopen(path.c_str(), L"rb")) {
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) raw.append(buf, n);
            fclose(f);
        }
        t.check(!raw.empty() && raw.find("s3cret") == std::string::npos && raw.find("alice") == std::string::npos,
                "vault file is encrypted (no plaintext)");
        PasswordVault v2(path);
        t.check(v2.load(), "vault load");
        auto c = v2.find("https://example.com", "alice");
        t.check(c && c->pass == "s3cret-P4ss!" && v2.all().size() == 2, "vault round trip");
        DeleteFileW(path.c_str());
    }

    // An animated GIF (tests/pages/media/anim.gif): three frames of 200 ms looping without end, the last two drawn as
    // a 20x20 square over what the frame before left (disposal 1)
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const char* hex =
            "4749463839613c002800810000dc000000000000000000000021ff0b4e45545343415045322e30030100000021f90404140000002c000000"
            "003c0028000008500001081c48b0a0c18308132a5cc8b0a1c38710234a9c48b1a2c58b18336adcc8b1a3c78f20438a1c49b2a4c9932853aa"
            "5cc9b2a5cb973063ca9c49b3a6cd9b3873eadcc9b3a7cf9f40830a1d4ad466400021f90405140002002c14000a00140014008100a000dc00"
            "0000000000000008220001081c48b0a0c18308132a5cc8b0a1c38710234a9c48b1a2c58b18336adc6831200021f90405140002002c14000a"
            "001400140081dc00000000dc00000000000008220003081c48b0a0c18308132a5cc8b0a1c38710234a9c48b1a2c58b18336adc683120003b";
        std::string bytes;
        for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) bytes += (char)std::stoi(std::string(hex + i, 2), nullptr, 16);
        ImageRes im;
        bool ok = decode_image(bytes, im);
        auto px = [&](size_t frame, int x, int y) {  // B, G, R of a pixel
            const uint8_t* p = &im.frames[frame][((size_t)y * im.w + x) * 4];
            return std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]);
        };
        t.check(ok && im.frames.size() == 3 && im.w == 60 && im.h == 40 && im.loops == 0 && im.delays == std::vector<int>{200, 200, 200},
                "animated GIF: frames, size, delays, loops");
        t.check(ok && im.frames.size() == 3 && px(1, 30, 20) == "0,160,0" && px(1, 2, 2) == "0,0,220" && px(2, 30, 20) == "220,0,0" &&
                    px(2, 55, 35) == "0,0,220",
                "animated GIF: each frame over the one before");
        im.shownSince = 0;
        double in1 = 0, in2 = 0;
        int f1 = image_frame_at(im, 250, &in1), f2 = image_frame_at(im, 650, &in2);
        t.check(f1 == 1 && in1 == 150 && f2 == 0 && in2 == 150, "animated GIF: the frame shown over time, looping");
        size_t descriptor = bytes.find(std::string("\x2c\x14\x00\x0a\x00", 5));
        t.check(descriptor != std::string::npos, "animated GIF: malformed-frame fixture found");
        if (descriptor != std::string::npos) {
            for (int field : {1, 3, 5, 7}) {  // left, top, width, height of the second frame
                std::string malformed = bytes;
                malformed[descriptor - 5] = '\x09';  // disposal 2: restore the frame rectangle to background
                malformed[descriptor + field] = '\xff';
                malformed[descriptor + field + 1] = '\xff';
                ImageRes bounded;
                bool decoded = decode_image(malformed, bounded);
                t.check(decoded && bounded.w == 60 && bounded.h == 40 && bounded.frames.empty() && bounded.px.size() == 60 * 40 * 4,
                        "animated GIF: invalid frame field " + std::to_string(field) + " falls back to the first frame");
            }
        }
    }

    t.log += "\n" + std::to_string(t.pass) + " passed, " + std::to_string(t.fail) + " failed\n";
    if (FILE* f = _wfopen(outPath.c_str(), L"w")) {
        fputs(t.log.c_str(), f);
        fclose(f);
    }
    return t.fail == 0 ? 0 : 1;
}

}  // namespace tb
