// Networking: WinHTTP transport, browser-owned redirects and cookie jar, image decoding, page loading.
#include <windows.h>
#include <wincodec.h>
#include <winhttp.h>
#include <wrl/client.h>

#include <atomic>
#include <charconv>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>

#include "css.h"
#include "html.h"
#include "net.h"
#include "storage.h"
#include "url.h"

using Microsoft::WRL::ComPtr;

namespace tb {

static constexpr auto npos = std::string_view::npos;

// ============================================================================ sites and cookies

std::string site_of(const std::string& host) {
    if (host.empty() || host[0] == '[') return host;
    bool ip = true;
    for (char c : host)
        if (!isdigit_(c) && c != '.') ip = false;
    if (ip) return host;
    std::vector<std::string_view> labels;
    size_t i = 0;
    std::string_view h = host;
    while (i <= h.size()) {
        size_t j = h.find('.', i);
        if (j == npos) j = h.size();
        labels.push_back(h.substr(i, j - i));
        i = j + 1;
    }
    size_t n = labels.size();
    if (n <= 2) return host;
    static const char* second[] = {"co", "com", "org", "net", "gov", "ac", "edu", "ne", "or", "go", "gob", "nom", "mil"};
    bool two = false;
    if (labels[n - 1].size() == 2)
        for (auto s : second)
            if (labels[n - 2] == s) two = true;
    size_t take = two ? 3 : 2;
    if (n < take) return host;
    std::string r;
    for (size_t k = n - take; k < n; ++k) {
        if (!r.empty()) r += '.';
        r += labels[k];
    }
    return r;
}

namespace {

struct Cookie {
    std::string name, value, domain, path;
    int64_t expires = 0;  // unix seconds; 0 = session cookie
    bool secure = false, httpOnly = false, hostOnly = true;
    uint8_t sameSite = 1;  // 0 None, 1 Lax, 2 Strict
    int64_t created = 0;
};

std::mutex g_cmu;
std::vector<Cookie> g_cookies;
std::wstring g_cpath;
bool g_cdirty = false;
const char* kCookieTag = "TinyBrowser.cookies.v1";

bool is_public_suffix(const std::string& d) {
    if (d.find('.') == std::string::npos) return d != "localhost";
    return site_of("x." + d) != d;
}

int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097LL + (int64_t)doe - 719468;
}

int64_t parse_cookie_date(std::string_view s) {
    int day = -1, mon = -1, year = -1, hh = -1, mm = 0, ss = 0;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && !isalnum_(s[i])) ++i;
        size_t j = i;
        while (j < s.size() && (isalnum_(s[j]) || s[j] == ':')) ++j;
        std::string t(s.substr(i, j - i));
        i = j;
        if (t.empty()) continue;
        if (t.find(':') != std::string::npos) {
            sscanf(t.c_str(), "%d:%d:%d", &hh, &mm, &ss);
        } else if (isdigit_(t[0])) {
            int v = atoi(t.c_str());
            if (t.size() <= 2 && day < 0) day = v;
            else if (year < 0) {
                year = v;
                if (t.size() <= 2) year += v < 70 ? 2000 : 1900;
            }
        } else if (t.size() >= 3 && mon < 0) {
            static const char* months = "janfebmaraprmayjunjulaugsepoctnovdec";
            std::string m3 = lower(t.substr(0, 3));
            const char* p = strstr(months, m3.c_str());
            if (p && (p - months) % 3 == 0) mon = (int)(p - months) / 3 + 1;
        }
    }
    if (day < 1 || mon < 1 || year < 1601 || hh < 0) return -1;
    return days_from_civil(year, (unsigned)mon, (unsigned)day) * 86400 + hh * 3600 + mm * 60 + ss;
}

bool has_ctl(std::string_view s) {
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7F) return true;
    return false;
}

bool domain_match(const std::string& host, const std::string& domain) {
    return host == domain ||
           (host.size() > domain.size() && host.compare(host.size() - domain.size(), domain.size(), domain) == 0 &&
            host[host.size() - domain.size() - 1] == '.');
}

bool domain_match(const Cookie& c, const std::string& host) {
    return c.hostOnly ? host == c.domain : domain_match(host, c.domain);
}

bool path_match(const Cookie& c, const std::string& p) {
    if (c.path == "/" || p == c.path) return true;
    if (p.size() > c.path.size() && p.compare(0, c.path.size(), c.path) == 0) return c.path.back() == '/' || p[c.path.size()] == '/';
    return false;
}

}  // namespace

CookieJar& CookieJar::get() {
    static CookieJar j;
    return j;
}

void CookieJar::store(const Url& u, std::string_view h, bool fromScript) {
    if (h.size() > 4096 || has_ctl(h)) return;
    Cookie c;
    int64_t now = (int64_t)time(nullptr);
    c.created = now;
    bool hasMaxAge = false, first = true;
    size_t i = 0;
    while (i <= h.size()) {
        size_t j = h.find(';', i);
        if (j == npos) j = h.size();
        std::string_view part = trim(h.substr(i, j - i));
        i = j + 1;
        size_t eq = part.find('=');
        std::string_view k = trim(part.substr(0, eq)), v = eq == npos ? std::string_view{} : trim(part.substr(eq + 1));
        if (first) {
            first = false;
            if (eq == npos || k.empty()) return;
            c.name = std::string(k);
            c.value = std::string(v);
            continue;
        }
        std::string key = lower(k);
        if (key == "domain") {
            std::string d = lower(v);
            if (!d.empty() && d[0] == '.') d.erase(0, 1);
            if (!d.empty()) {
                c.domain = d;
                c.hostOnly = false;
            }
        } else if (key == "path") {
            if (!v.empty() && v[0] == '/') c.path = std::string(v);
        } else if (key == "expires") {
            if (!hasMaxAge) {
                int64_t t = parse_cookie_date(v);
                if (t >= 0) c.expires = std::max<int64_t>(t, 1);
            }
        } else if (key == "max-age") {
            // Invalid attributes are ignored; saturate before adding to the clock (RFC 6265bis 5.6.2).
            std::string_view digits = v;
            bool negative = !digits.empty() && digits.front() == '-';
            if (negative) digits.remove_prefix(1);
            if (digits.empty() || !std::all_of(digits.begin(), digits.end(), isdigit_)) continue;
            constexpr int64_t limit = 400LL * 24 * 60 * 60;
            int64_t seconds = 0;
            for (char digit : digits) seconds = std::min(limit, seconds * 10 + digit - '0');
            hasMaxAge = true;
            c.expires = negative || seconds == 0 ? 1 : now + seconds;
        } else if (key == "secure") {
            c.secure = true;
        } else if (key == "httponly") {
            c.httpOnly = true;
        } else if (key == "samesite") {
            std::string sv = lower(v);
            c.sameSite = sv == "none" ? 0 : sv == "strict" ? 2 : 1;
        }
    }
    if (c.domain.empty()) {
        c.domain = u.host;
    } else {
        Cookie probe = c;
        if (!domain_match(probe, u.host)) return;
        if (is_public_suffix(c.domain)) {
            if (u.host != c.domain) return;
            c.hostOnly = true;
        }
    }
    if (c.path.empty()) {
        size_t sl = u.path.rfind('/');
        c.path = (sl == std::string::npos || sl == 0) ? "/" : u.path.substr(0, sl);
    }
    if (c.secure && u.scheme != "https") return;
    if (c.name.rfind("__Secure-", 0) == 0 && !c.secure) return;
    if (c.name.rfind("__Host-", 0) == 0 && (!c.secure || !c.hostOnly || c.path != "/")) return;
    if (c.sameSite == 0 && !c.secure) return;
    if (fromScript && c.httpOnly) return;  // scripts can neither create nor replace HttpOnly cookies

    std::lock_guard<std::mutex> lk(g_cmu);
    if (!c.secure && u.scheme != "https")
        for (const auto& o : g_cookies)
            if (o.secure && (!o.expires || o.expires > now) && o.name == c.name &&
                (domain_match(o.domain, c.domain) || domain_match(c.domain, o.domain)) && path_match(o, c.path))
                return;  // an insecure cookie must not overlay a Secure cookie, even on a subdomain or narrower path
    if (fromScript)
        for (auto& o : g_cookies)
            if (o.httpOnly && o.name == c.name && o.domain == c.domain && o.path == c.path) return;
    for (size_t k = 0; k < g_cookies.size();) {
        Cookie& o = g_cookies[k];
        if (o.name == c.name && o.domain == c.domain && o.path == c.path) {
            if (o.expires) g_cdirty = true;
            c.created = o.created;
            g_cookies.erase(g_cookies.begin() + k);
        } else {
            ++k;
        }
    }
    if (c.expires != 0 && c.expires <= now) return;  // deletion
    if (c.expires) g_cdirty = true;
    g_cookies.push_back(std::move(c));
    if (g_cookies.size() > 3000) g_cookies.erase(g_cookies.begin(), g_cookies.begin() + 300);
}

std::string CookieJar::header(const Url& u, bool crossSiteNav, bool crossSitePost, bool forScript) {
    std::lock_guard<std::mutex> lk(g_cmu);
    int64_t now = (int64_t)time(nullptr);
    std::vector<const Cookie*> m;
    for (auto& c : g_cookies) {
        if (c.expires && c.expires <= now) continue;
        if (!domain_match(c, u.host) || !path_match(c, u.path)) continue;
        if (c.secure && u.scheme != "https") continue;
        if (forScript && c.httpOnly) continue;
        if (crossSiteNav && c.sameSite == 2) continue;
        if (crossSitePost && c.sameSite != 0) continue;
        m.push_back(&c);
    }
    std::stable_sort(m.begin(), m.end(), [](const Cookie* a, const Cookie* b) {
        return a->path.size() != b->path.size() ? a->path.size() > b->path.size() : a->created < b->created;
    });
    std::string r;
    for (auto* c : m) {
        if (!r.empty()) r += "; ";
        r += c->name + "=" + c->value;
    }
    return r;
}

