#include "url.h"

#include <icu.h>

#include <optional>

// The URL Standard (url.spec.whatwg.org): the basic URL parser (4.4) with its state overrides, host parsing (3.5) and
// serializing (3.6), the URL serializer (4.5), origins (4.7) and the setters of the URL class (6.1). Input is UTF-8;
// a byte at or above 0x80 is part of a code point above U+007E, so encoding it byte by byte is UTF-8 percent-encoding
// it. A query is always encoded as UTF-8, whatever the document's encoding.

namespace tb {

namespace {

using sv = std::string_view;

bool is_special(sv s) { return s == "http" || s == "https" || s == "ws" || s == "wss" || s == "ftp" || s == "file"; }

int default_port(sv s) {
    if (s == "http" || s == "ws") return 80;
    if (s == "https" || s == "wss") return 443;
    if (s == "ftp") return 21;
    return -1;
}

// The percent-encode sets (1.3), each a superset of the one before it.
bool c0_set(unsigned char c) { return c < 0x20 || c > 0x7E; }
bool fragment_set(unsigned char c) { return c0_set(c) || c == ' ' || c == '"' || c == '<' || c == '>' || c == '`'; }
bool query_set(unsigned char c) { return c0_set(c) || c == ' ' || c == '"' || c == '#' || c == '<' || c == '>'; }
bool special_query_set(unsigned char c) { return query_set(c) || c == '\''; }
bool path_set(unsigned char c) { return query_set(c) || c == '?' || c == '^' || c == '`' || c == '{' || c == '}'; }
bool userinfo_set(unsigned char c) {
    return path_set(c) || c == '/' || c == ':' || c == ';' || c == '=' || c == '@' || (c >= '[' && c <= ']') || c == '|';
}

void encode(std::string& out, unsigned char c, bool (*set)(unsigned char)) {
    static const char* hex = "0123456789ABCDEF";
    if (set(c)) {
        out += '%';
        out += hex[c >> 4];
        out += hex[c & 15];
    } else {
        out += char(c);
    }
}

std::string encode_all(sv s, bool (*set)(unsigned char)) {
    std::string r;
    for (unsigned char c : s) encode(r, c, set);
    return r;
}

// A URL record while it is parsed: the host and port are optional, the path a list of segments or opaque.
struct Rec {
    std::string scheme, username, password;
    bool hasHost = false;
    std::string host;  // serialized
    int port = -1;     // -1 for null
    bool opaque = false;
    std::string opaquePath;
    std::vector<std::string> path;
    bool hasQuery = false, hasFragment = false;
    std::string query, fragment;

