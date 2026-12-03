#pragma once
#include <unordered_map>

#include "css.h"
#include "dom.h"
#include "layout.h"

#include "script.h"

namespace tb {

struct FetchResult {
    int status = 0;
    std::string body, finalUrl, contentType, error;
    std::string rawHeaders;  // status line and response headers, when FetchOpts::wantHeaders is set
    double ms = 0;
    // Its timing (Fetch's fetch timing info, now_ms() times): when it started, when the last redirect's response came
    // (0: none), when the final response's headers came; the bytes of the final body as they came over the wire (before
    // any content coding was undone), the protocol (an ALPN id), and for each response, redirects too, its URL's origin
    // and its Timing-Allow-Origin header; the final response's Server-Timing headers, combined (Fetch: get).
    double startMs = 0, redirectEndMs = 0, responseStartMs = 0;
    int redirects = 0;
    // (a script request) a response on the way came from another origin than the request's: its response tainting
    // is "cors", or "opaque" for a no-cors request (Fetch 4.1, main fetch)
    bool crossOrigin = false;
    uint64_t encodedBytes = 0;
    std::string protocol, serverTiming;
    std::vector<std::pair<std::string, std::string>> timingHops;
};

struct FetchOpts {
    std::string method = "GET";
    std::string body, contentType;
    std::string referrer;        // URL of the document that initiated the request
    std::string firstPartySite;  // set for subresources: registrable domain of the top-level page
    std::string initiatorSite;   // set for top-level navigations started from page content
    std::string fallbackEncoding;  // (a document) the encoding when it names none: a same-origin parent's (HTML 13.2.3.2)
    bool topLevel = false;
    // (a navigation) the body of a video or audio file is not read: its document shows it in a media element, which
    // fetches it itself
    bool skipMediaBody = false;
    std::vector<std::pair<std::string, std::string>> headers;  // extra request headers (script requests)
    bool wantHeaders = false;                                  // fill FetchResult::rawHeaders
    bool sendOrigin = false;                                   // send Origin even for GET (cross-origin script requests)
    bool forcePreflight = false;  // a cross-origin request is preflighted whatever it is (Fetch's use-CORS-preflight flag)
    // A script request's mode (Fetch 2.2.5): "cors" checks a response from another origin with CORS; "same-origin"
    // fails on reaching another origin; "no-cors" makes no CORS checks (script then sees nothing of such a response)
    enum class Mode : uint8_t { Cors, SameOrigin, NoCors } mode = Mode::Cors;
    bool followRedirects = true;  // false: a redirect is the response (fetch()'s redirect modes "error" and "manual")
    // (the transport's, as it follows redirects: what a streamed response's head tells of them)
    int redirectsSoFar = 0;
    bool crossOriginSoFar = false;
    // Script requests carry their origin through every redirect, for CORS and credential checks in the transport.
    // Empty for resource loads that do not use CORS. "null" is an opaque origin.
    std::string corsOrigin;
    enum class Credentials : uint8_t { Omit, SameOrigin, Include };
    Credentials credentials = Credentials::Include;
    // What the request is for decides its Accept header (Fetch 4.4, step 15): servers answer by it, and some send
    // a page instead of the picture when a picture was not asked for.
    enum class For : uint8_t { Document, Image, Style, Other } purpose = For::Document;
    // Streaming (an EventSource, XMLHttpRequest): the final HTTP response's body is not kept but handed over as it
    // arrives, on the fetching thread: first an empty piece (the head: status, content type, URL, and in rawHeaders
    // the status line and the headers the script may read), then each piece. Returning
    // false stops the reading. A cross-origin response the script may not read streams nothing (fetch() reports the
    // error), and the body of a file: or data: URL comes whole in FetchResult::body.
    std::function<bool(const FetchResult& head, std::string_view piece)> onBody;
};

// Synchronous fetch for http(s) (WinHTTP: TLS via SChannel, HTTP/2, gzip/deflate/brotli), file: and data: URLs.
// Redirects and cookies are handled by the browser itself (see CookieJar), not by WinHTTP.
FetchResult fetch(const std::string& url, const FetchOpts& opts = {});
// WIC: PNG, JPEG, GIF, BMP, ICO, TIFF, WebP. An SVG file is kept as text in out.svgSource, for the UI thread to draw.
bool decode_image(const std::string& bytes, ImageRes& out);
// The bytes decoded (a BOM, the charset the type or a <meta> in the first 2 KB names, else UTF-8 when they are, else
// windows-1252); `encoding`: the name of the encoding (WHATWG Encoding) they were decoded as
std::string bytes_to_utf8(const std::string& body, const std::string& contentType, std::string* encoding = nullptr, const std::string& fallback = {});
std::string file_content_type(const std::string& path);  // by its extension; application/octet-stream when unknown
std::string site_of(const std::string& host);  // approximate registrable domain (eTLD+1)

// Browser-owned cookie store. Third-party cookies are blocked, SameSite is enforced on cross-site
// navigations, and persistent cookies are saved DPAPI-encrypted.
class CookieJar {
public:
    static CookieJar& get();
    void load(const std::wstring& path);  // enables persistence
    void save();
    void clear();
    size_t count();
    // Used by the HTTP layer:
    void store(const struct Url& u, std::string_view setCookie, bool fromScript = false);
    std::string header(const struct Url& u, bool crossSiteNav, bool crossSitePost, bool forScript = false);
};

struct NetEntry {
    std::string url, type, error;
    int status = 0;
    size_t bytes = 0;
    double ms = 0;
    // Resource Timing (when `initiator` is set: its initiatorType): the fetch's timing (now_ms() times, 0 for none;
    // fetchStartMs its post-redirect start, responseEndMs its end), whether the TAO check passed for the document
    // that asked (timingAllowed), whether the response is CORS-same-origin for it (its sizes may be told) and whether
    // its status and type may be (statusExposed), and whether it blocked rendering; its Server-Timing headers when
    // the TAO check passed
    std::string initiator, protocol, mime, serverTiming;  // (mime: the response's Content-Type, as it came)
    double startMs = 0, fetchStartMs = 0, redirectEndMs = 0, responseStartMs = 0, responseEndMs = 0;
    int redirects = 0;
    uint64_t encodedBytes = 0;
    bool timingAllowed = false, corsSameOrigin = false, statusExposed = false, renderBlocking = false;
};
// The entry of a response fetched for a document of `docOrigin` (an origin as Url::origin() writes it), its devtools
// `type` (the response's when it has one), `initiator` its initiatorType ("iframe" and "frame": a navigation) and
// `cors` a request in CORS mode. It has no initiator (no Resource Timing entry: Fetch, report timing) when the URL is
// not HTTP(S); a network error has one, its timing opaque.
NetEntry net_entry(const std::string& url, const FetchResult& f, const std::string& type, const char* initiator,
                   const std::string& docOrigin, bool cors);

// A classic script's request (HTML 4.12.1.1, prepare the script element): with a crossorigin attribute, a CORS
// request from `origin`, which sends credentials to another origin only for "use-credentials"; else one without CORS.
void script_request(FetchOpts& o, const Node* script, const std::string& origin);
// Whether the errors of a classic script so fetched are muted (HTML 8.1.3.2): its response came from another origin
// without CORS (an opaque one), from `url` or, after redirects, from `finalUrl`
bool script_errors_muted(const Node* script, const std::string& url, const std::string& finalUrl, const std::string& origin);

// What the page's own elements ask to be loaded. Both give "" when there is nothing to load.
// An <img>'s picture as the HTML Standard selects it (4.8.4.3): the first <source> of its <picture> whose media
// and type fit, else its own srcset, the candidate whose density best fits one device pixel per CSS pixel, else its
// src. Not resolved. Media conditions and sizes are evaluated for the viewport image_viewport() last set.
std::string image_source(const Node* img);
void image_viewport(float width, float height);
std::string stylesheet_href(const Node* link);    // a <link rel=stylesheet> for the screen: its href; not resolved

// Everything a navigation produces off the UI thread: parsed DOM, parsed stylesheets, decoded images.
struct LoadResult {
    int tabId = 0;
    uint64_t gen = 0;
    std::string url;
    std::unique_ptr<Document> doc;
    std::vector<Sheet> sheets;
    std::vector<std::string> sheetKeys;  // for each sheet: "t:" + the text of its <style>, or "u:" + the URL it was linked from
    std::vector<std::string> sheetTexts;  // for each linked sheet that arrived, its text (for scripts, CSSOM); "" for the others
    std::vector<ImageRes> images;
    std::unordered_map<const Node*, int> imgNode;
    std::vector<NetEntry> net;
    FetchResult docFetch;  // the document's own fetch, without its body (a frame's: its parent's Resource Timing)
    std::string requestedUrl;  // the URL it was asked for (before redirects)
    std::vector<ScriptSource> scripts;  // classic scripts in document order, external ones already fetched
    double tFetch = 0, tParse = 0, tSub = 0;
    uint32_t sandbox = 0;  // the document's sandboxing flags (HTML 7.1.5), set by whoever asked for it
};

// Decides whether a page may run scripts (per-site setting). Null: scripts are allowed everywhere.
extern bool (*script_policy)(const std::string& pageUrl);

// Without `scripting` the document is parsed and loaded as with scripting disabled (HTML 13.2): its noscript content
// is markup, and its scripts are not fetched.
// `given`: the response, when it does not come from the network (a blob: URL's object: its bytes and type)
std::unique_ptr<LoadResult> load_page(const std::string& url, const std::string* presetHtml, const FetchOpts* nav = nullptr, bool scripting = true,
                                      const FetchResult* given = nullptr);

}  // namespace tb