void CookieJar::load(const std::wstring& path) {
    std::lock_guard<std::mutex> lk(g_cmu);
    g_cpath = path;
    g_cookies.clear();
    std::string blob, plain;
    if (!read_file(path, blob) || blob.empty() || !dpapi_unprotect(blob, plain, kCookieTag)) return;
    int64_t now = (int64_t)time(nullptr);
    size_t i = 0;
    while (i < plain.size()) {
        size_t e = plain.find('\n', i);
        if (e == std::string::npos) e = plain.size();
        std::string_view line(plain.data() + i, e - i);
        i = e + 1;
        std::vector<std::string> f;
        size_t p = 0;
        while (p <= line.size()) {
            size_t t = line.find('\t', p);
            if (t == npos) t = line.size();
            f.emplace_back(line.substr(p, t - p));
            p = t + 1;
        }
        if (f.size() < 8) continue;
        Cookie c;
        c.name = f[0];
        c.value = f[1];
        c.domain = f[2];
        c.path = f[3];
        c.expires = atoll(f[4].c_str());
        int flags = atoi(f[5].c_str());
        c.secure = flags & 1;
        c.httpOnly = (flags & 2) != 0;
        c.hostOnly = (flags & 4) != 0;
        c.sameSite = (uint8_t)atoi(f[6].c_str());
        c.created = atoll(f[7].c_str());
        if (c.expires > now) g_cookies.push_back(std::move(c));
    }
    secure_wipe(plain);
}

void CookieJar::save() {
    std::lock_guard<std::mutex> lk(g_cmu);
    if (g_cpath.empty() || !g_cdirty) return;
    int64_t now = (int64_t)time(nullptr);
    std::string plain;
    for (auto& c : g_cookies) {
        if (!c.expires || c.expires <= now) continue;
        int flags = (c.secure ? 1 : 0) | (c.httpOnly ? 2 : 0) | (c.hostOnly ? 4 : 0);
        plain += c.name + "\t" + c.value + "\t" + c.domain + "\t" + c.path + "\t" + std::to_string(c.expires) + "\t" +
                 std::to_string(flags) + "\t" + std::to_string(c.sameSite) + "\t" + std::to_string(c.created) + "\n";
    }
    std::string blob;
    if (dpapi_protect(plain, blob, kCookieTag) && write_file_atomic(g_cpath, blob.data(), blob.size())) g_cdirty = false;
    secure_wipe(plain);
}

void CookieJar::clear() {
    std::lock_guard<std::mutex> lk(g_cmu);
    g_cookies.clear();
    g_cdirty = true;
}

size_t CookieJar::count() {
    std::lock_guard<std::mutex> lk(g_cmu);
    return g_cookies.size();
}

// ============================================================================ transport

namespace {

const wchar_t* kUserAgent = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) TinyBrowser/0.3";

HINTERNET session() {
    static HINTERNET s = [] {
        HINTERNET h = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                  WINHTTP_NO_PROXY_BYPASS, 0);
        if (!h)
            h = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (h) {
            DWORD dec = WINHTTP_DECOMPRESSION_FLAG_ALL;
            WinHttpSetOption(h, WINHTTP_OPTION_DECOMPRESSION, &dec, sizeof dec);
            DWORD proto = WINHTTP_PROTOCOL_FLAG_HTTP2;
            WinHttpSetOption(h, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &proto, sizeof proto);
            WinHttpSetTimeouts(h, 10000, 10000, 15000, 30000);
            // Happy Eyeballs (RFC 8305): an IPv4 address is tried soon after an IPv6 one, not once that has failed.
            // (Without it, a server listening on 127.0.0.1 only took 2 seconds to reach as localhost: Windows retries
            // a refused connection to ::1.) Ignored by Windows versions before it.
            BOOL fastFallback = TRUE;
            WinHttpSetOption(h, WINHTTP_OPTION_IPV6_FAST_FALLBACK, &fastFallback, sizeof fastFallback);
        }
        return h;
    }();
    return s;
}

std::string net_error(DWORD e) {
    switch (e) {
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: return "Server not found (DNS lookup failed)";
        case ERROR_WINHTTP_CANNOT_CONNECT: return "Could not connect to the server";
        case ERROR_WINHTTP_TIMEOUT: return "The connection timed out";
        case ERROR_WINHTTP_SECURE_FAILURE: return "Secure connection failed (TLS/certificate error)";
        case ERROR_WINHTTP_CONNECTION_ERROR: return "The connection was reset";
        case ERROR_WINHTTP_INVALID_URL: return "Invalid URL";
        case ERROR_WINHTTP_UNRECOGNIZED_SCHEME: return "Unsupported URL scheme";
    }
    return "Network error " + std::to_string(e);
}

std::string content_type_for(const std::string& path) {
    std::string l = lower(path);
    auto ends = [&](const char* e) {
        size_t n = strlen(e);
        return l.size() >= n && l.compare(l.size() - n, n, e) == 0;
    };
    if (ends(".html") || ends(".htm") || ends(".xhtml")) return "text/html";
    if (ends(".css")) return "text/css";
    if (ends(".js") || ends(".mjs")) return "text/javascript";
    if (ends(".json")) return "application/json";
    if (ends(".png")) return "image/png";
    if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
    if (ends(".gif")) return "image/gif";
    if (ends(".bmp")) return "image/bmp";
    if (ends(".webp")) return "image/webp";
    if (ends(".ico")) return "image/x-icon";
    if (ends(".svg")) return "image/svg+xml";
    if (ends(".mp4") || ends(".m4v")) return "video/mp4";
    if (ends(".webm")) return "video/webm";
    if (ends(".mov")) return "video/quicktime";
    if (ends(".mp3")) return "audio/mpeg";
    if (ends(".m4a")) return "audio/mp4";
    if (ends(".aac")) return "audio/aac";
    if (ends(".wav")) return "audio/wav";
    if (ends(".flac")) return "audio/flac";
    if (ends(".ogg") || ends(".oga") || ends(".opus")) return "audio/ogg";
    if (ends(".txt") || ends(".md") || ends(".log") || ends(".csv") || ends(".ini") || ends(".cpp") || ends(".h") ||
        ends(".c") || ends(".py") || ends(".xml") || ends(".ps1") || ends(".bat") || ends(".cmake"))
        return "text/plain";
    return "application/octet-stream";
}

FetchResult fetch_file(const Url& u, const std::string& raw, bool skipMedia) {
    FetchResult r;
    r.finalUrl = raw;
    std::string p = percent_decode(u.path);
    if (p.size() >= 3 && p[0] == '/' && p[2] == ':') p.erase(0, 1);
    for (auto& ch : p)
        if (ch == '/') ch = '\\';
    if (!u.host.empty()) p = "\\\\" + u.host + p;
    std::wstring wp = widen(p);
    DWORD attrs = GetFileAttributesW(wp.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        std::string html = "<html><head><title>Index of " + escape_html(p) +
                           "</title><style>body{font-family:Segoe UI,sans-serif;margin:24px}a{text-decoration:none}"
                           "li{margin:3px 0}</style></head><body><h1 style=\"font-size:20px\">Index of " +
                           escape_html(p) + "</h1><ul><li><a href=\"../\">..</a></li>";
        WIN32_FIND_DATAW fd;
        std::wstring pat = wp;
        if (!pat.empty() && pat.back() != L'\\') pat += L'\\';
        HANDLE h = FindFirstFileW((pat + L"*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                std::string name = narrow(fd.cFileName);
                if (name == "." || name == "..") continue;
                bool dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                html += "<li><a href=\"" + escape_html(percent_encode_path(name)) + (dir ? "/" : "") + "\">" +
                        escape_html(name) + (dir ? "/" : "") + "</a></li>";
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        html += "</ul></body></html>";
        r.status = 200;
        r.body = html;
        r.contentType = "text/html";
        if (!r.finalUrl.empty() && r.finalUrl.back() != '/') r.finalUrl += '/';
        return r;
    }
    r.contentType = content_type_for(p);
    if (skipMedia && (istarts(r.contentType, "video/") || istarts(r.contentType, "audio/")) && attrs != INVALID_FILE_ATTRIBUTES) {
        r.status = 200;  // (its media element reads it)
        return r;
    }
    if (!read_file(wp, r.body)) {
        r.error = "File not found: " + p;
        return r;
    }
    r.status = 200;
    return r;
}

std::string base64_decode(std::string_view s) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+' || c == '-') return 62;
        if (c == '/' || c == '_') return 63;
        return -1;
    };
    std::string out;
    uint32_t acc = 0;
    int bits = 0;
    for (char c : s) {
        int v = val(c);
        if (v < 0) continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += char((acc >> bits) & 0xFF);
        }
    }
    return out;
}

