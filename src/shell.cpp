// Browser shell: window, tabs, address bar, bookmarks bar, forms, password prompts, devtools, input, frame drawing.
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <commctrl.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <psapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <deque>
#include <unordered_set>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>

#include "css.h"
#include "gpu.h"
#include "html.h"
#include "layout.h"
#include "media.h"
#include "anim.h"
#include "net.h"
#include "storage.h"
#include "text.h"
#include "url.h"
#include "js/js.h"
#include "script.h"

using Microsoft::WRL::ComPtr;

namespace tb {

// ---------------------------------------------------------------------------- UA stylesheet
static const char* kUACss = R"CSS(
html,address,blockquote,body,dd,div,dl,dt,fieldset,form,frame,frameset,h1,h2,h3,h4,h5,h6,ol,p,ul,center,dir,hr,menu,pre,
article,aside,footer,header,hgroup,main,nav,section,figure,figcaption,details,summary,legend,search,dialog,optgroup,address,listing,xmp,plaintext{display:block}
head,script,style,title,meta,link,template,base,basefont,datalist,param,noembed,noframes,rp,area,map,source,track,option,math,col,colgroup{display:none}
[hidden]:not([hidden=until-found i]):not(embed){display:none}
embed[hidden]{display:inline;height:0;width:0}
slot{display:contents}
dialog:not([open]),audio:not([controls]),input[type=hidden i]{display:none}
dialog{position:absolute;inset-inline-start:0;inset-inline-end:0;width:fit-content;height:fit-content;margin:auto;border:solid;padding:1em;background-color:Canvas;color:CanvasText}
dialog:modal{position:fixed;overflow:auto;inset-block:0;max-width:calc(100% - 6px - 2em);max-height:calc(100% - 6px - 2em)}
dialog::backdrop{background:rgba(0,0,0,.1)}
[popover]:not(:popover-open):not(dialog[open]){display:none}
dialog:popover-open{display:block}
[popover]{position:fixed;inset:0;width:fit-content;height:fit-content;margin:auto;border:solid;padding:.25em;overflow:auto;color:CanvasText;background-color:Canvas}
::backdrop{position:fixed;inset:0}
::placeholder{color:#757575}
:popover-open::backdrop{position:fixed;inset:0;pointer-events:none!important;background-color:transparent}
video{object-fit:contain}
:not(:root):fullscreen{position:fixed!important;inset:0!important;margin:0!important;box-sizing:border-box!important;min-width:0!important;max-width:none!important;min-height:0!important;max-height:none!important;width:100%!important;height:100%!important;transform:none!important;object-fit:contain}
iframe:fullscreen{border:none!important;padding:0!important}
li{display:list-item}
table{display:table;box-sizing:border-box;border-spacing:2px;border-collapse:separate;text-indent:initial}
table,td,th{border-color:gray}
thead,tbody,tfoot,tr{border-color:inherit}
thead,tbody,tfoot{display:table-row-group}
tr{display:table-row}
table>form,thead>form,tbody>form,tfoot>form,tr>form{display:none!important}
td,th{display:table-cell;padding:1px}
thead,tbody,tfoot,table>tr{vertical-align:middle}
tr,td,th{vertical-align:inherit}
th{font-weight:bold;text-align:center}
details>summary:first-of-type{display:list-item;counter-increment:list-item 0;list-style:disclosure-closed inside}
details[open]>summary:first-of-type{list-style-type:disclosure-open}
caption{display:block;text-align:center}
body{margin:8px}
h1{font-size:2em;margin:.67em 0;font-weight:bold}
h2{font-size:1.5em;margin:.83em 0;font-weight:bold}
h3{font-size:1.17em;margin:1em 0;font-weight:bold}
h4{margin:1.33em 0;font-weight:bold}
h5{font-size:.83em;margin:1.67em 0;font-weight:bold}
h6{font-size:.67em;margin:2.33em 0;font-weight:bold}
p,dl,pre,menu,ol,ul,dir,listing,plaintext,xmp{margin:1em 0}
blockquote,figure{margin:1em 40px}
ul,ol,menu,dir{padding-inline-start:40px}
:is(dir,dl,menu,ol,ul) :is(dir,dl,menu,ol,ul){margin-top:0;margin-bottom:0}
ol{list-style-type:decimal}
ol,ul,menu{counter-reset:list-item}
:is(dir,menu,ol,ul) :is(dir,menu,ul){list-style-type:circle}
:is(dir,menu,ol,ul) :is(dir,menu,ol,ul) :is(dir,menu,ul){list-style-type:square}
dd{margin-inline-start:40px}
[dir]:dir(ltr),bdi:dir(ltr),input[type=tel i]:dir(ltr){direction:ltr}
[dir]:dir(rtl),bdi:dir(rtl){direction:rtl}
address,blockquote,center,div,figure,figcaption,footer,form,header,hr,legend,listing,main,p,plaintext,pre,summary,xmp,article,aside,h1,h2,h3,h4,h5,h6,hgroup,nav,search,section,table,caption,colgroup,col,thead,tbody,tfoot,tr,td,th,dir,dd,dl,dt,menu,ol,ul,li,bdi,output,[dir=ltr i],[dir=rtl i],[dir=auto i]{unicode-bidi:isolate}
bdo,bdo[dir]{unicode-bidi:isolate-override}
input[dir=auto i]:is([type=search i],[type=tel i],[type=url i],[type=email i]),textarea[dir=auto i],pre[dir=auto i]{unicode-bidi:plaintext}
b,strong{font-weight:bolder}
i,em,cite,var,dfn,address{font-style:italic}
pre,code,kbd,samp,tt,listing,xmp,plaintext{font-family:monospace}
pre{white-space:pre}
listing,xmp,plaintext{white-space:pre}
:link{color:#0000ee}
:visited{color:#551a8b}
:link:active,:visited:active{color:#ff0000}
:link,:visited{text-decoration:underline;cursor:pointer}
:focus-visible{outline:auto}
abbr[title],acronym[title]{text-decoration:dotted underline}
q::before{content:open-quote}
q::after{content:close-quote}
nobr wbr{white-space:normal}
u,ins{text-decoration:underline}
s,strike,del{text-decoration:line-through}
hr{margin:.5em auto;border-style:inset;border-width:1px;color:gray;overflow:hidden}
center{text-align:-webkit-center}
small{font-size:smaller}
big{font-size:larger}
sub{vertical-align:sub;font-size:smaller;line-height:normal}
sup{vertical-align:super;font-size:smaller;line-height:normal}
mark{background-color:yellow;color:black}
::target-text{background-color:Mark;color:MarkText}
nobr{white-space:nowrap}
input,button,select,textarea{display:inline-block;font-family:Arial;font-size:13.33px;color:#000;font-weight:400;font-style:normal;
  letter-spacing:initial;word-spacing:initial;line-height:initial;text-transform:initial;text-indent:initial;text-shadow:initial}
input,select,textarea{text-align:initial}
input,select,textarea{border:1px solid #767676;padding:1px 4px;background-color:#fff}
textarea{white-space:pre-wrap;padding:2px}
select{padding:1px 2px}
button,input[type=submit],input[type=button],input[type=reset],input[type=image]{border:1px solid #767676;padding:1px 6px;background-color:#efefef;text-align:center}
input[type=file]{border:0;padding:0;background-color:transparent;text-align:start;white-space:pre}
input[type=file]::file-selector-button{border:1px solid #767676;padding:1px 6px;background-color:#efefef;color:#000;margin-inline-end:4px}
input[type=checkbox],input[type=radio]{border-style:none;padding:0;background-color:transparent;box-sizing:border-box}
button,input[type=submit],input[type=button],input[type=reset]{box-sizing:border-box}
fieldset{margin:0 2px;padding:.35em .75em .625em;border:2px groove #c0c0c0}
legend{padding:0 2px}
iframe{border:2px inset #ccc}
)CSS";

static const Sheet& quirks_sheet() {
    static Sheet s = parse_sheet("table{font-weight:initial;font-style:initial;font-variant:initial;font-size:initial;line-height:initial;"
                                 "white-space:initial;text-align:initial}");
    return s;
}

static const Sheet& ua_sheet() {
    static Sheet s = parse_sheet(kUACss);
    return s;
}
// An SVG file used as a picture (an img, a CSS image): its document is parsed and styled on its own and drawn at its
// natural size, which its width and height attributes give, or else the largest box of its viewBox's ratio that fits
// 300 by 150 (CSS Images 3, 5.3: the default object size). Its scripts do not run and it loads nothing.
// vw and vh are the page's viewport, which the style engine keeps for the page's own lengths.
static void finishSvgPicture(ImageRes& im, float vw, float vh) {
    if (im.svgSource.empty()) return;
    std::string text = std::move(im.svgSource);
    im.svgSource.clear();
    std::unique_ptr<Document> doc = parse_html(text, im.url);  // the HTML parser reads an svg element's content as SVG
    const Node* root = nullptr;
    std::vector<const Node*> styles;
    for (std::vector<const Node*> st{doc->root.get()}; !st.empty();) {
        const Node* n = st.back();
        st.pop_back();
        if (n->type == Node::T::Element && n->name == "svg" && n->ns == 1 && !root) root = n;
        if (n->type == Node::T::Element && n->name == "style") styles.push_back(n);
        for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
    }
    if (!root) return;
    auto absolute = [&](const char* name) -> float {  // a width or height in px; 0 for none, or a percentage
        const std::string* v = root->attr(name);
        if (!v) return 0;
        char* end = nullptr;
        float x = std::strtof(v->c_str(), &end);
        std::string unit = lower(trim(std::string_view(end)));
        static const std::pair<const char*, float> units[] = {{"", 1.f},  {"px", 1.f}, {"pt", 4.f / 3}, {"pc", 16.f}, {"in", 96.f},
                                                              {"cm", 96 / 2.54f}, {"mm", 96 / 25.4f}, {"em", 16.f}, {"rem", 16.f}, {"ex", 8.f}};
        for (auto& [name, k] : units)
            if (end != v->c_str() && unit == name && std::isfinite(x)) return std::max(0.f, x * k);
        return 0;
    };
    float w = absolute("width"), h = absolute("height"), ratio = svg_aspect(root);
    if (w <= 0 && h > 0) w = ratio > 0 ? h * ratio : 300;
    if (h <= 0 && w > 0) h = ratio > 0 ? w / ratio : 150;
    if (w <= 0 && h <= 0) {  // the default object size, 300 by 150, with the viewBox's ratio fitted inside
        w = 300, h = 150;
        if (ratio > 2) h = 300 / ratio;
        else if (ratio > 0) w = 150 * ratio;
    }
    int pw = (int)std::lround(std::min(w, 4096.f)), ph = (int)std::lround(std::min(h, 4096.f));
    if (pw <= 0 || ph <= 0) return;

    std::vector<Sheet> sheets;
    sheets.reserve(styles.size());
    StyleEngine se;
    se.add(&ua_sheet(), true);
    for (const Node* s : styles) se.add(&sheets.emplace_back(parse_sheet(text_content(s), im.url)), false);
    se.compute(*doc, vw, vh);
    std::vector<SvgShape> shapes;
    SvgImage img = svg_build(root, doc.get(), shapes);

    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1RenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateBitmap(pw, ph, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)) ||
        FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())) ||
        FAILED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                                     D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &rt)) ||
        FAILED(rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &brush)))
        return;
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    svg_paint(rt.Get(), brush.Get(), img, shapes, 0, 0, (float)pw, (float)ph);
    if (FAILED(rt->EndDraw())) return;
    std::vector<uint8_t> px((size_t)pw * ph * 4);
    if (FAILED(bitmap->CopyPixels(nullptr, pw * 4, (UINT)px.size(), px.data()))) return;
    im.px = std::move(px);
    im.w = pw;
    im.h = ph;
}

// Scripting is enabled in every browsing context here (HTML 8.1.3.1), whether or not the page has scripts: the parser
// reads <noscript> as raw text, and the element is not rendered
static const Sheet& scripting_sheet() {
    static Sheet s = parse_sheet("noscript{display:none!important}");
    return s;
}

constexpr UINT WM_APP_LOADED = WM_APP + 1;
constexpr UINT WM_APP_SCRIPT = WM_APP + 2;  // a worker thread has results for a page script
constexpr UINT WM_APP_CLOSE_TAB = WM_APP + 3;  // a script closed its window (wparam: the tab's id)
constexpr float kTabH = 38, kToolH = 44, kBmH = 30, kMenuH = 28, kDevW = 500, kSbW = 10, kLine = 18, kInfoH = 42, kRowH = 22;

static inline D2D1_COLOR_F hexc(uint32_t v, float a = 1) { return D2D1::ColorF(v, a); }
static inline D2D1_COLOR_F colf(const Color& c) { return D2D1::ColorF(c.r, c.g, c.b, c.a); }

struct RectF {
    float l = 0, t = 0, r = 0, b = 0;
    bool hit(float x, float y) const { return x >= l && x < r && y >= t && y < b; }
    D2D1_RECT_F d() const { return D2D1::RectF(l, t, r, b); }
    float w() const { return r - l; }
    float h() const { return b - t; }
};

struct DevLine {
    int depth;
    std::wstring text;
    Node* node;
    uint8_t kind;  // 0 element, 1 text, 2 comment
};

// Style sheets and pictures a page asks for after it was loaded (a script added them, or they sit in a shadow
// tree) are fetched on threads of their own. A thread leaves what it got here; the UI thread takes it from here.
struct LateLoads {
    struct Done {
        std::string url;
        bool image = false, ok = false;
        bool font = false;
        std::string fontBytes;
        ImageRes picture;
        std::unique_ptr<Sheet> sheet;
        std::string sheetText;
        NetEntry net;
    };
    std::mutex lock;
    std::vector<Done> done;
    std::atomic<int> inFlight{0};
};

// A boundary point of the selection (DOM 5.1): a node and an offset, the node kept as the child indexes that lead
// to it from the document (kShadowStep: the shadow root of the node before), so that a change to the tree cannot
// leave it on a node that is gone
constexpr uint32_t kShadowStep = 0xFFFFFFFF;
struct SelPos {
    std::vector<uint32_t> path;
    uint32_t off = 0;
};

struct Page {
    std::string url;
    // Text directives (URL Fragment Text Directives): what the URL's fragment directive asked for, until the page is
    // scrolled to it, and the ranges found, painted as ::target-text until the user clicks
    std::string textDirectives;
    struct TargetText {
        const Node* start;
        uint32_t startOff;
        const Node* end;
        uint32_t endOff;
    };
    std::vector<TargetText> targetText;
    std::unique_ptr<Document> doc;
    // its selection (Selection API 2): anchor and focus
    bool hasSelection = false;
    // Lazy loading (HTML 2.5.7): the part of the page in view as of the last check, and how many pictures and frames
    // with loading=lazy wait for it to come near them
    float viewTop = 0, viewH = 0;
    int lazyWaiting = 0;
    bool scripted = false;  // its scripts were run, so its script host fires its load event
    SelPos selAnchor, selFocus;
    uint32_t sandbox = 0;  // its active sandboxing flags (HTML 7.1.5): SB_ bits, fixed when it was made
    // Parsed style sheets by what they are made from: "t:" + the text of a <style> (or of a sheet a script
    // adopted), "u:" + the URL of a linked sheet. A linked sheet that is still on its way has a null entry.
    std::unordered_map<std::string, std::unique_ptr<Sheet>> sheetCache;
    std::vector<ImageRes> images;
    std::unordered_map<const Node*, int> imgNode;
    std::unordered_map<std::string, int> imgByUrl;  // every picture asked for: its place in `images`, -1 while on its way
    std::shared_ptr<LateLoads> late = std::make_shared<LateLoads>();
    // waiting for a fetch thread: a URL, what it is (0 sheet, 1 picture, 2 font) and its Resource Timing initiatorType
    struct LateRequest {
        std::string url;
        uint8_t kind;
        const char* initiator;
    };
    std::deque<LateRequest> lateQueue;
    std::string originText;  // the document's origin as Url::origin() writes it ("null": opaque)
    int docStatus = 0;       // its response's status
    std::string docServerTiming;  // and its Server-Timing headers
    // Paint Timing: when the document first had a paintable element, and a contentful one (now_ms(), -1 not yet),
    // kept for its script host, which may come later
    double paintMs[2] = {-1, -1};
    // Web fonts (CSS Fonts 4, 4): each @font-face family by its CSS name in lower case, the name its faces have in the
    // text system, the families each font file is for, and how many faces have come
    std::unordered_map<std::string, std::wstring> webFamilies;
    std::unordered_map<std::string, std::vector<std::wstring>> fontFamiliesOf;
    int webFontsLoaded = 0;
    int fontScope = 0;  // what tells this page's font names from another's
    std::vector<Node*> animatedNodes;  // the elements with animations or transitions, from the last styling
    double animStyledAt = -1;          // the animation clock when they were last styled again for it
    std::deque<MediaQuery> mediaAttrs;  // the media attributes of the sheets the style engine has: it points into them
    bool animEventsPending = false;    // some of them have events still to come
    std::unordered_set<std::string> fontRequested;
    std::unordered_map<std::string, std::vector<Node*>> waiting;  // the elements to tell when a late resource arrives
    std::vector<std::pair<Node*, bool>> lateEvents;               // load (true) or error events owed to elements
    // The sheet that each connected stylesheet <link> has asked for. Each one is owed a load or error event for
    // its URL, also when the sheet was already here or on its way for another link (HTML 4.6.7, 4.2.4).
    std::unordered_map<Node*, std::string> linkSheetUrl;
    StyleEngine styles;  // kept from one restyle to the next for its rule index
    // the sheet of each <style> element as of the last restyle, and the text it was made from: unchanged text needs
    // neither a lookup by the whole text nor a parse
    std::unordered_map<const Node*, std::pair<std::string, Sheet*>> styleElementSheets;
    // the sheet of each text that scripts adopted (ScriptHost::adoptedStyles), kept with the text that keys it
    std::unordered_map<const std::string*, std::pair<std::shared_ptr<const std::string>, Sheet*>> adoptedSheets;
    std::unordered_map<std::string, std::string> sheetSource;  // the text of each linked sheet that arrived, by URL
    // The sheets of <style> and <link> elements as scripts changed them (CSSOM), parsed once for each text
    struct EditedSheet {
        std::string text;
        std::unique_ptr<Sheet> sheet;
    };
    std::unordered_map<const Node*, EditedSheet> editedSheets;
    std::unordered_set<std::string> sheetFailed;  // the linked sheets that did not arrive
    std::function<void()> wake;                                   // any thread: asks the UI thread to look at `late`
    int lateCount = 0;
    std::vector<NetEntry> net;
    LayoutOut lo;
    float layoutW = -1;
    bool scrollDirty = false;  // an element was scrolled: lay out again, with the styles as they are
    bool hasMedia = false;
    size_t rules = 0;
    double tFetch = 0, tParse = 0, tSub = 0, tStyle = 0, tLayout = 0;
    std::vector<DevLine> devLines;
    int formGen = 0;                                 // counts the times a control was checked or unchecked
    // The user actions the selectors of the page can see (Selectors 4, 10): set for the page in front only.
    std::vector<const Node*> hoverChain, activeChain;
    Node* pointerOver = nullptr;  // what the page's pointer events last saw the pointer over (removed nodes stay valid)
    uint8_t userActions = 0;  // StyleEngine::userActions() of the last restyle: the state the rules look at
    UserState styled;         // the state that restyle computed the styles with
    int styledFormGen = 0;
    bool styledFocusEmpty = false;
    std::string styledUrl;
    bool domDirty = false;                            // scripts changed the tree since the devtools view was built
    std::unique_ptr<ScriptHost::Client> sclient;      // declared before `script` so it outlives it
    std::unique_ptr<ScriptHost> script;               // null for pages without scripts
};

// One entry of a tab's session history (HTML 7.4.1).
struct HistEntry {
    std::string url;
    int doc = 0;       // entries with the same number belong to one document: going between them loads nothing
    float scroll = 0;  // how far the page was scrolled when the entry was left
};

struct Tab {
    int id = 0;
    std::vector<HistEntry> hist;
    int hi = -1;
    int docCount = 0;    // documents loaded in this tab so far: the next one's number
    int traverseBy = 0;  // history.go(delta) asked for by script; done once the script has returned
    std::unique_ptr<Page> page;
    std::wstring title = L"New Tab";
    std::wstring addr;
    bool loading = false;
    uint64_t gen = 0;
    float scroll = 0;
    float scrollSeen = 0;    // the scroll offset the page's scripts have been told about
    float viewSeenW = 0, viewSeenH = 0;  // the viewport size they have been told about
    std::string refreshUrl;  // pending <meta http-equiv=refresh>
    float refreshDelay = 0;
    uint64_t refreshGen = 0;
    int refreshCount = 0;
    double scriptDue = -1;  // when the page's script timers next need service (-1: nothing scheduled)
    bool navPending = false, navReplace = false;
    Node* submitForm = nullptr;  // form a script asked to submit
    Node* pickFor = nullptr;     // a file or color input whose picker a script opened; shown once it has returned
    Node* submitBy = nullptr;
    std::string navRequest;  // navigation asked for by script; done once the script has returned
    std::string navSource;   // the URL of the document that asked for it, when that was another window's
    bool shownSeen = true;   // whether its document was last told it is shown (visibilitychange)
    double navStartMs = -1;  // when its navigation started (now_ms()), and of what type: 0 navigate, 1 reload, 2 back or
    int navType = 0, nextNavType = 0;  // forward (nextNavType: what the next one is, set before it starts)
    double unloadStartMs = -1, unloadEndMs = -1;  // the unload event of the document before, when of the same origin
    std::vector<std::string> jsUrls;  // javascript: URLs navigated to by script, to run in turn when it has returned
    // A nested browsing context (HTML 7.3.1): the tab of an iframe's document. It is not among the window's tabs but
    // belongs to its parent's page, and is laid out in the iframe's content box.
    Tab* parent = nullptr;
    Node* frameElement = nullptr;
    bool lazyFrames = false;  // (frames of its page with loading=lazy wait for the view to come near)
    float frameW = 300, frameH = 150;
    std::string frameSrc, srcdoc;  // what it was asked to load: a URL, or the iframe's srcdoc as about:srcdoc
    std::string windowName;        // its browsing context's name (window.name), kept across its documents
    bool frameLoadPending = false;  // to load at the next safe point (never from inside layout)
    bool containerLoadOwed = false; // its iframe's load event steps, to run once its document has completely loaded
    // Resource Timing of a frame's documents: whether the load under way was asked for by its container (only those
    // are the parent's resources: HTML, create navigation params by fetching), and an iframe's pending resource-timing
    // start time (now_ms(), -1 none) and URL, for the entry its load event steps make when no other was (HTML 4.8.5)
    bool containerNav = false, nextContainerNav = false;
    double timingStartMs = -1;
    std::string timingUrl;
    std::unordered_map<const Node*, std::unique_ptr<Tab>> frames;  // the frames of this tab's page, by iframe
    // A frame whose iframe left the document (HTML 4.8.5, destroy a child navigable): out of its parent's frames, so
    // nothing of it runs any more and an iframe put back gets a new one, and kept in its parent's discardedFrames
    // until no script runs (one of its own may be on the stack)
    bool discarded = false;
    std::vector<std::unique_ptr<Tab>> discardedFrames;
    struct Message {
        std::string data, origin, targetOrigin;
        int source = 0;
    };
    std::vector<Message> inbox;  // messages from other windows, delivered as tasks (HTML 9.3.3)
    struct StorageNote {  // a storage event to fire, as a task (HTML 12.2.1.5)
        bool local;
        std::optional<std::u16string> key, oldValue, newValue;
        std::string url, origin;
    };
    std::vector<StorageNote> storageNotes;
    // its window's last activation timestamp (HTML 6.4.1), in now_ms() time: +infinity never, -infinity consumed
    double activatedAt = std::numeric_limits<double>::infinity();
    int openerId = 0;            // (top-level) the window whose script or link opened it, 0 when none or let go
    bool scriptOpened = false;   // opened by window.open or a link's target: its scripts may close it
};

// [x, y, width, height, ...] in the page's coordinates of some of a text node's characters, a line's words together
static void pageTextRects(Page& page, const Node* text, uint32_t from, uint32_t to, std::vector<float>& out) {
    Page* p = &page;
    for (const DItem& d : p->lo.items) {
        if (d.k != DItem::K::Text || !d.tl || !d.pieceCount || d.pieceFirst + d.pieceCount > p->lo.textPieces.size()) continue;
        const TextPiece* pc = p->lo.textPieces.data() + d.pieceFirst;
        for (uint32_t k = 0; k + 1 < d.pieceCount; ++k) {
            if (pc[k].node != text) continue;
            uint32_t len = pc[k + 1].at - pc[k].at, lo = std::max(from, pc[k].off), hi = std::min(to, pc[k].off + len);
            // (a collapsed range: the caret's place, zero wide)
            if (hi < lo || (hi == lo && !(from == to && from >= pc[k].off && from <= pc[k].off + len))) continue;
            UINT32 n = 0;
            d.tl->HitTestTextRange(pc[k].at + (lo - pc[k].off), hi - lo, 0, 0, nullptr, 0, &n);
            std::vector<DWRITE_HIT_TEST_METRICS> m(n ? n : 1);
            if (hi == lo) {
                float px = 0, py = 0;
                if (FAILED(d.tl->HitTestTextPosition(pc[k].at + (lo - pc[k].off), FALSE, &px, &py, &m[0]))) continue;
                m[0].left = px, m[0].width = 0, n = 1;
            } else if (!n || FAILED(d.tl->HitTestTextRange(pc[k].at + (lo - pc[k].off), hi - lo, 0, 0, m.data(), n, &n))) continue;
            for (UINT32 i = 0; i < n; ++i) {
                float x = d.x + m[i].left, y = d.y + m[i].top;
                // (the words of one line, laid out one by one, make one box, as other browsers give it)
                size_t last = out.size() >= 4 ? out.size() - 4 : SIZE_MAX;
                if (last != SIZE_MAX && std::fabs(out[last + 1] - y) < 0.5f && std::fabs(out[last + 3] - m[i].height) < 0.5f &&
                    x >= out[last] - 0.5f && x <= out[last] + out[last + 2] + 0.5f)
                    out[last + 2] = std::max(out[last + 2], x + m[i].width - out[last]);
                else
                    out.insert(out.end(), {x, y, m[i].width, m[i].height});
            }
            if (from == to) return;
        }
    }
}

struct PendingSave {
    std::string origin, user, pass;
    bool update = false;
};

static std::string collapse(const std::string& s) {
    std::string out;
    bool sp = false;
    for (char ch : s) {
        if (isws(ch)) {
            sp = !out.empty();
            continue;
        }
        if (sp) out += ' ';
        sp = false;
        out += ch;
    }
    return out;
}

static Node* form_of(Node* n) { return n->is("form") ? n : form_owner(n); }

// Depth-first, document-order traversal of the element subtree under `root` (excluding root).
template <class F>
static void for_each_element(Node* root, F&& fn) {
    std::vector<Node*> st;
    for (auto it = root->kids.rbegin(); it != root->kids.rend(); ++it) st.push_back(it->get());
    while (!st.empty()) {
        Node* n = st.back();
        st.pop_back();
        if (n->type != Node::T::Element) continue;
        if (!fn(n)) return;
        for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
    }
}

// The elements whose form owner is `form` (HTML 4.10.17.3), in tree order: they may be outside it (the form attribute),
// and a form nested by script owns its own
template <class F>
static void for_each_form_element(Node* form, F&& fn) {
    Node* root = form;
    while (root->parent) root = root->parent;
    for_each_element(root, [&](Node* e) { return form_owner(e) != form || fn(e); });
}

class App : public WidgetPainter {
public:
    HWND hwnd = nullptr;
    // A page element is fullscreen (Fullscreen 4): the window covers its monitor without a frame, and the tabs,
    // toolbar and bookmarks go away until the page leaves fullscreen or the user presses Esc
    bool pageFullscreen = false;
    WINDOWPLACEMENT windowedPlacement{sizeof(WINDOWPLACEMENT)};
    LONG windowedStyle = 0;
    void setPageFullscreen(bool on) {
        if (on == pageFullscreen) return;
        pageFullscreen = on;
        if (hwnd && IsWindowVisible(hwnd)) {
            if (on) {
                GetWindowPlacement(hwnd, &windowedPlacement);
                windowedStyle = GetWindowLongW(hwnd, GWL_STYLE);
                MONITORINFO mi{sizeof(MONITORINFO)};
                GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
                SetWindowLongW(hwnd, GWL_STYLE, windowedStyle & ~WS_OVERLAPPEDWINDOW);
                SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                             mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            } else {
                SetWindowLongW(hwnd, GWL_STYLE, windowedStyle);
                SetWindowPlacement(hwnd, &windowedPlacement);
                SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            }
        }
        for (auto& t : tabs)
            if (t->page) t->page->layoutW = -1;
        invalidate();
    }
    bool headless = false;
    Gpu gpu;
    TextSystem ts;
    Bookmarks bm;
    PasswordVault vault{app_data_dir() + L"\\passwords.dat"};
    std::vector<std::unique_ptr<Tab>> tabs;
    int active = 0, nextId = 1;
    bool windowActive = true, minimized = false;  // the window has the system focus; it is minimized
    // Web Storage (HTML 12.2): the local storage areas by origin (kept on disk, but for a headless run's), and the
    // session ones by top-level tab and origin
    std::map<std::string, std::shared_ptr<StorageArea>> localAreas;
    std::map<std::pair<int, std::string>, std::shared_ptr<StorageArea>> sessionAreas;
    float W = 1280, H = 860, scale = 1;

    // The address bar's text field: its text, the caret, and the other end of the selection (the anchor: the caret's
    // place when nothing is selected). A press drags a selection out; a press that focuses it and does not drag selects
    // all of it, a double press a word, a triple press all.
    bool addrFocus = false;
    std::wstring addrText;
    size_t caret = 0, addrAnchor = 0;
    bool addrDragging = false, addrFocusing = false;
    int addrPresses = 0;
    double addrPressAt = 0;
    float addrPressX = 0;

    // Focused form control in the active page.
    Node* focus = nullptr;
    bool focusFromKey = false;  // the focus was moved with the keyboard: :focus-visible
    size_t fCaret = 0, fAnchor = 0;
    float fScroll = 0, fScrollY = 0;  // how far its text is scrolled: an input's to the left, a textarea's up
    bool fieldDragging = false;       // a press in it is dragging a selection out (selTabId is its tab)
    // Up and Down in a textarea keep to the x the first of them started from, while the caret is where they left it
    float fGoalX = 0;
    size_t fGoalAt = SIZE_MAX;
    // The focused text control's undo history: each step its value and selection before, and its value and caret
    // after. Typing goes on in the step before, while nothing moved the caret meanwhile, as other engines do it: a
    // character or line break typed in any typing step, a character deleted in one that began deleting that way (a
    // word deleted begins a step of its own). The history is the control's while it has the focus.
    enum FieldTyping { NotTyping, Inserting, DeletingBack, DeletingForward };
    struct FieldStep {
        std::wstring before, after;
        size_t anchorBefore = 0, caretBefore = 0, caretAfter = 0;
        FieldTyping typing = NotTyping;  // (none once closed)
    };
    std::vector<FieldStep> fieldUndo, fieldRedo;
    int popup = -1;  // widget index of the open <select> list
    int popupScroll = 0;
    bool hoverText = false;
    std::string hoverCursor = "default";  // the page's cursor under the pointer (cursorAt)
    std::optional<PendingSave> pendSave;
    Page* paintPage = nullptr;
    Tab* paintTab = nullptr;  // the tab whose page is being painted, and its paint generation
    uint64_t paintGen = 0;

    bool devOpen = false;
    int devTab = 0;
    float devScroll = 0;

    // Devtools console: one JavaScript engine for the browser until pages get their own (milestone 4).
    struct ConLine {
        int kind;  // 0 log, 1 info, 2 warning, 3 error, 4 what you typed, 5 result
        std::wstring text;
    };
    std::unique_ptr<js::Vm> conVm;
    std::vector<ConLine> conLines;
    std::wstring conInput;
    size_t conCaret = 0;
    bool conFocus = false;
    std::vector<std::wstring> conHist;
    int conHistPos = -1;
    Node* devHover = nullptr;
    Node* devSel = nullptr;

    Node* hoverLink = nullptr;
    std::string hoverHref;
    bool dragSb = false;
    // A left-button press on a page, which the release completes with a click (UI Events 3.5)
    struct Press {
        bool down = false, ctrl = false;
        bool mouseEvents = true;  // pointerdown was not cancelled: mousedown and mouseup go out too (Pointer Events 11)
        Node* target = nullptr;
    } press;
    float dragOff = 0;
    std::vector<std::pair<RectF, int>> chips;
    // The rows at the top of the window, top to bottom, as the user arranged them (about:settings, the View menu):
    // the tab strip and the address bar are always there, the menu bar and the bookmarks bar when shown. They are
    // kept in %APPDATA%\TinyBrowser\settings.txt; headless runs keep the default unless --rows says otherwise.
    enum class Row : uint8_t { Tabs, Address, Menu, Bookmarks };
    std::vector<Row> rows{Row::Tabs, Row::Address, Row::Bookmarks};
    std::vector<std::pair<RectF, int>> menuTitles;  // where the menu bar's titles were last painted
    int menuOpen = -1;                             // the title whose menu is open

    ComPtr<IDWriteTextFormat> fUi, fUiC, fIcon, fIconS, fMono, fSmall, fBold;
    ComPtr<ID2D1SolidColorBrush> brush;
    uint64_t brushGen = 0;
    double lastFrameMs = 0;

    ~App() {
        if (pendSave) secure_wipe(pendSave->pass);
    }

    // ------------------------------------------------------------------ setup
    void initFormats() {
        auto* f = ts.factory();
        auto mkf = [&](const wchar_t* fam, float size, DWRITE_FONT_WEIGHT w, bool center, ComPtr<IDWriteTextFormat>& out) {
            f->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &out);
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            if (center) out->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            ComPtr<IDWriteInlineObject> ell;
            f->CreateEllipsisTrimmingSign(out.Get(), &ell);
            out->SetTrimming(&tr, ell.Get());
        };
        mkf(L"Segoe UI", 12.5f, DWRITE_FONT_WEIGHT_NORMAL, false, fUi);
        mkf(L"Segoe UI", 12.5f, DWRITE_FONT_WEIGHT_NORMAL, true, fUiC);
        mkf(L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL, false, fSmall);
        mkf(L"Segoe UI", 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false, fBold);
        mkf(L"Segoe MDL2 Assets", 14.f, DWRITE_FONT_WEIGHT_NORMAL, true, fIcon);
        mkf(L"Segoe MDL2 Assets", 9.f, DWRITE_FONT_WEIGHT_NORMAL, true, fIconS);
        mkf(L"Consolas", 12.f, DWRITE_FONT_WEIGHT_NORMAL, false, fMono);
    }

    // While input is routed into a frame (FrameRoute below), that frame stands for the tab in front, and its iframe's
    // content box for the page area
    Tab* routeTab = nullptr;
    RectF routeRect;
    Tab* cur() {
        if (routeTab) return routeTab;
        return (active >= 0 && active < (int)tabs.size()) ? tabs[active].get() : nullptr;
    }
    // Every tab under t (t first, then its frames' tabs, as deep as they go)
    static void eachTab(Tab& t, const std::function<void(Tab&)>& fn) {
        fn(t);
        for (auto& [node, f] : t.frames) eachTab(*f, fn);
    }
    Tab* findTab(int id) {
        Tab* found = nullptr;
        for (auto& t : tabs)
            eachTab(*t, [&](Tab& x) {
                if (x.id == id) found = &x;
            });
        return found;
    }
    // The size of the viewport a tab's page is laid out in: the window's content area, or its iframe's content box
    float viewW(const Tab& t) const { return t.parent ? t.frameW : viewportW(); }
    float viewH(const Tab& t) const { return t.parent ? t.frameH : contentRect().h(); }
    Page* curPage() {
        Tab* t = cur();
        return t ? t->page.get() : nullptr;
    }
    void invalidate() {
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
    }
    void resetHover() {
        devHover = devSel = hoverLink = nullptr;
        hoverHref.clear();
        devScroll = 0;
        focus = nullptr;
        popup = -1;
        hoverText = false;
    }

    // ------------------------------------------------------------------ geometry
    static float rowHeight(Row r) { return r == Row::Tabs ? kTabH : r == Row::Address ? kToolH : r == Row::Menu ? kMenuH : kBmH; }
    bool shows(Row r) const { return std::find(rows.begin(), rows.end(), r) != rows.end(); }
    float rowTop(Row r) const {
        float y = 0;
        for (Row x : rows) {
            if (x == r) return y;
            y += rowHeight(x);
        }
        return -1e4f;  // not shown: nothing there can be hit
    }
    bool inRow(Row r, float y) const { return shows(r) && y >= rowTop(r) && y < rowTop(r) + rowHeight(r); }
    float chromeH() const {
        float h = 0;
        for (Row r : rows) h += rowHeight(r);
        return pageFullscreen ? 0 : h;
    }
    RectF contentRect() const {
        if (routeTab) return routeRect;
        return {0, chromeH(), W - (devOpen ? kDevW : 0), H};
    }
    float tabW() const {
        float n = (float)std::max<size_t>(1, tabs.size());
        return std::min(240.f, std::max(60.f, (W - 60) / n));
    }
    RectF tabRect(int i) const {
        float w = tabW(), l = 8 + i * w, y = rowTop(Row::Tabs);
        return {l, y + 6, l + w, y + kTabH};
    }
    RectF tabClose(int i) const {
        RectF r = tabRect(i);
        return {r.r - 28, r.t + 6, r.r - 8, r.b - 6};
    }
    RectF newTabRect() const {
        float l = 8 + tabs.size() * tabW() + 4, y = rowTop(Row::Tabs);
        return {l, y + 8, l + 28, y + kTabH - 2};
    }
    RectF btn(int i) const {
        float l = 8 + i * 34.f, y = rowTop(Row::Address);
        return {l, y + 6, l + 32, y + kToolH - 6};
    }
    RectF rbtn(int i) const {  // from the right
        float r = W - 8 - i * 34.f, y = rowTop(Row::Address);
        return {r - 32, y + 6, r, y + kToolH - 6};
    }
    RectF addrRect() const {
        float y = rowTop(Row::Address);
        return {8 + 3 * 34.f + 6, y + 6, W - 8 - 3 * 34.f - 6, y + kToolH - 6};
    }

    // ------------------------------------------------------------------ the arrangement of the rows
    static const char* rowName(Row r) { return r == Row::Tabs ? "tabs" : r == Row::Address ? "address" : r == Row::Menu ? "menu" : "bookmarks"; }
    static const char* rowLabel(Row r) { return r == Row::Tabs ? "Tabs" : r == Row::Address ? "Address bar" : r == Row::Menu ? "Menu bar" : "Bookmarks bar"; }
    static bool rowNamed(std::string_view name, Row& out) {
        for (Row r : {Row::Tabs, Row::Address, Row::Menu, Row::Bookmarks})
            if (name == rowName(r)) {
                out = r;
                return true;
            }
        return false;
    }
    static constexpr const char* kDefaultRows = "tabs,address,bookmarks";
    static constexpr const char* kClassicRows = "address,menu,tabs";  // address bar on top, menu bar, tabs last
    // Takes a list such as "address,menu,tabs". Nothing changes unless it names each row at most once and has the
    // tab strip and the address bar.
    bool setRows(std::string_view list) {
        std::vector<Row> next;
        while (!list.empty()) {
            size_t comma = list.find(',');
            Row r;
            if (!rowNamed(trim(list.substr(0, comma)), r) || std::find(next.begin(), next.end(), r) != next.end()) return false;
            next.push_back(r);
            list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
        }
        if (std::find(next.begin(), next.end(), Row::Tabs) == next.end() || std::find(next.begin(), next.end(), Row::Address) == next.end()) return false;
        rows = std::move(next);
        return true;
    }
    std::string rowsText() const {
        std::string out;
        for (Row r : rows) out += (out.empty() ? "" : ",") + std::string(rowName(r));
        return out;
    }
    // A row that is shown again goes under the address bar; the user can move it from there
    void showRow(Row r) {
        if (shows(r)) return;
        auto at = std::find(rows.begin(), rows.end(), Row::Address);
        rows.insert(at + 1, r);
    }
    void toggleRow(Row r) {
        if (r == Row::Tabs || r == Row::Address) return;
        if (shows(r)) rows.erase(std::find(rows.begin(), rows.end(), r));
        else showRow(r);
        rowsChanged();
    }
    std::wstring settingsPath() const { return app_data_dir() + L"\\settings.txt"; }
    void loadSettings() {
        std::string text;
        if (!read_file(settingsPath(), text)) return;
        for (std::string_view rest = text; !rest.empty();) {
            size_t nl = rest.find('\n');
            std::string_view line = trim(rest.substr(0, nl));
            if (line.rfind("rows=", 0) == 0) setRows(line.substr(5));
            rest = nl == std::string_view::npos ? std::string_view{} : rest.substr(nl + 1);
        }
    }
    // The page area has a new height: pages are laid out again, and the choice is kept (not by headless runs)
    void rowsChanged() {
        for (auto& t : tabs)
            if (t->page) t->page->layoutW = -1;
        if (!headless) {
            std::string text = "rows=" + rowsText() + "\n";
            write_file_atomic(settingsPath(), text.data(), text.size());
        }
        invalidate();
    }
    // A link on about:settings: up=, down=, show= or hide= a row, or preset=default or classic
    void settingsAction(std::string_view query) {
        size_t eq = query.find('=');
        if (eq == std::string_view::npos) return;
        std::string_view key = query.substr(0, eq), value = query.substr(eq + 1);
        if (key == "preset") {
            if (!setRows(value == "classic" ? kClassicRows : kDefaultRows)) return;
        } else {
            Row r;
            if (!rowNamed(value, r)) return;
            auto it = std::find(rows.begin(), rows.end(), r);
            bool optional = r == Row::Menu || r == Row::Bookmarks;
            if (key == "up" && it != rows.end() && it != rows.begin()) std::iter_swap(it, it - 1);
            else if (key == "down" && it != rows.end() && it + 1 != rows.end()) std::iter_swap(it, it + 1);
            else if (key == "hide" && it != rows.end() && optional) rows.erase(it);
            else if (key == "show" && it == rows.end() && optional) showRow(r);
            else return;
        }
        rowsChanged();
    }
    RectF devRect() const { return {W - kDevW, chromeH(), W, H}; }
    RectF infoRect() const {
        RectF c = contentRect();
        return {c.l, c.t, c.r, c.t + kInfoH};
    }
    RectF infoBtn(int i) const {  // 0 = primary, 1 = dismiss
        RectF r = infoRect();
        float right = r.r - 16 - i * 104.f;
        return {right - 96, r.t + 7, right, r.b - 7};
    }

    // ------------------------------------------------------------------ tabs & navigation
    Tab& newTab(const std::string& url, bool activate = true) {
        auto t = std::make_unique<Tab>();
        t->id = nextId++;
        tabs.push_back(std::move(t));
        Tab& tab = *tabs.back();
        if (activate) {
            active = (int)tabs.size() - 1;
            resetHover();
            noteVisibility();
        }
        if (!url.empty()) navigate(tab, url);
        return tab;
    }

    // Whether a tab's document is shown: its tab in front, in a window that is not minimized (HTML 7.2.? visibility)
    bool tabShown(const Tab& t) {
        const Tab* top = &t;
        while (top->parent) top = top->parent;
        return !minimized && active >= 0 && active < (int)tabs.size() && tabs[active].get() == top;
    }
    // The has focus steps (HTML 6.6.?): the window has the system focus, its tab is in front, and the document is
    // the one the focused element is in, or one holding the frame it is in; with nothing focused, the top one
    bool hasFocusIn(const Tab& t) {
        if (!windowActive || !tabShown(t)) return false;
        const Tab* top = &t;
        while (top->parent) top = top->parent;
        const Tab* holder = top;
        if (focus) {
            const Node* root = focus;
            while (root->parent) root = root->parent;
            eachTab(*const_cast<Tab*>(top), [&](Tab& x) {
                if (x.page && x.page->doc && x.page->doc->root.get() == root) holder = &x;
            });
        }
        for (const Tab* x = holder; x; x = x->parent)
            if (x == &t) return true;
        return false;
    }
    // ---- Web Storage
    static const Tab& topOf(const Tab& t) {
        const Tab* x = &t;
        while (x->parent) x = x->parent;
        return *x;
    }
    std::wstring storageFile(const std::string& origin) {  // (%APPDATA%\TinyBrowser\storage\<the origin in hex>.dat)
        std::wstring dir = app_data_dir() + L"\\storage";
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring name;
        for (unsigned char c : origin) name += L"0123456789abcdef"[c >> 4], name += L"0123456789abcdef"[c & 15];
        return dir + L"\\" + name + L".dat";
    }
    // (the file: for each pair, the key's and then the value's length in UTF-16 units, 4 bytes each, and the units)
    void loadArea(StorageArea& a, const std::string& origin) {
        std::string data;
        if (!read_file(storageFile(origin), data)) return;
        size_t at = 0;
        auto take = [&](std::u16string& out) {
            uint32_t n = 0;
            if (at + 4 > data.size()) return false;
            memcpy(&n, data.data() + at, 4);
            at += 4;
            if (at + (size_t)n * 2 > data.size()) return false;
            out.assign((const char16_t*)(data.data() + at), n);
            at += (size_t)n * 2;
            return true;
        };
        std::u16string k, v;
        while (at < data.size() && take(k) && take(v)) a.items.push_back({k, v});
    }
    void saveArea(const StorageArea& a, const std::string& origin) {
        std::string data;
        auto put = [&](const std::u16string& s) {
            uint32_t n = (uint32_t)s.size();
            data.append((const char*)&n, 4);
            data.append((const char*)s.data(), s.size() * 2);
        };
        for (auto& [k, v] : a.items) put(k), put(v);
        write_file_atomic(storageFile(origin), data.data(), data.size());
    }
    // A document's area: none for an opaque origin (its own then)
    std::shared_ptr<StorageArea> storageAreaFor(Tab& t, bool local) {
        std::string origin = originOf(t);
        if (istarts(origin, "null:")) return nullptr;
        if (local) {
            auto& a = localAreas[origin];
            if (!a) {
                a = std::make_shared<StorageArea>();
                if (!headless) loadArea(*a, origin);
            }
            return a;
        }
        auto& a = sessionAreas[{topOf(t).id, origin}];
        if (!a) a = std::make_shared<StorageArea>();
        return a;
    }
    // A change: kept, and told to every other document with the area (its storage event, HTML 12.2.1.5)
    void storageChanged(Tab& source, bool local, const std::u16string* key, const std::u16string* oldValue, const std::u16string* newValue) {
        std::string origin = originOf(source), url = source.page ? source.page->url : std::string();
        if (local && !headless)
            if (auto it = localAreas.find(origin); it != localAreas.end()) saveArea(*it->second, origin);
        int top = topOf(source).id;
        std::vector<int> ids;
        for (auto& tab : tabs) eachTab(*tab, [&](Tab& x) { ids.push_back(x.id); });
        for (int id : ids) {
            Tab* x = findTab(id);
            if (!x || x == &source || !x->page || !x->page->script || originOf(*x) != origin || (!local && topOf(*x).id != top)) continue;
            auto opt = [](const std::u16string* s) { return s ? std::optional<std::u16string>(*s) : std::nullopt; };
            x->storageNotes.push_back({local, opt(key), opt(oldValue), opt(newValue), url, origin});
            scheduleScript(*x, 0);
        }
    }

    // After a tab is switched, opened or closed, or the window minimized or restored: the documents shown or hidden
    // since are told (a visibilitychange event)
    void noteVisibility() {
        std::vector<int> ids;
        for (auto& top : tabs) eachTab(*top, [&](Tab& x) { ids.push_back(x.id); });
        for (int id : ids)
            if (Tab* x = findTab(id)) {
                bool shown = tabShown(*x);
                if (x->shownSeen == shown) continue;
                x->shownSeen = shown;
                if (x->page && x->page->script) {
                    x->page->script->visibilityChanged();
                    if ((x = findTab(id))) afterScript(*x);
                }
            }
    }

    void closeTab(int i) {
        if (i < 0 || i >= (int)tabs.size()) return;
        {  // closing it asks its documents (beforeunload), then unloads them (HTML 7.3.1.?, close a top-level traversable)
            int id = tabs[i]->id;
            double start, end;
            bool leave = unloadAllowed(*tabs[i]);
            Tab* t = findTab(id);
            if (!leave || !t) return;
            unloadDocuments(*t, start, end);
            i = -1;
            for (int j = 0; j < (int)tabs.size(); ++j)
                if (tabs[j]->id == id) i = j;
            if (i < 0) return;
        }
        for (auto it = sessionAreas.begin(); it != sessionAreas.end();)  // (its session storage goes with it)
            it = it->first.first == tabs[i]->id ? sessionAreas.erase(it) : std::next(it);
        if (hwnd) KillTimer(hwnd, 1000 + tabs[i]->id);
        tabs.erase(tabs.begin() + i);
        if (tabs.empty()) newTab("about:home");
        if (active >= (int)tabs.size()) active = (int)tabs.size() - 1;
        else if (i < active) --active;
        resetHover();
        addrFocus = false;
        updateTitle();
        invalidate();
        noteVisibility();
    }

    void activate(int i) {
        if (i < 0 || i >= (int)tabs.size() || i == active) return;
        active = i;
        addrFocus = false;
        resetHover();
        updateTitle();
        invalidate();
        noteVisibility();
    }

    static std::string fixup(const std::wstring& in) {
        std::string s(trim(narrow(in)));
        if (s.empty()) return "about:home";
        if (istarts(s, "about:") || istarts(s, "http://") || istarts(s, "https://") || istarts(s, "file:") || istarts(s, "data:"))
            return s;
        if (s.size() > 2 && isalpha_(s[0]) && s[1] == ':' && (s[2] == '\\' || s[2] == '/')) {
            for (auto& c : s)
                if (c == '\\') c = '/';
            return "file:///" + s;
        }
        bool space = s.find(' ') != std::string::npos, dot = s.find('.') != std::string::npos;
        if (istarts(s, "localhost") || istarts(s, "127.0.0.1")) return "http://" + s;
        if (!space && dot) return "https://" + s;
        return "https://html.duckduckgo.com/html/?q=" + form_encode(s);
    }

    // `req` carries POST data; `fromPage` marks navigations started by page content (links, forms, refresh);
    // `source` is the URL of the document that started it when that is not t's own (a link, form or script of another
    // window): the request is that document's (HTML 7.4.2.2, the navigation's sourceDocument), for its referrer and
    // origin.
    // (false: the document there asked to stay, and the user chose to: beforeunload)
    bool navigate(Tab& t, const std::string& input, bool push = true, const FetchOpts* req = nullptr, bool fromPage = false,
                  bool userInitiated = false, const std::string* source = nullptr) {
        std::string url = input;
        if (istarts(url, "javascript:")) {  // run in the document there when a page asked for it, never from the address bar
            if (fromPage) runJavascriptUrl(t, url);
            return true;
        }
        if (fromPage && !req && t.page && t.page->script) {  // the page's navigate event may cancel or intercept it
            int decision = t.page->script->beforeNavigate(url, push ? "push" : "replace", userInitiated);
            if (decision != 0) {
                afterScript(t);
                return true;
            }
        }
        // What the links of the internal pages do. Only a link on an internal page may ask for it: other pages
        // (links, scripts, new windows) only get to see the page.
        bool fromInternal = fromPage && t.page && istarts(t.page->url, "about:");
        if (istarts(url, "about:bookmarks?remove=")) {
            if (fromInternal) bm.removeAt((size_t)atoi(url.c_str() + 23));
            url = "about:bookmarks";
        }
        if (istarts(url, "about:passwords?remove=")) {
            if (fromInternal) {
                if (vault.load() && vault.removeAt((size_t)atoi(url.c_str() + 23))) vault.save();
                vault.lock();
            }
            url = "about:passwords";
        }
        if (istarts(url, "about:settings?")) {
            if (fromInternal) settingsAction(std::string_view(url).substr(15));
            url = "about:settings";
        }
        if (push) t.refreshCount = 0;
        // Navigating to a fragment of the document that is shown (HTML 7.4.2.3.3) loads nothing: the entry is new
        // or replaced, the page scrolls there and its scripts are told.
        if (!req && t.page && t.page->doc && url.find('#') != std::string::npos && strip_fragment(url) == strip_fragment(t.page->url)) {
            t.page->textDirectives = takeFragmentDirective(url);
            if (push) pushEntry(t, url, t.hi >= 0 ? t.hist[t.hi].doc : 0);
            else if (t.hi >= 0) t.hist[t.hi].url = url;
            t.page->url = url;
            t.addr = widen(url);
            scrollToFragment(t);
            invalidate();
            if (t.page->script) {
                t.page->script->fragmentNavigated(url, push);
                afterScript(t);
            }
            return true;
        }
        if (t.page) {  // (a document there: its beforeunload first)
            int id = t.id;
            bool leave = unloadAllowed(t);
            if (findTab(id) != &t) return false;
            if (!leave) {
                t.nextNavType = 0;
                return false;
            }
        }
        if (push) pushEntry(t, url, 0);
        startLoad(t, url, req, fromPage, source);
        return true;
    }
    // A new session history entry after the current one. What lay ahead of it is gone.
    void pushEntry(Tab& t, const std::string& url, int doc) {
        if (t.hi >= 0) t.hist[t.hi].scroll = t.scroll;
        if (t.hi + 1 < (int)t.hist.size()) t.hist.resize(t.hi + 1);
        t.hist.push_back({url, doc, 0});
        t.hi = (int)t.hist.size() - 1;
    }
    // Session history traversal by `delta` entries (HTML 7.4.6.1). Between two entries of the document that is shown
    // nothing is loaded: the page's scripts are told and the page goes back to where it was scrolled. Any other
    // entry is loaded again.
    void traverse(Tab& t, int delta) {
        int to = t.hi + delta;
        if (delta == 0 || t.hi < 0 || to < 0 || to >= (int)t.hist.size()) return;
        t.hist[t.hi].scroll = t.scroll;
        bool sameDocument = t.page && !t.loading && t.hist[to].doc != 0 && t.hist[to].doc == t.hist[t.hi].doc;
        int from = t.hi;
        t.hi = to;
        if (!sameDocument) {
            t.nextNavType = 2;
            if (!navigate(t, t.hist[to].url, false)) t.hi = from;  // (the document asked to stay: no traversal)
            return;
        }
        int first = to;  // the document's own entries lie next to each other: its scripts count them from the first
        while (first > 0 && t.hist[first - 1].doc == t.hist[to].doc) --first;
        t.page->url = t.hist[to].url;
        t.addr = widen(t.page->url);
        if (!t.page->script || t.page->script->restoresScroll()) {
            t.scroll = t.hist[to].scroll;
            clampScroll(t);
        }
        invalidate();
        if (t.page->script) {
            t.page->script->traversed((size_t)(to - first));
            afterScript(t);
        }
    }

    void startLoad(Tab& t, const std::string& url, const FetchOpts* req = nullptr, bool fromPage = false, const std::string* source = nullptr) {
        t.navPending = false;  // (a navigation that starts now goes after any that a script asked for before)
        t.navSource.clear();
        t.navStartMs = now_ms();
        t.navType = t.nextNavType;
        t.nextNavType = 0;
        t.frameLoadPending = false;  // (and after a frame's load of its src still to come: HTML 7.4.2.2, a newer one wins)
        t.containerNav = t.nextContainerNav;
        t.nextContainerNav = false;
        t.jsUrls.clear();
        uint32_t sandbox = creationSandbox(t);
        bool scripting = !(sandbox & SB_Scripts);
        FetchOpts o = req ? *req : FetchOpts{};
        o.topLevel = !t.parent;
        // a frame's document that names no encoding takes its parent's, when of its origin (HTML 13.2.3.2, step 9)
        if (t.parent && t.parent->page && t.parent->page->doc && urlOrigin(url) == originOf(*t.parent) &&
            !istarts(t.parent->page->doc->characterSet, "UTF-16"))
            o.fallbackEncoding = t.parent->page->doc->characterSet;
        const std::string* from = source                       ? source
                                  : fromPage && t.page          ? &t.page->url
                                  : t.parent && t.parent->page ? &t.parent->page->url
                                                               : nullptr;
        if (from) {
            Url pu = Url::parse(*from);
            if (pu.valid && pu.special && !pu.host.empty()) {
                o.referrer = *from;
                o.initiatorSite = site_of(pu.host);
            }
        }
        t.loading = true;
        t.gen++;
        t.refreshUrl.clear();
        t.addr = widen(url);
        if (&t == cur()) addrFocus = false;
        std::string html;
        bool preset = istarts(url, "about:");
        // a blob: URL's Blob (HTML 7.4.2.3.3, fetching a blob URL): asked of this window, its ancestors, then the others
        std::unique_ptr<FetchResult> given;
        if (istarts(url, "blob:")) {
            given = std::make_unique<FetchResult>();
            given->finalUrl = url;
            bool found = false;
            auto ask = [&](Tab& x) {
                if (!found && x.page && x.page->script) found = x.page->script->objectURL(strip_fragment(url), given->body, given->contentType);
            };
            for (Tab* x = &t; x && !found; x = x->parent) ask(*x);
            for (auto& other : tabs)
                if (!found) eachTab(*other, ask);
            if (found) given->status = 200;
            else given->error = "The blob URL is not one of a Blob (it was revoked, or never made here).";
        }
        if (t.parent && preset)  // a frame's about:blank, or its srcdoc (HTML 7.4.2.2)
            html = url == "about:srcdoc" ? t.srcdoc : "<!DOCTYPE html><html><head></head><body></body></html>";
        else if (preset)
            html = aboutHtml(url);
        if (headless) {
            auto r = load_page(url, preset ? &html : nullptr, &o, scripting, given.get());
            r->sandbox = sandbox;
            installPage(t, std::move(r));
            return;
        }
        int id = t.id;
        uint64_t gen = t.gen;
        HWND h = hwnd;
        std::shared_ptr<FetchResult> givenCopy(given.release());
        std::thread([=, html = std::move(html)] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            auto r = load_page(url, preset ? &html : nullptr, &o, scripting, givenCopy.get());
            r->tabId = id;
            r->gen = gen;
            r->sandbox = sandbox;
            if (PostMessageW(h, WM_APP_LOADED, 0, (LPARAM)r.get())) r.release();
            CoUninitialize();
        }).detach();
        updateTitle();
        invalidate();
    }

    void goBack() {
        Tab* t = cur();
        if (t) traverse(*t, -1);
    }
    void goFwd() {
        Tab* t = cur();
        if (t) traverse(*t, 1);
    }
    void reload() {
        Tab* t = cur();
        if (t && t->hi >= 0 && unloadAllowed(*t) && (t = cur()) && t->hi >= 0) {
            t->nextNavType = 1;
            startLoad(*t, t->hist[t->hi].url);
        }
    }

    void onLoaded(LoadResult* raw) {
        std::unique_ptr<LoadResult> r(raw);
        CookieJar::get().save();
        if (Tab* t = findTab(r->tabId)) {
            if (t->gen != r->gen) return;  // superseded navigation
            installPage(*t, std::move(r));
        }
    }

    void installPage(Tab& t, std::unique_ptr<LoadResult> r) {
        // the document before goes (HTML 7.4.?, unload a document and its descendants), and the times of its unload
        // event are the new one's when they are of the same origin (HTML 7.4.?, unload, step 22)
        t.unloadStartMs = t.unloadEndMs = -1;
        t.activatedAt = std::numeric_limits<double>::infinity();  // (a new window: no user activation yet)
        if (t.page) {
            std::string before = originOf(t);
            std::string after = (r->sandbox & SB_Origin)                    ? std::string("null:")
                                : istarts(r->url, "about:") && t.parent ? originOf(*t.parent)
                                                                         : urlOrigin(r->url);
            int id = t.id;
            double start, end;
            unloadDocuments(t, start, end);
            if (findTab(id) != &t) return;  // (its frame went while the documents unloaded)
            if (before == after && !istarts(after, "null:")) t.unloadStartMs = start, t.unloadEndMs = end;
            t.storageNotes.clear();  // (the storage events still to come were the old document's)
        }
        auto p = std::make_unique<Page>();
        p->url = r->url;
        p->textDirectives = takeFragmentDirective(p->url);
        p->doc = std::move(r->doc);
        p->sandbox = r->sandbox;
        for (size_t i = 0; i < r->sheets.size(); ++i) {
            p->sheetCache[r->sheetKeys[i]] = std::make_unique<Sheet>(std::move(r->sheets[i]));
            if (i < r->sheetTexts.size() && !r->sheetTexts[i].empty()) p->sheetSource[r->sheetKeys[i].substr(2)] = std::move(r->sheetTexts[i]);
        }
        p->images = std::move(r->images);
        for (ImageRes& im : p->images) finishSvgPicture(im, contentRect().w(), contentRect().h());
        for (size_t i = 0; i < p->images.size(); ++i) p->imgByUrl[p->images[i].url] = (int)i;
        p->imgNode = std::move(r->imgNode);
        {
            HWND target = hwnd;
            int id = t.id;
            p->wake = [target, id] {
                if (target) PostMessageW(target, WM_APP_SCRIPT, (WPARAM)id, 0);
            };
        }
        p->net = std::move(r->net);
        p->tFetch = r->tFetch;
        p->tParse = r->tParse;
        p->tSub = r->tSub;
        if (&t == cur()) resetHover();
        for (auto& [node, f] : t.frames) eachTab(*f, [&](Tab& x) {
            if (hwnd) KillTimer(hwnd, kScriptTimerBase + x.id);
        });
        t.frames.clear();
        if (t.parent && t.parent->page && istarts(p->url, "about:"))  // about:blank and srcdoc: the parent's base URL
            p->doc->baseUrl = t.parent->page->doc->baseUrl;
        p->docStatus = r->docFetch.status;
        p->docServerTiming = r->docFetch.serverTiming;
        if (p->sandbox & SB_Origin) p->originText = "null";
        else if (t.parent && t.parent->page && istarts(p->url, "about:")) p->originText = t.parent->page->originText;
        else p->originText = Url::parse(p->url).origin();
        // A frame's document that its container asked for is the parent's iframe (or frame) resource (HTML, create
        // navigation params by fetching; Resource Timing 3.3) when the TAO check passed, which also clears the
        // iframe's pending resource-timing start time. (A URL fetched without HTTP passes it but makes no entry;
        // about:blank and srcdoc are not fetched.)
        if (t.parent && t.parent->page && t.frameElement) {
            NetEntry e = net_entry(r->requestedUrl, r->docFetch, "", t.frameElement->is("frame") ? "frame" : "iframe", t.parent->page->originText, false);
            bool http = !e.initiator.empty(), fetched = !istarts(r->requestedUrl, "about:");
            if (http ? e.timingAllowed : fetched && r->docFetch.error.empty()) {
                if (http && t.containerNav && t.parent->page->script) t.parent->page->script->resourcesFetched({e});
                t.timingStartMs = -1;
            }
        }
        t.containerNav = false;
        t.page = std::move(p);
        t.loading = false;
        t.shownSeen = tabShown(t);  // (a new document starts as it is: no event)
        t.scroll = t.scrollSeen = 0;
        t.viewSeenW = viewW(t), t.viewSeenH = viewH(t);  // (the size the document is loaded at)
        t.scriptDue = -1;
        t.submitForm = t.submitBy = nullptr;
        if (hwnd) KillTimer(hwnd, kScriptTimerBase + t.id);
        if (t.navPending || !t.jsUrls.empty()) scheduleScript(t, 0);  // (asked for while this document loaded: it comes next)
        // A new document: the entry it was loaded for is its first, and the entries of the document before no
        // longer share theirs with what is shown. Numbered before any script can add entries of its own.
        if (t.hi >= 0 && t.hi < (int)t.hist.size()) t.hist[t.hi].doc = ++t.docCount;
        startScripts(t, r->scripts);
        if (!t.page) return;
        bool internal = t.hi >= 0 && t.hi < (int)t.hist.size() && istarts(t.hist[t.hi].url, "about:");
        if (t.hi >= 0 && t.hi < (int)t.hist.size() && !internal) t.hist[t.hi].url = t.page->url;
        std::string title = t.page->doc->title;
        t.title = widen(title.empty() ? t.page->url : title);
        t.addr = widen(internal ? t.hist[t.hi].url : t.page->url);
        buildDevLines(*t.page);
        autofill(*t.page);
        ensureLayout(t);
        scrollToFragment(t);
        scheduleRefresh(t);
        updateTitle();
        invalidate();
        t.containerLoadOwed = t.parent && t.frameElement;
        containerLoad(t);
    }
    // The iframe load event steps (HTML 4.8.5), once the frame's document has completely loaded (its load event has
    // been, or, without scripts, its sheets, pictures and frames are here). An iframe whose navigation made no entry
    // (another origin's document without Timing-Allow-Origin, a srcdoc) gets one now that only tells when it began
    // and ended.
    void containerLoad(Tab& t) {
        if (!t.containerLoadOwed) return;
        ensureLayout(t);  // (styling asks for the pictures it finds)
        if (documentLoading(t)) return;
        t.containerLoadOwed = false;
        if (!t.parent || !t.parent->page) return;
        if (t.parent->page->script) {
            if (t.timingStartMs >= 0) {
                NetEntry fallback;
                fallback.url = t.timingUrl;
                fallback.initiator = "iframe";
                fallback.startMs = t.timingStartMs;
                fallback.responseEndMs = now_ms();
                t.timingStartMs = -1;
                t.parent->page->script->resourcesFetched({fallback});
            }
            t.parent->page->lateEvents.push_back({t.frameElement, true});  // (a task: this may run inside a script)
        }
        scheduleScript(*t.parent, 0);  // (and the parent's document may have been waiting for this one to load)
    }

    // Unloading a document and its descendants (HTML 7.4.?): the documents of its frames first, then its own. What
    // they ask for meanwhile is not done: navigations (its unload counter is above zero) and forms to submit. start
    // and end: when t's own unload event began and ended (now_ms(), -1 when it has no script).
    void unloadDocuments(Tab& t, double& start, double& end) {
        int id = t.id;
        std::vector<int> frames;
        for (auto& [node, f] : t.frames) frames.push_back(f->id);
        for (int frame : frames)
            if (Tab* f = findTab(frame)) {
                double s, e;
                unloadDocuments(*f, s, e);
            }
        start = end = -1;
        if (Tab* x = findTab(id); x && x->page && x->page->script) withoutNavigations(*x, [&](ScriptHost& s) { s.unload(start, end); });
    }
    // A script of t's document run while it unloads (its unload counter above zero): the navigations, traversals
    // and form submissions it asks for are not done
    void withoutNavigations(Tab& t, const std::function<void(ScriptHost&)>& run) {
        int id = t.id;
        bool navPending = t.navPending, navReplace = t.navReplace;
        std::string navRequest = t.navRequest, navSource = t.navSource;
        std::vector<std::string> jsUrls = t.jsUrls;
        Node *submitForm = t.submitForm, *submitBy = t.submitBy;
        int traverseBy = t.traverseBy;
        run(*t.page->script);
        Tab* x = findTab(id);
        if (!x) return;
        x->navPending = navPending, x->navReplace = navReplace;
        x->navRequest = navRequest, x->navSource = navSource;
        x->jsUrls = jsUrls;
        x->submitForm = submitForm, x->submitBy = submitBy;
        x->traverseBy = traverseBy;
    }
    // Checking if unloading is canceled (HTML 7.4.?): beforeunload in t's document and those of its frames. The first
    // that asks (it canceled the event or set its returnValue) and may (its window has had a user's activation, and it
    // is not sandboxed without allow-modals) has the user asked whether to leave. False: they chose to stay.
    bool unloadAllowed(Tab& t) {
        std::vector<int> ids;
        eachTab(t, [&](Tab& x) { ids.push_back(x.id); });
        bool shown = false, leave = true;
        for (int id : ids) {
            Tab* x = findTab(id);
            if (!x || !x->page || !x->page->script) continue;
            bool asks = false;
            withoutNavigations(*x, [&](ScriptHost& s) { asks = s.beforeUnload(); });
            if (!(x = findTab(id)) || !x->page || shown || !asks || (x->page->sandbox & SB_Modals) || !hasStickyActivation(*x)) continue;
            shown = true;
            leave = askToLeave(*x);
        }
        return leave;
    }
    // The question (HTML 7.4.?: may ask the user to confirm): a scripted run gives the answer its leave: step named,
    // else leaving, and logs it
    int leaveAnswer = -1;  // (a scripted run: 0 stay, 1 leave, -1 not set: leave)
    bool askToLeave(Tab& t) {
        if (headless) {
            bool leave = leaveAnswer != 0;
            leaveAnswer = -1;
            conAdd(1, L"LEAVE PAGE? " + widen(t.page->url) + (leave ? L": left" : L": stayed"));
            return leave;
        }
        return MessageBoxW(hwnd, L"Changes that you made may not be saved.", L"Leave site?", MB_OKCANCEL | MB_ICONWARNING) == IDOK;
    }

    // The frame of an iframe of t's page: made when first asked for (HTML 4.8.5: when it is inserted), and loading
    // what its srcdoc or src attribute says from the next safe point
    Tab& frameFor(Tab& t, Node* n) {
        std::unique_ptr<Tab>& slot = t.frames[n];
        bool inserted = !slot;
        if (!slot) {
            slot = std::make_unique<Tab>();
            slot->id = nextId++;
            slot->parent = &t;
            slot->frameElement = n;
            if (const std::string* name = n->attr("name")) slot->windowName = *name;
        }
        Tab& f = *slot;
        const std::string* srcdoc = n->is("iframe") ? n->attr("srcdoc") : nullptr;
        const std::string* src = frame_source(n);
        std::string url = srcdoc ? "about:srcdoc" : src && !trim(*src).empty() ? resolve_url(t.page->doc->baseUrl, *src) : "about:blank";
        if (url.empty()) url = "about:blank";
        if (url != f.frameSrc || (srcdoc && *srcdoc != f.srcdoc)) {
            f.frameSrc = url;
            f.srcdoc = srcdoc ? *srcdoc : "";
            f.frameLoadPending = true;
            // navigating an iframe (HTML 4.8.5): its pending resource-timing start time, unless it is inserted with
            // about:blank (no navigation: its load event steps run at once)
            bool blank = url == "about:blank" || istarts(url, "about:blank#") || istarts(url, "about:blank?");
            if (n->is("iframe") && !(inserted && blank)) {
                f.timingStartMs = now_ms();
                f.timingUrl = url;
            }
            scheduleScript(f, 0);
        }
        return f;
    }
    // The windows of t's iframes, in tree order (HTML 7.3.1: the document-tree child navigables)
    std::vector<int> frameIds(Tab& t) {
        std::vector<int> out;
        if (!t.page || !t.page->doc) return out;
        std::vector<Node*> st{t.page->doc->root.get()};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
            if (frame_host(n)) out.push_back(frameFor(t, n).id);
        }
        return out;
    }
    // The frames of a tab's page follow its iframes (HTML 4.8.5): one for each iframe in the document, rendered or
    // not, loading its srcdoc, its src or about:blank, at the size of its content box. Loads start at the next safe
    // point, as this runs inside layout.
    void syncFrames(Tab& t) {
        if (!t.page || !t.page->doc) return;
        int depth = 0;
        for (Tab* a = t.parent; a; a = a->parent) ++depth;
        std::unordered_map<const Node*, std::pair<float, float>> sizes;
        for (auto& it : t.page->lo.items)
            if (it.k == DItem::K::Frame && it.node) sizes[it.node] = {it.w, it.h};
        t.page->viewTop = t.scroll;
        t.page->viewH = viewH(t);
        t.lazyFrames = false;
        std::unordered_set<const Node*> seen;
        std::vector<Node*> st{t.page->doc->root.get()};
        while (!st.empty() && depth < 8) {  // (frames nest at most this deep)
            Node* n = st.back();
            st.pop_back();
            for (auto& k : n->kids) st.push_back(k.get());
            if (n->shadow) st.push_back(n->shadow.get());
            if (!frame_host(n)) continue;
            if (!t.frames.count(n) && lazyFar(*t.page, n)) {  // (a lazy frame far from the view: not loaded yet)
                t.lazyFrames = true;
                continue;
            }
            seen.insert(n);
            Tab& f = frameFor(t, n);
            auto size = sizes.find(n);
            float w = size != sizes.end() ? size->second.first : 300, h = size != sizes.end() ? size->second.second : 150;
            if (f.page && (std::fabs(w - f.frameW) >= 0.5f || std::fabs(h - f.frameH) >= 0.5f)) f.page->layoutW = -1;
            f.frameW = w;
            f.frameH = h;
        }
        for (auto it = t.frames.begin(); it != t.frames.end();) {
            if (seen.count(it->first)) ++it;
            else it = discardFrame(t, it);
        }
        if (!t.page->script || !t.page->script->running()) t.discardedFrames.clear();
    }
    // Takes a frame out of t's frames (its iframe left the document, HTML 4.8.5: destroy a child navigable): its
    // timers and tasks, and its frames', are dropped; it is kept until no script runs
    using FrameSlot = std::unordered_map<const Node*, std::unique_ptr<Tab>>::iterator;
    FrameSlot discardFrame(Tab& t, FrameSlot it) {
        eachTab(*it->second, [&](Tab& x) {
            if (hwnd) KillTimer(hwnd, kScriptTimerBase + x.id);
        });
        it->second->discarded = true;
        t.discardedFrames.push_back(std::move(it->second));
        return t.frames.erase(it);
    }

    // ------------------------------------------------------------------ page scripts
    static constexpr UINT_PTR kScriptTimerBase = 0x40000000;
    static constexpr UINT_PTR kAnimTimer = 0x3fff0000;
    static constexpr UINT_PTR kCaretTimer = 0x3fff0001;

    struct PageClient : ScriptHost::Client {
        App& app;
        Tab& tab;
        PageClient(App& a, Tab& t) : app(a), tab(t) {}
        Page* page() { return tab.page.get(); }
        bool openPicker(Node* input) override {  // (only with a user's activation, as other browsers)
            if (!hasTransientActivation(tab)) return false;
            tab.pickFor = input;
            return true;
        }
        void domChanged() override {  // the document's restyleAll / restyleSome say what styling it needs
            if (Page* p = page()) {
                p->domDirty = true;
            }
            app.invalidate();
        }
        void consoleMessage(int level, const std::wstring& text) override { app.conAdd(level, text); }
        void navigate(const std::string& url, bool replace, const std::string& source) override { app.requestNavigation(tab, url, replace, source); }
        bool documentVisible() override { return app.tabShown(tab); }
        bool documentHasFocus() override { return app.hasFocusIn(tab); }
        bool userActivation(bool sticky) override { return sticky ? hasStickyActivation(tab) : hasTransientActivation(tab); }
        uint32_t sandboxFlags() override { return tab.page ? tab.page->sandbox : 0; }
        std::string documentOrigin() override {
            const Tab* t = &tab;
            while (t->page && !(t->page->sandbox & SB_Origin) && istarts(t->page->url, "about:") && t->parent) t = t->parent;
            if (!t->page || (t->page->sandbox & SB_Origin)) return "null";
            Url u = Url::parse(t->page->url);
            return u.valid && u.special && !u.host.empty() ? u.origin() : "null";
        }
        void followHyperlink(Node* a) override { app.followHyperlink(tab, a, hasTransientActivation(tab), true); }
        int openWindow(const std::string& url, const std::string& target, bool noopener) override {
            return app.openWindow(tab, url, target, noopener);
        }
        int windowOpener() override { return tab.openerId && app.findTab(tab.openerId) ? tab.openerId : 0; }
        void disownOpener() override { tab.openerId = 0; }
        void closeWindow(int id) override { app.closeWindow(tab, id); }
        bool selection(Node*& anchor, uint32_t& anchorOffset, Node*& focusNode, uint32_t& focusOffset) override {
            Page* p = page();
            if (!p || !p->hasSelection) return false;
            anchor = app.nodeAtPos(*p->doc, p->selAnchor);
            focusNode = app.nodeAtPos(*p->doc, p->selFocus);
            anchorOffset = p->selAnchor.off;
            focusOffset = p->selFocus.off;
            return anchor && focusNode;
        }
        void setSelection(Node* anchor, uint32_t anchorOffset, Node* focusNode, uint32_t focusOffset) override {
            if (Page* p = page()) app.select(*p, anchor, anchorOffset, focusNode, focusOffset);
        }
        void selectionAdjust(int kind, Node* a, Node* b, int index, uint32_t x, uint32_t y) override {
            if (Page* p = page(); p && p->hasSelection) {
                app.adjustSelection(*p, p->selAnchor, kind, a, b, index, x, y);
                app.adjustSelection(*p, p->selFocus, kind, a, b, index, x, y);
            }
        }
        void textSelection(Node* n, uint32_t& start, uint32_t& end, uint8_t& direction) override {
            if (n != app.focus) return Client::textSelection(n, start, end, direction);
            start = (uint32_t)std::min(app.fAnchor, app.fCaret);
            end = (uint32_t)std::max(app.fAnchor, app.fCaret);
            direction = start == end ? (n->control ? n->control->selDirection : 0) : app.fCaret < app.fAnchor ? 2 : 1;
        }
        void setTextSelection(Node* n, uint32_t start, uint32_t end, uint8_t direction) override {
            Client::setTextSelection(n, start, end, direction);
            if (n != app.focus) return;
            app.fAnchor = direction == 2 ? end : start;  // (the caret is where the selection was extended to)
            app.fCaret = direction == 2 ? start : end;
            app.invalidate();
        }
        bool allowedToNavigate(int target) override {
            Tab* t = app.findTab(target);
            if (!t || allowedBySandboxing(tab, *t, hasTransientActivation(tab))) return true;
            app.reportBlockedNavigation(tab, *t);
            return false;
        }
        void submitForm(Node* form, Node* submitter) override {
            tab.submitForm = form;
            tab.submitBy = submitter;
        }
        void wake(double delayMs) override { app.scheduleScript(tab, delayMs); }
        std::function<void()> threadWake() override {
            HWND target = app.hwnd;
            int id = tab.id;
            return [target, id] {
                if (target) PostMessageW(target, WM_APP_SCRIPT, (WPARAM)id, 0);
            };
        }
        void ensureLayout() override { app.ensureLayout(tab); }
        int windowId() override { return tab.id; }
        ScriptHost* frameHost(Node* n, bool create) override {
            if (!tab.page || !tab.page->doc || !frame_host(n) || app.pageOf(n) != tab.page.get()) return nullptr;
            return app.sharedFrameHost(app.frameFor(tab, n), create);
        }
        ScriptHost* windowHost(int id) override {  // (a frame's document without scripts gets its window when it is reached)
            Tab* t = app.findTab(id);
            if (t && t->parent && t->page && !t->page->script) return app.sharedFrameHost(*t, true);
            return t && t->page ? t->page->script.get() : nullptr;
        }
        Node* frameElementNode() override { return tab.frameElement; }
        // The frames of iframes (objects, embeds) in a subtree leaving the document are discarded: their documents are
        // destroyed without unloading (HTML 4.8.5, the iframe removing steps: destroy a child navigable)
        void framesLeaving(Node* root, bool withRoot) override {
            for (auto it = tab.frames.begin(); it != tab.frames.end();) {
                // (in root's subtree, shadow trees included: a shadow root's parent is its host)
                const Node* n = withRoot ? it->first : it->first->parent;
                while (n && n != root) n = n->parent;
                it = n ? app.discardFrame(tab, it) : std::next(it);
            }
        }
        void highlightsChanged() override { app.invalidate(); }
        void textRects(const Node* text, uint32_t from, uint32_t to, std::vector<float>& out) override {
            if (Page* p = page()) pageTextRects(*p, text, from, to, out);
        }
        // (a test run renders to nothing, unless TB_AUDIO_DEVICE=1 asks for the device, to try it with silence)
        bool audible() override { return !app.headless || GetEnvironmentVariableA("TB_AUDIO_DEVICE", nullptr, 0) > 0; }
        bool lineMove(Node* node, uint32_t offset, int how, Node*& outNode, uint32_t& outOffset) override {
            Page* p = page();
            if (!p || !p->doc) return false;
            Node* host = app.editingHostOf(*p->doc, node);
            if (!host) host = p->doc->body;
            float x, top, h;
            if (!host || !app.caretLine(app.caretAt(*p, node, offset), x, top, h)) return false;
            float tx = how >= 2 ? (how == 2 ? -1e6f : 1e6f) : x, ty = how == 0 ? top - 1 : how == 1 ? top + h + 1 : top + h / 2;
            const Node* to;
            uint32_t at;
            app.caretAtPoint(*p, host, tx, ty, to, at);
            float x2, top2, h2;  // (no line above the first or below the last: to that line's start or end, as other browsers go)
            if (how < 2 && app.caretLine(app.caretAt(*p, to, at), x2, top2, h2) && std::fabs(top2 - top) < 0.5f)
                app.caretAtPoint(*p, host, how == 0 ? -1e6f : 1e6f, top + h / 2, to, at);
            outNode = const_cast<Node*>(to);
            outOffset = at;
            return true;
        }
        bool featureAllowed(const std::string& feature) override { return app.featureAllowed(tab, feature); }
        std::string windowName() override { return tab.discarded ? "" : tab.windowName; }  // (HTML 7.2.2: none without a navigable)
        void setWindowName(const std::string& name) override { tab.windowName = name; }
        int windowParent() override { return tab.parent ? tab.parent->id : 0; }
        int windowTop() override {
            Tab* top = &tab;
            while (top->parent) top = top->parent;
            return top->id;
        }
        std::vector<int> windowFrames() override { return app.frameIds(tab); }
        int frameOfElement(Node* n) override {
            if (!tab.page || !tab.page->doc || !frame_host(n) || app.pageOf(n) != tab.page.get()) return 0;  // (an iframe, an object or an embed)
            return app.frameFor(tab, n).id;
        }
        bool windowAlive(int id) override {  // a frame whose iframe left its document is discarded (HTML 4.8.5)
            Tab* t = id != tab.id ? app.findTab(id) : tab.discarded ? nullptr : &tab;  // (a discarded frame is not found)
            if (!t || !t->parent) return t != nullptr;
            const Node* root = t->frameElement;
            while (root && root->parent) root = root->parent;
            return t->parent->page && t->parent->page->doc && root == t->parent->page->doc->root.get();
        }
        int windowParentOf(int id) override {
            Tab* t = app.findTab(id);
            return t && t->parent ? t->parent->id : 0;
        }
        int windowChild(int id, int index) override {
            Tab* t = app.findTab(id);
            if (!t || index < 0) return 0;
            auto ids = app.frameIds(*t);
            return index < (int)ids.size() ? ids[(size_t)index] : 0;
        }
        int windowChildNamed(int id, const std::string& name) override {
            Tab* t = app.findTab(id);
            if (!t || !t->page || !t->page->doc || name.empty()) return 0;
            int found = 0;
            std::vector<Node*> st{t->page->doc->root.get()};
            while (!st.empty() && !found) {
                Node* n = st.back();
                st.pop_back();
                for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
                if (n->is("iframe") && app.frameFor(*t, n).windowName == name) found = app.frameFor(*t, n).id;
            }
            return found;
        }
        int windowFrameCount(int id) override {
            Tab* t = app.findTab(id);
            return t ? (int)app.frameIds(*t).size() : 0;
        }
        void windowPost(int target, const std::string& data, const std::string& origin, const std::string& targetOrigin) override {
            if (Tab* t = app.findTab(target)) {
                t->inbox.push_back({data, origin, targetOrigin, tab.id});
                app.scheduleScript(*t, 0);
            }
        }
        bool windowNavigate(int target, const std::string& url, bool replace) override {
            Tab* t = app.findTab(target);
            if (!t || t == &tab) return true;
            if (istarts(url, "javascript:") && app.originOf(*t) != app.originOf(tab)) return true;  // (runs only in its own origin)
            if (!allowedBySandboxing(tab, *t, hasTransientActivation(tab))) {
                app.reportBlockedNavigation(tab, *t);
                return false;
            }
            app.requestNavigation(*t, url, replace, tab.page ? tab.page->url : std::string());
            return true;
        }
        void reloadDocument(const std::string& url) override {
            tab.nextNavType = 1;
            app.requestNavigation(tab, url, true);
        }
        std::shared_ptr<StorageArea> storageArea(bool local) override { return app.storageAreaFor(tab, local); }
        void storageChanged(bool local, const std::u16string* key, const std::u16string* oldValue, const std::u16string* newValue) override {
            app.storageChanged(tab, local, key, oldValue, newValue);
        }
        NavigationInfo navigationInfo() override {
            NavigationInfo n;
            n.startMs = tab.navStartMs;
            n.type = tab.navType;
            if (Page* p = page()) n.fetchMs = p->tFetch;
            n.unloadStartMs = tab.unloadStartMs;
            n.unloadEndMs = tab.unloadEndMs;
            if (Page* p = page()) n.status = p->docStatus, n.serverTiming = p->docServerTiming;
            return n;
        }
        WindowGeometry windowGeometry() override {  // (headless: a window of W by H at 0, 0 on a screen of that size)
            WindowGeometry g;
            float s = app.scale > 0 ? app.scale : 1;
            g.dpr = s;
            RECT r{0, 0, (LONG)app.W, (LONG)app.H}, work{0, 0, (LONG)app.W, (LONG)app.H};
            if (app.hwnd) {
                GetWindowRect(app.hwnd, &r);
                SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
                g.screenW = GetSystemMetrics(SM_CXSCREEN) / s, g.screenH = GetSystemMetrics(SM_CYSCREEN) / s;
            } else {
                g.screenW = app.W, g.screenH = app.H;
            }
            g.x = r.left / s, g.y = r.top / s, g.w = (r.right - r.left) / s, g.h = (r.bottom - r.top) / s;
            g.availW = (work.right - work.left) / s, g.availH = (work.bottom - work.top) / s;
            return g;
        }
        void viewport(float& w, float& h, float& sy) override {  // (a frame's is its iframe's content box)
            w = app.viewW(tab);
            h = app.viewH(tab);
            sy = tab.scroll;
        }
        bool svgTextExtent(const Node* n, uint32_t from, uint32_t count, float& advance, uint32_t& chars) override {
            Page* p = page();
            if (!p) return false;
            for (const SvgImage& img : p->lo.svgs)
                if (svg_text_extent(img, p->lo.svgShapes, n, from, count, advance, chars)) return true;
            return false;
        }
        bool svgBBox(const Node* n, float out[4]) override {
            Page* p = page();
            if (!p) return false;
            for (const SvgImage& img : p->lo.svgs)
                if (svg_bbox(img, p->lo.svgShapes, n, out)) return true;
            return false;
        }
        float pageHeight() override {
            Page* p = page();
            return p ? p->lo.height : 0;
        }
        void elementScrolled() override {
            if (Page* p = page()) p->scrollDirty = true;
            app.invalidate();
        }
        void scrollTo(float y) override {
            app.ensureLayout(tab);
            tab.scroll = y;
            app.clampScroll(tab);
            if (Page* p = page(); p && p->lo.fixed) p->scrollDirty = true;  // the script may ask where a fixed box is now
            if (Page* p = page(); p && (p->lazyWaiting || tab.lazyFrames)) app.lazyCheck(tab);
            app.invalidate();
        }
        void addFontFace(const std::string& family, const std::string& bytes) override {
            Page* p = page();
            if (!p) return;
            if (app.ts.addWebFont(app.webFamily(*p, family), bytes)) ++p->webFontsLoaded;
            p->layoutW = -1;  // (laid out again in the family's new face)
            p->domDirty = true;
            app.invalidate();
        }
        void controlChanged(Node* n) override {
            Page* p = page();
            if (!p) return;
            if (&tab == app.cur() && app.focus == n) app.fCaret = app.fAnchor = control_value(n).size();
            p->formGen++;
        }
        void focusNode(Node* n) override {  // focus() of a focusable element (HTML 6.6.5); null: blur() of the focused one
            if (n) app.ensureLayout(tab);  // (whether it can have the focus depends on its style)
            if (n && !focusable(n)) return;
            if (n && widget_kind(n) != WidgetKind::None) app.focusWidget(n, false);
            else app.changeFocus(n);
            app.invalidate();
        }
        Node* focusedNode() override { return app.focus && app.tabOfNode(app.focus) == &tab ? app.focus : nullptr; }
        void imageSourceChanged(Node* img) override {
            if (Page* p = page(); p && !app.lazyFar(*p, img)) app.bindImage(*p, img, true);
        }
        bool imageSize(Node* img, int& w, int& h) override {
            w = h = 0;
            Page* p = page();
            if (!p) return true;
            std::string source = image_source(img);
            if (source.empty()) return true;
            auto it = p->imgByUrl.find(resolve_url(p->doc->baseUrl, source));
            if (it == p->imgByUrl.end()) {  // nobody has asked for it yet: now someone has (but a lazy one far off waits)
                if (!app.lazyFar(*p, img)) app.bindImage(*p, img, false);
                return false;
            }
            if (it->second < 0) return false;
            w = p->images[it->second].w;
            h = p->images[it->second].h;
            return true;
        }
        bool linkSheetText(Node* link, std::string& out) override {
            Page* p = page();
            if (!p) return false;
            auto url = p->linkSheetUrl.find(link);
            if (url == p->linkSheetUrl.end()) return false;
            auto text = p->sheetSource.find(url->second);
            if (text == p->sheetSource.end()) return false;
            out = text->second;
            return true;
        }
        void titleChanged() override {
            Page* p = page();
            if (!p) return;
            tab.title = widen(p->doc->title.empty() ? p->url : p->doc->title);
            app.updateTitle();
            app.invalidate();
        }
        void urlChanged(const std::string& url, bool push) override {
            Page* p = page();
            if (!p || tab.hi < 0) return;
            p->url = url;
            tab.addr = widen(url);
            if (push) app.pushEntry(tab, url, tab.hist[tab.hi].doc);
            else tab.hist[tab.hi].url = url;
            app.invalidate();
        }
        int historyLength() override { return (int)tab.hist.size(); }
        void traverse(int delta) override { tab.traverseBy = delta; }
        bool loadBlocked() override {
            Page* p = page();
            if (!p) return false;
            app.ensureLayout(tab);  // styling asks for the sheets that are imported and the pictures it finds, and makes the frames
            if (app.lateBusy(*p)) return true;
            for (auto& [node, f] : tab.frames)  // (HTML 4.8.5: an iframe's navigation delays its document's load event)
                if (app.frameLoading(*f)) return true;
            return false;
        }
        int imagePixels(Node* img, int& w, int& h, std::vector<uint8_t>& rgba) override {
            Page* p = page();
            if (!p) return 0;
            std::string source = image_source(img);
            auto it = source.empty() ? p->imgByUrl.end() : p->imgByUrl.find(resolve_url(p->doc->baseUrl, source));
            if (it == p->imgByUrl.end() || it->second < 0 || p->images[it->second].w == 0) return 0;
            const ImageRes& im = p->images[it->second];
            // no CORS fetches for pictures yet: only those of the document's own origin, or of data:, may be read
            const std::string& from = im.responseUrl.empty() ? im.url : im.responseUrl;
            bool foreign = !istarts(from, "data:") && Url::parse(from).origin() != Url::parse(p->url).origin();
            w = im.w;
            h = im.h;
            rgba.resize(im.px.size());
            for (size_t i = 0; i + 3 < im.px.size(); i += 4) {  // premultiplied BGRA to straight RGBA
                uint8_t a = im.px[i + 3];
                for (int k = 0; k < 3; ++k) rgba[i + k] = a ? (uint8_t)std::min(255, (im.px[i + 2 - k] * 255 + a / 2) / a) : 0;
                rgba[i + 3] = a;
            }
            return foreign ? 2 : 1;
        }
        int imageBGRA(Node* img, int& w, int& h, const uint8_t*& bgra, int& id) override {
            Page* p = page();
            if (!p) return 0;
            std::string source = image_source(img);
            auto it = source.empty() ? p->imgByUrl.end() : p->imgByUrl.find(resolve_url(p->doc->baseUrl, source));
            if (it == p->imgByUrl.end() || it->second < 0 || p->images[it->second].w == 0) return 0;
            const ImageRes& im = p->images[it->second];
            const std::string& from = im.responseUrl.empty() ? im.url : im.responseUrl;
            w = im.w;
            h = im.h;
            bgra = im.px.data();
            id = it->second;
            return !istarts(from, "data:") && Url::parse(from).origin() != Url::parse(p->url).origin() ? 2 : 1;
        }
        std::vector<Node*> elementsAt(float x, float y) override {
            Page* p = page();
            if (!p) return {};
            app.ensureLayout(tab);
            return app.nodesAt(*p, x, y + tab.scroll);
        }
        void fullscreenChanged(bool on) override {
            if (&tab == app.cur() || !on) app.setPageFullscreen(on);
        }
        void canvasPainted(Node* canvas, int w, int h, std::vector<uint8_t>&& bgra) override {
            Page* p = page();
            if (!p) return;
            auto it = p->imgNode.find(canvas);
            if (it == p->imgNode.end()) {  // its first picture: the layout gives it one
                it = p->imgNode.emplace(canvas, (int)p->images.size()).first;
                p->images.emplace_back();
                p->layoutW = -1;
            }
            ImageRes& im = p->images[it->second];
            im.w = w;
            im.h = h;
            im.px = std::move(bgra);
            im.bmp.Reset();
            app.invalidate();
        }
    };

    // Whether a document has event handler content attributes (HTML 8.1.8.1), such as onclick: they are scripts too
    static bool hasHandlerAttributes(const Node* root) {
        for (std::vector<const Node*> st{root}; !st.empty();) {
            const Node* n = st.back();
            st.pop_back();
            for (auto& [name, value] : n->attrs)
                if (name.size() > 2 && name[0] == 'o' && name[1] == 'n') return true;
            for (auto& k : n->kids) st.push_back(k.get());
        }
        return false;
    }
    // Whether a document has video or audio elements, whose playback the script host drives (it plays them also where
    // the page has no scripts, or may not run them)
    static bool hasMediaElements(const Node* root) {
        for (std::vector<const Node*> st{root}; !st.empty();) {
            const Node* n = st.back();
            st.pop_back();
            if (n->type == Node::T::Element && n->ns == 0 && (n->name == "video" || n->name == "audio")) return true;
            for (auto& k : n->kids) st.push_back(k.get());
        }
        return false;
    }
    // A document's origin (HTML 7.1.1), as a string to compare: an about:blank or srcdoc frame has its parent's, and
    // a sandboxed document without allow-same-origin a new opaque one, the same as no other document's (7.1.5)
    std::string originOf(const Tab& t) {
        if (t.page && (t.page->sandbox & SB_Origin)) return "null:" + std::to_string((uintptr_t)t.page.get());
        std::string url = t.page ? t.page->url : t.frameSrc;
        if (istarts(url, "about:") && t.parent) return originOf(*t.parent);
        return urlOrigin(url);
    }
    static std::string urlOrigin(const std::string& url) {
        Url u = Url::parse(url);
        if (u.valid && u.scheme == "blob") u = Url::parse(u.path);  // (a blob: URL's origin is its maker's: URL 4.?, origin)
        if (!u.valid || (u.scheme != "http" && u.scheme != "https" && u.scheme != "file")) return "null:" + url;
        return u.scheme + "://" + u.host + ":" + u.port;
    }
    // The script host of a frame: in its parent's engine when they are of the same origin (and the parent has one)
    void makeHost(Tab& t) {
        Page& p = *t.page;
        p.sclient = std::make_unique<PageClient>(*this, t);
        if (t.parent && t.parent->page && t.parent->page->script && originOf(t) == originOf(*t.parent))
            p.script = std::make_unique<ScriptHost>(*p.doc, p.url, *p.sclient, *t.parent->page->script);
        else
            p.script = std::make_unique<ScriptHost>(*p.doc, p.url, *p.sclient);
        // what the document fetched (Resource Timing) and painted (Paint Timing) before it had a host
        std::vector<NetEntry> fetched;
        for (const NetEntry& e : p.net)
            if (!e.initiator.empty()) fetched.push_back(e);
        p.script->resourcesFetched(fetched);
        if (p.paintMs[0] >= 0) p.script->markPaintTiming(p.paintMs[0], p.paintMs[1]);
    }
    // The host of a frame's window, when it shares its parent's engine; an about:blank frame that has no document
    // yet gets its initial one at once (HTML 7.3.1: an iframe's browsing context starts with about:blank)
    ScriptHost* sharedFrameHost(Tab& f, bool create) {
        if (!f.page && create && f.frameSrc == "about:blank" && f.frameLoadPending) {
            f.frameLoadPending = false;
            std::string html = "<!DOCTYPE html><html><head></head><body></body></html>";
            auto r = load_page("about:blank", &html, nullptr);
            r->sandbox = creationSandbox(f);
            installPage(f, std::move(r));
        }
        if (!f.page || !f.page->doc || !f.parent || !f.parent->page || !f.parent->page->script) return nullptr;
        if (originOf(f) != originOf(*f.parent)) return nullptr;
        if (!f.page->script && create) makeHost(f);  // a document without scripts gets a window when it is reached
        return f.page->script.get();
    }

    // The sandboxing flags a frame's next document gets (HTML 7.1.5, determine the creation sandboxing flags): those
    // of its iframe's sandbox attribute as it is now, and its parent document's
    uint32_t creationSandbox(const Tab& t) {
        if (!t.parent || !t.frameElement) return 0;
        const std::string* attr = t.frameElement->attr("sandbox");
        return (attr ? parse_sandbox(*attr) : 0) | (t.parent->page ? t.parent->page->sandbox : 0);
    }
    // Activation notification (HTML 6.4.1): the user pressed a key or the mouse in t's document, which gives its
    // window, its ancestors and its descendants of its origin transient activation for a while (implementation-
    // defined: 5 seconds, as in others)
    void notifyActivation(Tab& t) {
        double now = now_ms();
        for (Tab* x = &t; x; x = x->parent) x->activatedAt = now;
        std::string origin = originOf(t);
        for (auto& [node, f] : t.frames) eachTab(*f, [&](Tab& x) {
            if (originOf(x) == origin) x.activatedAt = now;
        });
    }
    static bool hasTransientActivation(const Tab& t) { return t.activatedAt <= now_ms() && now_ms() < t.activatedAt + 5000; }
    static bool hasStickyActivation(const Tab& t) { return t.activatedAt != std::numeric_limits<double>::infinity(); }
    // Whether window a's document may navigate window b (HTML 7.4.2.1, allowed by sandboxing to navigate): a
    // sandboxed document only its own window and its descendants, and its top-level window only with
    // allow-top-navigation (or allow-top-navigation-by-user-activation, when the user activated it)
    static bool allowedBySandboxing(const Tab& a, const Tab& b, bool activated) {
        uint32_t flags = a.page ? a.page->sandbox : 0;
        if (!flags || &a == &b) return true;
        bool aAboveB = false, bAboveA = false;
        for (const Tab* x = b.parent; x; x = x->parent) aAboveB |= x == &a;
        for (const Tab* x = a.parent; x; x = x->parent) bAboveA |= x == &b;
        if (b.parent) return aAboveB || !(flags & SB_Navigation);
        if (bAboveA) return !(flags & (activated ? SB_TopNavigationActivated : SB_TopNavigation));
        return !(flags & SB_Navigation);
    }
    void reportBlockedNavigation(const Tab& from, const Tab& to) {
        conAdd(3, L"Unsafe attempt to initiate navigation for frame with URL '" + widen(to.page ? to.page->url : to.frameSrc) +
                      L"' from frame with URL '" + widen(from.page ? from.page->url : "") +
                      (to.parent ? L"'. The frame attempting navigation is sandboxed, and is therefore disallowed from navigating its ancestors."
                                 : L"'. The frame attempting navigation of the top-level window is sandboxed, but the flag of 'allow-top-navigation' or "
                                   L"'allow-top-navigation-by-user-activation' is not set."));
    }
    // The window a link of t's document with this target goes to (HTML 7.3.1.7, the rules for choosing a
    // navigable): null for a new top-level one. A name is looked for in t's own top-level window first.
    Tab* chooseNavigable(Tab& t, const std::string& name) {
        Tab* top = &t;
        while (top->parent) top = top->parent;
        if (name.empty() || ieq(name, "_self")) return &t;
        if (ieq(name, "_parent")) return t.parent ? t.parent : &t;
        if (ieq(name, "_top")) return top;
        if (ieq(name, "_blank")) return nullptr;
        std::function<Tab*(Tab&)> named = [&](Tab& x) -> Tab* {
            if (x.windowName == name) return &x;
            for (int id : frameIds(x))
                if (Tab* f = findTab(id))
                    if (Tab* hit = named(*f)) return hit;
            return nullptr;
        };
        if (Tab* hit = named(*top)) return hit;
        for (auto& other : tabs)
            if (other.get() != top)
                if (Tab* hit = named(*other)) return hit;
        return nullptr;
    }
    // Follow a hyperlink (HTML 4.6.4): in the window its target (or its document's base target) chooses, when this
    // document's sandboxing allows that
    // fromScript: a script's click, while that script still runs: the navigation waits until it returns
    void followHyperlink(Tab& t, Node* a, bool activated, bool fromScript = false) {
        const std::string* href = a->attr("href");
        if (!t.page || !t.page->doc || !href) return;
        std::string url = resolve_url(t.page->doc->baseUrl, *href), target;
        if (const std::string* v = a->attr("target")) target = *v;
        else
            for_each_element(t.page->doc->root.get(), [&](Node* n) {
                if (!n->is("base") || !n->attr("target")) return true;
                target = *n->attr("target");
                return false;
            });
        if (target.find_first_of("\t\n") != std::string::npos && target.find('<') != std::string::npos) target = "_blank";
        Tab* to = chooseNavigable(t, target);
        if (!to) {  // a new window, without an opener (HTML 4.6.4: links to _blank are noopener)
            if (popupAllowed(t, url, activated)) openTab(url, ieq(target, "_blank") ? "" : target, 0, t.page->url);
            return;
        }
        if (!allowedBySandboxing(t, *to, activated)) {
            reportBlockedNavigation(t, *to);
            return;
        }
        if (istarts(url, "javascript:") && originOf(*to) != originOf(t)) return;
        if (fromScript) requestNavigation(*to, url, false, t.page->url);
        else
            navigate(*to, url, true, nullptr, true, activated, &t.page->url);
    }
    // Whether t's document may open a new top-level window (HTML 7.3.1.7): not from a sandbox without allow-popups,
    // and only for a user action, whose activation it uses up (as other browsers' popup blockers do)
    bool popupAllowed(Tab& t, const std::string& url, bool activated) {
        if (t.page && (t.page->sandbox & SB_Popups)) {
            conAdd(3, L"Blocked opening '" + widen(url) + L"' in a new window because the request was made in a sandboxed frame whose 'allow-popups' permission is not set.");
            return false;
        }
        if (!activated) {
            conAdd(2, L"Blocked a popup: opening '" + widen(url) + L"' in a new window needs a click or a key press first.");
            return false;
        }
        eachTab(const_cast<Tab&>(topOf(t)), [](Tab& x) {  // (consume user activation, HTML 6.4.1: of all the windows of its tab)
            if (hasStickyActivation(x)) x.activatedAt = -std::numeric_limits<double>::infinity();
        });
        return true;
    }
    // A navigation that a script asked for, done once that script has returned (afterScript): javascript: URLs each in
    // turn (HTML 7.4.6.2 queues a task for each), any other URL the last one asked for. (Also when another window's
    // script asked, which no afterScript of this tab follows.)
    // `source`: the URL of the document that asked, when it is another window's
    void requestNavigation(Tab& to, const std::string& url, bool replace, const std::string& source = {}) {
        if (istarts(url, "javascript:")) to.jsUrls.push_back(url);
        else {
            to.navRequest = url;
            to.navReplace = replace;
            to.navPending = true;
            to.navSource = source;
        }
        scheduleScript(to, 0);
    }
    // A new tab for a page's request, made at once (its window is there for the script that asked) and loading at
    // the next safe point
    Tab& openTab(const std::string& url, const std::string& name, int opener, const std::string& source = {}) {
        Tab& n = newTab("", true);
        n.windowName = name;
        n.openerId = opener;
        n.scriptOpened = true;
        if (opener)  // (a window opened by another starts with a copy of its session storage: HTML 7.3.1.?)
            if (Tab* from = findTab(opener)) {
                int top = topOf(*from).id;
                std::vector<std::pair<std::string, std::shared_ptr<StorageArea>>> copies;
                for (auto& [key, area] : sessionAreas)
                    if (key.first == top) copies.push_back({key.second, std::make_shared<StorageArea>(*area)});
                for (auto& [origin, area] : copies) sessionAreas[{n.id, origin}] = area;
            }
        requestNavigation(n, url.empty() ? "about:blank" : url, true, source);
        return n;
    }
    // window.open (HTML 7.2.2.1, the window open steps): the window its target names, navigated when a URL was given,
    // or a new one; its id, 0 when none was opened
    int openWindow(Tab& t, const std::string& url, const std::string& target, bool noopener) {
        Tab* to = chooseNavigable(t, target);
        bool activated = hasTransientActivation(t);
        if (!to) return popupAllowed(t, url.empty() ? "about:blank" : url, activated) ? openTab(url, ieq(target, "_blank") ? "" : target, noopener ? 0 : t.id, t.page ? t.page->url : std::string()).id : 0;
        if (!allowedBySandboxing(t, *to, activated)) {
            reportBlockedNavigation(t, *to);
            return 0;
        }
        if (!url.empty() && !(istarts(url, "javascript:") && originOf(*to) != originOf(t))) requestNavigation(*to, url, false, t.page ? t.page->url : std::string());
        return to->id;
    }
    // window.close() (HTML 7.2.2.1): a top-level window that a script opened, or that has only its first document, by
    // a script of its own or of the window that opened it; closed once that script has returned
    void closeWindow(Tab& from, int id) {
        Tab* t = findTab(id);
        if (!t || t->parent) return;
        if (!(t->scriptOpened || t->hist.size() <= 1) || (t != &from && t->openerId != from.id)) {
            conAdd(2, L"Scripts may close only the windows that were opened by them.");
            return;
        }
        if (hwnd) PostMessageW(hwnd, WM_APP_CLOSE_TAB, (WPARAM)id, 0);
    }
    // A javascript: URL navigated to (HTML 7.4.6.2): its code runs in the document there, unless scripting is off
    // there, and a string it ends with replaces that document
    void runJavascriptUrl(Tab& t, const std::string& url) {
        if (!t.page || !t.page->doc || (t.page->sandbox & SB_Scripts) || (script_policy && !script_policy(t.page->url))) return;
        if (!t.page->script) {
            makeHost(t);
            t.page->script->runScripts({});
        }
        std::string html;
        if (t.page->script->evaluateJavascriptUrl(percent_decode(url.substr(11)), html)) {
            auto r = load_page(t.page->url, &html, nullptr);
            r->sandbox = creationSandbox(t);
            installPage(t, std::move(r));
        }
    }

    void startScripts(Tab& t, const std::vector<ScriptSource>& scripts) {
        if (!t.page || !t.page->doc) return;
        const Node* root = t.page->doc->root.get();
        bool media = hasMediaElements(root);
        if (t.page->sandbox & SB_Scripts) {  // scripting is disabled in it (HTML 8.1.3.4); its scripts were not fetched
            bool any = false;
            for_each_element(t.page->doc->root.get(), [&](Node* n) { return !(any = n->is("script")); });
            if (any)
                conAdd(3, L"Blocked script execution in '" + widen(t.page->url) +
                              L"' because the document's frame is sandboxed and the 'allow-scripts' permission is not set.");
            if (media) {  // (its own scripts do not run, but its videos play)
                makeHost(t);
                t.page->scripted = true;
                t.page->script->runScripts({});
                afterScript(t);
            }
            return;
        }
        if (scripts.empty() && !media && !hasHandlerAttributes(root) && !getenv("TB_INJECT_JS")) return;
        Page& p = *t.page;
        makeHost(t);
        p.scripted = true;
        if (const char* inject = getenv("TB_INJECT_JS")) {  // debugging aid: a script to run before the page's own
            std::vector<ScriptSource> all{{nullptr, inject, "injected"}};
            all.insert(all.end(), scripts.begin(), scripts.end());
            p.script->runScripts(all);
        } else
            p.script->runScripts(scripts);
        afterScript(t);
    }
    // Called whenever control comes back from page script: carries out a navigation the script asked for.
    void afterScript(Tab& t) {
        while (!t.jsUrls.empty()) {
            std::string url = t.jsUrls.front();
            t.jsUrls.erase(t.jsUrls.begin());
            runJavascriptUrl(t, url);
        }
        if (t.submitForm) {
            Node* form = t.submitForm;
            Node* by = t.submitBy;
            t.submitForm = t.submitBy = nullptr;
            if (&t == cur() && t.page) submitForm(form, by, false);
        }
        if (Node* input = t.pickFor) {
            t.pickFor = nullptr;
            if (&t == cur() && t.page) input_type(input) == "color" ? pickColor(t, input) : dateTimeInput(input) ? pickDate(t, input) : pickFiles(t, input);
        }
        if (t.navPending) {
            t.navPending = false;
            std::string url = t.navRequest, source = t.navSource;
            navigate(t, url, !t.navReplace, nullptr, true, false, source.empty() ? nullptr : &source);
        }
        if (int delta = t.traverseBy) {
            t.traverseBy = 0;
            traverse(t, delta);
        }
        invalidate();
    }
    void scheduleScript(Tab& t, double delayMs) {
        double due = now_ms() + std::max(0.0, delayMs);
        t.scriptDue = t.scriptDue < 0 ? due : std::min(t.scriptDue, due);
        if (hwnd) SetTimer(hwnd, kScriptTimerBase + t.id, (UINT)std::max(1.0, t.scriptDue - now_ms()), nullptr);
    }
    // The resize steps (CSSOM View, 13.1): the viewport has another size than the page's scripts last saw, so the
    // window gets a resize event, then the visual viewport
    void noticeResize(Tab& t) {
        if (!t.page || !t.page->script) return;
        float w = viewW(t), h = viewH(t);
        if (w == t.viewSeenW && h == t.viewSeenH) return;
        t.viewSeenW = w, t.viewSeenH = h;
        t.page->script->resizeSteps();
        afterScript(t);
    }
    // Evaluate media queries and report changes (HTML 8.1.7.3, update the rendering, after the resize and scroll
    // steps): the MediaQueryLists of the tab's document and its frames' whose answer changed get a change event
    void noticeMedia(Tab& t) {
        std::vector<int> ids;
        eachTab(t, [&](Tab& x) { ids.push_back(x.id); });
        for (int id : ids)  // (a script may take a frame away)
            if (Tab* x = findTab(id); x && x->page && x->page->script && x->page->script->evaluateMediaQueries())
                if ((x = findTab(id))) afterScript(*x);  // (only when scripts ran: it asks for a repaint)
    }
    // The resize observer steps (HTML 8.1.7.3, update the rendering, after the animation frame callbacks) of the tab's
    // document and its frames'
    void noticeResizeObservations(Tab& t) {
        std::vector<int> ids;
        eachTab(t, [&](Tab& x) { ids.push_back(x.id); });
        for (int id : ids)  // (a script may take a frame away)
            if (Tab* x = findTab(id); x && x->page && x->page->script && x->page->script->resizeObservations())
                if ((x = findTab(id))) afterScript(*x);
    }
    // The page was scrolled since its scripts were last told: the document gets a scroll event, which bubbles to the
    // window (CSSOM View, scrolling events), and fixed boxes are laid out again where the viewport is now. Called
    // between tasks and before a frame is painted, never from inside a script.
    void noticeScroll(Tab& t) {
        if (!t.page || t.scroll == t.scrollSeen) return;
        t.scrollSeen = t.scroll;
        if (t.page->lo.fixed) t.page->scrollDirty = true;
        fireEvent(t, t.page->doc->root.get(), "scroll", true, false);
    }
    // animationstart, animationiteration, animationend and transitionend (CSS Animations 1, 4.2; CSS Transitions 1,
    // 6): each animation's phase and iteration now against what was seen at the last frame
    void animationEvents(Tab& t) {
        if (!t.page) return;
        if (!t.page->script) {  // no one to tell
            t.page->animEventsPending = false;
            return;
        }
        Page& p = *t.page;
        advance_animation_clock();  // (a frame)
        double now = animation_now();
        std::vector<std::tuple<Node*, std::string, std::string, double>> events;  // node, type, name, elapsed seconds
        bool pending = false;
        for (Node* n : p.animatedNodes) {
            NodeAnim& na = *n->anim;
            if (n->style && n->style->animations) {
                const auto& list = *n->style->animations;
                if (na.seen.size() != list.size()) na.seen.assign(list.size(), {-1, -1});
                for (size_t i = 0; i < list.size(); ++i) {
                    const AnimationDecl& d = list[i];
                    double start = animation_start(na, d.name, now);
                    int phase, iteration;
                    double elapsed;
                    animation_phase(d, start, now, phase, iteration, elapsed);
                    auto& [lastIter, lastPhase] = na.seen[i];
                    if (phase >= 1 && lastPhase < 1) events.emplace_back(n, "animationstart", d.name, d.delay < 0 ? -d.delay / 1000 : 0);
                    if (phase == 1 && lastPhase == 1 && iteration > lastIter)
                        events.emplace_back(n, "animationiteration", d.name, iteration * d.duration / 1000);
                    if (phase == 2 && lastPhase < 2) events.emplace_back(n, "animationend", d.name, elapsed);
                    lastIter = iteration;
                    lastPhase = phase;
                    pending = pending || phase < 2;
                }
            }
            pending = pending || !na.transitions.empty();
            for (auto it = na.transitions.begin(); it != na.transitions.end();) {
                if (now >= it->start + it->delay + it->duration) {
                    events.emplace_back(n, "transitionend", !it->property.empty() ? it->property : it->transform ? "transform" : "opacity", it->duration / 1000);
                    if (!it->property.empty()) {  // (styled once more, at its end value)
                        n->styleDirty = true;
                        p.doc->restyleSome = true;
                    }
                    it = na.transitions.erase(it);
                } else
                    ++it;
            }
        }
        p.animEventsPending = pending;
        for (auto& [n, type, name, elapsed] : events) {
            if (t.page.get() != &p || !p.script) break;
            p.script->animationEvent(n, type, name, elapsed);
        }
        afterScript(t);
    }
    void runScriptTimers(Tab& t) {
        t.scriptDue = -1;
        if (t.frameLoadPending) {  // a frame's document to load, asked for by its parent's layout
            t.frameLoadPending = false;
            if (!t.navPending) {  // (unless a script asked for another one first)
                t.nextContainerNav = true;
                navigate(t, t.frameSrc, true);
                t.nextContainerNav = false;
                return;
            }
        }
        if (t.navPending || !t.jsUrls.empty()) {  // another window's script navigated this one
            afterScript(t);
            if (t.frameLoadPending || t.loading) return;
        }
        if (!t.storageNotes.empty()) {  // storage events: to the document that is here now, if still of that origin
            std::vector<Tab::StorageNote> notes;
            notes.swap(t.storageNotes);
            int id = t.id;
            for (auto& n : notes) {
                Tab* x = findTab(id);
                if (!x || !x->page || !x->page->script || originOf(*x) != n.origin) break;
                auto ptr = [](const std::optional<std::u16string>& s) { return s ? &*s : nullptr; };
                x->page->script->storageEvent(n.local, ptr(n.key), ptr(n.oldValue), ptr(n.newValue), n.url);
                if ((x = findTab(id))) afterScript(*x);
            }
            if (!findTab(id)) return;
        }
        if (!t.inbox.empty()) {  // messages from other windows: to the document that is here now, if its origin is the one asked for
            std::vector<Tab::Message> got;
            got.swap(t.inbox);
            for (auto& m : got) {
                if (!t.page || !t.page->script) break;
                if (m.targetOrigin != "*" && m.targetOrigin != t.page->script->origin()) continue;
                t.page->script->windowMessage(m.data, m.origin, m.source);
                afterScript(t);
            }
        }
        noticeScroll(t);
        if (!t.page) return;
        int parentId = t.parent ? t.parent->id : 0, id = t.id;
        takeLate(t);
        if (t.page && t.page->script) {
            t.page->script->pump();
            afterScript(t);
        }
        if (Tab* self = findTab(id)) containerLoad(*self);
        // what this frame got may let its parent's load event come (an iframe delays it, HTML 4.8.5); (found again:
        // a script may have taken the frame away)
        if (Tab* up = parentId ? findTab(parentId) : nullptr; up && up->page && up->page->script && up->page->script->loadOutstanding())
            scheduleScript(*up, 0);
    }
    // Headless mode has no message loop: serve timers here for a bounded time.
    void pumpScripts(Tab& root, double budgetMs) {
        double end = now_ms() + budgetMs, nextFrame = 0;
        int rootId = root.id;
        while (now_ms() < end) {
            Tab* top = findTab(rootId);
            if (!top) break;
            if (headless && now_ms() >= nextFrame) {  // (a frame, as a window paints about 60 times a second)
                frameSteps(*top);
                if (!(top = findTab(rootId))) break;
                renderingUpdate(*top);
                nextFrame = now_ms() + 16;
                if (!(top = findTab(rootId))) break;
            }
            std::vector<int> ids;
            double wait = 1e9;
            eachTab(*top, [&](Tab& t) {
                bool busy = t.page && ((t.page->script && t.page->script->busy()) || lateBusy(*t.page));
                if (t.scriptDue < 0 && !busy) return;
                double w = t.scriptDue < 0 ? 5 : t.scriptDue - now_ms();
                if (busy) w = std::min(w, 5.0);
                if (t.page && !t.page->animatedNodes.empty()) w = std::min(w, 16.0);  // animation frames, for their events
                wait = std::min(wait, w);
                ids.push_back(t.id);
            });
            if (ids.empty() || now_ms() + std::max(0.0, wait) > end) break;
            if (headless) wait = std::min(wait, nextFrame - now_ms());  // (the frames go on while it waits for a timer)
            if (wait > 0) Sleep((DWORD)wait + 1);
            for (int id : ids)  // (a script may have taken a frame away)
                if (Tab* t = findTab(id)) {
                    animationEvents(*t);
                    if ((t = findTab(id))) runScriptTimers(*t);
                }
        }
    }
    // ---- Paint Timing
    // Whether page p, as last laid out, has an element that is paintable (Paint Timing 2: being rendered, visible,
    // it and its ancestors not fully transparent, its box meeting the document's scrolling area, which starts at 0, 0),
    // and one that is also contentful: with a text child that is not all white space, a picture that has come (an
    // img, a video's frame), a background picture that has come and is not sized to nothing, a canvas with a context,
    // an svg with graphics, an input with a value attribute, or a pseudo-element with such text
    void paintedContent(Page& p, bool& paintable, bool& contentful) {
        paintable = contentful = false;
        if (!p.doc || !p.doc->root) return;
        auto rendered = [](const Node* n) {
            return n && n->hasBox && n->style && !n->style->invisible && n->style->alpha > 0 && n->bw > 0 && n->bh > 0 && n->bx + n->bw > 0 &&
                   n->by + n->bh > 0;
        };
        auto textIn = [](const Node* n) {
            for (auto& k : n->kids)
                if (k->type == Node::T::Text && k->text.find_first_not_of(" \t\n\f\r") != std::string::npos) return true;
            return false;
        };
        auto came = [&](int i) { return i >= 0 && i < (int)p.images.size() && p.images[i].w > 0 && p.images[i].h > 0; };
        auto pictureOf = [&](const Node* n) {
            auto it = p.imgNode.find(n);
            return it != p.imgNode.end() && came(it->second);
        };
        auto backgroundPicture = [&](const Node* n) {
            const Background* bg = n->style->bgImages.get();
            if (!bg) return false;
            for (size_t i = 0; i < bg->images.size(); ++i) {
                if (bg->images[i].k != BgImage::Url || bg->images[i].url.empty()) continue;
                if (!bg->size.empty()) {
                    const BgSize& s = bg->size[i % bg->size.size()];
                    auto none = [](const Len& l) { return l.definite() && !l.expr && l.v == 0 && l.off == 0; };
                    if (s.mode == 0 && (none(s.w) || none(s.h))) continue;
                }
                auto it = p.imgByUrl.find(resolve_url(p.doc->baseUrl, bg->images[i].url));
                if (it != p.imgByUrl.end() && came(it->second)) return true;
            }
            return false;
        };
        auto svgGraphics = [](const Node* svg) {
            static const char* graphics[] = {"rect", "circle", "ellipse", "line", "polyline", "polygon", "path", "text", "image", "use", "foreignobject"};
            static const char* unrendered[] = {"defs", "symbol", "clippath", "mask", "pattern", "marker", "lineargradient", "radialgradient", "filter"};
            std::vector<const Node*> st{svg};
            while (!st.empty()) {
                const Node* n = st.back();
                st.pop_back();
                for (auto& k : n->kids) {
                    if (k->type != Node::T::Element || (k->style && k->style->display == Display::None)) continue;
                    if (std::any_of(std::begin(unrendered), std::end(unrendered), [&](const char* u) { return k->name == u; })) continue;
                    if (std::any_of(std::begin(graphics), std::end(graphics), [&](const char* g) { return k->name == g; })) return true;
                    st.push_back(k.get());
                }
            }
            return false;
        };
        std::vector<Node*> st{p.doc->root.get()};
        while (!st.empty() && !contentful) {
            Node* n = st.back();
            st.pop_back();
            for (auto& k : n->kids) st.push_back(k.get());
            if (n->shadow) st.push_back(n->shadow.get());
            if (n->type != Node::T::Element || !rendered(n)) continue;
            paintable = true;
            const std::string* value = n->is("input") ? n->attr("value") : nullptr;
            contentful = textIn(n) || (n->shadow && textIn(n->shadow.get())) || ((n->is("img") || n->is("video")) && pictureOf(n)) ||
                         backgroundPicture(n) || (n->is("canvas") && p.script && p.script->canvasHasContext(n)) ||
                         (n->ns == 1 && n->name == "svg" && svgGraphics(n)) || (value && !value->empty());
            for (const Node* pseudo : {n->marker.get(), n->before.get(), n->after.get()})
                contentful = contentful || (rendered(pseudo) && textIn(pseudo));
        }
    }
    // Mark paint timing (Paint Timing 5.3.3) for t's document at a rendering update, when it is shown: its first
    // paint and first contentful paint, each once it has what it needs, reported to its script host
    void markPaintTiming(Tab& t) {
        if (!t.page || !tabShown(t)) return;
        Page& p = *t.page;
        if (p.paintMs[1] < 0) {
            bool paintable, contentful;
            paintedContent(p, paintable, contentful);
            double now = now_ms();
            if (paintable && p.paintMs[0] < 0) p.paintMs[0] = now;
            if (contentful) p.paintMs[1] = now;
        }
        int had = (p.paintMs[0] >= 0 ? 1 : 0) | (p.paintMs[1] >= 0 ? 2 : 0);
        if (p.script && (p.script->paintsToReport() & had)) p.script->markPaintTiming(p.paintMs[0], p.paintMs[1]);
    }
    // The steps of updating the rendering (HTML 8.1.7.3) that run scripts, before a frame is painted: resize, scroll,
    // media queries, then resize observers (animation frame callbacks run as timers here, not among these steps)
    void frameSteps(Tab& t) {
        int id = t.id;
        noticeResize(t);
        Tab* x = findTab(id);
        if (x) noticeScroll(*x);
        if ((x = findTab(id))) noticeMedia(*x);
        if ((x = findTab(id))) noticeResizeObservations(*x);
    }
    // The part of updating the rendering (HTML 8.1.7.3) this browser does at each frame (a window, after it paints):
    // the documents of the tab in front that have a rendering opportunity (its own, and those of its frames whose
    // iframe is laid out) are laid out, and their paint timing marked
    void renderingUpdate(Tab& t) {
        ensureLayout(t);
        markPaintTiming(t);
        if (!t.page) return;
        std::vector<int> shown;
        for (auto& [node, f] : t.frames)
            for (auto& it : t.page->lo.items)
                if (it.k == DItem::K::Frame && it.node == node) {
                    shown.push_back(f->id);
                    break;
                }
        for (int id : shown)
            if (Tab* f = findTab(id)) renderingUpdate(*f);
    }
    // Headless: lays the page out and waits, for a bounded time, for what the layout asked to be fetched.
    void settle(Tab& t, double budgetMs) {
        double end = now_ms() + budgetMs;
        for (;;) {
            bool busy = false;
            eachTab(t, [&](Tab& x) {
                ensureLayout(x);
                busy = busy || (x.page && lateBusy(*x.page)) || x.frameLoadPending;
            });
            if (!busy || now_ms() >= end) break;
            pumpScripts(t, std::min(300.0, end - now_ms()));
        }
    }
    // Sends a DOM event to the page's scripts. Returns false when a listener cancelled the default action.
    // A mouse or pointer event at the page, for the pointer at window point x, y
    bool firePointer(Tab& t, Node* target, const char* type, float x, float y, int button, int buttons, bool ctrl, Node* related = nullptr) {
        if (!t.page || !t.page->script || !target) return true;
        RectF cr = contentRect();
        ScriptHost::PointerInfo info;
        info.clientX = x - cr.l;
        info.clientY = y - cr.t;
        info.pageX = info.clientX;
        info.pageY = info.clientY + t.scroll;
        info.offsetX = info.pageX - target->bx;
        info.offsetY = info.pageY - target->by;
        POINT sp{(LONG)x, (LONG)y};  // (the window's client point on the screen; headless, the window is at 0, 0)
        if (hwnd) ClientToScreen(hwnd, &sp);
        info.screenX = (float)sp.x;
        info.screenY = (float)sp.y;
        info.button = button;
        info.buttons = buttons;
        info.detail = std::string(type).find("click") != std::string::npos || std::string(type).find("down") != std::string::npos ||
                              std::string(type).find("up") != std::string::npos ? 1 : 0;
        info.ctrl = ctrl;
        info.shift = GetKeyState(VK_SHIFT) < 0;
        info.alt = GetKeyState(VK_MENU) < 0;
        info.related = related;
        bool go = t.page->script->pointerEvent(target, type, info);
        afterScript(t);
        return go;
    }
    // What a click at a point is aimed at: a form control there, else the element on top, or the link it is in
    Node* pointerTargetAt(Page& p, float x, float y, float dx, float dy) {
        int wi = widgetAt(dx, dy);
        Node* widgetNode = wi >= 0 ? p.lo.widgets[wi].node : nullptr;
        Node* linkNode = linkAt(x, y);
        Node* target = widgetNode ? widgetNode : nodeAt(p, dx, dy);
        if (linkNode && !widgetNode) {
            bool inside = false;
            for (Node* n = target; n; n = n->parent) inside |= n == linkNode;
            if (!inside) target = linkNode;
        }
        return target;
    }
    bool fireEvent(Tab& t, Node* target, const char* type, bool bubbles = true, bool cancelable = true) {
        if (!t.page || !t.page->script) return true;
        bool go = t.page->script->dispatch(target, type, bubbles, cancelable);
        afterScript(t);
        return go;
    }
    // Whether an element can be seen at a document point that is inside its box. It cannot where a box further up
    // that clips its content (CSS Overflow 3) does not hold the point: content that is clipped away, or scrolled out
    // of view, is not there to be clicked. An absolutely positioned box is clipped only from its containing block
    // upwards, and a fixed one not at all.
    bool visibleAt(Page& p, const Node* n, float dx, float dy) {
        enum { Clipped, UntilPositioned, Never } by = Clipped;
        for (const Node* e = n; e; e = flat_parent(e)) {
            if (!e->style) continue;
            const Style& st = *e->style;
            if (e != n && e->hasBox) {
                if (by == UntilPositioned && st.position != 0) by = Clipped;  // the containing block
                bool clips = st.overflow != 0 && e != p.doc->body && e != p.doc->html;
                if (by == Clipped && clips && (dx < e->bx || dx >= e->bx + e->bw || dy < e->by || dy >= e->by + e->bh)) return false;
            }
            if (st.position == 3) by = Never;
            else if (st.position == 2 && by == Clipped) by = UntilPositioned;
        }
        return true;
    }
    // Whether an element can be the target of the pointer: not when invisible or with pointer-events: none (CSS UI 4,
    // 5.2.1), which its descendants may still override
    static bool hitTarget(const Node* n) { return !n->style || (!n->style->invisible && !n->style->noPointer); }
    // The element at a document point that is painted on top: of the boxes that contain the point, the one in the
    // highest paint layer, and within a layer the one that comes last in the tree.
    Node* nodeAt(Page& p, float dx, float dy) {
        Node* best = p.doc->body;
        std::vector<Node*> st{p.doc->root.get()};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            bool inside = n->type == Node::T::Element && n->hasBox && dx >= n->bx && dx < n->bx + n->bw && dy >= n->by && dy < n->by + n->bh && hitTarget(n);
            if (inside && n->layer >= best->layer && visibleAt(p, n, dx, dy)) best = n;
            if (Node* b = n->backdrop.get(); b && b->hasBox && hitTarget(b) && b->layer >= best->layer && dx >= b->bx && dx < b->bx + b->bw &&
                                             dy >= b->by && dy < b->by + b->bh)
                best = n;  // its ::backdrop: a part of it
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
            if (n->shadow) st.push_back(n->shadow.get());
        }
        return best;
    }

    // Every element whose box holds a document point and can be seen there, the one painted on top first
    std::vector<Node*> nodesAt(Page& p, float dx, float dy) {
        std::vector<std::pair<Node*, size_t>> hits;  // with their place in tree order
        std::vector<Node*> st{p.doc->root.get()};
        size_t order = 0;
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            ++order;
            if (n->type == Node::T::Element && n->hasBox && hitTarget(n) && dx >= n->bx && dx < n->bx + n->bw && dy >= n->by && dy < n->by + n->bh && visibleAt(p, n, dx, dy))
                hits.push_back({n, order});
            else if (Node* b = n->backdrop.get(); b && b->hasBox && hitTarget(b) && dx >= b->bx && dx < b->bx + b->bw && dy >= b->by && dy < b->by + b->bh)
                hits.push_back({n, order});
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
            if (n->shadow) st.push_back(n->shadow.get());
        }
        std::stable_sort(hits.begin(), hits.end(), [](auto& a, auto& b) { return a.first->layer != b.first->layer ? a.first->layer > b.first->layer : a.second > b.second; });
        std::vector<Node*> out;
        for (auto& h : hits) out.push_back(h.first);
        return out;
    }

    float viewportW() const { return std::max(200.f, contentRect().w() - kSbW); }

    Sheet* editedSheet(Page& p, const Node* owner, const std::string& css, const std::string& baseUrl) {
        Page::EditedSheet& e = p.editedSheets[owner];
        if (!e.sheet || e.text != css) {
            e.text = css;
            e.sheet = std::make_unique<Sheet>(parse_sheet(css, baseUrl));
        }
        return e.sheet.get();
    }
    // A style sheet of the document's own (a <style> element's, or one a script made), its URLs relative to the
    // document (CSS Values 4, 4.5.1)
    Sheet* sheetFromText(Page& p, const std::string& css) {
        auto& sheet = p.sheetCache["t:" + css];
        if (!sheet) sheet = std::make_unique<Sheet>(parse_sheet(css, p.doc ? p.doc->baseUrl : std::string()));
        return sheet.get();
    }

    // ---- style sheets and pictures that are asked for after the page was loaded
    void requestLate(Page& p, const std::string& url, bool image, const char* initiator) {
        queueLate(p, url, image ? 1 : 0, initiator);
        startLate(p);
    }
    // Style sheets and fonts are fetched before pictures, as browsers give them a higher priority: what styles the
    // page (and what scripts wait for, through a sheet's load event) does not queue behind a page full of pictures
    void queueLate(Page& p, const std::string& url, uint8_t kind, const char* initiator) {
        auto at = p.lateQueue.end();
        if (kind != 1) at = std::find_if(p.lateQueue.begin(), p.lateQueue.end(), [](const auto& q) { return q.kind == 1; });
        p.lateQueue.insert(at, {url, kind, initiator});
    }
    // The @font-face rules of a sheet: each family gets a name of the page's own, and the file of each face that
    // covers Latin text is fetched (the first source in a format DirectWrite reads)
    // The name the page's own family of a web font goes by (each page's are apart)
    std::wstring webFamily(Page& p, const std::string& family) {
        static int scopes = 0;
        if (!p.fontScope) p.fontScope = ++scopes;
        std::string fam = lower(family);
        std::wstring name = L"wf" + std::to_wstring(p.fontScope) + L"-" + widen(fam);
        p.webFamilies.emplace(fam, name);
        return name;
    }
    void requestFonts(Page& p, const Sheet& sheet) {
        for (const FontFace& face : sheet.fontFaces) {
            if (!face.unicodeRange.empty() && !covers_latin(face.unicodeRange)) continue;
            std::wstring name = webFamily(p, face.family);
            for (auto& [src, format] : face.src) {
                if (istarts(src, "local:")) continue;
                if (!format.empty() && format != "woff2" && format != "woff" && format != "truetype" && format != "opentype" &&
                    format != "woff2-variations" && format != "woff-variations" && format != "truetype-variations" &&
                    format != "opentype-variations")
                    continue;
                std::string url = resolve_url(p.doc->baseUrl, src);
                auto& fams = p.fontFamiliesOf[url];
                if (std::find(fams.begin(), fams.end(), name) == fams.end()) fams.push_back(name);
                if (fams.size() == 1 && !p.fontRequested.count(url)) {
                    p.fontRequested.insert(url);
                    queueLate(p, url, 2, "css");
                    startLate(p);
                }
                break;
            }
        }
    }
    // Whether a unicode-range takes in the basic Latin letters (CSS Fonts 4, 4.5)
    static bool covers_latin(const std::string& ranges) {
        size_t i = 0;
        while (i < ranges.size()) {
            size_t comma = ranges.find(',', i);
            if (comma == std::string::npos) comma = ranges.size();
            std::string r = lower(trim(std::string_view(ranges).substr(i, comma - i)));
            i = comma + 1;
            if (!istarts(r, "u+")) continue;
            r = r.substr(2);
            unsigned long lo, hi;
            size_t dash = r.find('-');
            if (r.find('?') != std::string::npos) {
                std::string a = r, b = r;
                for (auto& ch : a)
                    if (ch == '?') ch = '0';
                for (auto& ch : b)
                    if (ch == '?') ch = 'f';
                lo = strtoul(a.c_str(), nullptr, 16), hi = strtoul(b.c_str(), nullptr, 16);
            } else if (dash != std::string::npos) {
                lo = strtoul(r.substr(0, dash).c_str(), nullptr, 16), hi = strtoul(r.substr(dash + 1).c_str(), nullptr, 16);
            } else
                lo = hi = strtoul(r.c_str(), nullptr, 16);
            if (lo <= 0x61 && hi >= 0x41) return true;
        }
        return false;
    }
    void startLate(Page& p) {
        while (!p.lateQueue.empty() && p.late->inFlight < 6) {
            auto [url, kind, initiator] = p.lateQueue.front();
            bool image = kind == 1, font = kind == 2;
            p.lateQueue.pop_front();
            if (++p.lateCount > 600) {  // a page that never stops asking: the rest count as failed
                std::lock_guard<std::mutex> g(p.late->lock);
                p.late->done.emplace_back();
                p.late->done.back().url = url;
                p.late->done.back().image = image;
                continue;
            }
            FetchOpts opts;
            opts.referrer = p.url;
            Url du = Url::parse(p.url);
            opts.firstPartySite = du.valid && !du.host.empty() ? site_of(du.host) : std::string("local");
            opts.purpose = image ? FetchOpts::For::Image : FetchOpts::For::Style;
            ++p.late->inFlight;
            std::thread([late = p.late, wake = p.wake, url = url, image = image, font = font, opts, initiator = initiator, origin = p.originText] {
                LateLoads::Done d;
                d.url = url;
                d.image = image;
                d.font = font;
                FetchResult f = fetch(url, opts);
                d.net = net_entry(url, f, "", initiator, origin, false);
                d.ok = f.error.empty() && f.status < 400;
                if (d.ok && font) {
                    d.fontBytes = std::move(f.body);
                } else if (d.ok && image) {
                    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                    d.picture.url = url;
                    d.picture.responseUrl = f.finalUrl.empty() ? url : f.finalUrl;
                    d.ok = decode_image(f.body, d.picture);
                    if (!d.ok) d.net.error = "decode failed";
                    CoUninitialize();
                } else if (d.ok) {
                    d.sheetText = bytes_to_utf8(f.body, f.contentType);
                    d.sheet = std::make_unique<Sheet>(parse_sheet(d.sheetText, url));
                }
                {
                    std::lock_guard<std::mutex> g(late->lock);
                    late->done.push_back(std::move(d));
                }
                --late->inFlight;
                if (wake) wake();
            }).detach();
        }
    }
    // Whether a frame's document has yet to finish loading: it is still to come, or its load event is (which waits
    // for its sheets, pictures and frames; without scripts run, those are still coming), or then its iframe's. (Lazy
    // frames far from the view have no frame yet, and do not delay anything: HTML 2.5.7.)
    bool frameLoading(Tab& f) { return f.containerLoadOwed || documentLoading(f); }
    bool documentLoading(Tab& f) {
        if (f.frameLoadPending || f.loading || !f.page) return true;
        if (f.page->scripted) return f.page->script && f.page->script->loadOutstanding();
        if (lateBusy(*f.page)) return true;
        for (auto& [node, sub] : f.frames)
            if (frameLoading(*sub)) return true;
        return false;
    }
    bool lateBusy(Page& p) {
        if (p.late->inFlight > 0 || !p.lateQueue.empty() || !p.lateEvents.empty()) return true;
        std::lock_guard<std::mutex> g(p.late->lock);
        return !p.late->done.empty();
    }
    // Puts what the fetch threads have brought into the page, and tells the elements that were waiting for it.
    void takeLate(Tab& t) {
        Page* p = t.page.get();
        std::vector<LateLoads::Done> done;
        {
            std::lock_guard<std::mutex> g(p->late->lock);
            done.swap(p->late->done);
        }
        std::vector<std::pair<Node*, bool>> events;
        events.swap(p->lateEvents);
        if (done.empty() && events.empty()) return;
        for (auto& d : done) {
            if (!d.net.url.empty()) p->net.push_back(d.net);
            if (!d.net.initiator.empty() && p->script) p->script->resourcesFetched({d.net});
            if (d.font) {
                for (const std::wstring& name : p->fontFamiliesOf[d.url])
                    if (d.ok && ts.addWebFont(name, d.fontBytes)) ++p->webFontsLoaded;
            } else if (d.image) {
                p->imgByUrl[d.url] = (int)p->images.size();
                finishSvgPicture(d.picture, contentRect().w(), contentRect().h());
                p->images.push_back(std::move(d.picture));
            } else {
                p->sheetCache["u:" + d.url] = d.ok ? std::move(d.sheet) : std::make_unique<Sheet>();
                if (d.ok) p->sheetSource[d.url] = std::move(d.sheetText);
                if (!d.ok) p->sheetFailed.insert(d.url);
            }
            auto w = p->waiting.find(d.url);
            if (w == p->waiting.end()) continue;
            for (Node* n : w->second) events.push_back({n, d.ok});
            p->waiting.erase(w);
        }
        if (!done.empty()) {
            p->layoutW = -1;
            p->domDirty = true;
        }
        startLate(*p);
        for (auto& [node, ok] : events) {
            if (t.page.get() != p || !p->script) break;  // a handler navigated away
            fireEvent(t, node, ok ? "load" : "error", false, false);
        }
        invalidate();
    }
    // An <img> shows the picture its source names now. One that has not been asked for yet is fetched; `tell`:
    // a script set the source, so a load or error event is owed even when the picture is already here.
    void bindImage(Page& p, Node* n, bool tell) {
        std::string source = image_source(n);
        if (source.empty()) {
            p.imgNode.erase(n);
            return;
        }
        std::string url = resolve_url(p.doc->baseUrl, source);
        auto it = p.imgByUrl.find(url);
        if (it == p.imgByUrl.end()) {
            p.imgByUrl[url] = -1;
            p.waiting[url].push_back(n);
            p.imgNode.erase(n);
            requestLate(p, url, true, "img");
        } else if (it->second < 0) {
            auto& w = p.waiting[url];
            if (std::find(w.begin(), w.end(), n) == w.end()) w.push_back(n);
            p.imgNode.erase(n);
        } else {
            p.imgNode[n] = it->second;
            if (tell) {
                p.lateEvents.push_back({n, p.images[it->second].w > 0});
                if (p.wake) p.wake();
            }
        }
    }
    // Whether an element with loading=lazy waits (HTML 2.5.7, will lazy load element steps): with scripting enabled
    // in its document (whether or not it has scripts), until it comes within 1250px of the view (as other browsers'
    // margin); one not laid out (display: none) waits
    static bool lazyFar(const Page& p, const Node* n) {
        const std::string* loading = n->attr("loading");
        bool scripting = !(p.sandbox & SB_Scripts) && (!script_policy || script_policy(p.url));
        if (!loading || lower(*loading) != "lazy" || !scripting || p.imgNode.count(n)) return false;
        const float margin = 1250;
        return !n->hasBox || n->by > p.viewTop + p.viewH + margin || n->by + n->bh < p.viewTop - margin;
    }
    // The view moved or the page was laid out: lazy pictures and frames that came near it load
    void lazyCheck(Tab& t) {
        if (!t.page) return;
        Page& p = *t.page;
        p.viewTop = t.scroll;
        p.viewH = viewH(t);
        if (p.lazyWaiting) bindImages(p);
        if (t.lazyFrames) syncFrames(t);
    }
    void bindImages(Page& p) {
        p.lazyWaiting = 0;
        auto ask = [&](const std::string& source, const char* initiator) {  // (a picture that is not an element's own: no events)
            std::string url = resolve_url(p.doc->baseUrl, source);
            if (p.imgByUrl.count(url)) return;
            p.imgByUrl[url] = -1;
            requestLate(p, url, true, initiator);
        };
        std::vector<Node*> st{p.doc->root.get()};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            if (n->is("img") || (n->ns == 1 && n->name == "image")) {
                if (lazyFar(p, n)) ++p.lazyWaiting;
                else bindImage(p, n, false);
            }
            if (std::string source = fe_image_source(n); !source.empty()) ask(source, "other");  // (Filter Effects 1, 9.15)
            if (n->style && n->style->display == Display::ListItem && !n->style->listImage.empty()) ask(n->style->listImage, "css");  // (a marker's picture)
            // the pictures of background-image (CSS Backgrounds 3, 2.1) and mask-image (CSS Masking 1, 7), on ::before
            // and ::after boxes too
            for (const Node* box : {static_cast<const Node*>(n), static_cast<const Node*>(n->before.get()), static_cast<const Node*>(n->after.get())}) {
                if (!box || !box->style) continue;
                for (const Background* layers : {box->style->bgImages.get(), box->style->mask.get()}) {
                    if (!layers) continue;
                    for (auto& im : layers->images)
                        if (im.k == BgImage::Url && !im.url.empty()) ask(im.url, "css");
                }
            }
            if (n->shadow) st.push_back(n->shadow.get());
            for (auto& k : n->kids) st.push_back(k.get());
        }
    }

    void restyle(Page& p, float vw, float vh) {
        double t0 = now_ms();
        userState(p, true);
        collectSheets(p);
        ts.setWebFamilies(&p.webFamilies, ((uint64_t)p.fontScope << 32) | (uint32_t)p.webFontsLoaded);
        p.styles.compute(*p.doc, vw, vh);
        ts.setWebFamilies(nullptr, 0);
        p.doc->restyleAll = p.doc->restyleSome = p.doc->sheetsMoved = false;
        afterRestyle(p, t0);
    }
    // Gives the style engine the page's sheets: the user agent's, then each tree's in order
    void collectSheets(Page& p) {
        StyleEngine& se = p.styles;
        se.clearSheets();
        se.add(&ua_sheet(), true);
        if (p.doc->quirks) se.add(&quirks_sheet(), true);
        // A sheet comes after the sheets it imports (CSS Cascade 5, 2), which are fetched the first time they are
        // needed; the page is styled again when they arrive. An import's layer and media hold for all it imports.
        // owner: the <style> or <link> whose sheet it is (imports and adopted sheets have none)
        std::function<void(Sheet*, const Node*, const std::string&, const MediaQuery*, int, const Node*)> addSheet =
            [&](Sheet* sheet, const Node* scope, const std::string& layer, const MediaQuery* media, int depth, const Node* owner) {
                for (auto& im : sheet->imports) {
                    if (depth >= 4) break;
                    std::string url = resolve_url(p.doc->baseUrl, im.url);
                    auto it = p.sheetCache.find("u:" + url);
                    if (it == p.sheetCache.end()) {
                        p.sheetCache["u:" + url] = nullptr;
                        requestLate(p, url, false, "css");
                        continue;
                    }
                    if (!it->second) continue;  // still on its way
                    std::string inner = layer;
                    if (im.layer >= 0) inner = layer.empty() ? sheet->layers[im.layer] : layer + "." + sheet->layers[im.layer];
                    addSheet(it->second.get(), scope, inner, im.media >= 0 ? &sheet->media[im.media] : media, depth + 1, nullptr);
                }
                if (!sheet->fontFaces.empty()) requestFonts(p, *sheet);
                se.add(sheet, false, scope, layer, media, owner);
            };
        // The page's sheets, in tree order: every <style>, and every linked sheet that has arrived, wherever it is
        // now. One inside a shadow tree styles that tree only.
        std::deque<MediaQuery>& mediaAttrs = p.mediaAttrs;
        mediaAttrs.clear();
        std::unordered_set<Node*> linksNow;
        std::vector<Node*> st{p.doc->root.get()};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            if (n->type == Node::T::Element && (n->name == "style" || n->name == "link") && !n->attr("disabled")) {
                Sheet* sheet = nullptr;
                if (n->name == "style") {
                    std::string text = text_content(n);
                    const std::string* edited = p.script ? p.script->sheetEdit(n, text) : nullptr;
                    if (edited) sheet = editedSheet(p, n, *edited, p.doc->baseUrl);
                    else {
                        auto& known = p.styleElementSheets[n];
                        if (!known.second || known.first != text) known = {text, sheetFromText(p, text)};
                        sheet = known.second;  // its media attribute gates it below
                    }
                } else if (std::string href = stylesheet_href(n); !href.empty()) {
                    std::string url = resolve_url(p.doc->baseUrl, href);
                    linksNow.insert(n);
                    std::string& asked = p.linkSheetUrl[n];
                    bool owed = asked != url;
                    asked = url;
                    auto it = p.sheetCache.find("u:" + url);
                    if (it == p.sheetCache.end()) {
                        p.sheetCache["u:" + url] = nullptr;
                        p.waiting[url].push_back(n);
                        requestLate(p, url, false, "link");
                    } else if (!it->second) {
                        if (owed) p.waiting[url].push_back(n);  // on its way for another link
                    } else {
                        sheet = it->second.get();
                        if (owed) p.lateEvents.push_back({n, !p.sheetFailed.count(url)});
                        auto source = p.sheetSource.find(url);
                        if (p.script && source != p.sheetSource.end())
                            if (const std::string* edited = p.script->sheetEdit(n, source->second)) sheet = editedSheet(p, n, *edited, url);
                    }
                }
                if (sheet) {
                    const MediaQuery* gate = nullptr;  // the media attribute (HTML 4.2.4)
                    if (const std::string* m = n->attr("media")) gate = &mediaAttrs.emplace_back(MediaQuery{*m});
                    addSheet(sheet, shadow_root_of(n), {}, gate, 0, n);
                }
            }
            if (n->shadow) st.push_back(n->shadow.get());
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
        }
        // a link that has left the document asks again when it comes back
        for (auto it = p.linkSheetUrl.begin(); it != p.linkSheetUrl.end();) it = linksNow.count(it->first) ? std::next(it) : p.linkSheetUrl.erase(it);
        se.add(&scripting_sheet(), true);
        if (p.script)
            for (auto& [scope, css] : p.script->adoptedStyles()) {
                auto& known = p.adoptedSheets[css.get()];  // the same text object is the same sheet: parsed once
                if (!known.second) known = {css, sheetFromText(p, *css)};
                addSheet(known.second, scope, {}, nullptr, 0, nullptr);
            }
    }
    // What styling leaves to note: the animated elements, what the rules look at, and the marks of change it has
    // dealt with (on nodes styling does not visit as well)
    void afterRestyle(Page& p, double t0) {
        p.animatedNodes.clear();
        for (std::vector<Node*> st{p.doc->root.get()}; !st.empty();) {
            Node* n = st.back();
            st.pop_back();
            n->styleDirty = n->kidsDirty = n->newSubtree = false;
            if (n->anim && n->style && (n->style->animations || !n->anim->transitions.empty())) p.animatedNodes.push_back(n);
            for (auto& k : n->kids) st.push_back(k.get());
            if (n->shadow) st.push_back(n->shadow.get());
        }
        p.animEventsPending = !p.animatedNodes.empty();
        p.userActions = p.styles.userActions();
        p.hasMedia = p.styles.hasMedia();
        p.rules = p.styles.ruleCount();
        p.tStyle = now_ms() - t0;
    }
    // Where styling starts again for a changed element: its parent in the flat tree; but a <slot> in a shadow tree is
    // not styled on its own, as it stands for what it shows (FlatKids), so then the element round that slot
    static Node* restyleRootOf(Node* e) {
        Node* r = flat_parent(e);
        while (r && r->type == Node::T::Element && r->name == "slot" && shadow_root_of(r)) r = flat_parent(r);
        return r;
    }
    // Styles again only round the nodes marked as changed, with the sheets and the rule index of the last full restyle:
    // for an element that changed, the subtree of its parent (which its siblings and :empty reach); for one that came,
    // its own subtree; for an element whose children came or went, its subtree where the rules look at the places of
    // its children, else nothing more. False when it has to be the whole page (the style engine says when).
    bool restyleChanged(Page& p) {
        double t0 = now_ms();
        std::vector<Node*> roots, changed;
        bool rootTouched = false;
        auto aroundElement = [&](Node* e) {
            Node* r = e && e->type == Node::T::Element ? restyleRootOf(e) : nullptr;
            if (r) changed.push_back(e);
            // a changed <style> or <link> changes the rules themselves
            bool sheet = e && e->type == Node::T::Element && e->ns == 0 && (e->name == "style" || e->name == "link");
            if (!r || r->type != Node::T::Element || r == p.doc->html || sheet) rootTouched = true;
            else roots.push_back(r);
        };
        // Whether a change of e's children leaves the rest of the page as it was, but for the rules that look at the
        // places of its children (Node::kidsPlacesMatter): not where it made e :empty or no longer, where e's state or
        // what it shows comes from its children (form controls and the like, a slot, a shadow host, dir=auto and
        // <bdi>), nor where a ::first-letter or ::first-line may move
        auto childrenOnly = [&](const Node* e) {
            static const std::unordered_set<std::string> fromChildren = {"style", "link", "textarea", "select", "optgroup", "option",
                                                                         "datalist", "fieldset", "form", "details", "summary", "slot", "bdi"};
            if (!e || e->type != Node::T::Element || e->isShadowRoot() || e->shadow || (e->ns == 0 && fromChildren.count(e->name))) return false;
            if (e->emptinessMatters && is_empty_element(e) != e->emptyWhenStyled) return false;
            const std::string* dir = e->attr("dir");
            return !(dir && lower(*dir) == "auto") && !p.styles.lineOrLetterRules();
        };
        for (std::vector<Node*> st{p.doc->root.get()}; !st.empty();) {
            Node* n = st.back();
            st.pop_back();
            // an element that came: its subtree, which covers its own changes since (its parent's children changed too)
            if (n->newSubtree && n->type == Node::T::Element && flat_parent(n) == n->parent && childrenOnly(n->parent)) {
                roots.push_back(n);
                changed.push_back(n);
            } else {
                if (n->newSubtree && n->type == Node::T::Element) aroundElement(n->parent);
                if (n->styleDirty) aroundElement(n->type == Node::T::Element ? n : n->parent);  // (a text node's change is its element's)
            }
            if (n->kidsDirty) {
                if (!childrenOnly(n)) aroundElement(n);
                else {
                    changed.push_back(n);  // (for :has())
                    if (n->kidsPlacesMatter) roots.push_back(n);
                }
            }
            for (auto& k : n->kids) st.push_back(k.get());
            if (n->shadow) st.push_back(n->shadow.get());
        }
        if (rootTouched) return false;
        if (p.doc->sheetsMoved) {  // (the shadow roots that adopted them are among those marked)
            collectSheets(p);
            if (!p.styles.reindex(*p.doc)) return false;
            p.doc->sheetsMoved = false;
        }
        userState(p, true);
        // an element whose :has() matches changed with them is styled again, with its subtree and later siblings
        for (Node* a : p.styles.hasAnchorsChanged(changed)) {
            Node* r = restyleRootOf(a);
            if (!r || r->type != Node::T::Element || r == p.doc->html) return false;
            roots.push_back(r);
        }
        // the outermost ones only: styling a subtree styles what is inside it
        std::unordered_set<const Node*> marked(roots.begin(), roots.end());
        std::vector<Node*> outer;
        for (Node* r : roots) {
            bool inside = false;
            for (Node* a = flat_parent(r); a && !inside; a = flat_parent(a)) inside = marked.count(a) > 0;
            if (!inside) outer.push_back(r);
        }
        std::sort(outer.begin(), outer.end());
        outer.erase(std::unique(outer.begin(), outer.end()), outer.end());
        ts.setWebFamilies(&p.webFamilies, ((uint64_t)p.fontScope << 32) | (uint32_t)p.webFontsLoaded);
        bool done = p.styles.computeSubtrees(*p.doc, outer);
        ts.setWebFamilies(nullptr, 0);
        if (!done) return false;
        p.doc->restyleSome = false;
        afterRestyle(p, t0);
        return true;
    }

    void ensureLayout(Tab& t) {
        if (!t.page || !t.page->doc) return;
        Page& p = *t.page;
        // fullscreen belongs to the page in front that asked for it: another tab or a new page ends it
        if (pageFullscreen && &t == cur() && !p.doc->fullscreen) setPageFullscreen(false);
        struct HostTime {  // what this takes is not the page script's time, if a script is waiting for it
            Page& p;
            uint64_t start = GetTickCount64();
            ~HostTime() {
                if (p.script) p.script->hostTime(GetTickCount64() - start);
            }
        } hostTime{p};
        float vw = viewW(t);
        bool onlyChains = false;
        if (userState(p, false, &onlyChains)) {
            if (onlyChains) markChains(p);
            else p.layoutW = -1;
        }
        // transitions of properties painting does not run (all but opacity and transform) style their elements again
        // each frame while they run: when the animation clock has moved on since they were styled (it stays put through
        // a task, so a script reading layout again and again does not style them again and again)
        if (double clock = animation_now(); clock != p.animStyledAt) {
            p.animStyledAt = clock;
            for (Node* n : p.animatedNodes)
                if (n->anim && n->anim->generic) {
                    n->styleDirty = true;
                    p.doc->restyleSome = true;
                }
        }
        bool widthChanged = std::fabs(p.layoutW - vw) >= 0.5f;
        if (!widthChanged && !p.scrollDirty && !p.doc->restyleAll && !p.doc->restyleSome) return;
        if (p.layoutW < 0 || p.doc->restyleAll || (p.hasMedia && widthChanged)) restyle(p, vw, viewH(t));
        else if (p.doc->restyleSome && !restyleChanged(p)) restyle(p, vw, viewH(t));
        p.scrollDirty = false;
        image_viewport(vw, viewH(t));  // what srcset and sizes are chosen for
        p.viewTop = t.scroll;
        p.viewH = viewH(t);
        bindImages(p);
        double t0 = now_ms();
        LayoutInput in;
        in.doc = p.doc.get();
        in.ts = &ts;
        in.vw = vw;
        in.vh = viewH(t);
        in.scrollY = t.scroll;
        in.images = &p.images;
        in.imgNode = &p.imgNode;
        in.imgByUrl = &p.imgByUrl;
        p.lo = layout_document(in);
        // container queries (CSS Conditional 5) read the sizes of the last layout: when this one gave a container
        // another size, style and lay out once more with it
        bool containersMoved = false;
        for (auto& [box, size] : p.styles.containersUsed()) {
            const Style* s = box->style.get();
            if (!s || !box->hasBox) continue;
            float w = box->bw - s->border[1] - s->border[3] - s->padding[1].resolve(box->bw) - s->padding[3].resolve(box->bw);
            float h = box->bh - s->border[0] - s->border[2] - s->padding[0].resolve(box->bw) - s->padding[2].resolve(box->bw);
            if (std::fabs(w - size.first) >= 0.5f || std::fabs(h - size.second) >= 0.5f) containersMoved = true;
        }
        if (containersMoved) {
            restyle(p, vw, viewH(t));
            bindImages(p);
            p.lo = layout_document(in);
        }
        p.tLayout = now_ms() - t0;
        p.layoutW = vw;
        if (p.domDirty) {
            p.domDirty = false;
            buildDevLines(p);
            if (&t == cur()) devHover = devSel = nullptr;
        }
        if (&t == cur()) popup = -1;
        clampScroll(t);
        if (t.scroll != in.scrollY && p.lo.fixed) {  // the page got shorter and the scroll offset with it
            in.scrollY = t.scroll;
            p.lo = layout_document(in);
        }
        syncFrames(t);
        if (p.lazyWaiting) bindImages(p);  // (now that they are laid out, the lazy ones near the view)
    }

    float maxScroll(Tab& t) {
        if (!t.page) return 0;
        return std::max(0.f, t.page->lo.height - viewH(t));
    }
    void clampScroll(Tab& t) { t.scroll = std::clamp(t.scroll, 0.f, maxScroll(t)); }

    void scrollToFragment(Tab& t) {
        if (!t.page || !t.page->doc) return;
        if (!t.page->textDirectives.empty()) {
            applyTextDirectives(t);
            if (!t.page->targetText.empty()) return;
        }
        size_t h = t.page->url.find('#');
        if (h == std::string::npos) return;
        if (h + 1 == t.page->url.size()) {
            t.scroll = 0;
            return;
        }
        if (Node* n = fragmentElement(*t.page); n && n->hasBox) {
            t.scroll = n->by;
            clampScroll(t);
        }
    }
    // ---- text directives (URL Fragment Text Directives, 3): "#:~:text=[prefix-,]start[,end][,-suffix]" (several joined
    // by &) finds that text in the document; the first match is scrolled to the middle of the view and all are painted
    // as ::target-text until the user clicks. The directive is no part of the document's URL.
    static std::string takeFragmentDirective(std::string& url) {
        size_t h = url.find('#');
        size_t d = h == std::string::npos ? std::string::npos : url.find(":~:", h);
        if (d == std::string::npos) return {};
        std::string directive = url.substr(d + 3);
        url.erase(d);
        if (url.size() == h + 1) url.erase(h);  // (nothing left of the fragment: none)
        return directive;
    }
    // The document's rendered text, lower case, white space collapsed, a newline between blocks; and where each
    // character came from (a text node and offset, none for a block's edge)
    struct SearchText {
        std::wstring text;
        std::vector<std::pair<const Node*, uint32_t>> from;
    };
    static void searchText(const Node* n, SearchText& s) {
        auto edge = [&] {
            if (!s.text.empty() && s.text.back() == L' ') s.text.back() = L'\n';
            else if (!s.text.empty() && s.text.back() != L'\n') s.text += L'\n', s.from.push_back({nullptr, 0});
        };
        if (n->type == Node::T::Text) {
            std::wstring w = widen(n->text);
            for (uint32_t i = 0; i < w.size(); ++i) {
                wchar_t c = w[i];
                if (c == L' ' || c == L'\n' || c == L'\t' || c == L'\r' || c == L'\f') {
                    if (!s.text.empty() && s.text.back() != L' ' && s.text.back() != L'\n') s.text += L' ', s.from.push_back({n, i});
                } else
                    s.text += (wchar_t)towlower(c), s.from.push_back({n, i});
            }
            return;
        }
        if (n->type == Node::T::Element) {
            if (!n->style || n->style->display == Display::None || n->is("script") || n->is("style") || n->is("template") ||
                n->is("head") || n->is("title") || n->is("noscript"))
                return;
            if (n->is("br")) {
                edge();
                return;
            }
        }
        bool block = n->type == Node::T::Element && n->style->display != Display::Inline && n->style->display != Display::Contents;
        if (block) edge();
        for (auto& k : n->kids) searchText(k.get(), s);
        if (block) edge();
    }
    static std::wstring searchTerm(const std::string& encoded) {  // percent-decoded, lower case, white space collapsed
        std::wstring w = widen(percent_decode(encoded)), out;
        for (wchar_t c : w) {
            bool space = c == L' ' || c == L'\n' || c == L'\t' || c == L'\r';
            if (space && (out.empty() || out.back() == L' ')) continue;
            out += space ? L' ' : (wchar_t)towlower(c);
        }
        while (!out.empty() && out.back() == L' ') out.pop_back();
        return out;
    }
    static void findTargetText(Page& p, const std::string& directives) {
        p.targetText.clear();
        if (!p.doc || !p.doc->root) return;
        SearchText s;
        searchText(p.doc->root.get(), s);
        const std::wstring& T = s.text;
        auto word = [](wchar_t c) { return iswalnum(c) != 0; };
        // where a term is at i, beginning and ending at word boundaries (as far as its own ends are letters)
        auto at = [&](const std::wstring& q, size_t i) {
            if (q.empty() || T.compare(i, q.size(), q) != 0) return false;
            if (word(q[0]) && i > 0 && word(T[i - 1])) return false;
            size_t e = i + q.size();
            return !(word(q.back()) && e < T.size() && word(T[e]));
        };
        auto next = [&](const std::wstring& q, size_t from) {
            for (size_t i = T.find(q, from); i != std::wstring::npos; i = T.find(q, i + 1))
                if (at(q, i)) return i;
            return std::wstring::npos;
        };
        auto spaceBack = [&](size_t i) { while (i > 0 && (T[i - 1] == L' ' || T[i - 1] == L'\n')) --i; return i; };
        auto spaceOn = [&](size_t i) { while (i < T.size() && (T[i] == L' ' || T[i] == L'\n')) ++i; return i; };
        size_t a = 0;
        while (a < directives.size()) {
            size_t b = directives.find('&', a);
            if (b == std::string::npos) b = directives.size();
            std::string one = directives.substr(a, b - a);
            a = b + 1;
            if (one.rfind("text=", 0) != 0) continue;
            std::vector<std::string> parts;
            for (size_t i = 5, j; i <= one.size(); i = j + 1) {
                j = one.find(',', i);
                if (j == std::string::npos) j = one.size();
                parts.push_back(one.substr(i, j - i));
            }
            std::wstring prefix, suffix;
            if (parts.size() > 1 && !parts.front().empty() && parts.front().back() == '-') {
                prefix = searchTerm(parts.front().substr(0, parts.front().size() - 1));
                parts.erase(parts.begin());
            }
            if (parts.size() > 1 && !parts.back().empty() && parts.back()[0] == '-') {
                suffix = searchTerm(parts.back().substr(1));
                parts.pop_back();
            }
            if (parts.empty() || parts.size() > 2) continue;
            std::wstring start = searchTerm(parts[0]), end = parts.size() > 1 ? searchTerm(parts[1]) : std::wstring();
            if (start.empty() || (parts.size() > 1 && end.empty())) continue;
            for (size_t i = next(start, 0); i != std::wstring::npos; i = next(start, i + 1)) {
                if (!prefix.empty()) {
                    size_t before = spaceBack(i);
                    if (before < prefix.size() || !at(prefix, before - prefix.size())) continue;
                }
                size_t e = i + start.size(), found = std::wstring::npos;
                for (size_t k = end.empty() ? i : next(end, e); k != std::wstring::npos; k = end.empty() ? std::wstring::npos : next(end, k + 1)) {
                    size_t stop = end.empty() ? e : k + end.size();
                    if (suffix.empty() || at(suffix, spaceOn(stop))) {
                        found = stop;
                        break;
                    }
                    if (end.empty()) break;
                }
                if (found == std::wstring::npos) continue;
                auto first = s.from[i], last = s.from[found - 1];
                if (!first.first || !last.first) continue;
                p.targetText.push_back({first.first, first.second, last.first, last.second + 1});
                break;
            }
        }
    }
    void applyTextDirectives(Tab& t) {  // (true when it found some and scrolled to the first)
        Page& p = *t.page;
        std::string directives = std::move(p.textDirectives);
        p.textDirectives.clear();
        if (directives.empty() || t.parent) return;
        findTargetText(p, directives);
        if (p.targetText.empty()) return;
        const auto& r = p.targetText[0];
        std::vector<float> rects;
        pageTextRects(p, r.start, r.startOff, r.start == r.end ? r.endOff : (uint32_t)widen(r.start->text).size(), rects);
        if (rects.size() < 4) return;
        t.scroll = rects[1] + rects[3] / 2 - viewH(t) / 2;  // (the middle of the view: block center)
        clampScroll(t);
    }
    // The element the URL's fragment indicates (HTML 7.4.6.3): the first with that id, else the first <a> of that name
    static Node* fragmentElement(Page& p) {
        size_t h = p.url.find('#');
        if (h == std::string::npos || !p.doc) return nullptr;
        std::string frag = percent_decode(p.url.substr(h + 1));
        if (frag.empty()) return nullptr;
        Node* named = nullptr;
        std::vector<Node*> st{p.doc->root.get()};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            if (n->type == Node::T::Element) {
                if (n->id == frag) return n;
                if (!named && n->name == "a" && n->attr("name") && *n->attr("name") == frag) named = n;
            }
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
        }
        return named;
    }

    static std::vector<const Node*> ancestry(const Node* n) {
        std::vector<const Node*> r;
        for (; n; n = n->parent) r.push_back(n);
        return r;
    }
    Page* pageOf(const Node* n) {
        while (n && n->parent) n = n->parent;
        Page* found = nullptr;
        for (auto& t : tabs)
            eachTab(*t, [&](Tab& x) {
                if (x.page && x.page->doc && x.page->doc->root.get() == n) found = x.page.get();
            });
        return found;
    }
    // Puts the user-action state of p into g_userState, for its styles and its scripts' selectors. With `styling`,
    // it is what the styles are about to be computed with; otherwise the answer says whether a state that a rule of
    // the page looks at has changed since they were, so that they must be computed again.
    // The hover, active and focus chains changed (and nothing else the rules look at): below the deepest element
    // the old and the new chain share, which is marked, so that its parent's subtree is styled again. The old chain's
    // nodes are only compared, never followed: a script may have removed them since.
    void markChains(Page& p) {
        const UserState& u = g_userState;
        auto mark = [&](const std::vector<const Node*>& was, const std::vector<const Node*>& now) {
            if (was == now) return;
            size_t i = was.size(), j = now.size();
            while (i > 0 && j > 0 && was[i - 1] == now[j - 1]) --i, --j;  // the shared ancestors, from the root down
            if (j < now.size()) const_cast<Node*>(now[j])->styleDirty = true;  // the deepest shared one
            else if (!now.empty()) const_cast<Node*>(now[0])->styleDirty = true;  // the old chain went deeper
            else p.doc->restyleAll = true;  // nothing is hovered now: no element to start from
            p.doc->restyleSome = true;
        };
        mark(p.styled.hover, u.hover);
        mark(p.styled.active, u.active);
        mark(p.styled.focus, u.focus);
    }
    bool userState(Page& p, bool styling, bool* onlyChains = nullptr) {
        UserState& u = g_userState;
        bool front = &p == curPage();
        u.hover = front ? p.hoverChain : std::vector<const Node*>{};
        u.active = front ? p.activeChain : std::vector<const Node*>{};
        u.focus = front && focus ? ancestry(focus) : std::vector<const Node*>{};
        WidgetKind fk = focus ? widget_kind(focus) : WidgetKind::Text;
        bool textual = fk == WidgetKind::Text || fk == WidgetKind::Password || fk == WidgetKind::TextArea;
        u.focusVisible = front && focus && (focusFromKey || textual);  // the heuristic of Selectors 4, 10.4
        u.target = styling ? fragmentElement(p) : p.styled.target;  // looked for again only when the URL changes
        u.fullscreen = p.doc ? p.doc->fullscreen : nullptr;
        bool focusEmpty = front && focus && textual && control_value(focus).empty();
        if (styling) {
            p.styled = u;
            p.styledFormGen = p.formGen;
            p.styledFocusEmpty = focusEmpty;
            p.styledUrl = p.url;
            return false;
        }
        uint8_t uses = p.userActions;
        if (onlyChains)  // whether what changed is only which elements are hovered, pressed or focused
            *onlyChains = !(((uses & StyleEngine::UsesFocus) && u.focusVisible != p.styled.focusVisible) ||
                            ((uses & StyleEngine::UsesFormState) && (p.formGen != p.styledFormGen || focusEmpty != p.styledFocusEmpty)) ||
                            ((uses & StyleEngine::UsesTarget) && p.url != p.styledUrl));
        return ((uses & StyleEngine::UsesHover) && u.hover != p.styled.hover) ||
               ((uses & StyleEngine::UsesActive) && u.active != p.styled.active) ||
               ((uses & StyleEngine::UsesFocus) && (u.focus != p.styled.focus || u.focusVisible != p.styled.focusVisible)) ||
               ((uses & StyleEngine::UsesFormState) && (p.formGen != p.styledFormGen || focusEmpty != p.styledFocusEmpty)) ||
               ((uses & StyleEngine::UsesTarget) && p.url != p.styledUrl);
    }

    // <meta http-equiv="refresh" content="N; url=...">: the no-script way sites redirect.
    void scheduleRefresh(Tab& t) {
        if (!t.page || !t.page->doc || t.refreshCount > 8) return;
        std::string content;
        for_each_element(t.page->doc->root.get(), [&](Node* n) {
            if (n->name == "meta" && n->attr("http-equiv") && ieq(*n->attr("http-equiv"), "refresh") && n->attr("content")) {
                content = *n->attr("content");
                return false;
            }
            return true;
        });
        if (content.empty()) return;
        if (t.page->sandbox & SB_AutomaticFeatures) {  // (HTML 4.2.5.3, the shared declarative refresh steps)
            conAdd(3, L"Refused to execute the redirect specified via '<meta http-equiv='refresh' content='...'>'. The document is sandboxed, and the 'allow-scripts' keyword is not set.");
            return;
        }
        float delay = (float)atof(content.c_str());
        size_t sep = content.find_first_of(";,");
        if (sep == std::string::npos) return;  // plain reload timers are ignored
        std::string_view rest = trim(std::string_view(content).substr(sep + 1));
        if (istarts(rest, "url")) {
            rest = trim(rest.substr(3));
            if (!rest.empty() && rest[0] == '=') rest = trim(rest.substr(1));
        }
        if (rest.size() >= 2 && (rest[0] == '"' || rest[0] == '\'')) rest = rest.substr(1, rest.size() - 2);
        if (rest.empty()) return;
        std::string target = resolve_url(t.page->doc->baseUrl, rest);
        if (target == t.page->url || istarts(target, "javascript:")) return;
        t.refreshUrl = target;
        t.refreshDelay = std::clamp(delay, 0.f, 60.f);
        t.refreshGen = t.gen;
        t.refreshCount++;
        if (hwnd) SetTimer(hwnd, 1000 + t.id, (UINT)(t.refreshDelay * 1000) + 10, nullptr);
    }

    // The caret blinks at the system's rate (none when it is set not to), shown again at each key and press; a headless
    // run always shows it
    bool caretOn = true;
    void restartBlink() {
        caretOn = true;
        UINT rate = GetCaretBlinkTime();
        if (hwnd && !headless && rate != INFINITE && rate > 0) SetTimer(hwnd, kCaretTimer, rate, nullptr);
    }
    void onTimer(UINT_PTR id) {
        if (hwnd) KillTimer(hwnd, id);
        if (id == kCaretTimer) {  // (only while there is a caret to blink: a focused text field, or one in editable content)
            bool caret = (focus && focusText()) || caretPaint.item || caretPaint.box;
            caretOn = !caretOn || !caret;
            if (caret) {
                SetTimer(hwnd, kCaretTimer, GetCaretBlinkTime(), nullptr);
                invalidate();
            }
            return;
        }
        if (id == kAnimTimer) {
            if (Tab* t = cur()) animationEvents(*t);
            invalidate();
            return;
        }
        if (id >= kScriptTimerBase) {
            if (Tab* t = findTab((int)(id - kScriptTimerBase))) runScriptTimers(*t);
            return;
        }
        for (auto& t : tabs)
            if (1000 + t->id == (int)id && t->gen == t->refreshGen && !t->refreshUrl.empty()) {
                std::string u = t->refreshUrl;
                t->refreshUrl.clear();
                navigate(*t, u, false, nullptr, true);
                return;
            }
    }

    void updateTitle() {
        if (!hwnd) return;
        Tab* t = cur();
        std::wstring title = t ? (t->loading && !t->page ? L"Loading…" : t->title) : L"";
        title += title.empty() ? L"Tiny Browser" : L" — Tiny Browser";
        SetWindowTextW(hwnd, title.c_str());
    }

    // ------------------------------------------------------------------ internal pages
    std::string aboutHtml(const std::string& url) {
        static const std::string css =
            "<style>body{font-family:Segoe UI,sans-serif;margin:0;background:#f6f7f9;color:#1f2328}"
            "main{max-width:780px;margin:0 auto;padding:36px 24px}h1{font-weight:600;font-size:30px;margin:0 0 4px}"
            "p.sub{color:#59636e;margin:0 0 24px}.card{background:#fff;border:1px solid #d8dee4;border-radius:10px;padding:14px 20px;margin:0 0 16px}"
            "h2{font-size:16px;margin:4px 0 10px}a{color:#0969da;text-decoration:none}li{margin:5px 0}"
            "table{width:100%}td{padding:5px 6px;border-bottom:1px solid #eaeef2}th{text-align:left;padding:5px 6px;color:#59636e}"
            "code,kbd{background:#eff1f3;padding:1px 5px;font-size:13px;border-radius:4px}.muted{color:#6e7781}.ok{color:#1a7f37}.todo{color:#9a6700}"
            ".search{display:flex;gap:8px;margin:0 0 20px}.search input[type=text]{flex:1;font-size:15px;padding:9px 14px;border:1px solid #c5ccd3;border-radius:20px}"
            ".search input[type=submit]{font-size:14px;padding:9px 18px;border:1px solid #0969da;border-radius:20px;background:#0969da;color:#fff}</style>";
        if (url == "about:blank") return "<!doctype html><html><head><title>about:blank</title></head><body></body></html>";
        if (istarts(url, "about:bookmarks")) {
            std::string h = "<!doctype html><html><head><title>Bookmarks</title>" + css + "</head><body><main><h1>Bookmarks</h1><p class=sub>" +
                            std::to_string(bm.items.size()) + " saved. Stored in <code>%APPDATA%\\TinyBrowser\\bookmarks.tsv</code>.</p><div class=card>";
            if (bm.items.empty()) h += "<p class=muted>No bookmarks yet. Press <kbd>Ctrl+D</kbd> or click the star to add the current page.</p>";
            else {
                h += "<table>";
                for (size_t i = 0; i < bm.items.size(); ++i)
                    h += "<tr><td><a href=\"" + escape_html(bm.items[i].url) + "\">" + escape_html(bm.items[i].title) +
                         "</a><br><span class=muted style=\"font-size:12px\">" + escape_html(bm.items[i].url) +
                         "</span></td><td style=\"text-align:right\"><a href=\"about:bookmarks?remove=" + std::to_string(i) + "\">Remove</a></td></tr>";
                h += "</table>";
            }
            return h + "</div></main></body></html>";
        }
        if (istarts(url, "about:settings")) {
            std::string h = "<!doctype html><html><head><title>Settings</title>" + css +
                            "</head><body><main><h1>Settings</h1><div class=card><h2>Window layout</h2>"
                            "<p class=sub>The rows at the top of the window, from the top down.</p><table>";
            for (size_t i = 0; i < rows.size(); ++i) {
                std::string name = rowName(rows[i]);
                h += "<tr><td>" + std::string(rowLabel(rows[i])) + "</td><td style=\"text-align:right\">";
                if (i > 0) h += "<a href=\"about:settings?up=" + name + "\">Move up</a> &nbsp; ";
                if (i + 1 < rows.size()) h += "<a href=\"about:settings?down=" + name + "\">Move down</a> &nbsp; ";
                if (rows[i] == Row::Menu || rows[i] == Row::Bookmarks) h += "<a href=\"about:settings?hide=" + name + "\">Hide</a>";
                h += "</td></tr>";
            }
            for (Row r : {Row::Menu, Row::Bookmarks})
                if (!shows(r))
                    h += "<tr><td class=muted>" + std::string(rowLabel(r)) + " (hidden)</td><td style=\"text-align:right\"><a href=\"about:settings?show=" +
                         rowName(r) + "\">Show</a></td></tr>";
            return h + "</table><p>Presets: <a href=\"about:settings?preset=default\">Tabs on top</a> &middot; "
                       "<a href=\"about:settings?preset=classic\">Classic: address bar on top, then the menu bar, tabs last</a></p>"
                       "<p class=muted>The View menu shows or hides the menu bar and the bookmarks bar too.</p></div></main></body></html>";
        }
        if (istarts(url, "about:passwords")) {
            bool ok = vault.load();
            std::string h = "<!doctype html><html><head><title>Passwords</title>" + css +
                            "</head><body><main><h1>Saved passwords</h1><p class=sub>Encrypted with Windows DPAPI for your Windows account. "
                            "File: <code>%APPDATA%\\TinyBrowser\\passwords.dat</code></p><div class=card>";
            if (!ok) h += "<p class=muted>The password file could not be decrypted with this Windows account.</p>";
            else if (vault.all().empty())
                h += "<p class=muted>No saved passwords yet. Sign in to a site and choose Save when asked.</p>";
            else {
                h += "<table><tr><th>Site</th><th>Username</th><th>Password</th><th></th></tr>";
                for (size_t i = 0; i < vault.all().size(); ++i) {
                    auto& c = vault.all()[i];
                    h += "<tr><td>" + escape_html(c.origin) + "</td><td>" + escape_html(c.user) +
                         "</td><td>\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2</td><td style=\"text-align:right\"><a href=\"about:passwords?remove=" +
                         std::to_string(i) + "\">Remove</a></td></tr>";
                }
                h += "</table>";
            }
            vault.lock();
            return h + "</div></main></body></html>";
        }
        std::string links;
        const char* demo[][2] = {{"https://www.google.com/", "Google"},
                                 {"https://news.ycombinator.com/", "Hacker News"},
                                 {"https://en.wikipedia.org/wiki/Web_browser", "Wikipedia: Web browser"},
                                 {"https://text.npr.org/", "NPR text edition"},
                                 {"https://lite.cnn.com/", "CNN lite"},
                                 {"https://example.com/", "example.com"}};
        for (auto& d : demo) links += "<li><a href=\"" + std::string(d[0]) + "\">" + d[1] + "</a></li>";
        std::string bms;
        for (size_t i = 0; i < bm.items.size() && i < 8; ++i)
            bms += "<li><a href=\"" + escape_html(bm.items[i].url) + "\">" + escape_html(bm.items[i].title) + "</a></li>";
        if (bms.empty()) bms = "<li class=muted>Nothing yet. Press Ctrl+D on any page.</li>";
        return "<!doctype html><html><head><title>New Tab</title>" + css +
               "</head><body><main><h1>Tiny Browser</h1><p class=sub>A from-scratch browser engine: own HTML parser, CSS cascade, layout and a "
               "Direct2D GPU painter. No Chromium, WebKit, Gecko or third-party JS engine.</p>"
               "<form class=search action=\"https://html.duckduckgo.com/html/\" method=get><input type=text name=q placeholder=\"Search the web\">"
               "<input type=submit value=Search></form>"
               "<div class=card><h2>Try a page</h2><ul>" + links + "</ul></div>"
               "<div class=card><h2>Bookmarks</h2><ul>" + bms + "</ul><p><a href=\"about:bookmarks\">Manage bookmarks</a> &middot; <a href=\"about:passwords\">Saved passwords</a></p></div>"
               "<div class=card><h2>Keyboard</h2><table>"
               "<tr><td><kbd>Ctrl+L</kbd></td><td>Address bar (type a URL or search words)</td></tr>"
               "<tr><td><kbd>Ctrl+T</kbd> / <kbd>Ctrl+W</kbd></td><td>New tab / close tab</td></tr>"
               "<tr><td><kbd>Ctrl+Tab</kbd></td><td>Next tab</td></tr>"
               "<tr><td><kbd>Ctrl+D</kbd></td><td>Bookmark this page</td></tr>"
               "<tr><td><kbd>Tab</kbd></td><td>Move between form fields</td></tr>"
               "<tr><td><kbd>F12</kbd></td><td>Developer tools (elements, computed styles, network, performance)</td></tr>"
               "<tr><td><kbd>Alt+Left</kbd> / <kbd>Alt+Right</kbd></td><td>Back / forward</td></tr>"
               "<tr><td><kbd>F5</kbd></td><td>Reload</td></tr></table></div>"
               "<div class=card><h2>Engine status</h2><ul>"
               "<li class=ok>HTML5 parsing, CSS cascade, block / inline / table / flexbox layout, positioning, clipping, rounded corners</li>"
               "<li class=ok>Forms with GET and POST, cookies, saved passwords (DPAPI), HTTPS + HTTP/2</li>"
               "<li class=ok>GPU rendering (Direct2D on Direct3D 11)</li>"
               "<li class=todo>Next: our own JavaScript engine and DOM bindings; floats, grid, SVG</li></ul></div>"
               "</main></body></html>";
    }

    // ------------------------------------------------------------------ devtools data
    void buildDevLines(Page& p) {
        p.devLines.clear();
        struct F {
            Node* n;
            int depth;
        };
        std::vector<F> st{{p.doc->root.get(), -1}};
        while (!st.empty() && p.devLines.size() < 60000) {
            F f = st.back();
            st.pop_back();
            Node* n = f.n;
            if (n->type == Node::T::Element) {
                std::string s = "<" + n->name;
                int shown = 0;
                for (auto& a : n->attrs) {
                    if (shown >= 4) {
                        s += " \xE2\x80\xA6";
                        break;
                    }
                    std::string v = a.second.size() > 60 ? a.second.substr(0, 60) + "\xE2\x80\xA6" : a.second;
                    s += " " + a.first + "=\"" + v + "\"";
                    ++shown;
                }
                s += ">";
                p.devLines.push_back({f.depth, widen(s), n, 0});
            } else if (n->type == Node::T::Text) {
                std::string out = collapse(n->text.substr(0, 400));
                if (out.size() > 90) out.resize(90);
                if (!out.empty()) p.devLines.push_back({f.depth, widen("\"" + out + "\""), n->parent, 1});
            } else if (n->type == Node::T::Comment) {
                std::string c = n->text.substr(0, 80);
                for (auto& ch : c)
                    if (ch == '\n' || ch == '\r') ch = ' ';
                p.devLines.push_back({f.depth, widen("<!--" + c + "-->"), nullptr, 2});
            } else if (n->type == Node::T::Doctype) {
                p.devLines.push_back({f.depth, widen("<!DOCTYPE " + n->name + ">"), nullptr, 2});
            }
            if (n->type == Node::T::Element || n->type == Node::T::Document)
                for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back({it->get(), f.depth + 1});
        }
    }

    // ------------------------------------------------------------------ forms

    std::wstring* focusText() {
        Page* p = curPage();
        if (!focus || !p) return nullptr;
        WidgetKind k = widget_kind(focus);
        if (k != WidgetKind::Text && k != WidgetKind::Password && k != WidgetKind::TextArea) return nullptr;
        std::wstring* v = &edited_value(focus);  // (the dirty value flag is set once the user is in it)
        fCaret = std::min(fCaret, v->size());
        fAnchor = std::min(fAnchor, v->size());
        return v;
    }

    int widgetIndex(Node* n) {
        Page* p = curPage();
        if (!p || !n) return -1;
        for (size_t i = 0; i < p->lo.widgets.size(); ++i)
            if (p->lo.widgets[i].node == n) return (int)i;
        return -1;
    }

    int widgetAt(float dx, float dy) {
        Page* p = curPage();
        if (!p) return -1;
        int best = -1;
        for (size_t i = 0; i < p->lo.widgets.size(); ++i) {
            auto& w = p->lo.widgets[i];
            if (dx >= w.x && dx < w.x + w.w && dy >= w.y && dy < w.y + w.h && !w.st->hidden && visibleAt(*p, w.node, dx, dy))
                if (best < 0 || w.layer >= p->lo.widgets[best].layer) best = (int)i;
        }
        return best;
    }

    // The focus update steps (HTML 6.6.4): the element that had the focus gets change (a text control whose value the
    // user changed while it had it, HTML 4.10.5.5, which also gives it user validity), blur and focusout; the new one
    // focus and focusin. Whatever moved it: a click, the Tab key or a script.
    std::wstring focusValue;  // the focused text control's value when it got the focus
    void changeFocus(Node* n) {
        Node* old = focus;
        if (old == n) return;
        if (old && old->control && focusText()) {  // (a text control keeps its selection while it does not have the focus)
            old->control->selStart = (uint32_t)std::min(fAnchor, fCaret);
            old->control->selEnd = (uint32_t)std::max(fAnchor, fCaret);
            if (fAnchor != fCaret) old->control->selDirection = fCaret < fAnchor ? 2 : 1;
        }
        focus = n;
        fieldUndo.clear();
        fieldRedo.clear();
        fieldDragging = false;
        g_userState.focus = n ? ancestry(n) : std::vector<const Node*>{};  // (what scripts' :focus queries see at once)
        WidgetKind nk = n ? widget_kind(n) : WidgetKind::None;
        focusValue = n && (nk == WidgetKind::Text || nk == WidgetKind::Password || nk == WidgetKind::TextArea) ? control_value(n) : L"";
        if (old)
            if (Tab* t = tabOfNode(old)) {
                WidgetKind ok = widget_kind(old);
                if ((ok == WidgetKind::Text || ok == WidgetKind::Password || ok == WidgetKind::TextArea) && old->control && old->control->dirtyValue &&
                    control_value(old) != oldFocusValue) {
                    set_user_validity(old, true);
                    if (t->page) t->page->doc->restyleAll = true;
                    fireEvent(*t, old, "change", true, false);
                }
                fireEvent(*t, old, "blur", false, false);
                fireEvent(*t, old, "focusout", true, false);
            }
        if (Tab* t = n ? tabOfNode(n) : nullptr; t && t->page && t->page->doc && editingHostOf(*t->page->doc, n) == n)
            caretToStart(*t->page, n);
        if (n && focus == n)
            if (Tab* t = tabOfNode(n)) {
                fireEvent(*t, n, "focus", false, false);
                fireEvent(*t, n, "focusin", true, false);
            }
        oldFocusValue = focusValue;
        invalidate();
    }
    std::wstring oldFocusValue;  // (focusValue of the one losing the focus, kept until its change is decided)
    // The element a press there focuses (HTML 6.6.4, the focusing steps of the click target): the nearest focusable
    // one round it, else none
    static Node* focusTargetAt(Node* n) {
        for (; n; n = n->parent)
            if (n->type == Node::T::Element && focusable(n)) return n;
        return nullptr;
    }

    void focusWidget(Node* n, bool selectAll, bool reveal = true) {
        bool was = focus == n;
        changeFocus(n);
        conFocus = false;
        if (!was) fScroll = fScrollY = 0;
        popup = -1;
        addrFocus = false;
        if (std::wstring* v = focusText()) {  // all of it from the keyboard, else the selection it kept (none yet: the start)
            uint32_t s = n->control ? std::min<uint32_t>(n->control->selStart, (uint32_t)v->size()) : 0;
            uint32_t e = n->control ? std::min<uint32_t>(n->control->selEnd, (uint32_t)v->size()) : 0;
            bool back = n->control && n->control->selDirection == 2;
            fAnchor = selectAll ? 0 : back ? e : s;
            fCaret = selectAll ? v->size() : back ? s : e;
        }
        // Keep the control on screen (not for a press on it, which it is)
        Tab* t = cur();
        int wi = widgetIndex(n);
        if (t && wi >= 0 && reveal) {
            auto& w = t->page->lo.widgets[wi];
            float viewH = contentRect().h();
            if (w.y < t->scroll + 8) t->scroll = w.y - 40;
            else if (w.y + w.h > t->scroll + viewH - 8) t->scroll = w.y + w.h - viewH + 40;
            clampScroll(*t);
        }
    }

    // A text control's maximum length (HTML 4.10.18.3: its maxlength attribute, a non-negative integer), or none
    static std::optional<size_t> maxLength(const Node* n) {
        auto a = n->attr("maxlength");
        if (!a) return std::nullopt;
        size_t i = 0;
        while (i < a->size() && strchr(" \t\n\f\r", (*a)[i])) ++i;
        if (i < a->size() && (*a)[i] == '+') ++i;
        if (i >= a->size() || !isdigit((unsigned char)(*a)[i])) return std::nullopt;
        size_t m = 0;
        for (; i < a->size() && isdigit((unsigned char)(*a)[i]); ++i) m = std::min<size_t>(m * 10 + ((*a)[i] - '0'), SIZE_MAX / 20);
        return m;
    }
    // A beforeinput or input event (Input Events 2) at a text control: kind its inputType, data what it inserts (none
    // for the other kinds); false when a beforeinput was cancelled
    bool inputEvent(Tab& t, Node* n, const char* type, const char* kind, const std::wstring* data) {
        if (!t.page || !t.page->script) return true;
        std::string d = data ? narrow(*data) : std::string();
        bool go = t.page->script->inputEvent(n, type, kind, data ? &d : nullptr);
        afterScript(t);
        return go;
    }
    // An edit of the focused text control by the user: [from, to) of its value replaced with text (cut to its maximum
    // length), the caret after it. A beforeinput event goes first, which can cancel it (it goes also when the edit
    // would change nothing, a Backspace at the start or a character past the maximum length, as other engines do), and
    // an input event follows when the value changed. A read-only control is not edited, and has neither.
    void fieldEdit(const char* kind, size_t from, size_t to, std::wstring text) {
        Node* n = focus;
        Tab* t = n ? tabOfNode(n) : nullptr;
        std::wstring* v = focusText();
        if (!v || !t || n->attr("readonly") || n->attr("disabled")) return;
        bool inserts = !strcmp(kind, "insertText") || !strcmp(kind, "insertFromPaste");
        if (!inputEvent(*t, n, "beforeinput", kind, inserts ? &text : nullptr)) return;
        if (focus != n || !(v = focusText())) return;  // (its listeners took the focus away)
        to = std::min(to, v->size());
        from = std::min(from, to);
        if (auto m = maxLength(n); m && v->size() - (to - from) + text.size() > *m)
            text.resize(*m > v->size() - (to - from) ? *m - (v->size() - (to - from)) : 0);
        if (from == to && text.empty()) return;
        bool back = strstr(kind, "Backward"), forward = strstr(kind, "Forward") != nullptr;
        FieldTyping typing = back ? DeletingBack : forward ? DeletingForward : strcmp(kind, "insertFromPaste") && strcmp(kind, "deleteByCut") ? Inserting : NotTyping;
        FieldTyping last = fieldUndo.empty() || fAnchor != fCaret || fCaret != fieldUndo.back().caretAfter || *v != fieldUndo.back().after ? NotTyping : fieldUndo.back().typing;
        bool joins = last && !strstr(kind, "Word") && (typing == Inserting || typing == last);
        if (!joins) {
            if (!fieldUndo.empty()) fieldUndo.back().typing = NotTyping;
            fieldUndo.push_back({*v, {}, fAnchor, fCaret, 0, typing});
            if (fieldUndo.size() > 100) fieldUndo.erase(fieldUndo.begin());
        }
        fieldRedo.clear();
        v->replace(from, to - from, text);
        fCaret = fAnchor = from + text.size();
        fieldUndo.back().after = *v;
        fieldUndo.back().caretAfter = fCaret;
        invalidate();
        inputEvent(*t, n, "input", kind, inserts ? &text : nullptr);
    }
    // Ctrl+Z and Ctrl+Y (or Ctrl+Shift+Z) in the focused text control: its value and selection as they were before
    // the last step, or after the last step undone; with historyUndo or historyRedo input events. When the page's
    // script has changed the value since, the history no longer fits it, and goes.
    void fieldHistory(bool redo) {
        Node* n = focus;
        Tab* t = n ? tabOfNode(n) : nullptr;
        std::wstring* v = focusText();
        auto& from = redo ? fieldRedo : fieldUndo;
        if (!v || !t || n->attr("readonly") || n->attr("disabled") || from.empty()) return;
        if (*v != (redo ? from.back().before : from.back().after)) {
            fieldUndo.clear();
            fieldRedo.clear();
            return;
        }
        const char* kind = redo ? "historyRedo" : "historyUndo";
        if (!inputEvent(*t, n, "beforeinput", kind, nullptr)) return;
        if (focus != n || !(v = focusText()) || from.empty() || *v != (redo ? from.back().before : from.back().after)) return;
        FieldStep step = std::move(from.back());
        from.pop_back();
        step.typing = NotTyping;
        if (!fieldUndo.empty()) fieldUndo.back().typing = NotTyping;
        *v = redo ? step.after : step.before;
        fAnchor = redo ? step.caretAfter : step.anchorBefore;
        fCaret = redo ? step.caretAfter : step.caretBefore;
        (redo ? fieldUndo : fieldRedo).push_back(std::move(step));
        invalidate();
        inputEvent(*t, n, "input", kind, nullptr);
    }
    // Where the caret goes a character over in a text control: past both halves of a character outside the BMP
    static size_t charStep(const std::wstring& v, size_t at, bool forward) {
        if (forward) return at >= v.size() ? at : at + (IS_HIGH_SURROGATE(v[at]) && at + 1 < v.size() && IS_LOW_SURROGATE(v[at + 1]) ? 2 : 1);
        return at == 0 ? 0 : at - (at >= 2 && IS_LOW_SURROGATE(v[at - 1]) && IS_HIGH_SURROGATE(v[at - 2]) ? 2 : 1);
    }

    Node* defaultSubmit(Node* form) {
        Node* found = nullptr;
        for_each_form_element(form, [&](Node* e) {
            if (e->attr("disabled")) return true;
            std::string type = e->attr("type") ? lower(*e->attr("type")) : "";
            if ((e->name == "input" && (type == "submit" || type == "image")) || (e->name == "button" && (type.empty() || type == "submit"))) {
                found = e;
                return false;
            }
            return true;
        });
        return found;
    }

    void submitForm(Node* from, Node* submitter, bool notify = true) {
        Tab* t = cur();
        if (!t || !t->page) return;
        Page& p = *t->page;
        Node* form = form_of(from);
        if (!form) return;
        if (p.sandbox & SB_Forms) {  // (HTML 4.10.21.3, step 4)
            const std::string* action = form->attr("action");
            conAdd(3, L"Blocked form submission to '" + widen(action ? resolve_url(p.doc->baseUrl, *action) : p.url) +
                          L"' because the form's frame is sandboxed and the 'allow-forms' permission is not set.");
            return;
        }
        if (notify && p.script) {  // a script may handle the form itself
            bool go = p.script->submitEvent(form, submitter);
            afterScript(*t);
            if (!go) return;
        }
        if (t->page.get() != &p) return;
        if (!submitter) submitter = defaultSubmit(form);
        // the entry list (HTML 4.10.21.4), after the formdata event where scripts run; none when the form is
        // constructing one already
        std::vector<FormEntry> entries;
        if (p.script) {
            bool got = p.script->submissionEntries(form, submitter, entries);
            afterScript(*t);
            if (!got || t->page.get() != &p) return;
        } else {
            entries = form_entries(form, submitter);
        }
        // application/x-www-form-urlencoded (4.10.21.8): line breaks as CR LF, a file as its name
        std::string body, passVal, userVal, lastText;
        for (const FormEntry& e : entries) {
            if (!body.empty()) body += '&';
            body += form_encode(crlf_normalize(e.name)) + "=" + form_encode(crlf_normalize(e.file ? e.fileName : e.value));
        }
        // a login form: the first password, and the text before it, offered to be saved
        bool sawPass = false;
        for_each_form_element(form, [&](Node* e) {
            if (!e->is("input") || actually_disabled(e)) return true;
            std::string type = input_type(e), value = narrow(control_value(e));
            if (type == "password" && !value.empty() && !sawPass) {
                sawPass = true;
                passVal = value;
                userVal = lastText;
            } else if ((type == "text" || type == "email" || type == "tel") && !sawPass && !value.empty()) {
                lastText = value;
            }
            return true;
        });
        auto pick = [&](const char* own, const char* onForm) -> std::string {
            if (submitter)
                if (auto a = submitter->attr(own)) return *a;
            if (auto a = form->attr(onForm)) return *a;
            return {};
        };
        std::string method = lower(pick("formmethod", "method"));
        std::string action = pick("formaction", "action");
        std::string url = resolve_url(p.doc->baseUrl, action.empty() ? strip_fragment(p.url) : action);
        if (method == "dialog" || istarts(url, "javascript:")) return;

        if (sawPass) offerSave(p.url, userVal, passVal);
        secure_wipe(passVal);

        // the navigable the submission goes to (4.10.21.3 step 16): the submitter's formtarget, the form's target,
        // the document's base target; a new window for _blank or a name no window has
        std::string target = pick("formtarget", "target");
        if (target.empty())
            for_each_element(p.doc->root.get(), [&](Node* n) {
                if (!n->is("base") || !n->attr("target")) return true;
                target = *n->attr("target");
                return false;
            });
        Tab* to = chooseNavigable(*t, target);
        bool activated = hasTransientActivation(*t);
        if (to && !allowedBySandboxing(*t, *to, activated)) {
            reportBlockedNavigation(*t, *to);
            secure_wipe(body);
            return;
        }
        if (method == "post") {
            FetchOpts o;
            o.method = "POST";
            o.body = body;
            o.contentType = "application/x-www-form-urlencoded";
            std::string enctype = lower(pick("formenctype", "enctype"));  // (4.10.18.6: its other two keywords)
            if (enctype == "multipart/form-data") {
                std::string boundary = form_boundary();
                secure_wipe(o.body);
                o.body = multipart_form_data(entries, boundary);
                o.contentType = "multipart/form-data; boundary=" + boundary;
            } else if (enctype == "text/plain") {
                secure_wipe(o.body);
                o.body = text_plain_form(entries);
                o.contentType = "text/plain";
            }
            if (to) navigate(*to, url, true, &o, true, false, &p.url);
            else if (popupAllowed(*t, url, activated)) conAdd(2, L"A form posted to a new window is not supported: it was not sent.");
            secure_wipe(o.body);
        } else {
            Url u = Url::parse(url);
            if (!u.valid) return;
            u.query = body;
            u.hasQuery = true;
            u.hasFragment = false;
            if (to) navigate(*to, u.str(), true, nullptr, true, false, &p.url);
            else if (popupAllowed(*t, u.str(), activated)) openTab(u.str(), ieq(target, "_blank") ? "" : target, 0, p.url);
        }
        secure_wipe(body);
    }

    static bool savableOrigin(const Url& u) {
        return u.valid && (u.scheme == "https" || u.host == "localhost" || u.host == "127.0.0.1");
    }

    // After a login form is submitted: offer to remember the password (never saved without a click).
    void offerSave(const std::string& pageUrl, const std::string& user, const std::string& pass) {
        Url u = Url::parse(pageUrl);
        if (!savableOrigin(u) || pass.empty()) return;
        std::string origin = u.origin();
        bool same = false, update = false;
        if (vault.load()) {
            if (const Credential* c = vault.find(origin, user)) {
                same = c->pass == pass;
                update = !same;
            }
        }
        vault.lock();
        if (pendSave) secure_wipe(pendSave->pass);
        pendSave.reset();
        if (!same) pendSave = PendingSave{origin, user, pass, update};
    }

    void answerSave(bool yes) {
        if (!pendSave) return;
        if (yes && vault.load()) {
            vault.put(pendSave->origin, pendSave->user, pendSave->pass);
            vault.save();
        }
        vault.lock();
        secure_wipe(pendSave->pass);
        pendSave.reset();
        invalidate();
    }

    // Fills a saved login into the first password form of a freshly loaded page.
    void autofill(Page& p) {
        Url u = Url::parse(p.url);
        if (!savableOrigin(u)) return;
        Node* pass = nullptr;
        Node* user = nullptr;
        Node* lastText = nullptr;
        for_each_element(p.doc->root.get(), [&](Node* e) {
            if (e->name != "input") return true;
            std::string type = e->attr("type") ? lower(*e->attr("type")) : "text";
            if (type == "password") {
                pass = e;
                user = lastText;
                return false;
            }
            if (type == "text" || type == "email" || type == "tel") lastText = e;
            return true;
        });
        if (!pass) return;
        if (vault.load()) {
            auto creds = vault.forOrigin(u.origin());
            if (!creds.empty()) {
                set_control_value(pass, widen(creds[0]->pass));
                if (user && form_of(user) == form_of(pass)) set_control_value(user, widen(creds[0]->user));
            }
        }
        vault.lock();
    }

    // The activation behaviour of a button (HTML 4.10.6): submit or reset its form. <input> buttons are widgets;
    // a <button> is laid out like any element, so a click anywhere inside it reaches it here.
    // A file input's picker (HTML 4.10.5.1.18): the Windows dialog, with several files when the input is multiple and
    // its accept attribute's types first; a scripted run takes the files its files: step named instead. What was
    // chosen goes to the page, which makes the files its input's.
    std::vector<std::wstring> pendingFiles;
    bool pendingFilesSet = false;
    void pickFiles(Tab& t, Node* input) {
        std::vector<std::wstring> paths;
        bool cancelled = true;
        if (pendingFilesSet || headless) {
            paths = std::move(pendingFiles);
            pendingFiles.clear();
            pendingFilesSet = false;
            cancelled = paths.empty();
        } else if (ComPtr<IFileOpenDialog> dlg; SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
            FILEOPENDIALOGOPTIONS opts = 0;
            dlg->GetOptions(&opts);
            dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | (input->attr("multiple") ? FOS_ALLOWMULTISELECT : 0));
            std::wstring patterns = acceptPatterns(input);
            COMDLG_FILTERSPEC types[2] = {{L"Accepted files", patterns.c_str()}, {L"All files", L"*.*"}};
            if (!patterns.empty()) dlg->SetFileTypes(2, types);
            ComPtr<IShellItemArray> items;
            if (SUCCEEDED(dlg->Show(hwnd)) && SUCCEEDED(dlg->GetResults(&items))) {
                DWORD count = 0;
                items->GetCount(&count);
                for (DWORD i = 0; i < count; ++i) {
                    ComPtr<IShellItem> item;
                    PWSTR path = nullptr;
                    if (SUCCEEDED(items->GetItemAt(i, &item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                        paths.push_back(path);
                        CoTaskMemFree(path);
                    }
                }
                cancelled = paths.empty();
            }
        }
        if (!input->attr("multiple") && paths.size() > 1) paths.resize(1);  // (one file unless the input takes several)
        if (!t.page || !t.page->script) return;
        t.page->script->filesChosen(input, paths, cancelled);
        afterScript(t);
    }
    // The inputs whose picker is a calendar (HTML 4.10.5.1.7-.12): the day chosen gives a date, a month, a week or (with
    // its time kept) a local date and time; and time inputs, whose picker is a clock (4.10.5.1.10)
    static bool dateTimeInput(const Node* n) {
        if (!n->is("input")) return false;
        std::string type = input_type(n);
        return type == "date" || type == "month" || type == "week" || type == "datetime-local" || type == "time";
    }
    // The clock of a time input: the Windows time picker in a popup by the pointer, showing the input's time (else
    // now), its hours, minutes and seconds typed or stepped with the arrows; Enter chooses, Esc or a click elsewhere
    // closes it unchosen
    struct ClockPopup {
        bool done = false;
    };
    static LRESULT CALLBACK clockPopupProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        auto* d = (ClockPopup*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (d && ((m == WM_ACTIVATE && LOWORD(w) == WA_INACTIVE) || m == WM_CLOSE)) {
            d->done = true;
            return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }
    bool clockTime(const std::wstring& value, SYSTEMTIME& out) {
        static bool registered = false;
        if (!registered) {
            INITCOMMONCONTROLSEX icc{sizeof icc, ICC_DATE_CLASSES};
            InitCommonControlsEx(&icc);
            WNDCLASSW wc{};
            wc.lpfnWndProc = clockPopupProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"TinyBrowserClock";
            RegisterClassW(&wc);
            registered = true;
        }
        ClockPopup d;
        POINT at;
        GetCursorPos(&at);
        HWND popup = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"TinyBrowserClock", L"", WS_POPUP | WS_BORDER, at.x, at.y, 10, 10, hwnd, nullptr,
                                     GetModuleHandleW(nullptr), nullptr);
        if (!popup) return false;
        SetWindowLongPtrW(popup, GWLP_USERDATA, (LONG_PTR)&d);
        HWND clock = CreateWindowExW(0, DATETIMEPICK_CLASSW, L"", WS_CHILD | WS_VISIBLE | DTS_TIMEFORMAT | DTS_UPDOWN, 0, 0, 10, 10, popup, nullptr,
                                     GetModuleHandleW(nullptr), nullptr);
        SIZE ideal{};
        DateTime_GetIdealSize(clock, &ideal);
        int cw = std::max<int>(ideal.cx, 120), ch = std::max<int>(ideal.cy, 24);
        SetWindowPos(clock, nullptr, 0, 0, cw, ch, SWP_NOZORDER);
        SetWindowPos(popup, nullptr, at.x, at.y, cw + 2, ch + 2, SWP_NOZORDER);
        SYSTEMTIME st{};
        GetLocalTime(&st);
        int hh = 0, mm = 0, ss = 0;
        if (swscanf_s(value.c_str(), L"%d:%d:%d", &hh, &mm, &ss) >= 2) st.wHour = (WORD)hh, st.wMinute = (WORD)mm, st.wSecond = (WORD)ss;
        DateTime_SetSystemtime(clock, GDT_VALID, &st);
        ShowWindow(popup, SW_SHOW);
        SetFocus(clock);
        bool chosen = false;
        MSG msg;
        while (!d.done && GetMessageW(&msg, nullptr, 0, 0)) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) break;
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN) {
                chosen = DateTime_GetSystemtime(clock, &out) == GDT_VALID;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        DestroyWindow(popup);
        return chosen;
    }
    // The calendar: the Windows month calendar in a popup by the pointer, showing the input's day; Esc or a click
    // elsewhere closes it unchosen. A scripted run takes the day its date: step named (yyyy-mm-dd) instead.
    std::wstring pendingDate;
    bool pendingDateSet = false;
    struct DatePopup {
        bool done = false, chosen = false;
        SYSTEMTIME day{};
    };
    static LRESULT CALLBACK datePopupProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        auto* d = (DatePopup*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (d && m == WM_NOTIFY && ((NMHDR*)l)->code == MCN_SELECT) {
            d->day = ((NMSELCHANGE*)l)->stSelStart;
            d->chosen = d->done = true;
        }
        if (d && ((m == WM_ACTIVATE && LOWORD(w) == WA_INACTIVE) || m == WM_CLOSE)) {
            d->done = true;
            return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }
    bool calendarDay(const std::wstring& value, SYSTEMTIME& out) {  // (the popup, run until it closes)
        static bool registered = false;
        if (!registered) {
            INITCOMMONCONTROLSEX icc{sizeof icc, ICC_DATE_CLASSES};
            InitCommonControlsEx(&icc);
            WNDCLASSW wc{};
            wc.lpfnWndProc = datePopupProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"TinyBrowserCalendar";
            RegisterClassW(&wc);
            registered = true;
        }
        DatePopup d;
        POINT at;
        GetCursorPos(&at);
        HWND popup = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"TinyBrowserCalendar", L"", WS_POPUP | WS_BORDER, at.x, at.y, 10, 10, hwnd, nullptr,
                                     GetModuleHandleW(nullptr), nullptr);
        if (!popup) return false;
        SetWindowLongPtrW(popup, GWLP_USERDATA, (LONG_PTR)&d);
        HWND cal = CreateWindowExW(0, MONTHCAL_CLASSW, L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, popup, nullptr, GetModuleHandleW(nullptr), nullptr);
        RECT need{};
        MonthCal_GetMinReqRect(cal, &need);
        SetWindowPos(cal, nullptr, 0, 0, need.right, need.bottom, SWP_NOZORDER);
        SetWindowPos(popup, nullptr, at.x, at.y, need.right + 2, need.bottom + 2, SWP_NOZORDER);
        int y = 0, mo = 0, dd = 0;
        if (swscanf_s(value.c_str(), L"%d-%d-%d", &y, &mo, &dd) >= 2) {
            SYSTEMTIME st{};
            st.wYear = (WORD)y, st.wMonth = (WORD)mo, st.wDay = (WORD)std::max(1, dd);
            MonthCal_SetCurSel(cal, &st);
        }
        ShowWindow(popup, SW_SHOW);
        SetFocus(cal);
        MSG msg;
        while (!d.done && GetMessageW(&msg, nullptr, 0, 0)) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        DestroyWindow(popup);
        out = d.day;
        return d.chosen;
    }
    void pickDate(Tab& t, Node* input) {
        std::wstring value = control_value(input), chosen;
        SYSTEMTIME day{};
        bool got;
        std::string type = input_type(input);
        if (pendingDateSet || headless) {  // (a time: hh:mm or hh:mm:ss)
            int y = 0, mo = 0, dd = 0;
            if (type == "time") {
                got = swscanf_s(pendingDate.c_str(), L"%d:%d:%d", &y, &mo, &dd) >= 2;
                day.wHour = (WORD)y, day.wMinute = (WORD)mo, day.wSecond = (WORD)dd;
            } else {
                got = swscanf_s(pendingDate.c_str(), L"%d-%d-%d", &y, &mo, &dd) == 3;
                day.wYear = (WORD)y, day.wMonth = (WORD)mo, day.wDay = (WORD)dd;
            }
            pendingDate.clear();
            pendingDateSet = false;
        } else {
            got = type == "time" ? clockTime(value, day) : calendarDay(value, day);
        }
        if (!got || !t.page) return;
        wchar_t b[40];
        if (type == "time") {  // (with seconds when its step is not whole minutes)
            const std::string* step = input->attr("step");
            double s = step ? std::strtod(step->c_str(), nullptr) : 60;
            bool seconds = step && (lower(*step) == "any" || (s > 0 && std::fmod(s, 60) != 0));
            if (seconds) swprintf(b, 40, L"%02d:%02d:%02d", day.wHour, day.wMinute, day.wSecond);
            else swprintf(b, 40, L"%02d:%02d", day.wHour, day.wMinute);
        } else if (type == "month") {
            swprintf(b, 40, L"%04d-%02d", day.wYear, day.wMonth);
        } else if (type == "week") {  // (the ISO week the day is in: the week of that year's Thursday)
            std::tm tm{};
            tm.tm_year = day.wYear - 1900, tm.tm_mon = day.wMonth - 1, tm.tm_mday = day.wDay, tm.tm_hour = 12;
            std::time_t when = _mkgmtime(&tm);
            int weekday = (int)(((when / 86400) + 3) % 7);  // (0 Monday)
            std::time_t thursday = when + (3 - weekday) * 86400;
            std::tm th{};
            gmtime_s(&th, &thursday);
            swprintf(b, 40, L"%04d-W%02d", th.tm_year + 1900, th.tm_yday / 7 + 1);
        } else if (type == "datetime-local") {  // (the time it had, or midnight)
            size_t tpos = value.find(L'T');
            swprintf(b, 40, L"%04d-%02d-%02dT%s", day.wYear, day.wMonth, day.wDay, tpos == std::wstring::npos ? L"00:00" : value.substr(tpos + 1).c_str());
        } else {
            swprintf(b, 40, L"%04d-%02d-%02d", day.wYear, day.wMonth, day.wDay);
        }
        chosen = b;
        set_control_value(input, chosen);  // (sanitized as its type says)
        if (control_value(input) == value) return;
        if (input == focus) focusValue = oldFocusValue = control_value(input);  // (its change event is this one, not another on blur)
        set_user_validity(input, true);
        t.page->formGen++;
        fireEvent(t, input, "input", true, false);
        fireEvent(t, input, "change", true, false);
        invalidate();
    }
    // A color input's picker (HTML 4.10.5.1.16): the Windows colour dialog from its colour; a scripted run takes the
    // colour its color: step named instead. A new colour is its value, with input and change events.
    std::wstring pendingColor;
    bool pendingColorSet = false;
    void pickColor(Tab& t, Node* input) {
        std::wstring chosen;
        if (pendingColorSet || headless) {
            chosen = std::move(pendingColor);
            pendingColor.clear();
            pendingColorSet = false;
        } else {
            static COLORREF custom[16] = {};
            unsigned rgb = (unsigned)wcstoul(control_value(input).c_str() + 1, nullptr, 16);  // (a valid value: #rrggbb)
            CHOOSECOLORW cc{sizeof cc};
            cc.hwndOwner = hwnd;
            cc.rgbResult = RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
            cc.lpCustColors = custom;
            cc.Flags = CC_RGBINIT | CC_FULLOPEN;
            if (ChooseColorW(&cc)) {
                wchar_t b[8];
                swprintf(b, 8, L"#%02x%02x%02x", GetRValue(cc.rgbResult), GetGValue(cc.rgbResult), GetBValue(cc.rgbResult));
                chosen = b;
            }
        }
        if (chosen.empty() || !t.page) return;
        std::wstring before = control_value(input);
        set_control_value(input, chosen);  // (sanitized: lower case, or #000000 when it is no colour)
        if (control_value(input) == before) return;
        set_user_validity(input, true);
        t.page->formGen++;
        fireEvent(t, input, "input", true, false);
        fireEvent(t, input, "change", true, false);
        invalidate();
    }
    // An accept attribute as dialog patterns: its extensions, and those of the types it names ("*.png;*.jpg")
    static std::wstring acceptPatterns(const Node* input) {
        const std::string* accept = input->attr("accept");
        if (!accept) return {};
        static const std::pair<const char*, const char*> kinds[] = {
            {"image/", "*.png;*.jpg;*.jpeg;*.gif;*.webp;*.bmp;*.svg;*.ico;*.avif"}, {"video/", "*.mp4;*.webm;*.mov;*.avi;*.mkv"},
            {"audio/", "*.mp3;*.wav;*.ogg;*.flac;*.m4a;*.aac;*.opus"}, {"text/", "*.txt;*.csv;*.html;*.htm;*.css;*.js;*.md"},
            {"application/pdf", "*.pdf"}, {"application/json", "*.json"}, {"application/zip", "*.zip"}};
        std::string out;
        size_t i = 0;
        while (i <= accept->size()) {
            size_t e = accept->find(',', i);
            std::string token = lower(std::string(trim(accept->substr(i, e == std::string::npos ? std::string::npos : e - i))));
            i = e == std::string::npos ? accept->size() + 1 : e + 1;
            std::string add;
            if (token.size() > 1 && token[0] == '.') add = "*" + token;
            else
                for (auto& [prefix, ext] : kinds)
                    if (token.rfind(prefix, 0) == 0) add = ext;
            if (!add.empty()) out += (out.empty() ? "" : ";") + add;
        }
        return widen(out);
    }
    void pressButton(Page& p, Node* n) {
        if (n->attr("disabled")) return;
        changeFocus(n);
        if (n->is("input") && (input_type(n) == "file" || input_type(n) == "color")) {  // (a user's click: its picker opens now)
            if (Tab* t = cur()) input_type(n) == "color" ? pickColor(*t, n) : pickFiles(*t, n);
            return;
        }
        std::string type = n->attr("type") ? lower(*n->attr("type")) : (n->name == "button" ? "submit" : "");
        if (n->name == "button" && type != "reset" && type != "button") type = "submit";  // an invalid type means submit
        if ((type == "submit" || type == "image") && form_of(n)) submitForm(n, n);
        else if (Tab* t = cur(); t && t->page && t->page->script) {  // a reset (with its event) or a popovertarget
            t->page->script->buttonActivated(n);
            afterScript(*t);
        } else if (type == "reset") {
            if (Node* form = form_of(n))
                for_each_form_element(form, [&](Node* e) {
                    reset_control(e);
                    return true;
                });
        }
    }
    void activateWidget(int wi, float dx, float dy) {
        Page* p = curPage();
        if (!p || wi < 0 || wi >= (int)p->lo.widgets.size()) return;
        WidgetArea w = p->lo.widgets[wi];
        Node* n = w.node;
        if (n->attr("disabled")) return;
        WidgetKind k = widget_kind(n);
        switch (k) {
            case WidgetKind::Text:
            case WidgetKind::Password:
            case WidgetKind::TextArea: {  // (the press put the caret there already, unless it was cancelled)
                if (focus != n) focusWidget(n, false);
                if (dateTimeInput(n) && dx >= w.x + w.w - 22) {  // (its ▾: the calendar)
                    if (Tab* t = cur()) pickDate(*t, n);
                    break;
                }
                break;
            }
            case WidgetKind::Check:
                changeFocus(n);
                set_user_validity(n, true);
                set_control_checked(n, !control_checked(n));
                p->formGen++;
                if (Tab* t = cur()) {
                    fireEvent(*t, n, "input", true, false);
                    fireEvent(*t, n, "change", true, false);
                }
                break;
            case WidgetKind::Radio: {
                changeFocus(n);
                set_user_validity(n, true);
                uncheck_radio_group(n);
                set_control_checked(n, true);
                p->formGen++;
                if (Tab* t = cur()) {
                    fireEvent(*t, n, "input", true, false);
                    fireEvent(*t, n, "change", true, false);
                }
                break;
            }
            case WidgetKind::Select:
                changeFocus(n);
                popup = popup == wi ? -1 : wi;
                popupScroll = std::max(0, selected_index(n) - 5);
                break;
            case WidgetKind::Button: pressButton(*p, n); break;
            case WidgetKind::Media: {  // a click on the track seeks there; anywhere else plays or pauses
                Tab* t = cur();
                if (!t || !p->script) break;
                RectF box{w.x, w.y, w.x + w.w, w.y + w.h}, track = mediaTrack(box);
                if (track.w() > 0 && dy >= mediaBar(box).t && dx >= track.l - 6 && dx <= track.r + 6)
                    p->script->mediaControl(n, 1, (dx - track.l) / track.w());
                else
                    p->script->mediaControl(n, 0, 0);
                afterScript(*t);
                break;
            }
            default: break;
        }
        invalidate();
    }

    ComPtr<IDWriteTextLayout> widgetTextLayout(const WidgetArea& w, const std::wstring& text, bool area) {
        ComPtr<IDWriteTextLayout> L = ts.layout(*w.st, text, false, false);
        if (L && area) {
            float padH = std::max(0.f, w.st->padding[1].resolve(0)) + std::max(0.f, w.st->padding[3].resolve(0)) + w.st->border[1] + w.st->border[3];
            L->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            L->SetMaxWidth(std::max(10.f, w.w - padH));
        }
        return L;
    }

    std::wstring shownValue(Page& p, Node* n) {
        std::wstring value = control_value(n);
        return widget_kind(n) == WidgetKind::Password ? std::wstring(value.size(), L'•') : value;
    }

    // Where in a text control's value a point is, as its text is laid out (and scrolled, when it has the focus): the
    // caret's place nearest it, and the character there in charAt
    size_t textHit(const WidgetArea& w, float dx, float dy, size_t* charAt = nullptr) {
        Page* p = curPage();
        if (!p) return 0;
        bool area = widget_kind(w.node) == WidgetKind::TextArea, focused = w.node == focus;
        std::wstring shown = shownValue(*p, w.node);
        auto L = widgetTextLayout(w, shown, area);
        if (charAt) *charAt = shown.size();
        if (!L) return shown.size();
        float padL = std::max(0.f, w.st->padding[3].resolve(0)) + w.st->border[3];
        float padT = std::max(0.f, w.st->padding[0].resolve(0)) + w.st->border[0];
        float a, d;
        ts.metrics(*w.st, a, d);
        float lx = dx - (w.x + padL) + (focused && !area ? fScroll : 0);
        float ly = area ? dy - (w.y + padT) + (focused ? fScrollY : 0) : (a + d) / 2;
        BOOL trailing = FALSE, inside = FALSE;
        DWRITE_HIT_TEST_METRICS m{};
        L->HitTestPoint(lx, ly, &trailing, &inside, &m);
        if (charAt) *charAt = std::min(shown.size(), (size_t)m.textPosition);
        return std::min(shown.size(), (size_t)m.textPosition + (trailing ? 1 : 0));
    }
    // A press on a text control (HTML 6.6.4, the focusing steps of the press, as other engines take them at the press):
    // it gets the focus, and the caret goes where the press was (with Shift, the selection is extended there), and
    // moving with the button down extends the selection; a second press selects the word there and the white space
    // after it, a third all of an input or the line of a textarea (with its line break), as other engines do it on
    // Windows. A password has no words: a second press selects all of it.
    void fieldPress(Tab& t, int wi, float dx, float dy, int presses) {
        Page* p = curPage();
        if (!p || wi < 0 || wi >= (int)p->lo.widgets.size()) return;
        Node* n = p->lo.widgets[wi].node;
        WidgetKind k = widget_kind(n);
        if (n->attr("disabled") || (k != WidgetKind::Text && k != WidgetKind::Password && k != WidgetKind::TextArea)) return;
        bool was = focus == n;
        if (!was) focusWidget(n, false, false);
        std::wstring* v = focusText();
        if (focus != n || !v || (p = curPage()) == nullptr || (wi = widgetIndex(n)) < 0) return;  // (its focus listeners moved things)
        size_t ch = 0, at = textHit(p->lo.widgets[wi], dx, dy, &ch);
        fGoalAt = SIZE_MAX;
        if (presses >= 3 || (presses == 2 && k == WidgetKind::Password)) {
            size_t a = 0, b = v->size();
            if (k == WidgetKind::TextArea) {
                a = ch > 0 ? v->rfind(L'\n', ch - 1) : std::wstring::npos;
                a = a == std::wstring::npos ? 0 : a + 1;
                b = v->find(L'\n', std::min(ch, v->size()));
                b = b == std::wstring::npos ? v->size() : b + 1;
            }
            fAnchor = a, fCaret = b;
        } else if (presses == 2) {
            size_t a = std::min(ch, v->size() - (v->empty() ? 0 : 1)), b = a;
            if (!v->empty() && (*v)[a] != L'\n') {
                int kind = charClass((*v)[a]);
                while (a > 0 && (*v)[a - 1] != L'\n' && charClass((*v)[a - 1]) == kind) --a;
                while (b < v->size() && (*v)[b] != L'\n' && charClass((*v)[b]) == kind) ++b;
                while (kind && b < v->size() && (*v)[b] != L'\n' && charClass((*v)[b]) == 0) ++b;
            }
            fAnchor = a, fCaret = b;
        } else {
            fCaret = at;
            if (!was || GetKeyState(VK_SHIFT) >= 0) fAnchor = at;
            fieldDragging = true;
            selTabId = t.id;
        }
        invalidate();
    }

    // An iframe's document, in its content box: its canvas colour, then its own items, scrolled and clipped there
    void paintFrame(ID2D1RenderTarget* rt, const DItem& it) override {
        Tab* host = paintTab;
        if (!host) return;
        auto found = host->frames.find(it.node);
        if (found == host->frames.end() || !found->second->page) return;
        Tab& f = *found->second;
        if (std::fabs(it.w - f.frameW) >= 0.5f || std::fabs(it.h - f.frameH) >= 0.5f) {
            f.frameW = it.w;
            f.frameH = it.h;
            f.page->layoutW = -1;
        }
        ensureLayout(f);
        if (!f.page) return;
        Page& fp = *f.page;
        D2D1_MATRIX_3X2_F was;
        rt->GetTransform(&was);
        rt->PushAxisAlignedClip(D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h), D2D1_ANTIALIAS_MODE_ALIASED);
        const Color& c = fp.lo.canvas;
        brush->SetColor(D2D1::ColorF(c.r, c.g, c.b, 1));
        rt->FillRectangle(D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h), brush.Get());
        rt->SetTransform(D2D1::Matrix3x2F::Translation(it.x, it.y - f.scroll) * was);
        Page* savedPage = paintPage;
        Tab* savedTab = paintTab;
        paintPage = &fp;
        paintTab = &f;
        SelPaint outerSel = std::move(selPaint);
        Caret outerCaret = caretPaint;
        prepareSelection(fp);
        prepareCaret(fp, f);
        bool running = paint_items(rt, brush.Get(), fp.lo, fp.images, f.scroll, f.scroll + it.h, paintGen, this);
        paintBoxCaret(rt);
        wantFrame(running || fp.animEventsPending, fp);
        selPaint = std::move(outerSel);
        caretPaint = outerCaret;
        paintPage = savedPage;
        paintTab = savedTab;
        rt->SetTransform(was);
        rt->PopAxisAlignedClip();
    }

    void paintWidget(ID2D1RenderTarget* rt, const DItem& it) override {
        Page* pp = paintPage;
        if (!pp || it.img < 0 || it.img >= (int)pp->lo.widgets.size()) return;
        const WidgetArea& w = pp->lo.widgets[it.img];
        Node* n = w.node;
        const Style& st = *w.st;
        WidgetKind k = widget_kind(n);
        bool focused = n == focus;  // (in whichever frame it is)
        D2D1_RECT_F r = D2D1::RectF(it.x, it.y, it.x + it.w, it.y + it.h);
        if (k == WidgetKind::Media) {
            paintMediaControls(rt, RectF{it.x, it.y, it.x + it.w, it.y + it.h}, n);
            return;
        }
        if (k == WidgetKind::Check || k == WidgetKind::Radio) {
            bool on = control_checked(n);
            D2D1_RECT_F b = D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f);
            D2D1_ELLIPSE el = D2D1::Ellipse(D2D1::Point2F((r.left + r.right) / 2, (r.top + r.bottom) / 2), it.w / 2 - 0.5f, it.h / 2 - 0.5f);
            brush->SetColor(hexc(on ? 0x1a73e8 : 0xffffff));
            if (k == WidgetKind::Check) rt->FillRoundedRectangle(D2D1::RoundedRect(b, 2, 2), brush.Get());
            else rt->FillEllipse(el, brush.Get());
            brush->SetColor(hexc(on ? 0x1a73e8 : 0x767676));
            if (k == WidgetKind::Check) rt->DrawRoundedRectangle(D2D1::RoundedRect(b, 2, 2), brush.Get(), 1);
            else rt->DrawEllipse(el, brush.Get(), 1);
            if (on) {
                brush->SetColor(hexc(0xffffff));
                if (k == WidgetKind::Check) {
                    rt->DrawLine(D2D1::Point2F(r.left + 3, r.top + 6.8f), D2D1::Point2F(r.left + 5.4f, r.top + 9.4f), brush.Get(), 1.7f);
                    rt->DrawLine(D2D1::Point2F(r.left + 5.4f, r.top + 9.4f), D2D1::Point2F(r.left + 10, r.top + 3.8f), brush.Get(), 1.7f);
                } else {
                    rt->FillEllipse(D2D1::Ellipse(el.point, 2.6f, 2.6f), brush.Get());
                }
            }
            if (focused) {
                brush->SetColor(hexc(0x1a73e8, 0.55f));
                rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - 2, r.top - 2, r.right + 2, r.bottom + 2), 4, 4), brush.Get(), 1.5f);
            }
            return;
        }
        float bw = st.border[0];
        float rad = std::min(st.radius, std::min(it.w, it.h) / 2);
        if (!st.bg.transparent()) {
            brush->SetColor(colf(st.bg));
            if (rad > 0.5f) rt->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush.Get());
            else rt->FillRectangle(r, brush.Get());
        }
        if (bw > 0 && !st.borderColor[0].transparent()) {
            float h = bw / 2;
            D2D1_RECT_F b = D2D1::RectF(r.left + h, r.top + h, r.right - h, r.bottom - h);
            brush->SetColor(colf(st.borderColor[0]));
            if (rad > 0.5f) rt->DrawRoundedRectangle(D2D1::RoundedRect(b, std::max(0.f, rad - h), std::max(0.f, rad - h)), brush.Get(), bw);
            else rt->DrawRectangle(b, brush.Get(), bw);
        }
        if (focused) {
            brush->SetColor(hexc(0x1a73e8));
            D2D1_RECT_F b = D2D1::RectF(r.left - 1, r.top - 1, r.right + 1, r.bottom + 1);
            rt->DrawRoundedRectangle(D2D1::RoundedRect(b, rad + 1, rad + 1), brush.Get(), 2);
        }
        float padL = std::max(0.f, st.padding[3].resolve(0)) + st.border[3], padR = std::max(0.f, st.padding[1].resolve(0)) + st.border[1];
        float padT = std::max(0.f, st.padding[0].resolve(0)) + st.border[0];
        float il = it.x + padL, ir = it.x + it.w - padR;
        float a, d;
        ts.metrics(st, a, d);
        float th = a + d, ty = it.y + (it.h - th) / 2;
        const auto opt = D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT;
        rt->PushAxisAlignedClip(D2D1::RectF(std::min(il, ir), it.y, std::max(il, ir), it.y + it.h), D2D1_ANTIALIAS_MODE_ALIASED);
        switch (k) {
            case WidgetKind::Button: {
                if (n->is("input") && input_type(n) == "color") {  // (its colour, inside the padding)
                    unsigned rgb = (unsigned)wcstoul(control_value(n).c_str() + 1, nullptr, 16);
                    brush->SetColor(D2D1::ColorF(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, 1));
                    rt->FillRectangle(D2D1::RectF(il, it.y + std::max(2.f, padT), ir, it.y + it.h - std::max(2.f, padT)), brush.Get());
                    brush->SetColor(D2D1::ColorF(0.47f, 0.47f, 0.47f, 1));
                    rt->DrawRectangle(D2D1::RectF(il, it.y + std::max(2.f, padT), ir, it.y + it.h - std::max(2.f, padT)), brush.Get(), 1);
                    break;
                }
                if (n->is("input") && input_type(n) == "file") {
                    // its button at the start, in the ::file-selector-button style, then what was chosen
                    FileButtonBox fb = file_button_box(n, ts);
                    const Style& bs = fb.st ? *fb.st : st;
                    float bx = st.rtl ? ir - fb.w : il, by = it.y + (it.h - fb.h) / 2;
                    D2D1_RECT_F br = D2D1::RectF(bx, by, bx + fb.w, by + fb.h);
                    float brad = std::min(bs.radius, std::min(fb.w, fb.h) / 2);
                    if (fb.st && !bs.bg.transparent()) {
                        brush->SetColor(colf(bs.bg));
                        if (brad > 0.5f) rt->FillRoundedRectangle(D2D1::RoundedRect(br, brad, brad), brush.Get());
                        else rt->FillRectangle(br, brush.Get());
                    }
                    if (float bb = bs.border[0]; fb.st && bb > 0 && !bs.borderColor[0].transparent()) {
                        D2D1_RECT_F e = D2D1::RectF(br.left + bb / 2, br.top + bb / 2, br.right - bb / 2, br.bottom - bb / 2);
                        brush->SetColor(colf(bs.borderColor[0]));
                        if (brad > 0.5f) rt->DrawRoundedRectangle(D2D1::RoundedRect(e, std::max(0.f, brad - bb / 2), std::max(0.f, brad - bb / 2)), brush.Get(), bb);
                        else rt->DrawRectangle(e, brush.Get(), bb);
                    }
                    float ba, bd;
                    ts.metrics(bs, ba, bd);
                    if (auto L = fb.st ? ts.layout(bs, widget_label(n), false, false) : nullptr) {
                        float inner = fb.w - bs.border[1] - bs.border[3] - std::max(0.f, bs.padding[1].resolve(0)) - std::max(0.f, bs.padding[3].resolve(0));
                        float lx = bx + bs.border[3] + std::max(0.f, bs.padding[3].resolve(0)) + (inner - fb.textW) / 2;
                        brush->SetColor(colf(bs.color));
                        rt->DrawTextLayout(D2D1::Point2F(lx, by + (fb.h - (ba + bd)) / 2), L.Get(), brush.Get(), opt);
                    }
                    std::wstring status = file_status(n);
                    if (auto L = ts.layout(st, status, false, false)) {
                        float sx = st.rtl ? bx - fb.gap - ts.width(st, status) : bx + fb.w + fb.gap;
                        brush->SetColor(colf(st.color));
                        rt->DrawTextLayout(D2D1::Point2F(sx, ty), L.Get(), brush.Get(), opt);
                    }
                    break;
                }
                std::wstring label = widget_label(n);
                float tw = ts.width(st, label);
                if (auto L = ts.layout(st, label, false, false)) {
                    brush->SetColor(colf(st.color));
                    rt->DrawTextLayout(D2D1::Point2F(std::max(il, il + ((ir - il) - tw) / 2), ty), L.Get(), brush.Get(), opt);
                }
                break;
            }
            case WidgetKind::Select: {
                auto opts = select_options(n);
                int sel = selected_index(n);
                std::wstring t = sel >= 0 ? widen(option_text(opts[(size_t)sel])) : L"";
                brush->SetColor(colf(st.color));
                if (auto L = ts.layout(st, t, false, false)) rt->DrawTextLayout(D2D1::Point2F(il, ty), L.Get(), brush.Get(), opt);
                if (auto A = ts.layout(st, L"▾", false, false)) rt->DrawTextLayout(D2D1::Point2F(ir - 11, ty), A.Get(), brush.Get(), opt);
                break;
            }
            case WidgetKind::TextArea: {
                std::wstring value = control_value(n);
                bool ph = value.empty() && n->attr("placeholder") && n->placeholder;  // drawn in its ::placeholder style
                auto L = widgetTextLayout(w, ph ? widen(*n->attr("placeholder")) : value, true);
                if (L) {
                    // (with the focus, scrolled to keep the caret in view, and what is selected behind the text; clipped
                    // to its padding box)
                    float cx = 0, cy = 0, scrollY = 0;
                    DWRITE_HIT_TEST_METRICS m{};
                    if (focused) {
                        float padB = std::max(0.f, st.padding[2].resolve(0)) + st.border[2];
                        float innerH = it.h - padT - padB;
                        L->HitTestTextPosition((UINT32)std::min(fCaret, value.size()), FALSE, &cx, &cy, &m);
                        if (cy + th - fScrollY > innerH) fScrollY = cy + th - innerH;
                        if (cy - fScrollY < 0) fScrollY = cy;
                        scrollY = fScrollY = std::max(0.f, fScrollY);
                    }
                    rt->PushAxisAlignedClip(D2D1::RectF(it.x, it.y + st.border[0], it.x + it.w, it.y + it.h - st.border[2]), D2D1_ANTIALIAS_MODE_ALIASED);
                    float top = it.y + padT - scrollY;
                    if (focused && fAnchor != fCaret && !ph) {
                        size_t a = std::min({fAnchor, fCaret, value.size()}), b = std::min(std::max(fAnchor, fCaret), value.size());
                        UINT32 count = 0;
                        L->HitTestTextRange((UINT32)a, (UINT32)(b - a), 0, 0, nullptr, 0, &count);
                        std::vector<DWRITE_HIT_TEST_METRICS> rects(count);
                        if (count && SUCCEEDED(L->HitTestTextRange((UINT32)a, (UINT32)(b - a), 0, 0, rects.data(), count, &count))) {
                            brush->SetColor(hexc(0xb4d5fe));
                            for (auto& r : rects) rt->FillRectangle(D2D1::RectF(il + r.left, top + r.top, il + r.left + std::max(r.width, 4.f), top + r.top + r.height), brush.Get());
                        }
                    }
                    brush->SetColor(ph ? colf(n->placeholder->style->color) : colf(st.color));
                    rt->DrawTextLayout(D2D1::Point2F(il, top), L.Get(), brush.Get(), opt);
                    if (focused && caretOn) rt->FillRectangle(D2D1::RectF(il + cx, top + cy, il + cx + 1.2f, top + cy + th), brush.Get());
                    rt->PopAxisAlignedClip();
                }
                break;
            }
            default: {
                std::wstring shown = shownValue(*pp, n);
                bool ph = false;
                if (shown.empty())
                    if (auto p = n->attr("placeholder")) {
                        shown = widen(*p);
                        ph = true;
                    }
                auto L = ts.layout(st, shown, false, false);
                float caretX = 0, scroll = 0;
                if (focused && L && !ph) {
                    float cy = 0, ax = 0;
                    DWRITE_HIT_TEST_METRICS m{};
                    L->HitTestTextPosition((UINT32)std::min(fCaret, shown.size()), FALSE, &caretX, &cy, &m);
                    float innerW = ir - il;
                    if (caretX - fScroll > innerW - 2) fScroll = caretX - innerW + 2;
                    if (caretX - fScroll < 0) fScroll = caretX;
                    if (fScroll < 0) fScroll = 0;
                    scroll = fScroll;
                    if (fAnchor != fCaret) {
                        L->HitTestTextPosition((UINT32)std::min(fAnchor, shown.size()), FALSE, &ax, &cy, &m);
                        brush->SetColor(hexc(0xb4d5fe));
                        rt->FillRectangle(D2D1::RectF(il - scroll + std::min(ax, caretX), ty, il - scroll + std::max(ax, caretX), ty + th), brush.Get());
                    }
                }
                if (L) {
                    brush->SetColor(!ph ? colf(st.color) : n->placeholder ? colf(n->placeholder->style->color) : hexc(0x757575));
                    rt->DrawTextLayout(D2D1::Point2F(il - scroll, ty), L.Get(), brush.Get(), opt);
                }
                if (focused && caretOn) {
                    brush->SetColor(colf(st.color));
                    rt->FillRectangle(D2D1::RectF(il - scroll + caretX, ty, il - scroll + caretX + 1.2f, ty + th), brush.Get());
                }
                if (dateTimeInput(n)) {  // (where a click opens the calendar)
                    brush->SetColor(colf(st.color));
                    if (auto A = ts.layout(st, L"▾", false, false)) rt->DrawTextLayout(D2D1::Point2F(ir - 11, ty), A.Get(), brush.Get(), opt);
                }
            }
        }
        rt->PopAxisAlignedClip();
    }

    RectF popupRect(const WidgetArea& w, size_t nOpts) const {
        float h = std::min<size_t>(nOpts, 12) * kRowH + 2;
        return {w.x, w.y + w.h, w.x + std::max(w.w, 140.f), w.y + w.h + h};
    }

    // ------------------------------------------------------------------ the selection (Selection API 2)
    static std::optional<SelPos> posOf(const Node* n, uint32_t off) {
        SelPos p;
        p.off = off;
        for (; n && n->type != Node::T::Document; n = n->parent) {
            const Node* up = n->parent;
            if (!up) return std::nullopt;
            uint32_t i = kShadowStep;
            if (up->shadow.get() != n) {
                auto it = std::find_if(up->kids.begin(), up->kids.end(), [&](auto& k) { return k.get() == n; });
                if (it == up->kids.end()) return std::nullopt;
                i = (uint32_t)(it - up->kids.begin());
            }
            p.path.push_back(i);
        }
        if (!n) return std::nullopt;
        std::reverse(p.path.begin(), p.path.end());
        return p;
    }
    static Node* nodeAtPos(const Document& d, const SelPos& p) {
        Node* n = d.root.get();
        for (uint32_t i : p.path) {
            n = i == kShadowStep ? n->shadow.get() : i < n->kids.size() ? n->kids[i].get() : nullptr;
            if (!n) return nullptr;
        }
        return n;
    }
    static uint32_t nodeLength(const Node* n) {  // DOM 4.2: a character data node's length in UTF-16, else its children
        return n->type == Node::T::Text || n->type == Node::T::Comment ? (uint32_t)widen(n->text).size() : (uint32_t)n->kids.size();
    }
    // A boundary point of the selection moved by a change to the tree as a live range's is (DOM 4.2.3, 4.10, 4.11, 5.5;
    // the kinds as Client::selectionAdjust has them), its path worked out again: the paths of the nodes changed, taken
    // before the change for a removal and after it for an insertion, are the parts the point's path is compared with
    void adjustSelection(Page& p, SelPos& sp, int kind, const Node* a, const Node* b, int index, uint32_t x, uint32_t y) {
        auto pathOf = [&](const Node* n) { return n ? posOf(n, 0) : std::nullopt; };
        auto under = [&](const std::vector<uint32_t>& prefix) {  // the point's path goes through it, past it
            return sp.path.size() > prefix.size() && std::equal(prefix.begin(), prefix.end(), sp.path.begin());
        };
        if (kind == 0) {  // a child inserted into a at index: what comes after it there moves along
            auto P = pathOf(a);
            if (!P) return;
            if (under(P->path) && sp.path[P->path.size()] != kShadowStep && sp.path[P->path.size()] >= (uint32_t)index) ++sp.path[P->path.size()];
            else if (sp.path == P->path && sp.off > (uint32_t)index) ++sp.off;
        } else if (kind == 1) {  // a leaving b from index: a point in it goes to where it was; what came after moves back
            auto P = pathOf(b);
            if (!P) return;
            std::vector<uint32_t> self = P->path;
            self.push_back((uint32_t)index);
            if (sp.path == self || under(self)) {
                sp.path = P->path;
                sp.off = (uint32_t)index;
            } else if (under(P->path) && sp.path[P->path.size()] != kShadowStep && sp.path[P->path.size()] > (uint32_t)index) {
                --sp.path[P->path.size()];
            } else if (sp.path == P->path && sp.off > (uint32_t)index) {
                --sp.off;
            }
        } else if (kind == 2) {  // replace data: a point in what went goes to its start; one after it moves by the change
            auto P = pathOf(a);
            if (!P || sp.path != P->path) return;
            uint64_t from = (uint32_t)index, end = from + x;
            if (sp.off > from && sp.off <= end) sp.off = (uint32_t)from;
            else if (sp.off > end) sp.off = (uint32_t)(sp.off + (int64_t)y - (int64_t)x);
        } else if (kind == 3) {  // split at index: a point past it goes into the new Text; one just after a, after that
            auto P = pathOf(a), R = pathOf(b), up = pathOf(a->parent);
            if (!P || !R) return;
            if (sp.path == P->path && sp.off > (uint32_t)index) {
                sp.path = R->path;
                sp.off -= (uint32_t)index;
            } else if (up && sp.path == up->path && !P->path.empty() && sp.off == P->path.back() + 1) {
                ++sp.off;
            }
        } else if (kind == 4) {  // a merging into b after its first `index` units: a point in a, or right before it, goes into b
            auto G = pathOf(a), I = pathOf(b), up = pathOf(a->parent);
            if (!G || !I) return;
            if (sp.path == G->path) {
                sp.path = I->path;
                sp.off += (uint32_t)index;
            } else if (up && sp.path == up->path && !G->path.empty() && sp.off == G->path.back()) {
                sp.path = I->path;
                sp.off = (uint32_t)index;
            }
        }
        invalidate();
    }
    // Selects from (anchor, anchorOffset) to (focus, focusOffset); a null anchor selects nothing
    void select(Page& p, const Node* anchor, uint32_t anchorOffset, const Node* focusNode, uint32_t focusOffset) {
        auto a = anchor ? posOf(anchor, std::min(anchorOffset, nodeLength(anchor))) : std::nullopt;
        auto f = focusNode ? posOf(focusNode, std::min(focusOffset, nodeLength(focusNode))) : std::nullopt;
        p.hasSelection = a && f;
        if (p.hasSelection) {
            p.selAnchor = *a;
            p.selFocus = *f;
        }
        invalidate();
    }
    // Tree order of boundary points (DOM 5.2), as keys that compare in it: (preorder index of a character data node,
    // offset), or (preorder index of the child an element's offset is before, -1); shadow trees in their hosts
    struct SelPaint {
        std::unordered_map<const Node*, std::pair<uint32_t, uint32_t>> order;  // preorder index, last one in the subtree
        std::pair<int64_t, int64_t> start, end;
        bool on = false;
        // the ranges of custom highlights, by priority and then as registered (later ones painted over earlier ones)
        struct Mark {
            std::string name;
            int priority = 0;
            std::pair<int64_t, int64_t> start, end;
        };
        std::vector<Mark> marks;
    } selPaint;
    std::pair<int64_t, int64_t> keyOf(const Node* n, uint32_t off) {
        auto it = selPaint.order.find(n);
        if (it == selPaint.order.end()) return {-1, -1};
        if (n->type == Node::T::Text || n->type == Node::T::Comment) return {it->second.first, off};
        if (off < n->kids.size()) {
            auto k = selPaint.order.find(n->kids[off].get());
            return k == selPaint.order.end() ? std::pair<int64_t, int64_t>{-1, -1} : std::pair<int64_t, int64_t>{k->second.first, -1};
        }
        return {(int64_t)it->second.second + 1, -1};
    }
    void prepareSelection(Page& p) {
        selPaint.on = false;
        selPaint.order.clear();
        selPaint.marks.clear();
        if (!p.doc) return;
        std::vector<ScriptHost::HighlightRange> ranges = p.script ? p.script->highlightRanges() : std::vector<ScriptHost::HighlightRange>{};
        Node* a = p.hasSelection ? nodeAtPos(*p.doc, p.selAnchor) : nullptr;
        Node* f = p.hasSelection ? nodeAtPos(*p.doc, p.selFocus) : nullptr;
        if (p.hasSelection && (!a || !f)) p.hasSelection = false;
        if (!p.hasSelection && ranges.empty() && p.targetText.empty()) return;
        for (auto& tt : p.targetText)  // (::target-text, over custom highlights: CSS Pseudo 4, 3.5)
            ranges.push_back({"::target-text", INT_MAX, const_cast<Node*>(tt.start), const_cast<Node*>(tt.end), tt.startOff, tt.endOff});
        uint32_t next = 0;
        std::vector<std::pair<const Node*, bool>> st{{p.doc->root.get(), false}};
        while (!st.empty()) {
            auto [n, done] = st.back();
            st.pop_back();
            if (done) {
                selPaint.order[n].second = next - 1;
                continue;
            }
            selPaint.order[n] = {next++, 0};
            st.push_back({n, true});
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back({it->get(), false});
            if (n->shadow) st.push_back({n->shadow.get(), false});
        }
        for (auto& r : ranges) {  // (one whose start is after its end covers nothing)
            auto s = keyOf(r.start, r.startOffset), e = keyOf(r.end, r.endOffset);
            if (s.first >= 0 && e.first >= 0 && s < e) selPaint.marks.push_back({r.name, r.priority, s, e});
        }
        std::stable_sort(selPaint.marks.begin(), selPaint.marks.end(), [](auto& x, auto& y) { return x.priority < y.priority; });
        if (!p.hasSelection) return;
        auto ka = keyOf(a, p.selAnchor.off), kf = keyOf(f, p.selFocus.off);
        selPaint.start = std::min(ka, kf);
        selPaint.end = std::max(ka, kf);
        selPaint.on = ka.first >= 0 && kf.first >= 0 && ka != kf;
    }
    void highlightsIn(const DItem& d, std::vector<TextHighlight>& out) override {
        if (selPaint.marks.empty() || !paintPage || d.pieceFirst + d.pieceCount > paintPage->lo.textPieces.size()) return;
        const TextPiece* pc = paintPage->lo.textPieces.data() + d.pieceFirst;
        for (const SelPaint::Mark& mk : selPaint.marks)
            for (uint32_t k = 0; k + 1 < d.pieceCount; ++k) {
                auto it = selPaint.order.find(pc[k].node);
                const Node* el = pc[k].node ? pc[k].node->parent : nullptr;
                if (it == selPaint.order.end() || !el || !el->style || !el->style->highlights) continue;
                const Style::HighlightStyle* hs = nullptr;  // (no ::highlight() rule for its name: nothing to paint)
                for (auto& h : *el->style->highlights)
                    if (h.name == mk.name) hs = &h;
                if (!hs) continue;
                int64_t pre = it->second.first, off = pc[k].off, len = (int64_t)pc[k + 1].at - pc[k].at;
                if (std::pair<int64_t, int64_t>{pre, off + len} <= mk.start || std::pair<int64_t, int64_t>{pre, off} >= mk.end) continue;
                int64_t lo = mk.start.first == pre ? std::max(off, mk.start.second) : off;
                int64_t hi = mk.end.first == pre ? std::min(off + len, mk.end.second) : off + len;
                if (hi <= lo) continue;
                out.push_back({(uint32_t)(pc[k].at + (lo - off)), (uint32_t)(pc[k].at + (hi - off)), hs->color, hs->bg});
            }
    }
    // Whether a node's text cannot be selected (CSS UI 4, 6.2): user-select's used value is none, which auto takes
    // from the nearest ancestor that says otherwise
    static bool unselectable(const Node* n) {
        for (; n; n = n->parent) {
            if (n->type != Node::T::Element || !n->style) continue;
            const std::string& kw = *style_keyword(*n->style, "user-select");
            if (kw != "auto") return kw == "none";
        }
        return false;
    }
    bool selectedText(const DItem& d, uint32_t& a, uint32_t& b) override {
        if (!selPaint.on || !paintPage || d.pieceFirst + d.pieceCount > paintPage->lo.textPieces.size()) return false;
        const TextPiece* pc = paintPage->lo.textPieces.data() + d.pieceFirst;
        a = UINT32_MAX;
        b = 0;
        for (uint32_t k = 0; k + 1 < d.pieceCount; ++k) {
            auto it = selPaint.order.find(pc[k].node);
            if (it == selPaint.order.end() || unselectable(pc[k].node)) continue;
            int64_t pre = it->second.first, off = pc[k].off, len = (int64_t)pc[k + 1].at - pc[k].at;
            std::pair<int64_t, int64_t> from{pre, off}, to{pre, off + len};
            if (to <= selPaint.start || from >= selPaint.end) continue;
            int64_t lo = selPaint.start.first == pre ? std::max(off, selPaint.start.second) : off;
            int64_t hi = selPaint.end.first == pre ? std::min(off + len, selPaint.end.second) : off + len;
            if (hi <= lo) continue;
            a = std::min(a, (uint32_t)(pc[k].at + (lo - off)));
            b = std::max(b, (uint32_t)(pc[k].at + (hi - off)));
        }
        return a < b;
    }
    // The cursor at a point of the page (CSS UI 4, 6.1): the element's cursor keyword, the fallback of any url()
    // images (which are not loaded); auto is text in a text field and over text outside other controls, else default
    std::string cursorAt(Page& p, float dx, float dy, bool inTextField, bool inControl) {
        Node* n = nodeAt(p, dx, dy);
        while (n && (n->type != Node::T::Element || !n->style)) n = n->parent;
        std::string kw = n ? *style_keyword(*n->style, "cursor") : "auto";
        if (size_t comma = kw.rfind(','); comma != std::string::npos) kw = std::string(trim(std::string_view(kw).substr(comma + 1)));
        if (kw != "auto") return kw;
        if (inTextField) return "text";
        for (const Node* a = n; a && !inControl; a = a->parent) inControl = a->is("button");  // (a button's label is no text to select)
        if (inControl) return "default";
        for (const DItem& d : p.lo.items)
            if (d.k == DItem::K::Text && dx >= d.x && dx < d.x + d.w && dy >= d.y && dy < d.y + d.h) return "text";
        return "default";
    }
    // Windows' cursor for a cursor keyword, null for none
    static LPCWSTR systemCursor(const std::string& kw) {
        static const std::pair<const char*, LPCWSTR> kCursors[] = {
            {"none", nullptr}, {"pointer", IDC_HAND}, {"text", IDC_IBEAM}, {"vertical-text", IDC_IBEAM}, {"wait", IDC_WAIT},
            {"progress", IDC_APPSTARTING}, {"help", IDC_HELP}, {"crosshair", IDC_CROSS}, {"cell", IDC_CROSS}, {"move", IDC_SIZEALL},
            {"all-scroll", IDC_SIZEALL}, {"not-allowed", IDC_NO}, {"no-drop", IDC_NO}, {"e-resize", IDC_SIZEWE}, {"w-resize", IDC_SIZEWE},
            {"ew-resize", IDC_SIZEWE}, {"col-resize", IDC_SIZEWE}, {"n-resize", IDC_SIZENS}, {"s-resize", IDC_SIZENS},
            {"ns-resize", IDC_SIZENS}, {"row-resize", IDC_SIZENS}, {"ne-resize", IDC_SIZENESW}, {"sw-resize", IDC_SIZENESW},
            {"nesw-resize", IDC_SIZENESW}, {"nw-resize", IDC_SIZENWSE}, {"se-resize", IDC_SIZENWSE}, {"nwse-resize", IDC_SIZENWSE},
            {"grab", IDC_HAND}, {"grabbing", IDC_HAND}};  // (Windows has no grabbing hand: the pointing one stands in)
        for (auto& [name, id] : kCursors)
            if (kw == name) return id;
        return IDC_ARROW;  // default, and the ones Windows has no cursor for (context-menu, alias, copy, zoom-in, zoom-out)
    }
    // The text position at a point of the page: in the text there, or on the nearest line (CSSOM View's caret position)
    // (only in the text inside `within`, when given; `cost` is how far it is, a line counting more than any width)
    bool textAt(Page& p, float dx, float dy, const Node*& node, uint32_t& off, const Node* within = nullptr, float* cost = nullptr) {
        const DItem* best = nullptr;
        float bestCost = FLT_MAX;
        for (const DItem& d : p.lo.items) {
            if (d.k != DItem::K::Text || !d.pieceCount || !d.tl) continue;
            if (within && (d.pieceFirst >= p.lo.textPieces.size() || !insideOf(p.lo.textPieces[d.pieceFirst].node, within))) continue;
            float top = d.lineHeight > 0 && !d.turn ? d.y + d.lineTop : d.y, bottom = d.lineHeight > 0 && !d.turn ? top + d.lineHeight : d.y + d.h;
            float vy = dy < top ? top - dy : dy >= bottom ? dy - bottom : 0, vx = dx < d.x ? d.x - dx : dx > d.x + d.w ? dx - d.x - d.w : 0;
            float cost = vy * 1000 + vx;
            if (cost <= bestCost) {  // (the last of equals is the one on top)
                bestCost = cost;
                best = &d;
            }
        }
        if (!best || best->pieceFirst + best->pieceCount > p.lo.textPieces.size()) return false;
        if (cost) *cost = bestCost;
        BOOL trailing = FALSE, inside = FALSE;
        DWRITE_HIT_TEST_METRICS m{};
        float lx = dx - best->x, ly = dy - best->y, lh = best->h;  // (in the text's own lines: turned text turned back)
        if (best->turn == 1) lx = dy - best->y, ly = best->x + best->w - dx, lh = best->w;
        else if (best->turn == 3) lx = best->y + best->h - dy, ly = dx - best->x, lh = best->w;
        if (FAILED(best->tl->HitTestPoint(lx, std::clamp(ly, 0.f, lh - 1), &trailing, &inside, &m))) return false;
        uint32_t at = m.textPosition + (trailing ? m.length : 0);
        const TextPiece* pc = p.lo.textPieces.data() + best->pieceFirst;
        at = std::max(at, pc[0].at);  // (not on a bidi control the text begins with)
        uint32_t k = 0;
        while (k + 2 < best->pieceCount && pc[k + 1].at <= at) ++k;
        if (!pc[k].node) return false;
        node = pc[k].node;
        off = std::min(pc[k].off + std::min(at, pc[k + 1].at) - pc[k].at, nodeLength(node));
        return true;
    }
    // ------------------------------------------------------------------ editing (HTML 6.8)
    // Whether a node is editable (6.8.1): as the nearest contenteditable attribute round it says, else as designMode
    static bool editableNode(const Document& d, const Node* n) {
        for (; n; n = n->parent) {
            if (n->type != Node::T::Element) continue;
            if (const std::string* ce = n->attr("contenteditable")) {
                std::string v = lower(*ce);
                if (v.empty() || v == "true" || v == "plaintext-only") return true;
                if (v == "false") return false;
            }
        }
        return d.designMode;
    }
    // The editing host round an editable node: its topmost editable element (the root element in designMode)
    static Node* editingHostOf(const Document& d, Node* n) {
        if (!n || !editableNode(d, n)) return nullptr;
        Node* host = n->type == Node::T::Element ? n : n->parent;
        while (host && host->parent && host->parent->type == Node::T::Element && editableNode(d, host->parent)) host = host->parent;
        return host;
    }
    static bool insideOf(const Node* n, const Node* a) {
        for (; n; n = n->parent)
            if (n == a) return true;
        return false;
    }
    // A tab's origin, serialized: its document's, an about: document's that of the frame it is in, "null" when opaque
    static std::string tabOrigin(const Tab& tab) {
        const Tab* t = &tab;
        while (t->page && !(t->page->sandbox & SB_Origin) && istarts(t->page->url, "about:") && t->parent) t = t->parent;
        if (!t->page || (t->page->sandbox & SB_Origin)) return "null";
        Url u = Url::parse(t->page->url);
        return u.valid && u.special && !u.host.empty() ? u.origin() : "null";
    }
    // Whether a document may use a feature (Permissions Policy, 9.8 and 9.9): a top-level one may (the features here
    // have the default allowlist 'self'); a frame's only when the document it is in may and its container policy
    // allows its origin: the iframe's allow attribute for the feature ('*', 'self', 'src', 'none' or origins; none
    // given: 'src'), else allowfullscreen for fullscreen, else 'self' (the same origin as the parent's)
    bool featureAllowed(const Tab& t, const std::string& feature) {
        if (!t.parent || !t.frameElement) return true;
        if (!featureAllowed(*t.parent, feature)) return false;
        std::string mine = tabOrigin(t), parent = tabOrigin(*t.parent);
        if (const std::string* allow = t.frameElement->attr("allow"))
            for (size_t at = 0; at <= allow->size();) {
                size_t end = allow->find(';', at);
                if (end == std::string::npos) end = allow->size();
                std::vector<std::string> words;
                {
                    std::string part = allow->substr(at, end - at);
                    for (size_t i = 0; i < part.size();) {
                        while (i < part.size() && isspace((unsigned char)part[i])) ++i;
                        size_t j = i;
                        while (j < part.size() && !isspace((unsigned char)part[j])) ++j;
                        if (j > i) words.push_back(part.substr(i, j - i));
                        i = j;
                    }
                }
                at = end + 1;
                if (words.empty() || lower(words[0]) != feature) continue;
                if (words.size() == 1) return mine != "null";  // ('src')
                for (size_t i = 1; i < words.size(); ++i) {
                    std::string w = lower(words[i]);
                    if (w == "*" || (w == "'src'" && mine != "null") || (w == "'self'" && mine == parent && mine != "null") || (w != "'none'" && w == mine)) return true;
                }
                return false;
            }
        if (feature == "fullscreen" && t.frameElement->attr("allowfullscreen")) return true;
        return mine == parent && mine != "null";
    }
    // An editing host focused (as other browsers do it): the caret at the start of its first text, or of the host, when
    // the selection is not in it already
    void caretToStart(Page& p, Node* host) {
        if (p.hasSelection)
            if (Node* f = nodeAtPos(*p.doc, p.selFocus); f && insideOf(f, host)) return;
        std::vector<Node*> st{host};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            bool seen = n->type == Node::T::Text && n->text.find_first_not_of(" \t\n\r") != std::string::npos;
            if (seen || n->is("br")) {
                Node* at = seen ? n : n->parent;
                uint32_t off = 0;
                if (!seen)
                    while (at->kids[off].get() != n) ++off;
                select(p, at, off, at, off);
                return;
            }
            for (auto k = n->kids.rbegin(); k != n->kids.rend(); ++k) st.push_back(k->get());
        }
        select(p, host, 0, host, 0);
    }
    // Where a caret at a boundary point shows: in the text item it is in, before character `at` (at a piece's end, a
    // line's end or white space that is not shown, the end of the last piece before it); else at the start of the box
    // after it (a <br>'s: where its line ends) or of the empty element it is in, x y and h tall
    struct Caret {
        const DItem* item = nullptr;
        uint32_t at = 0;
        bool box = false;
        float x = 0, y = 0, h = 0;
        Color c;
    } caretPaint;
    Caret caretAt(Page& p, const Node* n, uint32_t off) {
        Caret k;
        const Node* text = nullptr;
        uint32_t to = 0;
        if (n->type == Node::T::Text) text = n, to = off;
        else if (off < n->kids.size() && n->kids[off]->type == Node::T::Text && !n->kids[off]->text.empty()) text = n->kids[off].get();
        else if (off > 0 && off <= n->kids.size() && n->kids[off - 1]->type == Node::T::Text) text = n->kids[off - 1].get(), to = nodeLength(text);
        if (text) {
            uint32_t lastOff = 0;
            for (const DItem& d : p.lo.items) {
                if (d.k != DItem::K::Text || !d.pieceCount || d.pieceFirst + d.pieceCount > p.lo.textPieces.size()) continue;
                const TextPiece* pc = p.lo.textPieces.data() + d.pieceFirst;
                for (uint32_t i = 0; i + 1 < d.pieceCount; ++i) {
                    if (pc[i].node != text || pc[i].off > to) continue;
                    uint32_t len = pc[i + 1].at - pc[i].at;
                    if (to < pc[i].off + len) {
                        k.item = &d, k.at = pc[i].at + (to - pc[i].off), k.c = d.c;
                        return k;
                    }
                    if (!k.item || pc[i].off >= lastOff) k.item = &d, k.at = pc[i].at + len, k.c = d.c, lastOff = pc[i].off;
                }
            }
            if (k.item) return k;
        }
        const Node* at = off < n->kids.size() ? n->kids[off].get() : nullptr;
        const Node* holder = n->type == Node::T::Element ? n : n->parent;
        if (holder && holder->style) k.c = holder->style->color;
        if (at && at->type == Node::T::Element && at->hasBox) {
            k.box = true, k.x = at->bx, k.y = at->by, k.h = at->bh;
        } else if (n->type == Node::T::Element && n->hasBox && n->style && n->kids.empty()) {
            const Style& s = *n->style;
            k.box = true;
            k.x = n->bx + s.border[3] + std::max(0.f, s.padding[3].resolve(n->bw));
            k.y = n->by + s.border[0] + std::max(0.f, s.padding[0].resolve(n->bw));
            k.h = s.lh();
        }
        return k;
    }
    // The caret painted: a collapsed selection in an editable region of the document that has the focus, inside the
    // focused element unless the whole document is editable
    void prepareCaret(Page& p, const Tab& t) {
        caretPaint = {};
        if (!p.hasSelection || !p.doc || p.selAnchor.off != p.selFocus.off || p.selAnchor.path != p.selFocus.path) return;
        Node* n = nodeAtPos(*p.doc, p.selFocus);
        if (!n || (focus ? tabOfNode(focus) : cur()) != &t || !editableNode(*p.doc, n)) return;
        if (!p.doc->designMode && !(focus && insideOf(n, focus))) return;
        caretPaint = caretAt(p, n, p.selFocus.off);
    }
    bool caretIn(const DItem& d, uint32_t& at) override {
        if (caretPaint.item != &d || !caretOn) return false;
        at = caretPaint.at;
        return true;
    }
    void paintBoxCaret(ID2D1RenderTarget* rt) {  // (one in text is painted with it)
        if (!caretPaint.box || !caretOn) return;
        brush->SetColor(colf(caretPaint.c));
        rt->FillRectangle(D2D1::RectF(caretPaint.x, caretPaint.y, caretPaint.x + 1, caretPaint.y + caretPaint.h), brush.Get());
    }
    // The caret's x and the top and height of its line (glyphs: the height of its font's characters instead, which is
    // what is brought into view)
    static bool caretLine(const Caret& k, float& x, float& top, float& h, bool glyphs = false) {
        if (k.box) {
            x = k.x, top = k.y, h = k.h;
            return true;
        }
        if (!k.item || !k.item->tl) return false;
        float px = 0, py = 0;
        DWRITE_HIT_TEST_METRICS m{};
        if (FAILED(k.item->tl->HitTestTextPosition(k.at, FALSE, &px, &py, &m))) return false;
        x = k.item->x + px;
        // (glyphs: from the line's top, as tall as the text's font, as other browsers measure a caret)
        top = k.item->lineHeight > 0 ? k.item->y + k.item->lineTop : k.item->y + m.top;
        h = glyphs ? k.item->h : k.item->lineHeight > 0 ? k.item->lineHeight : m.height;
        return true;
    }
    // The caret position nearest a point in an editing host: in its text, or before one of its <br>s (which stands for
    // the line it ends); in an empty host, its start
    void caretAtPoint(Page& p, Node* host, float dx, float dy, const Node*& node, uint32_t& off) {
        float best = FLT_MAX;
        bool found = textAt(p, dx, dy, node, off, host, &best);
        std::vector<Node*> st{host};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            if (n->type != Node::T::Element) continue;
            if (n->is("br") && n->hasBox && n->parent) {
                float vy = dy < n->by ? n->by - dy : dy >= n->by + n->bh ? dy - n->by - n->bh : 0, vx = std::fabs(dx - n->bx);
                if (vy * 1000 + vx < best) {  // (text wins a tie: the same place)
                    best = vy * 1000 + vx;
                    node = n->parent;
                    auto& sib = n->parent->kids;
                    off = (uint32_t)(std::find_if(sib.begin(), sib.end(), [&](auto& k) { return k.get() == n; }) - sib.begin());
                    found = true;
                }
            }
            for (auto& k : n->kids) st.push_back(k.get());
        }
        if (!found) node = host, off = 0;
    }
    // The caret brought into view after an edit or a move (as other browsers do): each scroll container round it, from
    // the innermost, and then the page, scrolled as little as shows its line
    void revealCaret(Tab& t) {
        Page* p = t.page.get();
        for (int pass = 0; pass < 8 && p && p->doc && p->hasSelection && t.page.get() == p; ++pass) {
            ensureLayout(t);
            Node* fn = nodeAtPos(*p->doc, p->selFocus);
            float x, top, h;
            if (!fn || !caretLine(caretAt(*p, fn, p->selFocus.off), x, top, h, true)) return;
            Node* moved = nullptr;
            for (Node* n = fn; n && !moved; n = flat_parent(n)) {
                if (n->type != Node::T::Element || !n->hasBox || !n->style || n->style->overflow != 2 || n->scrollRange <= 0) continue;
                const Style& s = *n->style;
                float viewTop = n->by + s.border[0], viewBottom = n->by + n->bh - s.border[2];
                float d = top < viewTop ? top - viewTop : top + h > viewBottom ? top + h - viewBottom : 0;
                // (to whole pixels, as other browsers scroll)
                float to = std::clamp(d > 0 ? std::ceil(n->scrollTop + d) : std::floor(n->scrollTop + d), 0.f, n->scrollRange);
                if (to == n->scrollTop) continue;
                n->scrollTop = to;
                p->scrollDirty = true;
                moved = n;
            }
            if (moved) {  // (laid out again, and on outwards)
                fireEvent(t, moved, "scroll", false, false);
                continue;
            }
            float vh = viewH(t), d = top < t.scroll ? top - t.scroll : top + h > t.scroll + vh ? top + h - t.scroll - vh : 0;
            if (d != 0 && &t == cur()) scrollBy(d > 0 ? std::ceil(t.scroll + d) - t.scroll : std::floor(t.scroll + d) - t.scroll);
            return;
        }
    }
    // Up and Down keep the column they started from (as other browsers do): where the caret was when a run of them
    // began, as long as the caret is where the last of them left it
    SelPos goalAt;
    float goalX = 0;
    bool goalSet = false;
    // Moving the caret a line up or down, or to the start or end of its line (Home, End), in its editing host; with
    // shift the selection's focus moves and its anchor stays
    void caretLineMove(Tab& t, WPARAM vk, bool extend) {
        Page* p = t.page.get();
        Node* fn = p && p->doc && p->hasSelection ? nodeAtPos(*p->doc, p->selFocus) : nullptr;
        Node* host = fn ? editingHostOf(*p->doc, fn) : nullptr;
        float x, top, h;
        if (!host || !caretLine(caretAt(*p, fn, p->selFocus.off), x, top, h)) return;
        bool vertical = vk == VK_UP || vk == VK_DOWN;
        if (vertical && goalSet && goalAt.path == p->selFocus.path && goalAt.off == p->selFocus.off) x = goalX;
        float tx = x, ty = top + h / 2;
        if (vk == VK_UP) ty = top - 1;
        else if (vk == VK_DOWN) ty = top + h + 1;
        else tx = vk == VK_HOME ? -1e6f : 1e6f;
        const Node* nn;
        uint32_t no;
        caretAtPoint(*p, host, tx, ty, nn, no);
        if (!extend) {
            select(*p, nn, no, nn, no);
        } else if (auto f = posOf(nn, no)) {
            p->selFocus = *f;
            invalidate();
        }
        goalSet = vertical;
        goalAt = p->selFocus, goalX = x;
        selectionChanged(t);
    }
    // What a key does where the selection is in an editable region (Input Events 2): Backspace and Enter type (their
    // WM_CHAR does the work), Delete deletes forward, the arrows and Home and End move the caret. 0: not editing
    // there; 1: done.
    int editKey(Tab& t, WPARAM vk, bool shift, bool ctrl = false) {
        if (!t.page || !t.page->script) return 0;
        ScriptHost& s = *t.page->script;
        if (ctrl) {  // by words: Ctrl with the arrows, Backspace and Delete
            // (and formatting: Ctrl+B, Ctrl+I, Ctrl+U)
            const char* kind = vk == VK_LEFT ? "wordleft" : vk == VK_RIGHT ? "wordright" : vk == VK_BACK ? "deleteWordBackward" : vk == VK_DELETE ? "deleteWordForward"
                             : vk == 'B' ? "formatBold" : vk == 'I' ? "formatItalic" : vk == 'U' ? "formatUnderline" : nullptr;
            if (!kind) return 0;
            bool done = s.editAction(kind, shift && (vk == VK_LEFT || vk == VK_RIGHT) ? "extend" : "");
            afterScript(t);
            if (done) revealCaret(t);
            return done ? 1 : 0;
        }
        switch (vk) {
            case VK_BACK:
            case VK_RETURN:
            case VK_SPACE: return s.editAction("query") ? 1 : 0;
            case VK_DELETE:
            case VK_LEFT:
            case VK_RIGHT: {
                bool done = s.editAction(vk == VK_DELETE ? "deleteContentForward" : vk == VK_LEFT ? "left" : "right", shift ? "extend" : "");
                afterScript(t);
                if (done) revealCaret(t);
                return done ? 1 : 0;
            }
            case VK_UP:
            case VK_DOWN:
            case VK_HOME:
            case VK_END:
                if (!s.editAction("query")) return 0;
                ensureLayout(t);
                caretLineMove(t, vk, shift);
                revealCaret(t);
                return 1;
        }
        return 0;
    }
    // Typing where the selection is in an editable region: a character (the two halves of one outside the BMP
    // together), Backspace, Enter (with shift, a line break); Ctrl+A selects all of the editing host, Ctrl+C, Ctrl+X and
    // Ctrl+V copy, cut and paste (as text). False when it is not in one.
    wchar_t typedHigh = 0;
    bool editChar(wchar_t ch) {
        Tab* t = cur();
        if (!t || !t->page || !t->page->script) return false;
        ScriptHost& s = *t->page->script;
        if (ch == 26 || ch == 25) {  // Ctrl+Z undoes, Ctrl+Y and Ctrl+Shift+Z redo
            bool done = s.editAction(ch == 26 && !charMods.shift ? "historyUndo" : "historyRedo");
            if (done) {
                afterScript(*t);
                if (t == cur()) revealCaret(*t);
            }
            return done;
        }
        if (ch == 1 || ch == 22) {
            std::string markup = ch == 22 ? clipboardHtml() : std::string();
            bool done = ch == 1 ? s.editAction("selectAll") : s.editAction("paste", narrow(clipboard()), nullptr, &markup);
            if (done) afterScript(*t);
            if (done && ch == 1) selectionChanged(*t);
            return done;
        }
        if (ch == 3 || ch == 24) {
            std::optional<std::string> given;  // (what a cancelled copy or cut event put on its clipboardData)
            std::string givenHtml;
            Page& p = *t->page;
            if (!s.editAction(ch == 3 ? "copy" : "cut", "", &given, nullptr, &givenHtml)) return false;
            if (given) {
                if (!given->empty() || !givenHtml.empty()) setClipboard(widen(*given), givenHtml);
            } else if (std::wstring text = selectionText(p); !text.empty()) {
                setClipboard(text, selectionMarkup(p));
                if (ch == 24 && t->page.get() == &p && p.script) p.script->editAction("deleteByCut");
            }
            afterScript(*t);
            return true;
        }
        if ((ch < 32 && ch != 8 && ch != 13) || ch == 127) return false;
        if (IS_HIGH_SURROGATE(ch)) {
            typedHigh = ch;
            return s.editAction("query");
        }
        std::wstring typed(1, ch);
        if (IS_LOW_SURROGATE(ch)) {
            if (!typedHigh) return false;
            typed.insert(typed.begin(), typedHigh);
        }
        typedHigh = 0;
        bool done = ch == 8 ? s.editAction("deleteContentBackward")
                  : ch == 13 ? s.editAction(charMods.shift ? "insertLineBreak" : "insertParagraph")
                             : s.editAction("insertText", narrow(typed));
        if (done) {
            afterScript(*t);
            if (t == cur()) revealCaret(*t);
        }
        return done;
    }
    // The activation behaviour of a focused element from the keyboard (HTML 6.6.?: a synthetic click): a link follows
    // its href on Enter, a button or a summary is pressed
    void activateFocused(Tab& t, Node* n, bool enter) {
        if (!t.page) return;
        Page& p = *t.page;
        bool link = (n->is("a") || n->is("area")) && n->attr("href");
        if (link && !enter) return;
        if (!fireEvent(t, n, "click", true, true) || t.page.get() != &p) return;
        if (link) followHyperlink(t, n, true);
        else if (n->is("button")) pressButton(p, n);
        else if (Node* details = details_of_summary(n)) {
            if (p.script) p.script->toggleDetails(details);
        }
        invalidate();
    }
    // Selecting with the mouse: a press puts a collapsed selection there (two presses select the word, three the
    // block), and moving with the button down extends it
    int selTabId = 0, pressCount = 0;
    double lastPressAt = -1e9;
    float lastPressX = 0, lastPressY = 0;
    // A left press on the page whose mousedown was not cancelled: in a text control, its caret or selection; elsewhere
    // the page's selection
    void pressAt(Tab& t, Page& p, float dx, float dy) {
        double now = now_ms();
        pressCount = now - lastPressAt < GetDoubleClickTime() && std::fabs(dx - lastPressX) < 4 && std::fabs(dy - lastPressY) < 4 ? pressCount + 1 : 1;
        lastPressAt = now;
        lastPressX = dx;
        lastPressY = dy;
        fieldDragging = false;
        if (int wi = widgetAt(dx, dy); wi >= 0) fieldPress(t, wi, dx, dy, pressCount);
        else beginSelection(t, p, dx, dy);
    }
    void beginSelection(Tab& t, Page& p, float dx, float dy) {
        const Node* n;
        uint32_t off;
        Node* host = p.doc ? editingHostOf(*p.doc, nodeAt(p, dx, dy)) : nullptr;
        if (host && pressCount == 1) {  // (in an editing host: the caret, at the nearest place in it)
            caretAtPoint(p, host, dx, dy, n, off);
            select(p, n, off, n, off);
            selTabId = t.id;
            selectionChanged(t);
            return;
        }
        if (!textAt(p, dx, dy, n, off) || unselectable(n)) {  // (a press on text that cannot be selected starts none)
            select(p, nullptr, 0, nullptr, 0);
            selectionChanged(t);
            return;
        }
        if (pressCount == 1) {
            select(p, n, off, n, off);
            selTabId = t.id;
        } else if (pressCount == 2) {  // the word (letters, digits and _) there
            std::wstring s = widen(n->text);
            auto inWord = [&](size_t i) { return i < s.size() && (iswalnum(s[i]) || s[i] == L'_'); };
            size_t a = off, b = off;
            while (a > 0 && inWord(a - 1)) --a;
            while (inWord(b)) ++b;
            if (a == b && b < s.size()) ++b;
            select(p, n, (uint32_t)a, n, (uint32_t)b);
        } else {  // the block it is in
            const Node* blk = n->parent;
            while (blk && blk->parent && blk->type == Node::T::Element && blk->style && blk->style->display == Display::Inline) blk = blk->parent;
            if (blk) select(p, blk, 0, blk, (uint32_t)blk->kids.size());
        }
        selectionChanged(t);
    }
    void dragTo(Tab& t, float dx, float dy) {  // (the page's selection, or the focused text control's)
        int wi = fieldDragging ? widgetIndex(focus) : -1;
        if (wi >= 0 && focusText()) {
            if (size_t at = textHit(t.page->lo.widgets[wi], dx, dy); at != fCaret) {
                fCaret = at;
                invalidate();
            }
        } else if (!fieldDragging) {
            extendSelection(t, *t.page, dx, dy);
        }
    }
    void extendSelection(Tab& t, Page& p, float dx, float dy) {
        const Node* n;
        uint32_t off;
        if (!p.hasSelection || !textAt(p, dx, dy, n, off)) return;
        auto f = posOf(n, off);
        if (!f || (f->path == p.selFocus.path && f->off == p.selFocus.off)) return;
        p.selFocus = *f;
        invalidate();
        selectionChanged(t);
    }
    std::string selectionMarkup(Page& p) {  // the selection as markup, for the clipboard (from the page's script)
        std::optional<std::string> markup;
        if (p.script) p.script->editAction("selectionHTML", "", &markup);
        return markup ? *markup : std::string();
    }
    void selectionChanged(Tab& t) {  // selectionchange at the document (Selection API 2, 3)
        if (!t.page || !t.page->script) return;
        t.page->script->dispatch(t.page->doc->root.get(), "selectionchange", false, false);
        afterScript(t);
    }
    // The selected text, for the clipboard: the text nodes' data in the selection, white space collapsed outside
    // preformatted text, a line break at each block and each br
    std::wstring selectionText(Page& p) {
        prepareSelection(p);
        if (!selPaint.on) return {};
        std::wstring out;
        std::vector<const Node*> st{p.doc->root.get()};
        while (!st.empty()) {
            const Node* n = st.back();
            st.pop_back();
            auto it = selPaint.order.find(n);
            if (it == selPaint.order.end()) continue;
            int64_t pre = it->second.first;
            if ((int64_t)it->second.second < selPaint.start.first || pre > selPaint.end.first) continue;  // all of it outside
            if (n->type == Node::T::Element && n->style && n->style->display == Display::None) continue;
            if (n->type == Node::T::Element && pre > selPaint.start.first) {
                bool block = n->name == "br" || (n->style && n->style->display != Display::Inline && n->style->display != Display::InlineBlock);
                if (block && !out.empty() && out.back() != L'\n') out += L'\n';
            }
            if (n->type == Node::T::Text && !unselectable(n)) {
                std::wstring s = widen(n->text);
                int64_t lo = pre == selPaint.start.first ? std::max<int64_t>(0, selPaint.start.second) : 0;
                int64_t hi = pre == selPaint.end.first ? std::min<int64_t>((int64_t)s.size(), selPaint.end.second < 0 ? 0 : selPaint.end.second) : (int64_t)s.size();
                if (pre == selPaint.end.first && selPaint.end.second < 0) hi = 0;
                if (hi > lo) {
                    s = s.substr((size_t)lo, (size_t)(hi - lo));
                    bool pre_ = n->parent && n->parent->style && (n->parent->style->whiteSpace == 1 || n->parent->style->whiteSpace == 3);
                    for (wchar_t ch : s) {
                        bool sp = ch == L' ' || ch == L'\n' || ch == L'\t' || ch == L'\r';
                        if (pre_ || !sp) out += ch;
                        else if (!out.empty() && out.back() != L' ' && out.back() != L'\n') out += L' ';
                    }
                }
            }
            for (auto k = n->kids.rbegin(); k != n->kids.rend(); ++k) st.push_back(k->get());
        }
        return out;
    }

    // A media element's controls (HTML 4.8.11.13): a bar along the bottom of its box with play or pause, the time and
    // a track of how far it has played, which a click seeks along
    static RectF mediaBar(const RectF& box) { return {box.l, std::max(box.t, box.b - 36), box.r, box.b}; }
    static RectF mediaTrack(const RectF& box) {
        RectF bar = mediaBar(box);
        float l = bar.l + 36 + 100, r = bar.r - 14, mid = (bar.t + bar.b) / 2;
        return r - l < 24 ? RectF{} : RectF{l, mid - 2, r, mid + 2};
    }
    static std::wstring clockText(double s) {
        if (!std::isfinite(s) || s < 0) s = 0;
        long t = (long)s, h = t / 3600, m = t / 60 % 60, sec = t % 60;
        wchar_t buf[32];
        if (h) swprintf(buf, 32, L"%ld:%02ld:%02ld", h, m, sec);
        else swprintf(buf, 32, L"%ld:%02ld", m, sec);
        return buf;
    }
    void paintMediaControls(ID2D1RenderTarget* rt, const RectF& box, Node* n) {
        bool paused = true;
        double time = 0, duration = NAN;
        media_controls_state(n, paused, time, duration);
        RectF bar = mediaBar(box), track = mediaTrack(box);
        rt->PushAxisAlignedClip(box.d(), D2D1_ANTIALIAS_MODE_ALIASED);
        fill(rt, bar, 0x000000, 0.55f);
        text(rt, paused ? L"\uE768" : L"\uE769", fIcon.Get(), {bar.l, bar.t, bar.l + 36, bar.b}, 0xffffff);  // play, pause
        text(rt, clockText(time) + L" / " + clockText(std::isfinite(duration) ? duration : 0), fSmall.Get(), {bar.l + 36, bar.t, bar.l + 36 + 96, bar.b}, 0xffffff);
        if (track.w() > 0) {
            fill(rt, track, 0xffffff, 0.35f);
            double f = std::isfinite(duration) && duration > 0 ? std::clamp(time / duration, 0.0, 1.0) : 0;
            fill(rt, {track.l, track.t, track.l + (float)(track.w() * f), track.b}, 0xffffff);
        }
        rt->PopAxisAlignedClip();
    }

    // ------------------------------------------------------------------ drawing
    void text(ID2D1RenderTarget* rt, std::wstring_view s, IDWriteTextFormat* f, RectF r, uint32_t color, float alpha = 1) {
        brush->SetColor(hexc(color, alpha));
        rt->DrawText(s.data(), (UINT32)s.size(), f, r.d(), brush.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    void fill(ID2D1RenderTarget* rt, RectF r, uint32_t color, float alpha = 1) {
        brush->SetColor(hexc(color, alpha));
        rt->FillRectangle(r.d(), brush.Get());
    }
    void rfill(ID2D1RenderTarget* rt, RectF r, float rad, uint32_t color, float alpha = 1) {
        brush->SetColor(hexc(color, alpha));
        rt->FillRoundedRectangle(D2D1::RoundedRect(r.d(), rad, rad), brush.Get());
    }

    void drawFrame(ID2D1RenderTarget* rt, uint64_t gen) {
        if (!brush || brushGen != gen) {
            brush.Reset();
            rt->CreateSolidColorBrush(hexc(0), &brush);
            brushGen = gen;
        }
        rt->SetTransform(D2D1::Matrix3x2F::Identity());
        rt->Clear(hexc(0xffffff));
        Tab* t = cur();
        if (t) ensureLayout(*t);
        drawContent(rt, gen);
        if (!pageFullscreen) drawChrome(rt);
        if (devOpen) drawDev(rt);
    }

    // When the pages painted want painting again: at the next frame while animations run, or when an animated
    // picture shows its next frame; the soonest of what a paint asks (its frames' pages included)
    double frameDue = -1;
    void wantFrame(bool running, const Page& p) {
        double due = running ? 16 : -1, now = now_ms();
        for (const ImageRes& im : p.images)
            if (!im.frames.empty()) {
                double in;
                image_frame_at(im, now, &in);
                if (in >= 0) due = due < 0 ? in : std::min(due, in);
            }
        if (due >= 0) frameDue = frameDue < 0 ? due : std::min(frameDue, due);
    }

    void drawContent(ID2D1RenderTarget* rt, uint64_t gen) {
        RectF cr = contentRect();
        Tab* t = cur();
        rt->PushAxisAlignedClip(cr.d(), D2D1_ANTIALIAS_MODE_ALIASED);
        if (t && t->page) {
            Page& p = *t->page;
            const Color& c = p.lo.canvas;
            brush->SetColor(D2D1::ColorF(c.r, c.g, c.b, 1));
            rt->FillRectangle(cr.d(), brush.Get());
            if ((p.lazyWaiting || t->lazyFrames) && t->scroll != p.viewTop) lazyCheck(*t);
            rt->SetTransform(D2D1::Matrix3x2F::Translation(cr.l, cr.t - t->scroll));
            paintPage = &p;
            paintTab = t;
            paintGen = gen;
            prepareSelection(p);
            prepareCaret(p, *t);
            advance_animation_clock();  // (a frame: what is painted is the animations as they are now)
            bool running = paint_items(rt, brush.Get(), p.lo, p.images, t->scroll, t->scroll + cr.h(), gen, this);
            paintBoxCaret(rt);
            paintTab = nullptr;
            wantFrame(running || p.animEventsPending, p);
            if (frameDue >= 0 && hwnd) SetTimer(hwnd, kAnimTimer, (UINT)std::max(1.0, frameDue), nullptr);  // the next frame
            frameDue = -1;
            paintPage = nullptr;
            if (popup >= 0 && popup < (int)p.lo.widgets.size()) {
                const WidgetArea& w = p.lo.widgets[popup];
                auto opts = select_options(w.node);
                RectF pr = popupRect(w, opts.size());
                fill(rt, {pr.l + 2, pr.t + 2, pr.r + 2, pr.b + 2}, 0x000000, 0.12f);
                fill(rt, pr, 0xffffff);
                brush->SetColor(hexc(0x8a8d91));
                rt->DrawRectangle(D2D1::RectF(pr.l + .5f, pr.t + .5f, pr.r - .5f, pr.b - .5f), brush.Get(), 1);
                int sel = selected_index(w.node);
                for (int row = 0; row < 12 && popupScroll + row < (int)opts.size(); ++row) {
                    int i = popupScroll + row;
                    RectF rr{pr.l + 1, pr.t + 1 + row * kRowH, pr.r - 1, pr.t + 1 + (row + 1) * kRowH};
                    if (i == sel) fill(rt, rr, 0x1a73e8);
                    text(rt, widen(option_text(opts[i])), fUi.Get(), {rr.l + 8, rr.t, rr.r - 4, rr.b}, i == sel ? 0xffffff : 0x202124);
                }
            }
            for (Node* hn : {devSel, devHover}) {
                if (!hn || !hn->hasBox || !devOpen) continue;
                brush->SetColor(hexc(0x6fa8dc, hn == devHover ? 0.35f : 0.22f));
                rt->FillRectangle(D2D1::RectF(hn->bx, hn->by, hn->bx + hn->bw, hn->by + hn->bh), brush.Get());
                brush->SetColor(hexc(0x1a73e8, 0.9f));
                rt->DrawRectangle(D2D1::RectF(hn->bx, hn->by, hn->bx + hn->bw, hn->by + hn->bh), brush.Get(), 1.f);
            }
            rt->SetTransform(D2D1::Matrix3x2F::Identity());
            float docH = p.lo.height, viewH = cr.h();
            if (docH > viewH + 1) {
                float th = std::max(30.f, viewH * viewH / docH);
                float ms = docH - viewH;
                float ty = cr.t + (t->scroll / ms) * (viewH - th);
                rfill(rt, {cr.r - kSbW + 2, ty + 2, cr.r - 2, ty + th - 2}, 3, 0x000000, dragSb ? 0.45f : 0.28f);
            }
        }
        if (t && t->loading) fill(rt, {cr.l, cr.t, cr.l + cr.w() * 0.35f, cr.t + 2.5f}, 0x1a73e8);
        if (pendSave) {
            RectF ir = infoRect();
            fill(rt, ir, 0xe8f0fe);
            fill(rt, {ir.l, ir.b - 1, ir.r, ir.b}, 0xb6c7e3);
            std::string host = pendSave->origin.substr(pendSave->origin.find("//") == std::string::npos ? 0 : pendSave->origin.find("//") + 2);
            std::wstring msg = (pendSave->update ? L"Update the saved password for " : L"Save the password for ") + widen(host) +
                               (pendSave->user.empty() ? L"?" : L" (" + widen(pendSave->user) + L")?") + L"  Stored encrypted on this PC.";
            text(rt, L"", fIcon.Get(), {ir.l + 10, ir.t, ir.l + 34, ir.b}, 0x1a73e8);
            text(rt, msg, fUi.Get(), {ir.l + 40, ir.t, infoBtn(1).l - 12, ir.b}, 0x202124);
            rfill(rt, infoBtn(0), 6, 0x1a73e8);
            text(rt, pendSave->update ? L"Update" : L"Save", fUiC.Get(), infoBtn(0), 0xffffff);
            rfill(rt, infoBtn(1), 6, 0xffffff);
            text(rt, L"Not now", fUiC.Get(), infoBtn(1), 0x1a73e8);
        }
        if (!hoverHref.empty()) {
            std::wstring s = widen(hoverHref);
            float w = std::min(cr.w() * 0.6f, ts.width(Style{}, s) * 0.8f + 24);
            RectF r{cr.l, H - 24, cr.l + std::max(120.f, w), H};
            fill(rt, r, 0xf1f3f4);
            fill(rt, {r.l, r.t, r.r, r.t + 1}, 0xdadce0);
            fill(rt, {r.r - 1, r.t, r.r, r.b}, 0xdadce0);
            text(rt, s, fSmall.Get(), {r.l + 8, r.t, r.r - 6, r.b}, 0x3c4043);
        }
        rt->PopAxisAlignedClip();
    }

    // Each row is painted in its own band, from the top down; the last line meets the page
    void drawChrome(ID2D1RenderTarget* rt) {
        for (Row r : rows) {
            float y = rowTop(r);
            rt->PushAxisAlignedClip(D2D1::RectF(0, y, W, y + rowHeight(r)), D2D1_ANTIALIAS_MODE_ALIASED);
            switch (r) {
                case Row::Tabs: drawTabStrip(rt, y); break;
                case Row::Address: drawAddressBar(rt, y); break;
                case Row::Menu: drawMenuBar(rt, y); break;
                case Row::Bookmarks: drawBookmarksBar(rt, y); break;
            }
            rt->PopAxisAlignedClip();
        }
        if (rows.back() != Row::Tabs) fill(rt, {0, chromeH() - 1, W, chromeH()}, 0xdadce0);  // the active tab opens onto the page
    }
    static constexpr const wchar_t* kMenuTitles[] = {L"File", L"Edit", L"View", L"Bookmarks", L"Tools", L"Help"};
    void drawMenuBar(ID2D1RenderTarget* rt, float y) {
        fill(rt, {0, y, W, y + kMenuH}, 0xffffff);
        fill(rt, {0, y + kMenuH - 1, W, y + kMenuH}, 0xe8eaed);
        menuTitles.clear();
        float x = 6;
        for (int i = 0; i < (int)std::size(kMenuTitles); ++i) {
            std::wstring_view s = kMenuTitles[i];
            ComPtr<IDWriteTextLayout> L;
            ts.factory()->CreateTextLayout(s.data(), (UINT32)s.size(), fUi.Get(), 1000.f, kMenuH, &L);
            DWRITE_TEXT_METRICS m{};
            if (L) L->GetMetrics(&m);
            RectF r{x, y + 3, x + m.widthIncludingTrailingWhitespace + 20, y + kMenuH - 4};
            if (i == menuOpen) rfill(rt, r, 4, 0xe8eaed);
            text(rt, s, fUi.Get(), {r.l + 10, r.t, r.r, r.b}, 0x3c4043);
            menuTitles.push_back({r, i});
            x = r.r + 2;
        }
    }
    void drawTabStrip(ID2D1RenderTarget* rt, float y) {
        fill(rt, {0, y, W, y + kTabH}, 0xdee1e6);
        for (int i = 0; i < (int)tabs.size(); ++i) {
            RectF r = tabRect(i);
            bool act = i == active;
            if (act) {
                rfill(rt, {r.l, r.t, r.r, r.b + 8}, 8, 0xffffff);
            } else if (i + 1 != active) {
                fill(rt, {r.r - 1, r.t + 9, r.r, r.b - 7}, 0x9aa0a6);
            }
            Tab& t = *tabs[i];
            float tl = r.l + 12;
            if (t.loading) {
                brush->SetColor(hexc(0x1a73e8));
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.l + 16, (r.t + r.b) / 2), 4, 4), brush.Get());
                tl += 14;
            }
            std::wstring title = t.loading && !t.page ? L"Loading…" : t.title;
            text(rt, title, fUi.Get(), {tl, r.t, r.r - 30, r.b}, act ? 0x202124 : 0x45494d);
            text(rt, L"", fIconS.Get(), tabClose(i), 0x5f6368);
        }
        text(rt, L"", fIcon.Get(), newTabRect(), 0x3c4043);
    }
    void drawAddressBar(ID2D1RenderTarget* rt, float y) {
        fill(rt, {0, y, W, y + kToolH}, 0xffffff);
        Tab* t = cur();
        bool canBack = t && t->hi > 0, canFwd = t && t->hi + 1 < (int)t->hist.size();
        text(rt, L"", fIcon.Get(), btn(0), canBack ? 0x3c4043 : 0xbdc1c6);
        text(rt, L"", fIcon.Get(), btn(1), canFwd ? 0x3c4043 : 0xbdc1c6);
        text(rt, t && t->loading ? L"" : L"", fIcon.Get(), btn(2), 0x3c4043);

        RectF a = addrRect();
        if (addrFocus) {
            rfill(rt, a, 16, 0x1a73e8);
            rfill(rt, {a.l + 2, a.t + 2, a.r - 2, a.b - 2}, 14, 0xffffff);
        } else {
            rfill(rt, a, 16, 0xf1f3f4);
        }
        std::wstring shown = addrFocus ? addrText : (t ? t->addr : L"");
        float tx = a.l + 16;
        if (!addrFocus && istarts(narrow(shown), "https://")) {
            text(rt, L"", fIconS.Get(), {a.l + 8, a.t, a.l + 26, a.b}, 0x5f6368);
            tx += 12;
        }
        if (shown.empty() && !addrFocus) {
            text(rt, L"Search or type a URL", fUi.Get(), {tx, a.t, a.r - 12, a.b}, 0x80868b);
        } else {
            ComPtr<IDWriteTextLayout> L;
            ts.factory()->CreateTextLayout(shown.c_str(), (UINT32)shown.size(), fUi.Get(), 100000.f, a.h(), &L);
            if (L) {
                float caretX = 0, anchorX = 0, scrollX = 0, cy;
                if (addrFocus) {
                    DWRITE_HIT_TEST_METRICS m;
                    L->HitTestTextPosition((UINT32)caret, FALSE, &caretX, &cy, &m);
                    L->HitTestTextPosition((UINT32)addrAnchor, FALSE, &anchorX, &cy, &m);
                    scrollX = addrScroll(caretX);
                }
                rt->PushAxisAlignedClip(D2D1::RectF(tx - 2, a.t, a.r - 12, a.b), D2D1_ANTIALIAS_MODE_ALIASED);
                if (addrFocus && addrAnchor != caret)
                    fill(rt, {tx - scrollX + std::min(caretX, anchorX), a.t + 8, tx - scrollX + std::max(caretX, anchorX), a.b - 8}, 0xc7dbfb);
                brush->SetColor(hexc(addrFocus ? 0x202124 : 0x3c4043));
                rt->DrawTextLayout(D2D1::Point2F(tx - scrollX, a.t), L.Get(), brush.Get());
                if (addrFocus && addrAnchor == caret) fill(rt, {tx - scrollX + caretX, a.t + 8, tx - scrollX + caretX + 1.2f, a.b - 8}, 0x202124);
                rt->PopAxisAlignedClip();
            }
        }
        bool marked = t && t->page && bm.find(t->page->url) >= 0;
        text(rt, marked ? L"" : L"", fIcon.Get(), rbtn(2), marked ? 0x1a73e8 : 0x3c4043);
        text(rt, L"", fIcon.Get(), rbtn(1), 0x3c4043);
        if (devOpen) rfill(rt, rbtn(0), 6, 0xe8f0fe);
        text(rt, L"", fIcon.Get(), rbtn(0), devOpen ? 0x1a73e8 : 0x3c4043);
    }
    void drawBookmarksBar(ID2D1RenderTarget* rt, float by) {
        fill(rt, {0, by, W, by + kBmH}, 0xffffff);
        fill(rt, {0, by + kBmH - 1, W, by + kBmH}, 0xe8eaed);
        chips.clear();
        float x = 10;
        if (bm.items.empty()) {
            text(rt, L"Bookmarks appear here. Press Ctrl+D or click the star to add one.", fSmall.Get(), {x, by, W - 10, by + kBmH - 1}, 0x80868b);
        }
        for (size_t i = 0; i < bm.items.size(); ++i) {
            std::wstring s = widen(bm.items[i].title);
            ComPtr<IDWriteTextLayout> L;
            ts.factory()->CreateTextLayout(s.c_str(), (UINT32)s.size(), fSmall.Get(), 1000.f, 20.f, &L);
            DWRITE_TEXT_METRICS m{};
            if (L) L->GetMetrics(&m);
            float w = std::min(170.f, m.widthIncludingTrailingWhitespace + 22);
            if (x + w > W - 10) break;
            RectF r{x, by + 3, x + w, by + kBmH - 4};
            chips.push_back({r, (int)i});
            text(rt, L"", fIconS.Get(), {r.l + 2, r.t, r.l + 16, r.b}, 0x5f6368);
            text(rt, s, fSmall.Get(), {r.l + 17, r.t, r.r - 4, r.b}, 0x3c4043);
            x += w + 4;
        }
    }

    // ------------------------------------------------------------------ devtools console
    static constexpr float kConInputH = 28, kMonoAdvance = 6.6f;

    void conAdd(int kind, const std::wstring& text) {
        conLines.push_back({kind, text.size() > 20000 ? text.substr(0, 20000) + L"..." : text});
        if (conLines.size() > 1000) conLines.erase(conLines.begin(), conLines.begin() + 200);
        devScroll = 0;
        invalidate();
    }
    void conRun() {
        std::wstring src = conInput;
        if (src.find_first_not_of(L" \t\r\n") == std::wstring::npos) return;
        if (conHist.empty() || conHist.back() != src) conHist.push_back(src);
        conHistPos = -1;
        conInput.clear();
        conCaret = 0;
        conAdd(4, src);
        if (Tab* t = cur(); t && t->page && t->page->script) {
            std::wstring out;
            bool ok = t->page->script->eval(src, out);
            conAdd(ok ? 5 : 3, out);
            afterScript(*t);
            return;
        }
        if (!conVm) {
            conVm = std::make_unique<js::Vm>();
            conVm->onConsole = [this](int level, const std::u16string& s) { conAdd(level, std::wstring(s.begin(), s.end())); };
        }
        conVm->terminated = false;
        conVm->deadlineTick = GetTickCount64() + 5000;  // a runaway loop must not freeze the window
        std::u16string result, error;
        bool ok = conVm->run(std::u16string(src.begin(), src.end()), "console", &result, &error);
        conVm->deadlineTick = 0;
        const std::u16string& shown = ok ? result : error;
        conAdd(ok ? 5 : 3, std::wstring(shown.begin(), shown.end()));
    }
    void conChar(wchar_t ch) {
        switch (ch) {
            case 13: conRun(); break;
            case 8:
                if (conCaret > 0) conInput.erase(--conCaret, 1);
                break;
            case 3: setClipboard(conInput); break;
            case 22: {
                std::wstring clip = clipboard();
                conInput.insert(conCaret, clip);
                conCaret += clip.size();
                break;
            }
            case 12:  // Ctrl+L clears the log
                conLines.clear();
                break;
            case 27: conFocus = false; break;
            default:
                if (ch >= 32) conInput.insert(conCaret++, 1, ch);
        }
        invalidate();
    }
    bool conKey(WPARAM vk) {
        switch (vk) {
            case VK_LEFT:
                if (conCaret > 0) --conCaret;
                break;
            case VK_RIGHT:
                if (conCaret < conInput.size()) ++conCaret;
                break;
            case VK_HOME: conCaret = 0; break;
            case VK_END: conCaret = conInput.size(); break;
            case VK_DELETE:
                if (conCaret < conInput.size()) conInput.erase(conCaret, 1);
                break;
            case VK_UP:
            case VK_DOWN: {
                if (conHist.empty()) break;
                int n = (int)conHist.size();
                if (vk == VK_UP) conHistPos = conHistPos < 0 ? n - 1 : std::max(0, conHistPos - 1);
                else conHistPos = conHistPos < 0 || conHistPos + 1 >= n ? -1 : conHistPos + 1;
                conInput = conHistPos < 0 ? L"" : conHist[conHistPos];
                conCaret = conInput.size();
                break;
            }
            default: return false;
        }
        invalidate();
        return true;
    }
    void drawConsole(ID2D1RenderTarget* rt, RectF body) {
        RectF in{body.l, body.b - kConInputH, body.r, body.b};
        int cols = std::max(20, (int)((body.w() - 34) / kMonoAdvance));
        rt->PushAxisAlignedClip(D2D1::RectF(body.l, body.t, body.r, in.t), D2D1_ANTIALIAS_MODE_ALIASED);
        float y = in.t - 4 + devScroll;
        if (conLines.empty())
            text(rt, L"Type JavaScript below and press Enter. Pages are not connected to it yet.", fUi.Get(), {body.l + 12, body.t + 8, body.r - 8, body.t + 30}, 0x6e7781);
        for (size_t li = conLines.size(); li-- > 0 && y > body.t;) {
            const ConLine& L = conLines[li];
            // break the entry into rows: at line ends, and wherever a row would be wider than the panel
            std::vector<std::wstring_view> rows;
            std::wstring_view rest = L.text;
            for (;;) {
                size_t nl = rest.find(L'\n');
                std::wstring_view line = rest.substr(0, nl);
                if (line.empty()) rows.push_back(line);
                for (size_t at = 0; at < line.size(); at += cols) rows.push_back(line.substr(at, cols));
                if (nl == std::wstring_view::npos || rows.size() > 400) break;
                rest = rest.substr(nl + 1);
            }
            float h = rows.size() * kLine + 4, top = y - h;
            uint32_t ink = L.kind == 2 ? 0x7a4b00 : L.kind == 3 ? 0xc5221f : L.kind == 4 ? 0x1a56c4 : L.kind == 5 ? 0x5f6368 : 0x1f2328;
            if (L.kind == 2) fill(rt, {body.l, top, body.r, y}, 0xfff8e1);
            if (L.kind == 3) fill(rt, {body.l, top, body.r, y}, 0xfdecea);
            fill(rt, {body.l, y - 1, body.r, y}, 0xf0f0f0);
            if (L.kind >= 4) text(rt, L.kind == 4 ? L">" : L"<", fMono.Get(), {body.l + 8, top + 2, body.l + 22, top + 2 + kLine}, L.kind == 4 ? 0x1a56c4 : 0x9aa0a6);
            for (size_t r = 0; r < rows.size(); ++r) {
                float ry = top + 2 + r * kLine;
                if (ry + kLine > body.t && ry < in.t) text(rt, rows[r], fMono.Get(), {body.l + 24, ry, body.r - 4, ry + kLine}, ink);
            }
            y = top;
        }
        rt->PopAxisAlignedClip();
        fill(rt, in, 0xffffff);
        fill(rt, {in.l, in.t, in.r, in.t + 1}, conFocus ? 0x1a73e8 : 0xd0d0d0);
        text(rt, L">", fMono.Get(), {in.l + 8, in.t, in.l + 22, in.b}, 0x1a73e8);
        // one visible row of input; long input scrolls so the caret stays in view
        size_t start = conCaret > (size_t)cols - 2 ? conCaret - (cols - 2) : 0;
        std::wstring shown = conInput.substr(start, cols);
        for (auto& c : shown)
            if (c == L'\n' || c == L'\r' || c == L'\t') c = L' ';
        if (shown.empty() && !conFocus) text(rt, L"click here, type an expression, press Enter", fMono.Get(), {in.l + 24, in.t, in.r - 4, in.b}, 0x9aa0a6);
        text(rt, shown, fMono.Get(), {in.l + 24, in.t, in.r - 4, in.b}, 0x1f2328);
        if (conFocus) {
            float cx = in.l + 24 + (conCaret - start) * kMonoAdvance;
            fill(rt, {cx, in.t + 6, cx + 1.2f, in.b - 6}, 0x202124);
        }
    }

    void drawDev(ID2D1RenderTarget* rt) {
        RectF p = devRect();
        fill(rt, p, 0xffffff);
        fill(rt, {p.l, p.t, p.l + 1, p.b}, 0xcbcdd1);
        const wchar_t* names[] = {L"Elements", L"Network", L"Performance", L"Console"};
        fill(rt, {p.l + 1, p.t, p.r, p.t + 30}, 0xf3f3f3);
        fill(rt, {p.l + 1, p.t + 29, p.r, p.t + 30}, 0xd0d0d0);
        for (int i = 0; i < 4; ++i) {
            RectF r{p.l + 8 + i * 96.f, p.t, p.l + 8 + i * 96.f + 92, p.t + 30};
            text(rt, names[i], fUiC.Get(), r, devTab == i ? 0x1a73e8 : 0x45494d);
            if (devTab == i) fill(rt, {r.l + 6, r.b - 3, r.r - 6, r.b - 1}, 0x1a73e8);
        }
        RectF body{p.l + 1, p.t + 30, p.r, p.b};
        if (devTab == 3) {
            drawConsole(rt, body);
            return;
        }
        Tab* t = cur();
        Page* pg = t ? t->page.get() : nullptr;
        if (!pg) {
            text(rt, L"No page loaded.", fUi.Get(), {body.l + 12, body.t + 8, body.r, body.t + 30}, 0x6e7781);
            return;
        }
        if (devTab == 0) {
            float treeB = body.t + body.h() * 0.58f;
            rt->PushAxisAlignedClip(D2D1::RectF(body.l, body.t, body.r, treeB), D2D1_ANTIALIAS_MODE_ALIASED);
            size_t first = (size_t)std::max(0.f, devScroll / kLine);
            for (size_t i = first; i < pg->devLines.size(); ++i) {
                float y = body.t + 4 + i * kLine - devScroll;
                if (y > treeB) break;
                auto& L = pg->devLines[i];
                RectF row{body.l, y, body.r, y + kLine};
                if (L.node && L.node == devSel && L.kind == 0) fill(rt, row, 0xcfe3fc);
                else if (L.node && L.node == devHover && L.kind == 0) fill(rt, row, 0xeef3fb);
                uint32_t col = L.kind == 0 ? 0x881280 : L.kind == 1 ? 0x1f2328 : 0x236e25;
                text(rt, L.text, fMono.Get(), {body.l + 8 + L.depth * 14.f, y, body.r - 4, y + kLine}, col);
            }
            rt->PopAxisAlignedClip();
            fill(rt, {body.l, treeB, body.r, treeB + 1}, 0xd0d0d0);
            fill(rt, {body.l, treeB + 1, body.r, treeB + 26}, 0xf3f3f3);
            Node* n = devSel ? devSel : devHover;
            std::wstring hdr = L"Computed";
            if (n) hdr += L"  —  <" + widen(n->name) + (n->id.empty() ? L"" : L"#" + widen(n->id)) + L">";
            text(rt, hdr, fBold.Get(), {body.l + 10, treeB + 1, body.r, treeB + 26}, 0x3c4043);
            if (!n || !n->style) {
                text(rt, n ? L"(not rendered)" : L"Hover or click an element above.", fUi.Get(), {body.l + 10, treeB + 30, body.r, treeB + 50}, 0x6e7781);
                return;
            }
            const Style& s = *n->style;
            char buf[256];
            std::vector<std::pair<std::string, std::string>> rows;
            auto len = [&](const Len& l) -> std::string {
                if (l.u == Len::Auto) return "auto";
                if (l.u == Len::None) return "none";
                snprintf(buf, sizeof buf, l.u == Len::Pct ? "%.4g%%" : "%.4gpx", l.v);
                return buf;
            };
            auto four = [&](const Len* v) { return len(v[0]) + " " + len(v[1]) + " " + len(v[2]) + " " + len(v[3]); };
            if (n->hasBox) {
                snprintf(buf, sizeof buf, "%.1f \xC3\x97 %.1f at (%.1f, %.1f)", n->bw, n->bh, n->bx, n->by);
                rows.push_back({"box", buf});
            }
            rows.push_back({"display", display_name(s.display)});
            static const char* posn[] = {"static", "relative", "absolute", "fixed", "sticky"};
            rows.push_back({"position", posn[std::min<int>(s.position, 4)]});
            rows.push_back({"color", color_str(s.color)});
            rows.push_back({"background-color", color_str(s.bg)});
            snprintf(buf, sizeof buf, "%.4gpx %s, weight %d%s", s.fontSize, narrow(s.family).c_str(), s.weight, s.italic ? ", italic" : "");
            rows.push_back({"font", buf});
            snprintf(buf, sizeof buf, "%.4gpx", s.lh());
            rows.push_back({"line-height", buf});
            rows.push_back({"margin", four(s.margin)});
            rows.push_back({"padding", four(s.padding)});
            snprintf(buf, sizeof buf, "%.3g %.3g %.3g %.3g  %s  radius %.3g", s.border[0], s.border[1], s.border[2], s.border[3],
                     color_str(s.borderColor[0]).c_str(), s.radius);
            rows.push_back({"border", buf});
            rows.push_back({"width / height", len(s.width) + " / " + len(s.height)});
            rows.push_back({"max-width", len(s.maxWidth)});
            if (s.display == Display::Flex || s.display == Display::InlineFlex) {
                static const char* dirn[] = {"row", "row-reverse", "column", "column-reverse"};
                static const char* jn[] = {"flex-start", "center", "flex-end", "space-between", "space-around", "space-evenly"};
                static const char* an[] = {"stretch", "flex-start", "center", "flex-end"};
                snprintf(buf, sizeof buf, "%s %s, justify %s, align %s, gap %.3g", dirn[s.flexDir & 3], s.flexWrap ? "wrap" : "nowrap",
                         jn[std::min<int>(s.justify, 5)], an[std::min<int>(s.alignItems, 3)], s.gapCol);
                rows.push_back({"flex container", buf});
            }
            snprintf(buf, sizeof buf, "%.3g %.3g %s", s.flexGrow, s.flexShrink, len(s.flexBasis).c_str());
            rows.push_back({"flex", buf});
            static const char* ta[] = {"start", "right", "center", "left", "justify", "end"};
            rows.push_back({"text-align", ta[std::min<int>(s.textAlign, 5)]});
            if (s.vars) rows.push_back({"custom properties", std::to_string(s.vars->size())});
            float y = treeB + 30;
            for (auto& [k, v] : rows) {
                if (y > body.b - 18) break;
                text(rt, widen(k), fMono.Get(), {body.l + 10, y, body.l + 150, y + kLine}, 0xc80000);
                text(rt, widen(v), fMono.Get(), {body.l + 154, y, body.r - 6, y + kLine}, 0x1f2328);
                y += kLine;
            }
        } else if (devTab == 1) {
            float y = body.t + 6;
            text(rt, L"Status", fBold.Get(), {body.l + 8, y, body.l + 60, y + kLine}, 0x45494d);
            text(rt, L"Size", fBold.Get(), {body.l + 60, y, body.l + 120, y + kLine}, 0x45494d);
            text(rt, L"Time", fBold.Get(), {body.l + 120, y, body.l + 176, y + kLine}, 0x45494d);
            text(rt, L"URL", fBold.Get(), {body.l + 180, y, body.r, y + kLine}, 0x45494d);
            y += kLine + 4;
            rt->PushAxisAlignedClip(D2D1::RectF(body.l, y, body.r, body.b), D2D1_ANTIALIAS_MODE_ALIASED);
            float y0 = y - devScroll;
            char buf[64];
            for (auto& e : pg->net) {
                if (y0 > body.b) break;
                if (y0 + kLine >= y) {
                    bool bad = !e.error.empty() || e.status >= 400;
                    std::string st = e.error.empty() ? std::to_string(e.status) : "ERR";
                    text(rt, widen(st), fMono.Get(), {body.l + 8, y0, body.l + 60, y0 + kLine}, bad ? 0xc5221f : 0x1a7f37);
                    snprintf(buf, sizeof buf, e.bytes >= 10240 ? "%.0f KB" : "%.1f KB", e.bytes / 1024.0);
                    text(rt, widen(buf), fMono.Get(), {body.l + 60, y0, body.l + 120, y0 + kLine}, 0x3c4043);
                    snprintf(buf, sizeof buf, "%.0f ms", e.ms);
                    text(rt, widen(buf), fMono.Get(), {body.l + 120, y0, body.l + 176, y0 + kLine}, 0x3c4043);
                    std::string u = e.url.size() > 300 ? e.url.substr(0, 300) : e.url;
                    if (!e.error.empty()) u += "  (" + e.error + ")";
                    text(rt, widen(u), fMono.Get(), {body.l + 180, y0, body.r - 4, y0 + kLine}, 0x1f2328);
                }
                y0 += kLine;
            }
            rt->PopAxisAlignedClip();
        } else {
            PROCESS_MEMORY_COUNTERS pmc{};
            pmc.cb = sizeof pmc;
            GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc);
            size_t bytes = 0;
            for (auto& e : pg->net) bytes += e.bytes;
            char buf[256];
            std::vector<std::string> L;
            snprintf(buf, sizeof buf, "Fetch document      %8.1f ms", pg->tFetch); L.push_back(buf);
            snprintf(buf, sizeof buf, "Parse HTML          %8.1f ms   (%zu nodes)", pg->tParse, pg->doc->nodeCount); L.push_back(buf);
            snprintf(buf, sizeof buf, "Subresources        %8.1f ms   (%zu requests, %.0f KB)", pg->tSub, pg->net.size(), bytes / 1024.0); L.push_back(buf);
            snprintf(buf, sizeof buf, "Style (cascade)     %8.1f ms   (%zu rules)", pg->tStyle, pg->rules); L.push_back(buf);
            snprintf(buf, sizeof buf, "Layout              %8.1f ms   (%zu display items)", pg->tLayout, pg->lo.items.size()); L.push_back(buf);
            snprintf(buf, sizeof buf, "Last frame (GPU)    %8.2f ms", lastFrameMs); L.push_back(buf);
            L.push_back("");
            snprintf(buf, sizeof buf, "Document height     %8.0f px", pg->lo.height); L.push_back(buf);
            snprintf(buf, sizeof buf, "Images decoded      %8zu", pg->images.size()); L.push_back(buf);
            snprintf(buf, sizeof buf, "Form controls       %8zu", pg->lo.widgets.size()); L.push_back(buf);
            snprintf(buf, sizeof buf, "Cookies stored      %8zu", CookieJar::get().count()); L.push_back(buf);
            snprintf(buf, sizeof buf, "Word-width cache    %8zu entries", ts.cacheSize()); L.push_back(buf);
            snprintf(buf, sizeof buf, "Process memory      %8.1f MB (working set)", pmc.WorkingSetSize / 1048576.0); L.push_back(buf);
            L.push_back("");
            std::string gpuLine = headless ? "Renderer            Direct2D (offscreen WIC target)"
                                           : std::string("Renderer            Direct2D 1.1 on D3D11 ") + (gpu.warp ? "(WARP software)" : "(hardware)");
            L.push_back(gpuLine);
            if (!headless && !gpu.adapter.empty()) L.push_back("Adapter             " + narrow(gpu.adapter));
            float y = body.t + 10;
            for (auto& s : L) {
                text(rt, widen(s), fMono.Get(), {body.l + 12, y, body.r - 6, y + kLine}, 0x1f2328);
                y += kLine + 2;
            }
        }
    }

    void paint() {
        if (W < 1 || H < 1) return;
        if (Tab* t = cur()) frameSteps(*t);
        double t0 = now_ms();
        ID2D1DeviceContext* dc = gpu.begin();
        if (!dc) return;
        drawFrame(dc, gpu.gen);
        gpu.end();
        lastFrameMs = now_ms() - t0;
        if (Tab* t = cur()) renderingUpdate(*t);
    }

    // ------------------------------------------------------------------ hit testing
    // ---- input to frames: a pointer event over an iframe goes to its document, keys to the frame that has the focus
    struct FrameRoute {
        App& app;
        Tab* savedTab;
        RectF savedRect;
        FrameRoute(App& a, Tab* t, RectF r) : app(a), savedTab(a.routeTab), savedRect(a.routeRect) {
            a.routeTab = t;
            a.routeRect = r;
        }
        ~FrameRoute() {
            app.routeTab = savedTab;
            app.routeRect = savedRect;
        }
    };
    // Where frame f's content box is in the window, through the iframes it is in; false when it is not laid out
    bool frameRect(Tab& f, RectF& out) {
        if (!f.parent) {
            Tab* front = (active >= 0 && active < (int)tabs.size()) ? tabs[active].get() : nullptr;
            if (&f != front) return false;
            out = {0, chromeH(), W - (devOpen ? kDevW : 0), H};
            return true;
        }
        RectF pr;
        if (!f.parent->page || !frameRect(*f.parent, pr)) return false;
        for (auto& it : f.parent->page->lo.items)
            if (it.k == DItem::K::Frame && it.node == f.frameElement) {
                out = {pr.l + it.x, pr.t + it.y - f.parent->scroll, pr.l + it.x + it.w, pr.t + it.y - f.parent->scroll + it.h};
                return true;
            }
        return false;
    }
    // The innermost frame whose iframe is under a window point, if any
    Tab* frameAt(float x, float y, RectF& rect) {
        Tab* t = cur();
        RectF r = contentRect();
        Tab* found = nullptr;
        while (t && t->page && t->page->doc && r.hit(x, y)) {
            Node* n = nodeAt(*t->page, x - r.l, y - r.t + t->scroll);
            auto f = n ? t->frames.find(n) : t->frames.end();
            if (f == t->frames.end() || !f->second->page) break;
            RectF fr;
            if (!frameRect(*f->second, fr) || !fr.hit(x, y)) break;
            found = f->second.get();
            t = found;
            r = fr;
        }
        rect = r;
        return found;
    }
    Tab* tabOfNode(const Node* n) {
        while (n && n->parent) n = n->parent;
        Tab* found = nullptr;
        for (auto& t : tabs)
            eachTab(*t, [&](Tab& x) {
                if (x.page && x.page->doc && x.page->doc->root.get() == n) found = &x;
            });
        return found;
    }

    bool toDoc(float x, float y, float& dx, float& dy) {
        Tab* t = cur();
        RectF cr = contentRect();
        if (!t || !t->page || !cr.hit(x, y) || x > cr.r - kSbW) return false;
        dx = x - cr.l;
        dy = y - cr.t + t->scroll;
        return true;
    }

    Node* linkAt(float x, float y) {
        float dx, dy;
        if (!toDoc(x, y, dx, dy)) return nullptr;
        auto& links = cur()->page->lo.links;
        for (size_t i = links.size(); i-- > 0;) {
            auto& l = links[i];
            if (dx >= l.x && dx < l.x + l.w && dy >= l.y && dy < l.y + l.h && visibleAt(*cur()->page, l.a, dx, dy)) return l.a;
        }
        return nullptr;
    }

    std::string hrefOf(Node* a) {
        Tab* t = cur();
        if (!a || !t || !t->page) return {};
        auto h = a->attr("href");
        if (!h) return {};
        return resolve_url(t->page->doc->baseUrl, *h);
    }

    int devLineAt(float y) {
        RectF p = devRect();
        Tab* t = cur();
        if (!t || !t->page) return -1;
        float top = p.t + 30 + 4, treeB = p.t + 30 + (p.h() - 30) * 0.58f;
        if (y < top || y > treeB) return -1;
        int i = (int)((y - top + devScroll) / kLine);
        return i < (int)t->page->devLines.size() ? i : -1;
    }

    // How far the address bar's text is scrolled to keep the caret in view, given where the caret is in it
    float addrScroll(float caretX) {
        RectF a = addrRect();
        float avail = a.r - 32 - a.l;
        return caretX > avail ? caretX - avail : 0;
    }
    // The place in the address bar's text nearest window x
    size_t addrHit(float x) {
        RectF a = addrRect();
        float tx = a.l + 16;
        ComPtr<IDWriteTextLayout> L;
        ts.factory()->CreateTextLayout(addrText.c_str(), (UINT32)addrText.size(), fUi.Get(), 100000.f, a.h(), &L);
        if (!L) return addrText.size();
        float caretX, cy;
        DWRITE_HIT_TEST_METRICS m;
        L->HitTestTextPosition((UINT32)caret, FALSE, &caretX, &cy, &m);
        BOOL trailing, inside;
        L->HitTestPoint(x - tx + addrScroll(caretX), a.h() / 2, &trailing, &inside, &m);
        return std::min(addrText.size(), (size_t)m.textPosition + (trailing ? 1 : 0));
    }
    // A character's class for moving by words: 0 white space, 1 a word's (letters, digits, marks and _), 2 any other
    static int charClass(wchar_t c) {
        if (iswspace(c)) return 0;
        return iswalnum(c) || c == L'_' || (c >= 0xD800 && c <= 0xDFFF) || (c >= 0x300 && c <= 0x36F) ? 1 : 2;
    }
    // A word step in a text field (Ctrl+Left and Ctrl+Right, as other engines do it on Windows): forward over a run of
    // one class and the white space after it (not past a line's end), or over white space only; back over the white
    // space before (to a line's end) and then a run of one class
    static size_t wordStep(const std::wstring& v, size_t at, bool forward) {
        if (forward) {
            if (at >= v.size()) return at;
            int k = charClass(v[at]);
            while (at < v.size() && charClass(v[at]) == k) ++at;
            while (k && at < v.size() && v[at] != L'\n' && charClass(v[at]) == 0) ++at;
            return at;
        }
        while (at > 0 && v[at - 1] != L'\n' && charClass(v[at - 1]) == 0) --at;
        if (at == 0 || v[at - 1] == L'\n') return at - (at > 0);
        int k = charClass(v[at - 1]);
        while (at > 0 && charClass(v[at - 1]) == k) --at;
        return at;
    }
    size_t addrLo() const { return std::min(addrAnchor, caret); }
    size_t addrHi() const { return std::max(addrAnchor, caret); }
    bool addrDeleteSelection() {
        if (addrAnchor == caret) return false;
        size_t lo = addrLo();
        addrText.erase(lo, addrHi() - lo);
        caret = addrAnchor = lo;
        return true;
    }
    // A press in the address bar (the first of a double or triple one counted by addrPresses)
    void addrPress(float x, bool wasFocus, bool shift) {
        double now = now_ms();
        addrPresses = wasFocus && now - addrPressAt < GetDoubleClickTime() && std::fabs(x - addrPressX) < 4 ? addrPresses + 1 : 1;
        addrPressAt = now;
        addrPressX = x;
        if (!wasFocus) {
            focusAddr();
            caret = 0;  // (hit-tested as it was shown: from its start)
        }
        size_t at = addrHit(x);
        if (addrPresses >= 3) {
            addrAnchor = 0;
            caret = addrText.size();
        } else if (addrPresses == 2) {  // the word there (letters and digits), or the character there when it is not in one
            auto isWord = [](wchar_t c) { return iswalnum(c) != 0; };
            size_t lo = at, hi = at;
            while (lo > 0 && isWord(addrText[lo - 1])) --lo;
            while (hi < addrText.size() && isWord(addrText[hi])) ++hi;
            if (lo == hi && hi < addrText.size()) ++hi;
            addrAnchor = lo;
            caret = hi;
        } else {
            caret = at;
            if (!shift || !wasFocus) addrAnchor = at;
            addrDragging = true;
            addrFocusing = !wasFocus;
            if (hwnd) SetCapture(hwnd);  // (the drag goes on outside the window)
        }
    }
    // The keys that move the caret or delete in the address bar; false for the others
    bool addrKey(WPARAM vk, bool shift, bool ctrl) {
        switch (vk) {
            case VK_LEFT:
                if (!shift && addrAnchor != caret) caret = addrLo();
                else caret = ctrl ? wordStep(addrText, caret, false) : caret - (caret > 0);
                break;
            case VK_RIGHT:
                if (!shift && addrAnchor != caret) caret = addrHi();
                else caret = ctrl ? wordStep(addrText, caret, true) : caret + (caret < addrText.size());
                break;
            case VK_HOME: caret = 0; break;
            case VK_END: caret = addrText.size(); break;
            case VK_DELETE:  // (with Ctrl, to the end of the word)
                if (!addrDeleteSelection() && caret < addrText.size()) addrText.erase(caret, (ctrl ? wordStep(addrText, caret, true) : caret + 1) - caret);
                shift = false;
                break;
            default: return false;
        }
        if (!shift) addrAnchor = caret;
        invalidate();
        return true;
    }

    void openNewTab() {
        newTab("about:home");
        focusAddr();
        addrText.clear();
        caret = addrAnchor = 0;
    }
    void openFile() {
        if (!hwnd) return;
        wchar_t path[MAX_PATH] = L"";
        OPENFILENAMEW ofn{sizeof ofn};
        ofn.hwndOwner = hwnd;
        ofn.lpstrFilter = L"Web pages\0*.html;*.htm;*.svg;*.xhtml\0All files\0*.*\0";
        ofn.lpstrFile = path;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (!GetOpenFileNameW(&ofn)) return;
        std::wstring url = L"file:///" + std::wstring(path);
        std::replace(url.begin(), url.end(), L'\\', L'/');
        if (Tab* t = cur()) navigate(*t, narrow(url));
    }
    // The menu bar's menus (Windows popup menus) and what their items do
    enum Command : UINT {
        CmdNewTab = 1, CmdOpenFile, CmdCloseTab, CmdExit, CmdCut, CmdCopy, CmdPaste, CmdSelectAll, CmdReload, CmdShowMenu,
        CmdShowBookmarks, CmdLayoutDefault, CmdLayoutClassic, CmdSettings, CmdDevtools, CmdBookmarkPage, CmdManageBookmarks,
        CmdPasswords, CmdAbout, CmdBookmark0 = 1000
    };
    static int menuForKey(WPARAM vk) {  // Alt and the first letter of a title
        for (int i = 0; i < (int)std::size(kMenuTitles); ++i)
            if ((WPARAM)kMenuTitles[i][0] == vk) return i;
        return -1;
    }
    void openMenu(int which) {
        auto title = std::find_if(menuTitles.begin(), menuTitles.end(), [&](auto& m) { return m.second == which; });
        if (!hwnd || title == menuTitles.end()) return;
        HMENU m = CreatePopupMenu();
        auto item = [&](UINT id, const wchar_t* label, bool checked = false) { AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0), id, label); };
        auto line = [&] { AppendMenuW(m, MF_SEPARATOR, 0, nullptr); };
        switch (which) {
            case 0:
                item(CmdNewTab, L"New tab\tCtrl+T");
                item(CmdOpenFile, L"Open file...\tCtrl+O");
                line();
                item(CmdCloseTab, L"Close tab\tCtrl+W");
                line();
                item(CmdExit, L"Exit");
                break;
            case 1:
                item(CmdCut, L"Cut\tCtrl+X");
                item(CmdCopy, L"Copy\tCtrl+C");
                item(CmdPaste, L"Paste\tCtrl+V");
                line();
                item(CmdSelectAll, L"Select all\tCtrl+A");
                break;
            case 2:
                item(CmdReload, L"Reload\tF5");
                line();
                item(CmdShowMenu, L"Menu bar", shows(Row::Menu));
                item(CmdShowBookmarks, L"Bookmarks bar", shows(Row::Bookmarks));
                item(CmdLayoutDefault, L"Layout: tabs on top", rowsText() == kDefaultRows);
                item(CmdLayoutClassic, L"Layout: classic (address bar on top, tabs last)", rowsText() == kClassicRows);
                item(CmdSettings, L"Arrange the rows...");
                line();
                item(CmdDevtools, L"Developer tools\tF12", devOpen);
                break;
            case 3: {
                Tab* t = cur();
                item(CmdBookmarkPage, L"Bookmark this page\tCtrl+D", t && t->page && bm.find(t->page->url) >= 0);
                item(CmdManageBookmarks, L"Manage bookmarks");
                if (!bm.items.empty()) line();
                for (size_t i = 0; i < bm.items.size() && i < 30; ++i) {
                    std::wstring label = widen(bm.items[i].title.empty() ? bm.items[i].url : bm.items[i].title);
                    if (label.size() > 60) label = label.substr(0, 57) + L"...";
                    std::replace(label.begin(), label.end(), L'&', L'+');  // & would mark a shortcut letter
                    item(CmdBookmark0 + (UINT)i, label.c_str());
                }
                break;
            }
            case 4:
                item(CmdPasswords, L"Saved passwords");
                item(CmdDevtools, L"Developer tools\tF12", devOpen);
                line();
                item(CmdSettings, L"Settings");
                break;
            default: item(CmdAbout, L"About Tiny Browser"); break;
        }
        POINT pt{(LONG)(title->first.l * scale), (LONG)(title->first.b * scale)};
        ClientToScreen(hwnd, &pt);
        menuOpen = which;
        invalidate();
        UINT cmd = (UINT)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(m);
        menuOpen = -1;
        if (cmd) runCommand(cmd);
        invalidate();
    }
    void runCommand(UINT cmd) {
        Tab* t = cur();
        switch (cmd) {
            case CmdNewTab: openNewTab(); break;
            case CmdOpenFile: openFile(); break;
            case CmdCloseTab: closeTab(active); break;
            case CmdExit: PostMessageW(hwnd, WM_CLOSE, 0, 0); break;
            case CmdCut: onChar(24); break;  // as Ctrl+X, Ctrl+C, Ctrl+V and Ctrl+A do where the focus is
            case CmdCopy: onChar(3); break;
            case CmdPaste: onChar(22); break;
            case CmdSelectAll: onChar(1); break;
            case CmdReload: reload(); break;
            case CmdShowMenu: toggleRow(Row::Menu); break;
            case CmdShowBookmarks: toggleRow(Row::Bookmarks); break;
            case CmdLayoutDefault:
            case CmdLayoutClassic:
                setRows(cmd == CmdLayoutClassic ? kClassicRows : kDefaultRows);
                rowsChanged();
                break;
            case CmdSettings:
                if (t) navigate(*t, "about:settings");
                break;
            case CmdDevtools: devOpen = !devOpen; break;
            case CmdBookmarkPage: toggleBookmark(); break;
            case CmdManageBookmarks:
                if (t) navigate(*t, "about:bookmarks");
                break;
            case CmdPasswords:
                if (t) navigate(*t, "about:passwords");
                break;
            case CmdAbout:
                MessageBoxW(hwnd, L"Tiny Browser 0.3\n\nA web browser written from scratch: its own HTML, CSS, layout, JavaScript and rendering.",
                            L"About Tiny Browser", MB_OK | MB_ICONINFORMATION);
                break;
            default:
                if (cmd >= CmdBookmark0 && cmd - CmdBookmark0 < bm.items.size() && t) navigate(*t, bm.items[cmd - CmdBookmark0].url);
        }
        invalidate();
    }
    void focusAddr() {
        Tab* t = cur();
        addrFocus = true;
        conFocus = false;
        focus = nullptr;
        popup = -1;
        addrText = t ? t->addr : L"";
        addrAnchor = 0;
        caret = addrText.size();
        invalidate();
    }

    void scrollBy(float dy) {
        Tab* t = cur();
        if (!t) return;
        t->scroll += dy;
        clampScroll(*t);
        if (t->parent && t->scroll != t->scrollSeen) scheduleScript(*t, 0);  // a frame's scroll event comes from its timers
        if (t->page && (t->page->lazyWaiting || t->lazyFrames)) lazyCheck(*t);
        invalidate();
    }

    void toggleBookmark() {
        Tab* t = cur();
        if (!t || !t->page || istarts(t->page->url, "about:")) return;
        bm.toggle(t->page->url, narrow(t->title));
        invalidate();
    }

    // ------------------------------------------------------------------ input
    void onMouseDown(float x, float y, bool middle, bool ctrl) {
        restartBlink();
        if (Page* p = curPage(); p && !p->targetText.empty()) {  // (the user's click: ::target-text goes)
            p->targetText.clear();
            invalidate();
        }
        RectF fr;
        if (!routeTab)
            if (Tab* f = frameAt(x, y, fr)) {
                FrameRoute route(*this, f, fr);
                onMouseDown(x, y, middle, ctrl);
                return;
            }
        bool wasFocus = addrFocus;
        focusFromKey = false;
        if (Page* p = curPage(); p && !middle) {
            float dx, dy;
            p->activeChain = (p->userActions & StyleEngine::UsesActive) && toDoc(x, y, dx, dy) ? ancestry(nodeAt(*p, dx, dy)) : std::vector<const Node*>{};
        }
        if (!addrRect().hit(x, y)) addrFocus = false;
        conFocus = false;
        if (!pageFullscreen && inRow(Row::Tabs, y)) {
            for (int i = 0; i < (int)tabs.size(); ++i) {
                if (tabClose(i).hit(x, y) || (middle && tabRect(i).hit(x, y))) {
                    closeTab(i);
                    return;
                }
                if (tabRect(i).hit(x, y)) {
                    activate(i);
                    return;
                }
            }
            if (newTabRect().hit(x, y)) openNewTab();
            invalidate();
            return;
        }
        if (!pageFullscreen && inRow(Row::Menu, y)) {
            for (auto& [r, i] : menuTitles)
                if (r.hit(x, y)) openMenu(i);
            invalidate();
            return;
        }
        if (!pageFullscreen && inRow(Row::Address, y)) {
            if (btn(0).hit(x, y)) goBack();
            else if (btn(1).hit(x, y)) goFwd();
            else if (btn(2).hit(x, y)) {
                Tab* t = cur();
                if (t && t->loading) {
                    t->gen++;
                    t->loading = false;
                } else
                    reload();
            } else if (addrRect().hit(x, y)) {
                addrPress(x, wasFocus, hwnd && GetKeyState(VK_SHIFT) < 0);
            } else if (rbtn(2).hit(x, y)) toggleBookmark();
            else if (rbtn(1).hit(x, y)) {
                if (Tab* t = cur()) navigate(*t, "about:bookmarks");
            } else if (rbtn(0).hit(x, y)) {
                devOpen = !devOpen;
            }
            invalidate();
            return;
        }
        if (y < chromeH()) {
            for (auto& [r, i] : chips)
                if (r.hit(x, y) && i < (int)bm.items.size()) {
                    if (middle || ctrl) newTab(bm.items[i].url, false);
                    else if (Tab* t = cur()) navigate(*t, bm.items[i].url);
                    break;
                }
            invalidate();
            return;
        }
        if (devOpen && devRect().hit(x, y)) {
            RectF p = devRect();
            if (y < p.t + 30) {
                int i = (int)((x - p.l - 8) / 96);
                if (i >= 0 && i < 4) {
                    devTab = i;
                    devScroll = 0;
                }
            }
            if (devTab == 3) {
                conFocus = true;
                focus = nullptr;
                popup = -1;
            } else if (y < p.t + 30) {
            } else if (devTab == 0) {
                int i = devLineAt(y);
                Tab* t = cur();
                if (i >= 0 && t) devSel = t->page->devLines[i].node;
            }
            invalidate();
            return;
        }
        if (pendSave && infoRect().hit(x, y)) {
            if (infoBtn(0).hit(x, y)) answerSave(true);
            else if (infoBtn(1).hit(x, y)) answerSave(false);
            return;
        }
        RectF cr = contentRect();
        Tab* t = cur();
        if (t && t->page && x >= cr.r - kSbW && x < cr.r) {
            float viewH = cr.h(), docH = t->page->lo.height;
            if (docH > viewH) {
                float th = std::max(30.f, viewH * viewH / docH), ms = docH - viewH;
                float ty = cr.t + (t->scroll / ms) * (viewH - th);
                if (y < ty || y > ty + th) {
                    t->scroll = (y - cr.t - th / 2) / (viewH - th) * ms;
                    clampScroll(*t);
                    ty = cr.t + (t->scroll / ms) * (viewH - th);
                }
                dragSb = true;
                dragOff = y - ty;
                if (hwnd) SetCapture(hwnd);
            }
            invalidate();
            return;
        }
        float dx, dy;
        if (!toDoc(x, y, dx, dy)) {
            invalidate();
            return;
        }
        if (!middle && t) notifyActivation(*t);
        Page& p = *t->page;
        if (popup >= 0 && popup < (int)p.lo.widgets.size()) {
            const WidgetArea& w = p.lo.widgets[popup];
            auto opts = select_options(w.node);
            RectF pr = popupRect(w, opts.size());
            int was = popup;
            popup = -1;
            if (pr.hit(dx, dy)) {
                int i = popupScroll + (int)((dy - pr.t - 1) / kRowH);
                if (i >= 0 && i < (int)opts.size()) {
                    Node* chosen = w.node;
                    set_selected_index(chosen, i);
                    set_user_validity(chosen, true);
                    fireEvent(*t, chosen, "input", true, false);
                    fireEvent(*t, chosen, "change", true, false);
                }
                invalidate();
                return;
            }
            if (widgetAt(dx, dy) == was) {
                invalidate();
                return;
            }
        }
        if (middle || !p.script) {
            if (!middle) pressAt(*t, p, dx, dy);
            clickAt(*t, p, x, y, dx, dy, middle, ctrl);
            return;
        }
        // the press (UI Events 3.5, Pointer Events 11): pointerdown, then mousedown unless pointerdown was cancelled;
        // the click comes with the release. Selecting starts unless mousedown was cancelled (its default action).
        Node* target = pointerTargetAt(p, x, y, dx, dy);
        press = Press{true, ctrl, true, target};
        press.mouseEvents = firePointer(*t, target, "pointerdown", x, y, 0, 1, ctrl);
        bool go = true;
        if (t->page.get() == &p && press.mouseEvents) go = firePointer(*t, target, "mousedown", x, y, 0, 1, ctrl);
        if (go && t->page.get() == &p) pressAt(*t, p, dx, dy);
        invalidate();
    }
    // The release of a left-button press: pointerup and mouseup, then the click and what it does, when the release is
    // on the element pressed or inside it
    void onMouseUp(float x, float y) {
        if (addrDragging) {
            addrDragging = false;
            if (hwnd) ReleaseCapture();
            if (addrFocusing && caret == addrAnchor) {  // (a press that focused the address bar and did not drag)
                addrAnchor = 0;
                caret = addrText.size();
            }
            addrFocusing = false;
            invalidate();
            return;
        }
        if (!routeTab) selTabId = 0, fieldDragging = false;
        RectF fr;
        if (!routeTab && !dragSb)
            if (Tab* f = frameAt(x, y, fr)) {
                FrameRoute route(*this, f, fr);
                onMouseUp(x, y);
                return;
            }
        if (Page* p = curPage(); p && !p->activeChain.empty()) {
            p->activeChain.clear();
            invalidate();
        }
        if (dragSb) {
            dragSb = false;
            if (hwnd) ReleaseCapture();
            invalidate();
        }
        if (!press.down) return;
        press.down = false;
        Tab* t = cur();
        float dx, dy;
        if (!t || !t->page || !t->page->doc || !toDoc(x, y, dx, dy)) return;
        Page& p = *t->page;
        Node* target = pointerTargetAt(p, x, y, dx, dy);
        firePointer(*t, target, "pointerup", x, y, 0, 0, press.ctrl);
        if (t->page.get() != &p) return;
        if (press.mouseEvents) firePointer(*t, target, "mouseup", x, y, 0, 0, press.ctrl);
        if (t->page.get() != &p) return;
        firePointer(*t, target, "#release", x, y, 0, 0, press.ctrl);  // (pointer capture let go, after the mouseup)
        if (t->page.get() != &p) return;
        bool same = false;
        for (Node* n = target; n && !same; n = flat_parent(n)) same = n == press.target;
        if (same) clickAt(*t, p, x, y, dx, dy, false, press.ctrl);
    }
    // A click at a page point: the click event, then unless it was cancelled the default action of a form control,
    // a button or a link there
    void clickAt(Tab& tab, Page& p, float x, float y, float dx, float dy, bool middle, bool ctrl) {
        Tab* t = &tab;
        int wi = middle ? -1 : widgetAt(dx, dy);
        if (p.script && !middle) {
            Node* widgetNode = wi >= 0 ? p.lo.widgets[wi].node : nullptr;
            Node* linkNode = linkAt(x, y);
            Node* target = pointerTargetAt(p, x, y, dx, dy);
            bool go = firePointer(*t, target, "click", x, y, 0, 0, ctrl);
            if (t->page.get() != &p || t->loading) return;  // the script navigated away
            if (!go) {
                invalidate();
                return;
            }
            ensureLayout(*t);
            wi = widgetAt(dx, dy);
            if ((wi >= 0 ? p.lo.widgets[wi].node : nullptr) != widgetNode || linkAt(x, y) != linkNode) {
                invalidate();  // the page under the pointer changed: no default action
                return;
            }
        }
        if (wi >= 0) {
            activateWidget(wi, dx, dy);
            return;
        }
        if (!middle) changeFocus(focusTargetAt(nodeAt(p, dx, dy)));
        Node* a = linkAt(x, y);
        for (Node* e = nodeAt(p, dx, dy); e && !middle; e = e->parent) {
            if (e == a) break;  // a link inside a button is followed instead
            if (e->type == Node::T::Element && e->name == "button") {
                pressButton(p, e);
                invalidate();
                return;
            }
            if (Node* details = details_of_summary(e)) {  // HTML 4.11.2: the summary's activation behaviour
                if (p.script) p.script->toggleDetails(details);
                else {
                    auto& attrs = details->attrs;
                    auto open = std::find_if(attrs.begin(), attrs.end(), [](auto& at) { return at.first == "open"; });
                    if (open != attrs.end()) attrs.erase(open);
                    else attrs.push_back({"open", ""});
                    p.domDirty = true;
                    p.layoutW = -1;
                }
                invalidate();
                return;
            }
        }
        if (a) {
            std::string href = hrefOf(a);
            if (!href.empty()) {
                if (middle || ctrl) newTab(href, false);  // (the user's own choice of a new tab)
                else followHyperlink(*t, a, true);
            }
        }
        invalidate();
    }

    void onMouseMove(float x, float y) {
        if (addrDragging && (GetKeyState(VK_LBUTTON) < 0 || !hwnd)) {  // a selection dragged out in the address bar
            caret = addrHit(x);
            invalidate();
            return;
        }
        addrDragging = false;
        RectF fr;
        if (selTabId && !routeTab && (GetKeyState(VK_LBUTTON) < 0 || !hwnd)) {  // extending a selection, in the window it began in
            Tab* s = findTab(selTabId);
            if (s && s->parent && frameRect(*s, fr)) {
                FrameRoute route(*this, s, fr);
                float dx, dy;
                if (s->page && toDoc(x, y, dx, dy)) dragTo(*s, dx, dy);
                return;
            }
            float dx, dy;
            if (s && s == cur() && s->page && toDoc(x, y, dx, dy)) dragTo(*s, dx, dy);
        } else if (selTabId && !routeTab)
            selTabId = 0;
        if (!routeTab && !dragSb)
            if (Tab* f = frameAt(x, y, fr)) {
                FrameRoute route(*this, f, fr);
                onMouseMove(x, y);
                return;
            }
        Tab* t = cur();
        if (dragSb && t && t->page) {
            RectF cr = contentRect();
            float viewH = cr.h(), docH = t->page->lo.height;
            float th = std::max(30.f, viewH * viewH / docH), ms = std::max(1.f, docH - viewH);
            t->scroll = (y - dragOff - cr.t) / std::max(1.f, viewH - th) * ms;
            clampScroll(*t);
            invalidate();
            return;
        }
        Node* l = linkAt(x, y);
        Node* dh = devHover;
        if (devOpen && devTab == 0 && devRect().hit(x, y)) {
            int i = devLineAt(y);
            devHover = (i >= 0 && t) ? t->page->devLines[i].node : nullptr;
        } else if (devOpen) {
            devHover = nullptr;
        }
        float dx, dy;
        hoverText = false;
        bool inControl = false;
        if (toDoc(x, y, dx, dy)) {
            int wi = widgetAt(dx, dy);
            inControl = wi >= 0;
            if (wi >= 0) {
                WidgetKind k = widget_kind(t->page->lo.widgets[wi].node);
                hoverText = k == WidgetKind::Text || k == WidgetKind::Password || k == WidgetKind::TextArea;
                l = nullptr;
            }
        }
        if (Page* p = t ? t->page.get() : nullptr; p && p->doc && (p->userActions & StyleEngine::UsesHover)) {
            auto chain = toDoc(x, y, dx, dy) ? ancestry(nodeAt(*p, dx, dy)) : std::vector<const Node*>{};
            if (chain != p->hoverChain) {
                p->hoverChain = std::move(chain);
                invalidate();
            }
        }
        if (Page* p = t ? t->page.get() : nullptr; p && p->doc && p->script && toDoc(x, y, dx, dy)) pointerMoved(*t, *p, x, y, dx, dy);
        hoverCursor = "default";
        if (Page* p = t ? t->page.get() : nullptr; p && p->doc && toDoc(x, y, dx, dy)) hoverCursor = cursorAt(*p, dx, dy, hoverText, inControl);
        if (l != hoverLink || dh != devHover) {
            hoverLink = l;
            hoverHref = hrefOf(l);
            invalidate();
        }
    }

    // UI Events 3.5.3: out and leave for the element the pointer left, over and enter for the one it is over now
    // (enter and leave once for each element of the chain that changed, from the outside in), then the move itself
    void pointerMoved(Tab& t, Page& p, float x, float y, float dx, float dy) {
        Node* now = nodeAt(p, dx, dy);
        Node* was = p.pointerOver;
        int buttons = press.down ? 1 : 0;
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (now != was) {
            auto chainOf = [](Node* n) {
                std::vector<Node*> c;
                for (; n; n = flat_parent(n))
                    if (n->type == Node::T::Element) c.push_back(n);
                return c;
            };
            std::vector<Node*> from = chainOf(was), to = chainOf(now);
            auto has = [](const std::vector<Node*>& c, Node* n) { return std::find(c.begin(), c.end(), n) != c.end(); };
            p.pointerOver = now;
            if (was) {
                firePointer(t, was, "pointerout", x, y, 0, buttons, ctrl, now);
                for (Node* n : from)
                    if (!has(to, n)) firePointer(t, n, "pointerleave", x, y, 0, buttons, ctrl, now);
                firePointer(t, was, "mouseout", x, y, 0, buttons, ctrl, now);
                for (Node* n : from)
                    if (!has(to, n)) firePointer(t, n, "mouseleave", x, y, 0, buttons, ctrl, now);
            }
            if (t.page.get() != &p) return;
            if (now) {
                firePointer(t, now, "pointerover", x, y, 0, buttons, ctrl, was);
                for (auto it = to.rbegin(); it != to.rend(); ++it)
                    if (!has(from, *it)) firePointer(t, *it, "pointerenter", x, y, 0, buttons, ctrl, was);
                firePointer(t, now, "mouseover", x, y, 0, buttons, ctrl, was);
                for (auto it = to.rbegin(); it != to.rend(); ++it)
                    if (!has(from, *it)) firePointer(t, *it, "mouseenter", x, y, 0, buttons, ctrl, was);
            }
        }
        if (t.page.get() != &p || !now) return;
        firePointer(t, now, "pointermove", x, y, 0, buttons, ctrl);
        if (t.page.get() == &p) firePointer(t, now, "mousemove", x, y, 0, buttons, ctrl);
    }

    void onWheel(float x, float y, int delta, bool across = false) {
        RectF fr;
        if (!routeTab)
            if (Tab* f = frameAt(x, y, fr)) {
                FrameRoute route(*this, f, fr);
                onWheel(x, y, delta, across);
                return;
            }
        if (across || GetKeyState(VK_SHIFT) < 0) {  // a horizontal wheel, or Shift with the wheel: across
            scrollInside(x, y, (across ? delta : -delta) / 120.f * 100.f, true);
            return;
        }
        if (devOpen && devRect().hit(x, y)) {
            devScroll = std::max(0.f, devScroll + (devTab == 3 ? 1 : -1) * delta / 120.f * kLine * 3);
            invalidate();
            return;
        }
        Page* p = curPage();
        if (p && popup >= 0 && popup < (int)p->lo.widgets.size()) {
            int n = (int)select_options(p->lo.widgets[popup].node).size();
            popupScroll = std::clamp(popupScroll - delta / 120 * 3, 0, std::max(0, n - 12));
            invalidate();
            return;
        }
        float dy = -delta / 120.f * 100.f;
        if (!scrollInside(x, y, dy)) scrollBy(dy);
    }
    // The wheel over a scroll container (CSS Overflow 3): the innermost one under the pointer that can still move
    // that way is scrolled. False when there is none, and then the page takes the scroll.
    // Across, by the box's overflow-x: auto or scroll lets the user scroll it (hidden only scripts).
    bool scrollInside(float x, float y, float dy, bool across = false) {
        Tab* t = cur();
        float docX, docY;
        if (!toDoc(x, y, docX, docY)) return false;
        ensureLayout(*t);
        for (Node* n = nodeAt(*t->page, docX, docY); n; n = flat_parent(n)) {
            if (!n->hasBox || !n->style) continue;
            if (across) {
                const std::string& ox = *style_keyword(*n->style, "overflow-x");
                if (ox != "auto" && ox != "scroll") continue;
            } else if (n->style->overflow != 2)
                continue;
            float& at = across ? n->scrollLeft : n->scrollTop;
            bool rtl = across && n->style->rtl;  // (scrollLeft from 0 to minus the range)
            float to = rtl ? std::clamp(at + dy, -n->scrollRangeX, 0.f) : std::clamp(at + dy, 0.f, across ? n->scrollRangeX : n->scrollRange);
            if (to == at) continue;
            at = to;
            t->page->scrollDirty = true;
            invalidate();
            fireEvent(*t, n, "scroll", false, false);
            return true;
        }
        return false;
    }

    // The clipboard: the system's; a headless run (a test) keeps its own, which leaves the user's alone. Text, and
    // markup in the format Windows has for it ("HTML Format": a header of byte offsets, then a document round the fragment)
    std::wstring headlessClipboard;
    std::string headlessClipboardHtml;
    std::string clipboardHtml() {
        if (headless) return headlessClipboardHtml;
        std::string r;
        UINT format = RegisterClipboardFormatW(L"HTML Format");
        if (format && OpenClipboard(hwnd)) {
            if (HANDLE h = GetClipboardData(format)) {
                if (auto p = (const char*)GlobalLock(h)) {
                    std::string all(p, strnlen(p, GlobalSize(h)));
                    GlobalUnlock(h);
                    auto offset = [&](const char* key) -> long long {
                        size_t i = all.find(key);
                        return i == std::string::npos ? -1 : atoll(all.c_str() + i + strlen(key));
                    };
                    long long a = offset("StartFragment:"), b = offset("EndFragment:");
                    if (a >= 0 && b >= a && b <= (long long)all.size()) r = all.substr((size_t)a, (size_t)(b - a));
                }
            }
            CloseClipboard();
        }
        return r;
    }
    static std::string clipboardHtmlFormat(const std::string& fragment) {
        static const char* head = "Version:0.9\r\nStartHTML:%010d\r\nEndHTML:%010d\r\nStartFragment:%010d\r\nEndFragment:%010d\r\n";
        const std::string pre = "<html><body>\r\n<!--StartFragment-->", post = "<!--EndFragment-->\r\n</body></html>";
        int start = snprintf(nullptr, 0, head, 0, 0, 0, 0), from = start + (int)pre.size(), to = from + (int)fragment.size();
        char buf[160];
        snprintf(buf, sizeof buf, head, start, to + (int)post.size(), from, to);
        return buf + pre + fragment + post;
    }
    std::wstring clipboard() {
        if (headless) return headlessClipboard;
        std::wstring r;
        if (OpenClipboard(hwnd)) {
            if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
                if (auto p = (const wchar_t*)GlobalLock(h)) {
                    r = p;
                    GlobalUnlock(h);
                }
            }
            CloseClipboard();
        }
        return r;
    }
    void setClipboard(const std::wstring& s, const std::string& html = {}) {  // (text, and markup when there is some)
        if (headless) {
            headlessClipboard = s;
            headlessClipboardHtml = html;
            return;
        }
        if (!OpenClipboard(hwnd)) return;
        EmptyClipboard();
        auto put = [](UINT format, const void* data, size_t size) {
            if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, size)) {
                memcpy(GlobalLock(g), data, size);
                GlobalUnlock(g);
                if (!SetClipboardData(format, g)) GlobalFree(g);
            }
        };
        if (!s.empty() || html.empty()) put(CF_UNICODETEXT, s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        if (!html.empty())
            if (UINT format = RegisterClipboardFormatW(L"HTML Format")) {
                std::string cf = clipboardHtmlFormat(html);
                put(format, cf.c_str(), cf.size() + 1);
            }
        CloseClipboard();
    }
    static std::wstring oneLine(std::wstring s) {
        for (auto& c : s)
            if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
        return s;
    }

    void addrInsert(const std::wstring& s) {
        addrDeleteSelection();
        addrText.insert(caret, s);
        caret += s.size();
        addrAnchor = caret;
    }

    // Sequential focus navigation (HTML 6.6.3): the focusable elements with a tabindex of 1 or more in its order, then
    // those with 0 (or focusable by default) in tree order; -1 is left out
    void moveFocus(int dir) {
        Page* p = curPage();
        if (!p || !p->doc) return;
        std::vector<std::pair<int, Node*>> order;
        std::vector<Node*> st{p->doc->root.get()};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
            int ti = tab_index(n);
            if (ti >= 0 && focusable(n) && n->hasBox) order.push_back({ti, n});
        }
        std::stable_sort(order.begin(), order.end(), [](auto& a, auto& b) { return (a.first == 0 ? INT_MAX : a.first) < (b.first == 0 ? INT_MAX : b.first); });
        if (order.empty()) return;
        int n = (int)order.size(), i = -1;
        for (int k = 0; k < n; ++k)
            if (order[k].second == focus) i = k;
        i = i < 0 ? (dir > 0 ? 0 : n - 1) : (i + dir + n) % n;
        focusFromKey = true;
        Node* c = order[i].second;
        if (widget_kind(c) != WidgetKind::None) focusWidget(c, true);
        else changeFocus(c);
        if (Tab* t = cur(); t && c->hasBox) {  // (kept on screen)
            float viewH = contentRect().h();
            if (c->by < t->scroll + 8) t->scroll = c->by - 40;
            else if (c->by + c->bh > t->scroll + viewH - 8) t->scroll = c->by + c->bh - viewH + 40;
            clampScroll(*t);
        }
        invalidate();
    }

    void onFormChar(wchar_t ch) {
        Page* p = curPage();
        if (!p) return;
        if (focus && !focusText() && (ch == 13 || ch == L' ') && widgetIndex(focus) < 0) {  // Enter on a link, Enter or Space on a button
            if (Tab* t = cur()) activateFocused(*t, focus, ch == 13);
            return;
        }
        if (!focusText()) {  // the page's selection: Ctrl+A selects all of the body, Ctrl+C copies what is selected
            if (ch == 1 && p->doc && p->doc->body) {
                select(*p, p->doc->body, 0, p->doc->body, (uint32_t)p->doc->body->kids.size());
                if (Tab* t = cur()) selectionChanged(*t);
            } else if (ch == 3) {  // (a copy event first, whose cancelling puts what script set on the clipboard)
                std::optional<std::string> given;
                std::string givenHtml;
                Tab* t = cur();
                if (p->script && t) {
                    p->script->editAction("copyPage", "", &given, nullptr, &givenHtml);
                    afterScript(*t);
                }
                if (curPage() != p) return;
                if (given) {
                    if (!given->empty() || !givenHtml.empty()) setClipboard(widen(*given), givenHtml);
                } else if (std::wstring s = selectionText(*p); !s.empty()) {
                    setClipboard(s, selectionMarkup(*p));
                }
            }
            return;
        }
        WidgetKind k = widget_kind(focus);
        std::wstring* v = focusText();
        if (!v) {
            if (ch == L' ' || ch == 13) {
                int wi = widgetIndex(focus);
                if (wi >= 0) activateWidget(wi, -1, -1);
            }
            return;
        }
        bool secret = k == WidgetKind::Password, area = k == WidgetKind::TextArea;
        Node* n = focus;
        size_t a = std::min(fAnchor, fCaret), b = std::max(fAnchor, fCaret);
        switch (ch) {
            case 1:  // Ctrl+A
                fAnchor = 0;
                fCaret = v->size();
                break;
            case 3:   // Ctrl+C and Ctrl+X: what is selected (not of a password), after a copy or cut event at the control
            case 24:  // that does not cancel it
                if (!secret && a != b && fieldClipboardEvent(ch == 3 ? "copy" : "cut") && focus == n && (v = focusText())) {
                    a = std::min(fAnchor, fCaret), b = std::max(fAnchor, fCaret);  // (as its listeners left it)
                    setClipboard(v->substr(a, b - a));
                    if (ch == 24) fieldEdit("deleteByCut", a, b, L"");
                }
                break;
            case 22: {  // Ctrl+V: what is on the clipboard, after a paste event that does not cancel it
                std::wstring text = clipboard();  // (as it is in the event's clipboardData)
                if (!n->attr("readonly") && fieldClipboardEvent("paste", text) && focus == n && focusText())
                    fieldEdit("insertFromPaste", std::min(fAnchor, fCaret), std::max(fAnchor, fCaret), pastedText(text, area));
                break;
            }
            case 8: fieldEdit("deleteContentBackward", a == b ? charStep(*v, a, false) : a, b, L""); break;
            case 127:  // Ctrl+Backspace (a password has no words: to its start), what is selected as Backspace deletes it
                if (a != b) fieldEdit("deleteContentBackward", a, b, L"");
                else fieldEdit("deleteWordBackward", secret ? 0 : wordStep(*v, a, false), b, L"");
                break;
            case 13:
                if (area) fieldEdit("insertLineBreak", a, b, L"\n");
                else submitForm(focus, nullptr);
                break;
            case 26:  // Ctrl+Z undoes; Ctrl+Y and Ctrl+Shift+Z redo
            case 25: fieldHistory(ch == 25 || charMods.shift); break;
            case 27:  // (Escape leaves the control as it is, and the focus in it, as in other engines)
            case 9: break;
            default:  // (the two halves of a character outside the BMP together)
                if (IS_HIGH_SURROGATE(ch)) {
                    typedHigh = ch;
                    return;
                }
                if (ch >= 32) fieldEdit("insertText", a, b, IS_LOW_SURROGATE(ch) && typedHigh ? std::wstring{typedHigh, ch} : std::wstring(1, ch));
        }
        typedHigh = 0;
        invalidate();
    }
    // Text pasted into a text control: each line break in it (CR LF, CR or LF) a newline in a textarea, and a space in
    // an input, as other engines make it
    static std::wstring pastedText(const std::wstring& s, bool area) {
        std::wstring out;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == L'\r' && i + 1 < s.size() && s[i + 1] == L'\n') ++i;
            out += s[i] == L'\r' || s[i] == L'\n' ? (area ? L'\n' : L' ') : s[i];
        }
        return out;
    }
    // A copy, cut or paste event at the focused text control (Clipboard API 5.1), a paste's with what is pasted: false
    // when its listeners cancelled it, and then a copy or cut puts on the clipboard what they put on its clipboardData
    bool fieldClipboardEvent(const char* type, const std::wstring& pasted = {}) {
        Tab* t = focus ? tabOfNode(focus) : nullptr;
        if (!t || !t->page || !t->page->script) return true;
        bool paste = !strcmp(type, "paste");
        std::optional<std::string> given;
        std::string givenHtml, html = paste ? clipboardHtml() : std::string();
        t->page->script->editAction(type, narrow(pasted), &given, paste ? &html : nullptr, &givenHtml, focus);
        afterScript(*t);
        if (!given) return true;
        if (!paste && (!given->empty() || !givenHtml.empty())) setClipboard(widen(*given), givenHtml);
        return false;
    }

    // ---- keyboard events (UI Events 5.2): keydown and keyup at the focused element (the body when none), keypress
    // before a character is typed; a cancelled keydown or keypress stops what the browser would do with the key (the
    // character, a shortcut), but for the browser's own (new tab, close tab, next tab)
    struct KeyMods {
        bool ctrl = false, shift = false, alt = false, meta = false;
    };
    bool suppressChar = false;  // (the keydown of the character to come was cancelled)
    LPARAM lastKeyParam = 0;    // (the last keydown's, whose code and location its keypress has)
    WPARAM lastKeyVk = 0;
    static KeyMods liveMods() {
        return {GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_MENU) < 0, GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0};
    }
    Node* keyTarget(Tab*& t) {
        t = nullptr;
        if (addrFocus || conFocus) return nullptr;
        t = focus ? tabOfNode(focus) : cur();
        if (!t || !t->page || !t->page->script || !t->page->doc) return nullptr;
        if (focus && tabOfNode(focus) == t) return focus;
        return t->page->doc->body ? t->page->doc->body : t->page->doc->html;
    }
    // A key's code (UI Events code values): the physical key, by its scan code
    static std::string keyCodeName(UINT scan, bool ext) {
        static const char* base[0x59] = {nullptr, "Escape", "Digit1", "Digit2", "Digit3", "Digit4", "Digit5", "Digit6", "Digit7", "Digit8", "Digit9", "Digit0",
            "Minus", "Equal", "Backspace", "Tab", "KeyQ", "KeyW", "KeyE", "KeyR", "KeyT", "KeyY", "KeyU", "KeyI", "KeyO", "KeyP", "BracketLeft",
            "BracketRight", "Enter", "ControlLeft", "KeyA", "KeyS", "KeyD", "KeyF", "KeyG", "KeyH", "KeyJ", "KeyK", "KeyL", "Semicolon", "Quote",
            "Backquote", "ShiftLeft", "Backslash", "KeyZ", "KeyX", "KeyC", "KeyV", "KeyB", "KeyN", "KeyM", "Comma", "Period", "Slash", "ShiftRight",
            "NumpadMultiply", "AltLeft", "Space", "CapsLock", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "Pause", "ScrollLock",
            "Numpad7", "Numpad8", "Numpad9", "NumpadSubtract", "Numpad4", "Numpad5", "Numpad6", "NumpadAdd", "Numpad1", "Numpad2", "Numpad3",
            "Numpad0", "NumpadDecimal", nullptr, nullptr, "IntlBackslash", "F11", "F12"};
        if (ext) {
            switch (scan) {
                case 0x1C: return "NumpadEnter";
                case 0x1D: return "ControlRight";
                case 0x35: return "NumpadDivide";
                case 0x37: return "PrintScreen";
                case 0x38: return "AltRight";
                case 0x45: return "NumLock";
                case 0x47: return "Home";
                case 0x48: return "ArrowUp";
                case 0x49: return "PageUp";
                case 0x4B: return "ArrowLeft";
                case 0x4D: return "ArrowRight";
                case 0x4F: return "End";
                case 0x50: return "ArrowDown";
                case 0x51: return "PageDown";
                case 0x52: return "Insert";
                case 0x53: return "Delete";
                case 0x5B: return "MetaLeft";
                case 0x5C: return "MetaRight";
                case 0x5D: return "ContextMenu";
            }
        }
        if (scan < 0x59 && base[scan]) return base[scan];
        if (scan >= 0x64 && scan <= 0x6E) return "F" + std::to_string(13 + scan - 0x64);
        return "Unidentified";
    }
    // A key's key value (UI Events key values): the character it types (with shift, not ctrl or alt), else its name
    static std::string keyName(WPARAM vk, UINT scan, KeyMods m) {
        switch (vk) {
            case VK_RETURN: return "Enter";
            case VK_TAB: return "Tab";
            case VK_BACK: return "Backspace";
            case VK_ESCAPE: return "Escape";
            case VK_LEFT: return "ArrowLeft";
            case VK_RIGHT: return "ArrowRight";
            case VK_UP: return "ArrowUp";
            case VK_DOWN: return "ArrowDown";
            case VK_DELETE: return "Delete";
            case VK_INSERT: return "Insert";
            case VK_HOME: return "Home";
            case VK_END: return "End";
            case VK_PRIOR: return "PageUp";
            case VK_NEXT: return "PageDown";
            case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return "Shift";
            case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return "Control";
            case VK_MENU: case VK_LMENU: case VK_RMENU: return "Alt";
            case VK_LWIN: case VK_RWIN: return "Meta";
            case VK_CAPITAL: return "CapsLock";
            case VK_NUMLOCK: return "NumLock";
            case VK_SCROLL: return "ScrollLock";
            case VK_PAUSE: return "Pause";
            case VK_SNAPSHOT: return "PrintScreen";
            case VK_APPS: return "ContextMenu";
        }
        if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
        BYTE state[256] = {};
        if (m.shift) state[VK_SHIFT] = 0x80;
        if (GetKeyState(VK_CAPITAL) & 1) state[VK_CAPITAL] = 1;
        wchar_t buf[8];
        int n = ToUnicodeEx((UINT)vk, scan, state, buf, 8, 0x4, GetKeyboardLayout(0));
        if (n < 0) return "Dead";
        if (n > 0) return narrow(std::wstring(buf, (size_t)n));
        return "Unidentified";
    }
    static int keyLocation(WPARAM vk, UINT scan, bool ext) {
        if (vk == VK_LSHIFT || vk == VK_LCONTROL || vk == VK_LMENU || vk == VK_LWIN) return 1;
        if (vk == VK_RSHIFT || vk == VK_RCONTROL || vk == VK_RMENU || vk == VK_RWIN) return 2;
        if (vk == VK_SHIFT) return scan == 0x36 ? 2 : 1;
        if (vk == VK_CONTROL || vk == VK_MENU) return ext ? 2 : 1;
        bool pad = (!ext && scan >= 0x47 && scan <= 0x53 && scan != 0x4A && scan != 0x4E) || scan == 0x4A || scan == 0x4E || (!ext && scan == 0x37) ||
                   (ext && (scan == 0x1C || scan == 0x35));
        return pad ? 3 : 0;
    }
    bool dispatchKey(Tab& t, Node* target, const char* type, WPARAM vk, LPARAM lp, wchar_t ch, KeyMods m) {
        ScriptHost::KeyInfo k;
        UINT scan = (lp >> 16) & 0xFF;
        bool ext = (lp >> 24) & 1;
        if (!scan && vk) scan = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
        if (!vk && ch) {  // (a keypress: of the key last pressed)
            scan = (lastKeyParam >> 16) & 0xFF, ext = (lastKeyParam >> 24) & 1;
            k.code = keyCodeName(scan, ext);
            k.location = keyLocation(lastKeyVk, scan, ext);
        }
        if (vk) k.code = keyCodeName(scan, ext);
        k.key = ch ? (ch == 13 ? std::string("Enter") : narrow(std::wstring(1, ch))) : keyName(vk, scan, m);
        k.keyCode = (int)vk;
        k.charCode = (int)ch;
        if (vk) k.location = keyLocation(vk, scan, ext);
        k.repeat = (lp >> 30) & 1;
        k.ctrl = m.ctrl, k.shift = m.shift, k.alt = m.alt, k.meta = m.meta;
        bool go = t.page->script->keyEvent(target, type, k);
        afterScript(t);
        return go;
    }
    bool keyDown(WPARAM vk, LPARAM lp, bool alt, KeyMods m) {
        suppressChar = false;
        lastKeyParam = lp, lastKeyVk = vk;
        bool reserved = (m.ctrl && (vk == 'T' || vk == 'W' || vk == 'N' || vk == VK_TAB)) || (m.alt && vk == VK_F4);
        Tab* t = nullptr;
        if (Node* target = keyTarget(t); target && !reserved && !dispatchKey(*t, target, "keydown", vk, lp, 0, m)) {
            suppressChar = true;
            invalidate();
            return true;
        }
        return onKey(vk, alt, m);
    }
    void keyUp(WPARAM vk, LPARAM lp, KeyMods m) {
        Tab* t = nullptr;
        if (Node* target = keyTarget(t)) dispatchKey(*t, target, "keyup", vk, lp, 0, m);
    }
    void charTyped(wchar_t ch, KeyMods m) {
        if (suppressChar) {
            suppressChar = false;
            return;
        }
        Tab* t = nullptr;
        if (Node* target = keyTarget(t); target && (ch >= 32 || ch == 13) && !dispatchKey(*t, target, "keypress", 0, 0, ch, m)) return;
        charMods = m;
        onChar(ch);
        charMods = {};
    }
    KeyMods charMods;  // (those of the character being typed)
    // A key pressed and let go as a scripted run's type: and key: steps make it: its keydown, the character it types,
    // its keyup
    void pressKey(WPARAM vk, wchar_t ch, KeyMods m) {
        LPARAM lp = (LPARAM)MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC) << 16;
        if (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN || vk == VK_DELETE || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT || vk == VK_INSERT)
            lp |= (LPARAM)1 << 24;  // (an extended key)
        keyDown(vk, lp, m.alt, m);
        if (ch) charTyped(ch, m);
        keyUp(vk, lp | ((LPARAM)3 << 30), m);
    }
    void onChar(wchar_t ch) {
        restartBlink();
        if (!routeTab && !addrFocus && !conFocus && focus)
            if (Tab* f = tabOfNode(focus); f && f->parent) {
                RectF fr;
                if (frameRect(*f, fr)) {
                    FrameRoute route(*this, f, fr);
                    onChar(ch);
                    return;
                }
            }
        if (conFocus && devOpen && devTab == 3) {
            conChar(ch);
            return;
        }
        if (!addrFocus) {
            if (!focusText() && editChar(ch)) return;
            onFormChar(ch);
            return;
        }
        switch (ch) {
            case 1:  // Ctrl+A
                addrAnchor = 0;
                caret = addrText.size();
                break;
            case 3:  // Ctrl+C and Ctrl+X: the selection
            case 24:
                if (addrAnchor != caret) setClipboard(addrText.substr(addrLo(), addrHi() - addrLo()));
                if (ch == 24) addrDeleteSelection();
                break;
            case 22: addrInsert(oneLine(clipboard())); break;
            case 8:    // Backspace, and with Ctrl (DEL) to the start of the word
            case 127:
                if (!addrDeleteSelection() && caret > 0) {
                    size_t from = ch == 127 ? wordStep(addrText, caret, false) : caret - 1;
                    addrText.erase(from, caret - from);
                    caret = addrAnchor = from;
                }
                break;
            case 13: {
                addrFocus = false;
                if (Tab* t = cur()) navigate(*t, fixup(addrText));
                break;
            }
            case 27: addrFocus = false; break;
            default:
                if (ch >= 32) addrInsert(std::wstring(1, ch));
        }
        invalidate();
    }

    bool onFormKey(WPARAM vk, bool shift, bool ctrl) {
        Page* p = curPage();
        if (!p || !focus) return false;
        WidgetKind k = widget_kind(focus);
        if (k == WidgetKind::Select) {
            int n = (int)select_options(focus).size();
            if (vk == VK_DOWN || vk == VK_UP) {
                set_selected_index(focus, std::clamp(selected_index(focus) + (vk == VK_DOWN ? 1 : -1), 0, std::max(0, n - 1)));
                invalidate();
                return true;
            }
            return false;
        }
        std::wstring* v = focusText();
        if (!v) return false;
        bool secret = k == WidgetKind::Password, area = k == WidgetKind::TextArea;
        // (a password has no words: a word step goes to its start or end, as other engines do it)
        auto word = [&](size_t at, bool forward) { return secret ? (forward ? v->size() : 0) : wordStep(*v, at, forward); };
        size_t goal = SIZE_MAX;
        switch (vk) {
            case VK_LEFT:
            case VK_RIGHT: {  // (a character over; without Shift, a selection goes to its start or end instead)
                bool forward = vk == VK_RIGHT;
                if (!shift && !ctrl && fAnchor != fCaret) fCaret = forward ? std::max(fAnchor, fCaret) : std::min(fAnchor, fCaret);
                else fCaret = ctrl ? word(fCaret, forward) : charStep(*v, fCaret, forward);
                break;
            }
            case VK_HOME:  // (in a textarea, of the line; with Ctrl, of all of it)
            case VK_END: {
                bool end = vk == VK_END;
                size_t to = area && !ctrl ? areaLineMove(*v, end ? 1 : 0) : SIZE_MAX;
                fCaret = to != SIZE_MAX ? to : end ? v->size() : 0;
                break;
            }
            case VK_UP:  // (in a textarea, a line up or down; in an input, as other engines do it on Windows, to its start or end)
            case VK_DOWN: {
                bool down = vk == VK_DOWN;
                size_t to = area ? areaLineMove(*v, down ? 3 : 2) : SIZE_MAX;
                fCaret = goal = to != SIZE_MAX ? to : down ? v->size() : 0;
                break;
            }
            case VK_DELETE: {  // (with Ctrl, to the start of the next word)
                size_t a = std::min(fAnchor, fCaret), b = std::max(fAnchor, fCaret);
                fieldEdit(ctrl && a == b ? "deleteWordForward" : "deleteContentForward", a, a != b ? b : ctrl ? word(b, true) : charStep(*v, b, true), L"");
                fGoalAt = SIZE_MAX;
                return true;
            }
            default: return false;
        }
        if (!shift) fAnchor = fCaret;
        fGoalAt = goal;
        invalidate();
        return true;
    }
    // Where Home, End, Up and Down take the caret in the focused textarea, as its lines are laid out: to its line's
    // start (how 0) or end (1), or a line up (2) or down (3) at the x where the first of a run of those started (up from
    // the first line to the start, down from the last to the end). SIZE_MAX when it is not laid out.
    size_t areaLineMove(const std::wstring& v, int how) {
        Page* p = curPage();
        int wi = widgetIndex(focus);
        if (!p || wi < 0) return SIZE_MAX;
        auto L = widgetTextLayout(p->lo.widgets[wi], v, true);
        UINT32 count = 0;
        if (!L || L->GetLineMetrics(nullptr, 0, &count) != E_NOT_SUFFICIENT_BUFFER || !count) return SIZE_MAX;
        std::vector<DWRITE_LINE_METRICS> lines(count);
        if (FAILED(L->GetLineMetrics(lines.data(), count, &count))) return SIZE_MAX;
        std::vector<size_t> starts(count + 1, 0);
        for (UINT32 i = 0; i < count; ++i) starts[i + 1] = starts[i] + lines[i].length;
        // a line's end: before its line break; on a line that wraps, before the white space it wraps at
        auto endOf = [&](size_t i) {
            const auto& m = lines[i];
            return starts[i + 1] - m.newlineLength - (i + 1 < count && !m.newlineLength && m.trailingWhitespaceLength ? 1 : 0);
        };
        size_t line = 0;
        while (line + 1 < count && fCaret >= starts[line + 1]) ++line;
        if (how == 0) return starts[line];
        if (how == 1) return endOf(line);
        float y = 0;
        DWRITE_HIT_TEST_METRICS m{};
        if (fGoalAt != fCaret) L->HitTestTextPosition((UINT32)fCaret, FALSE, &fGoalX, &y, &m);
        if (how == 2 && line == 0) return 0;
        if (how == 3 && line + 1 >= count) return v.size();
        size_t to = how == 2 ? line - 1 : line + 1;
        float top = 0;
        for (size_t i = 0; i < to; ++i) top += lines[i].height;
        BOOL trailing = FALSE, inside = FALSE;
        L->HitTestPoint(fGoalX, top + lines[to].height / 2, &trailing, &inside, &m);
        return std::clamp<size_t>(m.textPosition + (trailing ? 1 : 0), starts[to], endOf(to));
    }

    bool onKey(WPARAM vk, bool alt, KeyMods m) {
        restartBlink();
        bool ctrl = m.ctrl, shift = m.shift;
        if (!routeTab && !alt && !ctrl && !addrFocus && !conFocus && focus)  // (the browser's own shortcuts stay with the window)
            if (Tab* f = tabOfNode(focus); f && f->parent) {
                RectF fr;
                if (frameRect(*f, fr)) {
                    FrameRoute route(*this, f, fr);
                    return onKey(vk, alt, m);
                }
            }
        Tab* t = cur();
        if (vk == VK_ESCAPE && !pageFullscreen && t && t->page && t->page->script && t->page->script->closeRequest()) {
            afterScript(*t);
            return true;
        }
        if (vk == VK_ESCAPE && pageFullscreen) {
            if (t && t->page && t->page->script) t->page->script->exitFullscreen();
            setPageFullscreen(false);
            return true;
        }
        if (t && t->page && !alt && !ctrl && !addrFocus && !conFocus && vk != VK_ESCAPE) notifyActivation(*t);
        if (alt) {
            if (vk == VK_LEFT) goBack();
            else if (vk == VK_RIGHT) goFwd();
            else if (vk == 'D') focusAddr();
            else if (int m = menuForKey(vk); m >= 0 && shows(Row::Menu) && !pageFullscreen) openMenu(m);
            else return false;
            return true;
        }
        if (ctrl) {
            switch (vk) {
                case 'T': openNewTab(); return true;
                case 'O': openFile(); return true;
                case 'W':
                case VK_F4: closeTab(active); return true;
                case 'L': focusAddr(); return true;
                case 'D': toggleBookmark(); return true;
                case 'R': reload(); return true;
                case VK_TAB:
                    if (!tabs.empty()) activate((active + (shift ? (int)tabs.size() - 1 : 1)) % (int)tabs.size());
                    return true;
                default:
                    if (vk >= '1' && vk <= '9' && !focus && !addrFocus) {
                        int i = vk == '9' ? (int)tabs.size() - 1 : (int)(vk - '1');
                        activate(std::min(i, (int)tabs.size() - 1));
                        return true;
                    }
            }
            if (addrFocus) return addrKey(vk, shift, true);
            if (t && !focusText() && editKey(*t, vk, shift, true)) return true;
            if (focus && (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_HOME || vk == VK_END || vk == VK_DELETE)) return onFormKey(vk, shift, true);
            if (!addrFocus && !focus) {
                if (vk == VK_HOME && t) { t->scroll = 0; invalidate(); return true; }
                if (vk == VK_END && t) { t->scroll = maxScroll(*t); invalidate(); return true; }
            }
            return false;  // let WM_CHAR handle Ctrl+A/C/V/X
        }
        if (vk == VK_F5) {
            reload();
            return true;
        }
        if (vk == VK_F12) {
            devOpen = !devOpen;
            invalidate();
            return true;
        }
        if (vk == VK_BROWSER_BACK) {
            goBack();
            return true;
        }
        if (vk == VK_BROWSER_FORWARD) {
            goFwd();
            return true;
        }
        if (conFocus && devOpen && devTab == 3) return conKey(vk);
        if (addrFocus) return addrKey(vk, shift, false);
        if (vk == VK_TAB) {
            moveFocus(shift ? -1 : 1);
            return true;
        }
        if (t && !focusText() && editKey(*t, vk, shift)) return true;
        if (focus) {
            if (onFormKey(vk, shift, false)) return true;
            if (focusText()) return false;  // typing: keep page-scroll keys out of text fields
        }
        float page = contentRect().h() - 60;
        switch (vk) {
            case VK_DOWN: scrollBy(40); return true;
            case VK_UP: scrollBy(-40); return true;
            case VK_NEXT: scrollBy(page); return true;
            case VK_PRIOR: scrollBy(-page); return true;
            case VK_SPACE:
                if (focus) return false;
                scrollBy(shift ? -page : page);
                return true;
            case VK_HOME: if (t) { t->scroll = 0; invalidate(); } return true;
            case VK_END: if (t) { t->scroll = maxScroll(*t); invalidate(); } return true;
            case VK_BACK: if (shift) goFwd(); else goBack(); return true;
        }
        return false;
    }

    void updateSize() {
        RECT rc;
        GetClientRect(hwnd, &rc);
        scale = GetDpiForWindow(hwnd) / 96.f;
        W = (rc.right - rc.left) / scale;
        H = (rc.bottom - rc.top) / scale;
    }

    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        auto mx = [&] { return GET_X_LPARAM(lp) / scale; };
        auto my = [&] { return GET_Y_LPARAM(lp) / scale; };
        switch (msg) {
            case WM_PAINT:
                paint();
                ValidateRect(hwnd, nullptr);
                return 0;
            case WM_ERASEBKGND: return 1;
            case WM_ACTIVATE:
                windowActive = LOWORD(wp) != WA_INACTIVE;
                break;
            case WM_SIZE:
                if (minimized != (wp == SIZE_MINIMIZED)) {
                    minimized = wp == SIZE_MINIMIZED;
                    noteVisibility();
                }
                if (wp == SIZE_MINIMIZED) return 0;
                updateSize();
                gpu.resize();
                paint();
                return 0;
            case WM_DPICHANGED: {
                RECT* r = (RECT*)lp;
                SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
                updateSize();
                gpu.resize();
                invalidate();
                return 0;
            }
            case WM_GETMINMAXINFO: {
                auto* mm = (MINMAXINFO*)lp;
                mm->ptMinTrackSize = {560, 360};
                return 0;
            }
            case WM_LBUTTONDOWN:
                SetFocus(hwnd);
                onMouseDown(mx(), my(), false, (wp & MK_CONTROL) != 0);
                return 0;
            case WM_MBUTTONDOWN: onMouseDown(mx(), my(), true, false); return 0;
            case WM_XBUTTONDOWN:
                if (GET_XBUTTON_WPARAM(wp) == XBUTTON1) goBack();
                else goFwd();
                return TRUE;
            case WM_LBUTTONUP: onMouseUp(mx(), my()); return 0;
            case WM_MOUSEMOVE: onMouseMove(mx(), my()); return 0;
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL: {
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &pt);
                onWheel(pt.x / scale, pt.y / scale, GET_WHEEL_DELTA_WPARAM(wp), msg == WM_MOUSEHWHEEL);
                return 0;
            }
            case WM_SETCURSOR:
                if (LOWORD(lp) == HTCLIENT) {
                    POINT pt;
                    GetCursorPos(&pt);
                    ScreenToClient(hwnd, &pt);
                    float x = pt.x / scale, y = pt.y / scale;
                    LPCWSTR c = IDC_ARROW;
                    bool inContent = contentRect().hit(x, y) && !(pendSave && infoRect().hit(x, y));
                    if (addrRect().hit(x, y)) c = IDC_IBEAM;
                    else if (inContent) c = systemCursor(hoverCursor);
                    SetCursor(c ? LoadCursor(nullptr, c) : nullptr);
                    return TRUE;
                }
                break;
            case WM_KEYDOWN:
                if (keyDown(wp, lp, false, liveMods())) return 0;
                break;
            case WM_SYSKEYDOWN:
                if (keyDown(wp, lp, true, liveMods())) return 0;
                break;
            case WM_KEYUP:
            case WM_SYSKEYUP:
                keyUp(wp, lp, liveMods());
                break;
            case WM_CHAR: charTyped((wchar_t)wp, liveMods()); return 0;
            case WM_TIMER: onTimer((UINT_PTR)wp); return 0;
            case WM_APP_LOADED: onLoaded((LoadResult*)lp); return 0;
            case WM_APP_CLOSE_TAB:
                for (int i = 0; i < (int)tabs.size(); ++i)
                    if (tabs[i]->id == (int)wp) closeTab(i);
                return 0;
            case WM_APP_SCRIPT:
                if (Tab* t = findTab((int)wp)) runScriptTimers(*t);
                return 0;
            case WM_CLOSE: {  // (each tab's documents may ask to stay: beforeunload)
                std::vector<int> ids;
                for (auto& t : tabs) ids.push_back(t->id);
                for (int id : ids)
                    if (Tab* t = findTab(id); t && !unloadAllowed(*t)) return 0;
                break;
            }
            case WM_DESTROY: {
                std::vector<int> ids;  // (the window closing closes its tabs: their documents unload)
                for (auto& t : tabs) ids.push_back(t->id);
                for (int id : ids)
                    if (Tab* t = findTab(id)) {
                        double start, end;
                        unloadDocuments(*t, start, end);
                    }
                CookieJar::get().save();
                PostQuitMessage(0);
                return 0;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        App* app = (App*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (msg == WM_NCCREATE) {
            app = (App*)((CREATESTRUCTW*)lp)->lpCreateParams;
            SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)app);
            app->hwnd = h;
        }
        return app ? app->handle(msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
    }
};

int run_browser(HINSTANCE hi, const std::string& start) {
    static App app;  // lives for the whole process
    if (!app.ts.init()) return 1;
    app.initFormats();
    app.bm.load();
    app.loadSettings();
    CookieJar::get().load(app_data_dir() + L"\\cookies.dat");
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = App::WndProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"TinyBrowserWindow";
    RegisterClassExW(&wc);
    float s = GetDpiForSystem() / 96.f;
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"Tiny Browser", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             int(1280 * s), int(860 * s), nullptr, nullptr, hi, &app);
    if (!h) return 1;
    app.updateSize();
    if (!app.gpu.init(h)) {
        MessageBoxW(h, L"Could not initialise Direct3D 11 / Direct2D.", L"Tiny Browser", MB_ICONERROR);
        return 1;
    }
    app.newTab(App::fixup(widen(start)));
    ShowWindow(h, SW_SHOWDEFAULT);
    UpdateWindow(h);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

// Headless render of one page (plus chrome) to a PNG. `script` drives the page for tests, e.g.
// "click:300,400;type:hello;key:tab;key:enter;scroll:200". Cookies stay in memory only.
int run_screenshot(const std::string& url, const std::wstring& out, int w, int h, bool dev, float scroll, int devTab,
                   const std::wstring& script, const std::wstring& vaultPath, const std::wstring& rows) {
    App app;
    app.headless = true;
    if (!rows.empty() && !app.setRows(narrow(rows))) return 3;  // --rows: a layout to test (headless runs read no settings)
    app.W = (float)w;
    app.H = (float)h;
    app.devOpen = dev;
    app.devTab = devTab;
    if (!vaultPath.empty()) app.vault = PasswordVault(vaultPath);
    if (!app.ts.init()) return 2;
    app.initFormats();
    app.bm.load();
    double t0 = now_ms();
    Tab& t = app.newTab(App::fixup(widen(url)));
    double tLoad = now_ms() - t0;
    auto followRefresh = [&] {
        for (int i = 0; i < 5; ++i) {
            Tab* c = app.cur();
            if (!c || c->refreshUrl.empty() || c->refreshDelay > 5) break;
            std::string u = c->refreshUrl;
            c->refreshUrl.clear();
            app.navigate(*c, u, false, nullptr, true);
        }
    };
    followRefresh();
    if (Tab* c = app.cur()) app.pumpScripts(*c, 1500);
    app.cur()->scroll = scroll;
    if (Tab* c = app.cur()) app.settle(*c, 4000);
    app.ensureLayout(t);
    app.clampScroll(t);
    // Scripted input.
    size_t i = 0;
    while (i < script.size()) {
        size_t e = script.find(L';', i);
        if (e == std::wstring::npos) e = script.size();
        std::wstring cmd = script.substr(i, e - i);
        i = e + 1;
        size_t c = cmd.find(L':');
        std::wstring op = cmd.substr(0, c), arg = c == std::wstring::npos ? L"" : cmd.substr(c + 1);
        if (Tab* ct = app.cur()) app.ensureLayout(*ct);
        if (op == L"click") {
            float x = 0, y = 0;
            swscanf_s(arg.c_str(), L"%f,%f", &x, &y);
            app.onMouseDown(x, y, false, false);
            app.onMouseUp(x, y);
        } else if (op == L"date" || op == L"time") {  // date:yyyy-mm-dd, the day the next calendar gives; time:hh:mm[:ss], the time the next clock gives (none: closed unchosen)
            app.pendingDate = arg;
            app.pendingDateSet = true;
        } else if (op == L"color") {  // color:#rrggbb, what the next colour picker gives (none: cancelled)
            app.pendingColor = arg;
            app.pendingColorSet = true;
        } else if (op == L"leave") {  // leave:no, what the next question whether to leave a page answers (else yes)
            app.leaveAnswer = arg == L"no" ? 0 : 1;
        } else if (op == L"files") {  // files:path|path, what the next file picker gives (none: cancelled)
            app.pendingFiles.clear();
            for (size_t s = 0; s < arg.size();) {
                size_t bar = arg.find(L'|', s);
                std::wstring path = arg.substr(s, bar == std::wstring::npos ? std::wstring::npos : bar - s);
                for (auto& ch : path)
                    if (ch == L'/') ch = L'\\';
                if (!path.empty()) app.pendingFiles.push_back(path);
                s = bar == std::wstring::npos ? arg.size() : bar + 1;
            }
            app.pendingFilesSet = true;
        } else if (op == L"down" || op == L"up") {  // a press held, and its release
            float x = 0, y = 0;
            swscanf_s(arg.c_str(), L"%f,%f", &x, &y);
            if (op == L"down") app.onMouseDown(x, y, false, false);
            else app.onMouseUp(x, y);
        } else if (op == L"move" || op == L"cursor") {  // cursor:x,y moves there and logs the cursor shown
            float x = 0, y = 0;
            swscanf_s(arg.c_str(), L"%f,%f", &x, &y);
            app.onMouseMove(x, y);
            if (op == L"cursor") app.conAdd(0, L"CURSOR " + widen(app.hoverCursor));
        } else if (op == L"type") {  // each character's key pressed: keydown, the character, keyup
            for (wchar_t ch : arg) {
                SHORT vk = VkKeyScanW(ch);
                App::KeyMods m;
                m.shift = (vk >> 8) & 1;
                app.pressKey(vk == -1 ? 0 : (WPARAM)(vk & 0xFF), ch, m);
            }
        } else if (op == L"key") {
            static const std::pair<const wchar_t*, std::pair<WPARAM, wchar_t>> named[] = {
                {L"enter", {VK_RETURN, 13}}, {L"backspace", {VK_BACK, 8}}, {L"delete", {VK_DELETE, 0}}, {L"left", {VK_LEFT, 0}},
                {L"right", {VK_RIGHT, 0}}, {L"up", {VK_UP, 0}}, {L"down", {VK_DOWN, 0}}, {L"home", {VK_HOME, 0}}, {L"end", {VK_END, 0}},
                {L"escape", {VK_ESCAPE, 27}}, {L"shift", {VK_SHIFT, 0}}, {L"tab", {VK_TAB, 9}}};
            bool done = false;
            App::KeyMods m;
            for (bool more = true; more;) {  // key:shift+name, key:ctrl+name: with those held
                more = false;
                if (arg.rfind(L"shift+", 0) == 0) m.shift = more = true, arg = arg.substr(6);
                if (arg.rfind(L"ctrl+", 0) == 0) m.ctrl = more = true, arg = arg.substr(5);
            }
            for (auto& [name, key] : named)
                if (arg == name) {
                    // (Ctrl+Backspace types DEL)
                    app.pressKey(key.first, m.ctrl && key.first == VK_BACK ? 127 : key.second, m);
                    done = true;
                }
            if (!done && arg.size() == 1 && iswalpha(arg[0])) {  // a letter: with Ctrl, its control character
                wchar_t letter = (wchar_t)towlower(arg[0]);
                app.pressKey((WPARAM)towupper(letter), m.ctrl ? (wchar_t)(letter - L'a' + 1) : letter, m);
                done = true;
            }
            if (done) {
            } else if (arg == L"save") app.answerSave(true);
            else if (arg == L"dismiss") app.answerSave(false);
        } else if (op == L"scroll") {
            app.scrollBy((float)_wtof(arg.c_str()));
        } else if (op == L"size") {  // size:w,h, the window's new size, as when the user resizes it
            float w = 0, h = 0;
            swscanf_s(arg.c_str(), L"%f,%f", &w, &h);
            if (w >= 200 && h >= 200) app.W = w, app.H = h;
        } else if (op == L"hwheel") {  // hwheel:x,y,delta, a horizontal wheel: 120 is one notch to the right
            float x = 0, y = 0;
            int delta = 0;
            swscanf_s(arg.c_str(), L"%f,%f,%d", &x, &y, &delta);
            app.onWheel(x, y, delta, true);
        } else if (op == L"wheel") {  // wheel:x,y,delta with delta as the mouse reports it: -120 is one notch down
            float x = 0, y = 0;
            int delta = 0;
            swscanf_s(arg.c_str(), L"%f,%f,%d", &x, &y, &delta);
            app.onWheel(x, y, delta);
        } else if (op == L"wait") {  // time passes as in a window: timers, loads and media players are served meanwhile
            double end = now_ms() + _wtoi(arg.c_str()), nextFrame = 0;
            while (now_ms() < end) {
                if (Tab* c = app.cur()) {
                    std::vector<int> ids;  // (its frames' timers too, as each has its own in a window)
                    App::eachTab(*c, [&](Tab& x) { ids.push_back(x.id); });
                    for (int id : ids)  // (a script may have taken a frame away)
                        if (Tab* x = app.findTab(id)) {
                            app.runScriptTimers(*x);
                            if ((x = app.findTab(id))) app.animationEvents(*x);
                        }
                    // a window paints about 60 times a second, and with that styles the page: linked sheets are
                    // asked for then, and the load events of those already here are owed from then on
                    if ((c = app.cur()) && now_ms() >= nextFrame) {
                        app.frameSteps(*c);
                        if ((c = app.cur())) app.renderingUpdate(*c);
                        nextFrame = now_ms() + 16;
                    }
                }
                Sleep(5);
            }
        }
        followRefresh();
        if (Tab* c = app.cur()) {
            app.noticeResize(*c);
            app.noticeScroll(*c);
            app.pumpScripts(*c, 800);
        }
    }
    Tab& ft = *app.cur();
    app.settle(ft, 2000);
    if (dev && devTab == 0 && ft.page) {
        for (auto& L : ft.page->devLines)
            if (L.node && L.node->name == "body") {
                app.devSel = L.node;
                break;
            }
    }
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return 3;
    ComPtr<IWICBitmap> bmp;
    wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp);
    ComPtr<ID2D1Factory> f;
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, f.GetAddressOf());
    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(f->CreateWicBitmapRenderTarget(bmp.Get(), D2D1::RenderTargetProperties(), &rt))) return 4;
    double t1 = now_ms();
    rt->BeginDraw();
    app.drawFrame(rt.Get(), 7);
    rt->EndDraw();
    app.lastFrameMs = now_ms() - t1;
    ComPtr<IWICStream> st;
    wic->CreateStream(&st);
    if (FAILED(st->InitializeFromFilename(out.c_str(), GENERIC_WRITE))) return 5;
    ComPtr<IWICBitmapEncoder> enc;
    wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    enc->Initialize(st.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> fr;
    enc->CreateNewFrame(&fr, nullptr);
    fr->Initialize(nullptr);
    fr->SetSize(w, h);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    fr->SetPixelFormat(&fmt);
    fr->WriteSource(bmp.Get(), nullptr);
    fr->Commit();
    enc->Commit();
    if (ft.page) {
        std::wstring txt = out + L".txt";
        FILE* fp = _wfopen(txt.c_str(), L"w");
        if (fp) {
            fprintf(fp, "url=%s\ntitle=%s\nload_total_ms=%.1f\nfetch_ms=%.1f\nparse_ms=%.1f\nsubresources_ms=%.1f\nstyle_ms=%.1f\nlayout_ms=%.1f\npaint_ms=%.1f\nnodes=%zu\nrules=%zu\nitems=%zu\nwidgets=%zu\nheight=%.0f\nrequests=%zu\nimages=%zu\ncookies=%zu\nsave_prompt=%d\n",
                    ft.page->url.c_str(), narrow(ft.title).c_str(), tLoad, ft.page->tFetch, ft.page->tParse, ft.page->tSub, ft.page->tStyle,
                    ft.page->tLayout, app.lastFrameMs, ft.page->doc->nodeCount, ft.page->rules, ft.page->lo.items.size(),
                    ft.page->lo.widgets.size(), ft.page->lo.height, ft.page->net.size(), ft.page->images.size(), CookieJar::get().count(),
                    app.pendSave ? 1 : 0);
            for (auto& wd : ft.page->lo.widgets) {
                const std::string* nm = wd.node->attr("name");
                fprintf(fp, "widget %s name=%s at %.0f,%.0f %0.fx%.0f\n", wd.node->name.c_str(), nm ? nm->c_str() : "", wd.x, wd.y, wd.w, wd.h);
            }
            // debugging aid: the canvas colour and the large boxes of the display list, in paint order (TB_DUMP_ITEMS=N:
            // boxes at least N pixels tall, 100 when no number is given)
            if (const char* dump = getenv("TB_DUMP_ITEMS")) {
                const LayoutOut& lo = ft.page->lo;
                float minH = atoi(dump) > 1 ? (float)atoi(dump) : 100.f;
                fprintf(fp, "canvas %.2f %.2f %.2f %.2f\n", lo.canvas.r, lo.canvas.g, lo.canvas.b, lo.canvas.a);
                for (auto& it : lo.items)
                    if ((it.k == DItem::K::Box || it.k == DItem::K::Rect || it.k == DItem::K::Image) && it.w >= 200 && it.h >= minH)
                        fprintf(fp, "item %d layer=%d at %.0f,%.0f %.0fx%.0f color %.2f %.2f %.2f %.2f img=%d\n", (int)it.k, it.layer, it.x, it.y, it.w, it.h,
                                it.c.r, it.c.g, it.c.b, it.c.a, it.img);
            }
            for (auto& e : ft.page->net) fprintf(fp, "net %d %zu %s %s\n", e.status, e.bytes, e.url.c_str(), e.error.c_str());
            fprintf(fp, "scripts=%d stopped=%d\n", ft.page->script ? 1 : 0, ft.page->script && ft.page->script->stopped() ? 1 : 0);
            static const char* kinds[] = {"log", "info", "warn", "error", "input", "result"};
            for (auto& line : app.conLines) fprintf(fp, "console %s %s\n", kinds[line.kind < 0 || line.kind > 5 ? 0 : line.kind], narrow(line.text).c_str());
            fclose(fp);
        }
    }
    return 0;
}

}  // namespace tb
