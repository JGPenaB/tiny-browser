#pragma once
#include "common.h"

namespace tb {

// A URL record as the URL Standard (url.spec.whatwg.org) defines it, made by its basic URL parser. `host` and `path`
// hold their serializations: the host as the host serializer writes it ("" for the empty host, brackets around an
// IPv6 address), the path as the URL path serializer writes it ("/a/b" for a list of segments, or an opaque path).
struct Url {
    std::string scheme, username, password, host, port, path, query, fragment;
    bool valid = false;
    bool special = false;      // http, https, ws, wss, ftp, file
    bool hasHost = false;      // the host is not null (always so for the special schemes but file without one)
    bool opaquePath = false;   // a path that is a string rather than a list of segments (mailto:x, data:...)
    bool hasQuery = false, hasFragment = false;

    // The basic URL parser with no state override; `base` is the URL a relative input resolves against.
    static Url parse(std::string_view input, const Url* base = nullptr);

    // The setters of the URL class (URL Standard 6.1), which parse the value against this URL with a state override.
    enum class Part { Protocol, Username, Password, Host, Hostname, Port, Pathname, Search, Hash };
    void set(Part part, std::string_view value);

    std::string hostport() const { return port.empty() ? host : host + ":" + port; }
    // The serialization of the URL's origin: scheme://host[:port] for http, https, ws, wss and ftp, the origin of the
    // URL inside a blob: URL, and "null" (an opaque origin) for everything else.
    std::string origin() const;
    // The URL serializer; `withFragment` false is its exclude-fragment flag.
    std::string str(bool withFragment = true) const;
};

// `rel` parsed against `base`, serialized; `rel` as written (tabs and newlines removed) when it is not a valid URL.
std::string resolve_url(const std::string& base, std::string_view rel);
std::string strip_fragment(const std::string& url);
std::string percent_decode(std::string_view s);
std::string percent_encode_path(std::string_view s);
std::string form_encode(std::string_view s);

}  // namespace tb