FetchResult fetch_data(const std::string& url) {
    FetchResult r;
    r.finalUrl = url;
    std::string_view s = std::string_view(url).substr(5);
    s = s.substr(0, s.find('#'));
    size_t comma = s.find(',');
    if (comma == npos) {
        r.error = "Malformed data: URL";
        return r;
    }
    std::string meta(s.substr(0, comma));
    std::string_view payload = s.substr(comma + 1);
    bool b64 = false;
    std::string lm = lower(meta);
    if (lm.size() >= 7 && lm.compare(lm.size() - 7, 7, ";base64") == 0) {
        b64 = true;
        meta = meta.substr(0, meta.size() - 7);
    }
    r.contentType = meta.empty() ? "text/plain" : meta;
    r.body = b64 ? base64_decode(percent_decode(payload)) : percent_decode(payload);
    r.status = 200;
    r.rawHeaders = "HTTP/1.1 200 OK\r\nContent-Type: " + r.contentType + "\r\n";  // (as script sees it: Fetch 4.3, scheme fetch)
    return r;
}

std::wstring query_header(HINTERNET rq, DWORD which) {
    DWORD len = 0;
    WinHttpQueryHeaders(rq, which, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &len, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || len == 0) return {};
    std::wstring buf(len / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(rq, which, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &len, WINHTTP_NO_HEADER_INDEX)) return {};
    buf.resize(len / sizeof(wchar_t));
    return buf;
}

std::string clean_header(std::string_view v) {
    std::string r;
    for (char c : v)
        if (c != '\r' && c != '\n') r += c;
    return r;
}

// Referrer policy: strict-origin-when-cross-origin.
std::string referer_for(const std::string& ref, const Url& target) {
    if (ref.empty()) return {};
    Url r = Url::parse(ref);
    if (!r.valid || (r.scheme != "http" && r.scheme != "https")) return {};
    if (r.scheme == "https" && target.scheme == "http") return {};
    r.username.clear();  // (a referrer never carries credentials: Referrer Policy 8.4)
    r.password.clear();
    bool same = r.scheme == target.scheme && r.hostport() == target.hostport();
    return same ? r.str(false) : r.origin() + "/";
}

struct Hop {
    int status = 0;
    std::string body, contentType, location, error, rawHeaders;
    double headersMs = 0;  // when its headers came (now_ms())
    std::string timingAllowOrigin, protocol, serverTiming;
    uint64_t encodedBytes = 0;
};
bool cors_allowed(const Hop& response, const FetchOpts& o);
std::string script_response_headers(const std::string& raw, bool cors, bool credentials);
std::string header_value(const std::string& raw, std::string_view name);
bool header_list_contains(std::string_view list, std::string_view item);

Hop http_once(const Url& u, const std::string& method, const std::string& body, const FetchOpts& o) {
    Hop r;
    bool https = u.scheme == "https";
    INTERNET_PORT port = u.port.empty() ? (https ? 443 : 80) : (INTERNET_PORT)atoi(u.port.c_str());
    HINTERNET s = session();
    if (!s) {
        r.error = "WinHTTP is unavailable";
        return r;
    }
    HINTERNET c = WinHttpConnect(s, widen(u.host).c_str(), port, 0);
    if (!c) {
        r.error = net_error(GetLastError());
        return r;
    }
    std::string pq = percent_encode_path(u.path + (u.hasQuery ? "?" + u.query : ""));
    HINTERNET rq = WinHttpOpenRequest(c, widen(method).c_str(), widen(pq).c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
    if (!rq) {
        r.error = net_error(GetLastError());
        WinHttpCloseHandle(c);
        return r;
    }
    DWORD dis = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(rq, WINHTTP_OPTION_DISABLE_FEATURE, &dis, sizeof dis);

    bool thirdParty = !o.firstPartySite.empty() && site_of(u.host) != o.firstPartySite;
    bool cookies = !thirdParty && o.credentials != FetchOpts::Credentials::Omit &&
                   (o.credentials == FetchOpts::Credentials::Include || o.corsOrigin == u.origin());
    bool crossNav = o.topLevel && !o.initiatorSite.empty() && site_of(u.host) != o.initiatorSite;
    static const char* const kAccept[] = {"text/html,application/xhtml+xml,application/xml;q=0.9,image/webp,*/*;q=0.8",
                                          "image/webp,image/apng,image/*,*/*;q=0.8", "text/css,*/*;q=0.1", "*/*"};
    bool ownAccept = false;  // a script request that names its own
    for (auto& extra : o.headers) ownAccept = ownAccept || lower(extra.first) == "accept";
    std::string hdrs = "Accept-Language: en-US,en;q=0.9\r\n";
    if (!ownAccept) hdrs += std::string("Accept: ") + kAccept[(int)o.purpose] + "\r\n";
    if (cookies) {
        std::string ck = CookieJar::get().header(u, crossNav, crossNav && method != "GET");
        if (!ck.empty()) hdrs += "Cookie: " + clean_header(ck) + "\r\n";
    }
    std::string ref = referer_for(o.referrer, u);
    if (!ref.empty()) hdrs += "Referer: " + clean_header(ref) + "\r\n";
    if (method != "GET" || o.sendOrigin) {
        Url ro = Url::parse(o.referrer);
        hdrs += "Origin: " + (!o.corsOrigin.empty() ? o.corsOrigin : ro.valid && ro.special ? clean_header(ro.origin()) : std::string("null")) + "\r\n";
    }
    if (!o.contentType.empty()) hdrs += "Content-Type: " + clean_header(o.contentType) + "\r\n";
    for (auto& extra : o.headers) hdrs += clean_header(extra.first) + ": " + clean_header(extra.second) + "\r\n";
    std::wstring wh = widen(hdrs);
    BOOL ok = WinHttpSendRequest(rq, wh.c_str(), (DWORD)wh.size(), body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(),
                                 (DWORD)body.size(), (DWORD)body.size(), 0) &&
              WinHttpReceiveResponse(rq, nullptr);
    if (!ok) {
        r.error = net_error(GetLastError());
    } else {
        DWORD status = 0, len = sizeof status;
        WinHttpQueryHeaders(rq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &len, WINHTTP_NO_HEADER_INDEX);
        r.status = (int)status;
        r.contentType = narrow(query_header(rq, WINHTTP_QUERY_CONTENT_TYPE));
        r.location = narrow(query_header(rq, WINHTTP_QUERY_LOCATION));
        r.headersMs = now_ms();
        std::string raw = narrow(query_header(rq, WINHTTP_QUERY_RAW_HEADERS_CRLF));
        r.timingAllowOrigin = header_value(raw, "timing-allow-origin");
        r.serverTiming = header_value(raw, "server-timing");
        DWORD used = 0, usedLen = sizeof used;
        // (the ALPN id of the protocol: an HTTP/1.x response's version is in its status line)
        r.protocol = WinHttpQueryOption(rq, WINHTTP_OPTION_HTTP_PROTOCOL_USED, &used, &usedLen) && (used & WINHTTP_PROTOCOL_FLAG_HTTP2) ? "h2"
                     : istarts(raw, "HTTP/1.0")                                                                            ? "http/1.0"
                                                                                                                           : "http/1.1";
        if (cookies) {
            for (DWORD idx = 0; idx < 64;) {
                DWORD l2 = 0, i2 = idx;
                WinHttpQueryHeaders(rq, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &l2, &i2);
                if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || l2 == 0) break;
                std::wstring buf(l2 / sizeof(wchar_t), L'\0');
                i2 = idx;
                if (!WinHttpQueryHeaders(rq, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &l2, &i2)) break;
                buf.resize(l2 / sizeof(wchar_t));
                CookieJar::get().store(u, narrow(buf));
                idx = i2 > idx ? i2 : idx + 1;
            }
        }
        if (o.wantHeaders) r.rawHeaders = std::move(raw);
        bool redirect = (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) && !r.location.empty() && o.followRedirects;
        std::string type = lower(r.contentType);
        bool media = istarts(type, "video/") || istarts(type, "audio/");
        // WinHTTP can report EOF without an error on a short Content-Length response. Compare only identity
        // bodies: an encoded response's length describes the compressed bytes, before automatic decompression.
        auto bodyRead = [&](uint64_t read) {
            std::string length = narrow(query_header(rq, WINHTTP_QUERY_CONTENT_LENGTH));
            uint64_t declared = 0;
            auto parsed = std::from_chars(length.data(), length.data() + length.size(), declared);
            bool hasLength = parsed.ec == std::errc() && parsed.ptr == length.data() + length.size();
            bool coded = !query_header(rq, WINHTTP_QUERY_CONTENT_ENCODING).empty();
            if (r.error.empty() && method != "HEAD" && status != 204 && status != 304 && !coded && hasLength && declared != read)
                r.error = "Incomplete response body";
            // (the bytes over the wire: a coded body's length, when it gave one; else what was read)
            r.encodedBytes = coded && hasLength ? declared : read;
        };
        if (!redirect && o.onBody) {
            FetchResult head;
            head.status = (int)status;
            head.contentType = r.contentType;
            head.finalUrl = u.str();
            const std::string& all = o.wantHeaders ? r.rawHeaders : raw;
            head.rawHeaders = o.corsOrigin.empty() ? all : script_response_headers(all, o.sendOrigin, o.credentials == FetchOpts::Credentials::Include);
            head.redirects = o.redirectsSoFar;
            head.crossOrigin = o.crossOriginSoFar;
            if (!(o.sendOrigin && !cors_allowed(r, o)) && o.onBody(head, {})) {
                std::vector<char> buf(1 << 16);
                uint64_t read = 0;
                for (;;) {  // (what has arrived, as soon as it has: a read alone waits for its buffer to fill)
                    DWORD ready = 0, got = 0;
                    if (!WinHttpQueryDataAvailable(rq, &ready) ||
                        (ready && !WinHttpReadData(rq, buf.data(), std::min<DWORD>(ready, (DWORD)buf.size()), &got))) {
                        r.error = net_error(GetLastError());
                        break;
                    }
                    read += got;
                    if (got == 0) {
                        bodyRead(read);
                        break;
                    }
                    if (!o.onBody(head, std::string_view(buf.data(), got))) break;
                }
            }
        } else if (!redirect && !(o.skipMediaBody && media)) {
            std::vector<char> buf(1 << 16);
            for (;;) {
                DWORD got = 0;
                if (!WinHttpReadData(rq, buf.data(), (DWORD)buf.size(), &got)) {
                    r.error = net_error(GetLastError());
                    break;
                }
                if (got == 0) break;
                r.body.append(buf.data(), got);
                if (r.body.size() > 64u * 1024 * 1024) {
                    r.error = "Response body exceeds the size limit";
                    break;
                }
            }
            bodyRead(r.body.size());
        }
    }
    WinHttpCloseHandle(rq);
    WinHttpCloseHandle(c);
    return r;
}