    bool special() const { return is_special(scheme); }
    bool credentials() const { return !username.empty() || !password.empty(); }
    bool cannotHaveCredentialsOrPort() const { return !hasHost || host.empty() || scheme == "file"; }
};

bool drive_letter(sv s) { return s.size() == 2 && isalpha_(s[0]) && (s[1] == ':' || s[1] == '|'); }
bool normalized_drive_letter(sv s) { return s.size() == 2 && isalpha_(s[0]) && s[1] == ':'; }
bool starts_with_drive_letter(sv s) {
    return s.size() >= 2 && drive_letter(s.substr(0, 2)) &&
           (s.size() == 2 || s[2] == '/' || s[2] == '\\' || s[2] == '?' || s[2] == '#');
}
bool single_dot(sv s) { return s == "." || ieq(s, "%2e"); }
bool double_dot(sv s) { return s == ".." || ieq(s, ".%2e") || ieq(s, "%2e.") || ieq(s, "%2e%2e"); }

void shorten(Rec& u) {
    if (u.scheme == "file" && u.path.size() == 1 && normalized_drive_letter(u.path[0])) return;
    if (!u.path.empty()) u.path.pop_back();
}

std::vector<sv> split_dots(sv s) {
    std::vector<sv> parts;
    for (size_t i = 0;;) {
        size_t j = s.find('.', i);
        parts.push_back(s.substr(i, j == sv::npos ? sv::npos : j - i));
        if (j == sv::npos) return parts;
        i = j + 1;
    }
}

// The IPv4 number parser; saturates well above 2^32, which every caller rejects anyway.
std::optional<uint64_t> ipv4_number(sv s) {
    if (s.empty()) return std::nullopt;
    int radix = 10;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s.remove_prefix(2);
        radix = 16;
    } else if (s.size() >= 2 && s[0] == '0') {
        s.remove_prefix(1);
        radix = 8;
    }
    uint64_t v = 0;
    for (char c : s) {
        int d = isdigit_(c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : 99;
        if (d >= radix) return std::nullopt;
        v = std::min<uint64_t>(v * radix + d, uint64_t(1) << 40);
    }
    return v;
}

bool ends_in_a_number(sv s) {
    auto parts = split_dots(s);
    if (parts.back().empty()) {
        if (parts.size() == 1) return false;
        parts.pop_back();
    }
    sv last = parts.back();
    if (!last.empty() && std::all_of(last.begin(), last.end(), isdigit_)) return true;
    return ipv4_number(last).has_value();
}

std::optional<std::string> ipv4(sv s) {
    auto parts = split_dots(s);
    if (parts.back().empty() && parts.size() > 1) parts.pop_back();
    if (parts.size() > 4) return std::nullopt;
    std::vector<uint64_t> n;
    for (sv p : parts) {
        auto v = ipv4_number(p);
        if (!v) return std::nullopt;
        n.push_back(*v);
    }
    for (size_t i = 0; i + 1 < n.size(); ++i)
        if (n[i] > 255) return std::nullopt;
    if (n.back() >= (uint64_t(1) << (8 * (5 - n.size())))) return std::nullopt;
    uint64_t address = n.back();
    for (size_t i = 0; i + 1 < n.size(); ++i) address += n[i] << (8 * (3 - i));
    return std::to_string(address >> 24) + "." + std::to_string((address >> 16) & 255) + "." +
           std::to_string((address >> 8) & 255) + "." + std::to_string(address & 255);
}

// The IPv6 parser and serializer: the eight pieces, written in lower-case hex with the first longest run of two or
// more zero pieces compressed to "::".
std::optional<std::string> ipv6(sv s) {
    uint16_t a[8] = {};
    int piece = 0, compress = -1;
    size_t p = 0;
    auto at = [&](size_t i) { return i < s.size() ? s[i] : '\0'; };
    if (at(0) == ':') {
        if (at(1) != ':') return std::nullopt;
        p = 2;
        compress = ++piece;
    }
    while (p < s.size()) {
        if (piece == 8) return std::nullopt;
        if (s[p] == ':') {
            if (compress >= 0) return std::nullopt;
            ++p;
            compress = ++piece;
            continue;
        }
        unsigned value = 0;
        int length = 0;
        while (length < 4 && isxdigit((unsigned char)at(p))) {
            char c = at(p);
            value = value * 16 + (isdigit_(c) ? c - '0' : (lc(c) - 'a' + 10));
            ++p;
            ++length;
        }
        if (at(p) == '.') {
            if (length == 0) return std::nullopt;
            p -= length;
            if (piece > 6) return std::nullopt;
            int seen = 0;
            while (p < s.size()) {
                int v4 = -1;
                if (seen > 0) {
                    if (s[p] == '.' && seen < 4) ++p;
                    else return std::nullopt;
                }
                if (!isdigit_(at(p))) return std::nullopt;
                while (isdigit_(at(p))) {
                    int d = at(p) - '0';
                    if (v4 < 0) v4 = d;
                    else if (v4 == 0) return std::nullopt;
                    else v4 = v4 * 10 + d;
                    if (v4 > 255) return std::nullopt;
                    ++p;
                }
                a[piece] = uint16_t(a[piece] * 0x100 + v4);
                ++seen;
                if (seen == 2 || seen == 4) ++piece;
            }
            if (seen != 4) return std::nullopt;
            break;
        } else if (at(p) == ':') {
            ++p;
            if (p >= s.size()) return std::nullopt;
        } else if (p < s.size()) {
            return std::nullopt;
        }
        a[piece++] = uint16_t(value);
    }
    if (compress >= 0) {
        int swaps = piece - compress;
        piece = 7;
        while (piece != 0 && swaps > 0) {
            std::swap(a[piece], a[compress + swaps - 1]);
            --piece;
            --swaps;
        }
    } else if (piece != 8) {
        return std::nullopt;
    }
    int best = -1, bestLen = 1;
    for (int i = 0; i < 8;) {
        int j = i;
        while (j < 8 && a[j] == 0) ++j;
        if (j - i > bestLen) {
            best = i;
            bestLen = j - i;
        }
        i = j == i ? i + 1 : j;
    }
    std::string out = "[";
    char hex[8];
    for (int i = 0; i < 8; ++i) {
        if (i == best) {
            out += i == 0 ? "::" : ":";
            i += bestLen - 1;
            continue;
        }
        snprintf(hex, sizeof hex, "%x", a[i]);
        out += hex;
        if (i != 7) out += ':';
    }
    return out + "]";
}

bool forbidden_host(unsigned char c) {
    return c == 0 || c == '\t' || c == '\n' || c == '\r' || c == ' ' || c == '#' || c == '/' || c == ':' || c == '<' ||
           c == '>' || c == '?' || c == '@' || c == '[' || c == '\\' || c == ']' || c == '^' || c == '|';
}
bool forbidden_domain(unsigned char c) { return forbidden_host(c) || c < 0x20 || c == '%' || c == 0x7F; }

// The domain parser (3.3) with beStrict false: an ASCII domain is only lower-cased, whatever UTS #46 would make of it
// (an "xn--" label that is not valid Punycode included, for web compatibility); any other goes through UTS #46 ToASCII
// with CheckBidi, CheckJoiners and nontransitional processing, and without CheckHyphens, UseSTD3ASCIIRules or
// VerifyDnsLength (whose errors ICU reports anyway, so they are masked off).
std::optional<std::string> domain_to_ascii(const std::string& domain) {
    bool ascii = std::all_of(domain.begin(), domain.end(), [](char c) { return (unsigned char)c < 0x80; });
    std::string out;
    if (ascii) {
        out = lower(domain);
    } else {
        UErrorCode err = U_ZERO_ERROR;
        static UIDNA* idna = uidna_openUTS46(UIDNA_CHECK_BIDI | UIDNA_CHECK_CONTEXTJ | UIDNA_NONTRANSITIONAL_TO_ASCII |
                                                 UIDNA_NONTRANSITIONAL_TO_UNICODE,
                                             &err);
        if (!idna) return std::nullopt;
        err = U_ZERO_ERROR;
        UIDNAInfo info = UIDNA_INFO_INITIALIZER;
        out.resize(domain.size() * 4 + 64);
        int32_t n = uidna_nameToASCII_UTF8(idna, domain.data(), int32_t(domain.size()), out.data(), int32_t(out.size()),
                                           &info, &err);
        if (err == U_BUFFER_OVERFLOW_ERROR) {
            err = U_ZERO_ERROR;
            info = UIDNA_INFO_INITIALIZER;
            out.resize(n);
            n = uidna_nameToASCII_UTF8(idna, domain.data(), int32_t(domain.size()), out.data(), n, &info, &err);
        }
        const uint32_t ignored = UIDNA_ERROR_EMPTY_LABEL | UIDNA_ERROR_LABEL_TOO_LONG | UIDNA_ERROR_DOMAIN_NAME_TOO_LONG |
                                 UIDNA_ERROR_LEADING_HYPHEN | UIDNA_ERROR_TRAILING_HYPHEN | UIDNA_ERROR_HYPHEN_3_4;
        if (U_FAILURE(err) || (info.errors & ~ignored)) return std::nullopt;
        out.resize(n);
    }
    if (out.empty() || std::any_of(out.begin(), out.end(), [](char c) { return forbidden_domain((unsigned char)c); }))
        return std::nullopt;
    return out;
}

// The host parser, giving the host's serialization.
std::optional<std::string> parse_host(sv input, bool isOpaque) {
    if (!input.empty() && input[0] == '[') {
        if (input.back() != ']') return std::nullopt;
        return ipv6(input.substr(1, input.size() - 2));
    }
    if (isOpaque) {  // (the opaque-host parser)
        for (unsigned char c : input)
            if (forbidden_host(c)) return std::nullopt;
        return encode_all(input, c0_set);
    }
    auto ascii = domain_to_ascii(percent_decode(input));
    if (!ascii) return std::nullopt;
    if (ends_in_a_number(*ascii)) return ipv4(*ascii);
    return ascii;
}

enum class St {
    None, SchemeStart, Scheme, NoScheme, SpecialRelativeOrAuthority, PathOrAuthority, Relative, RelativeSlash,
    SpecialAuthoritySlashes, SpecialAuthorityIgnoreSlashes, Authority, Host, Hostname, Port, File, FileSlash, FileHost,
    PathStart, Path, OpaquePath, Query, Fragment
};

// The basic URL parser (4.4). With a state override `url` is the URL to change and `so` the state to start in;
// returns false for failure. (A state override's plain "return" is true.)
bool basic_parse(sv raw, const Rec* base, Rec& url, St so) {
    if (so == St::None) {  // (leading and trailing C0 controls and spaces go)
        while (!raw.empty() && (unsigned char)raw.front() <= 0x20) raw.remove_prefix(1);
        while (!raw.empty() && (unsigned char)raw.back() <= 0x20) raw.remove_suffix(1);
    }
    std::string in;
    in.reserve(raw.size());
    for (char c : raw)
        if (c != '\t' && c != '\n' && c != '\r') in += c;
    const long long n = (long long)in.size();
    auto next_is = [&](long long p, char ch) { return p + 1 < n && in[p + 1] == ch; };
    auto from = [&](long long p) { return sv(in).substr(size_t(p)); };
    auto start_query = [&](St& state) {
        url.hasQuery = true;
        url.query.clear();
        state = St::Query;
    };
    auto start_fragment = [&](St& state) {
        url.hasFragment = true;
        url.fragment.clear();
        state = St::Fragment;
    };
    auto copy_authority = [&](const Rec& b) {
        url.username = b.username;
        url.password = b.password;
        url.hasHost = b.hasHost;
        url.host = b.host;
        url.port = b.port;
    };
    St state = so == St::None ? St::SchemeStart : so;
    std::string buf;
    bool atSignSeen = false, insideBrackets = false, passwordTokenSeen = false;
    for (long long p = 0;; ++p) {
        const int c = p < n ? (unsigned char)in[size_t(p)] : -1;  // (-1 is EOF)
        switch (state) {
            case St::SchemeStart:
                if (c >= 0 && isalpha_(char(c))) {
                    buf += lc(char(c));
                    state = St::Scheme;
                } else if (so == St::None) {
                    state = St::NoScheme;
                    --p;
                } else {
                    return false;
                }
                break;
            case St::Scheme:
                if (c >= 0 && (isalnum_(char(c)) || c == '+' || c == '-' || c == '.')) {
                    buf += lc(char(c));
                } else if (c == ':') {
                    if (so != St::None) {
                        if (url.special() != is_special(buf)) return true;
                        if ((url.credentials() || url.port >= 0) && buf == "file") return true;
                        if (url.scheme == "file" && url.hasHost && url.host.empty()) return true;
                    }
                    url.scheme = buf;
                    if (so != St::None) {
                        if (url.port == default_port(url.scheme)) url.port = -1;
                        return true;
                    }
                    buf.clear();
                    if (url.scheme == "file") {
                        state = St::File;
                    } else if (url.special() && base && base->scheme == url.scheme) {
                        state = St::SpecialRelativeOrAuthority;
                    } else if (url.special()) {
                        state = St::SpecialAuthoritySlashes;
                    } else if (next_is(p, '/')) {
                        state = St::PathOrAuthority;
                        ++p;
                    } else {
                        url.opaque = true;
                        url.opaquePath.clear();
                        state = St::OpaquePath;
                    }
                } else if (so == St::None) {  // (no scheme after all: start over)
                    buf.clear();
                    state = St::NoScheme;
                    p = -1;
                } else {
                    return false;
                }
                break;
            case St::NoScheme:
                if (!base || (base->opaque && c != '#')) return false;
                if (base->opaque) {
                    url.scheme = base->scheme;
                    url.opaque = true;
                    url.opaquePath = base->opaquePath;
                    url.hasQuery = base->hasQuery;
                    url.query = base->query;
                    start_fragment(state);
                } else {
                    state = base->scheme != "file" ? St::Relative : St::File;
                    --p;
                }
                break;
            case St::SpecialRelativeOrAuthority:
                if (c == '/' && next_is(p, '/')) {
                    state = St::SpecialAuthorityIgnoreSlashes;
                    ++p;
                } else {
                    state = St::Relative;
                    --p;
                }
                break;
            case St::PathOrAuthority:
                if (c == '/') {
                    state = St::Authority;
                } else {
                    state = St::Path;
                    --p;
                }
                break;
            case St::Relative:
                url.scheme = base->scheme;
                if (c == '/' || (url.special() && c == '\\')) {
                    state = St::RelativeSlash;
                } else {
                    copy_authority(*base);
                    url.path = base->path;
                    url.hasQuery = base->hasQuery;
                    url.query = base->query;
                    if (c == '?') {
                        start_query(state);
                    } else if (c == '#') {
                        start_fragment(state);
                    } else if (c >= 0) {
                        url.hasQuery = false;
                        url.query.clear();
                        shorten(url);
                        state = St::Path;
                        --p;
                    }
                }
                break;
            case St::RelativeSlash:
                if (url.special() && (c == '/' || c == '\\')) {
                    state = St::SpecialAuthorityIgnoreSlashes;
                } else if (c == '/') {
                    state = St::Authority;
                } else {
                    copy_authority(*base);
                    state = St::Path;
                    --p;
                }
                break;
            case St::SpecialAuthoritySlashes:
                state = St::SpecialAuthorityIgnoreSlashes;
                if (c == '/' && next_is(p, '/')) ++p;
                else --p;
                break;
            case St::SpecialAuthorityIgnoreSlashes:
                if (c != '/' && c != '\\') {
                    state = St::Authority;
                    --p;
                }
                break;
            case St::Authority:
                if (c == '@') {
                    if (atSignSeen) buf = "%40" + buf;
                    atSignSeen = true;
                    for (unsigned char ch : buf) {
                        if (ch == ':' && !passwordTokenSeen) {
                            passwordTokenSeen = true;
                            continue;
                        }
                        encode(passwordTokenSeen ? url.password : url.username, ch, userinfo_set);
                    }
                    buf.clear();
                } else if (c < 0 || c == '/' || c == '?' || c == '#' || (url.special() && c == '\\')) {
                    if (atSignSeen && buf.empty()) return false;
                    p -= (long long)buf.size() + 1;
                    buf.clear();
                    state = St::Host;
                } else {
                    buf += char(c);
                }
                break;
            case St::Host:
            case St::Hostname:
                if (so != St::None && url.scheme == "file") {
                    --p;
                    state = St::FileHost;
                } else if (c == ':' && !insideBrackets) {
                    if (buf.empty() || so == St::Hostname) return false;
                    auto host = parse_host(buf, !url.special());
                    if (!host) return false;
                    url.hasHost = true;
                    url.host = *host;
                    buf.clear();
                    state = St::Port;
                } else if (c < 0 || c == '/' || c == '?' || c == '#' || (url.special() && c == '\\')) {
                    --p;
                    if (url.special() && buf.empty()) return false;
                    if (so != St::None && buf.empty() && (url.credentials() || url.port >= 0)) return false;
                    auto host = parse_host(buf, !url.special());
                    if (!host) return false;
                    url.hasHost = true;
                    url.host = *host;
                    buf.clear();
                    state = St::PathStart;
                    if (so != St::None) return true;
                } else {
                    if (c == '[') insideBrackets = true;
                    if (c == ']') insideBrackets = false;
                    buf += char(c);
                }
                break;
            case St::Port:
                if (c >= 0 && isdigit_(char(c))) {
                    buf += char(c);
                } else if (c < 0 || c == '/' || c == '?' || c == '#' || (url.special() && c == '\\') || so != St::None) {
                    if (!buf.empty()) {
                        long port = 0;
                        for (char d : buf) {
                            port = port * 10 + (d - '0');
                            if (port > 65535) return false;
                        }
                        url.port = port == default_port(url.scheme) ? -1 : int(port);
                        buf.clear();
                    }
                    if (so != St::None) return true;
                    state = St::PathStart;
                    --p;
                } else {
                    return false;
                }
                break;
            case St::File:
                url.scheme = "file";
                url.hasHost = true;
                url.host.clear();
                if (c == '/' || c == '\\') {
                    state = St::FileSlash;
                } else if (base && base->scheme == "file") {
                    url.hasHost = base->hasHost;
                    url.host = base->host;
                    url.path = base->path;
                    url.hasQuery = base->hasQuery;
                    url.query = base->query;
                    if (c == '?') {
                        start_query(state);
                    } else if (c == '#') {
                        start_fragment(state);
                    } else if (c >= 0) {
                        url.hasQuery = false;
                        url.query.clear();
                        if (!starts_with_drive_letter(from(p))) shorten(url);
                        else url.path.clear();
                        state = St::Path;
                        --p;
                    }
                } else {
                    state = St::Path;
                    --p;
                }
                break;
            case St::FileSlash:
                if (c == '/' || c == '\\') {
                    state = St::FileHost;
                } else {
                    if (base && base->scheme == "file") {
                        url.hasHost = base->hasHost;
                        url.host = base->host;
                        if (!starts_with_drive_letter(from(p)) && !base->path.empty() &&
                            normalized_drive_letter(base->path[0]))
                            url.path.push_back(base->path[0]);
                    }
                    state = St::Path;
                    --p;
                }
                break;
            case St::FileHost:
                if (c < 0 || c == '/' || c == '\\' || c == '?' || c == '#') {
                    --p;
                    if (so == St::None && drive_letter(buf)) {  // (the buffer goes on into the path)
                        state = St::Path;
                    } else if (buf.empty()) {
                        url.hasHost = true;
                        url.host.clear();
                        if (so != St::None) return true;
                        state = St::PathStart;
                    } else {
                        auto host = parse_host(buf, !url.special());
                        if (!host) return false;
                        url.hasHost = true;
                        url.host = *host == "localhost" ? "" : *host;
                        if (so != St::None) return true;
                        buf.clear();
                        state = St::PathStart;
                    }
                } else {
                    buf += char(c);
                }
                break;
            case St::PathStart:
                if (url.special()) {
                    state = St::Path;
                    if (c != '/' && c != '\\') --p;
                } else if (so == St::None && c == '?') {
                    start_query(state);
                } else if (so == St::None && c == '#') {
                    start_fragment(state);
                } else if (c >= 0) {
                    state = St::Path;
                    if (c != '/') --p;
                } else if (so != St::None && !url.hasHost) {
                    url.path.push_back("");
                }
                break;
            case St::Path: {
                bool slash = c == '/' || (url.special() && c == '\\');
                if (c < 0 || slash || (so == St::None && (c == '?' || c == '#'))) {
                    if (double_dot(buf)) {
                        shorten(url);
                        if (!slash) url.path.push_back("");
                    } else if (single_dot(buf) && !slash) {
                        url.path.push_back("");
                    } else if (!single_dot(buf)) {
                        if (url.scheme == "file" && url.path.empty() && drive_letter(buf)) buf[1] = ':';
                        url.path.push_back(buf);
                    }
                    buf.clear();
                    if (c == '?') start_query(state);
                    if (c == '#') start_fragment(state);
                } else {
                    encode(buf, (unsigned char)c, path_set);
                }
                break;
            }
            case St::OpaquePath:
                if (c == '?') {
                    start_query(state);
                } else if (c == '#') {
                    start_fragment(state);
                } else if (c == ' ') {  // (a space just before a query or fragment is encoded, so it is not lost)
                    url.opaquePath += next_is(p, '?') || next_is(p, '#') ? "%20" : " ";
                } else if (c >= 0) {
                    encode(url.opaquePath, (unsigned char)c, c0_set);
                }
                break;
            case St::Query:
                if ((so == St::None && c == '#') || c < 0) {
                    for (unsigned char ch : buf) encode(url.query, ch, url.special() ? special_query_set : query_set);
                    buf.clear();
                    if (c == '#') start_fragment(state);
                } else {
                    buf += char(c);
                }
                break;
            case St::Fragment:
                if (c >= 0) encode(url.fragment, (unsigned char)c, fragment_set);
                break;
            case St::None:
                break;
        }
        if (p >= n) break;
    }
    return true;
}

Rec to_rec(const Url& u) {
    Rec r;
    r.scheme = u.scheme;
    r.username = u.username;
    r.password = u.password;
    r.hasHost = u.hasHost;
    r.host = u.host;
    r.port = u.port.empty() ? -1 : atoi(u.port.c_str());
    r.opaque = u.opaquePath;
    if (u.opaquePath) {
        r.opaquePath = u.path;
    } else {
        for (size_t i = 0; i < u.path.size();) {  // ("/a/b" is the segments a and b; "/" is one empty segment)
            size_t j = u.path.find('/', i + 1);
            r.path.push_back(u.path.substr(i + 1, j == std::string::npos ? std::string::npos : j - i - 1));
            i = j == std::string::npos ? u.path.size() : j;
        }
    }
    r.hasQuery = u.hasQuery;
    r.query = u.query;
    r.hasFragment = u.hasFragment;
    r.fragment = u.fragment;
    return r;
}

Url from_rec(const Rec& r) {
    Url u;
    u.valid = true;
    u.scheme = r.scheme;
    u.special = r.special();
    u.username = r.username;
    u.password = r.password;
    u.hasHost = r.hasHost;
    u.host = r.host;
    u.port = r.port < 0 ? "" : std::to_string(r.port);
    u.opaquePath = r.opaque;
    if (r.opaque) {
        u.path = r.opaquePath;
    } else {
        for (auto& segment : r.path) u.path += "/" + segment;
    }
    u.hasQuery = r.hasQuery;
    u.query = r.query;
    u.hasFragment = r.hasFragment;
    u.fragment = r.fragment;
    return u;
}

}  // namespace

Url Url::parse(std::string_view input, const Url* base) {
    Rec r, b;
    if (base) b = to_rec(*base);
    if (!basic_parse(input, base ? &b : nullptr, r, St::None)) return Url{};
    return from_rec(r);
}

void Url::set(Part part, std::string_view value) {
    Rec r = to_rec(*this);
    std::string v(value);
    switch (part) {
        case Part::Protocol: basic_parse(v + ":", nullptr, r, St::SchemeStart); break;
        case Part::Username:
        case Part::Password:
            if (r.cannotHaveCredentialsOrPort()) return;
            (part == Part::Username ? r.username : r.password) = encode_all(v, userinfo_set);
            break;
        case Part::Host:
        case Part::Hostname:
            if (r.opaque) return;
            basic_parse(v, nullptr, r, part == Part::Host ? St::Host : St::Hostname);
            break;
        case Part::Port:
            if (r.cannotHaveCredentialsOrPort()) return;
            if (v.empty()) r.port = -1;
            else basic_parse(v, nullptr, r, St::Port);
            break;
        case Part::Pathname:
            if (r.opaque) return;
            r.path.clear();
            basic_parse(v, nullptr, r, St::PathStart);
            break;
        case Part::Search:
            r.query.clear();
            r.hasQuery = !v.empty();
            if (!v.empty()) basic_parse(sv(v).substr(v[0] == '?' ? 1 : 0), nullptr, r, St::Query);
            break;
        case Part::Hash:
            r.fragment.clear();
            r.hasFragment = !v.empty();
            if (!v.empty()) basic_parse(sv(v).substr(v[0] == '#' ? 1 : 0), nullptr, r, St::Fragment);
            break;
    }
    *this = from_rec(r);
}

std::string Url::origin() const {
    if (scheme == "blob") {
        Url inner = Url::parse(path);
        return inner.valid && (inner.scheme == "http" || inner.scheme == "https") ? inner.origin() : "null";
    }
    if (scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss" || scheme == "ftp")
        return scheme + "://" + hostport();
    return "null";
}

std::string Url::str(bool withFragment) const {
    std::string r = scheme + ":";
    if (hasHost) {
        r += "//";
        if (!username.empty() || !password.empty()) {
            r += username;
            if (!password.empty()) r += ":" + password;
            r += '@';
        }
        r += hostport();
    } else if (!opaquePath && path.size() > 1 && path[0] == '/' && path[1] == '/') {
        r += "/.";  // (so that the path's empty first segment is not read back as an authority)
    }
    r += path;
    if (hasQuery) r += "?" + query;
    if (withFragment && hasFragment) r += "#" + fragment;
    return r;
}

std::string resolve_url(const std::string& base, std::string_view rel) {
    Url b = Url::parse(base);
    Url u = Url::parse(rel, b.valid ? &b : nullptr);
    if (u.valid) return u.str();
    std::string clean;
    for (char ch : trim(rel))
        if (ch != '\n' && ch != '\r' && ch != '\t') clean += ch;
    return clean;
}

std::string strip_fragment(const std::string& url) {
    size_t h = url.find('#');
    return h == std::string::npos ? url : url.substr(0, h);
}

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string percent_decode(std::string_view s) {
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int a = hexv(s[i + 1]), b = hexv(s[i + 2]);
            if (a >= 0 && b >= 0) {
                r += char(a * 16 + b);
                i += 2;
                continue;
            }
        }
        r += s[i];
    }
    return r;
}

std::string percent_encode_path(std::string_view s) {
    static const char* hx = "0123456789ABCDEF";
    std::string r;
    for (unsigned char c : s) {
        if (c <= 0x20 || c >= 0x7F || c == '"' || c == '<' || c == '>' || c == '`' || c == '{' || c == '}') {
            r += '%';
            r += hx[c >> 4];
            r += hx[c & 15];
        } else {
            r += char(c);
        }
    }
    return r;
}

std::string form_encode(std::string_view s) {
    static const char* hx = "0123456789ABCDEF";
    std::string r;
    for (unsigned char c : s) {
        if (isalnum_(char(c)) || c == '-' || c == '_' || c == '.' || c == '*')
            r += char(c);
        else if (c == ' ')
            r += '+';
        else {
            r += '%';
            r += hx[c >> 4];
            r += hx[c & 15];
        }
    }
    return r;
}

}  // namespace tb