std::string header_value(const std::string& raw, std::string_view name) {
    std::string out;
    for (size_t i = 0; i < raw.size();) {
        size_t e = raw.find("\r\n", i);
        if (e == npos) e = raw.size();
        std::string_view line(raw.data() + i, e - i);
        size_t colon = line.find(':');
        if (colon != npos && ieq(trim(line.substr(0, colon)), name)) {
            if (!out.empty()) out += ", ";
            out += trim(line.substr(colon + 1));
        }
        i = e + 2;
    }
    return out;
}

bool header_list_contains(std::string_view list, std::string_view item) {
    while (!list.empty()) {
        size_t comma = list.find(',');
        if (trim(list.substr(0, comma)) == item) return true;
        if (comma == npos) break;
        list.remove_prefix(comma + 1);
    }
    return false;
}

bool cors_allowed(const Hop& response, const FetchOpts& o) {
    std::string allow = header_value(response.rawHeaders, "access-control-allow-origin");
    bool credentials = o.credentials == FetchOpts::Credentials::Include;
    return (allow == o.corsOrigin || (allow == "*" && !credentials)) &&
           (!credentials || header_value(response.rawHeaders, "access-control-allow-credentials") == "true");
}

// Fetch's CORS-safelisted request headers. Other headers require the server's explicit preflight permission.
bool cors_safelisted(const std::string& name, const std::string& value) {
    if (value.size() > 128) return false;
    if (name == "accept-language" || name == "content-language")
        return std::all_of(value.begin(), value.end(), [](char c) { return isalnum_(c) || std::string_view(" *,-.;=").find(c) != npos; });
    if (name == "accept" || name == "content-type") {
        for (unsigned char c : value)
            if ((c < 32 && c != 9) || c == 127 || std::string_view("\"():<>?@[\\]{}").find(c) != npos) return false;
        if (name == "accept") return true;
        std::string type = lower(trim(std::string_view(value).substr(0, value.find(';'))));
        return type == "text/plain" || type == "application/x-www-form-urlencoded" || type == "multipart/form-data";
    }
    if (name == "range" && value.rfind("bytes=", 0) == 0) {
        std::string_view range(value.data() + 6, value.size() - 6);
        size_t dash = range.find('-');
        return dash != npos && dash != 0 && std::all_of(range.begin(), range.begin() + dash, isdigit_) &&
               std::all_of(range.begin() + dash + 1, range.end(), isdigit_);
    }
    return false;
}

std::string cors_preflight(const Url& u, const FetchOpts& o) {
    bool simpleMethod = o.method == "GET" || o.method == "HEAD" || o.method == "POST";
    std::vector<std::string> unsafe;
    for (const auto& [name, value] : o.headers)
        if (!cors_safelisted(lower(name), value)) unsafe.push_back(lower(name));
    if (!o.contentType.empty() && !cors_safelisted("content-type", o.contentType)) unsafe.push_back("content-type");
    if (simpleMethod && unsafe.empty() && !o.forcePreflight) return {};
    std::sort(unsafe.begin(), unsafe.end());
    unsafe.erase(std::unique(unsafe.begin(), unsafe.end()), unsafe.end());
    FetchOpts pf;
    pf.method = "OPTIONS";
    pf.purpose = FetchOpts::For::Other;
    pf.referrer = o.referrer;
    pf.corsOrigin = o.corsOrigin;
    pf.credentials = FetchOpts::Credentials::Omit;  // preflights never send or receive cookies
    pf.wantHeaders = true;
    pf.headers.push_back({"Access-Control-Request-Method", o.method});
    std::string names;
    for (const auto& name : unsafe) names += (names.empty() ? "" : ",") + name;
    if (!names.empty()) pf.headers.push_back({"Access-Control-Request-Headers", names});
    Hop response = http_once(u, pf.method, "", pf);  // a preflight redirect is not followed
    if (!response.error.empty() || response.status < 200 || response.status >= 300 || !cors_allowed(response, o))
        return "The server did not allow this cross-origin request (CORS preflight)";
    bool wildcard = o.credentials != FetchOpts::Credentials::Include;
    std::string methods = header_value(response.rawHeaders, "access-control-allow-methods");
    if (!simpleMethod && !header_list_contains(methods, o.method) && !(wildcard && header_list_contains(methods, "*")))
        return "The server did not allow this method (CORS preflight)";
    std::string allowed = lower(header_value(response.rawHeaders, "access-control-allow-headers"));
    for (const auto& name : unsafe)
        if (!header_list_contains(allowed, name) && !(wildcard && name != "authorization" && header_list_contains(allowed, "*")))
            return "The server did not allow this header (CORS preflight)";
    return {};
}

std::string script_response_headers(const std::string& raw, bool cors, bool credentials) {
    std::string exposed = lower(header_value(raw, "access-control-expose-headers")), out;
    bool all = !cors || (!credentials && header_list_contains(exposed, "*"));
    for (size_t i = 0; i < raw.size();) {
        size_t e = raw.find("\r\n", i);
        if (e == npos) e = raw.size();
        std::string_view line(raw.data() + i, e - i);
        size_t colon = line.find(':');
        std::string name = colon == npos ? "" : lower(trim(line.substr(0, colon)));
        if (i == 0 || (colon != npos && name != "set-cookie" && name != "set-cookie2" &&
            (all || header_list_contains("cache-control,content-language,content-length,content-type,expires,last-modified,pragma", name) ||
             header_list_contains(exposed, name)))) {
            out += line;
            out += "\r\n";
        }
        i = e + 2;
    }
    return out;
}

}  // namespace

FetchResult fetch(const std::string& url, const FetchOpts& opts) {
    FetchOpts o = opts;  // redirects change the request's method, headers and serialized origin
    double t0 = now_ms();
    FetchResult r;
    r.finalUrl = url;
    if (istarts(url, "data:")) {
        r = fetch_data(url);
        r.startMs = t0;
        r.ms = now_ms() - t0;
        return r;
    }
    r.startMs = t0;
    std::string cur = url;
    if (o.method.empty()) o.method = "GET";
    bool done = false, cors = false;
    for (int hop = 0; hop < 20 && !done; ++hop) {
        Url u = Url::parse(cur);
        if (!u.valid) {
            r.error = "Invalid URL";
            break;
        }
        if (u.scheme == "file") {
            if (hop > 0) {
                r.error = "Blocked redirect to a local file";
                break;
            }
            r = fetch_file(u, cur, o.skipMediaBody);
            r.startMs = t0;
            r.ms = now_ms() - t0;
            return r;
        }
        if (u.scheme != "http" && u.scheme != "https") {
            r.error = "Unsupported URL scheme: " + u.scheme;
            break;
        }
        if (!o.corsOrigin.empty()) {
            if (Url::parse(o.referrer).scheme == "https" && u.scheme == "http") {
                r.error = "Blocked insecure request from a secure page (mixed content)";
                break;
            }
            cors = cors || u.origin() != o.corsOrigin;
            if (cors && o.mode == FetchOpts::Mode::SameOrigin) {
                r.error = "Blocked: a same-origin request reached another origin";
                break;
            }
            o.wantHeaders = true;
            o.sendOrigin = cors && o.mode == FetchOpts::Mode::Cors;  // (a no-cors request is not checked with CORS)
            o.crossOriginSoFar = cors;
            if (o.sendOrigin) {
                r.error = cors_preflight(u, o);
                if (!r.error.empty()) break;
            }
        }
        Hop h = http_once(u, o.method, o.body, o);
        if (!h.error.empty() && o.method == "GET" &&
            (h.error == net_error(ERROR_WINHTTP_CONNECTION_ERROR) || h.error == net_error(ERROR_WINHTTP_SECURE_FAILURE)))
            h = http_once(u, o.method, o.body, o);  // one retry for transient resets
        r.finalUrl = cur;
        if (!h.error.empty()) {
            r.error = h.error;
            break;
        }
        r.timingHops.push_back({u.origin(), h.timingAllowOrigin});
        if (o.sendOrigin && !cors_allowed(h, o)) {
            r.error = "Blocked by the same-origin policy (CORS)";
            break;
        }
        bool redirect = (h.status == 301 || h.status == 302 || h.status == 303 || h.status == 307 || h.status == 308) && !h.location.empty() && o.followRedirects;
        if (redirect) {
            Url next = Url::parse(resolve_url(cur, h.location));
            if (!next.valid) {
                r.error = "Invalid redirect URL";
                break;
            }
            if ((h.status == 303 && o.method != "GET" && o.method != "HEAD") ||
                ((h.status == 301 || h.status == 302) && o.method == "POST")) {
                o.method = "GET";
                o.body.clear();
                o.contentType.clear();
                std::erase_if(o.headers, [](const auto& h) {
                    std::string name = lower(h.first);
                    return name == "content-type" || name == "content-language" || name == "content-encoding" || name == "content-location";
                });
            }
            if (u.origin() != next.origin()) {
                std::erase_if(o.headers, [](const auto& h) { return ieq(h.first, "authorization"); });
                if (!o.corsOrigin.empty() && u.origin() != o.corsOrigin) o.corsOrigin = "null";
            }
            if (!next.hasFragment && u.hasFragment) next.fragment = u.fragment, next.hasFragment = true;
            cur = next.str();
            o.redirectsSoFar = ++r.redirects;
            r.redirectEndMs = now_ms();
            if (hop == 19) r.error = "Too many redirects";
            continue;
        }
        r.status = h.status;
        r.body = std::move(h.body);
        r.contentType = std::move(h.contentType);
        r.responseStartMs = h.headersMs;
        r.encodedBytes = h.encodedBytes;
        r.protocol = h.protocol;
        r.serverTiming = std::move(h.serverTiming);
        r.crossOrigin = cors;
        r.rawHeaders = o.corsOrigin.empty() ? std::move(h.rawHeaders) :
                       script_response_headers(h.rawHeaders, cors, o.credentials == FetchOpts::Credentials::Include);
        done = true;
    }
    r.ms = now_ms() - t0;
    return r;
}

std::string file_content_type(const std::string& path) { return content_type_for(path); }

void script_request(FetchOpts& o, const Node* script, const std::string& origin) {
    const std::string* mode = script->attr("crossorigin");
    if (!mode || origin.empty()) return;
    o.corsOrigin = origin;
    o.mode = FetchOpts::Mode::Cors;
    o.credentials = lower(*mode) == "use-credentials" ? FetchOpts::Credentials::Include : FetchOpts::Credentials::SameOrigin;
}

bool script_errors_muted(const Node* script, const std::string& url, const std::string& finalUrl, const std::string& origin) {
    if (script->attr("crossorigin") && !origin.empty()) return false;  // (CORS let it through, or it was not run)
    auto other = [&](const std::string& u) {
        Url p = Url::parse(u);
        return (p.scheme == "http" || p.scheme == "https") && p.origin() != origin;
    };
    return other(url) || (!finalUrl.empty() && other(finalUrl));
}

NetEntry net_entry(const std::string& url, const FetchResult& f, const std::string& type, const char* initiator,
                   const std::string& docOrigin, bool cors) {
    NetEntry e{url, f.contentType.empty() ? type : f.contentType, f.error, f.status, f.body.size(), f.ms};
    Url u = Url::parse(url);
    if (!initiator || !u.valid || (u.scheme != "http" && u.scheme != "https")) return e;
    bool navigation = !strcmp(initiator, "iframe") || !strcmp(initiator, "frame");
    e.initiator = initiator;
    e.protocol = f.protocol;
    e.mime = f.contentType;
    e.startMs = f.startMs;
    e.redirectEndMs = f.redirectEndMs;
    e.responseStartMs = f.responseStartMs;
    e.responseEndMs = f.startMs + f.ms;
    e.redirects = f.redirects;
    e.encodedBytes = f.encodedBytes;
    // The TAO check (Fetch 4.11) of each response, redirects too, as HTTP fetch makes it: one that fails fails the
    // rest. It passes for a Timing-Allow-Origin that names "*" or the request's origin, serialized "null" once its
    // redirect-taint is not same-origin (Fetch 2.2.5: a redirect from another origin to a third one); else, not for a
    // navigation to another origin, and for the rest while the response tainting is "basic" (every URL so far of the
    // document's origin; a navigation's always is). A network error's timing is opaque.
    bool allowed = f.error.empty() && !f.timingHops.empty(), basic = true, taintSameOrigin = true;
    for (size_t i = 0; i < f.timingHops.size(); ++i) {
        const auto& [origin, allow] = f.timingHops[i];
        if (i > 0 && origin != f.timingHops[i - 1].first && docOrigin != f.timingHops[i - 1].first) taintSameOrigin = false;
        basic = basic && (navigation || origin == docOrigin);
        if (header_list_contains(allow, "*") || header_list_contains(allow, taintSameOrigin ? docOrigin : "null")) continue;
        if ((navigation && origin != docOrigin) || !basic) allowed = false;
    }
    e.timingAllowed = allowed;
    e.serverTiming = allowed ? f.serverTiming : std::string();  // (an opaque timing info has none: Fetch, fetch response handover)
    e.fetchStartMs = allowed && f.redirects ? f.redirectEndMs : f.startMs;  // (opaque: its post-redirect start is its start)
    // What a response tells (Fetch, fetch response handover): its sizes when CORS-same-origin (a request in CORS mode
    // that passed, one whose tainting stayed "basic"); its status and type the same, but for a navigation, when its
    // redirect-taint is same-origin
    e.corsSameOrigin = f.error.empty() && (cors || basic);
    e.statusExposed = navigation ? f.error.empty() && taintSameOrigin : e.corsSameOrigin;
    return e;
}

std::string stylesheet_href(const Node* n) {
    const std::string* rel = n->attr("rel");
    const std::string* href = n->attr("href");
    if (!rel || !href || !contains(lower(*rel), "stylesheet") || contains(lower(*rel), "alternate")) return {};
    return *href;
}
namespace {
std::atomic<float> g_imageVw{1280}, g_imageVh{800};

struct ImageCandidate {
    std::string url;
    float density = 0, width = 0;  // an x descriptor, or a w one; neither is 1x
};
// A srcset attribute's image candidate strings (HTML 4.8.4.3, parsing a srcset attribute)
std::vector<ImageCandidate> parse_srcset(std::string_view v) {
    std::vector<ImageCandidate> out;
    size_t i = 0;
    while (i < v.size()) {
        while (i < v.size() && (isws(v[i]) || v[i] == ',')) ++i;
        size_t st = i;
        while (i < v.size() && !isws(v[i])) ++i;
        std::string url(v.substr(st, i - st));
        if (url.empty()) break;
        ImageCandidate c;
        bool ok = true;
        if (url.back() == ',') {
            while (!url.empty() && url.back() == ',') url.pop_back();
        } else {  // descriptors, up to a comma outside parentheses
            std::string desc;
            int paren = 0;
            for (; i < v.size(); ++i) {
                if (v[i] == '(') ++paren;
                else if (v[i] == ')' && paren) --paren;
                else if (v[i] == ',' && !paren) break;
                desc += v[i];
            }
            for (size_t a = 0; a < desc.size();) {
                while (a < desc.size() && isws(desc[a])) ++a;
                size_t b = a;
                while (b < desc.size() && !isws(desc[b])) ++b;
                std::string_view d(desc.data() + a, b - a);
                a = b;
                if (d.empty()) continue;
                char unit = (char)tolower((unsigned char)d.back());
                char* end = nullptr;
                std::string num(d.substr(0, d.size() - 1));
                double n = strtod(num.c_str(), &end);
                bool number = !num.empty() && end == num.c_str() + num.size() && n > 0;
                if (unit == 'x' && number && !c.density && !c.width) c.density = (float)n;
                else if (unit == 'w' && number && !c.density && !c.width) c.width = (float)n;
                else if (unit != 'h') ok = false;
            }
        }
        if (ok && !url.empty()) {
            c.url = url;
            out.push_back(std::move(c));
        }
    }
    return out;
}
// The sizes attribute (HTML 4.8.4.3, parsing a sizes attribute): the length of the first entry whose media condition matches; 100vw without one
float source_size(const std::string* sizes) {
    float vw = g_imageVw.load(), vh = g_imageVh.load();
    auto length = [&](std::string_view l, float& out) {
        l = trim(l);
        char* end = nullptr;
        std::string s(l);
        double n = strtod(s.c_str(), &end);
        if (end == s.c_str()) return false;
        std::string unit = lower(std::string(end));
        float k = unit == "px" ? 1 : unit == "vw" ? vw / 100 : unit == "vh" ? vh / 100 : unit == "em" || unit == "rem" ? 16 : unit.empty() && n == 0 ? 0 : -1;
        if (k < 0) return false;
        out = (float)n * k;
        return out >= 0;
    };
    std::vector<std::string_view> entries;  // the comma-separated entries, commas inside parentheses left alone
    if (sizes) {
        std::string_view all(*sizes);
        int paren = 0;
        size_t from = 0;
        for (size_t k = 0; k <= all.size(); ++k) {
            if (k < all.size() && all[k] == '(') ++paren;
            else if (k < all.size() && all[k] == ')' && paren) --paren;
            else if (k == all.size() || (all[k] == ',' && !paren)) {
                entries.push_back(all.substr(from, k - from));
                from = k + 1;
            }
        }
    }
    for (std::string_view entry : entries) {
            std::string_view e = trim(entry);
            size_t close = e.rfind(')');
            std::string_view cond = close == std::string::npos ? std::string_view() : e.substr(0, close + 1);
            std::string_view len = close == std::string::npos ? e : e.substr(close + 1);
            float px;
            if (!length(len, px)) continue;
            if (cond.empty() || media_matches(cond, MediaEnv{vw, vh, 1})) return px;
        }
    return vw;
}
// The candidate whose density is the smallest that is at least one image pixel per CSS pixel, else the densest
std::string best_candidate(std::vector<ImageCandidate> cands, const std::string* sizes) {
    if (cands.empty()) return {};
    float slot = 0;
    for (auto& c : cands)
        if (c.width) {
            if (!slot) slot = std::max(1.f, source_size(sizes));
            c.density = c.width / slot;
        } else if (!c.density)
            c.density = 1;
    const ImageCandidate* best = nullptr;
    for (auto& c : cands)
        if (c.density >= 1 && (!best || c.density < best->density)) best = &c;
    if (!best)
        for (auto& c : cands)
            if (!best || c.density > best->density) best = &c;
    return best->url;
}
bool supported_image_type(std::string_view type) {
    std::string t = lower(std::string(trim(type)));
    return t.empty() || t == "image/png" || t == "image/jpeg" || t == "image/jpg" || t == "image/gif" || t == "image/webp" ||
           t == "image/bmp" || t == "image/x-icon" || t == "image/vnd.microsoft.icon" || t == "image/svg+xml" || t == "image/tiff";
}
}  // namespace

void image_viewport(float width, float height) {
    g_imageVw = width;
    g_imageVh = height;
}

std::string image_source(const Node* n) {
    if (n->ns == 1 && n->name == "image") {  // an SVG image: its href (SVG 2, 12.3), or the older xlink:href
        const std::string* href = svg_href(n);
        return href ? *href : std::string();
    }
    // a <picture>'s <source> elements before the img come first (4.8.1)
    if (n->parent && n->parent->type == Node::T::Element && n->parent->name == "picture")
        for (auto& k : n->parent->kids) {
            if (k.get() == n) break;
            if (k->type != Node::T::Element || k->name != "source") continue;
            const std::string* srcset = k->attr("srcset");
            if (!srcset) continue;
            if (const std::string* media = k->attr("media"); media && !media_matches(*media, MediaEnv{g_imageVw.load(), g_imageVh.load(), 1})) continue;
            if (const std::string* type = k->attr("type"); type && !supported_image_type(*type)) continue;
            std::string chosen = best_candidate(parse_srcset(*srcset), k->attr("sizes"));
            if (!chosen.empty()) return chosen;
        }
    const std::string* src = n->attr("src");
    if (const std::string* srcset = n->attr("srcset")) {
        std::vector<ImageCandidate> cands = parse_srcset(*srcset);
        bool anyWidth = false, has1x = false;
        for (auto& c : cands) anyWidth = anyWidth || c.width, has1x = has1x || (!c.width && (c.density == 0 || c.density == 1));
        if (src && !src->empty() && !anyWidth && !has1x) cands.push_back({*src, 1, 0});  // src is the 1x candidate
        std::string chosen = best_candidate(std::move(cands), n->attr("sizes"));
        if (!chosen.empty()) return chosen;
    }
    return src ? *src : std::string();
}

// Whether bytes are an SVG file: markup whose first element, after any XML declaration, comments and doctype, is svg
bool looks_like_svg(const std::string& bytes) {
    std::string_view head(bytes.data(), std::min<size_t>(bytes.size(), 4096));
    if (head.substr(0, 3) == "\xEF\xBB\xBF") head.remove_prefix(3);
    size_t i = head.find_first_not_of(" \t\r\n");
    if (i == std::string_view::npos || head[i] != '<') return false;
    for (size_t at = head.find('<', i); at != std::string_view::npos; at = head.find('<', at + 1)) {
        char c = at + 1 < head.size() ? head[at + 1] : 0;
        if (c == '?' || c == '!') continue;  // <?xml ...?>, <!-- -->, <!DOCTYPE svg ...>
        return lower(head.substr(at + 1, 3)) == "svg";
    }
    return false;
}

namespace {
UINT metadataNumber(IWICMetadataQueryReader* q, const wchar_t* name, UINT dflt) {
    PROPVARIANT v;
    PropVariantInit(&v);
    UINT out = dflt;
    if (q && SUCCEEDED(q->GetMetadataByName(name, &v))) {
        if (v.vt == VT_UI1) out = v.bVal;
        else if (v.vt == VT_UI2) out = v.uiVal;
        else if (v.vt == VT_UI4) out = v.ulVal;
    }
    PropVariantClear(&v);
    return out;
}
std::vector<uint8_t> metadataBytes(IWICMetadataQueryReader* q, const wchar_t* name) {
    PROPVARIANT v;
    PropVariantInit(&v);
    std::vector<uint8_t> out;
    if (q && SUCCEEDED(q->GetMetadataByName(name, &v)) && v.vt == (VT_VECTOR | VT_UI1)) out.assign(v.caub.pElems, v.caub.pElems + v.caub.cElems);
    PropVariantClear(&v);
    return out;
}
// An animated GIF (GIF89a, 23-26): each frame drawn over what the frames before left, as their disposal methods say,
// into a whole picture. Delays of 10 ms or less are 100 ms, as in other browsers; a GIF without the NETSCAPE2.0
// looping extension plays once, and with it the count given plus once (0 without end).
bool decode_gif_frames(IWICImagingFactory* f, IWICBitmapDecoder* dec, ImageRes& out) {
    UINT count = 0;
    GUID format{};
    if (FAILED(dec->GetContainerFormat(&format)) || format != GUID_ContainerFormatGif || FAILED(dec->GetFrameCount(&count)) || count < 2) return false;
    ComPtr<IWICMetadataQueryReader> top;
    dec->GetMetadataQueryReader(&top);
    UINT W = metadataNumber(top.Get(), L"/logscrdesc/Width", 0), H = metadataNumber(top.Get(), L"/logscrdesc/Height", 0);
    if (W == 0 || H == 0 || W > 4096 || H > 4096) return false;
    std::vector<uint8_t> app = metadataBytes(top.Get(), L"/appext/Application"), data = metadataBytes(top.Get(), L"/appext/Data");
    out.loops = 1;
    if (std::string(app.begin(), app.end()) == "NETSCAPE2.0" && data.size() >= 4 && data[1] == 1) {
        int n = data[2] | data[3] << 8;
        out.loops = n == 0 ? 0 : n + 1;
    }
    const size_t frameBytes = (size_t)W * H * 4, budget = 192u << 20;  // (a long animation keeps what fits)
    std::vector<uint8_t> canvas(frameBytes, 0), before;
    for (UINT i = 0; i < count && (out.frames.size() + 1) * frameBytes <= budget; ++i) {
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICMetadataQueryReader> q;
        ComPtr<IWICFormatConverter> cv;
        if (FAILED(dec->GetFrame(i, &frame))) break;
        frame->GetMetadataQueryReader(&q);
        UINT x0 = metadataNumber(q.Get(), L"/imgdesc/Left", 0), y0 = metadataNumber(q.Get(), L"/imgdesc/Top", 0), fw = 0, fh = 0;
        UINT delay = metadataNumber(q.Get(), L"/grctlext/Delay", 0) * 10, disposal = metadataNumber(q.Get(), L"/grctlext/Disposal", 0);
        if (FAILED(frame->GetSize(&fw, &fh)) || fw == 0 || fh == 0 || x0 >= W || y0 >= H || fw > W - x0 || fh > H - y0)
            break;  // reject malformed rectangles before allocating or clearing pixels outside the logical screen
        std::vector<uint8_t> px((size_t)fw * fh * 4);
        if (FAILED(f->CreateFormatConverter(&cv)) ||
            FAILED(cv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
            FAILED(cv->CopyPixels(nullptr, fw * 4, (UINT)px.size(), px.data())))
            break;
        if (disposal == 3) before = canvas;
        for (UINT y = 0; y < fh && y0 + y < H; ++y)
            for (UINT x = 0; x < fw && x0 + x < W; ++x) {
                const uint8_t* s = &px[((size_t)y * fw + x) * 4];
                if (s[3]) memcpy(&canvas[((size_t)(y0 + y) * W + x0 + x) * 4], s, 4);  // (a GIF's pixels are opaque or not there)
            }
        out.frames.push_back(canvas);
        out.delays.push_back(delay <= 10 ? 100 : (int)delay);
        if (disposal == 2)  // restore to background: transparent, as browsers do
            for (UINT y = y0; y < std::min(H, y0 + fh); ++y) memset(&canvas[((size_t)y * W + x0) * 4], 0, (size_t)(std::min(W, x0 + fw) - x0) * 4);
        else if (disposal == 3 && !before.empty())
            canvas.swap(before);
    }
    if (out.frames.size() < 2) {
        out.frames.clear();
        out.delays.clear();
        return false;
    }
    out.w = (int)W;
    out.h = (int)H;
    out.px = out.frames[0];
    return true;
}
}  // namespace

bool decode_image(const std::string& bytes, ImageRes& out) {
    if (bytes.empty()) return false;
    if (looks_like_svg(bytes)) {
        out.svgSource = bytes;
        return true;
    }
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    ComPtr<IWICStream> st;
    if (FAILED(f->CreateStream(&st)) || FAILED(st->InitializeFromMemory((BYTE*)bytes.data(), (DWORD)bytes.size()))) return false;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(f->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return false;
    if (decode_gif_frames(f.Get(), dec.Get(), out)) return true;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return false;
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) return false;
    ComPtr<IWICBitmapSource> src = frame;
    const UINT kMax = 4096;  // downscale very large images to keep GPU memory in check
    if (w > kMax || h > kMax) {
        float sc = std::min(kMax / (float)w, kMax / (float)h);
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(f->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame.Get(), UINT(w * sc), UINT(h * sc), WICBitmapInterpolationModeFant)))
            src = scaler;
    }
    ComPtr<IWICFormatConverter> cv;
    if (FAILED(f->CreateFormatConverter(&cv)) ||
        FAILED(cv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                              WICBitmapPaletteTypeMedianCut)))
        return false;
    UINT cw = 0, ch = 0;
    cv->GetSize(&cw, &ch);
    out.px.resize((size_t)cw * ch * 4);
    if (FAILED(cv->CopyPixels(nullptr, cw * 4, (UINT)out.px.size(), out.px.data()))) {
        out.px.clear();
        return false;
    }
    out.w = (int)cw;
    out.h = (int)ch;
    return true;
}

static UINT codepage_for(const std::string& label) {
    std::string l = lower(label);
    struct M {
        const char* n;
        UINT cp;
    };
    static const M map[] = {{"utf-8", CP_UTF8},     {"utf8", CP_UTF8},        {"iso-8859-1", 1252},     {"latin1", 1252},
                            {"windows-1252", 1252}, {"us-ascii", 1252},       {"ascii", 1252},          {"shift_jis", 932},
                            {"shift-jis", 932},     {"sjis", 932},            {"euc-jp", 20932},        {"gbk", 936},
                            {"gb2312", 936},        {"gb18030", 54936},       {"big5", 950},            {"euc-kr", 949},
                            {"koi8-r", 20866},      {"koi8-u", 21866},        {"windows-1251", 1251},   {"windows-1250", 1250},
                            {"windows-1253", 1253}, {"windows-1254", 1254},   {"windows-1255", 1255},   {"windows-1256", 1256},
                            {"iso-8859-2", 28592},  {"iso-8859-5", 28595},    {"iso-8859-7", 28597},    {"iso-8859-9", 1254},
                            {"iso-8859-15", 28605}};  // (iso-8859-9 is a label of windows-1254: WHATWG Encoding 4.2)
    for (auto& m : map)
        if (l == m.n) return m.cp;
    return 0;
}

static std::string find_charset(std::string_view s) {
    size_t p = s.find("charset");
    if (p == npos) return {};
    p += 7;
    while (p < s.size() && (isws(s[p]) || s[p] == '=' || s[p] == '"' || s[p] == '\'')) ++p;
    size_t e = p;
    while (e < s.size() && (isalnum_(s[e]) || s[e] == '-' || s[e] == '_')) ++e;
    return std::string(s.substr(p, e - p));
}

// The name of the encoding a code page decodes (WHATWG Encoding 4.2)
static const char* encoding_name(UINT cp) {
    static const std::pair<UINT, const char*> names[] = {
        {CP_UTF8, "UTF-8"}, {1252, "windows-1252"}, {932, "Shift_JIS"}, {20932, "EUC-JP"}, {936, "GBK"}, {54936, "gb18030"},
        {950, "Big5"}, {949, "EUC-KR"}, {20866, "KOI8-R"}, {21866, "KOI8-U"}, {1250, "windows-1250"}, {1251, "windows-1251"},
        {1253, "windows-1253"}, {1254, "windows-1254"}, {1255, "windows-1255"}, {1256, "windows-1256"}, {28592, "ISO-8859-2"},
        {28595, "ISO-8859-5"}, {28597, "ISO-8859-7"}, {28605, "ISO-8859-15"}};
    for (auto& [c, n] : names)
        if (c == cp) return n;
    return "windows-1252";
}
std::string bytes_to_utf8(const std::string& body, const std::string& contentType, std::string* encoding, const std::string& fallback) {
    const std::string& s = body;
    auto named = [&](const char* n) {
        if (encoding) *encoding = n;
    };
    if (s.size() >= 3 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) {
        named("UTF-8");
        return s.substr(3);
    }
    if (s.size() >= 2 && (uint8_t)s[0] == 0xFF && (uint8_t)s[1] == 0xFE) {
        named("UTF-16LE");
        std::wstring w((const wchar_t*)(s.data() + 2), (s.size() - 2) / 2);
        return narrow(w);
    }
    UINT cp = codepage_for(find_charset(lower(contentType)));
    if (!cp) cp = codepage_for(find_charset(lower(std::string_view(s).substr(0, std::min<size_t>(s.size(), 2048)))));
    if (!cp) cp = codepage_for(fallback);  // (none named: the fallback, a same-origin parent's encoding)
    if (!cp) {  // (else UTF-8 when the bytes are, ASCII as windows-1252, the locale's default; else windows-1252)
        bool ascii = std::all_of(s.begin(), s.end(), [](char c) { return (uint8_t)c < 0x80; });
        if (s.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0) > 0) {
            named(ascii ? "windows-1252" : "UTF-8");
            return s;
        }
        cp = 1252;
    }
    named(encoding_name(cp));
    if (cp == CP_UTF8 && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0) > 0) return s;
    // (UTF-8 that is not valid: each bad sequence a U+FFFD, the decoder's replacement: Encoding 4.1)
    int n = MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return s;
    std::wstring w(n, L'\0');
    MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), w.data(), n);
    return narrow(w);
}

static std::string message_page(const std::string& title, const std::string& msg, const std::string& url) {
    return "<!doctype html><html><head><title>" + escape_html(title) +
           "</title><style>body{font-family:Segoe UI,sans-serif;background:#f6f7f9;color:#1f2328;margin:0}"
           "main{max-width:640px;margin:80px auto;padding:0 24px}h1{font-size:26px;font-weight:600}"
           "p{color:#4b535c;font-size:15px}code{background:#eceff2;padding:2px 6px}</style></head><body><main><h1>" +
           escape_html(title) + "</h1><p>" + escape_html(msg) + "</p><p><code>" + escape_html(url) +
           "</code></p></main></body></html>";
}

template <class F>
static void parallel_for(size_t n, size_t threads, F&& fn) {
    if (n == 0) return;
    std::atomic<size_t> next{0};
    std::vector<std::thread> ts;
    size_t tc = std::min(threads, n);
    for (size_t t = 0; t < tc; ++t)
        ts.emplace_back([&] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            for (;;) {
                size_t i = next++;
                if (i >= n) break;
                fn(i);
            }
            CoUninitialize();
        });
    for (auto& t : ts) t.join();
}

bool (*script_policy)(const std::string& pageUrl) = nullptr;

std::unique_ptr<LoadResult> load_page(const std::string& url, const std::string* preset, const FetchOpts* nav, bool scripting, const FetchResult* given) {
    auto R = std::make_unique<LoadResult>();
    R->url = url;
    R->requestedUrl = url;
    std::string html, pictureBody, pictureType;  // (a picture shown in its own document: its bytes are here already)
    std::string fileType;  // a text, picture or media file's type, for the document made to show it
    std::string encoding = "UTF-8";  // the encoding the document was decoded as (a made one's: UTF-8)
    double t0 = now_ms();
    if (preset) {
        html = *preset;
    } else {
        FetchOpts o = nav ? *nav : FetchOpts{};
        o.topLevel = true;
        o.firstPartySite.clear();
        o.skipMediaBody = true;
        FetchResult f = given ? *given : fetch(url, o);
        R->tFetch = now_ms() - t0;
        R->net.push_back({url, f.contentType, f.error, f.status, f.body.size(), f.ms});
        R->docFetch = f;
        R->docFetch.body.clear();
        if (!f.error.empty()) {
            html = message_page("This page can't be reached", f.error, url);
        } else {
            if (!f.finalUrl.empty()) R->url = f.finalUrl;
            std::string ct = lower(f.contentType);
            // A picture or a media file is shown in a document of its own (HTML 7.6.6 and 7.6.7, the page load
            // processing models for images and media): the element in the middle of a dark page, as other browsers
            // show them, a picture no larger than the window, a video or audio file with controls, playing
            Url at = Url::parse(R->url);
            size_t slash = at.path.rfind('/');
            std::string name = percent_decode(slash == std::string::npos ? at.path : at.path.substr(slash + 1));
            if (name.empty()) name = R->url;
            const char* page = "<!doctype html><html><head><meta name=\"viewport\" content=\"width=device-width\"><title>";
            std::string essence(trim(ct.substr(0, ct.find(';'))));  // (the MIME type's essence: MIME Sniffing 4.1)
            const char* body = "</title></head><body style=\"margin:0;height:100vh;display:flex;align-items:center;justify-content:center;background:#0e0e0e\">";
            if (istarts(ct, "image/") && !contains(ct, "svg")) {
                html = page + escape_html(name) + body + "<img src=\"" + escape_html(R->url) +
                       "\" style=\"display:block;max-width:100%;max-height:100vh;background:hsl(0,0%,90%)\"></body></html>";
                pictureBody = std::move(f.body);
                pictureType = f.contentType;
                fileType = essence;
            } else if (istarts(ct, "video/") || istarts(ct, "audio/")) {
                html = page + escape_html(name) + body + "<video controls autoplay name=\"media\" src=\"" + escape_html(R->url) +
                       "\" style=\"max-width:100%;max-height:100vh\"></video></body></html>";
                fileType = essence;
            } else if (contains(ct, "html") || contains(ct, "xml") || ct.empty()) {
                html = bytes_to_utf8(f.body, f.contentType, &encoding, nav ? nav->fallbackEncoding : std::string());
            } else if (istarts(ct, "text/") || contains(ct, "json") || contains(ct, "javascript")) {
                html = "<!doctype html><html><body style=\"margin:8px\"><pre style=\"white-space:pre-wrap\">" +
                       escape_html(bytes_to_utf8(f.body, f.contentType, &encoding, nav ? nav->fallbackEncoding : std::string())) + "</pre></body></html>";
                fileType = essence;
            } else {
                html = message_page("Can't display this file",
                                    "The server sent " + f.contentType + " (" + std::to_string(f.body.size()) +
                                        " bytes). Downloads are planned for a later milestone.",
                                    R->url);
            }
        }
    }
    double t1 = now_ms();
    bool wantScripts = scripting && (!script_policy || script_policy(R->url));
    R->doc = parse_html(html, R->url, wantScripts);
    if (!fileType.empty()) R->doc->contentType = fileType;
    R->doc->characterSet = encoding;
    if (!preset && nav) R->doc->referrer = referer_for(nav->referrer, Url::parse(R->url));  // (the Referer the request carried)
    R->tParse = now_ms() - t1;

    // Collect subresources in document order.
    struct Job {
        bool isInline;
        std::string text;  // inline css or URL
        const Node* node = nullptr;
    };
    std::vector<Job> cssJobs;
    struct ScriptJob {
        Node* node;
        bool isInline;
        std::string text;  // code or URL
        ScriptSource::Kind kind = ScriptSource::Classic;
        bool noFetch = false;  // a module with a src: the module loader fetches it, with its own checks
    };
    std::vector<ScriptJob> scriptJobs;
    std::vector<std::pair<const Node*, std::string>> imgRefs;
    const std::string& base = R->doc->baseUrl;
    std::vector<Node*> stack{R->doc->root.get()};
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        if (n->type == Node::T::Element) {
            if (n->name == "style") {
                cssJobs.push_back({true, text_content(n), n});
            } else if (n->name == "link") {
                std::string href = stylesheet_href(n);
                if (!href.empty()) cssJobs.push_back({false, resolve_url(base, href), n});
            } else if (n->name == "img" && imgRefs.size() < 300) {
                const std::string* loading = n->attr("loading");  // (a lazy one, with scripting on, waits for the view)
                if (wantScripts && loading && lower(*loading) == "lazy") continue;
                std::string s = image_source(n);
                if (!s.empty()) imgRefs.push_back({n, resolve_url(base, s)});
            } else if (n->name == "script" && wantScripts && scriptJobs.size() < 150) {
                const std::string* type = n->attr("type");
                std::string ty = type ? lower(std::string(trim(*type))) : "";
                bool classic = ty.empty() || ty == "text/javascript" || ty == "application/javascript" || ty == "application/x-javascript" ||
                               ty == "text/ecmascript" || ty == "application/ecmascript" || ty == "text/jscript" || ty == "javascript";
                if (classic && !n->attr("nomodule")) {  // nomodule marks a fallback for browsers without modules
                    const std::string* src = n->attr("src");
                    if (src && !src->empty()) {
                        scriptJobs.push_back({n, false, resolve_url(base, *src)});
                    } else if (!src) {
                        std::string code = text_content(n);
                        if (!trim(code).empty()) scriptJobs.push_back({n, true, std::move(code)});
                    }
                } else if (ty == "module") {
                    const std::string* src = n->attr("src");
                    if (src && !src->empty()) {
                        scriptJobs.push_back({n, false, resolve_url(base, *src), ScriptSource::Module, true});
                    } else if (!src) {
                        std::string code = text_content(n);
                        if (!trim(code).empty()) scriptJobs.push_back({n, true, std::move(code), ScriptSource::Module});
                    }
                } else if (ty == "importmap" && !n->attr("src")) {
                    scriptJobs.push_back({n, true, text_content(n), ScriptSource::ImportMap});
                }
            }
        }
        for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) stack.push_back(it->get());
    }

    std::vector<std::string> imgUrls;
    std::unordered_map<std::string, int> imgIndex;
    for (auto& [node, u] : imgRefs)
        if (!imgIndex.count(u) && imgUrls.size() < 160) {
            imgIndex[u] = (int)imgUrls.size();
            imgUrls.push_back(u);
        }

    double t2 = now_ms();
    FetchOpts sub;
    sub.referrer = R->url;
    std::string docOrigin;
    if (Url du = Url::parse(R->url); du.valid && du.special && !du.host.empty()) docOrigin = du.origin();
    // render-blocking (HTML 4.2.?, implicitly potentially render-blocking): a style sheet link, or a classic script
    // the parser met that is neither async nor deferred, in the head (where the body has not begun)
    auto inHead = [](const Node* n) {
        for (const Node* a = n ? n->parent : nullptr; a; a = a->parent)
            if (a->type == Node::T::Element && a->name == "head") return true;
        return false;
    };
    {
        Url du = Url::parse(R->url);
        sub.firstPartySite = du.valid && !du.host.empty() ? site_of(du.host) : std::string("local");
    }
    FetchOpts subImage = sub, subStyle = sub, subOther = sub;
    subImage.purpose = FetchOpts::For::Image;
    subStyle.purpose = FetchOpts::For::Style;
    subOther.purpose = FetchOpts::For::Other;
    size_t nCss = cssJobs.size(), nImg = imgUrls.size(), nScript = scriptJobs.size();
    std::vector<std::string> scriptCode(nScript);
    std::vector<NetEntry> scriptNet(nScript);
    std::vector<char> scriptOk(nScript, 0), scriptMuted(nScript, 0);
    std::vector<Sheet> sheets(nCss);
    std::vector<std::string> cssTexts(nCss);
    std::vector<NetEntry> cssNet(nCss);
    std::vector<ImageRes> images(nImg);
    std::vector<NetEntry> imgNet(nImg);
    parallel_for(nCss + nImg + nScript, 8, [&](size_t i) {
        if (i >= nCss + nImg) {
            size_t k = i - nCss - nImg;
            ScriptJob& j = scriptJobs[k];
            if (j.noFetch) {
                scriptOk[k] = 1;
                return;
            }
            if (j.isInline) {
                scriptCode[k] = std::move(j.text);
                scriptOk[k] = 1;
                return;
            }
            FetchOpts o = subOther;
            script_request(o, j.node, docOrigin);
            FetchResult f = fetch(j.text, o);
            scriptNet[k] = net_entry(j.text, f, "text/javascript", "script", docOrigin, !o.corsOrigin.empty());
            scriptNet[k].renderBlocking = j.kind == ScriptSource::Classic && inHead(j.node) && !j.node->attr("async") && !j.node->attr("defer");
            if (f.error.empty() && f.status < 400 && f.body.size() < 12u * 1024 * 1024) {
                scriptCode[k] = bytes_to_utf8(f.body, f.contentType);
                scriptOk[k] = 1;
                scriptMuted[k] = script_errors_muted(j.node, j.text, f.finalUrl, docOrigin);
            }
        } else if (i < nCss) {
            Job& j = cssJobs[i];
            if (j.isInline) {  // (its URLs are relative to the document: CSS Values 4, 4.5.1)
                sheets[i] = parse_sheet(j.text, base);
                return;
            }
            FetchResult f = fetch(j.text, subStyle);
            cssNet[i] = net_entry(j.text, f, "text/css", "link", docOrigin, false);
            cssNet[i].renderBlocking = inHead(j.node);
            if (f.error.empty() && f.status < 400) {
                cssTexts[i] = bytes_to_utf8(f.body, f.contentType);
                sheets[i] = parse_sheet(cssTexts[i], j.text);
            }
        } else {
            size_t k = i - nCss;
            FetchResult f;
            if (!pictureBody.empty() && imgUrls[k] == R->url) {
                f.status = 200;
                f.body = pictureBody;
                f.contentType = pictureType;
            } else
                f = fetch(imgUrls[k], subImage);
            imgNet[k] = net_entry(imgUrls[k], f, "", pictureBody.empty() || imgUrls[k] != R->url ? "img" : nullptr, docOrigin, false);
            images[k].url = imgUrls[k];
            images[k].responseUrl = f.finalUrl.empty() ? imgUrls[k] : f.finalUrl;
            if (f.error.empty() && f.status < 400) {
                if (!decode_image(f.body, images[k]) && imgNet[k].error.empty()) imgNet[k].error = "decode failed";
            }
        }
    });
    for (size_t i = 0; i < nCss; ++i) {
        if (!cssJobs[i].isInline) R->net.push_back(cssNet[i]);
        R->sheets.push_back(std::move(sheets[i]));
        R->sheetTexts.push_back(std::move(cssTexts[i]));
        R->sheetKeys.push_back((cssJobs[i].isInline ? "t:" : "u:") + cssJobs[i].text);
    }
    for (auto& e : imgNet) R->net.push_back(e);
    for (size_t k = 0; k < nScript; ++k) {
        ScriptJob& j = scriptJobs[k];
        if (!j.isInline && !j.noFetch) R->net.push_back(scriptNet[k]);
        if (!scriptOk[k]) continue;
        ScriptSource src{j.node, std::move(scriptCode[k]), j.isInline ? R->url : j.text, j.kind};
        src.external = !j.isInline;
        src.muted = scriptMuted[k];
        if (auto it = R->doc->scriptPlaces.find(j.node); j.isInline && it != R->doc->scriptPlaces.end()) {
            src.line = it->second.line;
            src.column = it->second.column;
        }
        src.async = j.node->attr("async") != nullptr;
        src.deferred = j.kind == ScriptSource::Module || (j.kind == ScriptSource::Classic && src.external && !src.async && j.node->attr("defer"));
        R->scripts.push_back(std::move(src));
    }
    R->images = std::move(images);
    for (auto& [node, u] : imgRefs) {
        auto it = imgIndex.find(u);
        if (it != imgIndex.end()) R->imgNode[node] = it->second;
    }
    R->tSub = now_ms() - t2;
    return R;
}

}  // namespace tb
