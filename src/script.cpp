// DOM bindings: exposes a page's document to the JavaScript engine and runs its scripts, events and timers.
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "css.h"
#include "html.h"
#include "js/builtins.h"
#include "net.h"
#include "script.h"
#include "anim.h"
#include "script_prelude.h"
#include "deflate.h"
#include "url.h"
#include <chrono>
#include "curve25519.h"
#include "media.h"
#include "webaudio.h"
#include "profiler.h"
#include "webgl.h"

namespace tb {

using namespace js;

namespace {
enum : uint8_t { HK_Node = 1, HK_ClassList, HK_Style, HK_Dataset, HK_Event, HK_Storage, HK_Computed, HK_Observer, HK_Collection, HK_WindowNames };

struct Listener {
    std::string type;
    Value fn;
    bool capture = false, once = false;
    // the place of the target's event handler for this type (HTML 8.1.8.1: it joins the list when it is first set,
    // and leaves it when it is set to null), where fn is undefined
    bool handler = false;
};
struct Timer {
    int id = 0;
    double due = 0, interval = -1;
    Value fn;
    std::vector<Value> args;
    bool frame = false;  // requestAnimationFrame: the callback receives a timestamp
};
using Store = std::vector<std::pair<std::u16string, std::u16string>>;

// Results of network requests come back from worker threads through this; it outlives the page if needed.
// A response's raw header block split for script: the status line's reason phrase, and the header lines after it
// (none: a Content-Type header of the type, as for a file: or data: URL)
void splitHead(const std::string& raw, const std::string& contentType, std::string& statusText, std::string& headers) {
    headers = raw;
    size_t eol = headers.find("\r\n");
    if (eol != std::string::npos) {
        std::string first = headers.substr(0, eol);
        headers.erase(0, eol + 2);
        size_t sp = first.find(' ');
        sp = sp == std::string::npos ? sp : first.find(' ', sp + 1);
        if (sp != std::string::npos) statusText = first.substr(sp + 1);
    }
    if (headers.empty() && !contentType.empty()) headers = "content-type: " + contentType + "\r\n";
}
struct NetShared {
    std::mutex mu;
    std::vector<std::pair<int, FetchResult>> done;
    std::atomic<int> inflight{0};
    std::function<void()> wake;
    bool alive = true;
    // What streams (EventSource, XMLHttpRequest and fetch() requests) brought: kind 0 the head (`data` the content
    // type, `headers` the status line and headers), 1 a piece of the body, 2 the end (`data` an error, or empty;
    // `timing` its Resource Timing entry, when it reports one). A stream is not in flight (it may never end) unless it
    // is one that reports its timing.
    struct Piece {
        int id, kind, status;
        std::string data, url, headers;
        std::shared_ptr<NetEntry> timing;
        bool redirected = false, crossOrigin = false;  // (kind 0: it came through a redirect, from another origin)
    };
    std::vector<Piece> pieces;
    std::unordered_set<int> cancelled;  // streams that script closed
};
struct ObserveTarget {
    Node* node;
    bool childList, attributes, characterData, subtree;
    bool attributeOldValue = false, characterDataOldValue = false;  // (what records keep the old value)
    bool filtered = false;            // attributeFilter was given: only these attributes are reported
    std::vector<std::string> filter;
};
struct Observer {  // a MutationObserver
    Value object, callback;
    std::vector<ObserveTarget> targets;
    std::vector<Value> records;
};

// What a <script> element holds, going by its type attribute; -1 for data blocks the browser does not run.
int scriptKind(const Node* n) {
    const std::string* type = n->attr("type");
    std::string ty = type ? lower(std::string(trim(*type))) : "";
    if (ty == "module") return ScriptSource::Module;
    if (ty == "importmap") return ScriptSource::ImportMap;
    bool classic = ty.empty() || ty == "text/javascript" || ty == "application/javascript" || ty == "application/x-javascript" || ty == "text/ecmascript" ||
                   ty == "application/ecmascript" || ty == "text/jscript" || ty == "javascript";
    return classic ? ScriptSource::Classic : -1;
}
}  // namespace

namespace {
void setAttr(Node* n, const std::string& name, const std::string& value);  // the element's own bookkeeping, defined below
void removeAttr(Node* n, const std::string& name);
std::string attr_namespace(const Node* e, const std::string& qname);  // (the namespaces of attributes, below)
std::string attr_local(const Node* e, const std::string& qname);
std::string attr_dom_name(const Node* e, const std::string& stored);
std::string stored_attr_name(const Node* e, const std::string& qname);
}  // namespace

namespace {
struct WorkerEnv;  // (below: a dedicated worker the page made)
// The live collections (below): what each kind holds
enum CollKind : int32_t {
    CK_ChildNodes, CK_Children, CK_Tag, CK_TagNS, CK_Class, CK_Name, CK_Forms, CK_Images, CK_Links, CK_Scripts, CK_Embeds,
    CK_Anchors, CK_FormControls, CK_Options, CK_Rows, CK_TBodies, CK_Cells, CK_Areas, CK_FieldsetControls, CK_DatalistOptions,
    CK_SelectedOptions, CK_Labels, CK_WindowNamed, CK_DocumentNamed
};
const HostHooks* nodeHooks(const Node* n);  // the named access of documents and forms (below)
// How an IDL attribute reflects a content attribute (HTML 2.6.1)
enum ReflKind : int32_t {
    RK_String, RK_Bool, RK_URL, RK_Long,
    RK_Unsigned,        // unsigned long; a value past 2147483647 is the default
    RK_Positive,        // unsigned long limited to only positive numbers (with fallback): 0 is the default, setting 0 throws
    RK_NonNegative,     // long limited to only non-negative numbers: setting a negative one throws
    RK_Clamped,         // unsigned long clamped to [lo, hi]
    RK_Enum,            // limited to only known values: a keyword, the missing value default or the invalid value default
    RK_NullableEnum,    // the same, null when it is missing (crossOrigin)
    RK_Double,
    RK_URLOrDocument,   // a URL, the document's own when it is missing or empty (form.action, formAction)
    RK_TabIndex,        // a long, 0 for the elements focusable by default and -1 for the rest (HTML 6.6.3)
};
struct ReflSpec {
    std::string attr;
    int kind = RK_String;
    double def = 0, lo = 0, hi = 0;
    std::vector<std::string> keywords;  // RK_Enum: the canonical keywords
    std::string missing, invalid;       // RK_Enum: the defaults
};
}
namespace {
// An HTML element name that is neither one HTML defines nor a valid custom element name: an HTMLUnknownElement
// (HTML 3.2.2). The names with an interface of their own are in tagProtos, before this is asked.
bool unknownElement(const std::string& name) {
    static const std::unordered_set<std::string> plain{
        "abbr", "address", "article", "aside", "b", "bdi", "bdo", "cite", "code", "dd", "dfn", "dt", "em", "figcaption", "figure",
        "footer", "header", "hgroup", "i", "kbd", "main", "mark", "nav", "noscript", "rp", "rt", "ruby", "s", "samp", "search",
        "section", "small", "strong", "sub", "summary", "sup", "u", "var", "wbr",
        // obsolete, but still HTMLElements (HTML 16.2)
        "acronym", "basefont", "big", "center", "nobr", "noembed", "noframes", "plaintext", "rb", "rtc", "strike", "tt"};
    if (plain.count(name)) return false;
    bool custom = !name.empty() && name[0] >= 'a' && name[0] <= 'z' && name.find('-') != std::string::npos;
    return !custom;
}
}  // namespace
namespace {
std::string minimized_mime(const std::string& type);
static Value eventIsTrustedGet(CallInfo& ci);
static Value resumeWriteParserFn(CallInfo& ci);
std::string documentTitle(Node* d);
}
struct ScriptHost::Impl {
    Document& doc;
    std::string url;
    Client& client;
    const uint32_t sandbox = client.sandboxFlags();  // the document's (HTML 7.1.5: SB_ bits)
    // The engine: this page's own, or for a frame of the same origin its parent's, where it is a realm of its own
    // (HTML 8.1.3: one event loop for the windows that can reach each other)
    std::unique_ptr<Vm> ownedVm;
    Vm& vm;
    uint16_t realm = 0;
    size_t tracerIndex = 0;  // its entry in vm.rootTracers
    std::unordered_map<Node*, JSHost*> wrappers;               // one JavaScript object per node, kept for the page's life
    std::unordered_map<Node*, std::unique_ptr<Node>> orphans;  // nodes that are not in the tree (new or removed)
    std::unordered_map<const void*, std::vector<Listener>> listeners;  // keyed by node; the window uses `this`
    // Event handlers (HTML 8.1.8.1), keyed like listeners, then by name ("onclick"): a function a script set, or
    // one compiled from the content attribute (`code`), which a change of the attribute throws away
    struct Handler {
        Value fn;
        std::string code;
        bool fromAttr = false;
    };
    std::unordered_map<const void*, std::unordered_map<std::string, Handler>> handlers;
    std::vector<Timer> timers;
    std::unordered_map<std::string, std::vector<Selector>> selectorCache;
    std::shared_ptr<StorageArea> localArea, sessionArea;  // (shared with the other documents that have them)
    Value localObj, sessionObj;                           // their Storage objects
    JSObject *nodeProto = nullptr, *elementProto = nullptr, *htmlProto = nullptr, *documentProto = nullptr, *htmlDocumentProto = nullptr, *charDataProto = nullptr,
             *textProto = nullptr, *commentProto = nullptr, *cdataProto = nullptr, *piProto = nullptr, *doctypeProto = nullptr, *eventProto = nullptr, *classListProto = nullptr, *styleProto = nullptr,
             *nodeListProto = nullptr, *storageProto = nullptr, *collectionProto = nullptr,
             *radioListProto = nullptr, *formControlsProto = nullptr, *optionsProto = nullptr, *unknownProto = nullptr;
    std::vector<ReflSpec> reflSpecs;  // what each reflecting accessor reflects (its index in data2)
    Value currentScript = Value::null();
    // The session history entries that belong to this document (HTML 7.4.1), each with its URL and its classic
    // history API state. The shell keeps the tab's whole history and says which of these is the current one.
    struct SessionEntry {
        std::string url;
        Value state = Value::null();
        // the Navigation API's (HTML 7.2.6.2): a key that stays when the entry is replaced, an id that does not,
        // and the navigation API state, undefined until one is set
        std::string key, id;
        Value navState = Value::undef();
    };
    int navKeys = 0;
    SessionEntry newEntry(const std::string& at, Value state, const std::string& key = {}) {
        SessionEntry e{at, state};
        e.key = key.empty() ? "k" + std::to_string(++navKeys) : key;
        e.id = "i" + std::to_string(++navKeys);
        return e;
    }
    Value navHooks = Value::undef();  // the prelude's side of the Navigation API
    bool skipNavigateEvent = false;   // the next navigation was started by the Navigation API, which fired the event
    // Calls one of the Navigation API hooks; undefined when there are none
    Value navHook(const char* name, std::initializer_list<Value> args) {
        if (!navHooks.isObject() || dead) return Value::undef();
        std::vector<Value> a(args);
        try {
            return vm.call(vm.get(navHooks, name), navHooks, a.data(), (int)a.size());
        } catch (JSThrow&) {
            reportError();
            return Value::undef();
        }
    }
    std::vector<SessionEntry> session;
    size_t sessionAt = 0;
    bool manualScrollRestoration = false;
    std::vector<std::pair<std::string, std::string>> hashChanges;  // old and new URL of hashchange events still owed
    JSObject* historyObject = nullptr;
    JSNative* allCollection = nullptr;  // document.all
    // The prototype of each event interface, by its name ("MouseEvent"). Every interface has one of its own that
    // inherits from its parent interface's (DOM 2.2, UI Events 3, HTML 8.1.8.3).
    std::unordered_map<std::string, JSObject*> eventProtos;
    Value domException, cloneFn;  // the prelude's DOMException class and structuredClone
    std::string readyState = "loading";
    double startMs = now_ms();  // the time origin (HR Time 3): where the navigation started, on now_ms()'s clock
    // when the document reached domInteractive, domContentLoadedEventStart and End, domComplete, loadEventStart and
    // End (ms from the time origin; -1 not yet: Navigation Timing 2)
    double loadTimes[6] = {-1, -1, -1, -1, -1, -1};
    void timeNow(int which) { loadTimes[which] = now_ms() - startMs; }
    // the document's page showing flag (HTML 7.4.?: from pageshow to pagehide), whether its unloading made it hidden,
    // and its event loop's termination nesting level (above zero while it unloads: HTML 8.1.7.?)
    bool pageShowing = false, unloadHidden = false;
    int terminating = 0;
    int nextTimer = 1, depth = 0;
    bool dead = false;
    bool secureContext = false;  // (Secure Contexts 3.1)
    std::shared_ptr<NetShared> net = std::make_shared<NetShared>();
    std::unordered_map<int, std::function<void(FetchResult&)>> netCallbacks;
    std::unordered_map<int, Value> netJs;  // JavaScript callbacks of requests in flight
    std::unordered_set<int> streams;        // the ids of those that are streams
    int nextNet = 1;
    std::unordered_set<Node*> startedScripts;
    std::unordered_map<std::string, JSObject*> tagProtos;  // HTMLInputElement.prototype for <input>, and so on
    JSObject* fragmentProto = nullptr;
    JSObject* shadowProto = nullptr;  // ShadowRoot.prototype
    std::vector<std::unique_ptr<Observer>> observers;
    bool observersScheduled = false;
    Value deliverFn;
    // slotchange (DOM 4.2.2.5, "signal a slot change"): a mutation marks the shadow trees whose slots it may concern
    // (held by their wrappers until then), and a microtask compares their slots' assigned nodes with what they were
    std::vector<Value> slotTrees;
    std::unordered_set<Node*> slotTreeSet;
    std::unordered_map<Node*, std::vector<Node*>> slotWas;  // (pointers only compared, never followed)
    Value slotCheckFn;
    Value fullscreenHook;     // the prelude's: called with "exit" (the user left) or "removed" (the element left the tree)
    Value currentEvent;       // the window's current event (DOM 2.10, inner invoke), which window.event gives
    Value fullscreenGoneFn;
    Value detailsHook;  // the prelude's: called with a details element and whether it was open, when that changes
    Value attrHook;     // the prelude's: an element that has Attr nodes lost an attribute (element, namespace, local name, value)
    Value blobHook;     // the prelude's: a blob: URL's Blob as [bytes, type], or null
    Value resourceHook;  // the prelude's: makes a Resource Timing entry of what reportResource gives it
    Value browserDispatch;  // the prelude's (target, event): dispatches an event the browser fires (trusted)
    Value paintHook;     // the prelude's: makes a Paint Timing entry of a name and a time
    Value mediaHook;     // the prelude's: evaluates its MediaQueryLists again and reports those that changed
    Value resizeHook;    // the prelude's resize observer steps, while a ResizeObserver observes something
    float mediaSeenW = -1, mediaSeenH = -1;  // (the viewport when they were last evaluated)
    Value datasetProto;  // DOMStringMap.prototype, which an element's dataset has (HTML 3.2.6.8)
    int reportedPaints = 0;  // the paints reported (Paint Timing's previously reported paints): 1 first paint, 2 first contentful
    std::string originText;  // the document's origin, serialized ("null" for an opaque one)
    // Pointer capture (Pointer Events 3, 10): the mouse's capture target and its pending override (wrappers, or
    // undefined), and the buttons it last had pressed
    Value captureNow, capturePending, captureHover;  // (captureHover: what the pointer went over meanwhile)
    float lastMove[2][2] = {{NAN, NAN}, {NAN, NAN}};  // the screen point of the last pointermove and mousemove (movementX/Y)
    int pointerButtons = 0;
    Value validityHook;  // the prelude's: interactively validates a form's controls (HTML 4.10.20.2), true when all are valid
    Value overlayHooks;  // the prelude's dialogs and popovers: {closeRequest(), activated(button), closeDialog(dialog, result)}
    Value entryListHook;  // the prelude's construct-the-entry-list: (form, submitter) -> [[name, value], ...] or null
    // Files the user chose in a picker, by the handle their File objects read them through: a page reads only these
    Value fileHook;  // the prelude's (input, [[handle, name, size, last modified, type], ...], cancelled)
    Value editHook;  // the prelude's editing: (kind, data) -> whether the selection was in an editable region
    Value highlightHook;  // the prelude's highlights: () -> [name, priority, start, startOffset, end, endOffset, ...]
    bool anyHighlights = false;
    std::unordered_map<int, std::wstring> fileHandles;
    int nextFileHandle = 0;
    Value framesHook;    // the prelude's windows of other tabs: {proxy(id), message(data, origin, source)}
    Value engineShared;  // of the page whose engine this is: what the preludes of all its windows share
    Value portsHook;     // the prelude's: (id, side, data) a message for a port entangled across environments
    // The window of an iframe whose document is about:blank, of this document's origin: a realm of this engine with
    // its own built-ins (its document is not reachable from here yet)
    std::unordered_map<const Node*, uint16_t> blankRealms;
    // Dedicated workers (HTML 10.2) this page made: each a script host of its own, pumped with this one; and what
    // they posted, as message (kind 0) and error (kind 1) events for their Worker objects
    std::map<int, std::unique_ptr<WorkerEnv>> workers;
    int nextWorker = 0;
    struct FromWorker {
        int id, kind;
        std::string data;
    };
    std::vector<FromWorker> fromWorkers;
    Value workerHooks;
    // In a worker's own host: the page's host, the worker's id there, its name, and the prelude's message hook
    Impl* workerParent = nullptr;
    int workerId = 0;
    std::string workerName;
    Value workerHook;
    JSObject* observerProto = nullptr;
    Value pageScripts;                  // the prelude's object that runs module scripts
    std::vector<ScriptSource> deferred;  // scripts that wait for the document to be parsed
    bool loadPending = false;           // deferred scripts are still running; the load events come after them
    bool loadDue = false;               // they are done: fire the load events on the next pump
    bool windowLoadDue = false;         // DOMContentLoaded has fired; load waits for Client::loadBlocked()
    // Custom elements (HTML 4.13). The registry and the callbacks are in the prelude. This side knows which
    // elements are custom (Node::ceState), notes what happens to them while the DOM changes, and hands the notes
    // to the prelude once the operation that caused them is over ([CEReactions], 4.13.6).
    struct Reaction {
        Node* node;
        // 0 connected, 1 disconnected, 2 attribute changed, 3 an element that may be waiting for its definition; for a
        // form-associated one 5 its form was reset, 6 its disabled state changed (newValue "true" or "false"), 7 its
        // form owner changed (other: the form, or null)
        int kind;
        std::string name, oldValue, newValue;
        bool hadOld = false, hasNew = false;
        Node* other = nullptr;
    };
    // A form-associated custom element's form owner and disabled state, against what its callbacks were last told
    // (HTML 4.13.7: formAssociatedCallback when the owner changes, formDisabledCallback when the disabled state does)
    void noteFormState(Node* n) {
        if (!form_associated_custom(n) || n->ceState != 1) return;
        Node* owner = form_owner(n);
        if (owner != n->custom->form) {
            n->custom->form = owner;
            Reaction r{n, 7};
            r.other = owner;
            enqueueReaction(std::move(r));
        }
        bool disabled = actually_disabled(n);
        if (disabled != n->custom->disabled) {
            n->custom->disabled = disabled;
            Reaction r{n, 6};
            r.hasNew = true;
            r.newValue = disabled ? "true" : "false";
            enqueueReaction(std::move(r));
        }
    }
    // The custom element reactions stack (4.13.6): each element's own reaction queue; the element queue of each
    // [CEReactions] operation under way, innermost last, which only that operation's reactions go into; and the
    // backup element queue, for what happens outside such an operation, which a microtask works through
    std::unordered_map<Node*, std::deque<Reaction>> reactionQueues;
    std::vector<std::vector<Node*>> elementQueues;
    std::vector<Node*> backupQueue;
    bool backupQueued = false;
    Value backupQueueFn;
    // each definition's observedAttributes, by its name: only changes of these become reactions (4.13.6, "enqueue a
    // custom element callback reaction"), so other changes put no element on a queue
    std::unordered_map<std::string, std::unordered_set<std::string>> observedAttributes;
    // adoptedStyleSheets of the document node and of shadow roots, as text. One sheet adopted by many trees (as web
    // components share theirs) is one string, so that the shell parses it once and need not compare texts.
    std::unordered_map<Node*, std::vector<std::shared_ptr<const std::string>>> adopted;
    std::unordered_map<std::string, std::weak_ptr<const std::string>> adoptedTexts;
    // the sheets of <style> and <link> elements that scripts changed: the text each was made from, and its text now
    std::unordered_map<const Node*, std::pair<std::string, std::string>> sheetEdits;
    Value sheetHook;           // the prelude's: sends the changed sheets here
    bool sheetsDirty = false;  // some have changed since
    Value ceHook;  // the prelude's function that carries a reaction out; set when the first element is defined

    Impl(Document& d, const std::string& u, Client& c, Vm* shared = nullptr)
        : doc(d), url(u), client(c), ownedVm(shared ? nullptr : std::make_unique<Vm>()), vm(shared ? *shared : *ownedVm) {}

    Value wrap(Node* n) {
        if (!n) return Value::null();
        auto it = wrappers.find(n);
        if (it != wrappers.end()) return V(it->second);
        JSHost* h = vm.alloc<JSHost>();
        h->hostKind = HK_Node;
        h->ptr = n;
        h->hooks = nodeHooks(n);
        if (n->type == Node::T::Element) {
            // SVG elements are SVGElements (some an interface of their own, as "svg:" and their name), MathML ones Elements
            auto tp = n->ns == 1 ? tagProtos.find("svg:" + n->name) : tagProtos.find(n->name);
            if (n->ns == 1 && tp == tagProtos.end()) tp = tagProtos.find("svg");
            h->proto = n->ns >= 2                ? elementProto  // (MathML, and other namespaces: Element)
                       : tp != tagProtos.end()      ? tp->second
                       : n->isShadowRoot()          ? shadowProto
                       : isFragment(n)              ? fragmentProto
                       : n->ns == 0 && unknownElement(n->name) ? unknownProto
                                                    : htmlProto;
        } else
            h->proto = n->type == Node::T::Document ? htmlDocumentProto : n->type == Node::T::Comment ? (n->name.empty() ? commentProto : piProto)
                       : n->type == Node::T::Doctype ? doctypeProto : n->name == "#cdata-section" ? cdataProto : textProto;
        wrappers[n] = h;
        return V(h);
    }
    // The elements that names stand for on the window and on the document (HTML 7.2.2.3, 3.1.6), found again when
    // the document has changed since (freshNames)
    std::unordered_map<std::string, std::vector<Node*>> windowNames, documentNames;
    uint64_t namesVersion = 0;
    Value list(const std::vector<Node*>& nodes) {
        JSArray* a = vm.newArray();
        a->proto = nodeListProto;
        for (Node* n : nodes) a->elems.push_back(wrap(n));
        return V(a);
    }
    Node* docNode() { return doc.root.get(); }
    // Whether a subtree holds a <style> or <link> element: one coming or going changes the rules, and with them
    // possibly everything
    static bool holdsSheet(const Node* n) {
        if (n->type == Node::T::Element && n->ns == 0 && (n->name == "style" || n->name == "link")) return true;
        for (auto& k : n->kids)
            if (holdsSheet(k.get())) return true;
        return false;
    }
    // A change to the document: `where` is the node it is about (attributes, children or text changed), so that only
    // the subtree round it is styled again; null for a change no node stands for. Live collections look again.
    uint64_t domVersion = 1;
    void changed(Node* where = nullptr) {
        ++domVersion;
        if (where) {
            where->styleDirty = true;
            doc.restyleSome = true;
        } else
            doc.restyleAll = true;
        client.domChanged();
    }
    // A change of parent's children: `came`, when one came (else one went). The newcomer is styled on its own, and the
    // others round it again only where the rules look at that (the shell's restyleChanged decides).
    void childrenChanged(Node* parent, Node* came) {
        ++domVersion;
        parent->kidsDirty = true;
        if (came) came->newSubtree = true;
        doc.restyleSome = true;
        client.domChanged();
    }
    // ---- exceptions nothing caught (HTML 8.1.4.6, report an exception)
    std::unordered_set<std::string> mutedScripts;  // the files of scripts whose errors are muted (HTML 8.1.3.2)
    bool reportingError = false;                   // the global object is in error reporting mode
    // The exception in vm.pending: an ErrorEvent at the global object, then, unless that was canceled, the console,
    // and from a worker, its Worker object in the page. The message is Chromium's; the place is where it was thrown in
    // the page's own code, else the page's code running now (window.reportError()). A script from another origin
    // fetched without CORS tells nothing of its errors: "Script error.", no place and no exception.
    void reportError() {
        Value e = vm.pending;
        vm.pending = Value::undef();
        if (vm.terminated) return;
        std::vector<Value> keep{e};
        RootScope keepThrown(vm, keep);
        std::u16string message = u"Uncaught " + thrownText(e);
        std::string file;
        uint32_t line = 0, column = 0;
        if (!vm.throwSiteDue && vm.throwSite.value == e) {
            file = vm.throwSite.file;
            line = vm.throwSite.line;
            column = vm.throwSite.column;
        } else
            vm.pageSite(nullptr, file, line, column);
        Value error = e;
        if (mutedScripts.count(file)) {
            message = u"Script error.";
            file.clear();
            line = column = 0;
            error = Value::null();
        }
        if (!reportingError && !dead) {  // (an exception in an error listener is not reported to it again)
            reportingError = true;
            bool notHandled = true;
            try {
                notHandled = fire(nullptr, errorEvent(message, file, line, column, error));
            } catch (JSThrow&) {
                vm.pending = Value::undef();
            }
            reportingError = false;
            if (!notHandled) return;
        }
        printUncaught(e);
        if (workerParent) postToPage(1, file + '\n' + std::to_string(line) + '\n' + std::to_string(column) + '\n' + utf16to8(message));
    }
    void printUncaught(Value e) {
        std::u16string text = vm.describeError(e);
        if (text.rfind(u"Uncaught", 0) != 0) text = u"Uncaught " + text;
        client.consoleMessage(3, std::wstring(text.begin(), text.end()));
    }
    // An ErrorEvent for an exception (HTML 8.1.4.6): trusted and cancelable, and it does not bubble
    Value errorEvent(const std::u16string& message, const std::string& file, uint32_t line, uint32_t column, Value error) {
        Value ev = makeEvent("error", false, true);
        JSObject* e = ev.asObject();
        if (auto it = eventProtos.find("ErrorEvent"); it != eventProtos.end()) e->proto = it->second;
        vm.def(e, "message", vm.strv(message), PF_ALL);
        vm.def(e, "filename", val8(file), PF_ALL);
        vm.def(e, "lineno", Value::num(line), PF_ALL);
        vm.def(e, "colno", Value::num(column), PF_ALL);
        vm.def(e, "error", error, PF_ALL);
        return ev;
    }
    // A thrown value as Chromium's message says it (V8's NoSideEffectsToString): an error's name and message,
    // "#<Constructor>" for another object of Object.prototype.toString, else "[object Tag]", a primitive as a string.
    // It reads data properties only, so that no getter, proxy trap or toString of the page's runs.
    std::u16string thrownText(Value v) {
        if (v.isSymbol()) {
            Symbol* sym = (Symbol*)v.asCell();
            return u"Symbol(" + (sym->desc ? sym->desc->s : std::u16string()) + u")";
        }
        if (!v.isObject()) return vm.toStr16(v);
        auto data = [&](JSObject* o, PropKey key) {
            PropDesc d;
            for (; o && o->cls != Cls::Proxy; o = o->proto)
                if (vm.getOwnDesc(o, key, d)) return d.hasValue ? d.value : Value::undef();
            return Value::undef();
        };
        auto text = [](Value x) { return x.isString() ? x.asString()->s : std::u16string(); };
        try {
            JSObject* o = v.asObject();
            PropKey toStringKey = PropKey::of(vm.atom("toString"));
            Value toString = data(o, toStringKey);
            auto builtin = [&](JSObject* proto) { return toString.isObject() && proto && toString == data(proto, toStringKey); };
            if (o->cls == Cls::Error || builtin(vm.errorProtos[0])) {
                std::u16string name = text(data(o, PropKey::of(vm.a.name))), msg = text(data(o, PropKey::of(vm.a.message)));
                return name.empty() ? msg : msg.empty() ? name : name + u": " + msg;
            }
            if (builtin(vm.objectProto)) {
                Value ctor = data(o, PropKey::of(vm.atom("constructor")));
                std::u16string name = ctor.isObject() && vm.isCallable(ctor) ? text(data(ctor.asObject(), PropKey::of(vm.a.name))) : u"";
                if (!name.empty()) return u"#<" + name + u">";
            }
            Value tag = data(o, PropKey::of(vm.symToStringTag));
            std::u16string kind = tag.isString() ? tag.asString()->s : o->cls == Cls::Array ? u"Array" : vm.isCallable(v) ? u"Function" : u"Object";
            return u"[object " + kind + u"]";
        } catch (JSThrow&) {
            vm.pending = Value::undef();
            return u"exception";
        }
    }
    void postToPage(int kind, std::string data) {  // (in a worker) a message or an error for the page's Worker object
        workerParent->fromWorkers.push_back({workerId, kind, std::move(data)});
        workerParent->client.wake(0);
    }

    // ---- tree surgery
    static void reindex(Node* p) {
        uint32_t count = 0, idx = 0;
        for (auto& k : p->kids)
            if (k->type == Node::T::Element) ++count;
        for (auto& k : p->kids)
            if (k->type == Node::T::Element) {
                k->elemIndex = idx++;
                k->elemCount = count;
            }
    }
    Node* adopt(std::unique_ptr<Node> n) {
        Node* raw = n.get();
        raw->parent = nullptr;
        orphans[raw] = std::move(n);
        return raw;
    }
    Node* newElement(const std::string& tag) {
        auto n = std::make_unique<Node>();
        n->type = Node::T::Element;
        n->name = lower(tag);
        if (n->name == "template") n->content = fragment();
        return adopt(std::move(n));
    }
    static std::unique_ptr<Node> fragment() {
        auto f = std::make_unique<Node>();
        f->type = Node::T::Element;
        f->name = "#document-fragment";
        return f;
    }
    Node* newText(const std::string& text, Node::T type = Node::T::Text) {
        auto n = std::make_unique<Node>();
        n->type = type;
        n->text = text;
        return adopt(std::move(n));
    }
    // Live ranges (DOM 5.5) and NodeIterators (DOM 6.1): while script holds any, the changes that move boundary points
    // and references are told to it, so it can apply the steps of insert, remove and replace data: rangeChange(0,
    // parent, null, index) a child inserted there, (1, node, parent, index) a child about to be removed, (2, node) the
    // whole data of a Text or Comment replaced. A child that replace all removes is told of while its siblings are all
    // still there, with earlierGone: those before it count as removed already. Script keeps the ranges and
    // iterators; this only says what happened.
    //   The hook runs in the middle of a change, so the tree must not change under it: it reads the tree through
    // getters and methods a page can replace, and a page's code that changed the tree there would leave insert, take
    // and clearChildren holding stale positions. Changing the tree while it runs throws (treeMayChange).
    Value rangeHook;
    bool liveRanges = false;
    int inRangeHook = 0;
    Node* dataTold = nullptr;  // (a Text whose replaced data script told of exactly: its whole replacement is not)
    void rangeChange(int kind, Node* a, Node* b, int index, bool earlierGone = false) {
        if (kind != 2 || a != dataTold) client.selectionAdjust(kind, a, b, index, kind == 2 ? UINT32_MAX : 0, 0);
        if (kind == 2) dataTold = nullptr;
        if (!liveRanges || !rangeHook.isObject()) return;
        Value args[5] = {Value::i32(kind), wrap(a), b ? wrap(b) : Value::null(), Value::i32(index), Value::boolean(earlierGone)};
        struct Inside {
            int& depth;
            explicit Inside(int& d) : depth(d) { ++depth; }
            ~Inside() { --depth; }
        } inside(inRangeHook);
        try {
            vm.call(rangeHook, Value::undef(), args, 5);
        } catch (JSThrow&) {
            reportError();
        }
    }
    void treeMayChange() {
        if (inRangeHook) vm.throwError(Err::Error, "InvalidStateError: the tree cannot change while live ranges and iterators are being updated");
    }
    // A node that leaves its parent takes its subtree out of the styled document: the style it had is no before-change
    // style when it comes back, and the transitions running on it end (CSS Transitions 1, 3)
    static void leaveStyle(Node* n) {
        n->wasRendered = false;
        if (n->anim) n->anim->transitions.clear();
        for (auto& k : n->kids) leaveStyle(k.get());
        if (n->shadow) leaveStyle(n->shadow.get());
    }
    std::unique_ptr<Node> take(Node* n) {
        if (Node* p = n->parent) {
            treeMayChange();
            for (size_t i = 0; i < p->kids.size(); ++i)
                if (p->kids[i].get() == n) {
                    rangeChange(1, n, p, (int)i);
                    if (!madeBy.empty() || p->type == Node::T::Document) noteMadeBy(nodeDocument(p), n);
                    std::unique_ptr<Node> u = std::move(p->kids[i]);
                    p->kids.erase(p->kids.begin() + i);
                    n->parent = nullptr;
                    leaveStyle(n);
                    reindex(p);
                    return u;
                }
        }
        auto it = orphans.find(n);
        if (it == orphans.end()) return nullptr;
        std::unique_ptr<Node> u = std::move(it->second);
        orphans.erase(it);
        return u;
    }
    static bool isFragment(const Node* n) { return n->type == Node::T::Element && n->name == "#document-fragment"; }
    // DOM 4.2.3 insert. quiet: 1, no record of the insertion (the suppress observers flag: the caller makes one), 2,
    // nor of leaving a fragment (its children). A fragment's children leave it in one record and come in another.
    void insert(Node* parent, Node* child, Node* before, int quiet = 0) {
        treeMayChange();
        for (Node* a = parent; a; a = a->parent)
            if (a == child) vm.throwError(Err::Error, "HierarchyRequestError: the new child contains the parent");
        if (isFragment(child)) {
            std::vector<Node*> kids;
            for (auto& k : child->kids) kids.push_back(k.get());
            if (kids.empty()) return;
            Node* prev = parent->kids.empty() ? nullptr : parent->kids.back().get();  // (the one before where they go)
            for (size_t i = 0; before && i < parent->kids.size(); ++i)
                if (parent->kids[i].get() == before) prev = i > 0 ? parent->kids[i - 1].get() : nullptr;
            std::vector<Node*> none;
            record("childList", child, none, kids, nullptr, nullptr, nullptr, nullptr);
            for (Node* k : kids) insert(parent, k, before, 2);
            if (!quiet) record("childList", parent, kids, none, nullptr, prev, before, nullptr);
            return;
        }
        if (child == before) {  // inserting a node before itself leaves it where it is
            if (child->parent == parent) return;
            before = nullptr;
        }
        bool wasConnected = connected(child);
        if (wasConnected && child->parent) client.framesLeaving(child);  // (moved: its frames are made anew where it goes)
        // (a node that had a parent is removed from it first, which is a mutation of its own: DOM 4.2.3, insert)
        Node *from = child->parent, *fromPrev = nullptr, *fromNext = nullptr;
        if (from && !from->isShadowRoot())
            for (size_t i = 0; i < from->kids.size(); ++i)
                if (from->kids[i].get() == child) {
                    fromPrev = i > 0 ? from->kids[i - 1].get() : nullptr;
                    fromNext = i + 1 < from->kids.size() ? from->kids[i + 1].get() : nullptr;
                    break;
                }
        std::unique_ptr<Node> u = take(child);
        if (!u) return;
        if (from) childrenChanged(from, nullptr);
        if (from && quiet < 2) record("childList", from, nullptr, child, nullptr, fromPrev, fromNext);
        if (wasConnected) noteTree(child, false);
        u->parent = parent;
        size_t pos = parent->kids.size();
        if (before)
            for (size_t i = 0; i < parent->kids.size(); ++i)
                if (parent->kids[i].get() == before) {
                    pos = i;
                    break;
                }
        parent->kids.insert(parent->kids.begin() + pos, std::move(u));
        reindex(parent);
        rangeChange(0, parent, nullptr, (int)pos);
        if (holdsSheet(child)) changed();
        else childrenChanged(parent, child);
        if (!quiet)
            record("childList", parent, child, nullptr, nullptr, pos > 0 ? parent->kids[pos - 1].get() : nullptr,
                   pos + 1 < parent->kids.size() ? parent->kids[pos + 1].get() : nullptr);
        if (connected(parent)) {
            std::vector<Node*> scripts;
            collectScripts(child, scripts);
            for (Node* sc : scripts) startScript(sc);
            noteTree(child, true);
        }
    }
    void remove(Node* n) {
        Node* parent = n->parent;
        if (!parent) return;
        bool wasConnected = connected(n);
        if (wasConnected) client.framesLeaving(n);
        Node *prev = nullptr, *next = nullptr;  // (its siblings, for the record)
        for (size_t i = 0; i < parent->kids.size(); ++i)
            if (parent->kids[i].get() == n) {
                prev = i > 0 ? parent->kids[i - 1].get() : nullptr;
                next = i + 1 < parent->kids.size() ? parent->kids[i + 1].get() : nullptr;
                break;
            }
        std::unique_ptr<Node> u = take(n);
        if (u) orphans[n] = std::move(u);
        leaveTopLayer(n);
        if (holdsSheet(n)) changed();
        else childrenChanged(parent, nullptr);
        record("childList", parent, nullptr, n, nullptr, prev, next);
        if (wasConnected) noteTree(n, false);
    }
    // DOM 4.2.3 replace all: parent's children go and node (or a fragment's children) comes, in one record
    void replaceAll(Node* parent, Node* node) {
        std::vector<Node*> came, gone;
        if (node && isFragment(node))
            for (auto& k : node->kids) came.push_back(k.get());
        else if (node) came.push_back(node);
        clearChildren(parent, &gone);
        if (node) insert(parent, node, nullptr, 1);
        if (!came.empty() || !gone.empty()) record("childList", parent, came, gone, nullptr, nullptr, nullptr, nullptr);
    }
    // (silent: the caller makes one record of all that goes and comes, as replace all does: DOM 4.2.3)
    void clearChildren(Node* el, std::vector<Node*>* silent = nullptr) {
        treeMayChange();
        bool wasConnected = connected(el);
        if (wasConnected && !el->kids.empty()) client.framesLeaving(el, false);
        for (auto& k : el->kids) rangeChange(1, k.get(), el, 0, true);  // (each goes from the front, in tree order)
        std::vector<Node*> gone;
        for (auto& k : el->kids) {
            Node* raw = k.get();
            raw->parent = nullptr;
            leaveStyle(raw);
            gone.push_back(raw);
            orphans[raw] = std::move(k);
        }
        el->kids.clear();
        for (size_t i = 0; i < gone.size(); ++i) {  // (as if taken from the front one by one)
            if (!silent) record("childList", el, nullptr, gone[i], nullptr, nullptr, i + 1 < gone.size() ? gone[i + 1] : nullptr);
            if (wasConnected) noteTree(gone[i], false);
        }
        if (silent) *silent = std::move(gone);
    }
    // Whether a node is in this window's document, where scripts run, styles apply and custom elements react. A node
    // of a document that script made (DOMParser, createHTMLDocument) is connected in the DOM's sense (isConnected) but
    // none of that happens to it.
    bool connected(const Node* n) const {
        while (n->parent) n = n->parent;
        return n == doc.root.get();
    }
    // The documents script made beyond this window's own, and the node document (DOM 4.4) of the nodes they made or
    // that left their trees: a node in a document's tree belongs to that one, any other to the window's unless noted
    // here (for the node, or the root of the tree it is in)
    std::unordered_map<const Node*, Node*> madeBy;
    std::unordered_set<const Node*> quirkyDocuments;  // those of them that DOMParser read in quirks mode
    std::unordered_set<const Node*> xmlDocuments;     // and those of an XML type: their HTML elements' names keep their case
    // Whether an element's attribute names go in lower case (DOM 4.9): an HTML element's in an HTML document
    bool htmlNames(const Node* e) const { return e->ns == 0 && !xmlDocuments.count(nodeDocument(e)); }
    // An element's attribute by the qualified name a script gave ("get an attribute by name"): in lower case for an
    // HTML element in an HTML document, else exactly as the DOM names it. Its stored name, or null.
    const std::string* findAttr(const Node* e, const std::string& given) const {
        if (htmlNames(e)) {
            std::string key = lower(given);
            for (auto& a : e->attrs)
                if (a.first == key) return &a.first;
            return nullptr;
        }
        for (auto& a : e->attrs)
            if (attr_dom_name(e, a.first) == given) return &a.first;
        return nullptr;
    }
    // The stored name of a new attribute of that qualified name
    std::string newAttrKey(const Node* e, const std::string& given) const { return htmlNames(e) ? lower(given) : stored_attr_name(e, given); }
    Node* nodeDocument(const Node* n) const {
        const Node* root = n;
        while (root->parent) root = root->parent;
        if (root->type == Node::T::Document) return const_cast<Node*>(root);
        for (const Node* x : {n, root}) {
            auto it = madeBy.find(x);
            if (it != madeBy.end()) return it->second;
        }
        return doc.root.get();
    }
    void noteMadeBy(Node* document, Node* n) {
        if (document && document != doc.root.get() && document->type == Node::T::Document) madeBy[n] = document;
    }
    static void collectScripts(Node* n, std::vector<Node*>& out) {
        if (n->type != Node::T::Element) return;
        if (n->name == "script") out.push_back(n);
        else
            for (auto& k : n->kids) collectScripts(k.get(), out);
    }

    // ---- custom element reactions
    static bool maybeCustom(const Node* n) { return n->type == Node::T::Element && n->name.find('-') != std::string::npos; }
    template <class F>
    static void eachElementOf(Node* root, F&& fn) {  // the elements below root, in tree order
        std::vector<Node*> st;
        for (auto it = root->kids.rbegin(); it != root->kids.rend(); ++it) st.push_back(it->get());
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            if (n->type != Node::T::Element) continue;
            fn(n);
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
        }
    }
    // A subtree has entered or left the document: its custom elements hear of it, and on the way in those that
    // may be waiting for a definition are looked at.
    // The top layer loses the elements of a subtree that left the document: a removed modal dialog is no longer
    // modal, a removed popover is hidden (their removing steps, HTML 4.11.4 and 6.12)
    void leaveTopLayer(Node* root) {
        auto& L = doc.topLayer;
        size_t before = L.size();
        L.erase(std::remove_if(L.begin(), L.end(), [&](Node* e) {
                    for (Node* a = e; a; a = a->parent)
                        if (a == root) {
                            e->overlay = 0;
                            e->backdrop.reset();
                            return true;
                        }
                    return false;
                }),
                L.end());
        if (L.size() != before) changed();
    }
    void noteTree(Node* root, bool entering) {
        if (!ceHook.isObject()) return;
        std::vector<Node*> st{root};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            if (n->type != Node::T::Element) continue;
            if (n->isShadowRoot()) {
                for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
                continue;
            }
            if (n->ceState == 1) {
                // (DOM 4.2.3 and 4.2.4: connectedCallback or disconnectedCallback is enqueued before the insertion or
                // removing steps, which reset the form owner)
                enqueueReaction({n, entering ? 0 : 1});
                noteFormState(n);
            } else if (entering && n->ceState == 0 && maybeCustom(n))
                enqueueReaction({n, 3});
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
            if (n->shadow) st.push_back(n->shadow.get());  // a shadow tree enters and leaves with its host
        }
    }
    // "Enqueue an element on the appropriate element queue"
    void enqueueReaction(Reaction r) {
        Node* n = r.node;
        reactionQueues[n].push_back(std::move(r));
        if (!elementQueues.empty()) {
            elementQueues.back().push_back(n);
            return;
        }
        backupQueue.push_back(n);
        if (!backupQueued) {
            backupQueued = true;
            vm.enqueueJob({3, backupQueueFn, Value::undef(), Value::undef()});
        }
    }
    // "Invoke custom element reactions": each element in turn gets everything in its reaction queue, including
    // what it is given meanwhile (a queue that is the backup one may also grow while this runs)
    void invokeReactions(std::vector<Node*>& queue) {
        for (size_t i = 0; i < queue.size() && !dead; ++i) {
            Node* n = queue[i];
            for (;;) {
                auto it = reactionQueues.find(n);
                if (it == reactionQueues.end() || dead) break;
                if (it->second.empty()) {
                    reactionQueues.erase(it);
                    break;
                }
                Reaction r = std::move(it->second.front());
                it->second.pop_front();
                carryOut(r);
            }
        }
    }
    // A [CEReactions] operation: its own element queue while it runs, whose reactions run once it is over, whether
    // it returns or throws
    template <class F>
    void withReactions(F&& operation) {
        if (!ceHook.isObject()) {
            operation();
            return;
        }
        elementQueues.emplace_back();
        auto done = [&] {
            std::vector<Node*> queue = std::move(elementQueues.back());
            elementQueues.pop_back();
            invokeReactions(queue);
        };
        try {
            operation();
        } catch (JSThrow&) {
            Value thrown = vm.pending;
            std::vector<Value> keep{thrown};
            RootScope roots(vm, keep);
            done();
            vm.pending = keep[0];
            throw;
        }
        done();
    }
    void carryOut(const Reaction& r) {
        std::vector<Value> args{Value::i32(r.kind), wrap(r.node)};
        RootScope keep(vm, args);
        args.push_back(val8(r.name));
        args.push_back(r.hadOld ? val8(r.oldValue) : Value::null());
        args.push_back(r.hasNew ? val8(r.newValue) : Value::null());
        args.push_back(r.other ? wrap(r.other) : Value::null());
        try {
            vm.call(ceHook, Value::undef(), args.data(), (int)args.size());
        } catch (JSThrow&) {
            reportError();
        }
    }
    Value val8(const std::string& s) { return vm.strv(utf8to16(s)); }
    // Every change of an attribute made by a script goes through here. value: null removes the attribute.
    void changeAttribute(Node* n, const std::string& name, const std::string* value) {
        const std::string* now = n->attr(name);
        if (!now && !value) return;
        Reaction r{n, 2, name};
        if (now) r.hadOld = true, r.oldValue = *now;
        if (value) r.hasNew = true, r.newValue = *value;
        if (value) setAttr(n, name, *value);
        else removeAttr(n, name);
        if (!value && n->attrNodes && vm.isCallable(attrHook)) {  // (DOM 4.9 remove an attribute: its element is null now)
            std::string space = attr_namespace(n, name);
            Value args[4] = {wrap(n), space.empty() ? Value::null() : val8(space), val8(attr_local(n, name)), val8(r.oldValue)};
            vm.call(attrHook, Value::undef(), args, 4);
        }
        attrChanged(n, name, r.hadOld ? &r.oldValue : nullptr);
        if (n->name == "img" && (name == "src" || name == "srcset" || name == "sizes")) client.imageSourceChanged(n);
        // the details element's attribute changed steps (HTML 4.11.1): a toggle event, and the rest of its name group closes
        if (name == "open" && n->ns == 0 && n->name == "details" && r.hadOld != r.hasNew && vm.isCallable(detailsHook)) {
            Value args[2] = {wrap(n), Value::boolean(r.hadOld)};
            vm.call(detailsHook, Value::undef(), args, 2);
        }
        if (n->ceState == 1) {
            auto observed = observedAttributes.find(n->name);
            if (observed != observedAttributes.end() && observed->second.count(name)) enqueueReaction(std::move(r));
        }
        // a form-associated custom element's disabled state and form owner follow its disabled and form attributes,
        // and a fieldset's disabled attribute
        if (name == "disabled" || name == "form") noteFormState(n);
        if (name == "disabled" && n->is("fieldset") && ceHook.isObject()) {
            std::vector<Node*> st{n};
            while (!st.empty()) {
                Node* e = st.back();
                st.pop_back();
                if (e != n) noteFormState(e);
                for (auto& k : e->kids) st.push_back(k.get());
            }
        }
    }

    void noteSlots(const char* type, Node* target, const std::string* attrName) {
        if (!g_shadowRoots) return;  // no shadow trees, no slots to signal
        std::vector<Node*> roots;
        if (!strcmp(type, "childList")) {
            if (target->shadow) roots.push_back(target->shadow.get());  // a host's children: what its slots get
            roots.push_back(target->isShadowRoot() ? target : shadow_root_of(target));  // slots come or go
        } else if (attrName && *attrName == "slot" && target->parent && target->parent->shadow) {
            roots.push_back(target->parent->shadow.get());
        } else if (attrName && *attrName == "name" && target->name == "slot") {
            roots.push_back(shadow_root_of(target));
        }
        for (Node* root : roots) {
            if (!root || !slotTreeSet.insert(root).second) continue;
            slotTrees.push_back(wrap(root));
            if (slotTrees.size() == 1) vm.enqueueJob({3, slotCheckFn, Value::undef(), Value::undef()});
        }
    }

    // ---- MutationObserver
    uint64_t treeVersion = 0;  // mutations of nodes so far (children, attributes, text): XPath iterators check it
    // A mutation record for the observers that see it (DOM 4.3): for childList, the node added or removed and its
    // siblings there (prev, next); for attributes and characterData, the value before (old: null, none)
    void record(const char* type, Node* target, Node* added, Node* removed, const std::string* attrName, Node* prev = nullptr, Node* next = nullptr,
                const std::string* old = nullptr) {
        std::vector<Node*> a, d;
        if (added) a.push_back(added);
        if (removed) d.push_back(removed);
        record(type, target, a, d, attrName, prev, next, old);
    }
    void record(const char* type, Node* target, const std::vector<Node*>& addedNodes, const std::vector<Node*>& removedNodes, const std::string* attrName,
                Node* prev, Node* next, const std::string* old) {
        ++treeVersion;
        noteSlots(type, target, attrName);
        if (!removedNodes.empty() && doc.fullscreen) {  // the fullscreen element left the tree: fullscreen ends (Fullscreen 3, removing steps)
            bool gone = false;
            for (Node* n = doc.fullscreen; n && !gone; n = n->parent) gone = std::find(removedNodes.begin(), removedNodes.end(), n) != removedNodes.end();
            if (gone) vm.enqueueJob({3, fullscreenGoneFn, Value::undef(), Value::undef()});
        }
        if (observers.empty()) return;
        for (auto& ob : observers) {
            bool hit = false, keepOld = false;
            for (auto& t : ob->targets) {
                bool wants = !strcmp(type, "childList") ? t.childList : !strcmp(type, "attributes") ? t.attributes : t.characterData;
                if (!wants) continue;
                if (attrName && t.filtered && (!attr_namespace(target, *attrName).empty() ||  // (a filter takes no namespaced one)
                                               std::find(t.filter.begin(), t.filter.end(), attr_local(target, *attrName)) == t.filter.end()))
                    continue;
                if (t.node == target) hit = true;
                else if (t.subtree && !target->isShadowRoot())
                    for (Node* a = target->parent; a && !hit; a = a->parent) {
                        hit = a == t.node;
                        if (a->isShadowRoot()) break;  // a shadow tree is a tree of its own: observers above it do not see inside
                    }
                if (hit) {
                    keepOld = !strcmp(type, "attributes") ? t.attributeOldValue : !strcmp(type, "characterData") && t.characterDataOldValue;
                    break;
                }
            }
            if (!hit) continue;
            JSObject* r = vm.newObject();
            vm.def(r, "type", vm.strv(type), PF_ALL);
            vm.def(r, "target", wrap(target), PF_ALL);
            vm.def(r, "addedNodes", list(addedNodes), PF_ALL);
            vm.def(r, "removedNodes", list(removedNodes), PF_ALL);
            std::string space = attrName ? attr_namespace(target, *attrName) : std::string();  // (its local name and namespace)
            vm.def(r, "attributeName", attrName ? val8(attr_local(target, *attrName)) : Value::null(), PF_ALL);
            vm.def(r, "attributeNamespace", space.empty() ? Value::null() : val8(space), PF_ALL);
            vm.def(r, "oldValue", keepOld && old ? vm.strv(utf8to16(*old)) : Value::null(), PF_ALL);
            vm.def(r, "previousSibling", prev ? wrap(prev) : Value::null(), PF_ALL);
            vm.def(r, "nextSibling", next ? wrap(next) : Value::null(), PF_ALL);
            ob->records.push_back(Value::cell(r));
            if (!observersScheduled) {
                observersScheduled = true;
                vm.enqueueJob({3, deliverFn, Value::undef(), Value::undef()});
            }
        }
    }
    void attrChanged(Node* n, const std::string& name, const std::string* old = nullptr) {
        changed(n);
        if (name.size() > 2 && name[0] == 'o' && name[1] == 'n') {  // the content attribute replaces the handler
            const void* key = n == doc.body && windowForwarded(name) ? (const void*)this : n;
            if (auto it = handlers.find(key); it != handlers.end()) it->second.erase(name);
            placeHandler(key, name, n->attr(name) != nullptr);
        }
        record("attributes", n, nullptr, nullptr, &name, nullptr, nullptr, old);
        if (name == "src" && n->name == "script" && connected(n)) startScript(n);
    }

    // ---- scripts added after the page loaded, and network requests made by script
    // A classic script: `line` and `column` are where in `file` its text starts; `muted`, its errors are muted (HTML
    // 8.1.3.2)
    void runCode(Node* script, const std::string& code, const std::string& file, uint32_t line = 1, uint32_t column = 1, bool muted = false) {
        // (a script runs in its document's realm, as the entry and incumbent one, whoever inserted it: HTML 8.1.4.4,
        // prepare to run script)
        RealmScope entry(vm, realm, true);
        Value prev = currentScript;
        currentScript = wrap(script);
        if (muted) mutedScripts.insert(file);  // (whatever else runs from the same address: muting more is safe)
        // (an external script's document.write() with no insertion point does nothing: HTML 8.1.?.?, execute the
        // script element, and 8.4.3)
        const std::string* src = script ? script->attr("src") : nullptr;
        bool external = src && !src->empty();
        ignoreDestructiveWrites += external;
        try {
            vm.eval(utf8to16(code), file, line, column);
        } catch (JSThrow&) {
            reportError();
        }
        ignoreDestructiveWrites -= external;
        currentScript = prev;
    }
    // A Resource Timing entry (Resource Timing 4, mark resource timing): its times from the time origin, what the TAO
    // check hides (0, "") when it failed, and what a response that is not CORS-same-origin hides. Its Server-Timing
    // headers are there for a fetch from a secure context (Fetch, fetch response handover).
    void reportResource(const NetEntry& e) {
        if (dead || e.initiator.empty() || !vm.isCallable(resourceHook)) return;
        auto rel = [&](double t) { return t > 0 ? std::max(0.0, t - startMs) : 0.0; };
        bool allowed = e.timingAllowed, open = e.corsSameOrigin;
        double start = rel(e.startMs);
        Value v[] = {val8(e.url),
                     val8(e.initiator),
                     Value::num(start),
                     Value::num(allowed && e.redirects ? start : 0),
                     Value::num(allowed && e.redirects ? rel(e.redirectEndMs) : 0),
                     Value::num(rel(e.fetchStartMs)),
                     Value::num(allowed ? rel(e.responseStartMs) : 0),
                     Value::num(rel(e.responseEndMs)),
                     Value::num(open ? (double)e.encodedBytes : 0),
                     Value::num(open ? (double)e.bytes : 0),
                     Value::i32(e.statusExposed ? e.status : 0),
                     val8(e.statusExposed ? minimized_mime(e.mime) : std::string()),
                     val8(allowed ? e.protocol : std::string()),
                     Value::boolean(e.renderBlocking),
                     Value::boolean(allowed),
                     Value::boolean(istarts(e.url, "https:")),
                     val8(secureContext ? e.serverTiming : std::string())};
        JSArray* a = vm.newArray();
        for (Value& x : v) a->elems.push_back(x);
        Value arg = V(a);
        try {
            vm.call(resourceHook, Value::undef(), &arg, 1);
        } catch (JSThrow&) {
            reportError();
        }
    }
    void fireSimple(Node* target, const char* type) {
        try {
            fire(target, makeEvent(type, false, false));
        } catch (JSThrow&) {
            reportError();
        }
    }
    // (initiator: its Resource Timing entry's initiatorType, reported when it is done; none: no entry)
    int startFetch(const std::string& u, const FetchOpts& opts, std::function<void(FetchResult&)> cb, const char* initiator = nullptr) {
        int id = nextNet++;
        if (initiator)
            netCallbacks[id] = [this, u, kind = std::string(initiator), cors = !opts.corsOrigin.empty(), cb = std::move(cb)](FetchResult& r) {
                reportResource(net_entry(u, r, "", kind.c_str(), originText, cors));
                cb(r);
            };
        else
            netCallbacks[id] = std::move(cb);
        net->inflight++;
        std::shared_ptr<NetShared> sh = net;
        std::thread([sh, id, u, opts] {
            FetchResult r = fetch(u, opts);
            {
                std::lock_guard<std::mutex> lk(sh->mu);
                if (sh->alive) sh->done.push_back({id, std::move(r)});
            }
            sh->inflight--;
            if (sh->wake) sh->wake();
        }).detach();
        return id;
    }
    // A request whose body comes in pieces as it arrives (NetShared::Piece), until it ends or is cancelled.
    // (initiator: its Resource Timing entry's initiatorType, reported when it ends, and it is in flight until then)
    int startStream(const std::string& u, FetchOpts opts, const char* initiator = nullptr) {
        int id = nextNet++;
        streams.insert(id);
        std::shared_ptr<NetShared> sh = net;
        std::string kind = initiator ? initiator : "";
        if (!kind.empty()) net->inflight++;
        auto push = [sh](NetShared::Piece p) {
            {
                std::lock_guard<std::mutex> lk(sh->mu);
                if (!sh->alive || sh->cancelled.count(p.id)) return false;
                sh->pieces.push_back(std::move(p));
            }
            if (sh->wake) sh->wake();
            return true;
        };
        auto headSent = std::make_shared<bool>(false);
        auto bodySize = std::make_shared<uint64_t>(0);
        opts.onBody = [push, id, headSent, bodySize](const FetchResult& head, std::string_view piece) {
            if (piece.empty()) {
                *headSent = true;
                return push({id, 0, head.status, head.contentType, head.finalUrl, head.rawHeaders, {}, head.redirects > 0, head.crossOrigin});
            }
            *bodySize += piece.size();
            return push({id, 1, head.status, std::string(piece), {}});
        };
        std::thread([sh, id, u, opts, push, headSent, bodySize, kind, docOrigin = originText] {
            FetchResult r = fetch(u, opts);
            if (!*headSent && r.error.empty()) {  // (a file: or data: URL: its whole body at once)
                push({id, 0, r.status ? r.status : 200, r.contentType, r.finalUrl, r.rawHeaders, {}, r.redirects > 0, r.crossOrigin});
                if (!r.body.empty()) push({id, 1, r.status, r.body, {}});
            }
            std::shared_ptr<NetEntry> timing;
            if (!kind.empty()) {
                timing = std::make_shared<NetEntry>(net_entry(u, r, "", kind.c_str(), docOrigin, !opts.corsOrigin.empty()));
                timing->bytes = (size_t)*bodySize;  // (the body went by in pieces: what they came to)
            }
            {
                std::lock_guard<std::mutex> lk(sh->mu);
                if (sh->alive && !sh->cancelled.count(id)) sh->pieces.push_back({id, 2, r.status, r.error, r.finalUrl, {}, timing});
                sh->cancelled.erase(id);
            }
            if (!kind.empty()) sh->inflight--;
            if (sh->wake) sh->wake();
        }).detach();
        return id;
    }
    std::string firstParty() const {
        Url page = Url::parse(url);
        return page.valid && !page.host.empty() ? site_of(page.host) : std::string("local");
    }
    void callPage(const char* method, Value* args, int n) {
        if (!pageScripts.isObject()) return;
        try {
            vm.call(vm.get(pageScripts, method), pageScripts, args, n);
        } catch (JSThrow&) {
            reportError();
        }
    }
    void registerImportMap(const std::string& text) {
        Value arg = vm.strv(utf8to16(text));
        callPage("importMap", &arg, 1);
    }
    void startScript(Node* sc) {
        if (dead || !connected(sc)) return;
        int kind = scriptKind(sc);
        const std::string* src = sc->attr("src");
        if (kind == ScriptSource::Module) {  // a module script added by script: runs as soon as it is loaded
            bool external = src && !src->empty();
            std::string code = external ? std::string() : text_content(sc);
            if ((!external && (src || trim(code).empty())) || !startedScripts.insert(sc).second) return;
            Value args[3] = {wrap(sc), external ? vm.strv(utf8to16(resolve_url(doc.baseUrl, *src))) : Value::null(),
                             external ? Value::null() : vm.strv(utf8to16(code))};
            callPage("dynamic", args, 3);
            return;
        }
        if (kind == ScriptSource::ImportMap) {
            if (!src && startedScripts.insert(sc).second) registerImportMap(text_content(sc));
            return;
        }
        if (kind != ScriptSource::Classic || sc->attr("nomodule")) return;
        if (src && !src->empty()) {
            if (!startedScripts.insert(sc).second) return;
            std::string u, origin;
            FetchOpts o;
            if (!scriptFetch(sc, *src, u, origin, o)) return;
            startFetch(u, o, [this, sc, u, origin](FetchResult& r) { scriptFetched(sc, u, origin, r); }, "script");
        } else if (!src) {
            std::string code = text_content(sc);
            if (trim(code).empty() || !startedScripts.insert(sc).second) return;
            runCode(sc, code, url);
        }
    }
    // The request for a classic script's src (false: blocked, with its error event fired), and running what came
    bool scriptFetch(Node* sc, const std::string& src, std::string& u, std::string& origin, FetchOpts& o) {
        u = resolve_url(doc.baseUrl, src);
        if (url.rfind("https:", 0) == 0 && u.rfind("http:", 0) == 0) {
            client.consoleMessage(2, L"Blocked insecure script on a secure page: " + widen(u));
            fireSimple(sc, "error");
            return false;
        }
        o.purpose = FetchOpts::For::Other;
        o.referrer = url;
        o.firstPartySite = firstParty();
        Url page = Url::parse(url);
        origin = page.valid && page.special && !(sandbox & SB_Origin) ? page.origin() : "null";
        script_request(o, sc, origin);
        return true;
    }
    void scriptFetched(Node* sc, const std::string& u, const std::string& origin, FetchResult& r) {
        if (!r.error.empty() || r.status >= 400) {  // (why: its network error, or its status)
            client.consoleMessage(2, L"Could not load script " + widen(u) + L" (" + (r.error.empty() ? std::to_wstring(r.status) : widen(r.error)) + L")");
            fireSimple(sc, "error");
            return;
        }
        runCode(sc, bytes_to_utf8(r.body, r.contentType), u, 1, 1, script_errors_muted(sc, u, r.finalUrl, origin));
        fireSimple(sc, "load");
    }
    // error, status, statusText, final URL, response headers, body
    void netResult(FetchResult& r, bool binary, Value out[6]) {
        std::string statusText, headers;
        splitHead(r.rawHeaders, r.contentType, statusText, headers);
        out[0] = r.error.empty() ? Value::null() : vm.strv(utf8to16(r.error));
        out[1] = Value::i32(r.status);
        out[2] = vm.strv(utf8to16(statusText));
        out[3] = vm.strv(utf8to16(r.finalUrl));
        out[4] = vm.strv(utf8to16(headers));
        if (binary) {
            JSArrayBuffer* b = vm.alloc<JSArrayBuffer>();
            b->proto = vm.arrayBufferProto;
            b->bytes.assign(r.body.begin(), r.body.end());
            out[5] = Value::cell(b);
        } else
            out[5] = vm.strv(utf8to16(bytes_to_utf8(r.body, r.contentType)));
    }
    // innerHTML's setter (HTML 8.4.1): the HTML fragment parsing algorithm with the element as its context
    void setInner(Node* el, const std::string& html) {
        std::vector<std::unique_ptr<Node>> made = parse_fragment(html, el->isShadowRoot() && el->parent ? el->parent : el, doc.quirks);
        bool sheets = holdsSheet(el);  // what goes and what comes
        for (auto& k : made) sheets = sheets || holdsSheet(k.get());
        bool inert = el->content != nullptr;
        if (inert) el = el->content.get();  // a template: the markup becomes its contents, which belong to no page
        // elements made from markup are upgraded once the operation is over, wherever they end up: they are noted
        // as they are made, before anything is taken out (HTML 13.2.6.1, an element for a token of a fragment)
        if (ceHook.isObject() && !inert && nodeDocument(el) == doc.root.get())
            for (auto& k : made) {
                if (k->type == Node::T::Element && maybeCustom(k.get())) enqueueReaction({k.get(), 3});
                eachElementOf(k.get(), [&](Node* e) {
                    if (maybeCustom(e)) enqueueReaction({e, 3});
                });
            }
        std::vector<Node*> gone;
        clearChildren(el, &gone);
        for (auto& k : made) {
            k->parent = el;
            std::vector<Node*> inert;  // scripts that arrive through innerHTML never run
            collectScripts(k.get(), inert);
            for (Node* sc : inert) startedScripts.insert(sc);
            el->kids.push_back(std::move(k));
        }
        reindex(el);
        changed(sheets ? nullptr : el);
        bool isConnected = connected(el);
        std::vector<Node*> came;
        for (auto& k : el->kids) came.push_back(k.get());
        if (!gone.empty() || !came.empty()) record("childList", el, came, gone, nullptr, nullptr, nullptr, nullptr);  // (one record: replace all)
        for (auto& k : el->kids)
            if (isConnected) noteTree(k.get(), true);
    }
    // ---- document.write() and document.open() (HTML 8.4)
    // The parser a script feeds: a script-created one (document.open()), or the document's own continued at the
    // page script running now (writingScript), for what that script writes. The document is parsed whole before
    // its scripts run, so what a page script writes goes right after it, and the scripts in that run before the
    // page's next one.
    std::unique_ptr<ScriptParser> writeParser;
    bool writeParserOpened = false;   // (script-created: until its end, its insertion point is the end of its input)
    Node* writingScript = nullptr;    // the page's parser-inserted script running now
    int parserScriptNesting = 0;      // the parser's script nesting level (HTML 13.2.1)
    Node* blockingScript = nullptr;   // the pending parsing-blocking script (HTML 8.1.?: a classic one with src)
    int ignoreDestructiveWrites = 0;  // above zero while an external script runs
    bool parserResumeDue = false;
    struct WriteSink final : ParseSink {
        Impl& im;
        explicit WriteSink(Impl& i) : im(i) {}
        void inserted(Node* parent, size_t index) override { im.parsedInsert(parent, index); }
        void removing(Node* parent, size_t index) override { im.parsedRemove(parent, index); }
        void textAppended(Node* text) override { im.changed(text->parent && im.holdsSheet(text->parent) ? nullptr : text->parent); }
        void attributeAdded(Node* el, const std::string& name, const std::string& value) override { im.changeAttribute(el, name, &value); }
        void detached(std::unique_ptr<Node> n) override { im.adopt(std::move(n)); }
    } writeSink{*this};
    // What the parser put into the tree, kept up with as a script's own insertion is; its scripts are the parser's
    // to run (when their end tags come)
    void parsedInsert(Node* parent, size_t index) {
        Node* child = parent->kids[index].get();
        prepare_subtree(child);
        reindex(parent);
        if (!connected(parent)) return;  // (a template's contents)
        rangeChange(0, parent, nullptr, (int)index);
        if (holdsSheet(child) || holdsSheet(parent)) changed();
        else childrenChanged(parent, child);
        record("childList", parent, child, nullptr, nullptr, index > 0 ? parent->kids[index - 1].get() : nullptr,
               index + 1 < parent->kids.size() ? parent->kids[index + 1].get() : nullptr);
        std::vector<Node*> scripts;
        collectScripts(child, scripts);
        for (Node* sc : scripts) startedScripts.insert(sc);
        noteTree(child, true);
    }
    void parsedRemove(Node* parent, size_t index) {
        Node* n = parent->kids[index].get();
        if (!connected(parent)) return;
        rangeChange(1, n, parent, (int)index);
        record("childList", parent, nullptr, n, nullptr, index > 0 ? parent->kids[index - 1].get() : nullptr,
               index + 1 < parent->kids.size() ? parent->kids[index + 1].get() : nullptr);
        if (holdsSheet(n)) changed();
        else childrenChanged(parent, nullptr);
        noteTree(n, false);
    }
    void refreshDocumentParts() {  // (the document's html, head and body elements and its title, as the parser made them)
        std::string title = documentTitle(doc.root.get());
        if (title != doc.title) {
            doc.title = std::move(title);
            client.titleChanged();
        }
        doc.html = doc.head = doc.body = nullptr;
        for (auto& k : doc.root->kids)
            if (k->type == Node::T::Element) {
                doc.html = k.get();
                break;
            }
        if (doc.html)
            for (auto& k : doc.html->kids) {
                if (!doc.head && k->is("head")) doc.head = k.get();
                if (!doc.body && (k->is("body") || k->is("frameset"))) doc.body = k.get();
            }
    }
    bool insertionPointDefined() const { return writingScript || parserScriptNesting > 0 || (writeParser && writeParserOpened); }
    // HTML 8.4.3, document.write(): without an insertion point (no parser, or one that is through), the document is
    // opened anew, unless it is unloading or an external script is running; with one, the text goes there and is
    // parsed unless a script it must wait for is pending
    void documentWrite(const std::string& text) {
        if (dead) return;
        if (!insertionPointDefined()) {
            if (terminating > 0 || ignoreDestructiveWrites > 0) return;
            documentOpen();
        }
        if (!writeParser) writeParser = std::make_unique<ScriptParser>(doc, writeSink, writingScript);
        writeParser->write(text);
        if (!blockingScript) pumpParser(true);
    }
    // HTML 8.4.2, the document open steps: a no-op while the parser runs a script or the document unloads; else the
    // document's nodes and the window lose their listeners, the nodes go, and a script-created parser comes, in
    // no-quirks mode, with the document loading again
    void documentOpen() {
        if (writingScript || parserScriptNesting > 0 || terminating > 0) return;
        treeMayChange();
        std::vector<Node*> st{doc.root.get()};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            listeners.erase(n);
            handlers.erase(n);
            for (auto& k : n->kids) st.push_back(k.get());
            if (n->shadow) st.push_back(n->shadow.get());
        }
        listeners.erase(this);
        handlers.erase(this);
        blockingScript = nullptr;
        writeParser.reset();
        clearChildren(doc.root.get());
        doc.html = doc.head = doc.body = nullptr;
        doc.quirks = false;
        changed();
        writeParser = std::make_unique<ScriptParser>(doc, writeSink);
        writeParserOpened = true;
        readyState = "loading";
    }
    // HTML 8.4.2, close(): the end of a script-created parser's input
    void documentClose() {
        if (!writeParser || !writeParserOpened) return;
        writeParser->close();
        if (!blockingScript) pumpParser(true);
    }
    // Parses what the parser has, running the scripts whose end tags come. A classic script with src (not async
    // or defer) is waited for: the parser stops until it is fetched and has run, which a script that wrote it
    // (fromScript) leaves to the parser's own turn, once that script is over (HTML 13.2.6.4.8).
    void pumpParser(bool fromScript) {
        while (writeParser) {
            Node* sc = nullptr;
            ScriptParser::Stop stop = writeParser->run(&sc);
            if (writeParserOpened) refreshDocumentParts();
            if (stop == ScriptParser::Stop::Pause) return;
            if (stop == ScriptParser::Stop::Eof) return writtenDocumentEnd();
            runParserScript(sc);
            if (blockingScript) {
                if (fromScript || parserScriptNesting > 0) return queueParserResume();
                runBlockingScripts();
            }
        }
    }
    // A script the parser came to the end tag of: run now (inline), started as one a script inserted is (async or
    // defer, which is read as async here, or a module), or the pending parsing-blocking one. While it runs, what
    // it writes goes just after its end tag.
    void runParserScript(Node* sc) {
        size_t old = writeParser->insertionPoint();
        writeParser->setInsertionPoint(writeParser->position());
        ++parserScriptNesting;
        startedScripts.erase(sc);
        const std::string* src = sc->attr("src");
        if (scriptKind(sc) == ScriptSource::Classic && !sc->attr("nomodule") && src && !src->empty() && !sc->attr("async") && !sc->attr("defer")) {
            startedScripts.insert(sc);
            blockingScript = sc;
        } else
            startScript(sc);
        --parserScriptNesting;
        if (writeParser) writeParser->setInsertionPoint(old);
    }
    void runBlockingScripts() {
        while (blockingScript && writeParser && !dead) {
            Node* sc = blockingScript;
            blockingScript = nullptr;
            size_t old = writeParser->insertionPoint();
            writeParser->setInsertionPoint(writeParser->position());
            ++parserScriptNesting;
            std::string u, origin;
            FetchOpts o;
            if (connected(sc) && scriptFetch(sc, *sc->attr("src"), u, origin, o)) {
                uint64_t start = GetTickCount64();
                FetchResult r = fetch(u, o);  // (the parser waits for it)
                if (uint64_t d = vm.deadlineTick) vm.deadlineTick = d + (GetTickCount64() - start);  // (not the page's time)
                reportResource(net_entry(u, r, "", "script", originText, !o.corsOrigin.empty()));
                scriptFetched(sc, u, origin, r);
            }
            --parserScriptNesting;
            if (writeParser) writeParser->setInsertionPoint(old);
        }
    }
    // A task that goes on with a script-created parser a script left waiting for a script (a page script's own goes
    // on once that script is over)
    void queueParserResume() {
        if (parserResumeDue || !writeParserOpened) return;
        parserResumeDue = true;
        Timer t;
        t.id = nextTimer++;
        t.due = now_ms();
        t.fn = Value::cell(vm.newNative(resumeWriteParserFn, "", 0));
        timers.push_back(std::move(t));
        client.wake(0);
    }
    // The end of a script-created parser (HTML 13.2.7, the end): its document is interactive with
    // DOMContentLoaded, then complete with the window's load event. The parser continued at a page script just
    // ends with what that script wrote.
    void writtenDocumentEnd() {
        bool opened = writeParserOpened, quirks = writeParser->quirks();
        writeParser.reset();
        writeParserOpened = false;
        if (!opened) return;
        refreshDocumentParts();
        doc.quirks = quirks;
        changed();
        auto fireAt = [&](Node* target, const char* type, bool bubbles) {
            try {
                fire(target, makeEvent(type, bubbles, false), target == nullptr);
            } catch (JSThrow&) {
                reportError();
            }
        };
        readyState = "interactive";
        fireAt(docNode(), "readystatechange", false);
        fireAt(docNode(), "DOMContentLoaded", true);
        readyState = "complete";
        fireAt(docNode(), "readystatechange", false);
        fireAt(nullptr, "load", false);
    }
    void setText(Node* n, const std::string& text) {
        bool sheets = n->type == Node::T::Element && holdsSheet(n);
        std::string was;
        std::vector<Node*> goneKids;
        if (n->type == Node::T::Text || n->type == Node::T::Comment) {
            rangeChange(2, n, nullptr, 0);
            was = std::move(n->text);
            n->text = text;
        } else if (n->type == Node::T::Element) {
            clearChildren(n, &goneKids);
            if (!text.empty()) {
                auto t = std::make_unique<Node>();
                t->type = Node::T::Text;
                t->text = text;
                n->append(std::move(t));
            }
        }
        changed(sheets ? nullptr : n);
        if (n->type != Node::T::Element) record("characterData", n, nullptr, nullptr, nullptr, nullptr, nullptr, &was);
        else if (!n->kids.empty() || !goneKids.empty())  // (one record: replace all, with the text it holds now)
            record("childList", n, n->kids.empty() ? std::vector<Node*>{} : std::vector<Node*>{n->kids.back().get()}, goneKids, nullptr, nullptr, nullptr, nullptr);
    }
    Node* clone(const Node* src, bool deep) {
        auto n = std::make_unique<Node>();
        n->type = src->type == Node::T::Document ? Node::T::Element : src->type;
        n->name = src->name;
        n->text = src->text;
        n->id = src->id;
        if (src->nsInfo) n->nsInfo = std::make_unique<NamespaceInfo>(*src->nsInfo);
        n->attrs = src->attrs;
        n->classes = src->classes;
        n->ns = src->ns;
        // the cloning steps of inputs and textareas (HTML 4.10.5, 4.10.11): their value, checkedness and flags
        if (src->control && (src->is("input") || src->is("textarea"))) n->control = std::make_unique<ControlState>(*src->control);
        Node* raw = adopt(std::move(n));
        if (ceHook.isObject() && maybeCustom(raw)) enqueueReaction({raw, 3});
        if (src->content) raw->content = deep ? take(clone(src->content.get(), true)) : fragment();
        if (deep)
            for (auto& k : src->kids) {
                Node* c = clone(k.get(), true);
                std::unique_ptr<Node> u = take(c);
                u->parent = raw;
                raw->kids.push_back(std::move(u));
            }
        reindex(raw);
        return raw;
    }

    // ---- selectors
    const std::vector<Selector>& selectors(const std::string& text) {
        auto it = selectorCache.find(text);
        if (it != selectorCache.end()) return it->second;
        if (selectorCache.size() > 600) selectorCache.clear();
        std::vector<Selector> out;
        bool bad = false;
        size_t start = 0;
        int nest = 0;
        char quote = 0;
        for (size_t i = 0; i <= text.size(); ++i) {
            char c = i < text.size() ? text[i] : ',';
            if (quote && i < text.size()) {
                if (c == quote) quote = 0;
                continue;
            }
            if (c == '"' || c == '\'') quote = c;
            else if (c == '(' || c == '[') ++nest;
            else if (c == ')' || c == ']') --nest;
            else if (c == ',' && (nest <= 0 || i == text.size())) {
                std::string_view part = trim(std::string_view(text).substr(start, i - start));
                Selector s;
                if (!part.empty() && selector_parse(part, s)) out.push_back(std::move(s));
                else bad = true;
                start = i + 1;
            }
        }
        if (bad) vm.throwError(Err::SyntaxError, "'%s' is not a valid selector", text.c_str());
        return selectorCache.emplace(text, std::move(out)).first->second;
    }
    static bool matches(const std::vector<Selector>& sels, const Node* e) {
        for (auto& s : sels)
            if (selector_matches(s, e)) return true;
        return false;
    }

    // The document's current session history entry changed without a load (HTML 7.4.6.2, update document for
    // history step application): popstate at once, and hashchange in a task of its own when the fragment changed.
    void sessionEntryChanged(const std::string& oldUrl, const char* type) {
        url = session[sessionAt].url;
        navHook("changed", {vm.strv(utf8to16(type))});
        if (Url::parse(oldUrl).fragment != Url::parse(url).fragment) {
            hashChanges.push_back({oldUrl, url});
            client.wake(0);
        }
        Value ev = makeEvent("popstate", false, false);
        ((JSHost*)ev.asObject())->slotA = session[sessionAt].state;
        fire(nullptr, ev);
    }

    // ---- events
    // The form submission algorithm's first steps (HTML 4.10.21.3), short of submitting: unless the form has
    // novalidate or the submitter formnovalidate, its controls are validated, and then the submit event fires.
    // False when they are not all valid or a listener canceled it.
    bool submitSteps(Node* form, Node* submitter) {
        form_user_validity(form);  // (a submission was tried: its controls show :user-valid or :user-invalid)
        doc.restyleAll = true;
        if (sandbox & SB_Forms) {  // (step 4: before the submit event)
            const std::string* action = form->attr("action");
            std::string to = action ? resolve_url(doc.baseUrl, *action) : url;
            client.consoleMessage(3, L"Blocked form submission to '" + std::wstring(to.begin(), to.end()) +
                                         L"' because the form's frame is sandboxed and the 'allow-forms' permission is not set.");
            return false;
        }
        bool skip = form->attr("novalidate") || (submitter && submitter->attr("formnovalidate"));
        if (!skip && vm.isCallable(validityHook)) {
            Value arg = wrap(form);
            if (!vm.toBool(vm.call(validityHook, Value::undef(), &arg, 1))) return false;
        }
        if (!fire(form, submitEvent(submitter))) return false;
        // the dialog method: the form's dialog closes with the submitter's value, and nothing is submitted
        const std::string* method = submitter && submitter->attr("formmethod") ? submitter->attr("formmethod") : form->attr("method");
        if (method && lower(*method) == "dialog") {
            Node* dialog = form->parent;
            while (dialog && !dialog->is("dialog")) dialog = dialog->parent;
            Value hook = overlayHooks.isObject() ? vm.get(overlayHooks, "closeDialog") : Value::undef();
            if (dialog && vm.isCallable(hook)) {
                const std::string* v = submitter && !(submitter->is("input") && input_type(submitter) == "image") ? submitter->attr("value") : nullptr;
                Value args[2] = {wrap(dialog), v ? val8(*v) : Value::null()};
                vm.call(hook, Value::undef(), args, 2);
            }
            return false;
        }
        return true;
    }
    Value submitEvent(Node* submitter) {  // a SubmitEvent for `submit`, with the button that submitted, or null
        Value ev = makeEvent("submit", true, true);
        ((JSHost*)ev.asObject())->slotA = submitter ? wrap(submitter) : Value::null();
        return ev;
    }
    // The interface of an event that the browser itself fires, from its type (UI Events 3, Pointer Events, HTML).
    JSObject* eventProtoFor(const std::string& type) {
        static const std::pair<const char*, const char*> kinds[] = {
            {"click", "PointerEvent"},      {"auxclick", "PointerEvent"},   {"contextmenu", "PointerEvent"}, {"dblclick", "MouseEvent"},
            {"mousedown", "MouseEvent"},    {"mouseup", "MouseEvent"},      {"mousemove", "MouseEvent"},     {"mouseover", "MouseEvent"},
            {"mouseout", "MouseEvent"},     {"mouseenter", "MouseEvent"},   {"mouseleave", "MouseEvent"},    {"wheel", "WheelEvent"},
            {"keydown", "KeyboardEvent"},   {"keyup", "KeyboardEvent"},     {"keypress", "KeyboardEvent"},   {"input", "InputEvent"},
            {"beforeinput", "InputEvent"},  {"focus", "FocusEvent"},        {"blur", "FocusEvent"},          {"focusin", "FocusEvent"},
            {"focusout", "FocusEvent"},     {"popstate", "PopStateEvent"},  {"hashchange", "HashChangeEvent"}, {"submit", "SubmitEvent"},
            {"pageshow", "PageTransitionEvent"}, {"pagehide", "PageTransitionEvent"}, {"beforeunload", "BeforeUnloadEvent"},
        };
        for (auto& [name, kind] : kinds)
            if (type == name)
                if (auto it = eventProtos.find(kind); it != eventProtos.end()) return it->second;
        return eventProto;
    }
    Value makeEvent(const std::string& type, bool bubbles, bool cancelable) {
        JSHost* e = vm.alloc<JSHost>();
        e->hostKind = HK_Event;
        e->proto = eventProtoFor(type);
        vm.def(e, "type", vm.strv(utf8to16(type)), PF_ALL);
        vm.def(e, "bubbles", Value::boolean(bubbles), PF_ALL);
        vm.def(e, "cancelable", Value::boolean(cancelable), PF_ALL);
        vm.def(e, "timeStamp", Value::num(now_ms() - startMs), PF_ALL);
        // isTrusted, [LegacyUnforgeable] (DOM 2.2; WebIDL 3.7.7): an own accessor that cannot be changed, its getter
        // made for each event, reading what the event is (flagD; the browser's own events are trusted)
        e->flagD = true;
        vm.defineAccessor(e, PropKey::of(vm.atom("isTrusted")), V(vm.newNative(eventIsTrustedGet, "get isTrusted", 0)), Value::undef(), PF_E);
        vm.def(e, "composed", Value::boolean(true), PF_ALL);
        vm.def(e, "eventPhase", Value::i32(0), PF_ALL);
        vm.def(e, "target", Value::null(), PF_ALL);
        vm.def(e, "currentTarget", Value::null(), PF_ALL);
        return V(e);
    }
    void callListener(Value fn, Value thisv, Value ev) {
        try {
            if (vm.isCallable(fn)) {
                vm.call(fn, thisv, &ev, 1);
            } else if (fn.isObject()) {
                Value h = vm.get(fn, "handleEvent");
                if (vm.isCallable(h)) vm.call(h, fn, &ev, 1);
            }
        } catch (JSThrow&) {
            reportError();
        }
    }
    // The window's handlers that <body> and <frameset> attributes set (WindowEventHandlers, HTML 8.1.8.2)
    static bool windowForwarded(const std::string& name) {
        static const char* const names[] = {"onafterprint", "onbeforeprint", "onbeforeunload", "onhashchange", "onlanguagechange",
                                            "onmessage", "onmessageerror", "onoffline", "ononline", "onpagehide", "onpagereveal",
                                            "onpageshow", "onpageswap", "onpopstate", "onrejectionhandled", "onstorage",
                                            "onunhandledrejection", "onunload", "onblur", "onerror", "onfocus", "onload",
                                            "onresize", "onscroll"};
        for (const char* n : names)
            if (name == n) return true;
        return false;
    }
    // The handler of an event target (HTML 8.1.8.1, "getting the current value of the event handler"): what a
    // script set, or else the content attribute compiled (once for each value it has); null when there is none
    Value handlerValue(const void* key, const std::string& name) {
        auto& slot = handlers[key];
        auto it = slot.find(name);
        if (it != slot.end() && !it->second.fromAttr) return it->second.fn;
        const Node* n = key == this ? (windowForwarded(name) ? doc.body : nullptr) : (const Node*)key;
        const std::string* code = n && n->type == Node::T::Element ? n->attr(name) : nullptr;
        if (!code || (sandbox & SB_Scripts)) return Value::null();  // (with scripting disabled, it is not compiled)
        if (it != slot.end() && it->second.code == *code) return it->second.fn;
        Value f = Value::null();
        try {
            f = vm.compileFunction(u"event", utf8to16(*code), name);
        } catch (JSThrow&) {
            reportError();
        }
        slot[name] = Handler{f, *code, true};
        return f;
    }
    Value handlerFor(const void* key, Value, const std::string& type) { return handlerValue(key, "on" + type); }
    bool isEventOf(JSObject* e, const char* kind) {  // whether the event implements that interface
        auto it = eventProtos.find(kind);
        for (JSObject* p = e->proto; p && it != eventProtos.end(); p = p->proto)
            if (p == it->second) return true;
        return false;
    }
    // (documentTarget: an event at the window with the legacy target override flag, DOM 2.9: its target is the document)
    bool fire(Node* target, Value ev, bool documentTarget = false) {
        JSHost* e = (JSHost*)ev.asObject();
        std::string type = utf16to8(vm.toStr16(vm.get(ev, "type")));
        bool bubbles = vm.toBool(vm.get(ev, "bubbles"));
        Value window = V(vm.global), targetV = target ? wrap(target) : documentTarget ? wrap(docNode()) : window;
        vm.set(ev, "target", targetV);
        vm.set(ev, "srcElement", targetV);
        std::vector<Node*> path;
        bool composed = vm.toBool(vm.get(ev, "composed"));
        for (Node* n = target; n; n = n->parent) {
            path.push_back(n);
            if (n->isShadowRoot() && !composed) break;  // the event stays inside its shadow tree
        }
        // the event goes on from the document to the window, except a load event (DOM 4.5: a document's "get the
        // parent" is null for load), so that a picture's load does not look like the page's to window listeners
        bool leaves = !path.empty() && !path.back()->parent && path.back()->type == Node::T::Document && type != "load";
        e->flagA = e->flagB = false;
        // What a listener on `at` (null: the window) sees as the target: the target itself, or the host of the
        // outermost shadow tree around it that `at` is not inside of (DOM 2.5, retargeting).
        auto seenFrom = [&](Node* at) {
            Node* t = target;
            while (t) {
                Node* root = shadow_root_of(t);
                if (!root) break;
                bool inside = false;
                for (Node* a = at; a && !inside; a = a->parent) inside = a == root;
                if (inside) break;
                t = root->parent;
            }
            return t;
        };
        auto run = [&](const void* key, Value cur, int phase) {
            if (e->flagA) return;
            // (DOM 2.10, inner invoke: the event is the window's current event while the listeners of this target run,
            // unless the target is a node in a shadow tree; the one before comes back after them)
            struct CurrentEvent {
                Value& slot;
                Value before;
                ~CurrentEvent() { slot = before; }
            } current{currentEvent, currentEvent};
            const Node* at = key == (const void*)this ? nullptr : (const Node*)key;
            currentEvent = at && (at->isShadowRoot() || shadow_root_of(at)) ? Value::undef() : ev;
            if (g_shadowRoots && target) {
                Value seen = wrap(seenFrom(key == (const void*)this ? nullptr : (Node*)key));
                vm.set(ev, "target", seen);
                vm.set(ev, "srcElement", seen);
            }
            vm.set(ev, "currentTarget", cur);
            vm.set(ev, "eventPhase", Value::i32(phase));
            auto callHandler = [&] {
                Value h = handlerFor(key, cur, type);
                if (vm.isCallable(h)) {
                    try {
                        // (HTML 8.1.8.1: an ErrorEvent named error at the global object is given to its handler as
                        // the event's message, filename, lineno, colno and error, and true given back cancels it)
                        bool specialError = type == "error" && key == (const void*)this && isEventOf(e, "ErrorEvent");
                        std::vector<Value> args{ev};
                        RootScope keepArgs(vm, args);
                        if (specialError) {
                            args.clear();
                            for (const char* name : {"message", "filename", "lineno", "colno", "error"}) args.push_back(vm.get(ev, name));
                        }
                        Value r = vm.call(h, cur, args.data(), (int)args.size());
                        if (specialError) {
                            if (r.isTrue()) e->flagC = true;
                        } else if (type == "beforeunload" && isEventOf(e, "BeforeUnloadEvent")) {
                            // (HTML 8.1.8.1, the event handler processing algorithm: a value given back, but null
                            // or undefined, cancels it and is its returnValue when that is still empty)
                            if (!r.isUndef() && !r.isNull()) {
                                e->flagC = true;
                                if (vm.toStr16(vm.get(ev, "returnValue")).empty()) vm.set(ev, "returnValue", V(vm.toString(r)));
                            }
                        } else if (r.isBool() && !r.isTrue()) e->flagC = true;
                    } catch (JSThrow&) {
                        reportError();
                    }
                }
            };
            auto it = listeners.find(key);
            bool placed = it != listeners.end() && std::any_of(it->second.begin(), it->second.end(), [&](const Listener& l) { return l.handler && l.type == type; });
            if (phase != 1 && !placed) callHandler();  // (one from the page's markup, there before any listener)
            if (it == listeners.end()) return;
            std::vector<Value> fns;
            RootScope keep(vm, fns);
            std::vector<Listener> snapshot = it->second;
            for (auto& l : snapshot) fns.push_back(l.fn);
            for (auto& l : snapshot) {
                if (l.type != type || (phase == 1 && !l.capture) || (phase == 3 && l.capture)) continue;
                if (l.handler) callHandler();
                else {
                    if (l.once) removeListener(key, l.type, l.fn, l.capture);
                    callListener(l.fn, cur, ev);
                }
                if (e->flagB) break;
            }
        };
        if (target && leaves) run(this, window, 1);
        for (size_t i = path.size(); i-- > 1;) run(path[i], wrap(path[i]), 1);
        run(target ? (const void*)target : (const void*)this, target ? targetV : window, 2);
        if (bubbles && target) {
            for (size_t i = 1; i < path.size(); ++i) run(path[i], wrap(path[i]), 3);
            if (leaves) run(this, window, 3);
        }
        vm.set(ev, "currentTarget", Value::null());
        vm.set(ev, "eventPhase", Value::i32(0));
        return !e->flagC;
    }
    void removeListener(const void* key, const std::string& type, Value fn, bool capture) {
        auto it = listeners.find(key);
        if (it == listeners.end()) return;
        auto& v = it->second;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].type == type && v[i].fn == fn && v[i].capture == capture && !v[i].handler) {
                v.erase(v.begin() + i);
                return;
            }
    }
    // An event handler set or set to null (`on`): its place among the target's listeners (HTML 8.1.8.1, activate an
    // event handler, deactivate an event handler). `name` is the handler's, "onclick"; `first`: it was set before any
    // listener was added (by the page's markup, which gives a handler no place of its own here).
    void placeHandler(const void* key, const std::string& name, bool on, bool first = false) {
        std::string type = name.substr(2);
        auto& v = listeners[key];
        auto at = std::find_if(v.begin(), v.end(), [&](const Listener& l) { return l.handler && l.type == type; });
        if (on && at == v.end()) {
            Listener l;
            l.type = type;
            l.handler = true;
            v.insert(first ? v.begin() : v.end(), l);
        } else if (!on && at != v.end())
            v.erase(at);
    }

    void setup();

    // What the WebGL contexts ask of the page (webgl.h)
    struct Canvases : CanvasHost, MediaHost {
        Impl& im;
        explicit Canvases(Impl& i) : im(i) {}
        Node* nodeOf(Value v) override;
        void mediaFrame(Node* video, int w, int h, std::vector<uint8_t>&& bgra) override { im.client.canvasPainted(video, w, h, std::move(bgra)); }
        void wakeSoon(double ms) override { im.client.wake(ms); }
        std::function<void()> threadWake() override { return im.client.threadWake(); }
        Value wrapNode(Node* n) override { return im.wrap(n); }
        int imagePixels(Node* source, int& w, int& h, std::vector<uint8_t>& rgba) override {
            if (source->name == "canvas") {
                bool clean = true;
                if (canvas2d_pixels(im.vm, source, w, h, rgba, clean)) return w && h ? (clean ? 1 : 2) : 0;
                return webgl_canvas_pixels(im.vm, source, w, h, rgba) ? 1 : 0;
            }
            return source->name == "img" ? im.client.imagePixels(source, w, h, rgba) : 0;
        }
        int imageBGRA(Node* img, int& w, int& h, const uint8_t*& bgra, int& id) override {
            return img->name == "img" ? im.client.imageBGRA(img, w, h, bgra, id) : 0;
        }
        [[noreturn]] void securityError(const char* message) override;
        void canvasPresented(Node* canvas, int w, int h, std::vector<uint8_t>&& bgra) override {
            im.client.canvasPainted(canvas, w, h, std::move(bgra));
        }
    } canvases{*this};
};

namespace {

using Impl = ScriptHost::Impl;

// Every entry from the browser into page script goes through one of these: it arms the time limit, and when
// the outermost one ends it runs promise callbacks and gives the garbage collector a chance.
Node* toNode(Value v);
// How long a task's scripts may run: 8 seconds; TB_SCRIPT_DEADLINE_MS (a debugging aid) gives slowed-down runs more
static uint64_t scriptTimeLimit() {
    static const uint64_t limit = getenv("TB_SCRIPT_DEADLINE_MS") ? std::max(1000ull, strtoull(getenv("TB_SCRIPT_DEADLINE_MS"), nullptr, 10)) : 8000;
    return limit;
}
struct Entry {
    Impl& im;
    RealmScope realmScope;  // a task of this page's runs in its realm
    // A same-origin frame's document shares the engine, and so the event loop, with its parent's: a task of the
    // frame's entered inside the parent's script (focus moved into the frame, say) is part of that script's task.
    // Only the engine's outermost task arms the time limit and, when it ends, performs the microtask checkpoint
    // (HTML 8.1.7.3: not while a script is running) and the rest; the page's own outermost one stops the page if the
    // limit was hit.
    explicit Entry(Impl& i) : im(i), realmScope(i.vm, i.realm, true) {
        ++im.depth;
        if (im.vm.taskDepth++ == 0) {
            im.vm.deadlineTick = GetTickCount64() + scriptTimeLimit();
            im.vm.taskStart = GetTickCount64();
            advance_animation_clock();  // (a task: its animations' time stays this through it)
        }
    }
    ~Entry() {
        if (im.vm.taskDepth == 1) endTask();  // (while it is still the task: what its microtasks start is part of it)
        --im.vm.taskDepth;
        if (--im.depth == 0 && im.vm.terminated && !im.dead) {
            im.dead = true;
            im.timers.clear();
            im.client.consoleMessage(3, L"Scripts on this page were stopped: one of them ran for more than 8 seconds.");
        }
        if (im.vm.taskDepth == 0 && im.vm.gc.shouldCollect()) im.vm.gc.collect();
    }
    void endTask() {
        im.vm.runMicrotasks();
        // TB_SLOW_TASK_MS (a debugging aid): tasks that took at least this long are named in the console
        static const uint64_t slow = getenv("TB_SLOW_TASK_MS") ? strtoull(getenv("TB_SLOW_TASK_MS"), nullptr, 10) : 0;
        if (slow && GetTickCount64() - im.vm.taskStart >= slow) {
            Node* n = toNode(im.currentScript);
            const std::string* src = n ? n->attr("src") : nullptr;
            std::string what = src ? *src : n ? "an inline script" : "a callback";
            im.client.consoleMessage(1, L"slow task: " + std::to_wstring(GetTickCount64() - im.vm.taskStart) + L" ms, " + std::wstring(what.begin(), what.end()));
            if (!im.vm.profileHits.empty()) {  // TB_PROFILE: where its time went, most samples first
                std::vector<std::pair<std::u16string, uint32_t>> hits(im.vm.profileHits.begin(), im.vm.profileHits.end());
                std::sort(hits.begin(), hits.end(), [](auto& a, auto& b) { return a.second > b.second; });
                std::u16string out = u"profile (1 ms samples):";
                for (size_t k = 0; k < hits.size() && k < 30; ++k) out += u"\n  " + utf8to16(std::to_string(hits[k].second)) + u"  " + hits[k].first;
                im.client.consoleMessage(1, std::wstring(out.begin(), out.end()));
            }
            if (!im.vm.nativeTime.empty()) {  // TB_PROFILE: the natives that took longest, and the collector
                std::vector<std::pair<std::u16string, std::pair<double, uint32_t>>> t(im.vm.nativeTime.begin(), im.vm.nativeTime.end());
                std::sort(t.begin(), t.end(), [](auto& a, auto& b) { return a.second.first > b.second.first; });
                std::string out = "native time (ms, calls), collector " + std::to_string((int)im.vm.gcTime) + " ms:";
                for (size_t k = 0; k < t.size() && k < 25; ++k)
                    out += std::string(1, (char)10) + "  " + std::to_string((int)t[k].second.first) + "  " + std::to_string(t[k].second.second) + "  " +
                           utf16to8(t[k].first);
                im.client.consoleMessage(1, std::wstring(out.begin(), out.end()));
            }
        }
        if (slow && GetTickCount64() - im.vm.taskStart >= slow) {  // TB_NATIVE_PROFILE: where the browser's own code spent it
            std::string p = profiler_take();
            if (!p.empty()) im.client.consoleMessage(1, L"native profile: " + std::wstring(p.begin(), p.end()));
        } else
            profiler_reset();
        im.vm.profileHits.clear();
        im.vm.nativeTime.clear();
        im.vm.gcTime = 0;
        canvas2d_present(im.vm);  // what the script drew is shown once it has returned
        webgl_present(im.vm);
        im.vm.deadlineTick = 0;
    }
};

Impl& I(Vm& vm) {
    if (!vm.hostData) vm.throwError(Err::TypeError, "The document of this window is gone");
    return *(Impl*)vm.hostData;
}
JSFN(resumeWriteParserFn) {
    Impl& im = I(ci.vm);
    im.parserResumeDue = false;
    if (im.writeParser && im.blockingScript) {
        im.runBlockingScripts();
        im.pumpParser(false);
    }
    return Value::undef();
}


// Brings styles and boxes up to date for a script that reads them, with the sheets it changed
void layoutForScript(Impl& im) {
    if (im.sheetsDirty && im.vm.isCallable(im.sheetHook)) {
        im.sheetsDirty = false;
        im.vm.call(im.sheetHook, Value::undef(), nullptr, 0);
    }
    im.client.ensureLayout();
}
std::string str8(Vm& vm, Value v) { return utf16to8(vm.toStr16(v)); }
Value val8(Vm& vm, std::string_view s) { return vm.strv(utf8to16(s)); }

[[noreturn]] void illegal(CallInfo& ci, const char* want) {
    std::string name = ci.callee && ci.callee->name ? utf16to8(ci.callee->name->s) : "method";
    ci.vm.throwError(Err::TypeError, "Illegal invocation: %s was called on %s, which is not %s", name.c_str(), utf16to8(ci.vm.inspect(ci.thisv, 0)).c_str(), want);
}
Node* toNode(Value v) {
    if (v.isObject() && v.asObject()->cls == Cls::Host) {
        JSHost* h = (JSHost*)v.asObject();
        if (h->hostKind == HK_Node) return (Node*)h->ptr;
    }
    return nullptr;
}
}  // namespace
Node* ScriptHost::Impl::Canvases::nodeOf(Value v) { return toNode(v); }
namespace {
Node* thisNode(CallInfo& ci) {
    Node* n = toNode(ci.thisv);
    if (!n) illegal(ci, "a node");
    return n;
}
Node* thisElem(CallInfo& ci) {
    Node* n = thisNode(ci);
    if (n->type != Node::T::Element) illegal(ci, "an element");
    return n;
}
Node* argNode(CallInfo& ci, int i, const char* what) {
    Node* n = toNode(ci.arg(i));
    if (!n) ci.vm.throwError(Err::TypeError, "%s: parameter %d is not a Node", what, i + 1);
    return n;
}
// Methods like append() take nodes or strings; strings become text nodes.
Node* nodeOrText(CallInfo& ci, Value v) {
    if (Node* n = toNode(v)) return n;
    return I(ci.vm).newText(str8(ci.vm, v));
}
JSHost* thisHost(CallInfo& ci, uint8_t kind) {
    if (ci.thisv.isObject() && ci.thisv.asObject()->cls == Cls::Host && ((JSHost*)ci.thisv.asObject())->hostKind == kind) return (JSHost*)ci.thisv.asObject();
    illegal(ci, "the right kind of object");
}

void setAttr(Node* n, const std::string& name, const std::string& value) {
    bool found = false;
    for (auto& a : n->attrs)
        if (a.first == name) {
            a.second = value;
            found = true;
            break;
        }
    if (!found) n->attrs.push_back({name, value});
    if (name == "id") {
        n->id = value;
    } else if (name == "class") {
        n->classes.clear();
        size_t i = 0;
        while (i < value.size()) {
            while (i < value.size() && isws(value[i])) ++i;
            size_t st = i;
            while (i < value.size() && !isws(value[i])) ++i;
            if (i > st) n->classes.push_back(value.substr(st, i - st));
        }
    }
}
void removeAttr(Node* n, const std::string& name) {
    for (size_t i = 0; i < n->attrs.size(); ++i)
        if (n->attrs[i].first == name) {
            n->attrs.erase(n->attrs.begin() + i);
            break;
        }
    if (name == "id") n->id.clear();
    if (name == "class") n->classes.clear();
}

// A DOM operation after which the reactions of custom elements run ([CEReactions], HTML 4.13.6)
template <NativeFn fn>
Value ce(CallInfo& ci) {
    std::vector<Value> keep(1);
    RootScope roots(ci.vm, keep);
    I(ci.vm).withReactions([&] { keep[0] = fn(ci); });
    return keep[0];
}
JSFN(processBackupQueue) {  // "process the backup element queue", a microtask
    Impl& im = I(ci.vm);
    im.invokeReactions(im.backupQueue);
    im.backupQueue.clear();
    im.backupQueued = false;
    return Value::undef();
}
JSFN(ceHookSet) {  // __ceHook(fn): the prelude's function for reactions; from now on they are noted
    I(ci.vm).ceHook = ci.arg(0);
    return Value::undef();
}
JSFN(isConstructorFn) { return Value::boolean(ci.vm.isConstructor(ci.arg(0))); }  // __isConstructor(value)
JSFN(ceObservedFn) {  // __ceObserved(name, attributes): a definition's observed attributes
    Vm& vm = ci.vm;
    auto& set = I(vm).observedAttributes[str8(vm, ci.arg(0))];
    Value list = ci.arg(1);
    int64_t length = list.isObject() ? (int64_t)vm.toNumber(vm.get(list, "length")) : 0;
    for (int64_t i = 0; i < length; ++i) set.insert(str8(vm, vm.get(list, PropKey::index((uint32_t)i))));
    return Value::undef();
}
JSFN(ceStateFn) {  // __ceState(element[, state]): reads or sets the custom element state
    Node* n = toNode(ci.arg(0));
    if (!n) return Value::i32(0);
    if (ci.argc > 1) {
        n->ceState = (uint8_t)ci.vm.toInt32(ci.args[1]);
        I(ci.vm).changed(n);  // :defined may match differently now
    }
    return Value::i32(n->ceState);
}
// __upgradeCandidates(root, name): the elements under root, shadow trees included and in shadow-including tree order,
// that wait for a custom element definition (state 0), of that local name when one is given (HTML 4.13.4, define())
JSFN(upgradeCandidatesFn) {
    Node* root = toNode(ci.arg(0));
    JSArray* out = ci.vm.newArray();
    if (!root) return V(out);
    bool any = ci.arg(1).isUndef();
    std::string name = any ? std::string() : str8(ci.vm, ci.arg(1));
    Impl& im = I(ci.vm);
    std::vector<Node*> stack;
    auto pushKids = [&](Node* n) { for (size_t i = n->kids.size(); i-- > 0;) stack.push_back(n->kids[i].get()); };
    pushKids(root);
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        if (n->type != Node::T::Element) continue;
        if (n->ceState == 0 && (any || n->name == name)) out->elems.push_back(im.wrap(n));
        pushKids(n);  // its children come after its shadow tree
        if (n->shadow) pushKids(n->shadow.get());
    }
    return V(out);
}
JSFN(htmlElementCtor) {  // [HTMLConstructor] (HTML 3.2.3): only a custom element's constructor gets through
    Impl& im = I(ci.vm);
    if (!ci.isConstruct() || ci.newTarget == V(ci.callee) || !im.ceHook.isObject()) ci.vm.throwError(Err::TypeError, "Illegal constructor");
    Value args[2] = {Value::i32(4), ci.newTarget};
    return ci.vm.call(im.ceHook, Value::undef(), args, 2);
}

template <class F>
void eachElement(Node* root, F&& fn) {  // document order, excluding root; fn returns false to stop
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
bool isConnected(const Node* n) {
    while (n->parent) n = n->parent;
    return n->type == Node::T::Document;
}
int indexInParent(const Node* n) {
    if (!n->parent) return -1;
    auto& k = n->parent->kids;
    for (size_t i = 0; i < k.size(); ++i)
        if (k[i].get() == n) return (int)i;
    return -1;
}
Node* sibling(const Node* n, int dir, bool elementsOnly) {
    int i = indexInParent(n);
    if (i < 0) return nullptr;
    auto& k = n->parent->kids;
    for (i += dir; i >= 0 && i < (int)k.size(); i += dir)
        if (!elementsOnly || k[i]->type == Node::T::Element) return k[i].get();
    return nullptr;
}
Node* edgeChild(const Node* n, bool last, bool elementsOnly) {
    auto& k = n->kids;
    for (size_t j = 0; j < k.size(); ++j) {
        Node* c = k[last ? k.size() - 1 - j : j].get();
        if (!elementsOnly || c->type == Node::T::Element) return c;
    }
    return nullptr;
}

bool isVoid(const std::string& n) {  // the void elements of serialization (HTML 13.3)
    static const char* v[] = {"area", "base", "basefont", "bgsound", "br", "col", "embed", "frame", "hr", "img", "input", "keygen",
                              "link", "meta", "param", "source", "track", "wbr"};
    for (const char* s : v)
        if (n == s) return true;
    return false;
}
// Escaping a string (HTML 13.3): &, no-break space, < and >, and " in attribute values
void escapeInto(const std::string& s, std::string& out, bool attr) {
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\xC2' && i + 1 < s.size() && s[i + 1] == '\xA0') {
            out += "&nbsp;";
            ++i;
        } else if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"' && attr) out += "&quot;";
        else out += c;
    }
}
void serialize(const Node* n, std::string& out) {
    switch (n->type) {
        case Node::T::Text:  // the text of these elements is written as it is; scripting is enabled here
            if (n->parent && n->parent->ns == 0 &&
                (n->parent->name == "style" || n->parent->name == "script" || n->parent->name == "xmp" || n->parent->name == "iframe" ||
                 n->parent->name == "noembed" || n->parent->name == "noframes" || n->parent->name == "plaintext" || n->parent->name == "noscript"))
                out += n->text;
            else
                escapeInto(n->text, out, false);
            break;
        case Node::T::Comment:  // (a processing instruction, a comment with a target: HTML 13.3, "<?" target data ">")
            out += n->name.empty() ? "<!--" + n->text + "-->" : "<?" + n->name + " " + n->text + ">";
            break;
        case Node::T::Doctype: out += "<!DOCTYPE " + n->name + ">"; break;
        case Node::T::Document:
            for (auto& k : n->kids) serialize(k.get(), out);
            break;
        case Node::T::Element: {
            bool frag = Impl::isFragment(n);
            std::string name(foreign_element_name(n->ns, n->name));
            if (n->nsInfo && !n->nsInfo->prefix.empty()) name = n->nsInfo->prefix + ":" + name;
            if (!frag) {
                out += "<" + name;
                for (auto& a : n->attrs) {
                    out += " " + std::string(foreign_attribute_name(n->ns, a.first)) + "=\"";
                    escapeInto(a.second, out, true);
                    out += "\"";
                }
                out += ">";
                if (n->ns == 0 && isVoid(n->name)) return;
            }
            for (auto& k : (n->content ? n->content.get() : n)->kids) serialize(k.get(), out);  // a template: its contents
            if (!frag) out += "</" + name + ">";
        }
    }
}
std::string upper(std::string s) {
    for (char& c : s)
        if (c >= 'a' && c <= 'z') c -= 32;
    return s;
}

// ---------------------------------------------------------------------------- Node
JSFN(nodeType) {
    Node* n = thisNode(ci);
    // (a CDATA section is a text node named #cdata-section; a processing instruction a comment named by its target)
    int t = n->type == Node::T::Document ? 9 : n->type == Node::T::Text ? (n->name == "#cdata-section" ? 4 : 3)
          : n->type == Node::T::Comment ? (n->name.empty() ? 8 : 7) : n->type == Node::T::Doctype ? 10
          : Impl::isFragment(n) || n->isShadowRoot() ? 11 : 1;
    return Value::i32(t);
}
std::string qualifiedName(const Node* e);  // (below)
JSFN(nodeName) {
    Node* n = thisNode(ci);
    switch (n->type) {
        case Node::T::Document: return ci.vm.strv("#document");
        case Node::T::Text: return ci.vm.strv(n->name == "#cdata-section" ? "#cdata-section" : "#text");
        case Node::T::Comment: return n->name.empty() ? ci.vm.strv("#comment") : val8(ci.vm, n->name);
        case Node::T::Doctype: return val8(ci.vm, n->name);
        default: return val8(ci.vm, Impl::isFragment(n) ? n->name : qualifiedName(n));
    }
}
JSFN(nodeValueGet) {
    Node* n = thisNode(ci);
    return n->type == Node::T::Text || n->type == Node::T::Comment ? val8(ci.vm, n->text) : Value::null();
}
JSFN(nodeValueSet) {
    Node* n = thisNode(ci);
    if (n->type == Node::T::Text || n->type == Node::T::Comment) I(ci.vm).setText(n, ci.arg(0).isNull() ? "" : str8(ci.vm, ci.arg(0)));
    return Value::undef();
}
JSFN(textContentGet) {
    Node* n = thisNode(ci);
    if (n->type == Node::T::Document || n->type == Node::T::Doctype) return Value::null();
    return val8(ci.vm, n->type == Node::T::Comment ? n->text : text_content(n));
}
// ---- innerText (HTML 3.2.7): the text as it is rendered, by the rendered text collection steps
struct RenderedItem {
    std::string text;
    int breaks = 0;  // a required line break count, when there is no text
    bool collapsible = false;  // its spaces collapse (white-space normal, nowrap or pre-line)
};
bool beingRendered(const Node* n) {
    for (const Node* a = n; a && a->type == Node::T::Element; a = a->parent) {
        if (!a->style || a->style->display == Display::None) return false;
        if (a != n && closed_details(a)) {
            const Node* c = n;
            while (c->parent != a) c = c->parent;
            if (!details_of_summary(c)) return false;
        }
    }
    return true;
}
std::string renderedTextOf(const Node* t, const Style& s) {  // white-space processing and text-transform (CSS Text 3)
    std::string out;
    bool collapseSpaces = s.whiteSpace != 1 && s.whiteSpace != 3, keepNewlines = !collapseSpaces || s.whiteSpace == 4;
    for (char ch : t->text) {
        bool ws = ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
        if (ws && collapseSpaces && !(ch == '\n' && keepNewlines)) {
            if (out.empty() || out.back() != ' ') out += ' ';
        } else if (ch == '\n' && collapseSpaces) {  // pre-line: the spaces before a preserved line break go
            while (!out.empty() && out.back() == ' ') out.pop_back();
            out += '\n';
        } else
            out += ch;
    }
    if (s.textTransform) {
        std::u16string u = utf8to16(out);
        bool word = false;
        for (char16_t& c : u) {
            bool letter = iswalnum(c) != 0;
            if (s.textTransform == 1 || (s.textTransform == 3 && letter && !word)) c = (char16_t)towupper(c);
            else if (s.textTransform == 2) c = (char16_t)towlower(c);
            word = letter;
        }
        out = utf16to8(u);
    }
    return out;
}
bool displayed(const Node* k, Display d) { return k->type == Node::T::Element && k->style && k->style->display == d; }
// whether a cell is its row's last, or a row its table's last (in its own row group or the ones after it)
bool lastOfKind(const Node* n, Display kind) {
    const Node* p = n->parent;
    if (!p) return true;
    bool after = false;
    for (auto& k : p->kids) {
        if (k.get() == n) after = true;
        else if (after && displayed(k.get(), kind)) return false;
    }
    if (kind != Display::Row || !displayed(p, Display::RowGroup) || !p->parent) return true;
    after = false;
    for (auto& g : p->parent->kids) {
        if (g.get() == p) after = true;
        else if (after && displayed(g.get(), Display::RowGroup))
            for (auto& r : g->kids)
                if (displayed(r.get(), Display::Row)) return false;
    }
    return true;
}
void collectRendered(const Node* n, std::vector<RenderedItem>& items) {
    if (n->type == Node::T::Text) {
        const Node* p = n->parent;
        if (p && p->type == Node::T::Element && p->style && !p->style->invisible)
            items.push_back({renderedTextOf(n, *p->style), 0, p->style->whiteSpace != 1 && p->style->whiteSpace != 3});
        return;
    }
    if (n->type != Node::T::Element || !n->style || n->style->display == Display::None) return;
    Display d = n->style->display;
    bool block = d == Display::Block || d == Display::ListItem || d == Display::Table || d == Display::Flex || d == Display::Grid;
    int breaks = n->is("p") ? 2 : block ? 1 : 0;
    if (breaks) items.push_back({"", breaks});
    bool closed = closed_details(n);
    for (auto& k : n->kids)
        if (!closed || details_of_summary(k.get())) collectRendered(k.get(), items);
    if (n->is("br")) items.push_back({"\n"});
    if (d == Display::Cell && !lastOfKind(n, Display::Cell)) items.push_back({"\t"});
    if (d == Display::Row && !lastOfKind(n, Display::Row)) items.push_back({"\n"});
    if (breaks) items.push_back({"", breaks});
}
JSFN(innerTextGet) {
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    layoutForScript(im);
    if (!beingRendered(n)) return val8(ci.vm, text_content(n));
    std::vector<RenderedItem> items;
    for (auto& k : n->kids) collectRendered(k.get(), items);
    // a run of required line breaks is as many newlines as the most of them asks for, and none starts or ends the
    // text; a space that collapses does not start a line, nor follow another
    std::string out;
    int pending = 0;
    bool lastCollapsible = false;
    auto trimEnd = [&] {
        while (lastCollapsible && !out.empty() && out.back() == ' ') out.pop_back();
    };
    for (auto& it : items) {
        if (it.breaks) {
            pending = std::max(pending, it.breaks);
            continue;
        }
        std::string text = it.text;
        bool lineStart = out.empty() || pending || out.back() == '\n';
        if (it.collapsible && (lineStart || out.back() == ' ') && !text.empty() && text[0] == ' ') text.erase(0, 1);
        if (text.empty()) continue;
        if (pending && !out.empty()) {
            trimEnd();
            out.append((size_t)pending, '\n');
        }
        pending = 0;
        out += text;
        lastCollapsible = it.collapsible;
    }
    trimEnd();
    return val8(ci.vm, out);
}
JSFN(innerTextSet) {  // the set the inner text steps: the text, with a br for each line break
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    std::string text = ci.arg(0).isNullish() ? "" : str8(ci.vm, ci.arg(0));
    Node* made = im.newElement("#document-fragment");  // (replace all with it: one record)
    size_t i = 0;
    while (i <= text.size()) {
        size_t e = text.find_first_of("\r\n", i);
        if (e == std::string::npos) e = text.size();
        if (e > i) im.insert(made, im.newText(text.substr(i, e - i)), nullptr);
        if (e == text.size()) break;
        im.insert(made, im.newElement("br"), nullptr);
        i = e + (text[e] == '\r' && e + 1 < text.size() && text[e + 1] == '\n' ? 2 : 1);
    }
    im.replaceAll(n, made);
    im.changed(n);
    return Value::undef();
}
JSFN(textContentSet) {
    Node* n = thisNode(ci);
    if (n->type == Node::T::Document || n->type == Node::T::Doctype) return Value::undef();  // (their textContent is null)
    I(ci.vm).setText(n, ci.arg(0).isNullish() ? "" : str8(ci.vm, ci.arg(0)));
    return Value::undef();
}
JSFN(parentNode) {  // a shadow root has a host, not a parent
    Node* n = thisNode(ci);
    return I(ci.vm).wrap(n->isShadowRoot() ? nullptr : n->parent);
}
JSFN(parentElement) {
    Node* n = thisNode(ci);
    Node* p = n->parent;
    return I(ci.vm).wrap(p && p->type == Node::T::Element && !n->isShadowRoot() && !p->isShadowRoot() && !Impl::isFragment(p) ? p : nullptr);
}
Value Impl_sameCollection(Vm& vm, Node* n, int kind, bool html);
JSFN(childNodes) { return Impl_sameCollection(ci.vm, thisNode(ci), 0, false); }  // CK_ChildNodes, a live NodeList
JSFN(children) { return Impl_sameCollection(ci.vm, thisNode(ci), 1, true); }      // CK_Children, an HTMLCollection
JSFN(childElementCount) {
    int c = 0;
    for (auto& k : thisNode(ci)->kids)
        if (k->type == Node::T::Element) ++c;
    return Value::i32(c);
}
// One native serves firstChild, lastElementChild, nextSibling...: data holds which one.
JSFN(relative) {
    Node* n = thisNode(ci);
    int w = ci.callee->data.asInt();
    Node* r = nullptr;
    switch (w) {
        case 0: r = edgeChild(n, false, false); break;
        case 1: r = edgeChild(n, true, false); break;
        case 2: r = edgeChild(n, false, true); break;
        case 3: r = edgeChild(n, true, true); break;
        case 4: r = sibling(n, 1, false); break;
        case 5: r = sibling(n, -1, false); break;
        case 6: r = sibling(n, 1, true); break;
        default: r = sibling(n, -1, true);
    }
    return I(ci.vm).wrap(r);
}
JSFN(ownerDocument) {
    Node* n = thisNode(ci);
    return n->type == Node::T::Document ? Value::null() : I(ci.vm).wrap(I(ci.vm).nodeDocument(n));
}
JSFN(nodeIsConnected) { return Value::boolean(isConnected(thisNode(ci))); }
[[noreturn]] void throwDom(Impl& im, const char* name, const char* message);  // (below)
// Ensure pre-insertion validity (DOM 4.2.3), or with `replacing` the same checks of replace: whether node may go into
// parent before child (in child's place). A document takes one element and one doctype before it, and no text.
void ensureInsertable(Impl& im, Node* node, Node* parent, Node* child, bool replacing) {
    bool docParent = parent->type == Node::T::Document;
    if (!docParent && parent->type != Node::T::Element) throwDom(im, "HierarchyRequestError", "This node type does not support children.");
    for (Node* a = parent; a; a = a->parent)  // (a shadow root's parent is its host: this is host-including)
        if (a == node) throwDom(im, "HierarchyRequestError", "The new child element contains the parent.");
    if (child && child->parent != parent)
        throwDom(im, "NotFoundError", replacing ? "The node to be replaced is not a child of this node." : "The node before which the new node is to be inserted is not a child of this node.");
    if (node->type == Node::T::Document) throwDom(im, "HierarchyRequestError", "A document cannot be inserted.");
    if (node->type == Node::T::Text && docParent) throwDom(im, "HierarchyRequestError", "A document cannot have text children.");
    if (node->type == Node::T::Doctype && !docParent) throwDom(im, "HierarchyRequestError", "Only a document can have a doctype.");
    if (!docParent) return;
    // the document's element and doctype children other than child, and where they lie from child
    bool elementOther = false, doctypeOther = false, elementBefore = false, doctypeAfter = false, seen = false;
    for (auto& k : parent->kids) {
        if (k.get() == child) {
            seen = true;
            continue;
        }
        if (k->type == Node::T::Element) elementOther = true, elementBefore = elementBefore || !seen;
        if (k->type == Node::T::Doctype) doctypeOther = true, doctypeAfter = doctypeAfter || seen;
    }
    bool childElement = child && child->type == Node::T::Element, childDoctype = child && child->type == Node::T::Doctype;
    bool element = node->type == Node::T::Element && !Impl::isFragment(node) && !node->isShadowRoot();
    if (Impl::isFragment(node) || node->isShadowRoot()) {
        int elements = 0;
        for (auto& k : node->kids) {
            if (k->type == Node::T::Text) throwDom(im, "HierarchyRequestError", "A document cannot have text children.");
            if (k->type == Node::T::Element) ++elements;
        }
        if (elements > 1) throwDom(im, "HierarchyRequestError", "A document can have only one element.");
        element = elements == 1;
    }
    if (element && (elementOther || (!replacing && (childElement || childDoctype)) || doctypeAfter))
        throwDom(im, "HierarchyRequestError", "A document can have only one element, after its doctype.");
    if (node->type == Node::T::Doctype &&
        (doctypeOther || (!replacing && childDoctype) || (child ? elementBefore : elementOther)))
        throwDom(im, "HierarchyRequestError", "A document can have only one doctype, before its element.");
}
JSFN(appendChild) {
    Node* p = thisNode(ci);
    Node* c = argNode(ci, 0, "appendChild");
    ensureInsertable(I(ci.vm), c, p, nullptr, false);
    I(ci.vm).insert(p, c, nullptr);
    return ci.arg(0);
}
JSFN(insertBefore) {
    Node* p = thisNode(ci);
    Node* c = argNode(ci, 0, "insertBefore");
    Node* ref = toNode(ci.arg(1));
    ensureInsertable(I(ci.vm), c, p, ref, false);
    I(ci.vm).insert(p, c, ref);
    return ci.arg(0);
}
JSFN(removeChild) {
    Node* p = thisNode(ci);
    Node* c = argNode(ci, 0, "removeChild");
    if (c->parent != p) throwDom(I(ci.vm), "NotFoundError", "The node to be removed is not a child of this node.");
    I(ci.vm).remove(c);
    return ci.arg(0);
}
JSFN(replaceChild) {
    Node* p = thisNode(ci);
    Node* fresh = argNode(ci, 0, "replaceChild");
    Node* old = argNode(ci, 1, "replaceChild");
    ensureInsertable(I(ci.vm), fresh, p, old, true);
    if (fresh != old) {
        I(ci.vm).insert(p, fresh, old);
        I(ci.vm).remove(old);
    }
    return ci.arg(1);
}
JSFN(specialNodeFn) {  // __specialNode(kind, data, target): a CDATA section (0) or a processing instruction (1)
    Impl& im = I(ci.vm);
    bool pi = ci.vm.toInt32(ci.arg(0)) == 1;
    Node* n = im.newText(str8(ci.vm, ci.arg(1)), pi ? Node::T::Comment : Node::T::Text);
    n->name = pi ? str8(ci.vm, ci.arg(2)) : "#cdata-section";
    return im.wrap(n);
}
JSFN(cloneNode) {
    Impl& im = I(ci.vm);
    return im.wrap(im.clone(thisNode(ci), ci.vm.toBool(ci.arg(0))));
}
JSFN(nodeContains) {
    Node* n = thisNode(ci);
    for (Node* o = toNode(ci.arg(0)); o; o = o->parent)
        if (o == n) return Value::boolean(true);
    return Value::boolean(false);
}
JSFN(hasChildNodes) { return Value::boolean(!thisNode(ci)->kids.empty()); }
JSFN(nodeRemove) {
    I(ci.vm).remove(thisNode(ci));
    return Value::undef();
}
JSFN(getRootNode) {  // (options): the shadow root a node is under, or with composed: true the root above all hosts
    Node* n = thisNode(ci);
    bool composed = ci.arg(0).isObject() && ci.vm.toBool(ci.vm.get(ci.arg(0), "composed"));
    while (n->parent && (composed || !n->isShadowRoot())) n = n->parent;
    return I(ci.vm).wrap(n);
}
// ---- shadow trees (DOM 4.8)
JSFN(attachShadow) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* host = thisElem(ci);
    static const char* allowed[] = {"article", "aside", "blockquote", "body", "div", "footer", "h1", "h2", "h3", "h4", "h5", "h6", "header", "main", "nav", "p", "section", "span"};
    bool ok = Impl::maybeCustom(host);
    for (const char* a : allowed) ok = ok || host->name == a;
    if (!ok) vm.throwError(Err::Error, "NotSupportedError: a <%s> element cannot have a shadow root", host->name.c_str());
    if (host->shadow) vm.throwError(Err::Error, "NotSupportedError: the element already has a shadow root");
    std::string mode = ci.arg(0).isObject() ? str8(vm, vm.get(ci.arg(0), "mode")) : std::string();
    if (mode != "open" && mode != "closed") vm.throwError(Err::TypeError, "attachShadow: the mode must be 'open' or 'closed'");
    host->shadow = std::make_unique<Node>();
    host->shadow->type = Node::T::Element;
    host->shadow->name = "#shadow-root";
    host->shadow->parent = host;
    host->shadow->attrs.push_back({"mode", mode});
    ++g_shadowRoots;
    im.changed(host);
    return im.wrap(host->shadow.get());
}
JSFN(shadowRootGet) {  // data: 1 = whatever the mode (for the prelude)
    Node* shadow = thisElem(ci)->shadow.get();
    bool open = shadow && (ci.callee->data.asInt() == 1 || *shadow->attr("mode") == "open");
    return I(ci.vm).wrap(open ? shadow : nullptr);
}
Node* thisShadow(CallInfo& ci) {
    Node* n = thisNode(ci);
    if (!n->isShadowRoot()) illegal(ci, "a ShadowRoot");
    return n;
}
JSFN(sheetSetFn) {  // __sheetSet(owner element, the text its sheet was made from, the text now)
    Impl& im = I(ci.vm);
    Node* n = toNode(ci.arg(0));
    if (!n) return Value::undef();
    im.sheetEdits[n] = {str8(ci.vm, ci.arg(1)), str8(ci.vm, ci.arg(2))};
    im.changed();
    return Value::undef();
}
JSFN(sheetSourceFn) {  // __sheetSource(link): the text of the sheet it loaded, or null
    Node* n = toNode(ci.arg(0));
    std::string text;
    if (!n || !I(ci.vm).client.linkSheetText(n, text)) return Value::null();
    return val8(ci.vm, text);
}
JSFN(sheetsDirtyFn) {
    I(ci.vm).sheetsDirty = true;
    return Value::undef();
}
JSFN(sheetHookSet) {
    I(ci.vm).sheetHook = ci.arg(0);
    return Value::undef();
}
JSFN(adoptFn) {  // __adopt(document or shadow root, [css text...]): the sheets that tree has adopted
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* root = toNode(ci.arg(0));
    if (!root || !ci.arg(1).isObject()) return Value::undef();
    auto& list = im.adopted[root];
    list.clear();
    uint32_t n = vm.lengthOf(ci.arg(1));
    for (uint32_t i = 0; i < n; ++i) {
        std::string text = str8(vm, vm.get(ci.arg(1), PropKey::index(i)));
        std::weak_ptr<const std::string>& known = im.adoptedTexts[text];
        std::shared_ptr<const std::string> shared = known.lock();
        if (!shared) known = shared = std::make_shared<const std::string>(std::move(text));
        list.push_back(std::move(shared));
    }
    if (root->isShadowRoot()) {  // its host and what it holds are styled again, with the rules gathered again
        im.doc.sheetsMoved = true;
        im.changed(root);
    } else
        im.changed();
    return Value::undef();
}
JSFN(shadowHost) { return I(ci.vm).wrap(thisShadow(ci)->parent); }
JSFN(shadowMode) { return val8(ci.vm, *thisShadow(ci)->attr("mode")); }
JSFN(slotAssigned) {  // assignedNodes(options) and, with data 1, assignedElements(options)
    Vm& vm = ci.vm;
    Node* slot = thisElem(ci);
    bool flatten = ci.arg(0).isObject() && vm.toBool(vm.get(ci.arg(0), "flatten"));
    std::vector<Node*> found, out;
    if (flatten) flattened_slottables(slot, found);
    else assigned_nodes(slot, found);
    for (Node* n : found)
        if (ci.callee->data.asInt() != 1 || n->type == Node::T::Element) out.push_back(n);
    JSArray* a = vm.newArray();
    for (Node* n : out) a->elems.push_back(I(vm).wrap(n));
    return V(a);
}
JSFN(assignedSlotGet) {  // null for a closed shadow tree, as its slots are not for outsiders
    Node* slot = assigned_slot(thisNode(ci));
    Node* root = slot ? shadow_root_of(slot) : nullptr;
    return I(ci.vm).wrap(root && *root->attr("mode") == "open" ? slot : nullptr);
}
JSFN(compareDocumentPosition) {  // DOM 4.4: where the other node is, relative to this one
    Node* a = thisNode(ci);
    Node* b = argNode(ci, 0, "compareDocumentPosition");
    if (a == b) return Value::i32(0);
    // the ancestors of each, from its root down (a shadow root is a root: its host is not its parent in the DOM)
    auto chain = [](Node* n) {
        std::vector<Node*> c;
        for (; n; n = n->isShadowRoot() ? nullptr : n->parent) c.push_back(n);
        std::reverse(c.begin(), c.end());
        return c;
    };
    std::vector<Node*> ca = chain(a), cb = chain(b);
    if (ca[0] != cb[0])  // in different trees: disconnected, in an order that stays the same
        return Value::i32(1 | 32 | ((uintptr_t)ca[0] < (uintptr_t)cb[0] ? 4 : 2));
    size_t i = 0;
    while (i < ca.size() && i < cb.size() && ca[i] == cb[i]) ++i;
    if (i == ca.size()) return Value::i32(16 | 4);  // b is inside a: contained by, following
    if (i == cb.size()) return Value::i32(8 | 2);   // b holds a: contains, preceding
    Node* parent = ca[i - 1];
    for (auto& k : parent->kids) {
        if (k.get() == ca[i]) return Value::i32(4);  // a's branch comes first: b follows
        if (k.get() == cb[i]) return Value::i32(2);
    }
    return Value::i32(4);
}
// append / prepend / before / after / replaceWith / replaceChildren: data holds which one.
// append, prepend, before, after, replaceWith and replaceChildren (DOM 4.2.6, 4.2.8): the nodes and strings made into
// one node (a fragment when there are more or fewer than one), which goes in by pre-insert or replace; before, after
// and replaceWith go by the nearest sibling that is not one of the nodes
JSFN(insertMany) {
    Impl& im = I(ci.vm);
    Node* n = thisNode(ci);
    int w = ci.callee->data.asInt();  // 0 append, 1 prepend, 2 before, 3 after, 4 replaceWith, 5 replaceChildren
    Node* parent = w <= 1 || w == 5 ? n : n->parent;
    if (!parent) return Value::undef();
    std::vector<Node*> nodes;
    for (int i = 0; i < ci.argc; ++i) nodes.push_back(nodeOrText(ci, ci.args[i]));
    auto listed = [&](Node* k) { return std::find(nodes.begin(), nodes.end(), k) != nodes.end(); };
    Node* viable = nullptr;
    if (w == 2) {
        viable = sibling(n, -1, false);
        while (viable && listed(viable)) viable = sibling(viable, -1, false);
    } else if (w == 3 || w == 4) {
        viable = sibling(n, 1, false);
        while (viable && listed(viable)) viable = sibling(viable, 1, false);
    }
    Node* node = nodes.size() == 1 ? nodes[0] : nullptr;  // (converting nodes into a node)
    if (!node) {
        node = im.newElement("#document-fragment");
        for (Node* k : nodes) {
            ensureInsertable(im, k, node, nullptr, false);
            im.insert(node, k, nullptr);
        }
    }
    if (w == 2) viable = viable ? sibling(viable, 1, false) : edgeChild(parent, false, false);  // (the previous one's next)
    if (w == 1) viable = edgeChild(n, false, false);
    if (w == 4 && n->parent == parent) {  // replace n with node
        ensureInsertable(im, node, parent, n, true);
        if (node != n) {
            im.insert(parent, node, n);
            im.remove(n);
        }
    } else if (w == 5) {
        ensureInsertable(im, node, n, nullptr, false);
        im.replaceAll(n, node);
    } else {
        ensureInsertable(im, node, parent, viable, false);
        im.insert(parent, node, viable);
    }
    im.changed(parent);
    return Value::undef();
}

// ---------------------------------------------------------------------------- queries
// The scoping root of a script's selectors, which :scope matches (DOM 4.2.6 "scope-match a selectors string"): an
// element; for a document or fragment, none, so that :scope is the root element
struct QueryScope {
    const Node* saved = g_queryScope;
    explicit QueryScope(const Node* n) { g_queryScope = n->type == Node::T::Element && !Impl::isFragment(n) && !n->isShadowRoot() ? n : nullptr; }
    ~QueryScope() { g_queryScope = saved; }
};
JSFN(querySelector) {
    Impl& im = I(ci.vm);
    Node* root = thisNode(ci);
    QueryScope scope(root);
    const auto& sels = im.selectors(str8(ci.vm, ci.arg(0)));
    Node* found = nullptr;
    eachElement(root, [&](Node* e) {
        if (!Impl::matches(sels, e)) return true;
        found = e;
        return false;
    });
    return im.wrap(found);
}
JSFN(querySelectorAll) {
    Impl& im = I(ci.vm);
    Node* root = thisNode(ci);
    QueryScope scope(root);
    const auto& sels = im.selectors(str8(ci.vm, ci.arg(0)));
    std::vector<Node*> out;
    eachElement(root, [&](Node* e) {
        if (Impl::matches(sels, e)) out.push_back(e);
        return true;
    });
    return im.list(out);
}
JSFN(elementMatches) {
    Impl& im = I(ci.vm);
    Node* e = thisElem(ci);
    QueryScope scope(e);
    return Value::boolean(Impl::matches(im.selectors(str8(ci.vm, ci.arg(0))), e));
}
JSFN(elementClosest) {
    Impl& im = I(ci.vm);
    QueryScope scope(thisElem(ci));
    const auto& sels = im.selectors(str8(ci.vm, ci.arg(0)));
    for (Node* e = thisElem(ci); e && e->type == Node::T::Element; e = e->parent)
        if (Impl::matches(sels, e)) return im.wrap(e);
    return Value::null();
}
JSFN(getElementById) {
    Impl& im = I(ci.vm);
    std::string id = str8(ci.vm, ci.arg(0));
    Node* found = nullptr;
    eachElement(thisNode(ci), [&](Node* e) {
        if (e->id != id) return true;
        found = e;
        return false;
    });
    return im.wrap(found);
}
Value makeCollection(Impl& im, Node* root, int kind, const std::string& arg, bool html);  // (below)
JSFN(getElementsByTagName) {  // a live HTMLCollection (DOM 4.2.6, HTML 3.1.5)
    return makeCollection(I(ci.vm), thisNode(ci), CK_Tag, str8(ci.vm, ci.arg(0)), true);
}
JSFN(getElementsByTagNameNS) {  // (the namespace, "*" any, "" none; a NUL; the local name, "*" any)
    std::string space = ci.arg(0).isNullish() ? std::string() : str8(ci.vm, ci.arg(0));
    std::string key = space == "*" ? "*" : space.empty() ? "" : "=" + space;
    return makeCollection(I(ci.vm), thisNode(ci), CK_TagNS, key + std::string(1, '\0') + str8(ci.vm, ci.arg(1)), true);
}
JSFN(allItem) {  // data: 0 for all(x) and item(x), which also take an index; 1 for namedItem(x)
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    if (ci.argc == 0 || ci.arg(0).isUndef()) return Value::null();
    std::string key = str8(vm, ci.arg(0));
    bool index = ci.callee->data.asInt() == 0 && !key.empty() && key.size() < 10 && key.find_first_not_of("0123456789") == std::string::npos;
    if (key.empty()) return Value::null();
    size_t at = index ? (size_t)atoll(key.c_str()) : 0, seen = 0;
    static const char* named[] = {"a", "button", "embed", "form", "frame", "frameset", "iframe", "img", "input", "map", "meta", "object", "select", "textarea"};
    Node* found = nullptr;
    eachElement(im.doc.root.get(), [&](Node* e) {
        if (index) {
            if (seen++ == at) found = e;
        } else if (e->id == key) {
            found = e;
        } else if (const std::string* name = e->attr("name"); name && *name == key) {
            for (const char* tag : named)
                if (e->name == tag) found = e;
        }
        return !found;
    });
    return im.wrap(found);
}
JSFN(allLength) {
    int count = 0;
    eachElement(I(ci.vm).doc.root.get(), [&](Node*) {
        ++count;
        return true;
    });
    return Value::i32(count);
}
JSFN(documentAll) { return V(I(ci.vm).allCollection); }
JSFN(getElementsByClassName) {  // a live HTMLCollection (DOM 4.2.6, HTML 3.1.5)
    return makeCollection(I(ci.vm), thisNode(ci), CK_Class, str8(ci.vm, ci.arg(0)), true);
}
JSFN(getElementsByName) {  // a live NodeList (DOM 4.2.6, HTML 3.1.5)
    return makeCollection(I(ci.vm), thisNode(ci), CK_Name, str8(ci.vm, ci.arg(0)), false);
}

// ---------------------------------------------------------------------------- Element
// An HTML element's tag name is upper case; an SVG or MathML element's is its name as the DOM spells it (DOM 4.9)
// ---- namespaces (DOM 1.5, 4.9): an element's qualified name, its namespace, and its attributes'
const char* const kHtmlNs = "http://www.w3.org/1999/xhtml";
const char* const kSvgNs = "http://www.w3.org/2000/svg";
const char* const kMathNs = "http://www.w3.org/1998/Math/MathML";
const char* const kXlinkNs = "http://www.w3.org/1999/xlink";
const char* const kXmlNs = "http://www.w3.org/XML/1998/namespace";
const char* const kXmlnsNs = "http://www.w3.org/2000/xmlns/";
std::string qualifiedName(const Node* e) {  // (an HTML element's in upper case, as tagName gives it)
    std::string local(foreign_element_name(e->ns, e->name));
    if (e->ns == 0) local = upper(local);
    return e->nsInfo && !e->nsInfo->prefix.empty() ? (e->ns == 0 ? upper(e->nsInfo->prefix) : e->nsInfo->prefix) + ":" + local : local;
}
// An attribute's namespace ("" for none): what setAttributeNS noted, else what the HTML parser gives a foreign
// element's xlink:, xml: and xmlns attributes (13.2.6.3, adjust foreign attributes)
std::string attr_namespace(const Node* e, const std::string& qname) {
    if (e->nsInfo)
        for (auto& [q, ns] : e->nsInfo->attrs)
            if (q == qname) return ns;
    if (e->ns == 0) return {};
    if (qname.rfind("xlink:", 0) == 0) return kXlinkNs;
    if (qname.rfind("xml:", 0) == 0) return kXmlNs;
    if (qname == "xmlns" || qname.rfind("xmlns:", 0) == 0) return kXmlnsNs;
    return {};
}
// An attribute's qualified name as the DOM gives it, from the name it is stored by: an SVG or MathML attribute's
// that has capitals (viewBox) is stored in lower case, as the HTML parser makes it (13.2.6.1, adjust SVG attributes)
std::string attr_dom_name(const Node* e, const std::string& stored) {
    if ((e->ns == 1 || e->ns == 2) && lower(stored) == stored) return std::string(foreign_attribute_name(e->ns, stored));
    return stored;
}
std::string stored_attr_name(const Node* e, const std::string& qname) {  // (the other way)
    if (e->ns == 1 || e->ns == 2) {
        std::string low = lower(qname);
        if (low != qname && foreign_attribute_name(e->ns, low) == qname) return low;
    }
    return qname;
}
std::string attr_local(const Node* e, const std::string& qname) {  // (a namespaced one's after its prefix)
    std::string name = attr_dom_name(e, qname);
    size_t colon = name.find(':');
    return colon == std::string::npos || attr_namespace(e, qname).empty() ? name : name.substr(colon + 1);
}
// A valid attribute local name (DOM 1.5): not empty, and no ASCII whitespace, NULL, "/", "=" or ">"
bool validAttrName(const std::string& s) { return !s.empty() && s.find_first_of(std::string(" \t\n\f\r/=>\0", 9)) == std::string::npos; }
void noteAttrNamespace(Node* e, const std::string& qname, const std::string& ns) {
    if (!e->nsInfo) e->nsInfo = std::make_unique<NamespaceInfo>();
    auto& list = e->nsInfo->attrs;
    std::erase_if(list, [&](const auto& a) { return a.first == qname; });
    list.push_back({qname, ns});
}
// A valid element local name (DOM 1.5): one that starts with an ASCII letter and has no ASCII whitespace, NULL, "/"
// or ">"; or one that starts with ":", "_" or a character beyond ASCII and goes on with ASCII letters and digits, "-",
// ".", ":", "_" and characters beyond ASCII (UTF-8 bytes from 0x80 up)
bool validElementLocalName(const std::string& s) {
    if (s.empty()) return false;
    if (isalpha_(s[0])) return s.find_first_of(std::string(" \t\n\f\r/>\0", 8)) == std::string::npos;
    auto other = [](unsigned char c) { return c >= 0x80 || c == ':' || c == '_'; };
    return other(s[0]) && std::all_of(s.begin() + 1, s.end(), [&](unsigned char c) { return other(c) || isalnum_(c) || c == '-' || c == '.'; });
}
// validate and extract (DOM 1.5): the prefix and local name of a qualified name in a namespace, or the error
void validateAndExtract(Impl& im, const std::string& ns, const std::string& qname, bool element, std::string& prefix, std::string& local) {
    auto bad = [](const std::string& s, bool forbidEquals) {
        return s.empty() || s.find_first_of(std::string(" \t\n\f\r/>\0", 8) + (forbidEquals ? "=" : "")) != std::string::npos;
    };
    size_t colon = qname.find(':');
    prefix = colon == std::string::npos ? std::string() : qname.substr(0, colon);
    local = colon == std::string::npos ? qname : qname.substr(colon + 1);
    if ((colon != std::string::npos && bad(prefix, false)) || (element ? !validElementLocalName(local) : bad(local, true)))
        throwDom(im, "InvalidCharacterError", ("The qualified name provided ('" + qname + "') contains the invalid name-start character.").c_str());
    if (!prefix.empty() && ns.empty()) throwDom(im, "NamespaceError", "A prefix needs a namespace.");
    if (prefix == "xml" && ns != kXmlNs) throwDom(im, "NamespaceError", "The xml prefix is the XML namespace's.");
    if ((qname == "xmlns" || prefix == "xmlns") != (ns == kXmlnsNs)) throwDom(im, "NamespaceError", "xmlns and the xmlns prefix go with the XMLNS namespace, and only they.");
}
JSFN(tagName) { return val8(ci.vm, qualifiedName(thisElem(ci))); }
std::string elementQualifiedName(const Node* e) {  // (as the DOM names it: prefix and local name)
    std::string local(foreign_element_name(e->ns, e->name));
    return e->nsInfo && !e->nsInfo->prefix.empty() ? e->nsInfo->prefix + ":" + local : local;
}
std::string elementNamespace(const Node* e) {  // ("" for none)
    static const char* const uris[] = {kHtmlNs, kSvgNs, kMathNs};
    return e->ns > 2 ? (e->nsInfo ? e->nsInfo->uri : std::string()) : std::string(uris[e->ns]);
}
JSFN(localName) {
    Node* e = thisElem(ci);
    return val8(ci.vm, std::string(foreign_element_name(e->ns, e->name)));
}
JSFN(namespaceURIGet) {
    Node* e = thisElem(ci);
    if (e->ns > 2) return e->nsInfo && !e->nsInfo->uri.empty() ? val8(ci.vm, e->nsInfo->uri) : Value::null();
    static const char* const uris[] = {kHtmlNs, kSvgNs, kMathNs};
    return ci.vm.strv(uris[e->ns]);
}
JSFN(prefixGet) {
    Node* e = thisElem(ci);
    return e->nsInfo && !e->nsInfo->prefix.empty() ? val8(ci.vm, e->nsInfo->prefix) : Value::null();
}
// __attrNS(element, op, namespace, name, value): op 0 get, 1 has, 2 remove (namespace and local name); 3 set
// (namespace and qualified name, validated); 4 describe a qualified name: [namespace or null, prefix or null, local];
// 5 set as 3, for an Attr node's namespace and qualified name, which were validated when it was made
JSFN(attrNSFn) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* e = toNode(ci.arg(0));
    if (!e || e->type != Node::T::Element) return Value::undef();
    int op = vm.toInt32(ci.arg(1));
    std::string ns = ci.arg(2).isNullish() ? std::string() : str8(vm, ci.arg(2)), name = str8(vm, ci.arg(3));
    if (op == 4) {
        std::string space = attr_namespace(e, name), local = attr_local(e, name), dom = attr_dom_name(e, name);
        JSArray* out = vm.newArray();
        out->elems = {space.empty() ? Value::null() : val8(vm, space), local == dom ? Value::null() : val8(vm, dom.substr(0, dom.find(':'))), val8(vm, local)};
        return V(out);
    }
    std::string prefix, local = name;
    if (op == 3) validateAndExtract(im, ns, name, false, prefix, local);
    else if (op == 5 && !ns.empty() && name.find(':') != std::string::npos) local = name.substr(name.find(':') + 1);
    const std::string* found = nullptr;  // (the attribute of that namespace and local name)
    for (auto& [q, v] : e->attrs)
        if (attr_namespace(e, q) == ns && attr_local(e, q) == local) {
            found = &q;
            break;
        }
    if (op == 0) return found ? val8(vm, *e->attr(*found)) : Value::null();
    if (op == 1) return Value::boolean(found != nullptr);
    if (op == 2) {
        if (found) {
            std::string q = *found;
            im.changeAttribute(e, q, nullptr);
            if (e->nsInfo) std::erase_if(e->nsInfo->attrs, [&](const auto& a) { return a.first == q; });
        }
        return Value::undef();
    }
    std::string value = str8(vm, ci.arg(4)), q = found ? *found : stored_attr_name(e, name);
    if (!found && attr_namespace(e, q) != ns) noteAttrNamespace(e, q, ns);
    im.changeAttribute(e, q, &value);
    return Value::undef();
}
// The attribute methods by qualified name (DOM 4.9): in lower case for an HTML element in an HTML document
JSFN(getAttribute) {
    Node* n = thisElem(ci);
    const std::string* k = I(ci.vm).findAttr(n, str8(ci.vm, ci.arg(0)));
    return k ? val8(ci.vm, *n->attr(*k)) : Value::null();
}
// A new attribute of the name a script gave: valid, and stored as newAttrKey says, in no namespace even where a
// foreign element's name would imply one
std::string attrToAdd(Impl& im, Node* n, const std::string& given, const char* method) {
    if (!validAttrName(given))
        throwDom(im, "InvalidCharacterError", ("Failed to execute '" + std::string(method) + "' on 'Element': '" + given + "' is not a valid attribute name.").c_str());
    if (const std::string* k = im.findAttr(n, given)) return *k;
    std::string key = im.newAttrKey(n, given);
    if (!attr_namespace(n, key).empty()) noteAttrNamespace(n, key, "");
    return key;
}
JSFN(setAttribute) {
    Node* n = thisElem(ci);
    Impl& im = I(ci.vm);
    std::string given = str8(ci.vm, ci.arg(0)), value = str8(ci.vm, ci.arg(1));
    std::string key = attrToAdd(im, n, given, "setAttribute");
    im.changeAttribute(n, key, &value);
    return Value::undef();
}
JSFN(removeAttribute) {
    Node* n = thisElem(ci);
    const std::string* k = I(ci.vm).findAttr(n, str8(ci.vm, ci.arg(0)));
    if (!k) return Value::undef();
    std::string key = *k;
    I(ci.vm).changeAttribute(n, key, nullptr);
    if (n->nsInfo) std::erase_if(n->nsInfo->attrs, [&](const auto& a) { return a.first == key; });
    return Value::undef();
}
JSFN(hasAttribute) { return Value::boolean(I(ci.vm).findAttr(thisElem(ci), str8(ci.vm, ci.arg(0))) != nullptr); }
JSFN(toggleAttribute) {
    Node* n = thisElem(ci);
    Impl& im = I(ci.vm);
    std::string given = str8(ci.vm, ci.arg(0));
    if (!validAttrName(given))
        throwDom(im, "InvalidCharacterError", ("Failed to execute 'toggleAttribute' on 'Element': '" + given + "' is not a valid attribute name.").c_str());
    const std::string* k = im.findAttr(n, given);
    bool had = k != nullptr, on = ci.argc > 1 && !ci.args[1].isUndef() ? ci.vm.toBool(ci.args[1]) : !had;
    if (on && !had) {
        std::string empty, key = attrToAdd(im, n, given, "toggleAttribute");
        im.changeAttribute(n, key, &empty);
    } else if (!on && had) {
        std::string key = *k;
        im.changeAttribute(n, key, nullptr);
        if (n->nsInfo) std::erase_if(n->nsInfo->attrs, [&](const auto& a) { return a.first == key; });
    }
    return Value::boolean(on);
}
JSFN(getAttributeNames) {
    Node* n = thisElem(ci);
    JSArray* a = ci.vm.newArray();
    for (auto& at : n->attrs) a->elems.push_back(val8(ci.vm, attr_dom_name(n, at.first)));
    return V(a);
}
// __attrInfo(element, i): its i-th attribute as [namespace, prefix, local name, qualified name, value], null past
// the last; i -1, how many it has; i -2, note that Attr nodes are made for it (its attributes' removals are told)
JSFN(attrInfoFn) {
    Vm& vm = ci.vm;
    Node* e = toNode(ci.arg(0));
    if (!e || e->type != Node::T::Element) return Value::null();
    int i = vm.toInt32(ci.arg(1));
    if (i == -1) return Value::i32((int)e->attrs.size());
    if (i == -2) {
        e->attrNodes = true;
        return Value::undef();
    }
    if (i < 0 || (size_t)i >= e->attrs.size()) return Value::null();
    const auto& [stored, value] = e->attrs[i];
    std::string space = attr_namespace(e, stored), local = attr_local(e, stored), dom = attr_dom_name(e, stored);
    JSArray* out = vm.newArray();
    out->elems = {space.empty() ? Value::null() : val8(vm, space), local == dom ? Value::null() : val8(vm, dom.substr(0, dom.find(':'))),
                  val8(vm, local), val8(vm, dom), val8(vm, value)};
    return V(out);
}
JSFN(attrHookSet) {
    I(ci.vm).attrHook = ci.arg(0);
    return Value::undef();
}
JSFN(blobHookSet) {
    I(ci.vm).blobHook = ci.arg(0);
    return Value::undef();
}
JSFN(xmlDocumentFn) {  // __xmlDocument(document): it is of an XML type (DOM 4.5), so names keep their case in it
    if (Node* d = toNode(ci.arg(0))) I(ci.vm).xmlDocuments.insert(d);
    return Value::undef();
}
// Properties that mirror an attribute. data: attribute name, data2: 0 text, 1 boolean, 2 URL, 3 number.
[[noreturn]] void throwDom(Impl& im, const char* name, const char* message);  // (below)
// The rules for parsing floating-point number values (HTML 2.3.4.3); false when there is none, or it is not finite
bool htmlDouble(const std::string& s, double& out) {
    size_t i = 0;
    while (i < s.size() && isws(s[i])) ++i;
    size_t start = i;
    if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
    bool digits = false;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i, digits = true;
    if (i + 1 < s.size() && s[i] == '.' && s[i + 1] >= '0' && s[i + 1] <= '9') {
        ++i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        digits = true;
    }
    if (!digits) return false;
    size_t end = i;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        size_t j = i + 1;
        if (j < s.size() && (s[j] == '-' || s[j] == '+')) ++j;
        if (j < s.size() && s[j] >= '0' && s[j] <= '9') {
            while (j < s.size() && s[j] >= '0' && s[j] <= '9') ++j;
            end = j;
        }
    }
    std::string text = s.substr(start, end - start);
    if (!text.empty() && text[0] == '+') text.erase(0, 1);
    out = strtod(text.c_str(), nullptr);
    if (out == 0) out = 0;  // -0 is 0
    return std::isfinite(out);
}
bool focusableByDefault(const Node* n) {  // tabIndex's default 0 (HTML 6.6.3)
    if (n->ns == 1) return n->name == "a";
    static const std::unordered_set<std::string> names{"a", "area", "button", "frame", "iframe", "input", "object", "select", "textarea"};
    return names.count(n->name) || (n->name == "summary" && details_of_summary(n));
}
JSFN(reflectGet) {  // data2: the ReflSpec
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = thisElem(ci);
    const ReflSpec& r = im.reflSpecs[(size_t)ci.callee->data2.asInt()];
    const std::string* v = n->attr(r.attr);
    double num = 0;
    switch (r.kind) {
        case RK_Bool: return Value::boolean(v != nullptr);
        case RK_URL:
        case RK_URLOrDocument: {
            if (r.kind == RK_URLOrDocument && (!v || v->empty())) return val8(vm, im.doc.url);
            if (!v) return V(vm.a.empty);
            std::string url = resolve_url(im.doc.baseUrl, *v);
            return val8(vm, url.empty() ? *v : url);
        }
        case RK_Long:
        case RK_TabIndex:
            if (v && htmlInteger(*v, num) && num >= -2147483648.0 && num <= 2147483647.0) return Value::num(num);
            return Value::num(r.kind == RK_TabIndex ? (focusableByDefault(n) ? 0 : -1) : r.def);
        case RK_NonNegative:
            return Value::num(v && htmlInteger(*v, num) && num >= 0 && num <= 2147483647.0 ? num : r.def);
        case RK_Unsigned:
        case RK_Positive:
            if (v && htmlInteger(*v, num) && num >= (r.kind == RK_Positive ? 1 : 0) && num <= 2147483647.0) return Value::num(num);
            return Value::num(r.def);
        case RK_Clamped:
            if (!v || !htmlInteger(*v, num) || num < 0) return Value::num(r.def);
            return Value::num(std::min(std::max(num, r.lo), r.hi));
        case RK_Double: return Value::num(v && htmlDouble(*v, num) ? num : r.def);
        case RK_Enum:
        case RK_NullableEnum: {
            if (!v) return r.kind == RK_NullableEnum ? Value::null() : val8(vm, r.missing);
            std::string value = lower(*v);
            for (auto& k : r.keywords)
                if (k == value) return val8(vm, k);
            return val8(vm, r.invalid);
        }
        default: return v ? val8(vm, *v) : V(vm.a.empty);
    }
}
JSFN(reflectSet) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = thisElem(ci);
    const ReflSpec& r = im.reflSpecs[(size_t)ci.callee->data2.asInt()];
    std::string value;
    switch (r.kind) {
        case RK_Bool: {
            std::string empty;
            im.changeAttribute(n, r.attr, vm.toBool(ci.arg(0)) ? &empty : nullptr);
            return Value::undef();
        }
        case RK_Long:
        case RK_TabIndex: value = std::to_string(vm.toInt32(ci.arg(0))); break;
        case RK_NonNegative: {
            int32_t i = vm.toInt32(ci.arg(0));
            if (i < 0) throwDom(im, "IndexSizeError", "The value is negative");
            value = std::to_string(i);
            break;
        }
        case RK_Unsigned:
        case RK_Positive:
        case RK_Clamped: {
            uint32_t u = vm.toUint32(ci.arg(0));
            if (r.kind == RK_Positive && u == 0) throwDom(im, "IndexSizeError", "The value is not positive");
            value = std::to_string(u > 2147483647u ? (uint32_t)r.def : u);
            break;
        }
        case RK_Double: {
            double d = vm.toNumber(ci.arg(0));
            if (!std::isfinite(d)) vm.throwError(Err::TypeError, "The value is not a finite number");
            value = str8(vm, Value::num(d));
            break;
        }
        case RK_NullableEnum:
            if (ci.arg(0).isNull()) {
                im.changeAttribute(n, r.attr, nullptr);
                return Value::undef();
            }
            value = str8(vm, ci.arg(0));
            break;
        default: value = str8(vm, ci.arg(0));
    }
    im.changeAttribute(n, r.attr, &value);
    return Value::undef();
}
JSFN(innerHTMLGet) {
    std::string out;
    const Node* n = thisNode(ci);
    for (auto& k : (n->content ? n->content.get() : n)->kids) serialize(k.get(), out);
    return val8(ci.vm, out);
}
JSFN(imageCurrentSrc) {  // HTMLImageElement.currentSrc (HTML 4.8.4.3): the URL of the source it selected
    Node* n = thisElem(ci);
    std::string source = image_source(n);
    return val8(ci.vm, source.empty() ? source : resolve_url(I(ci.vm).doc.baseUrl, source));
}
JSFN(imageInfo) {  // HTMLImageElement: data 0 naturalWidth, 1 naturalHeight, 2 complete
    int w = 0, h = 0;
    bool complete = I(ci.vm).client.imageSize(thisElem(ci), w, h);
    int which = ci.callee->data.asInt();
    return which == 2 ? Value::boolean(complete) : Value::i32(which == 0 ? w : h);
}
JSFN(templateContent) { return I(ci.vm).wrap(thisElem(ci)->content.get()); }  // HTMLTemplateElement.prototype.content
JSFN(innerHTMLSet) {
    I(ci.vm).setInner(thisElem(ci), ci.arg(0).isNull() ? "" : str8(ci.vm, ci.arg(0)));
    return Value::undef();
}
JSFN(outerHTMLGet) {
    std::string out;
    serialize(thisElem(ci), out);
    return val8(ci.vm, out);
}
JSFN(outerHTMLSet) {
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    if (!n->parent) return Value::undef();
    Node* tmp = im.newElement("div");
    im.setInner(tmp, str8(ci.vm, ci.arg(0)));
    std::vector<Node*> kids;
    for (auto& k : tmp->kids) kids.push_back(k.get());
    for (Node* k : kids) im.insert(n->parent, k, n);
    im.remove(n);
    return Value::undef();
}
JSFN(insertAdjacent) {  // data: 0 HTML, 1 element, 2 text
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    std::string where = lower(str8(ci.vm, ci.arg(0)));
    int kind = ci.callee->data.asInt();
    std::vector<Node*> items;
    if (kind == 0) {
        Node* tmp = im.newElement(n->name == "tr" || n->name == "tbody" || n->name == "table" ? n->name : std::string("div"));
        im.setInner(tmp, str8(ci.vm, ci.arg(1)));
        for (auto& k : tmp->kids) items.push_back(k.get());
    } else if (kind == 1) {
        items.push_back(argNode(ci, 1, "insertAdjacentElement"));
    } else
        items.push_back(im.newText(str8(ci.vm, ci.arg(1))));
    Node* parent = where == "afterbegin" || where == "beforeend" ? n : n->parent;
    if (!parent) return Value::null();
    Node* before = where == "beforebegin" ? n : where == "afterbegin" ? edgeChild(n, false, false) : where == "afterend" ? sibling(n, 1, false) : nullptr;
    for (Node* it : items) im.insert(parent, it, before);
    return kind == 1 ? ci.arg(1) : Value::undef();
}

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
};
// Whether an element has a box from the last layout: one that has left the document has none, though it keeps the
// box it had, as layout no longer reaches it
bool laidOut(Impl& im, const Node* n) { return n->hasBox && im.connected(n); }
Box boxOf(Impl& im, Node* n) {
    layoutForScript(im);
    Box b;
    if (laidOut(im, n)) b = {n->bx, n->by, n->bw, n->bh};
    return b;
}
JSFN(getBoundingClientRect) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Box b = boxOf(im, thisElem(ci));
    float vw, vh, sy;
    im.client.viewport(vw, vh, sy);
    JSObject* r = vm.newObject();
    double y = b.y - sy;
    const char* names[] = {"x", "y", "width", "height", "left", "top", "right", "bottom"};
    double vals[] = {b.x, y, b.w, b.h, b.x, y, b.x + b.w, y + b.h};
    for (int i = 0; i < 8; ++i) vm.def(r, names[i], Value::num(vals[i]), PF_ALL);
    return V(r);
}
JSFN(lineMoveFn) {  // __lineMove(node, offset, how): [node, offset] a line up (0) or down (1), or to the line's start (2) or end (3)
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = toNode(ci.arg(0));
    if (!n) return Value::null();
    layoutForScript(im);
    Node* to = nullptr;
    uint32_t at = 0;
    if (!im.client.lineMove(n, vm.toUint32(ci.arg(1)), vm.toInt32(ci.arg(2)), to, at) || !to) return Value::null();
    JSArray* a = vm.newArray();
    Value keep = V(a);
    a->elems.push_back(im.wrap(to));
    a->elems.push_back(Value::i32((int)at));
    return keep;
}
JSFN(textRectsFn) {  // __textRects(text, from, to): [x, y, w, h, ...] of those characters, in the viewport's coordinates
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = toNode(ci.arg(0));
    JSArray* a = vm.newArray();
    Value keep = V(a);
    if (!n || n->type != Node::T::Text) return keep;
    layoutForScript(im);
    std::vector<float> rects;
    im.client.textRects(n, vm.toUint32(ci.arg(1)), vm.toUint32(ci.arg(2)), rects);
    float vw, vh, sy;
    im.client.viewport(vw, vh, sy);
    for (size_t i = 0; i + 3 < rects.size(); i += 4)
        for (int k = 0; k < 4; ++k) a->elems.push_back(Value::num(k == 1 ? rects[i + 1] - sy : rects[i + k]));
    return keep;
}
JSFN(getBBoxFn) {  // SVGGraphicsElement.getBBox() (SVG 2, 8.10)
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = thisElem(ci);
    layoutForScript(im);
    float box[4] = {0, 0, 0, 0};
    im.client.svgBBox(n, box);
    JSObject* r = vm.newObject();
    const char* names[] = {"x", "y", "width", "height"};
    for (int i = 0; i < 4; ++i) vm.def(r, names[i], Value::num(box[i]), PF_ALL);
    return V(r);
}
// __boxSizes(element): what a ResizeObserver needs of an element (Resize Observer 1, 3.4.3 and 3.4.6): [its depth in
// the flat tree, its border box's inline and block size, its content box's, the content box's in device pixels, and
// the x, y, width and height of its contentRect]. An element with no box, or a non-replaced inline one, has 0 for
// each; an SVG element inside an <svg>, which has no CSS box, its bounding box (getBBox) for each size, its contentRect
// at 0, 0. In device pixels the content box covers the pixels between its edges rounded, so that it depends on where
// the box is as well as on its size.
JSFN(boxSizesFn) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = toNode(ci.arg(0));
    JSArray* a = vm.newArray();
    Value keep = V(a);
    if (!n) return keep;
    layoutForScript(im);
    int depth = 0;
    for (const Node* p = n; p; p = flat_parent(p))
        if (p->type == Node::T::Element) ++depth;
    float dpr = im.client.windowGeometry().dpr;
    float border[2] = {0, 0}, content[2] = {0, 0}, device[2] = {0, 0}, rect[4] = {0, 0, 0, 0};
    const Node* up = flat_parent(n);
    const Style* s = n->style.get();
    if (n->ns == 1 && up && up->type == Node::T::Element && up->ns == 1) {
        float box[4] = {0, 0, 0, 0};
        if (im.client.svgBBox(n, box)) {
            border[0] = content[0] = rect[2] = box[2];
            border[1] = content[1] = rect[3] = box[3];
            device[0] = std::round(box[2] * dpr), device[1] = std::round(box[3] * dpr);
        }
    } else if (laidOut(im, n) && s && !(s->display == Display::Inline && !replaced_like(n))) {
        // (a replaced element's padding is laid out against 0, as layout's replacedEdges() does)
        float pad[4];
        for (int i = 0; i < 4; ++i) pad[i] = replaced_like(n) ? std::max(0.f, s->padding[i].resolve(0)) : n->pad[i];
        float w = std::max(0.f, n->bw - s->border[1] - s->border[3] - pad[1] - pad[3]);
        float h = std::max(0.f, n->bh - s->border[0] - s->border[2] - pad[0] - pad[2]);
        float x = n->bx + s->border[3] + pad[3], y = n->by + s->border[0] + pad[0];
        float dw = std::round((x + w) * dpr) - std::round(x * dpr), dh = std::round((y + h) * dpr) - std::round(y * dpr);
        bool vertical = s->writingMode != 0;  // (the inline axis is vertical)
        border[0] = vertical ? n->bh : n->bw, border[1] = vertical ? n->bw : n->bh;
        content[0] = vertical ? h : w, content[1] = vertical ? w : h;
        device[0] = vertical ? dh : dw, device[1] = vertical ? dw : dh;
        rect[0] = pad[3], rect[1] = pad[0], rect[2] = w, rect[3] = h;
    }
    a->elems.push_back(Value::i32(depth));
    for (float v : border) a->elems.push_back(Value::num(v));
    for (float v : content) a->elems.push_back(Value::num(v));
    for (float v : device) a->elems.push_back(Value::num(v));
    for (float v : rect) a->elems.push_back(Value::num(v));
    return keep;
}
// SVGTextContentElement (SVG 2, 11.13): getComputedTextLength(), getNumberOfChars() and getSubStringLength(charnum,
// nchars) (data 0, 1, 2), of what the element draws (0 when it draws nothing)
JSFN(svgTextContentFn) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = thisElem(ci);
    int which = ci.callee->data.asInt();
    layoutForScript(im);
    float advance = 0;
    uint32_t chars = 0;
    uint32_t from = 0, count = UINT32_MAX;
    if (which == 2) {
        if (ci.argc < 2) vm.throwError(Err::TypeError, "Failed to execute 'getSubStringLength' on 'SVGTextContentElement': 2 arguments required.");
        from = (uint32_t)vm.toUint32(ci.arg(0)), count = (uint32_t)vm.toUint32(ci.arg(1));
    }
    im.client.svgTextExtent(n, from, count, advance, chars);
    if (which == 2 && from >= chars) {
        std::string message = "Failed to execute 'getSubStringLength' on 'SVGTextContentElement': The charnum provided (" + std::to_string(from) +
                              ") is greater than or equal to the maximum bound (" + std::to_string(chars) + ").";
        throwDom(im, "IndexSizeError", message.c_str());
    }
    return which == 1 ? Value::num(chars) : Value::num(advance);
}
JSFN(getClientRects) {  // one rectangle per box; none for an element that is not rendered (CSSOM View 6)
    Node* n = thisElem(ci);
    layoutForScript(I(ci.vm));
    JSArray* a = ci.vm.newArray();
    Value keep = V(a);
    if (laidOut(I(ci.vm), n)) a->elems.push_back(getBoundingClientRect(ci));
    return keep;
}
JSFN(metric) {  // data: 0 width, 1 height, 2 left, 3 top (offset*), 5 scrollHeight, 6 scrollWidth, 7 clientWidth,
                // 8 clientHeight, 9 clientLeft, 10 clientTop
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    int w = ci.callee->data.asInt();
    Box b = boxOf(im, n);
    // CSSOM View 7: the root (the body in quirks mode) reports the viewport for clientWidth and clientHeight, and its
    // scrolling area for scrollWidth and scrollHeight; the page scrolls down only
    if ((w == 5 || w == 6 || w == 7 || w == 8) && n == (im.doc.quirks ? im.doc.body : im.doc.html)) {
        float vw, vh, sy;
        im.client.viewport(vw, vh, sy);
        if (w == 5) return Value::num(std::round(std::max({vh, im.client.pageHeight(), b.h})));
        return Value::num(std::round(w == 8 ? vh : vw));
    }
    if (w >= 5) {
        // the padding box (no box, or an inline one: 0), the border widths, and the scrolling area: the padding box
        // and what overflows it
        const Style* s = n->style.get();
        if (!laidOut(im, n) || !s || (s->display == Display::Inline && !replaced_like(n))) return Value::i32(0);
        float padW = std::max(0.f, b.w - s->border[1] - s->border[3]), padH = std::max(0.f, b.h - s->border[0] - s->border[2]);
        switch (w) {
            case 5: return Value::num(std::round(padH + n->scrollRange));
            case 6: return Value::num(std::round(padW + n->scrollRangeX));
            case 7: return Value::num(std::round(padW));
            case 8: return Value::num(std::round(padH));
            case 9: return Value::num(std::round(s->border[3]));
            default: return Value::num(std::round(s->border[0]));
        }
    }
    if ((w == 2 || w == 3) && n == im.doc.body) return Value::i32(0);  // (offsetLeft and offsetTop of the body)
    return Value::num(std::round(w == 0 ? b.w : w == 1 ? b.h : w == 2 ? b.x : b.y));
}
// __scrollTop(element[, offset]) (CSSOM View, scrollTop): how far the element is scrolled down. With an offset it
// scrolls the element there, as far as it can go, and says whether it moved, which is when the caller owes the
// element a scroll event. The root element stands for the page, and the shell tells the document about that.
JSFN(cssSupportsFn) { return Value::boolean(css_supports(str8(ci.vm, ci.arg(0)))); }  // __cssSupports(condition)
JSFN(scrollTopFn) {  // data: 0 scrollTop, 1 scrollLeft (the page does not scroll across)
    Impl& im = I(ci.vm);
    Node* n = toNode(ci.arg(0));
    bool across = ci.callee->data.asInt() == 1;
    if (!n || n->type != Node::T::Element) ci.vm.throwError(Err::TypeError, across ? "scrollLeft: not an Element" : "scrollTop: not an Element");
    layoutForScript(im);
    bool page = n == im.doc.html;
    float vw, vh, pageY;
    im.client.viewport(vw, vh, pageY);
    float& at = across ? n->scrollLeft : n->scrollTop;
    float was = page ? (across ? 0 : pageY) : at;
    if (ci.argc < 2) return Value::num(was);
    float to = (float)ci.vm.toNumber(ci.arg(1));
    if (page) {
        if (!across) im.client.scrollTo(to);
        return Value::boolean(false);
    }
    // (across in right-to-left content: from 0 at the right to minus the range)
    bool rtl = across && n->style && n->style->rtl;
    to = rtl ? std::clamp(to, -n->scrollRangeX, 0.f) : std::clamp(to, 0.f, across ? n->scrollRangeX : n->scrollRange);
    if (to == was) return Value::boolean(false);
    at = to;
    im.client.elementScrolled();
    return Value::boolean(true);
}
JSFN(offsetParent) {
    Node* n = thisElem(ci);
    return I(ci.vm).wrap(n->name == "body" || n->name == "html" ? nullptr : I(ci.vm).doc.body);
}
JSFN(scrollIntoView) {
    Impl& im = I(ci.vm);
    Box b = boxOf(im, thisElem(ci));
    im.client.scrollTo(b.y);
    return Value::undef();
}
JSFN(elementFocus) {
    I(ci.vm).client.focusNode(thisElem(ci));
    return Value::undef();
}
JSFN(elementBlur) {
    Impl& im = I(ci.vm);
    if (im.client.focusedNode() == thisElem(ci)) im.client.focusNode(nullptr);
    return Value::undef();
}
Node* formOf(Node* n) { return form_owner(n); }
bool isSubmitButton(const Node* n) {
    std::string type = n->attr("type") ? lower(*n->attr("type")) : "";
    return (n->name == "button" && (type.empty() || type == "submit")) || (n->name == "input" && (type == "submit" || type == "image"));
}
// __reportError(e): reports an exception nothing caught (HTML 8.1.4.6, with an error event); data 1, __printError(e):
// only prints it the way such an exception is printed
JSFN(reportErrorFn) {
    Impl& im = I(ci.vm);
    if (ci.callee->data.isInt() && ci.callee->data.asInt() == 1) {
        im.printUncaught(ci.arg(0));
        return Value::undef();
    }
    ci.vm.pending = ci.arg(0);
    im.reportError();
    return Value::undef();
}
JSFN(deferredRun) {  // runs one deferred classic script; the callee's data is its index
    Impl& im = I(ci.vm);
    size_t i = (size_t)ci.callee->data.asInt();
    if (i < im.deferred.size() && !im.dead) {
        const ScriptSource& s = im.deferred[i];
        im.runCode(s.node, s.code, s.url, s.line, s.column, s.muted);
    }
    return Value::undef();
}
JSFN(deferredDone) {  // every deferred script has run
    Impl& im = I(ci.vm);
    if (im.loadPending) {
        im.loadPending = false;
        im.loadDue = true;
        im.client.wake(0);
    }
    return Value::undef();
}
JSFN(elementClick) {
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    if (n->attr("disabled")) return Value::undef();
    Value ev = im.makeEvent("click", true, true);
    ((JSHost*)ev.asObject())->flagD = false;  // (a synthetic pointer event with the not trusted flag: HTML 6.6.?, click())
    if (!im.fire(n, ev)) return Value::undef();
    for (Node* a = n; a; a = a->parent) {  // a click inside a link follows it; inside a summary, opens or closes its details
        if (a->is("a") && a->attr("href")) {
            im.client.followHyperlink(a);
            return Value::undef();
        }
        if (Node* details = details_of_summary(a)) {
            std::string empty;
            im.changeAttribute(details, "open", details->attr("open") ? nullptr : &empty);
            return Value::undef();
        }
    }
    if (isSubmitButton(n) && formOf(n)) {
        if (im.submitSteps(formOf(n), n)) im.client.submitForm(formOf(n), n);
    } else if ((n->is("button") || (n->is("input") && (input_type(n) == "button" || input_type(n) == "reset" || input_type(n) == "submit"))) &&
               im.overlayHooks.isObject()) {
        Value hook = im.vm.get(im.overlayHooks, "activated"), arg = im.wrap(n);  // a reset, or a popovertarget
        if (im.vm.isCallable(hook)) im.vm.call(hook, Value::undef(), &arg, 1);
    } else if (n->is("input") && (input_type(n) == "file" || input_type(n) == "color") && im.connected(n)) {
        im.client.openPicker(n);  // (a date input's calendar opens from its ▾ or showPicker(), as in other browsers)
    } else if (n->is("input") && (input_type(n) == "checkbox" || input_type(n) == "radio") && im.connected(n)) {
        bool radio = input_type(n) == "radio";
        if (radio) uncheck_radio_group(n);
        set_control_checked(n, radio ? true : !control_checked(n));
        im.client.controlChanged(n);
        im.fire(n, im.makeEvent("input", true, false));
        im.fire(n, im.makeEvent("change", true, false));
        im.changed(n);
    }
    return Value::undef();
}
JSFN(formSubmit) {  // data: 0 submit(), 1 requestSubmit(submitter)
    Impl& im = I(ci.vm);
    Node* form = thisElem(ci);
    if (!form->is("form")) illegal(ci, "a form");
    Node* submitter = toNode(ci.arg(0));
    if (ci.callee->data.asInt() == 1 && !im.submitSteps(form, submitter)) return Value::undef();  // submit() skips them
    im.client.submitForm(form, submitter);
    return Value::undef();
}
// A textarea's API value (HTML 4.10.11): its raw value with every CR LF and CR made an LF
std::wstring apiValue(const Node* n, std::wstring v) {
    if (!n->is("textarea")) return v;
    std::wstring out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == L'\r') {
            out += L'\n';
            if (i + 1 < v.size() && v[i + 1] == L'\n') ++i;
        } else
            out += v[i];
    }
    return out;
}
Value wstrv(Vm& vm, const std::wstring& v) { return vm.strv(std::u16string(v.begin(), v.end())); }
JSFN(valueGet) {  // the value of inputs (by their value mode, HTML 4.10.5.1), textareas, selects, options and buttons
    Vm& vm = ci.vm;
    Node* n = thisElem(ci);
    const std::string* a = n->attr("value");
    if (n->is("input")) {
        switch (input_value_mode(n)) {
            case 'd': return a ? val8(vm, *a) : V(vm.a.empty);
            case 'o': return val8(vm, a ? *a : std::string("on"));
            case 'f': return V(vm.a.empty);  // (no file is ever chosen: C:\fakepath\ and its name otherwise)
            default: return wstrv(vm, control_value(n));
        }
    }
    if (n->is("textarea") || n->is("select") || n->is("option")) return wstrv(vm, apiValue(n, control_value(n)));
    return a ? val8(vm, *a) : V(vm.a.empty);
}
JSFN(valueSet) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = thisElem(ci);
    const std::u16string& s = vm.toStr16(ci.arg(0));
    std::wstring value(s.begin(), s.end());
    char mode = n->is("input") ? input_value_mode(n) : n->is("textarea") || n->is("select") ? 'v' : 'd';
    if (mode == 'f') {
        if (!s.empty()) throwDom(im, "InvalidStateError", "An input of type file only takes the empty string");
        return Value::undef();
    }
    if (mode == 'v') {
        std::wstring before = n->is("select") ? L"" : control_value(n);
        set_control_value(n, apiValue(n, value));
        if (!n->is("select") && control_value(n) != before) {  // (4.10.5.4: the cursor goes to the end, nothing selected)
            uint32_t len = (uint32_t)control_value(n).size();
            im.client.setTextSelection(n, len, len, 0);
        }
        im.client.controlChanged(n);
    } else {
        std::string text = utf16to8(s);
        im.changeAttribute(n, "value", &text);
    }
    im.changed(n);
    return Value::undef();
}
JSFN(checkedGet) { return Value::boolean(control_checked(thisElem(ci))); }
JSFN(checkedSet) {
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    bool on = ci.vm.toBool(ci.arg(0));
    if (on && input_type(n) == "radio") uncheck_radio_group(n);
    set_control_checked(n, on);
    im.client.controlChanged(n);
    im.changed(n);
    return Value::undef();
}
JSFN(registerPropertyFn) {  // __registerProperty(name, syntax, inherits, initialValue or null): 0, 1 SyntaxError, 2 taken
    Impl& im = I(ci.vm);
    std::string initial = ci.arg(3).isNullish() ? std::string() : str8(ci.vm, ci.arg(3));
    int r = register_property(im.doc, str8(ci.vm, ci.arg(0)), str8(ci.vm, ci.arg(1)), ci.vm.toBool(ci.arg(2)),
                              ci.arg(3).isNullish() ? nullptr : &initial);
    if (r == 0) {
        im.doc.restyleAll = true;  // (every element may take its initial value)
        im.client.domChanged();
    }
    return Value::i32(r);
}
JSFN(propertyRuleFn) {  // __propertyRule(prelude, block): [name, syntax, inherits, initial value or null], or null
    PropertyRuleDescriptors d;
    if (!property_rule(str8(ci.vm, ci.arg(0)), str8(ci.vm, ci.arg(1)), d)) return Value::null();
    JSArray* a = ci.vm.newArray();
    a->elems = {val8(ci.vm, d.name), val8(ci.vm, d.syntax), Value::boolean(d.inherits), d.hasInitial ? val8(ci.vm, d.initial) : Value::null()};
    return V(a);
}
std::vector<uint8_t> bytesArg(Value v);
JSFN(fontFaceFn) {  // __fontFace(family, bytes): a loaded FontFace of document.fonts, for the page's text
    std::vector<uint8_t> b = bytesArg(ci.arg(1));
    I(ci.vm).client.addFontFace(str8(ci.vm, ci.arg(0)), std::string(b.begin(), b.end()));
    return Value::undef();
}
JSFN(mediaPseudoFn) {  // __mediaPseudo(element, MS_ bits): a media element's states now; restyled when they change
    Node* n = toNode(ci.arg(0));
    uint8_t bits = (uint8_t)ci.vm.toInt32(ci.arg(1));
    if (n && n->type == Node::T::Element && n->mediaState != bits) {
        n->mediaState = bits;
        I(ci.vm).changed(n);
    }
    return Value::undef();
}
JSFN(validityFn) {  // __validity(element[, message]): its V_ bits; with a message, sets its custom validity first
    Impl& im = I(ci.vm);
    Node* n = toNode(ci.arg(0));
    if (!n || n->type != Node::T::Element) return Value::i32(0);
    if (ci.argc > 1) {
        std::u16string m = ci.vm.toStr16(ci.arg(1));
        if (!n->control) n->control = std::make_unique<ControlState>();
        n->control->customError.assign(m.begin(), m.end());
        im.changed(n);
    }
    return Value::i32(control_validity(n) | (validation_candidate(n) ? 0x10000 : 0));
}
JSFN(indeterminateGet) { Node* n = thisElem(ci); return Value::boolean(n->control && n->control->indeterminate); }
JSFN(indeterminateSet) {
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    if (!n->control) n->control = std::make_unique<ControlState>();
    n->control->indeterminate = ci.vm.toBool(ci.arg(0));
    im.client.controlChanged(n);
    im.changed(n);
    return Value::undef();
}
JSFN(optionTextGet) { return val8(ci.vm, option_text(thisElem(ci))); }
JSFN(selectedGet) { return Value::boolean(option_selected(thisElem(ci))); }  // HTMLOptionElement.selected
JSFN(selectedSet) {
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    set_option_selected(n, ci.vm.toBool(ci.arg(0)));
    im.client.controlChanged(n);
    im.changed(n);
    return Value::undef();
}
JSFN(selectedIndexGet) { return Value::i32(selected_index(thisElem(ci))); }
JSFN(selectedIndexSet) {
    Impl& im = I(ci.vm);
    Node* n = thisElem(ci);
    set_selected_index(n, ci.vm.toInt32(ci.arg(0)));
    im.client.controlChanged(n);
    im.changed(n);
    return Value::undef();
}
JSFN(formReset) {  // HTMLFormElement.reset() (HTML 4.10.22): a reset event, and the reset of each control it owns
    Impl& im = I(ci.vm);
    Node* form = thisElem(ci);
    if (!im.fire(form, im.makeEvent("reset", true, true))) return Value::undef();
    Node* root = form;
    while (root->parent) root = root->parent;
    eachElement(root, [&](Node* e) {
        if ((e->is("input") || e->is("textarea") || e->is("select")) && formOf(e) == form) {
            reset_control(e);
            im.client.controlChanged(e);
        } else if (form_associated_custom(e) && e->ceState == 1 && formOf(e) == form) {
            im.enqueueReaction({e, 5});  // (its formResetCallback)
        }
        return true;
    });
    im.changed(form);
    return Value::undef();
}
JSFN(formGet) {
    Node* form = formOf(thisElem(ci));
    return form ? I(ci.vm).wrap(form) : Value::null();
}


// ---- style and dataset: objects whose properties live in an attribute
std::string kebab(const std::u16string& name) {
    std::string out;
    for (char16_t c : name) {
        if (c >= 'A' && c <= 'Z') {
            out += '-';
            out += (char)(c + 32);
        } else
            out += (char)c;
    }
    return out;
}
std::string cssName(const std::u16string& prop) {
    if (prop == u"cssFloat") return "float";
    if (prop.find(u'-') != std::u16string::npos) return utf16to8(prop);
    std::string k = kebab(prop);
    if (k.rfind("webkit-", 0) == 0 || k.rfind("moz-", 0) == 0 || k.rfind("ms-", 0) == 0) k = "-" + k;
    return k;
}
// An element's style attribute as the declaration block CSSOM keeps (6.7): longhands, serialized, invalid ones dropped
std::vector<Decl> styleBlock(const Node* n) {
    const std::string* st = n->attr("style");
    return st ? css_block(parse_decls(*st)) : std::vector<Decl>{};
}
std::string styleValue(const Node* n, const std::string& name) { return css_block_value(styleBlock(n), name); }
// CSSOM 6.7.3 setProperty() and removeProperty(): the block changed (a value that does not parse is dropped), then
// written back to the attribute serialized
void setStyleProp(Impl& im, Node* n, const std::string& name, const std::string& value, bool important = false) {
    std::vector<Decl> block = styleBlock(n);
    if (value.empty()) css_block_remove(block, name);
    else if (!css_block_set(block, name, value, important)) return;
    std::string out = css_block_text(block);
    im.changeAttribute(n, "style", &out);
}
// Whether a name is the prototype chain's (toString, valueOf, the interface's own members) rather than one that lives in
// the attribute
bool ownsKey(JSObject* o, PropKey k) {
    if (!k.isString()) return true;
    for (JSObject* p = o->proto; p; p = p->proto)
        if (p->find(k)) return true;
    return false;
}
bool styleHookGet(Vm& vm, JSObject* o, PropKey k, Value& out) {
    if (k.isIndex()) {  // (style[i]: its i-th longhand, as item())
        auto block = styleBlock((Node*)((JSHost*)o)->ptr);
        if (k.asIndex() >= block.size()) return false;
        out = val8(vm, block[k.asIndex()].prop);
        return true;
    }
    if (ownsKey(o, k)) return false;
    std::string name = cssName(k.str()->s);
    if (name.rfind("--", 0) == 0 || !css_property_known(name)) return false;  // (a style's properties are the CSS ones: CSSOM 6.7.1)
    out = val8(vm, styleValue((Node*)((JSHost*)o)->ptr, name));
    return true;
}
bool styleHookSet(Vm& vm, JSObject* o, PropKey k, Value v) {
    if (ownsKey(o, k)) return false;
    if (std::string name = cssName(k.str()->s); name.rfind("--", 0) == 0 || !css_property_known(name)) return false;
    // [CEReactions] like the operations: an assignment is no call of a native function, so it gets its own queue here
    I(vm).withReactions([&] { setStyleProp(I(vm), (Node*)((JSHost*)o)->ptr, cssName(k.str()->s), v.isNullish() ? "" : str8(vm, v)); });
    return true;
}
void styleHookKeys(Vm&, JSObject* o, std::vector<PropKey>& out) {  // (its own properties are the indices: WebIDL 3.9)
    size_t n = styleBlock((Node*)((JSHost*)o)->ptr).size();
    for (uint32_t i = 0; i < n; ++i) out.push_back(PropKey::index(i));
}
const HostHooks kStyleHooks{styleHookGet, styleHookSet, nullptr, styleHookKeys};
Value& keptOnWrapper(Impl& im, Node* n, size_t at);  // (below)
constexpr size_t kStyleSlot = 70, kDatasetSlot = 71;  // (where the wrapper keeps them: after the token lists)
JSFN(styleGet) {  // ([SameObject])
    Vm& vm = ci.vm;
    Node* n = thisElem(ci);
    Value& kept = keptOnWrapper(I(vm), n, kStyleSlot);
    if (kept.isUndef()) {
        JSHost* h = vm.alloc<JSHost>();
        h->hostKind = HK_Style;
        h->ptr = n;
        h->proto = I(vm).styleProto;
        h->hooks = &kStyleHooks;
        kept = V(h);
    }
    return kept;
}
JSFN(styleSet) {  // el.style = "color: red"
    std::string value = str8(ci.vm, ci.arg(0));
    I(ci.vm).changeAttribute(thisElem(ci), "style", &value);
    return Value::undef();
}
// A CSSStyleDeclaration (CSSOM 6.7): an element's style (HK_Style), or a computed style (HK_Computed: CSSOM 9), whose
// readonly flag is set, so that a change throws, and whose cssText is empty
JSHost* declarationHost(CallInfo& ci) {
    if (ci.thisv.isObject() && ci.thisv.asObject()->cls == Cls::Host)
        if (auto* h = (JSHost*)ci.thisv.asObject(); h->hostKind == HK_Style || h->hostKind == HK_Computed) return h;
    illegal(ci, "a CSSStyleDeclaration");
}
[[noreturn]] void computedReadOnly(Impl& im, const std::string& name) {
    std::string message = name.empty() ? "These styles are computed, and therefore read-only."
                                       : "These styles are computed, and therefore the '" + name + "' property is read-only.";
    throwDom(im, "NoModificationAllowedError", message.c_str());
}
std::string computedValue(Impl& im, JSHost* h, const std::string& name);  // (below)
size_t computedLength(Impl& im, JSHost* h);
// The property an operation names (CSSOM 6.7.3): a custom one as given, another in ASCII lowercase (no camel case)
std::string propertyArg(CallInfo& ci) {
    std::string name = str8(ci.vm, ci.arg(0));
    return name.rfind("--", 0) == 0 ? name : lower(name);
}
JSFN(styleSetProperty) {
    JSHost* h = declarationHost(ci);
    std::string name = propertyArg(ci);
    if (h->hostKind == HK_Computed) computedReadOnly(I(ci.vm), name);
    std::string priority = ci.arg(2).isUndef() ? "" : lower(str8(ci.vm, ci.arg(2)));
    if (!priority.empty() && priority != "important") return Value::undef();
    setStyleProp(I(ci.vm), (Node*)h->ptr, name, ci.arg(1).isNullish() ? "" : str8(ci.vm, ci.arg(1)), !priority.empty());
    return Value::undef();
}
JSFN(styleGetPropertyValue) {
    JSHost* h = declarationHost(ci);
    std::string name = propertyArg(ci);
    return val8(ci.vm, h->hostKind == HK_Computed ? computedValue(I(ci.vm), h, name) : styleValue((Node*)h->ptr, name));
}
JSFN(styleRemoveProperty) {
    JSHost* h = declarationHost(ci);
    std::string name = propertyArg(ci);
    if (h->hostKind == HK_Computed) computedReadOnly(I(ci.vm), name);
    std::string old = styleValue((Node*)h->ptr, name);
    setStyleProp(I(ci.vm), (Node*)h->ptr, name, "");
    return val8(ci.vm, old);
}
JSFN(styleCssTextGet) {
    JSHost* h = declarationHost(ci);
    return h->hostKind == HK_Computed ? V(ci.vm.a.empty) : val8(ci.vm, css_block_text(styleBlock((Node*)h->ptr)));
}
JSFN(styleLength) {
    JSHost* h = declarationHost(ci);
    return Value::i32((int)(h->hostKind == HK_Computed ? computedLength(I(ci.vm), h) : styleBlock((Node*)h->ptr).size()));
}
JSFN(styleItem) {
    JSHost* h = declarationHost(ci);
    double i = ci.vm.toNumber(ci.arg(0));
    if (h->hostKind == HK_Computed)
        return i >= 0 && i < computedLength(I(ci.vm), h) ? val8(ci.vm, css_computed_longhands()[(size_t)i]) : V(ci.vm.a.empty);
    auto block = styleBlock((Node*)h->ptr);
    return i >= 0 && i < block.size() ? val8(ci.vm, block[(size_t)i].prop) : V(ci.vm.a.empty);
}
JSFN(styleGetPropertyPriority) {
    JSHost* h = declarationHost(ci);
    bool important = false;
    if (h->hostKind == HK_Style) css_block_value(styleBlock((Node*)h->ptr), propertyArg(ci), &important);
    return val8(ci.vm, important ? "important" : "");
}
JSFN(styleParentRule) {  // (an element's style and a computed one have none)
    declarationHost(ci);
    return Value::null();
}
JSFN(cssBlockFn) {  // __cssBlock(op, declarations, property): of a rule's block, as element.style's: 0 a value, 1 its
                    // priority, 2 cssText, 3 the longhands' names; 4 whether the property takes the value in place of
                    // the declarations; 5 whether it is a CSS property a style has (not a custom one)
    Vm& vm = ci.vm;
    if (ci.vm.toInt32(ci.arg(0)) == 4) {
        std::vector<Decl> block;
        return Value::boolean(css_block_set(block, str8(vm, ci.arg(2)), str8(vm, ci.arg(1)), false));
    }
    if (ci.vm.toInt32(ci.arg(0)) == 5) {
        std::string name = str8(vm, ci.arg(2));
        return Value::boolean(name.rfind("--", 0) != 0 && css_property_known(name));
    }
    auto block = css_block(parse_decls(str8(vm, ci.arg(1))));
    int op = vm.toInt32(ci.arg(0));
    if (op == 2) return val8(vm, css_block_text(block));
    if (op == 3) {
        JSArray* a = vm.newArray();
        Value keep = V(a);
        for (auto& d : block) a->elems.push_back(val8(vm, d.prop));
        return keep;
    }
    bool important = false;
    std::string v = css_block_value(block, str8(vm, ci.arg(2)), &important);
    return op == 1 ? Value::boolean(important) : val8(vm, v);
}
JSFN(styleCssTextSet) {
    JSHost* h = declarationHost(ci);
    if (h->hostKind == HK_Computed) computedReadOnly(I(ci.vm), "");
    std::string value = str8(ci.vm, ci.arg(0));
    I(ci.vm).changeAttribute((Node*)h->ptr, "style", &value);
    return Value::undef();
}

std::string dataAttr(PropKey k) { return "data-" + kebab(k.str()->s); }
bool dataHookGet(Vm& vm, JSObject* o, PropKey k, Value& out) {
    if (!k.isString()) return false;
    const std::string* v = ((Node*)((JSHost*)o)->ptr)->attr(dataAttr(k));
    if (!v) return false;
    out = val8(vm, *v);
    return true;
}
bool dataHookSet(Vm& vm, JSObject* o, PropKey k, Value v) {
    if (!k.isString()) return false;
    std::string value = str8(vm, v);
    I(vm).withReactions([&] { I(vm).changeAttribute((Node*)((JSHost*)o)->ptr, dataAttr(k), &value); });
    return true;
}
bool dataHookDel(Vm& vm, JSObject* o, PropKey k) {
    if (!k.isString()) return false;
    I(vm).withReactions([&] { I(vm).changeAttribute((Node*)((JSHost*)o)->ptr, dataAttr(k), nullptr); });
    return true;
}
void dataHookKeys(Vm& vm, JSObject* o, std::vector<PropKey>& out) {
    for (auto& a : ((Node*)((JSHost*)o)->ptr)->attrs) {
        if (a.first.rfind("data-", 0) != 0) continue;
        std::u16string name;
        bool up = false;
        for (size_t i = 5; i < a.first.size(); ++i) {
            char c = a.first[i];
            if (c == '-') up = true;
            else name += (char16_t)(up && c >= 'a' && c <= 'z' ? c - 32 : c), up = false;
        }
        out.push_back(PropKey::of(vm.atom(std::u16string_view(name))));
    }
}
const HostHooks kDataHooks{dataHookGet, dataHookSet, dataHookDel, dataHookKeys};
JSFN(datasetGet) {  // ([SameObject])
    Node* n = thisElem(ci);
    Value& kept = keptOnWrapper(I(ci.vm), n, kDatasetSlot);
    if (kept.isUndef()) {
        JSHost* h = ci.vm.alloc<JSHost>();
        h->hostKind = HK_Dataset;
        h->ptr = n;
        Value proto = I(ci.vm).datasetProto;
        h->proto = proto.isObject() ? proto.asObject() : ci.vm.objectProto;
        h->hooks = &kDataHooks;
        kept = V(h);
    }
    return kept;
}

// ---- getComputedStyle
// The element whose box holds this element's box: its parent in the flat tree, since shadow roots and slots have no box.
const Node* boxParent(const Node* n) {
    const Node* p = flat_parent(n);
    while (p && (p->isShadowRoot() || p->name == "slot")) p = flat_parent(p);
    return p;
}
// The resolved value of a property (CSSOM 9, "Resolved Values") for the properties the style engine keeps. A property
// it does not keep reads as the element's inline declaration, or as nothing.
// Layout records an element's border box and nothing more, so width and height are the only used values there are.
// Margins, paddings and insets report their computed value instead: right for a length in px, while a percentage or
// `auto` reads as it was written, not in px.
// A <number> as CSSOM 6.7.2 serializes it: in decimal, rounded to six places, with no exponent and no trailing zeros.
std::string cssNumber(double v) {
    char buf[64];
    snprintf(buf, sizeof buf, "%.7g", v);  // values come from floats: drop the digits a float does not have first
    v = strtod(buf, nullptr);
    snprintf(buf, sizeof buf, "%.6f", v);
    std::string out = buf;
    out.erase(out.find_last_not_of('0') + 1);
    if (out.back() == '.') out.pop_back();
    return out == "-0" ? "0" : out;
}
// The resolved value of top, right, bottom or left (CSSOM 9): for a relatively positioned element its used value, where
// auto is the opposite inset negated or 0; for an absolutely positioned one, the distance from its margin box to the
// containing block's padding box; otherwise, and for an element with no box, the computed value
std::string usedInset(const Node* n, const Style& s, int side, const std::string& computed) {
    if (!n->hasBox || s.display == Display::None || s.display == Display::Contents) return computed;
    // differences of page coordinates, rounded to the 1/64 px other engines lay out in so float error does not show
    auto px = [](float v) { return cssNumber(std::round(v * 64) / 64) + "px"; };
    const Node* parent = n->parent && n->parent->hasBox ? n->parent : nullptr;
    if (s.position == 1) {
        int other = (side + 2) % 4;
        bool vertical = side == 0 || side == 2;
        float base = parent ? (vertical ? parent->bh : parent->bw) : 0;
        const Len &mine = s.inset[side], &theirs = s.inset[other];
        // over-constrained, the bottom and right insets give way (left to right text)
        bool mineWins = mine.u != Len::Auto && (theirs.u == Len::Auto || side == 0 || side == 3);
        if (mineWins) return px(mine.resolve(base));
        if (theirs.u != Len::Auto) return px(-theirs.resolve(base));
        return "0px";
    }
    if (s.position != 2) return computed;
    const Node* cb = nullptr;
    for (const Node* a = n->parent; a; a = a->parent)
        if (a->type == Node::T::Element && a->style && a->style->position != 0 && a->hasBox) {
            cb = a;
            break;
        }
    // with no positioned ancestor the containing block is the initial one, at the page origin; its size is the
    // viewport's, which is not known here, so right and bottom stay computed
    if (!cb && (side == 1 || side == 2)) return computed;
    float l = 0, t = 0, w = 0, h = 0;
    if (cb) {
        const Style& c = *cb->style;
        l = cb->bx + c.border[3];
        t = cb->by + c.border[0];
        w = cb->bw - c.border[1] - c.border[3];
        h = cb->bh - c.border[0] - c.border[2];
    }
    float m = s.margin[side].resolve(w);
    if (side == 0) return px(n->by - m - t);
    if (side == 3) return px(n->bx - m - l);
    if (side == 2) return px(t + h - (n->by + n->bh + m));
    return px(l + w - (n->bx + n->bw + m));
}
std::string resolvedValue(const Node* n, const Style& s, const std::string& name) {
    char buf[64];
    auto number = [&](float v, const char* unit) { return cssNumber(v) + unit; };
    // `keyword` is the name this property gives to Len::Auto or Len::None
    auto length = [&](const Len& l, const char* keyword) -> std::string {
        if (l.u == Len::Px) return number(l.v, "px");
        if (l.u != Len::Pct) return keyword;
        if (l.off == 0) return number(l.v, "%");
        snprintf(buf, sizeof buf, l.off < 0 ? "calc(%g%% - %gpx)" : "calc(%g%% + %gpx)", l.v, std::fabs(l.off));
        return buf;
    };
    auto shortest = [](const std::string* v) {  // four sides' values the shortest way (CSSOM 6.7.3)
        if (v[1] != v[3]) return v[0] + " " + v[1] + " " + v[2] + " " + v[3];
        if (v[0] != v[2]) return v[0] + " " + v[1] + " " + v[2];
        return v[0] == v[1] ? v[0] : v[0] + " " + v[1];
    };
    auto rgb = [&](const Color& given) {  // rgb(r, g, b), or rgba() when not opaque; currentcolor is the element's color
        const Color& c = given.a < 0 ? s.color : given;
        int r = int(c.r * 255 + .5f), g = int(c.g * 255 + .5f), bl = int(c.b * 255 + .5f);
        if (c.a >= 0.999f) snprintf(buf, sizeof buf, "rgb(%d, %d, %d)", r, g, bl);
        else snprintf(buf, sizeof buf, "rgba(%d, %d, %d, %g)", r, g, bl, c.a < 0 ? 0.0 : (double)c.a);
        return std::string(buf);
    };
    auto oneOf = [](size_t i, std::initializer_list<const char*> keywords) { return std::string(i < keywords.size() ? keywords.begin()[i] : ""); };

    // a flow-relative property: the physical one it maps to for this box (CSS Logical 1)
    if (std::string physical = css_physical_property(s, name); !physical.empty()) return resolvedValue(n, s, physical);
    static const char* sides[] = {"top", "right", "bottom", "left"};
    for (int i = 0; i < 4; ++i) {
        if (name == sides[i]) return usedInset(n, s, i, length(s.inset[i], "auto"));
        if (name == std::string("margin-") + sides[i]) return length(s.margin[i], "auto");
        if (name == std::string("padding-") + sides[i]) return length(s.padding[i], "0px");
        if (name == std::string("border-") + sides[i] + "-width") return number(s.border[i], "px");
        if (name == std::string("border-") + sides[i] + "-color") return rgb(s.borderColor[i]);
        if (name == std::string("border-") + sides[i] + "-style") return kLineStyles[std::min<int>(s.borderStyle[i], LS_Hidden)];
    }
    // Shorthands (CSSOM 6.7.3): serialized from their longhands, in the shortest form that gives them all back
    auto fourSides = [&](const std::string& prefix, const std::string& suffix) {
        std::string v[4];
        for (int i = 0; i < 4; ++i) v[i] = resolvedValue(n, s, prefix + sides[i] + suffix);
        return shortest(v);
    };
    if (name == "margin" || name == "padding") return fourSides(name + "-", "");
    if (name == "inset") return fourSides("", "");
    if (name == "border-width" || name == "border-style" || name == "border-color") return fourSides("border-", name.substr(6));
    auto borderSide = [&](int i) {
        std::string side = std::string("border-") + sides[i];
        return resolvedValue(n, s, side + "-width") + " " + resolvedValue(n, s, side + "-style") + " " + resolvedValue(n, s, side + "-color");
    };
    for (int i = 0; i < 4; ++i)
        if (name == std::string("border-") + sides[i]) return borderSide(i);
    if (name == "border") {  // only when the four sides are alike
        std::string top = borderSide(0);
        for (int i = 1; i < 4; ++i)
            if (borderSide(i) != top) return {};
        return top;
    }
    // a corner's two radii, one when they are the same (CSS Backgrounds 3, 5.1); a negative math function is 0
    static const char* corners[] = {"top-left", "top-right", "bottom-right", "bottom-left"};
    auto radius = [&](const Len& l) { return l.u == Len::Px ? number(std::max(0.f, l.v), "px") : length(l, "0px"); };
    auto cornerRadii = [&](const Radii* r, int i, std::string& x, std::string& y) {
        x = r ? radius(r->x[i]) : "0px";
        y = r ? radius(r->y[i]) : "0px";
    };
    for (int i = 0; i < 4; ++i)
        if (name == std::string("border-") + corners[i] + "-radius") {
            std::string x, y;
            cornerRadii(s.radii.get(), i, x, y);
            return x == y ? x : x + " " + y;
        }
    auto radiiText = [&](const Radii* r) {  // the horizontal radii, then the vertical ones when they differ
        std::string x[4], y[4];
        for (int i = 0; i < 4; ++i) cornerRadii(r, i, x[i], y[i]);
        std::string h = shortest(x), w = shortest(y);
        return h == w ? h : h + " / " + w;
    };
    if (name == "border-radius") return radiiText(s.radii.get());
    if (name == "clip-path") {  // the shape with its lengths absolute and its centre as offsets (CSS Shapes 1, 3.1.1)
        if (!s.clipPath) return "none";
        const ClipShape& c = *s.clipPath;
        if (c.k == ClipShape::Url) return "url(\"" + c.ref + "\")";
        if (c.boxOnly) return kGeometryBoxes[c.box];
        std::string shape;
        if (c.k == ClipShape::Inset) {
            std::string v[4];
            for (int i = 0; i < 4; ++i) v[i] = length(c.len[i], "0px");
            shape = "inset(" + shortest(v) + (c.round ? " round " + radiiText(c.round.get()) : "") + ")";
        } else if (c.k == ClipShape::Polygon) {
            shape = c.evenOdd ? "polygon(evenodd, " : "polygon(";
            for (size_t i = 0; i < c.points.size(); ++i)
                shape += (i ? ", " : "") + length(c.points[i].first, "0px") + " " + length(c.points[i].second, "0px");
            shape += ")";
        } else {  // circle() and ellipse(), their radii left out when they are closest-side
            int radii = c.k == ClipShape::Circle ? 1 : 2;
            std::string r[2];
            for (int i = 0; i < radii; ++i) r[i] = c.radiusKw[i] == 1 ? "closest-side" : c.radiusKw[i] == 2 ? "farthest-side" : length(c.len[i], "0px");
            bool defaults = r[0] == "closest-side" && (radii == 1 || r[1] == "closest-side");
            shape = c.k == ClipShape::Circle ? "circle(" : "ellipse(";
            if (!defaults) shape += radii == 1 ? r[0] : r[0] + " " + r[1];
            if (c.at) shape += (defaults ? "at " : " at ") + length(c.cx, "50%") + " " + length(c.cy, "50%");
            shape += ")";
        }
        return c.box ? shape + " " + kGeometryBoxes[c.box] : shape;  // (border-box, the default, left out)
    }
    if (name == "flex") return cssNumber(s.flexGrow) + " " + cssNumber(s.flexShrink) + " " + length(s.flexBasis, "auto");
    if (name == "flex-basis") return length(s.flexBasis, "auto");
    if (name == "flex-flow") return resolvedValue(n, s, "flex-direction") + " " + resolvedValue(n, s, "flex-wrap");
    if (name == "width" || name == "height") {
        bool horizontal = name == "width";
        // the property does not apply to an inline box that is not replaced, and without a box there is no used value
        if (!n->hasBox || (s.display == Display::Inline && !replaced_like(n))) return length(horizontal ? s.width : s.height, "auto");
        float used = horizontal ? n->bw : n->bh;
        if (!s.borderBox && !replaced_like(n))  // layout gives a replaced element neither padding nor border
            for (int side : {horizontal ? 1 : 0, horizontal ? 3 : 2}) used -= s.border[side] + s.padding[side].resolve(0);
        return number(std::max(0.f, used), "px");
    }
    if (name == "min-width" || name == "min-height") {
        // An automatic minimum size resolves to zero where there is no box and on a box laid out the CSS 2 way,
        // which leaves flex items (CSS Sizing 3, 3.1.2).
        const Node* holder = n->hasBox ? boxParent(n) : nullptr;
        bool flexItem = holder && holder->style &&
                        (holder->style->display == Display::Flex || holder->style->display == Display::InlineFlex ||
                         holder->style->display == Display::Grid || holder->style->display == Display::InlineGrid);
        return length(name == "min-width" ? s.minWidth : s.minHeight, flexItem ? "auto" : "0px");
    }
    if (name == "max-width") return length(s.maxWidth, "none");
    if (name == "max-height") return length(s.maxHeight, "none");
    if (name == "display") return display_name(s.display);
    if (name == "visibility") return s.invisible ? "hidden" : "visible";
    if (name == "pointer-events") return s.noPointer ? "none" : "auto";
    if (name == "color") return rgb(s.color);
    if (name == "background-color") return rgb(s.bg);
    if ((name == "opacity" || name == "transform") && n->anim && (s.animOpacity || s.animTransform)) {
        // what animations and transitions make of them now (CSS Animations 1, 3: they are computed values)
        AnimPaint a;
        a.anims = s.animations;
        a.state = *n->anim;
        a.baseOpacity = s.opacity;
        a.baseTransform = s.transform;
        a.opacity = s.animOpacity;
        a.transform = s.animTransform;
        float opacity;
        std::shared_ptr<const TransformList> list;
        animate(a, animation_now(), opacity, list);
        if (name == "opacity") return number(opacity, "");
        if (!list) return "none";
        return transform_text(transform_matrix(*list, n->hasBox ? n->bw : 0, n->hasBox ? n->bh : 0));
    }
    if (name == "opacity") return number(s.opacity, "");
    if (name == "position") return oneOf(s.position, {"static", "relative", "absolute", "fixed", "sticky"});
    if (name == "z-index") return s.zAuto ? "auto" : std::to_string(s.zIndex);
    if (name == "box-sizing") return s.borderBox ? "border-box" : "content-box";
    if (name == "overflow-x" || name == "overflow-y") return computed_overflow(s, name == "overflow-y");
    if (name == "overflow") {
        std::string x = computed_overflow(s, 0), y = computed_overflow(s, 1);
        return x == y ? x : x + " " + y;
    }
    if (name == "float") return oneOf(s.floatSide, {"none", "left", "right"});
    if (name == "font-size") return number(s.fontSize, "px");
    if (name == "font-weight") return std::to_string(s.weight);
    if (name == "font-style") return s.italic ? "italic" : "normal";
    // `normal` is kept as the factor 1.2, so a line-height of exactly 1.2 reads as normal too
    if (name == "line-height") return s.lhPx < 0 && s.lhFactor == 1.2f ? "normal" : number(s.lh(), "px");
    if (name == "text-align") return oneOf(s.textAlign, {"start", "right", "center", "left", "justify", "end"});
    if (name == "white-space") {  // (CSS Text 4, 3: a keyword of CSS 2 where the longhands make one)
        const std::string &collapse = *style_keyword(s, "white-space-collapse"), &mode = *style_keyword(s, "text-wrap-mode");
        static const char* const legacy[][3] = {{"normal", "collapse", "wrap"}, {"pre", "preserve", "nowrap"}, {"nowrap", "collapse", "nowrap"},
                                                {"pre-wrap", "preserve", "wrap"}, {"pre-line", "preserve-breaks", "wrap"}};
        for (auto& k : legacy)
            if (collapse == k[1] && mode == k[2]) return k[0];
        return mode == "wrap" ? collapse : collapse + " " + mode;
    }
    if (name == "outline-offset") return number(s.outlineOffset, "px");
    if (name == "-webkit-border-horizontal-spacing" || name == "-webkit-border-vertical-spacing") return number(s.borderSpacing[name[15] == 'v'], "px");
    if (name == "text-transform") return oneOf(s.textTransform, {"none", "uppercase", "lowercase", "capitalize"});
    if (name == "vertical-align")
        return s.vAlign == 8 ? length(s.vAlignLen, "0px") : oneOf(s.vAlign, {"baseline", "top", "middle", "bottom", "sub", "super", "text-top", "text-bottom"});
    if (name == "text-decoration-line" || name == "text-decoration")
        return s.underline && s.strike ? "underline line-through" : s.underline ? "underline" : s.strike ? "line-through" : "none";
    if (name == "flex-direction") return oneOf(s.flexDir, {"row", "row-reverse", "column", "column-reverse"});
    if (name == "order") return std::to_string(s.order);
    if (name == "flex-wrap") return s.flexWrap ? "wrap" : "nowrap";
    if (name == "fill" || name == "stroke") {  // SVG 2, 13.2: currentcolor resolves to the element's color
        const Paint& p = name == "fill" ? s.fill : s.stroke;
        return p.k == Paint::None ? "none" : rgb(p.k == Paint::Current ? s.color : p.c);
    }
    if (name == "stroke-width") return length(s.strokeWidth, "1px");
    if (name == "fill-opacity") return number(s.fillOpacity, "");
    if (name == "stroke-opacity") return number(s.strokeOpacity, "");
    if (name == "fill-rule") return s.fillEvenOdd ? "evenodd" : "nonzero";
    if (name == "transform") {  // CSS Transforms 2, 16: the matrix of the used value, matrix3d() when it is not 2D
        if (!s.transform) return "none";
        return transform_text(transform_matrix(*s.transform, n->hasBox ? n->bw : 0, n->hasBox ? n->bh : 0));
    }
    if (name == "translate") return individual_transform_text(s.translate.get());
    if (name == "rotate") return individual_transform_text(s.rotate.get());
    if (name == "scale") return individual_transform_text(s.scale.get());
    if (name == "transform-style") return s.preserve3d ? "preserve-3d" : "flat";
    if (name == "backface-visibility") return s.backfaceHidden ? "hidden" : "visible";
    if (name == "perspective") return s.perspective < 0 ? "none" : number(s.perspective, "px");
    // the origins as lengths, of the box's size where there is one (CSSOM 9: resolved values)
    if (name == "transform-origin" || name == "perspective-origin") {
        const Len* o = name == "transform-origin" ? s.transformOrigin : s.perspectiveOrigin;
        float w = n->hasBox ? n->bw : 0, h = n->hasBox ? n->bh : 0;
        std::string out = n->hasBox ? number(o[0].resolve(w), "px") + " " + number(o[1].resolve(h), "px") : length(o[0], "") + " " + length(o[1], "");
        if (name == "transform-origin" && s.transformOriginZ != 0) out += " " + number(s.transformOriginZ, "px");
        return out;
    }
    if (name == "flex-grow") return number(s.flexGrow, "");
    if (name == "flex-shrink") return number(s.flexShrink, "");
    // the properties kept as keywords for scripts; font-family when only the font itself is known
    if (name == "font-family") {
        const std::string* list = style_keyword(s, name);
        if (list && !list->empty()) return *list;
        std::string family = narrow(s.family);
        return family.find(' ') != std::string::npos ? "\"" + family + "\"" : family;
    }
    if (name == "-webkit-user-select") return *style_keyword(s, "user-select");
    if (name == "font-variant") {  // (CSS Fonts 4, 6.11: the shorthand, read back from its longhands)
        std::string out;
        for (const char* longhand : {"font-variant-ligatures", "font-variant-caps", "font-variant-alternates", "font-variant-numeric",
                                     "font-variant-east-asian", "font-variant-position", "font-variant-emoji"})
            if (const std::string& v = *style_keyword(s, longhand); v != "normal") out += (out.empty() ? "" : " ") + v;
        return out.empty() ? "normal" : out;
    }
    if (name == "contain-intrinsic-size") {  // (the width's and the height's, one value when they are the same)
        const std::string &w = *style_keyword(s, "contain-intrinsic-width"), &h = *style_keyword(s, "contain-intrinsic-height");
        return w == h ? w : w + " " + h;
    }
    // a grid's tracks as used; the computed value (kept below) where the box is not a grid container
    if ((name == "grid-template-columns" || name == "grid-template-rows") && !s.grid) return "none";
    if ((name == "grid-template-columns" || name == "grid-template-rows") && (name == "grid-template-columns" ? s.grid->cols : s.grid->rows).subgrid) {
        // a subgrid's (CSS Grid 2, 7.2.6.2): the keyword and its own names of each of its lines; none when it is not
        // one (not in a grid, or out of flow)
        bool columns = name == "grid-template-columns";
        const GridTrackList& L = columns ? s.grid->cols : s.grid->rows;
        int span = n->subgridSpan[columns ? 1 : 0];
        if (!span && (s.display == Display::Grid || s.display == Display::InlineGrid)) return "none";
        auto sets = span ? subgrid_names(L, (size_t)span + 1) : L.names;
        if (span) sets.resize((size_t)span + 1);
        std::string out = "subgrid";
        for (auto& set : sets) {
            out += " [";
            for (size_t i = 0; i < set.size(); ++i) out += (i ? " " : "") + set[i];
            out += "]";
        }
        return out;
    }
    if ((name == "grid-template-columns" || name == "grid-template-rows") && n->gridUsed && n->hasBox &&
        (s.display == Display::Grid || s.display == Display::InlineGrid)) {
        // a grid container's (CSS Grid 1, 7.2.6.1): every track it has, as laid out, with the names of the lines
        int axis = name == "grid-template-columns" ? 1 : 0;
        const auto& size = n->gridUsed->size[axis];
        const auto& names = n->gridUsed->names[axis];
        std::string out;
        auto lineNames = [&](size_t line) {
            if (line >= names.size() || names[line].empty()) return;
            out += out.empty() ? "[" : " [";
            for (size_t i = 0; i < names[line].size(); ++i) out += (i ? " " : "") + names[line][i];
            out += "]";
        };
        for (size_t t = 0; t < size.size(); ++t) {
            lineNames(t);
            out += (out.empty() ? "" : " ") + number(size[t], "px");
        }
        lineNames(size.size());
        return out.empty() ? "none" : out;
    }
    if (const std::string* kw = style_keyword(s, name)) {
        // currentcolor, and caret-color's auto, are the element's colour when read (CSS Color 4, 4.6; CSS UI 4, 6.2.1)
        if (name == "caret-color" && *kw == "auto") return rgb(s.color);
        std::string v = *kw;
        for (size_t at; (at = v.find("currentcolor")) != std::string::npos;) v.replace(at, 12, rgb(s.color));
        return v;
    }
    if (name == "clear") return oneOf(s.clear, {"none", "left", "right", "both"});
    if (name == "letter-spacing") return s.letterSpacing == 0 ? "normal" : number(s.letterSpacing, "px");
    if (name == "word-spacing") return number(s.wordSpacing, "px");
    if (name == "text-indent") return length(s.textIndent, "0px");
    if (name == "text-overflow") return s.textOverflow ? "ellipsis" : "clip";
    if (name == "word-break") return oneOf(s.wordBreak, {"normal", "break-all", "keep-all", "break-word"});
    if (name == "overflow-wrap" || name == "word-wrap") return oneOf(s.overflowWrap, {"normal", "break-word", "anywhere"});
    if (name == "object-fit") return oneOf(s.objectFit, {"fill", "contain", "cover", "none", "scale-down"});
    if (name == "object-position") return length(s.objectPos[0], "50%") + " " + length(s.objectPos[1], "50%");
    if (name == "aspect-ratio") return s.aspectRatio > 0 ? cssNumber(s.aspectRatio) + " / 1" : "auto";
    if (name == "list-style-image") return s.listImage.empty() ? "none" : "url(\"" + s.listImage + "\")";
    if (name == "list-style-type") {
        static const char* const types[] = {"disc", "circle", "square", "decimal", "none", "lower-alpha", "upper-alpha", "lower-roman",
                                            "upper-roman", "decimal-leading-zero", "lower-greek", "disclosure-open", "disclosure-closed"};
        return s.listStyle < std::size(types) ? types[s.listStyle] : "disc";
    }
    // flexbox and grid alignment (CSS Box Alignment 3): the values the style keeps, `normal` for the initial ones
    if (name == "justify-content") return s.justifyNormal && s.justify == 0 ? "normal" : oneOf(s.justify, {"flex-start", "center", "flex-end", "space-between", "space-around", "space-evenly"});
    if (name == "align-items") return oneOf(s.alignItems, {"normal", "flex-start", "center", "flex-end"});
    if (name == "align-self") return s.alignSelf == 255 ? "auto" : oneOf(s.alignSelf, {"stretch", "flex-start", "center", "flex-end"});
    if (name == "row-gap") return s.rowGapNormal ? "normal" : number(s.gapRow, "px");
    if (name == "column-gap") return s.columnGapNormal ? "normal" : number(s.gapCol, "px");
    if (name == "column-count") return s.columnCount ? std::to_string(s.columnCount) : "auto";
    if (name == "column-width") return s.columnWidth >= 0 ? number(s.columnWidth, "px") : "auto";
    if (name == "column-fill") return s.columnFillAuto ? "auto" : "balance";
    if (name == "column-span") return s.columnSpanAll ? "all" : "none";
    if (name == "column-rule-style") return s.columnRuleStyle ? "solid" : "none";
    if (name == "column-rule-width") return s.columnRuleStyle ? number(s.columnRuleWidth, "px") : "0px";
    if (name == "column-rule-color") return rgb(s.columnRuleColor.a < 0 ? s.color : s.columnRuleColor);
    if (name == "gap") return resolvedValue(n, s, "row-gap") == resolvedValue(n, s, "column-gap") ? resolvedValue(n, s, "row-gap") : resolvedValue(n, s, "row-gap") + " " + resolvedValue(n, s, "column-gap");
    if (name == "box-shadow" || name == "text-shadow") {  // CSS Backgrounds 3: color, offsets, blur, spread, inset
        const auto& list = name == "box-shadow" ? s.boxShadow : s.textShadow;
        if (!list || list->empty()) return "none";
        std::string out;
        for (const Shadow& sh : *list) {
            if (!out.empty()) out += ", ";
            out += rgb(sh.currentColor ? s.color : sh.c) + " " + number(sh.dx, "px") + " " + number(sh.dy, "px") + " " + number(sh.blur, "px");
            if (name == "box-shadow") out += " " + number(sh.spread, "px");
            if (sh.inset) out += " inset";
        }
        return out;
    }
    // the background layers, and the mask ones (CSS Masking 1, 7), which are written the same way
    std::string_view layerProp = name;
    if (layerProp.rfind("-webkit-", 0) == 0) layerProp.remove_prefix(8);
    bool maskProp = layerProp == "mask-image" || layerProp == "mask-size" || layerProp == "mask-position";
    if (layerProp == "background-image" || layerProp == "background-size" || layerProp == "background-position" || layerProp == "background-clip" ||
        layerProp == "background-origin" || layerProp == "background-repeat" || maskProp) {
        static const Background noLayers;
        const Background& b = maskProp ? (s.mask ? *s.mask : noLayers) : s.bgImages ? *s.bgImages : noLayers;
        std::string_view what = layerProp.substr(layerProp.find('-') + 1);  // image, size, position, clip, origin or repeat
        std::string out;
        // as many layers as images (one when there are none), each list repeated to fit (CSS Backgrounds 3, 3.1)
        for (size_t i = 0; i < std::max<size_t>(1, b.images.size()); ++i) {
            if (!out.empty()) out += ", ";
            if (what == "image") {
                static const BgImage none;
                const BgImage& im = i < b.images.size() ? b.images[i] : none;
                static const char* const kinds[] = {"none", "url", "linear-gradient", "radial-gradient", "conic-gradient"};
                if (im.k == BgImage::None) out += "none";
                else if (im.k == BgImage::Url) out += "url(\"" + im.url + "\")";
                else {
                    // what Chrome writes: the direction, shape and centre where they are not the defaults, then the
                    // colour space where it is not the one the colours would be mixed in anyway
                    std::vector<std::string> prelude;
                    auto centre = [&] {
                        if (!(im.cx.u == Len::Pct && im.cx.v == 50 && im.cx.off == 0 && im.cy.u == Len::Pct && im.cy.v == 50 && im.cy.off == 0))
                            prelude.push_back("at " + length(im.cx, "") + " " + length(im.cy, ""));
                    };
                    if (im.k == BgImage::Linear) {
                        if (im.toCorner && im.toCorner != 4)  // (to bottom goes unsaid)
                            prelude.push_back(std::string("to") + (im.toCorner & 8 ? " left" : im.toCorner & 2 ? " right" : "") +
                                              (im.toCorner & 1 ? " top" : im.toCorner & 4 ? " bottom" : ""));
                        else if (!im.toCorner && im.angle != 180) prelude.push_back(number(im.angle, "deg"));
                    } else if (im.k == BgImage::Radial) {
                        std::string shape = im.circle && !(im.extent == 4) ? "circle" : "";
                        static const char* const extents[] = {"", "closest-side", "closest-corner", "farthest-side"};
                        std::string size = im.extent == 4 ? length(im.rx, "") + (im.circle ? "" : " " + length(im.ry, "")) : extents[im.extent];
                        std::string both = shape + (!shape.empty() && !size.empty() ? " " : "") + size;
                        if (!both.empty()) prelude.push_back(both);
                        centre();
                    } else {
                        if (im.angle != 0) prelude.push_back("from " + number(im.angle, "deg"));
                        centre();
                    }
                    if (im.spaceWritten)
                        prelude.push_back(std::string("in ") + mix_space_name(im.space) +
                                          (im.hue == HueMethod::Longer ? " longer hue" : im.hue == HueMethod::Increasing ? " increasing hue"
                                                                        : im.hue == HueMethod::Decreasing ? " decreasing hue" : ""));
                    std::string head;
                    for (auto& p : prelude) head += (head.empty() ? "" : " ") + p;
                    out += std::string(im.repeating ? "repeating-" : "") + kinds[im.k] + "(" + (head.empty() ? "" : head + ", ");
                    for (size_t j = 0; j < im.stops.size(); ++j) {
                        const GradientStop& st = im.stops[j];
                        out += j ? ", " : "";
                        if (st.hint) out += length(st.pos, "");
                        else out += rgb(st.c) + (st.pos.u == Len::Auto ? "" : " " + length(st.pos, ""));
                    }
                    out += ")";
                }
            } else if (what == "clip" || what == "origin") {
                static const char* const boxes[] = {"border-box", "padding-box", "content-box", "text"};
                const std::vector<uint8_t>& list = what == "clip" ? b.clip : b.origin;
                out += boxes[list.empty() ? (what == "clip" ? 0 : 1) : list[i % list.size()]];
            } else if (what == "repeat") {  // one keyword where it says both directions
                static const char* const kinds[] = {"repeat", "no-repeat", "space", "round"};
                uint16_t r = b.repeat.empty() ? 0 : b.repeat[i % b.repeat.size()];
                int x = r & 0xff, y = r >> 8;
                out += x == y ? kinds[x] : x == 0 && y == 1 ? "repeat-x" : x == 1 && y == 0 ? "repeat-y" : std::string(kinds[x]) + " " + kinds[y];
            } else if (what == "size") {
                const BgSize& z = b.size.empty() ? BgSize{} : b.size[i % b.size.size()];
                out += z.mode == 1 ? "cover" : z.mode == 2 ? "contain" : z.w.u == Len::Auto && z.h.u == Len::Auto ? "auto" : length(z.w, "auto") + " " + length(z.h, "auto");
            } else {
                const BgPos& p = b.pos.empty() ? BgPos{} : b.pos[i % b.pos.size()];
                out += length(p.x, "0%") + " " + length(p.y, "0%");
            }
        }
        return out;
    }
    if (name == "content") return s.content.empty() ? "normal" : s.content;
    if (name == "filter" || name == "-webkit-filter" || name == "backdrop-filter") {
        // Filter Effects 1, 5 and 2, 3: as specified, lengths and colours computed
        const auto& list = name == "backdrop-filter" ? s.backdropFilter : s.filter;
        if (!list) return "none";
        std::string out;
        for (const FilterOp& op : *list) {
            if (!out.empty()) out += " ";
            if (op.kind == FilterOp::Kind::Color) out += op.name + "(" + number(op.amount, op.name == "hue-rotate" ? "deg" : "") + ")";
            else if (op.kind == FilterOp::Kind::Blur) out += "blur(" + number(op.blur, "px") + ")";
            else if (op.kind == FilterOp::Kind::Drop)
                out += "drop-shadow(" + rgb(op.c) + " " + number(op.dx, "px") + " " + number(op.dy, "px") + " " + number(op.blur, "px") + ")";
            else out += "url(\"" + op.name + "\")";
        }
        return out;
    }
    if (name == "outline-style") return kLineStyles[std::min<int>(s.outlineStyle, LS_Auto)];
    if (name == "outline-width") return number(s.outlineWidth, "px");  // (CSS UI 4, 4.2: not 0 with no outline)
    if (name == "outline-color") return rgb(s.outlineColor);
    return styleValue(n, name);
}
// The url()s of a computed value made absolute against `base` and quoted, as CSSOM serializes a computed <url>
// (those of style sheets are already absolute; a style attribute's were as written). A fragment alone stays as it is
// (CSS Values 4, 4.5.1: a local reference).
std::string absoluteUrls(const std::string& v, const std::string& base) {
    std::string out;
    size_t i = 0;
    for (;;) {
        size_t at = i;
        while ((at = v.find("url(", at)) != std::string::npos && at > 0 && (isalnum((unsigned char)v[at - 1]) || v[at - 1] == '-')) at += 4;
        if (at == std::string::npos) break;
        size_t p = at + 4;
        while (p < v.size() && isspace((unsigned char)v[p])) ++p;
        std::string raw;
        if (p < v.size() && (v[p] == '"' || v[p] == '\'')) {
            char q = v[p++];
            while (p < v.size() && v[p] != q) {
                if (v[p] == '\\' && p + 1 < v.size()) ++p;
                raw += v[p++];
            }
            ++p;
            while (p < v.size() && isspace((unsigned char)v[p])) ++p;
        } else {
            while (p < v.size() && v[p] != ')') raw += v[p++];
            raw = std::string(trim(raw));
        }
        if (p >= v.size() || v[p] != ')') break;
        std::string abs = raw.empty() || raw[0] == '#' ? raw : resolve_url(base, raw), quoted;  // (a fragment alone: a local reference, kept)
        for (char c : abs) {
            if (c == '"' || c == '\\') quoted += '\\';
            quoted += c;
        }
        out.append(v, i, at - i);
        out += "url(\"" + quoted + "\")";
        i = p + 1;
    }
    return out + v.substr(i);
}

// The node whose style a computed style object shows: the element, or one of its pseudo-elements (slotA: its kind,
// -1 for one that is not valid, which shows nothing): its box's node, else its style as kept or as made now
Node* computedTarget(JSHost* h) {
    Node* n = (Node*)h->ptr;
    int kind = h->slotA.isInt() ? h->slotA.asInt() : 0;
    if (kind == 0) return n;
    static Node empty;  // (no style: every value empty)
    if (kind < 0 || !n->style) return &empty;
    Node* box = kind == 1 ? n->before.get() : kind == 2 ? n->after.get() : kind == 3 ? n->backdrop.get() : kind == 4 ? n->placeholder.get()
              : kind == 5 ? n->marker.get() : kind == 6 ? n->firstLetter.get() : kind == 10 ? n->fileButton.get() : nullptr;
    if (box && box->style) return box;
    if (n->pseudoProbes.size() <= (size_t)kind) n->pseudoProbes.resize(kind + 1);
    auto& probe = n->pseudoProbes[kind];
    if (!probe) {
        probe = std::make_unique<Node>();
        probe->type = Node::T::Element;
        probe->parent = n;
        probe->style = pseudo_style_without_rules(*n->style, (uint8_t)kind);
    }
    return probe.get();
}
// A computed style's declarations (CSSOM 9): each longhand with its resolved value while the element is in the
// document, none while it is not; a custom property gives its computed value (or a registered one's initial value)
// to getPropertyValue(), not as a property of the object. Read when asked, from the styles as they are then.
std::string computedValue(Impl& im, JSHost* h, const std::string& name) {
    if (!im.connected((Node*)h->ptr)) return {};
    layoutForScript(im);
    Node* n = computedTarget(h);
    if (!n->style) return {};
    if (name.rfind("--", 0) == 0) {
        const std::string* v = custom_property(im.doc, *n->style, name);
        return v ? std::string(trim(*v)) : std::string();
    }
    std::string v = resolvedValue(n, *n->style, name);
    if (v.find("url(") != std::string::npos) v = absoluteUrls(v, im.doc.baseUrl);
    int kind = h->slotA.asInt();
    if (name == "content" && v == "normal" && (kind == 1 || kind == 2)) v = "none";  // (CSS Content 3, 1.1: on ::before and ::after)
    return v;
}
size_t computedLength(Impl& im, JSHost* h) {
    return im.connected((Node*)h->ptr) && computedTarget(h)->style ? css_computed_longhands().size() : 0;
}
bool computedHookGet(Vm& vm, JSObject* o, PropKey k, Value& out) {
    JSHost* h = (JSHost*)o;
    if (k.isIndex()) {  // (its i-th longhand, as item())
        if (k.asIndex() >= computedLength(I(vm), h)) return false;
        out = val8(vm, css_computed_longhands()[k.asIndex()]);
        return true;
    }
    if (ownsKey(o, k)) return false;
    std::string name = cssName(k.str()->s);
    if (name.rfind("--", 0) == 0 || !css_property_known(name)) return false;  // (its properties are the CSS ones: CSSOM 6.7.1)
    out = val8(vm, computedValue(I(vm), h, name));
    return true;
}
bool computedHookSet(Vm& vm, JSObject* o, PropKey k, Value) {  // (a CSS property's setter calls setProperty(), which throws)
    if (ownsKey(o, k)) return false;
    std::string name = cssName(k.str()->s);
    if (name.rfind("--", 0) == 0 || !css_property_known(name)) return false;
    computedReadOnly(I(vm), name);
}
void computedHookKeys(Vm& vm, JSObject* o, std::vector<PropKey>& out) {
    size_t n = computedLength(I(vm), (JSHost*)o);
    for (uint32_t i = 0; i < n; ++i) out.push_back(PropKey::index(i));
}
const HostHooks kComputedHooks{computedHookGet, computedHookSet, nullptr, computedHookKeys, PF_E | PF_C};  // (nothing writable)
JSFN(getComputedStyle) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = toNode(ci.arg(0));
    if (!n || n->type != Node::T::Element) vm.throwError(Err::TypeError, "getComputedStyle: parameter 1 is not an Element");
    layoutForScript(im);
    // a pseudo-element (CSSOM 9): one named with its colon or colons (one for the four of CSS 2), any case; another
    // name gives an empty style, and none (or a string without a colon) the element's
    int kind = 0;
    if (ci.argc > 1 && !ci.arg(1).isNullish()) {
        std::string pe = lower(str8(vm, ci.arg(1)));
        if (!pe.empty() && pe[0] == ':') {
            bool two = pe.size() > 1 && pe[1] == ':';
            std::string name = pe.substr(two ? 2 : 1);
            static const std::pair<const char*, int> kinds[] = {{"before", 1}, {"after", 2}, {"backdrop", 3}, {"placeholder", 4}, {"marker", 5},
                                                                {"first-letter", 6}, {"first-line", 7}, {"selection", 8}, {"file-selector-button", 10}};
            kind = -1;
            for (auto& [nm, k] : kinds)
                if (name == nm && (two || k == 1 || k == 2 || k == 6 || k == 7)) kind = k;
        }
    }
    JSHost* h = vm.alloc<JSHost>();
    h->hostKind = HK_Computed;
    h->slotA = Value::i32(kind);
    h->ptr = n;
    h->proto = im.styleProto;
    h->hooks = &kComputedHooks;
    return V(h);
}

// ---------------------------------------------------------------------------- events
const void* targetKey(CallInfo& ci, Node*& node) {
    node = toNode(ci.thisv);
    if (node) return node;
    if (ci.thisv.isNullish() || (ci.thisv.isObject() && ci.thisv.asObject() == ci.vm.global)) return &I(ci.vm);
    illegal(ci, "the right kind of object");
}
JSFN(isDomTarget) {
    Value v = ci.arg(0);
    return Value::boolean(toNode(v) || (v.isObject() && v.asObject() == ci.vm.global));
}
JSFN(swapCurrentEvent) {  // (the prelude's targets: the window's current event is this one now; the one before is given back)
    Value before = I(ci.vm).currentEvent;
    I(ci.vm).currentEvent = ci.arg(0);
    return before;
}
JSFN(windowEventGet) { return I(ci.vm).currentEvent; }
JSFN(windowEventSet) {  // ([Replaceable]: a value set takes the attribute's place, WebIDL 3.7.6)
    ci.vm.defineOwn(ci.vm.global, PropKey::of(ci.vm.atom("event")), ci.arg(0), PF_ALL);
    return Value::undef();
}
JSFN(addEventListener) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* node = nullptr;
    const void* key = targetKey(ci, node);
    Value fn = ci.arg(1), opts = ci.arg(2);
    if (!fn.isObject()) return Value::undef();
    Listener l;
    l.type = str8(vm, ci.arg(0));
    l.fn = fn;
    if (opts.isObject()) {
        l.capture = vm.toBool(vm.get(opts, "capture"));
        l.once = vm.toBool(vm.get(opts, "once"));
    } else
        l.capture = vm.toBool(opts);
    auto& list = im.listeners[key];
    for (auto& e : list)
        if (e.type == l.type && e.fn == l.fn && e.capture == l.capture) return Value::undef();
    list.push_back(l);
    return Value::undef();
}
JSFN(removeEventListener) {
    Vm& vm = ci.vm;
    Node* node = nullptr;
    const void* key = targetKey(ci, node);
    Value opts = ci.arg(2);
    bool capture = opts.isObject() ? vm.toBool(vm.get(opts, "capture")) : vm.toBool(opts);
    I(vm).removeListener(key, str8(vm, ci.arg(0)), ci.arg(1), capture);
    return Value::undef();
}
JSFN(dispatchEventFn) {
    Vm& vm = ci.vm;
    Node* node = nullptr;
    targetKey(ci, node);
    Value ev = ci.arg(0);
    if (!ev.isObject() || ev.asObject()->cls != Cls::Host || ((JSHost*)ev.asObject())->hostKind != HK_Event)
        vm.throwError(Err::TypeError, "dispatchEvent: parameter 1 is not an Event");
    return Value::boolean(I(vm).fire(node, ev));
}
JSFN(eventCtor) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    if (!ci.isConstruct()) vm.throwError(Err::TypeError, "Event constructor requires 'new'");
    Value init = ci.arg(1);
    bool bubbles = init.isObject() && vm.toBool(vm.get(init, "bubbles")), cancelable = init.isObject() && vm.toBool(vm.get(init, "cancelable"));
    Value ev = im.makeEvent(str8(vm, ci.arg(0)), bubbles, cancelable);
    JSObject* e = ev.asObject();
    e->proto = vm.protoFromNewTarget(ci.newTarget, im.eventProto);
    ((JSHost*)e)->flagD = false;
    vm.def(e, "composed", Value::boolean(false), PF_ALL);
    vm.def(e, "detail", Value::null(), PF_ALL);
    if (init.isObject()) {  // (its init dictionary has no isTrusted: one there is not the event's)
        std::vector<Value> skip{V(vm.newArray())};
        RootScope rs(vm, skip);
        ((JSArray*)skip[0].asObject())->elems.push_back(vm.strv(u"isTrusted"));
        vm.copyDataProps(e, init, (JSArray*)skip[0].asObject());
    }
    // PopStateEvent and HashChangeEvent keep their attributes inside the event; the prototype's getters read them.
    auto is = [&](const char* kind) {
        JSObject* wanted = im.eventProtos[kind];
        for (JSObject* p = e->proto; p; p = p->proto)
            if (p == wanted) return true;
        return false;
    };
    auto take = [&](const char* name, Value fallback) {  // the member of the init dictionary, which is not left on the event
        PropKey key = PropKey::of(vm.atom(name));
        Value v = init.isObject() ? vm.get(init, key) : Value::undef();
        vm.del(e, key);
        return v.isUndef() ? fallback : v;
    };
    JSHost* host = (JSHost*)e;
    if (is("PopStateEvent")) host->slotA = take("state", Value::null());
    if (is("SubmitEvent")) host->slotA = take("submitter", Value::null());
    if (is("HashChangeEvent")) {
        host->slotA = vm.strv(vm.toStr16(take("oldURL", V(vm.a.empty))));
        host->slotB = vm.strv(vm.toStr16(take("newURL", V(vm.a.empty))));
    }
    return ev;
}
JSFN(eventSlotGet) {  // data: 0 for the first value kept inside the event, 1 for the second
    JSHost* e = thisHost(ci, HK_Event);
    Value v = ci.callee->data.asInt() == 0 ? e->slotA : e->slotB;
    return v.isUndef() ? Value::null() : v;
}
JSFN(eventPreventDefault) {
    JSHost* e = thisHost(ci, HK_Event);
    if (ci.vm.toBool(ci.vm.get(ci.thisv, "cancelable"))) e->flagC = true;
    return Value::undef();
}
JSFN(eventStopPropagation) {
    thisHost(ci, HK_Event)->flagA = true;
    return Value::undef();
}
JSFN(eventStopImmediate) {
    JSHost* e = thisHost(ci, HK_Event);
    e->flagA = e->flagB = true;
    return Value::undef();
}
JSFN(eventDefaultPrevented) { return Value::boolean(thisHost(ci, HK_Event)->flagC); }
JSFN(eventIsTrustedGet) { return Value::boolean(thisHost(ci, HK_Event)->flagD); }
JSFN(isEventFn) {  // __isEvent(value): whether it is an Event, of any window (an instanceof check sees only its own)
    Value v = ci.arg(0);
    return Value::boolean(v.isObject() && v.asObject()->cls == Cls::Host && ((JSHost*)v.asObject())->hostKind == HK_Event);
}
JSFN(trustEventFn) {  // __trustEvent(event, trusted = true): the event, its isTrusted set (one the browser fires, or not)
    Value ev = ci.arg(0);
    if (ev.isObject() && ev.asObject()->cls == Cls::Host && ((JSHost*)ev.asObject())->hostKind == HK_Event)
        ((JSHost*)ev.asObject())->flagD = ci.argc < 2 || ci.vm.toBool(ci.args[1]);
    return ev;
}
JSFN(browserDispatchSet) {  // domEvents.setBrowserDispatch(fn)
    I(ci.vm).browserDispatch = ci.arg(0);
    return Value::undef();
}
JSFN(eventInit) {
    Vm& vm = ci.vm;
    thisHost(ci, HK_Event);
    vm.set(ci.thisv, "type", V(vm.toString(ci.arg(0))));
    vm.set(ci.thisv, "bubbles", Value::boolean(vm.toBool(ci.arg(1))));
    vm.set(ci.thisv, "cancelable", Value::boolean(vm.toBool(ci.arg(2))));
    if (ci.argc > 3) vm.set(ci.thisv, "detail", ci.args[3]);
    return Value::undef();
}
JSFN(eventComposedPath) {  // the nodes the event visits: all the way up when composed, else only to its shadow root
    Vm& vm = ci.vm;
    JSArray* a = vm.newArray();
    bool composed = vm.toBool(vm.get(ci.thisv, "composed"));
    Node* n = toNode(vm.get(ci.thisv, "target"));
    for (; n; n = n->parent) {
        a->elems.push_back(I(vm).wrap(n));
        if (n->isShadowRoot() && !composed) return V(a);
    }
    a->elems.push_back(V(vm.global));
    return V(a);
}
JSFN(createEvent) {
    Value ev = I(ci.vm).makeEvent("", false, false);
    ((JSHost*)ev.asObject())->flagD = false;  // (a script's event)
    ci.vm.def(ev.asObject(), "detail", Value::null(), PF_ALL);
    return ev;
}

// ---------------------------------------------------------------------------- timers and window
Value addTimer(CallInfo& ci, int kind) {  // 0 timeout, 1 interval, 2 animation frame
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Value fn = ci.arg(0);
    if (fn.isString()) fn = vm.compileFunction(u"", fn.asString()->s, "timer");
    if (!vm.isCallable(fn) || im.dead) return Value::i32(0);
    double ms = kind == 2 ? 16 : ci.argc > 1 ? vm.toNumber(ci.args[1]) : 0;
    if (!(ms > 0)) ms = 0;
    if (kind == 1 && ms < 4) ms = 4;
    Timer t;
    t.id = im.nextTimer++;
    t.due = now_ms() + ms;
    t.interval = kind == 1 ? ms : -1;
    t.fn = fn;
    t.frame = kind == 2;
    for (int i = 2; i < ci.argc && kind != 2; ++i) t.args.push_back(ci.args[i]);
    im.timers.push_back(std::move(t));
    im.client.wake(ms);
    return Value::i32(im.timers.back().id);
}
JSFN(setTimeoutFn) { return addTimer(ci, 0); }
JSFN(setIntervalFn) { return addTimer(ci, 1); }
JSFN(requestAnimationFrameFn) { return addTimer(ci, 2); }
JSFN(clearTimerFn) {
    Impl& im = I(ci.vm);
    int id = ci.vm.toInt32(ci.arg(0));
    im.timers.erase(std::remove_if(im.timers.begin(), im.timers.end(), [id](const Timer& t) { return t.id == id; }), im.timers.end());
    return Value::undef();
}
// The simple dialogs (HTML 8.8.1). In a document sandboxed without allow-modals they return at once (confirm false,
// prompt null), as they do here when they are not shown.
bool modalsBlocked(CallInfo& ci, const wchar_t* name) {
    Impl& im = I(ci.vm);
    if (!(im.sandbox & SB_Modals)) return false;
    im.client.consoleMessage(3, std::wstring(L"Ignored call to '") + name + L"()'. The document is sandboxed, and the 'allow-modals' keyword is not set.");
    return true;
}
JSFN(alertFn) {
    if (modalsBlocked(ci, L"alert")) return Value::undef();
    I(ci.vm).client.consoleMessage(1, L"alert: " + std::wstring(ci.vm.toStr16(ci.arg(0)).begin(), ci.vm.toStr16(ci.arg(0)).end()));
    return Value::undef();
}
JSFN(confirmFn) { return Value::boolean(!modalsBlocked(ci, L"confirm")); }
JSFN(promptFn) {
    modalsBlocked(ci, L"prompt");
    return Value::null();
}
JSFN(noopFn) { return Value::undef(); }
JSFN(performanceNow) { return Value::dbl(now_ms() - I(ci.vm).startMs); }
JSFN(paintHookSet) {
    I(ci.vm).paintHook = ci.arg(0);
    return Value::undef();
}
JSFN(datasetProtoSet) {
    I(ci.vm).datasetProto = ci.arg(0);
    return Value::undef();
}
JSFN(resourceHookSet) {
    I(ci.vm).resourceHook = ci.arg(0);
    return Value::undef();
}
JSFN(userActivationFn) { return Value::boolean(I(ci.vm).client.userActivation(ci.vm.toBool(ci.arg(0)))); }  // (arg: sticky)
// __navTimes(): [fetch ms, type, redirects, domInteractive, domContentLoadedEventStart, End, domComplete,
// loadEventStart, End, unloadEventStart, End, response status, its Server-Timing headers] (the times from the time
// origin, -1 for what has not happened; the unload times are those of the document before, when of this origin; the
// Server-Timing headers, whatever the TAO check said, for a secure context: Fetch, fetch response handover, whose
// navigation from the browser has no client, so the document's own)
JSFN(navTimesFn) {
    Impl& im = I(ci.vm);
    auto info = im.client.navigationInfo();
    JSArray* a = ci.vm.newArray();
    a->elems = {Value::num(info.fetchMs), Value::i32(info.type), Value::i32(info.redirects)};
    for (double t : im.loadTimes) a->elems.push_back(Value::num(t));
    for (double t : {info.unloadStartMs, info.unloadEndMs}) a->elems.push_back(Value::num(t < 0 ? -1 : std::max(0.0, t - im.startMs)));
    a->elems.push_back(Value::i32(info.status));
    a->elems.push_back(im.val8(im.secureContext ? info.serverTiming : std::string()));
    return V(a);
}
JSFN(viewportGet) {  // data: 0 innerWidth, 1 innerHeight, 2 scrollY, 3 scrollX
    float w, h, sy;
    I(ci.vm).client.viewport(w, h, sy);
    int which = ci.callee->data.asInt();
    return Value::num(std::round(which == 0 ? w : which == 1 ? h : which == 2 ? sy : 0));
}
JSFN(windowSelfFn) { return V(ci.vm.global); }
// window and screen geometry (CSSOM View 4, 5): data 0 screenX, 1 screenY, 2 outerWidth, 3 outerHeight, 4
// devicePixelRatio, 5 screen.width, 6 height, 7 availWidth, 8 availHeight
JSFN(geometryGet) {
    auto g = I(ci.vm).client.windowGeometry();
    float v[] = {g.x, g.y, g.w, g.h, g.dpr, g.screenW, g.screenH, g.availW, g.availH};
    int which = ci.callee->data.asInt();
    return Value::num(which == 4 ? v[4] : std::round(v[which]));
}
// ---- the primitives of crypto.subtle (W3C Web Cryptography API), on Windows' CNG (bcrypt): hashes, HMAC, AES in
// GCM, CBC and CTR modes, and PBKDF2. The prelude's SubtleCrypto checks the algorithms and keys and calls these.
std::vector<uint8_t> bytesArg(Value v) {  // an ArrayBuffer or a view's bytes
    std::vector<uint8_t> out;
    if (!v.isObject()) return out;
    JSObject* o = v.asObject();
    if (o->cls == Cls::ArrayBuffer) {
        JSArrayBuffer* b = (JSArrayBuffer*)o;
        out.assign(b->data(), b->data() + b->size());
    } else if (o->cls == Cls::TypedArray || o->cls == Cls::DataView) {
        JSTypedArray* ta = (JSTypedArray*)o;
        size_t n = o->cls == Cls::DataView ? ta->length : (size_t)typedLength(ta) * kTaSize[(int)ta->type];
        const uint8_t* p = ta->buffer->data() + ta->offset;
        out.assign(p, p + n);
    }
    return out;
}
Value bufferValue(Vm& vm, const std::vector<uint8_t>& bytes) {
    JSArrayBuffer* b = vm.alloc<JSArrayBuffer>();
    b->proto = vm.arrayBufferProto;
    b->bytes = bytes;
    return Value::cell(b);
}
const wchar_t* hashAlg(const std::string& name) {
    return name == "SHA-1" ? BCRYPT_SHA1_ALGORITHM : name == "SHA-256" ? BCRYPT_SHA256_ALGORITHM : name == "SHA-384" ? BCRYPT_SHA384_ALGORITHM
           : name == "SHA-512" ? BCRYPT_SHA512_ALGORITHM : nullptr;
}
// a hash, or an HMAC when there is a key
bool cngHash(const std::string& hash, const std::vector<uint8_t>* key, const std::vector<uint8_t>& data, std::vector<uint8_t>& out) {
    const wchar_t* alg = hashAlg(hash);
    if (!alg) return false;
    BCRYPT_ALG_HANDLE h = nullptr;
    if (BCryptOpenAlgorithmProvider(&h, alg, nullptr, key ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0) < 0) return false;
    DWORD len = 0, got = 0;
    BCryptGetProperty(h, BCRYPT_HASH_LENGTH, (PUCHAR)&len, sizeof len, &got, 0);
    out.assign(len, 0);
    BCRYPT_HASH_HANDLE hh = nullptr;
    bool ok = BCryptCreateHash(h, &hh, nullptr, 0, key ? const_cast<PUCHAR>(key->data()) : nullptr, key ? (ULONG)key->size() : 0, 0) >= 0 &&
              BCryptHashData(hh, const_cast<PUCHAR>(data.data()), (ULONG)data.size(), 0) >= 0 && BCryptFinishHash(hh, out.data(), len, 0) >= 0;
    if (hh) BCryptDestroyHash(hh);
    BCryptCloseAlgorithmProvider(h, 0);
    return ok;
}
// AES: mode "GCM", "CBC" (PKCS#7 padding) or "ECB" (the block function, for CTR); false when it fails, which for
// GCM decryption means the tag did not match
bool cngAes(const std::string& mode, bool encrypt, const std::vector<uint8_t>& key, std::vector<uint8_t> iv, const std::vector<uint8_t>& data,
            int tagBytes, const std::vector<uint8_t>& aad, std::vector<uint8_t>& out) {
    BCRYPT_ALG_HANDLE h = nullptr;
    if (BCryptOpenAlgorithmProvider(&h, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) return false;
    const wchar_t* chain = mode == "GCM" ? BCRYPT_CHAIN_MODE_GCM : mode == "CBC" ? BCRYPT_CHAIN_MODE_CBC : BCRYPT_CHAIN_MODE_ECB;
    BCryptSetProperty(h, BCRYPT_CHAINING_MODE, (PUCHAR)chain, (ULONG)((wcslen(chain) + 1) * sizeof(wchar_t)), 0);
    BCRYPT_KEY_HANDLE k = nullptr;
    bool ok = BCryptGenerateSymmetricKey(h, &k, nullptr, 0, const_cast<PUCHAR>(key.data()), (ULONG)key.size(), 0) >= 0;
    if (ok && mode == "GCM") {
        std::vector<uint8_t> text = data, tag((size_t)tagBytes);
        if (!encrypt) {
            if ((int)text.size() < tagBytes) ok = false;
            else {
                tag.assign(text.end() - tagBytes, text.end());
                text.resize(text.size() - tagBytes);
            }
        }
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = iv.data();
        info.cbNonce = (ULONG)iv.size();
        info.pbAuthData = aad.empty() ? nullptr : const_cast<PUCHAR>(aad.data());
        info.cbAuthData = (ULONG)aad.size();
        info.pbTag = tag.data();
        info.cbTag = (ULONG)tag.size();
        out.assign(text.size(), 0);
        ULONG n = 0;
        if (ok) ok = (encrypt ? BCryptEncrypt(k, text.data(), (ULONG)text.size(), &info, nullptr, 0, out.data(), (ULONG)out.size(), &n, 0)
                              : BCryptDecrypt(k, text.data(), (ULONG)text.size(), &info, nullptr, 0, out.data(), (ULONG)out.size(), &n, 0)) >= 0;
        if (ok && encrypt) out.insert(out.end(), tag.begin(), tag.end());
    } else if (ok) {
        ULONG flags = mode == "CBC" ? BCRYPT_BLOCK_PADDING : 0, n = 0;
        PUCHAR ivp = mode == "CBC" ? iv.data() : nullptr;
        ULONG ivn = mode == "CBC" ? (ULONG)iv.size() : 0;
        ok = (encrypt ? BCryptEncrypt(k, const_cast<PUCHAR>(data.data()), (ULONG)data.size(), nullptr, ivp, ivn, nullptr, 0, &n, flags)
                      : BCryptDecrypt(k, const_cast<PUCHAR>(data.data()), (ULONG)data.size(), nullptr, ivp, ivn, nullptr, 0, &n, flags)) >= 0;
        out.assign(n, 0);
        if (mode == "CBC") ivp = iv.data();
        if (ok) ok = (encrypt ? BCryptEncrypt(k, const_cast<PUCHAR>(data.data()), (ULONG)data.size(), nullptr, ivp, ivn, out.data(), n, &n, flags)
                              : BCryptDecrypt(k, const_cast<PUCHAR>(data.data()), (ULONG)data.size(), nullptr, ivp, ivn, out.data(), n, &n, flags)) >= 0;
        out.resize(n);
    }
    if (k) BCryptDestroyKey(k);
    BCryptCloseAlgorithmProvider(h, 0);
    return ok;
}
// ---- public-key algorithms: a key goes between script and CNG as its parts, big-endian, which the prelude keeps
// and turns into the key formats (raw, spki, pkcs8, jwk)
using Bytes = std::vector<uint8_t>;
struct CngKey {  // a key, with the provider it was made by
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    CngKey() = default;
    CngKey(const CngKey&) = delete;
    ~CngKey() {
        if (key) BCryptDestroyKey(key);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
};
Bytes padLeft(Bytes b, size_t n) {  // a big-endian number in exactly n bytes (its leading zeros added or taken off)
    while (b.size() > n && b[0] == 0) b.erase(b.begin());
    if (b.size() < n) b.insert(b.begin(), n - b.size(), 0);
    return b;
}
size_t curveBytes(const std::string& curve) { return curve == "P-256" ? 32 : curve == "P-384" ? 48 : curve == "P-521" ? 66 : 0; }
// An EC key on a NIST curve for ECDSA or ECDH, from x and y, and d when it is private (SEC 1 parts)
bool ecKey(CngKey& k, bool ecdh, const std::string& curve, const Bytes& x, const Bytes& y, const Bytes* d) {
    size_t n = curveBytes(curve);
    if (!n) return false;
    const wchar_t* alg = curve == "P-256" ? (ecdh ? BCRYPT_ECDH_P256_ALGORITHM : BCRYPT_ECDSA_P256_ALGORITHM)
                         : curve == "P-384" ? (ecdh ? BCRYPT_ECDH_P384_ALGORITHM : BCRYPT_ECDSA_P384_ALGORITHM)
                                            : (ecdh ? BCRYPT_ECDH_P521_ALGORITHM : BCRYPT_ECDSA_P521_ALGORITHM);
    ULONG magic = n == 32 ? (ecdh ? (d ? BCRYPT_ECDH_PRIVATE_P256_MAGIC : BCRYPT_ECDH_PUBLIC_P256_MAGIC) : (d ? BCRYPT_ECDSA_PRIVATE_P256_MAGIC : BCRYPT_ECDSA_PUBLIC_P256_MAGIC))
                  : n == 48 ? (ecdh ? (d ? BCRYPT_ECDH_PRIVATE_P384_MAGIC : BCRYPT_ECDH_PUBLIC_P384_MAGIC) : (d ? BCRYPT_ECDSA_PRIVATE_P384_MAGIC : BCRYPT_ECDSA_PUBLIC_P384_MAGIC))
                            : (ecdh ? (d ? BCRYPT_ECDH_PRIVATE_P521_MAGIC : BCRYPT_ECDH_PUBLIC_P521_MAGIC) : (d ? BCRYPT_ECDSA_PRIVATE_P521_MAGIC : BCRYPT_ECDSA_PUBLIC_P521_MAGIC));
    if (x.size() > n || y.size() > n || (d && d->size() > n)) return false;
    Bytes blob(sizeof(BCRYPT_ECCKEY_BLOB));
    BCRYPT_ECCKEY_BLOB head{magic, (ULONG)n};
    memcpy(blob.data(), &head, sizeof head);
    for (const Bytes* part : {&x, &y, d}) {
        if (!part) continue;
        Bytes p = padLeft(*part, n);
        blob.insert(blob.end(), p.begin(), p.end());
    }
    return BCryptOpenAlgorithmProvider(&k.alg, alg, nullptr, 0) >= 0 &&
           BCryptImportKeyPair(k.alg, nullptr, d ? BCRYPT_ECCPRIVATE_BLOB : BCRYPT_ECCPUBLIC_BLOB, &k.key, blob.data(), (ULONG)blob.size(), 0) >= 0;
}
// An RSA key from n and e, or from all of n, e, d, p, q, dp, dq and qi (PKCS #1 parts)
bool rsaKey(CngKey& k, const std::vector<Bytes>& parts) {
    bool priv = parts.size() >= 8;
    if (parts.size() < 2) return false;
    Bytes n = padLeft(parts[0], 0), e = padLeft(parts[1], 0);
    if (n.empty() || e.empty()) return false;
    BCRYPT_RSAKEY_BLOB head{priv ? (ULONG)BCRYPT_RSAFULLPRIVATE_MAGIC : (ULONG)BCRYPT_RSAPUBLIC_MAGIC, (ULONG)n.size() * 8, (ULONG)e.size(), (ULONG)n.size(), 0, 0};
    Bytes p, q;
    if (priv) {
        p = padLeft(parts[3], 0), q = padLeft(parts[4], 0);
        head.cbPrime1 = (ULONG)p.size();
        head.cbPrime2 = (ULONG)q.size();
    }
    Bytes blob(sizeof head);
    memcpy(blob.data(), &head, sizeof head);
    auto add = [&](const Bytes& b) { blob.insert(blob.end(), b.begin(), b.end()); };
    add(e);
    add(n);
    if (priv) {  // the full private blob: p, q, dp, dq, qi, d
        add(p);
        add(q);
        add(padLeft(parts[5], p.size()));
        add(padLeft(parts[6], q.size()));
        add(padLeft(parts[7], p.size()));
        add(padLeft(parts[2], n.size()));
    }
    return BCryptOpenAlgorithmProvider(&k.alg, BCRYPT_RSA_ALGORITHM, nullptr, 0) >= 0 &&
           BCryptImportKeyPair(k.alg, nullptr, priv ? BCRYPT_RSAFULLPRIVATE_BLOB : BCRYPT_RSAPUBLIC_BLOB, &k.key, blob.data(), (ULONG)blob.size(), 0) >= 0;
}
// A key's blob as CNG exports it
Bytes exportBlob(BCRYPT_KEY_HANDLE key, const wchar_t* type) {
    ULONG n = 0;
    if (BCryptExportKey(key, nullptr, type, nullptr, 0, &n, 0) < 0) return {};
    Bytes out(n);
    if (BCryptExportKey(key, nullptr, type, out.data(), n, &n, 0) < 0) return {};
    out.resize(n);
    return out;
}
std::vector<Bytes> bytesList(Vm& vm, Value v) {  // an array of buffers
    std::vector<Bytes> out;
    if (v.isObject() && v.asObject()->cls == Cls::Array)
        for (Value e : ((JSArray*)v.asObject())->elems) out.push_back(bytesArg(e));
    return out;
}
Value bufferList(Vm& vm, const std::vector<Bytes>& parts) {
    JSArray* a = vm.newArray();
    for (const Bytes& p : parts) a->elems.push_back(bufferValue(vm, p));
    return V(a);
}
// The padding information for an RSA signature (PKCS1 or PSS) with a hash
struct RsaPadding {
    BCRYPT_PKCS1_PADDING_INFO pkcs1{};
    BCRYPT_PSS_PADDING_INFO pss{};
    ULONG flags = 0;
    void* info() { return flags == BCRYPT_PAD_PSS ? (void*)&pss : (void*)&pkcs1; }
    RsaPadding(const std::string& pad, const wchar_t* hash, int saltBytes) {
        flags = pad == "PSS" ? BCRYPT_PAD_PSS : BCRYPT_PAD_PKCS1;
        pkcs1.pszAlgId = hash;
        pss.pszAlgId = hash;
        pss.cbSalt = (ULONG)std::max(0, saltBytes);
    }
};

JSFN(subtleOp) {  // data: 0 digest(hash, data), 1 hmac(hash, key, data), 2 aes(mode, encrypt, key, iv, data, tagBytes, aad),
                  // 3 pbkdf2(hash, password, salt, iterations, bytes), 4 ecGenerate(ecdh, curve) -> [x, y, d],
                  // 5 ecSign(curve, hash, [x, y, d], data), 6 ecVerify(curve, hash, [x, y], data, signature) -> boolean,
                  // 7 ecdh(curve, [x, y, d], [peer x, peer y]) -> the shared secret, 8 rsaGenerate(bits) -> [n, e, d, p, q, dp,
                  // dq, qi], 9 rsaSign(padding, hash, saltBytes, parts, data), 10 rsaVerify(padding, hash, saltBytes, [n, e],
                  // data, signature) -> boolean, 11 rsaOaep(encrypt, hash, label, parts, data); 12 ed25519Public(seed),
                  // 13 ed25519Sign(seed, data), 14 ed25519Verify(public, data, signature) -> boolean, 15 x25519(k, u),
                  // 16 x25519Public(k); null when the operation fails
    Vm& vm = ci.vm;
    std::vector<uint8_t> out;
    bool ok = false;
    switch (ci.callee->data.asInt()) {
        case 4: {
            std::string curve = str8(vm, ci.arg(1));
            size_t n = curveBytes(curve);
            CngKey k;
            const wchar_t* alg = vm.toBool(ci.arg(0)) ? (n == 32 ? BCRYPT_ECDH_P256_ALGORITHM : n == 48 ? BCRYPT_ECDH_P384_ALGORITHM : BCRYPT_ECDH_P521_ALGORITHM)
                                                      : (n == 32 ? BCRYPT_ECDSA_P256_ALGORITHM : n == 48 ? BCRYPT_ECDSA_P384_ALGORITHM : BCRYPT_ECDSA_P521_ALGORITHM);
            ULONG bits = n == 66 ? 521 : (ULONG)n * 8;
            if (!n || BCryptOpenAlgorithmProvider(&k.alg, alg, nullptr, 0) < 0 || BCryptGenerateKeyPair(k.alg, &k.key, bits, 0) < 0 ||
                BCryptFinalizeKeyPair(k.key, 0) < 0)
                return Value::null();
            Bytes blob = exportBlob(k.key, BCRYPT_ECCPRIVATE_BLOB);
            if (blob.size() != sizeof(BCRYPT_ECCKEY_BLOB) + 3 * n) return Value::null();
            const uint8_t* p = blob.data() + sizeof(BCRYPT_ECCKEY_BLOB);
            return bufferList(vm, {Bytes(p, p + n), Bytes(p + n, p + 2 * n), Bytes(p + 2 * n, p + 3 * n)});
        }
        case 5:
        case 6: {
            bool sign = ci.callee->data.asInt() == 5;
            std::string curve = str8(vm, ci.arg(0));
            std::vector<Bytes> parts = bytesList(vm, ci.arg(2));
            Bytes digest;
            CngKey k;
            if (parts.size() < (sign ? 3u : 2u) || !cngHash(str8(vm, ci.arg(1)), nullptr, bytesArg(ci.arg(3)), digest) ||
                !ecKey(k, false, curve, parts[0], parts[1], sign ? &parts[2] : nullptr))
                return sign ? Value::null() : Value::boolean(false);
            if (!sign) {
                Bytes sig = bytesArg(ci.arg(4));
                return Value::boolean(BCryptVerifySignature(k.key, nullptr, digest.data(), (ULONG)digest.size(), sig.data(), (ULONG)sig.size(), 0) >= 0);
            }
            ULONG n = 0;
            ok = BCryptSignHash(k.key, nullptr, digest.data(), (ULONG)digest.size(), nullptr, 0, &n, 0) >= 0;
            out.assign(n, 0);
            ok = ok && BCryptSignHash(k.key, nullptr, digest.data(), (ULONG)digest.size(), out.data(), n, &n, 0) >= 0;
            break;
        }
        case 7: {
            std::string curve = str8(vm, ci.arg(0));
            std::vector<Bytes> mine = bytesList(vm, ci.arg(1)), peer = bytesList(vm, ci.arg(2));
            CngKey a, b;
            BCRYPT_SECRET_HANDLE secret = nullptr;
            ULONG n = 0;
            ok = mine.size() >= 3 && peer.size() >= 2 && ecKey(a, true, curve, mine[0], mine[1], &mine[2]) && ecKey(b, true, curve, peer[0], peer[1], nullptr) &&
                 BCryptSecretAgreement(a.key, b.key, &secret, 0) >= 0 && BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, nullptr, nullptr, 0, &n, 0) >= 0;
            out.assign(n, 0);
            ok = ok && BCryptDeriveKey(secret, BCRYPT_KDF_RAW_SECRET, nullptr, out.data(), n, &n, 0) >= 0;
            if (secret) BCryptDestroySecret(secret);
            std::reverse(out.begin(), out.end());  // (CNG gives the raw secret little-endian; ECDH's is the x coordinate, big-endian)
            break;
        }
        case 8: {
            CngKey k;
            int bits = vm.toInt32(ci.arg(0));
            if (BCryptOpenAlgorithmProvider(&k.alg, BCRYPT_RSA_ALGORITHM, nullptr, 0) < 0 || BCryptGenerateKeyPair(k.alg, &k.key, (ULONG)bits, 0) < 0 ||
                BCryptFinalizeKeyPair(k.key, 0) < 0)
                return Value::null();
            Bytes blob = exportBlob(k.key, BCRYPT_RSAFULLPRIVATE_BLOB);
            if (blob.size() < sizeof(BCRYPT_RSAKEY_BLOB)) return Value::null();
            BCRYPT_RSAKEY_BLOB head;
            memcpy(&head, blob.data(), sizeof head);
            size_t at = sizeof head;
            auto take = [&](size_t len) {
                Bytes b(blob.begin() + (ptrdiff_t)std::min(at, blob.size()), blob.begin() + (ptrdiff_t)std::min(at + len, blob.size()));
                at += len;
                return b;
            };
            Bytes e = take(head.cbPublicExp), n = take(head.cbModulus), p = take(head.cbPrime1), q = take(head.cbPrime2);
            Bytes dp = take(head.cbPrime1), dq = take(head.cbPrime2), qi = take(head.cbPrime1), d = take(head.cbModulus);
            return bufferList(vm, {n, e, d, p, q, dp, dq, qi});
        }
        case 9:
        case 10: {
            bool sign = ci.callee->data.asInt() == 9;
            std::string hash = str8(vm, ci.arg(1));
            RsaPadding pad(str8(vm, ci.arg(0)), hashAlg(hash), vm.toInt32(ci.arg(2)));
            Bytes digest;
            CngKey k;
            if (!hashAlg(hash) || !cngHash(hash, nullptr, bytesArg(ci.arg(4)), digest) || !rsaKey(k, bytesList(vm, ci.arg(3))))
                return sign ? Value::null() : Value::boolean(false);
            if (!sign) {
                Bytes sig = bytesArg(ci.arg(5));
                return Value::boolean(BCryptVerifySignature(k.key, pad.info(), digest.data(), (ULONG)digest.size(), sig.data(), (ULONG)sig.size(), pad.flags) >= 0);
            }
            ULONG n = 0;
            ok = BCryptSignHash(k.key, pad.info(), digest.data(), (ULONG)digest.size(), nullptr, 0, &n, pad.flags) >= 0;
            out.assign(n, 0);
            ok = ok && BCryptSignHash(k.key, pad.info(), digest.data(), (ULONG)digest.size(), out.data(), n, &n, pad.flags) >= 0;
            out.resize(n);
            break;
        }
        case 11: {
            bool encrypt = vm.toBool(ci.arg(0));
            const wchar_t* hash = hashAlg(str8(vm, ci.arg(1)));
            Bytes label = bytesArg(ci.arg(2)), data = bytesArg(ci.arg(4));
            BCRYPT_OAEP_PADDING_INFO info{hash, label.empty() ? nullptr : label.data(), (ULONG)label.size()};
            CngKey k;
            ULONG n = 0;
            if (!hash || !rsaKey(k, bytesList(vm, ci.arg(3)))) return Value::null();
            ok = (encrypt ? BCryptEncrypt(k.key, data.data(), (ULONG)data.size(), &info, nullptr, 0, nullptr, 0, &n, BCRYPT_PAD_OAEP)
                          : BCryptDecrypt(k.key, data.data(), (ULONG)data.size(), &info, nullptr, 0, nullptr, 0, &n, BCRYPT_PAD_OAEP)) >= 0;
            out.assign(n, 0);
            ok = ok && (encrypt ? BCryptEncrypt(k.key, data.data(), (ULONG)data.size(), &info, nullptr, 0, out.data(), n, &n, BCRYPT_PAD_OAEP)
                                : BCryptDecrypt(k.key, data.data(), (ULONG)data.size(), &info, nullptr, 0, out.data(), n, &n, BCRYPT_PAD_OAEP)) >= 0;
            out.resize(n);
            break;
        }
        case 0: ok = cngHash(str8(vm, ci.arg(0)), nullptr, bytesArg(ci.arg(1)), out); break;
        case 1: {
            std::vector<uint8_t> key = bytesArg(ci.arg(1));
            ok = cngHash(str8(vm, ci.arg(0)), &key, bytesArg(ci.arg(2)), out);
            break;
        }
        case 2:
            ok = cngAes(str8(vm, ci.arg(0)), vm.toBool(ci.arg(1)), bytesArg(ci.arg(2)), bytesArg(ci.arg(3)), bytesArg(ci.arg(4)), vm.toInt32(ci.arg(5)),
                        bytesArg(ci.arg(6)), out);
            break;
        case 3: {
            const wchar_t* alg = hashAlg(str8(vm, ci.arg(0)));
            std::vector<uint8_t> pw = bytesArg(ci.arg(1)), salt = bytesArg(ci.arg(2));
            BCRYPT_ALG_HANDLE h = nullptr;
            out.assign((size_t)std::max(0, vm.toInt32(ci.arg(4))), 0);
            ok = alg && BCryptOpenAlgorithmProvider(&h, alg, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) >= 0 &&
                 BCryptDeriveKeyPBKDF2(h, pw.empty() ? nullptr : pw.data(), (ULONG)pw.size(), salt.empty() ? nullptr : salt.data(), (ULONG)salt.size(),
                                       (ULONGLONG)vm.toNumber(ci.arg(3)), out.data(), (ULONG)out.size(), 0) >= 0;
            if (h) BCryptCloseAlgorithmProvider(h, 0);
            break;
        }
        case 12: case 13: case 14: case 15: case 16: {  // (Curve25519: 32-byte keys, 64-byte signatures)
            namespace c25519 = tb::curve25519;
            auto sha = [](const std::vector<uint8_t>& d) {
                std::vector<uint8_t> h;
                cngHash("SHA-512", nullptr, d, h);
                return h;
            };
            int op = ci.callee->data.asInt();
            Bytes key = bytesArg(ci.arg(0));
            if (key.size() != 32) return op == 14 ? Value::boolean(false) : Value::null();
            if (op == 14) {
                Bytes sig = bytesArg(ci.arg(2));
                return Value::boolean(sig.size() == 64 && c25519::ed25519Verify(key.data(), bytesArg(ci.arg(1)), sig.data(), sha));
            }
            out.assign(op == 13 ? 64 : 32, 0);
            ok = true;
            if (op == 12) c25519::ed25519Public(key.data(), out.data(), sha);
            else if (op == 13) c25519::ed25519Sign(key.data(), bytesArg(ci.arg(1)), out.data(), sha);
            else if (op == 16) c25519::x25519Public(key.data(), out.data());
            else {
                Bytes u = bytesArg(ci.arg(1));
                if (u.size() != 32) return Value::null();
                c25519::x25519(key.data(), u.data(), out.data());
            }
            break;
        }
    }
    return ok ? bufferValue(vm, out) : Value::null();
}
// __compression(compress, format, bytes): the bytes compressed, or decompressed (null when they are not a valid
// stream of the format); format 0 deflate-raw, 1 deflate, 2 gzip
JSFN(compressionFn) {
    Vm& vm = ci.vm;
    std::vector<uint8_t> in = bytesArg(ci.arg(2)), out;
    int format = vm.toInt32(ci.arg(1));
    if (vm.toBool(ci.arg(0))) return bufferValue(vm, deflate_data(in.data(), in.size(), format));
    return inflate_data(in.data(), in.size(), format, out) ? bufferValue(vm, out) : Value::null();
}
// __animStyle(element, [[property, value], ...] or null): what script animations make an element's properties now
JSFN(animStyleFn) {
    Impl& im = I(ci.vm);
    Node* n = toNode(ci.arg(0));
    if (!n || n->type != Node::T::Element) return Value::undef();
    std::vector<std::pair<std::string, std::string>> values;
    if (ci.arg(1).isObject() && ci.arg(1).asObject()->cls == Cls::Array)
        for (Value pair : ((JSArray*)ci.arg(1).asObject())->elems)
            if (pair.isObject() && pair.asObject()->cls == Cls::Array && ((JSArray*)pair.asObject())->elems.size() == 2)
                values.emplace_back(str8(ci.vm, ((JSArray*)pair.asObject())->elems[0]), str8(ci.vm, ((JSArray*)pair.asObject())->elems[1]));
    if (values == n->animated) return Value::undef();
    n->animated = std::move(values);
    im.changed(n);
    return Value::undef();
}
// __textSelection: get(control) -> [start, end, direction]; set(control, start, end, direction): the prelude has
// checked and clamped them (HTML 4.10.20.8)
JSFN(textSelectionOp) {
    Impl& im = I(ci.vm);
    Vm& vm = ci.vm;
    Node* n = toNode(ci.arg(0));
    if (!n || !(n->is("input") || n->is("textarea"))) return Value::undef();
    if (ci.callee->data.asInt() == 0) {
        uint32_t s = 0, e = 0;
        uint8_t d = 0;
        im.client.textSelection(n, s, e, d);
        uint32_t len = (uint32_t)control_value(n).size();  // (a value that changed under it does not leave it past its end)
        JSArray* out = vm.newArray();
        out->elems = {Value::i32((int32_t)std::min(s, len)), Value::i32((int32_t)std::min(e, len)), Value::i32(d)};
        return V(out);
    }
    uint32_t len = (uint32_t)control_value(n).size();
    uint32_t s = (uint32_t)std::clamp(vm.toNumber(ci.arg(1)), 0.0, (double)len), e = (uint32_t)std::clamp(vm.toNumber(ci.arg(2)), 0.0, (double)len);
    im.client.setTextSelection(n, std::min(s, e), e, (uint8_t)std::clamp(vm.toInt32(ci.arg(3)), 0, 2));
    return Value::undef();
}
// __selection: get() -> [anchor node, offset, focus node, offset] or null; set(anchor, offset, focus, offset); and
// what moves it as the live range it is: data(text, offset, count, length), split(text, rest, offset),
// merge(gone, into, at) (Client::selectionAdjust)
JSFN(selectionOp) {
    Impl& im = I(ci.vm);
    Vm& vm = ci.vm;
    if (ci.callee->data.asInt() == 0) {
        Node *a = nullptr, *f = nullptr;
        uint32_t ao = 0, fo = 0;
        if (!im.client.selection(a, ao, f, fo)) return Value::null();
        JSArray* out = vm.newArray();
        out->elems = {im.wrap(a), Value::i32((int32_t)ao), im.wrap(f), Value::i32((int32_t)fo)};
        return V(out);
    }
    if (int op = ci.callee->data.asInt(); op >= 2) {  // data(node, offset, count, length), split(node, rest, offset), merge(gone, into, at)
        Node* a = toNode(ci.arg(0));
        if (!a) return Value::undef();
        if (op == 2) {
            im.dataTold = a;
            im.client.selectionAdjust(2, a, nullptr, vm.toInt32(ci.arg(1)), (uint32_t)vm.toInt32(ci.arg(2)), (uint32_t)vm.toInt32(ci.arg(3)));
        } else {
            im.client.selectionAdjust(op == 3 ? 3 : 4, a, toNode(ci.arg(1)), vm.toInt32(ci.arg(2)), 0, 0);
        }
        return Value::undef();
    }
    Node* a = toNode(ci.arg(0));
    Node* f = toNode(ci.arg(2));
    im.client.setSelection(a, (uint32_t)vm.toInt32(ci.arg(1)), f ? f : a, (uint32_t)vm.toInt32(ci.arg(3)));
    return Value::undef();
}
JSFN(windowNameGet) { return val8(ci.vm, I(ci.vm).client.windowName()); }
JSFN(windowNameSet) {
    I(ci.vm).client.setWindowName(str8(ci.vm, ci.arg(0)));
    return Value::undef();
}
// ---- MessagePorts entangled across script environments (HTML 9.4.4): a port transferred to a worker or another
// window becomes a pair of ends, one in each environment, between which messages go serialized. The ends are kept
// here for the whole process (one UI thread), each with the environment that holds it and what was sent to it.
struct PortEnd {
    ScriptHost::Impl* owner = nullptr;
    std::deque<std::string> inbox;
};
std::map<int, std::array<PortEnd, 2>> g_ports;
int g_nextPort = 0;
JSFN(portsOp) {  // data: 0 bridge() -> id, this environment holding end 0; 1 claim(id, side); 2 post(id, side, data); 3 hook(fn)
    Impl& im = I(ci.vm);
    Vm& vm = ci.vm;
    switch (ci.callee->data.asInt()) {
        case 0: {
            int id = ++g_nextPort;
            g_ports[id][0].owner = &im;
            return Value::i32(id);
        }
        case 1: {
            auto it = g_ports.find(vm.toInt32(ci.arg(0)));
            int side = vm.toInt32(ci.arg(1)) & 1;
            if (it != g_ports.end()) {
                it->second[side].owner = &im;
                if (!it->second[side].inbox.empty()) im.client.wake(0);
            }
            return Value::undef();
        }
        case 2: {
            auto it = g_ports.find(vm.toInt32(ci.arg(0)));
            if (it == g_ports.end()) return Value::undef();
            PortEnd& to = it->second[1 - (vm.toInt32(ci.arg(1)) & 1)];
            to.inbox.push_back(str8(vm, ci.arg(2)));
            if (to.owner) to.owner->client.wake(0);
            return Value::undef();
        }
        default: im.portsHook = ci.arg(0); return Value::undef();
    }
}
void deliverPorts(Impl& im) {  // what other environments sent to the ends this one holds
    if (!im.vm.isCallable(im.portsHook)) return;
    std::vector<std::tuple<int, int, std::string>> got;
    for (auto& [id, ends] : g_ports)
        for (int side = 0; side < 2; ++side)
            if (ends[side].owner == &im)
                while (!ends[side].inbox.empty()) {
                    got.emplace_back(id, side, std::move(ends[side].inbox.front()));
                    ends[side].inbox.pop_front();
                }
    if (got.empty()) return;
    Entry entry(im);
    for (auto& [id, side, data] : got) {
        Value args[3] = {Value::i32(id), Value::i32(side), im.vm.strv(utf8to16(data))};
        try {
            im.vm.call(im.portsHook, Value::undef(), args, 3);
        } catch (JSThrow&) {
            im.reportError();
        }
    }
}
// window.top (HTML 7.3.1): this window, or the proxy of the top-level one when this is a frame's
JSFN(windowTopFn) {
    Impl& im = I(ci.vm);
    if (!im.client.windowAlive(im.client.windowId())) return Value::null();  // (a discarded frame's: HTML 7.2.2)
    int top = im.client.windowTop();
    if (!top || top == im.client.windowId() || !im.framesHook.isObject()) return V(ci.vm.global);
    Value fn = ci.vm.get(im.framesHook, "proxy"), arg = Value::i32(top);
    return ci.vm.isCallable(fn) ? ci.vm.call(fn, Value::undef(), &arg, 1) : V(ci.vm.global);
}
// A window of another page in this engine (a frame of the same origin, or the parent of one): its global object
Value sharedWindow(Impl& im, ScriptHost* h) {
    if (!h || !h->impl() || &h->impl()->vm != &im.vm || h->impl()->dead) return Value::null();
    return V(im.vm.fieldsOf(h->impl()->realm).global);
}
// __frames: the windows around this one, for the prelude's window proxies
JSFN(framesOp) {  // data: 0 self, 1 parent, 2 top, 3 children, 4 ofElement(el), 5 alive(id), 6 post(id, data, targetOrigin),
                  // 7 navigate(id, url, replace), 8 hook(object), 9 parentOf(id), 10 lengthOf(id)
    Impl& im = I(ci.vm);
    Vm& vm = ci.vm;
    switch (ci.callee->data.asInt()) {
        case 0: return Value::i32(im.client.windowId());
        case 1: return Value::i32(im.client.windowParent());
        case 2: return Value::i32(im.client.windowTop());
        case 3: {
            JSArray* a = vm.newArray();
            for (int id : im.client.windowFrames()) a->elems.push_back(Value::i32(id));
            return V(a);
        }
        case 4: {
            Node* n = toNode(ci.arg(0));
            return Value::i32(n ? im.client.frameOfElement(n) : 0);
        }
        case 5: return Value::boolean(im.client.windowAlive(vm.toInt32(ci.arg(0))));
        case 6: im.client.windowPost(vm.toInt32(ci.arg(0)), str8(vm, ci.arg(1)), utf16to8(vm.toStr16(vm.get(V(vm.global), "origin"))), str8(vm, ci.arg(2))); return Value::undef();
        case 7: return Value::boolean(im.client.windowNavigate(vm.toInt32(ci.arg(0)), str8(vm, ci.arg(1)), vm.toBool(ci.arg(2))));
        case 9: return Value::i32(im.client.windowParentOf(vm.toInt32(ci.arg(0))));
        case 10: return Value::i32(im.client.windowFrameCount(vm.toInt32(ci.arg(0))));
        case 13: {  // windowOf(id): the window itself when it is in this engine, else null
            ScriptHost* h = im.client.windowHost(vm.toInt32(ci.arg(0)));
            return sharedWindow(im, h);
        }
        case 14: {  // frameWindow(iframe, create): an iframe's window when it is in this engine
            Node* n = toNode(ci.arg(0));
            return n ? sharedWindow(im, im.client.frameHost(n, vm.toBool(ci.arg(1)))) : Value::null();
        }
        case 15: {  // frameDocument(iframe): its document, when its window is in this engine (HTML 4.8.5 contentDocument)
            Node* n = toNode(ci.arg(0));
            ScriptHost* h = n ? im.client.frameHost(n, true) : nullptr;
            if (sharedWindow(im, h).isNull()) return Value::null();
            Impl& other = *h->impl();
            RealmScope there(vm, other.realm);  // its wrappers are made in its realm
            return other.wrap(other.doc.root.get());
        }
        case 16: {  // frameElement(): this window's iframe, when the parent's window is in this engine
            Node* el = im.client.frameElementNode();
            ScriptHost* parent = im.client.windowHost(im.client.windowParent());
            if (!el || !im.client.windowAlive(im.client.windowId()) || sharedWindow(im, parent).isNull()) return Value::null();
            Impl& other = *parent->impl();
            RealmScope there(vm, other.realm);
            return other.wrap(el);
        }
        case 17: {  // incumbent(): the window id of the realm that called into this one (HTML 8.1.3.5)
            Impl* caller = (Impl*)vm.fieldsOf(vm.incumbentRealm()).hostData;
            return Value::i32(caller ? caller->client.windowId() : im.client.windowId());
        }
        case 12: {  // childOf(id, index or name)
            int id = vm.toInt32(ci.arg(0));
            Value key = ci.arg(1);
            return Value::i32(key.isNumber() ? im.client.windowChild(id, vm.toInt32(key)) : im.client.windowChildNamed(id, str8(vm, key)));
        }
        case 11: {  // blankWindow(iframe)
            Node* n = toNode(ci.arg(0));
            if (!n || !n->is("iframe")) return Value::null();
            auto it = im.blankRealms.find(n);
            if (it != im.blankRealms.end()) return V(vm.fieldsOf(it->second).global);
            JSObject* opener = vm.global;
            Value top = vm.get(V(opener), "top");
            uint16_t id = vm.createRealm();
            im.blankRealms[n] = id;
            RealmScope scope(vm, id);
            JSObject* g = vm.global;
            for (const char* name : {"window", "self", "frames"}) vm.def(g, name, V(g), PF_W | PF_C | PF_E);
            vm.def(g, "parent", V(opener), PF_W | PF_C | PF_E);
            vm.def(g, "top", top, PF_W | PF_C | PF_E);
            vm.def(g, "length", Value::i32(0), PF_W | PF_C | PF_E);
            return V(g);
        }
        case 8: im.framesHook = ci.arg(0); return Value::undef();
        case 19:  // (none while the document unloads: HTML 7.2.2.1, the window open steps)
            if (im.terminating) return Value::i32(0);
            return Value::i32(im.client.openWindow(str8(vm, ci.arg(0)), str8(vm, ci.arg(1)), vm.toBool(ci.arg(2))));  // open(url, target, noopener)
        case 20: return Value::i32(im.client.windowOpener());
        case 21: im.client.disownOpener(); return Value::undef();
        case 22: im.client.closeWindow(vm.toInt32(ci.arg(0))); return Value::undef();
        case 18: {  // shared(): one object for the preludes of all the windows of this engine, kept by its page
            Impl* owner = &im;
            for (uint16_t r = 0; r < vm.realms.size(); ++r)
                if (Impl* h = (Impl*)vm.fieldsOf(r).hostData; h && h->ownedVm) owner = h;
            if (!owner->engineShared.isObject()) owner->engineShared = V(vm.newObject());
            return owner->engineShared;
        }
        default: return Value::undef();
    }
}
// onclick and the other event handler IDL attributes (HTML 8.1.8.1); the callee's name says which
const void* handlerKey(CallInfo& ci) {
    Impl& im = I(ci.vm);
    if (Node* n = toNode(ci.thisv)) return n;
    if (ci.thisv.isNullish() || (ci.thisv.isObject() && ci.thisv.asObject() == ci.vm.global)) return &im;
    illegal(ci, "an event target");
}
std::string handlerName(CallInfo& ci) {
    std::string n = utf16to8(ci.callee->name->s);
    return n.substr(n.find(' ') + 1);  // "get onclick"
}
// <body> stands in for the window for the window's own handlers (HTML 8.1.8.2)
const void* handlerOwner(CallInfo& ci, const std::string& name) {
    Impl& im = I(ci.vm);
    const void* key = handlerKey(ci);
    return key == im.doc.body && Impl::windowForwarded(name) ? (const void*)&im : key;
}
JSFN(handlerGet) {
    std::string name = handlerName(ci);
    return I(ci.vm).handlerValue(handlerOwner(ci, name), name);
}
JSFN(handlerSet) {
    Impl& im = I(ci.vm);
    std::string name = handlerName(ci);
    Value v = ci.arg(0);
    const void* key = handlerOwner(ci, name);
    im.handlers[key][name] = Impl::Handler{v.isObject() ? v : Value::null(), "", false};
    const Node* owner = key == (const void*)&im ? (Impl::windowForwarded(name) ? im.doc.body : nullptr) : (const Node*)key;
    im.placeHandler(key, name, v.isObject(), owner && owner->type == Node::T::Element && owner->attr(name));
    return Value::undef();
}
JSFN(scrollToFn) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Value a0 = ci.arg(0);
    double y = a0.isObject() ? vm.toNumber(vm.get(a0, "top")) : vm.toNumber(ci.arg(1));
    if (ci.callee->data.asInt() == 1) {  // scrollBy
        float w, h, sy;
        im.client.viewport(w, h, sy);
        y += sy;
    }
    if (y == y) im.client.scrollTo((float)y);
    return Value::undef();
}
JSFN(mediaMatchesFn) {  // __mediaMatches(list): whether a media query list matches the viewport now (CSSOM View 4.2)
    float w, h, sy;
    I(ci.vm).client.viewport(w, h, sy);
    return Value::boolean(media_matches(str8(ci.vm, ci.arg(0)), MediaEnv{w, h, 1}));
}
JSFN(mediaSerializeFn) { return val8(ci.vm, media_serialize(str8(ci.vm, ci.arg(0)))); }  // __mediaSerialize(list)
JSFN(mediaHookSet) {
    I(ci.vm).mediaHook = ci.arg(0);
    return Value::undef();
}
JSFN(resizeHookSet) {  // __resizeHook(steps or null)
    I(ci.vm).resizeHook = ci.arg(0);
    return Value::undef();
}
static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
JSFN(btoaFn) {
    Vm& vm = ci.vm;
    const std::u16string& s = vm.toStr16(ci.arg(0));
    std::string out;
    for (size_t i = 0; i < s.size(); i += 3) {
        uint32_t b[3] = {0, 0, 0};
        size_t n = std::min<size_t>(3, s.size() - i);
        for (size_t k = 0; k < n; ++k) {
            if (s[i + k] > 255) vm.throwError(Err::Error, "InvalidCharacterError: btoa: the string contains characters outside of the Latin1 range");
            b[k] = s[i + k];
        }
        uint32_t v = (b[0] << 16) | (b[1] << 8) | b[2];
        out += kB64[v >> 18];
        out += kB64[(v >> 12) & 63];
        out += n > 1 ? kB64[(v >> 6) & 63] : '=';
        out += n > 2 ? kB64[v & 63] : '=';
    }
    return vm.strv(out);
}
JSFN(atobFn) {
    Vm& vm = ci.vm;
    std::string in = str8(vm, ci.arg(0));
    std::u16string out;
    uint32_t acc = 0;
    int bits = 0;
    for (char c : in) {
        if (isws(c) || c == '=') continue;
        const char* p = strchr(kB64, c);
        if (!p || !c) vm.throwError(Err::Error, "InvalidCharacterError: atob: the string is not correctly encoded");
        acc = (acc << 6) | (uint32_t)(p - kB64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += (char16_t)((acc >> bits) & 255);
        }
    }
    return vm.strv(std::move(out));
}

// ---- location
JSFN(locationGet) {  // data: which part
    Vm& vm = ci.vm;
    Url u = Url::parse(I(vm).url);
    std::string v;
    switch (ci.callee->data.asInt()) {
        case 0: v = I(vm).url; break;
        case 1: v = u.scheme + ":"; break;
        case 2: v = u.hostport(); break;
        case 3: v = u.host; break;
        case 4: v = u.port; break;
        case 5: v = u.path.empty() ? "/" : u.path; break;
        case 6: v = u.hasQuery && !u.query.empty() ? "?" + u.query : ""; break;
        case 7: v = u.hasFragment && !u.fragment.empty() ? "#" + u.fragment : ""; break;
        default: v = u.special && !u.host.empty() ? u.origin() : "null";
    }
    return val8(vm, v);
}
JSFN(locationSet) {  // href, hash, search, pathname assignments and assign()/replace(): data2 = 1 for replace
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    std::string v = str8(vm, ci.arg(0));
    int which = ci.callee->data.asInt();
    if (which == 7 && !v.empty() && v[0] != '#') v = "#" + v;
    if (which == 6 && !v.empty() && v[0] != '?') v = "?" + v;
    // a whole URL is parsed against the document of the script that started this task (HTML 7.2.4: the entry
    // settings object), which for a frame's location set by its parent is the parent's
    std::string base = im.url;
    if (which == 0) {
        uint16_t entry = vm.currentRealm;
        for (size_t k = vm.realmCallers.size(); k-- > 0;)
            if (vm.realmCallers[k] == Vm::kHostEntry) {
                if (k + 1 < vm.realmCallers.size()) entry = vm.realmCallers[k + 1];
                break;
            }
        if (Impl* e = (Impl*)vm.fieldsOf(entry).hostData) base = e->doc.baseUrl.empty() ? e->url : e->doc.baseUrl;
    }
    std::string target = resolve_url(base, v);
    // the window whose script asked (the incumbent's) may be another one of this engine, whose sandboxing may not
    // allow it to navigate this one (HTML 7.4.2.1)
    Impl* source = (Impl*)vm.fieldsOf(vm.incumbentRealm()).hostData;
    if (source && source != &im && !source->client.allowedToNavigate(im.client.windowId()))
        throwDom(im, "SecurityError", ("Failed to set the 'href' property on 'Location': The current window does not have permission to navigate the target frame to '" + target + "'.").c_str());
    im.client.navigate(target, ci.callee->data2.asInt() == 1, source && source != &im ? source->url : std::string());
    return Value::undef();
}
JSFN(locationReload) {
    I(ci.vm).client.reloadDocument(I(ci.vm).url);
    return Value::undef();
}
JSFN(locationToString) { return val8(ci.vm, I(ci.vm).url); }
// ---- history (HTML 7.2.5, the History interface)
[[noreturn]] void throwDom(Impl& im, const char* name, const char* message) {
    Value args[] = {val8(im.vm, message), val8(im.vm, name)};
    im.vm.throwValue(im.vm.construct(im.domException, args, 2, im.domException));
}
}  // namespace
void ScriptHost::Impl::Canvases::securityError(const char* message) { throwDom(im, "SecurityError", message); }
namespace {
// What a node's wrapper keeps for its [SameObject] attributes: the collections at their CollKind, the token lists
// after them
Value& keptOnWrapper(Impl& im, Node* n, size_t at) {
    JSHost* w = (JSHost*)im.wrap(n).asObject();
    if (!w->slotA.isObject()) w->slotA = V(im.vm.newArray());
    JSArray* kept = (JSArray*)w->slotA.asObject();
    if (kept->elems.size() <= at) kept->elems.resize(at + 1, Value::undef());
    return kept->elems[at];
}

// ---- DOMTokenList (DOM 7.1): the tokens of one attribute as an ordered set: classList, relList, htmlFor, sandbox...
// The tokens each one supports, for supports() (none: it throws a TypeError)
enum TokenSet : int32_t { TS_None, TS_LinkRel, TS_HyperlinkRel, TS_Sandbox };
constexpr size_t kTokenListSlot = 64;  // where the wrapper keeps them, after the collections
bool tokenSupported(int set, const std::string& token) {
    static const std::unordered_set<std::string> linkRel{"stylesheet"};  // the link types this browser acts on
    static const std::unordered_set<std::string> hyperlinkRel{"noopener", "noreferrer", "opener"};
    static const std::unordered_set<std::string> sandbox{
        "allow-downloads", "allow-forms", "allow-modals", "allow-orientation-lock", "allow-pointer-lock", "allow-popups",
        "allow-popups-to-escape-sandbox", "allow-presentation", "allow-same-origin", "allow-scripts", "allow-top-navigation",
        "allow-top-navigation-by-user-activation", "allow-top-navigation-to-custom-protocols"};
    const auto& in = set == TS_LinkRel ? linkRel : set == TS_HyperlinkRel ? hyperlinkRel : sandbox;
    return in.count(lower(token)) > 0;
}
// The ordered set parser (DOM 2.3): split on ASCII whitespace, without repeats
std::vector<std::string> orderedSet(const std::string* value) {
    std::vector<std::string> out;
    if (!value) return out;
    size_t i = 0;
    while (i < value->size()) {
        while (i < value->size() && isws((*value)[i])) ++i;
        size_t st = i;
        while (i < value->size() && !isws((*value)[i])) ++i;
        if (i > st) {
            std::string token = value->substr(st, i - st);
            if (std::find(out.begin(), out.end(), token) == out.end()) out.push_back(std::move(token));
        }
    }
    return out;
}
struct TokenListOf {
    Node* n;
    std::string attr;
    int supported;
};
TokenListOf tokenListOf(Vm& vm, JSObject* o) {
    JSHost* h = (JSHost*)o;
    return {(Node*)h->ptr, utf16to8(h->slotA.asString()->s), h->slotB.asInt()};
}
bool tokenListHookGet(Vm& vm, JSObject* o, PropKey k, Value& out) {
    if (!k.isIndex()) return false;
    TokenListOf tl = tokenListOf(vm, o);
    auto tokens = orderedSet(tl.n->attr(tl.attr));
    if (k.asIndex() >= tokens.size()) return false;
    out = val8(vm, tokens[k.asIndex()]);
    return true;
}
void tokenListHookKeys(Vm& vm, JSObject* o, std::vector<PropKey>& out) {
    TokenListOf tl = tokenListOf(vm, o);
    size_t n = orderedSet(tl.n->attr(tl.attr)).size();
    for (uint32_t i = 0; i < n; ++i) out.push_back(PropKey::index(i));
}
const HostHooks kTokenListHooks{tokenListHookGet, nullptr, nullptr, tokenListHookKeys};
JSFN(tokenListGet) {  // data: the attribute; data2: its TokenSet ([SameObject])
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = thisElem(ci);
    std::string attr = utf16to8(ci.callee->data.asString()->s);
    static const char* order[] = {"class", "rel", "for", "sandbox", "sizes", "blocking"};
    size_t at = kTokenListSlot;
    for (size_t i = 0; i < std::size(order); ++i)
        if (attr == order[i]) at += i;
    Value& kept = keptOnWrapper(im, n, at);
    if (kept.isUndef()) {
        JSHost* h = vm.alloc<JSHost>();
        h->hostKind = HK_ClassList;
        h->ptr = n;
        h->proto = im.classListProto;
        h->hooks = &kTokenListHooks;
        h->slotA = ci.callee->data;
        h->slotB = ci.callee->data2;
        kept = V(h);
    }
    return kept;
}
JSFN(tokenListPut) {  // [PutForwards=value]
    Node* n = thisElem(ci);
    std::string value = str8(ci.vm, ci.arg(0));
    I(ci.vm).changeAttribute(n, utf16to8(ci.callee->data.asString()->s), &value);
    return Value::undef();
}
JSFN(tokenListOp) {  // data: 0 add, 1 remove, 2 toggle, 3 contains, 4 replace, 5 supports
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    TokenListOf tl = tokenListOf(vm, thisHost(ci, HK_ClassList));
    int op = ci.callee->data.asInt();
    auto tokens = orderedSet(tl.n->attr(tl.attr));
    auto has = [&](const std::string& c) { return std::find(tokens.begin(), tokens.end(), c) != tokens.end(); };
    auto drop = [&](const std::string& c) { tokens.erase(std::remove(tokens.begin(), tokens.end(), c), tokens.end()); };
    auto valid = [&](const std::string& c) {
        if (c.empty()) throwDom(im, "SyntaxError", "The token is empty");
        for (char ch : c)
            if (isws(ch)) throwDom(im, "InvalidCharacterError", "The token has whitespace in it");
    };
    if (op == 3) return Value::boolean(has(str8(vm, ci.arg(0))));
    if (op == 5) {
        if (tl.supported == TS_None) vm.throwError(Err::TypeError, "This attribute has no supported tokens");
        return Value::boolean(tokenSupported(tl.supported, str8(vm, ci.arg(0))));
    }
    Value result = Value::undef();
    if (op == 0 || op == 1) {
        std::vector<std::string> args;
        for (int i = 0; i < ci.argc; ++i) valid(args.emplace_back(str8(vm, ci.args[i])));
        for (auto& c : args) {
            if (op == 0 && !has(c)) tokens.push_back(c);
            if (op == 1) drop(c);
        }
    } else if (op == 2) {
        std::string c = str8(vm, ci.arg(0));
        valid(c);
        if (has(c)) {
            if (ci.argc > 1 && vm.toBool(ci.args[1])) return Value::boolean(true);
            drop(c);
            result = Value::boolean(false);
        } else {
            if (ci.argc > 1 && !vm.toBool(ci.args[1])) return Value::boolean(false);
            tokens.push_back(c);
            result = Value::boolean(true);
        }
    } else {  // replace
        std::string from = str8(vm, ci.arg(0)), to = str8(vm, ci.arg(1));
        valid(from);
        valid(to);
        if (!has(from)) return Value::boolean(false);
        // the first of either becomes the new token, and the rest of both go
        size_t first = 0;
        while (tokens[first] != from && tokens[first] != to) ++first;
        tokens[first] = to;
        for (size_t i = tokens.size(); i-- > first + 1;)
            if (tokens[i] == from || tokens[i] == to) tokens.erase(tokens.begin() + (long)i);
        result = Value::boolean(true);
    }
    // the update steps: an attribute that is not there and an empty set leave it so
    if (!tl.n->attr(tl.attr) && tokens.empty()) return result;
    std::string value;
    for (auto& c : tokens) value += (value.empty() ? "" : " ") + c;
    im.changeAttribute(tl.n, tl.attr, &value);
    return result;
}
JSFN(tokenListLength) {
    TokenListOf tl = tokenListOf(ci.vm, thisHost(ci, HK_ClassList));
    return Value::num((double)orderedSet(tl.n->attr(tl.attr)).size());
}
JSFN(tokenListValue) {  // value and the stringifier: the attribute's value
    TokenListOf tl = tokenListOf(ci.vm, thisHost(ci, HK_ClassList));
    const std::string* v = tl.n->attr(tl.attr);
    return v ? val8(ci.vm, *v) : V(ci.vm.a.empty);
}
JSFN(tokenListSetValue) {
    TokenListOf tl = tokenListOf(ci.vm, thisHost(ci, HK_ClassList));
    std::string value = str8(ci.vm, ci.arg(0));
    I(ci.vm).changeAttribute(tl.n, tl.attr, &value);
    return Value::undef();
}
JSFN(tokenListItem) {
    TokenListOf tl = tokenListOf(ci.vm, thisHost(ci, HK_ClassList));
    auto tokens = orderedSet(tl.n->attr(tl.attr));
    double i = ci.vm.toInteger(ci.arg(0));
    return i >= 0 && i < (double)tokens.size() ? val8(ci.vm, tokens[(size_t)i]) : Value::null();
}
JSFN(domExceptionSet) {  // __domException(class): the prelude hands over its DOMException
    I(ci.vm).domException = ci.arg(0);
    return Value::undef();
}
Impl& historyOf(CallInfo& ci) {  // the members of History work on the history object and nothing else
    Impl& im = I(ci.vm);
    if (!ci.thisv.isObject() || ci.thisv.asObject() != im.historyObject) ci.vm.throwError(Err::TypeError, "Illegal invocation");
    return im;
}
// Whether a document at `from` can have its URL rewritten to `to` (HTML 7.2.5).
bool canRewriteUrl(const std::string& from, const std::string& to) {
    Url a = Url::parse(from), b = Url::parse(to);
    if (!b.valid || a.scheme != b.scheme || a.host != b.host || a.port != b.port) return false;
    if (b.scheme == "http" || b.scheme == "https") return true;
    if (a.path != b.path) return false;
    return b.scheme == "file" || a.query == b.query;
}
JSFN(historyPushState) {  // data: 0 pushState, 1 replaceState (the shared history push/replace state steps)
    Vm& vm = ci.vm;
    Impl& im = historyOf(ci);
    bool push = ci.callee->data.asInt() == 0;
    Value state = ci.arg(0).isUndef() ? Value::null() : vm.call(im.cloneFn, Value::undef(), ci.arg(0));
    std::vector<Value> held{state};
    RootScope keep(vm, held);
    std::string next = im.url;
    Value to = ci.arg(2);
    if (!to.isNullish() && !str8(vm, to).empty()) {
        next = resolve_url(im.url, str8(vm, to));
        if (!canRewriteUrl(im.url, next)) throwDom(im, "SecurityError", "The URL of a history state must stay within the document's origin");
    }
    // the navigate event of the Navigation API, which may cancel it (HTML 7.4.2.3)
    if (vm.toBool(im.navHook("history", {val8(vm, next), val8(vm, push ? "push" : "replace")}))) return Value::undef();
    // the URL and history update steps (HTML 7.4.4)
    if (push) {
        im.session.resize(im.sessionAt + 1);
        im.session.push_back(im.newEntry(next, state));
        ++im.sessionAt;
    } else {
        Value navState = im.session[im.sessionAt].navState;
        im.session[im.sessionAt] = im.newEntry(next, state, im.session[im.sessionAt].key);
        im.session[im.sessionAt].navState = navState;
    }
    im.url = next;
    im.client.urlChanged(next, push);
    im.navHook("changed", {val8(vm, push ? "push" : "replace")});
    return Value::undef();
}
// ---- the native side of the Navigation API (HTML 7.2.6), which the prelude builds window.navigation on
JSFN(navEntries) {  // [[url, key, id, navigation API state], ...] of this document's entries
    Impl& im = I(ci.vm);
    JSArray* list = ci.vm.newArray();
    for (auto& e : im.session) {
        JSArray* one = ci.vm.newArray();
        one->elems = {val8(ci.vm, e.url), val8(ci.vm, e.key), val8(ci.vm, e.id), e.navState};
        list->elems.push_back(V(one));
    }
    return V(list);
}
JSFN(navIndex) { return Value::i32((int32_t)I(ci.vm).sessionAt); }
JSFN(navCanRewrite) { return Value::boolean(canRewriteUrl(I(ci.vm).url, str8(ci.vm, ci.arg(0)))); }
JSFN(navCommit) {  // commit(url, state, replace): an intercepted navigation changes the URL without a load
    Impl& im = I(ci.vm);
    std::string next = str8(ci.vm, ci.arg(0));
    bool replace = ci.vm.toBool(ci.arg(2));
    if (!canRewriteUrl(im.url, next)) return Value::undef();
    if (replace) {
        im.session[im.sessionAt] = im.newEntry(next, Value::null(), im.session[im.sessionAt].key);
    } else {
        im.session.resize(im.sessionAt + 1);
        im.session.push_back(im.newEntry(next, Value::null()));
        ++im.sessionAt;
    }
    im.session[im.sessionAt].navState = ci.arg(1);
    std::string old = im.url;
    im.url = next;
    im.client.urlChanged(next, !replace);
    if (Url::parse(old).fragment != Url::parse(next).fragment) {
        im.hashChanges.push_back({old, next});
        im.client.wake(0);
    }
    return Value::undef();
}
JSFN(navSetState) {
    Impl& im = I(ci.vm);
    im.session[im.sessionAt].navState = ci.arg(0);
    return Value::undef();
}
JSFN(navTraverse) {
    Impl& im = I(ci.vm);
    im.skipNavigateEvent = true;
    im.client.traverse(ci.vm.toInt32(ci.arg(0)));
    return Value::undef();
}
JSFN(navGo) {  // go(url, replace): a navigation the browser carries out, whose navigate event has been fired
    Impl& im = I(ci.vm);
    im.skipNavigateEvent = true;
    im.client.navigate(str8(ci.vm, ci.arg(0)), ci.vm.toBool(ci.arg(1)));
    return Value::undef();
}
JSFN(navReload) {
    Impl& im = I(ci.vm);
    im.skipNavigateEvent = true;
    im.client.navigate(im.url, true);
    return Value::undef();
}
JSFN(navHooksSet) {
    I(ci.vm).navHooks = ci.arg(0);
    return Value::undef();
}

JSFN(historyGet) {  // data: 0 length, 1 state, 2 scrollRestoration
    Impl& im = historyOf(ci);
    switch (ci.callee->data.asInt()) {
        case 0: return Value::i32(im.client.historyLength());
        case 1: return im.session[im.sessionAt].state;
        default: return val8(ci.vm, im.manualScrollRestoration ? "manual" : "auto");
    }
}
JSFN(historySetScrollRestoration) {
    Impl& im = historyOf(ci);
    std::string mode = str8(ci.vm, ci.arg(0));
    if (mode == "auto" || mode == "manual") im.manualScrollRestoration = mode == "manual";  // other values are ignored
    return Value::undef();
}
JSFN(historyGo) {  // data: the delta of back() and forward(), 0 for go(delta)
    Impl& im = historyOf(ci);
    int delta = ci.callee->data.asInt();
    if (delta == 0) delta = ci.vm.toInt32(ci.arg(0));
    if (delta == 0) im.client.navigate(im.url, true);  // go(0) reloads
    else im.client.traverse(delta);
    return Value::undef();
}

// ---- storage
Store& storeOf(JSObject* o) { return ((StorageArea*)((JSHost*)o)->ptr)->items; }
void storePut(Store& s, const std::u16string& key, const std::u16string& val);  // (below)
// A change of a storage area, told to the browser (the other documents' storage events, and keeping it)
void storageChanged(Vm& vm, JSObject* o, const std::u16string* key, const std::u16string* oldValue, const std::u16string* newValue) {
    Impl& im = I(vm);
    im.client.storageChanged(((JSHost*)o)->ptr == im.localArea.get(), key, oldValue, newValue);
}
// setItem (HTML 12.2.1.2): nothing when it has the value already; a QuotaExceededError past 5 MiB of keys and values
constexpr size_t kStorageQuota = 5 * 1024 * 1024;
void storageSet(Vm& vm, JSObject* o, const std::u16string& key, const std::u16string& value) {
    Store& s = storeOf(o);
    const std::u16string* had = nullptr;
    size_t used = 0;
    for (auto& e : s) {
        if (e.first == key) had = &e.second;
        else used += e.first.size() + e.second.size();
    }
    if (had && *had == value) return;
    if (used + key.size() + value.size() > kStorageQuota)
        throwDom(I(vm), "QuotaExceededError", ("Failed to execute 'setItem' on 'Storage': Setting the value of '" + utf16to8(key) + "' exceeded the quota.").c_str());
    std::u16string old = had ? *had : std::u16string();
    bool existed = had != nullptr;
    storePut(s, key, value);
    storageChanged(vm, o, &key, existed ? &old : nullptr, &value);
}
bool storageHookGet(Vm& vm, JSObject* o, PropKey k, Value& out) {
    if (ownsKey(o, k)) return false;
    for (auto& e : storeOf(o))
        if (e.first == k.str()->s) {
            out = vm.strv(e.second);
            return true;
        }
    return false;
}
void storePut(Store& s, const std::u16string& key, const std::u16string& val) {
    for (auto& e : s)
        if (e.first == key) {
            e.second = val;
            return;
        }
    s.push_back({key, val});
}
bool storageHookSet(Vm& vm, JSObject* o, PropKey k, Value v) {
    if (ownsKey(o, k)) return false;
    storageSet(vm, o, k.str()->s, vm.toStr16(v));
    return true;
}
bool storeErase(Store& s, const std::u16string& key) {
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i].first == key) {
            s.erase(s.begin() + i);
            return true;
        }
    return false;
}
bool storageRemove(Vm& vm, JSObject* o, const std::u16string& key) {  // (removeItem: nothing when it is not there)
    Store& s = storeOf(o);
    for (auto& e : s)
        if (e.first == key) {
            std::u16string old = e.second;
            storeErase(s, key);
            storageChanged(vm, o, &key, &old, nullptr);
            return true;
        }
    return false;
}
bool storageHookDel(Vm& vm, JSObject* o, PropKey k) { return k.isString() && (storageRemove(vm, o, k.str()->s), true); }
void storageHookKeys(Vm& vm, JSObject* o, std::vector<PropKey>& out) {
    for (auto& e : storeOf(o)) out.push_back(PropKey::of(vm.atom(std::u16string_view(e.first))));
}
const HostHooks kStorageHooks{storageHookGet, storageHookSet, storageHookDel, storageHookKeys};
JSFN(storageOp) {  // data: 0 getItem, 1 setItem, 2 removeItem, 3 clear, 4 key, 5 length
    Vm& vm = ci.vm;
    JSObject* host = thisHost(ci, HK_Storage);
    Store& s = storeOf(host);
    switch (ci.callee->data.asInt()) {
        case 0: {
            std::u16string key = vm.toStr16(ci.arg(0));
            for (auto& e : s)
                if (e.first == key) return vm.strv(e.second);
            return Value::null();
        }
        case 1: {
            std::u16string key = vm.toStr16(ci.arg(0)), value = vm.toStr16(ci.arg(1));
            storageSet(vm, host, key, value);
            return Value::undef();
        }
        case 2: storageRemove(vm, host, vm.toStr16(ci.arg(0))); return Value::undef();
        case 3:
            if (!s.empty()) {  // (clear: nothing when it is empty)
                s.clear();
                storageChanged(vm, host, nullptr, nullptr, nullptr);
            }
            return Value::undef();
        case 4: {
            double i = vm.toInteger(ci.arg(0));
            return i >= 0 && i < (double)s.size() ? vm.strv(s[(size_t)i].first) : Value::null();
        }
        default: return Value::num((double)s.size());
    }
}

// ---------------------------------------------------------------------------- document
JSFN(docElementGet) {  // data: 0 documentElement, 1 head, 2 body
    Impl& im = I(ci.vm);
    Node* d = thisNode(ci);
    int w = ci.callee->data.asInt();
    if (d == im.doc.root.get()) return im.wrap(w == 0 ? im.doc.html : w == 1 ? im.doc.head : im.doc.body);
    // a document script made: from its tree (DOM 4.5, HTML 3.1.5)
    Node* root = nullptr;
    for (auto& k : d->kids)
        if (k->type == Node::T::Element) {
            root = k.get();
            break;
        }
    if (w == 0) return im.wrap(root);
    if (!root || !root->is("html")) return Value::null();
    for (auto& k : root->kids)
        if (k->type == Node::T::Element && (w == 1 ? k->is("head") : k->is("body") || k->is("frameset"))) return im.wrap(k.get());
    return Value::null();
}
Node* titleElement(Node* d) {  // a document's first title element
    Node* found = nullptr;
    eachElement(d, [&](Node* e) {
        if (!e->is("title")) return true;
        found = e;
        return false;
    });
    return found;
}
std::string documentTitle(Node* d) {  // its title element's text, stripped and collapsed (HTML 3.1.4)
    std::string text, out;
    if (Node* t = titleElement(d)) text = text_content(t);
    for (char c : text) {
        if (!isws(c)) out += c;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}
JSFN(docTitleGet) {
    Impl& im = I(ci.vm);
    Node* d = thisNode(ci);
    if (d == im.doc.root.get()) return val8(ci.vm, im.doc.title);
    return val8(ci.vm, documentTitle(d));  // (another document's)
}
JSFN(docTitleSet) {
    Impl& im = I(ci.vm);
    Node* d = thisNode(ci);
    if (d != im.doc.root.get()) {  // another document's: its title element's text, a new one in its head when it has none
        Node* t = titleElement(d);
        if (!t) {
            Node* head = nullptr;
            for (auto& k : d->kids)
                if (k->is("html"))
                    for (auto& h : k->kids)
                        if (!head && h->is("head")) head = h.get();
            if (!head) return Value::undef();
            t = im.newElement("title");
            im.insert(head, t, nullptr);
        }
        im.setText(t, str8(ci.vm, ci.arg(0)));
        return Value::undef();
    }
    im.doc.title = str8(ci.vm, ci.arg(0));
    im.client.titleChanged();
    return Value::undef();
}
// __newDocument(kind, a): a document of its own (DOM 4.5): 0 DOMParser's, `a` the HTML to parse with scripting
// disabled; 1 createHTMLDocument's, with a title element when `a` is not undefined; 2 an empty one (createDocument)
JSFN(newDocument) {
    Impl& im = I(ci.vm);
    int kind = ci.vm.toInt32(ci.arg(0));
    std::unique_ptr<Node> root;
    bool quirks = false;
    if (kind == 2) {
        root = std::make_unique<Node>();
        root->type = Node::T::Document;
    } else {
        auto d = parse_html(kind == 0 ? str8(ci.vm, ci.arg(1)) : std::string("<!DOCTYPE html><html><head></head><body></body></html>"), im.url, false);
        quirks = d->quirks;
        root = std::move(d->root);
    }
    Node* raw = root.get();
    im.orphans[raw] = std::move(root);
    if (quirks) im.quirkyDocuments.insert(raw);
    if (kind == 1 && !ci.arg(1).isUndef()) {
        Node* head = nullptr;
        for (auto& k : raw->kids)
            if (k->is("html"))
                for (auto& h : k->kids)
                    if (h->is("head")) head = h.get();
        if (head) {
            Node* t = im.newElement("title");
            im.insert(head, t, nullptr);
            im.setText(t, str8(ci.vm, ci.arg(1)));
        }
    }
    return im.wrap(raw);
}
JSFN(adoptInto) {  // __adoptNode(document, node): the node, out of its parent, now that document's (DOM 4.5 adopt)
    Impl& im = I(ci.vm);
    Node* d = toNode(ci.arg(0));
    Node* n = toNode(ci.arg(1));
    if (!d || !n) return Value::undef();
    if (n->parent) im.remove(n);
    if (d == im.doc.root.get()) im.madeBy.erase(n);
    else im.noteMadeBy(d, n);
    return Value::undef();
}
JSFN(docDefaultView) {  // (none once its browsing context is gone: a discarded frame's, HTML 7.2.2)
    Impl& im = I(ci.vm);
    return thisNode(ci) == im.doc.root.get() && im.client.windowAlive(im.client.windowId()) ? V(ci.vm.global) : Value::null();
}
JSFN(docCompatMode) {
    Impl& im = I(ci.vm);
    Node* d = thisNode(ci);
    bool quirks = d == im.doc.root.get() ? im.doc.quirks : im.quirkyDocuments.count(d) > 0;
    return ci.vm.strv(quirks ? "BackCompat" : "CSS1Compat");
}
JSFN(docContentType) {  // (DOM 4.5; XML documents' answered by the prelude)
    Impl& im = I(ci.vm);
    return val8(ci.vm, thisNode(ci) == im.doc.root.get() ? im.doc.contentType : "text/html");
}
JSFN(docUrlGet) { return val8(ci.vm, I(ci.vm).url); }
JSFN(docCharacterSet) {  // (DOM 4.5; charset and inputEncoding are the same, legacy names)
    Impl& im = I(ci.vm);
    return val8(ci.vm, thisNode(ci) == im.doc.root.get() ? im.doc.characterSet : std::string("UTF-8"));
}
// (a document of its own, DOMParser's and the like, has no window: hidden, without focus)
bool docShown(CallInfo& ci) { Impl& im = I(ci.vm); return thisNode(ci) == im.doc.root.get() && !im.unloadHidden && im.client.documentVisible(); }
JSFN(docVisibilityState) { return ci.vm.strv(docShown(ci) ? "visible" : "hidden"); }
JSFN(docHidden) { return Value::boolean(!docShown(ci)); }
JSFN(docHasFocus) { Impl& im = I(ci.vm); return Value::boolean(thisNode(ci) == im.doc.root.get() && im.client.documentHasFocus()); }
JSFN(docReferrer) {  // (a document of its own, DOMParser's and the like, has none)
    Impl& im = I(ci.vm);
    return val8(ci.vm, thisNode(ci) == im.doc.root.get() ? im.doc.referrer : std::string());
}
JSFN(docReadyState) { return val8(ci.vm, I(ci.vm).readyState); }
JSFN(docCurrentScript) { return I(ci.vm).currentScript; }
JSFN(docActiveElement) {
    Impl& im = I(ci.vm);
    Node* f = im.client.focusedNode();
    return im.wrap(f ? f : im.doc.body);
}
JSFN(docDomain) { return val8(ci.vm, Url::parse(I(ci.vm).url).host); }
JSFN(createElement) {  // data 1: createElementNS(namespace, qualifiedName), whose namespace picks the element's
    Impl& im = I(ci.vm);
    bool ns = ci.callee->data.asInt() == 1;
    std::string name = str8(ci.vm, ci.arg(ns ? 1 : 0)), uri, prefix;
    uint8_t space = 0;
    if (ns) {  // (validated; another namespace is ns 3, which keeps the name's case, as an HTML one made so does)
        uri = ci.arg(0).isNullish() ? std::string() : str8(ci.vm, ci.arg(0));
        std::string local;
        validateAndExtract(im, uri, name, true, prefix, local);
        space = uri == kHtmlNs ? 0 : uri == kSvgNs ? 1 : uri == kMathNs ? 2 : 3;
        name = local;
    } else if (!validElementLocalName(name))
        throwDom(im, "InvalidCharacterError", ("Failed to execute 'createElement' on 'Document': The tag name provided ('" + name + "') is not a valid name.").c_str());
    Node* e = im.newElement(name);
    e->ns = space;
    if (ns && (space == 0 || space == 3)) e->name = name;
    if (space == 3 || !prefix.empty()) {
        e->nsInfo = std::make_unique<NamespaceInfo>();
        if (space == 3) e->nsInfo->uri = uri;
        e->nsInfo->prefix = prefix;
    }
    if (space && e->content) e->content.reset();  // only an HTML template has contents
    im.noteMadeBy(thisNode(ci), e);
    return im.wrap(e);
}
JSFN(createTextNode) {
    Impl& im = I(ci.vm);
    Node* n = im.newText(str8(ci.vm, ci.arg(0)), ci.callee->data.asInt() == 1 ? Node::T::Comment : Node::T::Text);
    im.noteMadeBy(thisNode(ci), n);
    return im.wrap(n);
}
JSFN(docDoctype) {  // document.doctype: the document's DocumentType child
    for (auto& k : thisNode(ci)->kids)
        if (k->type == Node::T::Doctype) return I(ci.vm).wrap(k.get());
    return Value::null();
}
JSFN(doctypeField) {  // name, publicId, systemId (DOM 4.6)
    Node* n = thisNode(ci);
    auto ids = doctype_ids(n);
    int which = ci.callee->data.asInt();
    return val8(ci.vm, which == 0 ? n->name : which == 1 ? ids.first : ids.second);
}
JSFN(createDoctype) {  // __createDoctype(name, publicId, systemId): a DocumentType of this document, its name checked already
    Impl& im = I(ci.vm);
    Node* n = im.newText(doctype_text(str8(ci.vm, ci.arg(1)), str8(ci.vm, ci.arg(2))), Node::T::Doctype);
    n->name = str8(ci.vm, ci.arg(0));
    return im.wrap(n);
}
JSFN(createDocumentFragment) {
    Impl& im = I(ci.vm);
    Node* f = im.newElement("#document-fragment");
    im.noteMadeBy(thisNode(ci), f);
    return im.wrap(f);
}
// new Text(data), new Comment(data), new DocumentFragment() (DOM 4.11, 4.14, 4.7): nodes of this window's document
JSFN(nodeCtor) {  // data: 0 Text, 1 Comment, 2 DocumentFragment
    static const char* const names[] = {"Text", "Comment", "DocumentFragment"};
    int kind = ci.callee->data.asInt();
    if (!ci.isConstruct())
        ci.vm.throwError(Err::TypeError, "Failed to construct '%s': Please use the 'new' operator, this DOM object constructor cannot be called as a function.", names[kind]);
    Impl& im = I(ci.vm);
    if (kind == 2) return im.wrap(im.newElement("#document-fragment"));
    return im.wrap(im.newText(ci.argc > 0 && !ci.arg(0).isUndef() ? str8(ci.vm, ci.arg(0)) : std::string(), kind == 1 ? Node::T::Comment : Node::T::Text));
}
// ---------------------------------------------------------------------------- live collections
// HTMLCollection and NodeList objects that show the tree as it is when they are read (DOM 4.2.10, HTML 2.6.2): each
// keeps what it found with the document's version then, and looks again once the tree has changed. slotA holds
// [root, kind, argument, version], slotB the nodes found, as wrappers.

std::vector<Node*> windowNamed(Impl& im, const std::string& name);
std::vector<Node*> documentNamed(Impl& im, const std::string& name);
bool isListedControl(const Node* e) {  // HTML 4.10.2: the listed elements, which a form's elements collection holds
    if (e->ns != 0) return false;
    if (form_associated_custom(e)) return true;
    if (e->name == "input") return !(e->attr("type") && lower(*e->attr("type")) == "image");
    return e->name == "button" || e->name == "fieldset" || e->name == "object" || e->name == "output" || e->name == "select" ||
           e->name == "textarea";
}
std::vector<Node*> collect(Impl& im, Node* root, int kind, const std::string& arg) {
    std::vector<Node*> out;
    auto kids = [&](auto&& keep) {
        for (auto& k : root->kids)
            if (keep(k.get())) out.push_back(k.get());
    };
    auto tree = [&](Node* from, auto&& keep) {
        eachElement(from, [&](Node* e) {
            if (keep(e)) out.push_back(e);
            return true;
        });
    };
    Node* docRoot = root;
    while (docRoot->parent) docRoot = docRoot->parent;
    switch (kind) {
        case CK_ChildNodes: kids([](Node*) { return true; }); break;
        case CK_Children: kids([](Node* k) { return k->type == Node::T::Element; }); break;
        case CK_Tag: {  // by qualified name (DOM 4.4): in an HTML document, an HTML element's in lower case
            bool htmlDocument = !im.xmlDocuments.count(im.nodeDocument(root));
            std::string low = lower(arg);
            tree(root, [&](Node* e) {
                if (arg == "*") return true;
                std::string name = elementQualifiedName(e);
                return htmlDocument && e->ns == 0 ? name == low : name == arg;
            });
            break;
        }
        case CK_TagNS: {  // by namespace and local name, each "*" for any (DOM 4.4)
            size_t cut = arg.rfind('\0');
            std::string space = arg.substr(0, cut), local = arg.substr(cut + 1);
            tree(root, [&](Node* e) {
                if (space != "*" && elementNamespace(e) != (space.empty() ? std::string() : space.substr(1))) return false;
                return local == "*" || std::string(foreign_element_name(e->ns, e->name)) == local;
            });
            break;
        }
        case CK_Class: {
            std::vector<std::string> want;
            for (size_t i = 0; i < arg.size();) {
                while (i < arg.size() && isws(arg[i])) ++i;
                size_t st = i;
                while (i < arg.size() && !isws(arg[i])) ++i;
                if (i > st) want.push_back(arg.substr(st, i - st));
            }
            if (want.empty()) break;
            bool quirks = im.doc.quirks;
            tree(root, [&](Node* e) {
                for (auto& w : want) {
                    bool has = false;
                    for (auto& c : e->classes) has = has || (quirks ? lower(c) == lower(w) : c == w);
                    if (!has) return false;
                }
                return true;
            });
            break;
        }
        case CK_Name: tree(root, [&](Node* e) { return e->ns == 0 && e->attr("name") && *e->attr("name") == arg; }); break;
        case CK_Forms: tree(root, [](Node* e) { return e->is("form"); }); break;
        case CK_Images: tree(root, [](Node* e) { return e->is("img"); }); break;
        case CK_Links: tree(root, [](Node* e) { return (e->is("a") || e->is("area")) && e->attr("href"); }); break;
        case CK_Scripts: tree(root, [](Node* e) { return e->is("script"); }); break;
        case CK_Embeds: tree(root, [](Node* e) { return e->is("embed"); }); break;
        case CK_Anchors: tree(root, [](Node* e) { return e->is("a") && e->attr("name"); }); break;
        case CK_FormControls: tree(docRoot, [&](Node* e) { return isListedControl(e) && formOf(e) == root; }); break;
        case CK_FieldsetControls: tree(root, [](Node* e) { return isListedControl(e); }); break;
        case CK_Options:  // a select's options (HTML 4.10.7): its option children, and those of its optgroup children
            for (auto& k : root->kids) {
                if (k->is("option")) out.push_back(k.get());
                else if (k->is("optgroup"))
                    for (auto& o : k->kids)
                        if (o->is("option")) out.push_back(o.get());
            }
            break;
        case CK_SelectedOptions: {
            std::vector<Node*> all = collect(im, root, CK_Options, arg);
            for (Node* o : all)
                if (option_selected(o)) out.push_back(o);
            break;
        }
        case CK_DatalistOptions: tree(root, [](Node* e) { return e->is("option"); }); break;
        case CK_Areas: tree(root, [](Node* e) { return e->is("area"); }); break;
        case CK_TBodies: kids([](Node* k) { return k->is("tbody"); }); break;
        case CK_Cells: kids([](Node* k) { return k->is("td") || k->is("th"); }); break;
        case CK_Rows: {  // a table's rows (HTML 4.9.1): its thead's, then its own and its tbodies', then its tfoot's
            auto rowsOf = [&](Node* section) {
                for (auto& r : section->kids)
                    if (r->is("tr")) out.push_back(r.get());
            };
            for (auto& k : root->kids)
                if (k->is("thead")) rowsOf(k.get());
            for (auto& k : root->kids) {
                if (k->is("tr")) out.push_back(k.get());
                else if (k->is("tbody")) rowsOf(k.get());
            }
            for (auto& k : root->kids)
                if (k->is("tfoot")) rowsOf(k.get());
            break;
        }
        case CK_WindowNamed: out = windowNamed(im, arg); break;
        case CK_DocumentNamed: out = documentNamed(im, arg); break;
        case CK_Labels:  // a labelable element's labels (HTML 4.10.4): those whose control it is
            tree(docRoot, [&](Node* e) {
                if (!e->is("label")) return false;
                if (const std::string* f = e->attr("for")) return !f->empty() && *f == root->id;
                Node* inner = nullptr;
                eachElement(e, [&](Node* d) {
                    if (d->is("input") || d->is("select") || d->is("textarea") || d->is("button") || d->is("meter") ||
                        d->is("output") || d->is("progress"))
                        inner = d;
                    return !inner;
                });
                return inner == root;
            });
            break;
    }
    return out;
}
JSArray* collState(Value v) { return (JSArray*)((JSHost*)v.asObject())->slotA.asObject(); }
// The nodes a live collection shows now, as wrappers
JSArray* collFresh(Vm& vm, JSHost* h) {
    Impl& im = I(vm);
    JSArray* st = (JSArray*)h->slotA.asObject();
    if (st->elems[3].isNumber() && st->elems[3].number() == (double)im.domVersion) return (JSArray*)h->slotB.asObject();
    Node* root = toNode(st->elems[0]);
    JSArray* list = (JSArray*)h->slotB.asObject();
    list->elems.clear();
    if (root)
        for (Node* n : collect(im, root, st->elems[1].asInt(), str8(vm, st->elems[2]))) list->elems.push_back(im.wrap(n));
    st->elems[3] = Value::dbl((double)im.domVersion);
    return list;
}
bool collIndex(PropKey k, size_t& i) {
    if (!k.isIndex()) return false;
    i = k.asIndex();
    return true;
}
// The element a name stands for in a collection (DOM 4.2.10.2): the first with that id, or an HTML element with
// that name attribute
Value collNamed(Vm& vm, JSArray* list, const std::string& name) {
    if (name.empty()) return Value::undef();
    for (Value v : list->elems) {
        Node* n = toNode(v);
        if (!n || n->type != Node::T::Element) continue;
        const std::string* a = n->ns == 0 ? n->attr("name") : nullptr;
        if (n->id == name || (a && *a == name)) return v;
    }
    return Value::undef();
}
bool onProtoChain(Vm& vm, JSObject* o, PropKey k) {  // the named properties of a collection give way to its members
    for (JSObject* p = o->proto; p; p = p->proto)
        if (vm.hasOwn(p, k)) return true;
    return false;
}
Value formControlNamed(Vm& vm, JSArray* list, const std::string& name);  // (below)
bool collGet(Vm& vm, JSObject* o, PropKey k, Value& out) {
    JSHost* h = (JSHost*)o;
    JSArray* list = collFresh(vm, h);
    size_t i;
    if (collIndex(k, i)) {
        if (i >= list->elems.size()) return false;
        out = list->elems[i];
        return true;
    }
    if (!h->flagA || !k.isString() || onProtoChain(vm, o, k)) return false;  // HTMLCollections have named properties
    std::string name = utf16to8(k.str()->s);
    Value v = h->proto == I(vm).formControlsProto ? formControlNamed(vm, list, name) : collNamed(vm, list, name);
    if (v.isUndef()) return false;
    out = v;
    return true;
}
bool collHas(Vm& vm, JSObject* o, PropKey k) {
    Value v;
    return collGet(vm, o, k, v);
}
bool collSet(Vm& vm, JSObject* o, PropKey k, Value) {  // indexed members cannot be set; anything else is an own property
    size_t i;
    return collIndex(k, i);
}
void collKeys(Vm& vm, JSObject* o, std::vector<PropKey>& out) {
    JSArray* list = collFresh(vm, (JSHost*)o);
    for (size_t i = 0; i < list->elems.size(); ++i) out.push_back(PropKey::index((uint32_t)i));
}
const HostHooks kCollHooks{collGet, collSet, nullptr, collKeys, PF_E, collHas};
Value makeCollection(Impl& im, Node* root, int kind, const std::string& arg, bool html) {
    Vm& vm = im.vm;
    JSHost* h = vm.alloc<JSHost>();
    h->hostKind = HK_Collection;
    h->hooks = &kCollHooks;
    h->flagA = html;
    h->proto = kind == CK_FormControls ? im.formControlsProto : kind == CK_Options ? im.optionsProto : html ? im.collectionProto : im.nodeListProto;
    JSArray* st = vm.newArray();
    st->elems = {im.wrap(root), Value::i32(kind), val8(vm, arg), Value::dbl(-1)};
    h->slotA = V(st);
    h->slotB = V(vm.newArray());
    return V(h);
}
// One collection per node and kind, the same object every time ([SameObject]), kept on the node's wrapper
Value sameCollection(Impl& im, Node* n, int kind, bool html) {
    Value& kept = keptOnWrapper(im, n, (size_t)kind);
    if (kept.isUndef()) kept = makeCollection(im, n, kind, "", html);
    return kept;
}
JSHost* thisCollection(CallInfo& ci) {
    if (ci.thisv.isObject() && ci.thisv.asObject()->cls == Cls::Host && ((JSHost*)ci.thisv.asObject())->hostKind == HK_Collection)
        return (JSHost*)ci.thisv.asObject();
    return nullptr;
}
JSFN(collLength) {
    JSHost* h = thisCollection(ci);
    if (!h) illegal(ci, "a collection");
    return Value::i32((int32_t)collFresh(ci.vm, h)->elems.size());
}
// RadioNodeList.value (HTML 2.6.2.3): the value of its checked radio button; setting it checks the one with that value
JSFN(radioListValue) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    if (!ci.thisv.isObject() || ci.thisv.asObject()->cls != Cls::Array) return V(vm.a.empty);
    bool set = ci.argc > 0;  // the setter
    std::string want = set ? str8(vm, ci.arg(0)) : std::string();
    for (Value v : ((JSArray*)ci.thisv.asObject())->elems) {
        Node* n = toNode(v);
        if (!n || !n->is("input") || input_type(n) != "radio") continue;
        const std::string* value = n->attr("value");
        std::string mine = value ? *value : "on";
        if (set) {
            if (mine == want) {
                uncheck_radio_group(n);
                set_control_checked(n, true);
                im.client.controlChanged(n);
                im.changed(n);
                break;
            }
        } else if (control_checked(n))
            return val8(vm, mine);
    }
    return set ? Value::undef() : V(vm.a.empty);
}
// HTMLFormControlsCollection.namedItem (HTML 2.6.2.2): one element, or a RadioNodeList of all that have the name
Value formControlNamed(Vm& vm, JSArray* list, const std::string& name) {
    Impl& im = I(vm);
    if (name.empty()) return Value::null();
    JSArray* found = vm.newArray();
    for (Value v : list->elems) {
        Node* n = toNode(v);
        const std::string* a = n ? n->attr("name") : nullptr;
        if (n && (n->id == name || (a && *a == name))) found->elems.push_back(v);
    }
    if (found->elems.empty()) return Value::null();
    if (found->elems.size() == 1) return found->elems[0];
    found->proto = im.radioListProto;
    return V(found);
}
JSFN(collItem) {  // item(index) and namedItem(name); data 1: namedItem
    Vm& vm = ci.vm;
    JSHost* h = thisCollection(ci);
    if (!h) {  // a static NodeList: an array
        if (!ci.thisv.isObject() || ci.thisv.asObject()->cls != Cls::Array) illegal(ci, "a collection");
        JSArray* a = (JSArray*)ci.thisv.asObject();
        double i = vm.toInteger(ci.arg(0));
        return i >= 0 && i < (double)a->elems.size() ? a->elems[(size_t)i] : Value::null();
    }
    JSArray* list = collFresh(vm, h);
    if (ci.callee->data.asInt() == 1) {
        std::string name = str8(vm, ci.arg(0));
        if (h->proto == I(vm).formControlsProto) return formControlNamed(vm, list, name);
        Value v = collNamed(vm, list, name);
        return v.isUndef() ? Value::null() : v;
    }
    double at = vm.toInteger(ci.arg(0));
    return at >= 0 && at < (double)list->elems.size() ? list->elems[(size_t)at] : Value::null();
}
Value Impl_sameCollection(Vm& vm, Node* n, int kind, bool html) { return sameCollection(I(vm), n, kind, html); }
JSFN(sameCollectionFn) {  // data: a CollKind rooted at this node, the same object every time; data2 1 for an HTMLCollection
    return sameCollection(I(ci.vm), thisNode(ci), ci.callee->data.asInt(), ci.callee->data2.asInt() == 1);
}
JSFN(docCollection) {  // data: a CollKind of the document's (forms, images, links, scripts, embeds, anchors)
    return sameCollection(I(ci.vm), thisNode(ci), ci.callee->data.asInt(), true);
}

// ---- named access (HTML 7.2.2.3, 3.1.6): names of the window's and the document's
// The elements a name stands for on the document (HTML 3.1.6): embed, form, iframe, img and object elements by name,
// object elements and img elements that also have a name by id
std::vector<Node*> documentNamed(Impl& im, const std::string& name) {
    std::vector<Node*> out;
    if (name.empty()) return out;
    eachElement(im.doc.root.get(), [&](Node* e) {
        if (e->ns != 0) return true;
        const std::string* nm = e->attr("name");
        bool byName = nm && *nm == name && (e->is("embed") || e->is("form") || e->is("iframe") || e->is("img") || e->is("object"));
        bool byId = e->id == name && (e->is("object") || (e->is("img") && nm && !nm->empty()));
        if (byName || byId) out.push_back(e);
        return true;
    });
    return out;
}
// The elements a name stands for on the window (HTML 7.2.2.3): embed, form, img and object elements by name, and any
// element by id
std::vector<Node*> windowNamed(Impl& im, const std::string& name) {
    std::vector<Node*> out;
    if (name.empty()) return out;
    eachElement(im.doc.root.get(), [&](Node* e) {
        const std::string* nm = e->ns == 0 ? e->attr("name") : nullptr;
        bool byName = nm && *nm == name && (e->is("embed") || e->is("form") || e->is("img") || e->is("object") || e->is("frameset"));
        if (byName || e->id == name) out.push_back(e);
        return true;
    });
    return out;
}
void freshNames(Impl& im) {
    if (im.namesVersion == im.domVersion) return;
    im.namesVersion = im.domVersion;
    auto& windowNames = im.windowNames;
    auto& documentNames = im.documentNames;
    windowNames.clear();
    documentNames.clear();
    eachElement(im.doc.root.get(), [&](Node* e) {
        const std::string* nm = e->ns == 0 ? e->attr("name") : nullptr;
        bool named = nm && !nm->empty();
        if (!e->id.empty()) windowNames[e->id].push_back(e);
        if (named && (e->is("embed") || e->is("form") || e->is("img") || e->is("object") || e->is("frameset")) && *nm != e->id)
            windowNames[*nm].push_back(e);
        if (named && (e->is("embed") || e->is("form") || e->is("iframe") || e->is("img") || e->is("object"))) documentNames[*nm].push_back(e);
        if (!e->id.empty() && (e->is("object") || (e->is("img") && named)) && !(named && *nm == e->id)) documentNames[e->id].push_back(e);
        return true;
    });
}
// What a name stands for in an index: nothing, the one element, or a collection of all of them
bool namedFrom(Impl& im, std::unordered_map<std::string, std::vector<Node*>>& index, int kind, PropKey k, Value& out) {
    if (!k.isString()) return false;
    freshNames(im);
    std::string name = utf16to8(k.str()->s);
    auto it = index.find(name);
    if (it == index.end() || it->second.empty()) return false;
    out = it->second.size() == 1 ? im.wrap(it->second[0]) : makeCollection(im, im.doc.root.get(), kind, name, true);
    return true;
}
bool windowNamesGet(Vm& vm, JSObject* o, PropKey k, Value& out) {
    Impl& im = I(vm);
    if (k.isSymbol() || (k.isString() && onProtoChain(vm, o, k))) return false;
    // the windows of the document's iframes come first, by index and by name (HTML 7.2.3.3, 7.2.2.3)
    if (im.framesHook.isObject()) {
        Value fn = vm.get(im.framesHook, "child");
        Value key = k.isIndex() ? Value::num((double)k.asIndex()) : V(k.str());
        if (vm.isCallable(fn)) {
            Value w = vm.call(fn, Value::undef(), &key, 1);
            if (!w.isUndef()) {
                out = w;
                return true;
            }
        }
    }
    if (!k.isString()) return false;
    return namedFrom(im, im.windowNames, CK_WindowNamed, k, out);
}
bool windowNamesHas(Vm& vm, JSObject* o, PropKey k) {
    Value v;
    return windowNamesGet(vm, o, k, v);
}
const HostHooks kWindowNamesHooks{windowNamesGet, nullptr, nullptr, nullptr, PF_C | PF_W, windowNamesHas};
// The document's named properties ([LegacyOverrideBuiltIns], HTML 3.1.6). This engine lets the document's own
// members win over them, so that a form named "cookie" leaves document.cookie as it is (no "DOM clobbering")
bool documentGet(Vm& vm, JSObject* o, PropKey k, Value& out) {
    if (!k.isString() || onProtoChain(vm, o, k)) return false;
    return namedFrom(I(vm), I(vm).documentNames, CK_DocumentNamed, k, out);
}
bool documentHas(Vm& vm, JSObject* o, PropKey k) {
    Value v;
    return documentGet(vm, o, k, v);
}
const HostHooks kDocumentHooks{documentGet, nullptr, nullptr, nullptr, PF_C | PF_W, documentHas};
// A form's indexed and named properties (HTML 4.10.3): its controls, by position and by name or id; they come before
// its other members ([LegacyOverrideBuiltIns])
bool formGet(Vm& vm, JSObject* o, PropKey k, Value& out) {
    Impl& im = I(vm);
    Node* form = (Node*)((JSHost*)o)->ptr;
    if (k.isSymbol()) return false;
    JSArray* list = collFresh(vm, (JSHost*)sameCollection(im, form, CK_FormControls, true).asObject());
    if (k.isIndex()) {
        if (k.asIndex() >= list->elems.size()) return false;
        out = list->elems[k.asIndex()];
        return true;
    }
    Value v = formControlNamed(vm, list, utf16to8(k.str()->s));
    if (v.isNull()) return false;
    out = v;
    return true;
}
bool formHas(Vm& vm, JSObject* o, PropKey k) {
    Value v;
    return formGet(vm, o, k, v);
}
bool formSet(Vm&, JSObject*, PropKey k, Value) { return k.isIndex(); }  // its indexed controls cannot be set
const HostHooks kFormHooks{formGet, formSet, nullptr, nullptr, PF_C | PF_W, formHas};
const HostHooks* nodeHooks(const Node* n) {
    if (n->type == Node::T::Document) return &kDocumentHooks;
    if (n->type == Node::T::Element && n->ns == 0 && n->name == "form") return &kFormHooks;
    return nullptr;
}
// document.write() and writeln() (HTML 8.4.3), into the window's document (a document no window shows takes none
// here), and open() and close() (8.4.2); open() with three arguments is window.open()
static Impl& writableDocument(CallInfo& ci, const char* what) {
    Impl& im = I(ci.vm);
    if (im.doc.contentType.find("xml") != std::string::npos)
        throwDom(im, "InvalidStateError", (std::string("Failed to execute '") + what + "' on 'Document': Only HTML documents support " + what + "().").c_str());
    return im;
}
static Value documentWriteWith(CallInfo& ci, const char* what, bool newline) {
    Impl& im = writableDocument(ci, what);
    if (toNode(ci.thisv) != im.docNode()) return Value::undef();
    std::string html;
    for (int i = 0; i < ci.argc; ++i) html += str8(ci.vm, ci.args[i]);
    if (newline) html += '\n';
    im.documentWrite(html);
    return Value::undef();
}
JSFN(docWrite) { return documentWriteWith(ci, "write", false); }
JSFN(docWriteln) { return documentWriteWith(ci, "writeln", true); }
JSFN(docOpen) {
    if (ci.argc >= 3) {
        Value open = ci.vm.get(V(ci.vm.global), "open");
        return ci.vm.call(open, V(ci.vm.global), ci.args, 3);
    }
    Impl& im = writableDocument(ci, "open");
    if (toNode(ci.thisv) == im.docNode()) im.documentOpen();
    return ci.thisv;
}
JSFN(docClose) {
    Impl& im = writableDocument(ci, "close");
    if (toNode(ci.thisv) == im.docNode()) im.documentClose();
    return Value::undef();
}
JSFN(trueFn) { return Value::boolean(true); }
JSFN(emptyStringFn) { return V(ci.vm.a.empty); }
JSFN(illegalCtor) { ci.vm.throwError(Err::TypeError, "Illegal constructor"); }
// An interface object (WebIDL 3.7) whose prototype's class string is the interface's name (3.7.6, @@toStringTag), so
// that Object.prototype.toString says "[object Text]"; makeCtor alone leaves it out, as the ECMAScript ones need
JSNative* domInterface(Vm& vm, const char* name, NativeFn fn, int length, JSObject* proto) {
    JSNative* c = makeCtor(vm, name, fn, length, proto);
    vm.defineOwn(proto, PropKey::of(vm.symToStringTag), vm.strv(name), PF_C);
    return c;
}
JSFN(observerCtor) {  // MutationObserver and friends exist so that feature checks pass; they never fire yet
    Vm& vm = ci.vm;
    JSObject* o = vm.newObject(vm.protoFromNewTarget(ci.newTarget, ci.callee->data2.asObject()));
    return V(o);
}
JSFN(emptyArrayFn) { return V(ci.vm.newArray()); }

// ---- MutationObserver
JSFN(mutationObserverCtor) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    if (!ci.isConstruct() || !vm.isCallable(ci.arg(0))) vm.throwError(Err::TypeError, "MutationObserver: a callback function and 'new' are required");
    JSHost* h = vm.alloc<JSHost>();
    h->hostKind = HK_Observer;
    h->proto = vm.protoFromNewTarget(ci.newTarget, im.observerProto);
    auto ob = std::make_unique<Observer>();
    ob->object = V(h);
    ob->callback = ci.arg(0);
    h->ptr = ob.get();
    im.observers.push_back(std::move(ob));
    return V(h);
}
JSFN(mutationObserve) {
    Vm& vm = ci.vm;
    Observer* ob = (Observer*)thisHost(ci, HK_Observer)->ptr;
    Node* n = argNode(ci, 0, "MutationObserver.observe");
    Value o = ci.arg(1);
    ObserveTarget t{n, false, false, false, false};
    if (o.isObject()) {
        t.childList = vm.toBool(vm.get(o, "childList"));
        Value filter = vm.get(o, "attributeFilter");
        t.attributes = vm.toBool(vm.get(o, "attributes")) || !filter.isUndef() || vm.toBool(vm.get(o, "attributeOldValue"));
        if (filter.isObject()) {
            t.filtered = true;
            uint32_t count = vm.lengthOf(filter);
            for (uint32_t i = 0; i < count; ++i) t.filter.push_back(str8(vm, vm.get(filter, PropKey::index(i))));
        }
        t.characterData = vm.toBool(vm.get(o, "characterData")) || vm.toBool(vm.get(o, "characterDataOldValue"));
        t.attributeOldValue = vm.toBool(vm.get(o, "attributeOldValue"));
        t.characterDataOldValue = vm.toBool(vm.get(o, "characterDataOldValue"));
        t.subtree = vm.toBool(vm.get(o, "subtree"));
    }
    for (auto& e : ob->targets)
        if (e.node == n) {
            e = t;
            return Value::undef();
        }
    ob->targets.push_back(t);
    return Value::undef();
}
JSFN(mutationDisconnect) {
    Observer* ob = (Observer*)thisHost(ci, HK_Observer)->ptr;
    ob->targets.clear();
    ob->records.clear();
    return Value::undef();
}
JSFN(mutationTakeRecords) {
    Observer* ob = (Observer*)thisHost(ci, HK_Observer)->ptr;
    JSArray* a = ci.vm.newArray();
    a->elems.swap(ob->records);
    return V(a);
}
// What a worker's host asks of the browser goes to the page's: its console, its timers and its network wake-ups
struct WorkerClient : ScriptHost::Client {
    ScriptHost::Impl* parent = nullptr;
    void domChanged() override {}
    void consoleMessage(int level, const std::wstring& text) override { parent->client.consoleMessage(level, text); }
    void navigate(const std::string&, bool, const std::string&) override {}
    void submitForm(Node*, Node*) override {}
    void wake(double ms) override { parent->client.wake(ms); }
    std::function<void()> threadWake() override { return parent->client.threadWake(); }
    void ensureLayout() override {}
    void viewport(float& w, float& h, float& sy) override { w = h = sy = 0; }
    void scrollTo(float) override {}
    void elementScrolled() override {}
    void controlChanged(Node*) override {}
    void focusNode(Node*) override {}
    Node* focusedNode() override { return nullptr; }
    void imageSourceChanged(Node*) override {}
    bool imageSize(Node*, int&, int&) override { return false; }
    void titleChanged() override {}
    void urlChanged(const std::string&, bool) override {}
    int historyLength() override { return 1; }
    void traverse(int) override {}
};
struct WorkerEnv {
    std::string name, url, code;
    bool module = false, startDue = false;
    bool closing = false;     // close() in the worker: what it posted before still arrives
    bool terminated = false;  // terminate() from the page: nothing more arrives
    std::unique_ptr<Document> doc;
    WorkerClient client;
    std::unique_ptr<ScriptHost> host;
    std::deque<std::string> inbox;
};
WorkerEnv* workerOf(CallInfo& ci) {
    auto& ws = I(ci.vm).workers;
    auto it = ws.find(ci.vm.toInt32(ci.arg(0)));
    return it == ws.end() || it->second->terminated ? nullptr : it->second.get();
}
JSFN(workersCreate) {  // (name) -> id
    Impl& im = I(ci.vm);
    int id = ++im.nextWorker;
    auto w = std::make_unique<WorkerEnv>();
    w->name = str8(ci.vm, ci.arg(0));
    w->client.parent = &im;
    im.workers[id] = std::move(w);
    return Value::i32(id);
}
JSFN(workersStart) {  // (id, url, code, module): it runs from the next pump on, apart from the page's script
    if (WorkerEnv* w = workerOf(ci)) {
        w->url = str8(ci.vm, ci.arg(1));
        w->code = str8(ci.vm, ci.arg(2));
        w->module = ci.vm.toBool(ci.arg(3));
        w->startDue = true;
        I(ci.vm).client.wake(0);
    }
    return Value::undef();
}
JSFN(workersPost) {  // (id, serialized message)
    if (WorkerEnv* w = workerOf(ci); w && !w->closing) {
        w->inbox.push_back(str8(ci.vm, ci.arg(1)));
        I(ci.vm).client.wake(0);
    }
    return Value::undef();
}
JSFN(workersTerminate) {  // (id): it stops at once, and nothing it posted is delivered any more
    Impl& im = I(ci.vm);
    int id = ci.vm.toInt32(ci.arg(0));
    if (WorkerEnv* w = workerOf(ci)) {
        w->terminated = true;
        w->inbox.clear();
        im.fromWorkers.erase(std::remove_if(im.fromWorkers.begin(), im.fromWorkers.end(), [&](const Impl::FromWorker& f) { return f.id == id; }), im.fromWorkers.end());
        im.client.wake(0);
    }
    return Value::undef();
}
JSFN(workersHooks) {
    I(ci.vm).workerHooks = ci.arg(0);
    return Value::undef();
}
// in a worker: postMessage to the page, close(), and the hook that gets the page's messages
JSFN(workerScopePost) {
    Impl& im = I(ci.vm);
    if (im.workerParent) im.postToPage(0, str8(ci.vm, ci.arg(0)));
    return Value::undef();
}
JSFN(workerScopeClose) {
    Impl& im = I(ci.vm);
    if (im.workerParent) {
        auto it = im.workerParent->workers.find(im.workerId);
        if (it != im.workerParent->workers.end()) it->second->closing = true;
        im.workerParent->client.wake(0);
    }
    return Value::undef();
}
JSFN(workerScopeHooks) {
    I(ci.vm).workerHook = ci.arg(0);
    return Value::undef();
}
// Runs the page's workers: starts those due, hands them what the page posted, serves their timers and loads, and
// fires what they posted at their Worker objects
void runWorkers(Impl& im) {
    for (auto it = im.workers.begin(); it != im.workers.end();) {
        WorkerEnv& w = *it->second;
        if (w.terminated || w.closing) {  // (what a closed worker posted before is already in fromWorkers)
            it = im.workers.erase(it);
            continue;
        }
        if (w.startDue) {
            w.startDue = false;
            w.doc = parse_html("<!doctype html>", w.url);
            w.host = std::make_unique<ScriptHost>(*w.doc, w.url, w.client, ScriptHost::WorkerLink{&im, it->first, w.name});
            ScriptSource src;
            src.code = w.code;
            src.url = w.url;
            src.kind = w.module ? ScriptSource::Module : ScriptSource::Classic;
            src.deferred = w.module;  // (modules run once the document is parsed, from the prelude's module loader)
            w.host->runScripts({src});
        }
        if (w.host) {
            // its message queue is enabled once its script has run (HTML 10.2.4 "run a worker"), a module graph too
            while (!w.inbox.empty() && !w.closing && !w.terminated && !w.host->scriptsPending()) {
                std::string data = std::move(w.inbox.front());
                w.inbox.pop_front();
                w.host->workerMessage(data);
            }
            w.host->pump();
        }
        ++it;
    }
    if (im.fromWorkers.empty() || !im.vm.isCallable(im.workerHooks)) return;
    std::vector<Impl::FromWorker> got;
    got.swap(im.fromWorkers);
    Entry entry(im);
    for (auto& f : got) {
        Value args[3] = {Value::i32(f.id), Value::i32(f.kind), im.vm.strv(utf8to16(f.data))};
        try {
            im.vm.call(im.workerHooks, Value::undef(), args, 3);
        } catch (JSThrow&) {
            im.reportError();
        }
    }
}
JSFN(fullscreenSet) {  // __fullscreen(element or null): what the page shows alone, and whether the window covers the screen
    Impl& im = I(ci.vm);
    Node* el = toNode(ci.arg(0));
    bool was = im.doc.fullscreen != nullptr;
    im.doc.fullscreen = el;
    im.changed();
    if (was != (el != nullptr)) im.client.fullscreenChanged(el != nullptr);
    return Value::undef();
}
JSFN(elementsAtFn) {  // __elementsAt(x, y): the elements at a viewport point, topmost first
    Impl& im = I(ci.vm);
    JSArray* a = ci.vm.newArray();
    for (Node* n : im.client.elementsAt((float)ci.vm.toNumber(ci.arg(0)), (float)ci.vm.toNumber(ci.arg(1)))) a->elems.push_back(im.wrap(n));
    return V(a);
}
JSFN(formEntriesFn) {  // __formEntries(form, submitter or null): the controls' entries, [name, value, empty file],
                      // and [null, element] where a form-associated custom element's submission value goes
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* form = toNode(ci.arg(0));
    JSArray* out = vm.newArray();
    if (!form || !form->is("form")) return V(out);
    for (const FormEntry& e : form_entries(form, toNode(ci.arg(1)))) {
        JSArray* one = vm.newArray();
        if (e.face) one->elems = {Value::null(), im.wrap(const_cast<Node*>(e.face))};
        else one->elems = {val8(vm, e.name), val8(vm, e.value), Value::boolean(e.emptyFile), e.control ? im.wrap(const_cast<Node*>(e.control)) : Value::null()};
        out->elems.push_back(V(one));
    }
    return V(out);
}
// __internals(element, what, value): what the engine is to see of a custom element's internals. what: 0 it is
// form-associated, 1 its validity flags (V_ bits), 2 its custom states (an array of strings)
JSFN(internalsFn) {
    Vm& vm = ci.vm;
    Node* n = toNode(ci.arg(0));
    if (!n || n->type != Node::T::Element) return Value::undef();
    if (!n->custom) n->custom = std::make_unique<CustomInternals>();
    switch (vm.toInt32(ci.arg(1))) {
        case 0:  // (its form owner and disabled state from here on are what its callbacks hear about)
            n->custom->formAssociated = vm.toBool(ci.arg(2));
            n->custom->form = form_owner(n);
            n->custom->disabled = actually_disabled(n);
            break;
        case 1: n->custom->validity = (uint16_t)vm.toInt32(ci.arg(2)); break;
        default: {
            n->custom->states.clear();
            uint32_t count = ci.arg(2).isObject() ? vm.lengthOf(ci.arg(2)) : 0;
            for (uint32_t i = 0; i < count; ++i) n->custom->states.push_back(str8(vm, vm.get(ci.arg(2), PropKey::index(i))));
        }
    }
    I(vm).changed(n);
    return Value::undef();
}
// The entries script gives (__entryListHook's, __multipart's list): [name, string], or [name, file name, type, bytes]
std::vector<FormEntry> scriptEntries(Vm& vm, Value list) {
    std::vector<FormEntry> out;
    uint32_t n = vm.lengthOf(list);
    for (uint32_t i = 0; i < n; ++i) {
        Value pair = vm.get(list, PropKey::index(i));
        FormEntry e;
        e.name = str8(vm, vm.get(pair, PropKey::index(0)));
        if (vm.lengthOf(pair) >= 4) {
            e.file = true;
            e.fileName = str8(vm, vm.get(pair, PropKey::index(1)));
            e.fileType = str8(vm, vm.get(pair, PropKey::index(2)));
            std::vector<uint8_t> bytes = bytesArg(vm.get(pair, PropKey::index(3)));
            e.value.assign(bytes.begin(), bytes.end());
        } else {
            e.value = str8(vm, vm.get(pair, PropKey::index(1)));
        }
        out.push_back(std::move(e));
    }
    return out;
}
JSFN(multipartFn) {  // __multipart(entries): [the multipart/form-data body as an ArrayBuffer, its boundary]
    Vm& vm = ci.vm;
    std::string boundary = form_boundary(), body = multipart_form_data(scriptEntries(vm, ci.arg(0)), boundary);
    JSArrayBuffer* b = vm.alloc<JSArrayBuffer>();
    b->proto = vm.arrayBufferProto;
    b->bytes.assign(body.begin(), body.end());
    JSArray* out = vm.newArray();
    out->elems = {Value::cell(b), val8(vm, boundary)};
    return V(out);
}
JSFN(featureAllowedFn) {  // __featureAllowed(name)
    return Value::boolean(I(ci.vm).client.featureAllowed(str8(ci.vm, ci.arg(0))));
}
JSFN(highlightHookSet) {  // __highlightHook(fn)
    I(ci.vm).highlightHook = ci.arg(0);
    return Value::undef();
}
JSFN(highlightsChangedFn) {  // __highlightsChanged(any)
    Impl& im = I(ci.vm);
    im.anyHighlights = ci.vm.toBool(ci.arg(0));
    im.client.highlightsChanged();
    return Value::undef();
}
JSFN(editHookSet) {  // __editHook(fn)
    I(ci.vm).editHook = ci.arg(0);
    return Value::undef();
}
JSFN(errorEventFn) {  // __errorEvent(message, filename, lineno, colno, error): an ErrorEvent as reporting an exception makes it
    Impl& im = I(ci.vm);
    return im.errorEvent(ci.vm.toStr16(ci.arg(0)), str8(ci.vm, ci.arg(1)), ci.vm.toUint32(ci.arg(2)), ci.vm.toUint32(ci.arg(3)), ci.arg(4));
}
JSFN(trustedEventFn) {  // __trustedEvent(type, bubbles, cancelable): an event as the browser makes it (isTrusted)
    return I(ci.vm).makeEvent(str8(ci.vm, ci.arg(0)), ci.vm.toBool(ci.arg(1)), ci.vm.toBool(ci.arg(2)));
}
JSFN(designModeSet) {  // __designMode(on): what the engine knows of designMode, for the caret
    Impl& im = I(ci.vm);
    im.doc.designMode = ci.vm.toBool(ci.arg(0));
    im.client.domChanged();
    return Value::undef();
}
JSFN(showPickerFn) {  // __showPicker(input): whether its picker may open (it then does once the script has returned)
    Node* n = toNode(ci.arg(0));
    return Value::boolean(n && I(ci.vm).client.openPicker(n));
}
JSFN(fileHookSet) {  // __fileHook(fn)
    I(ci.vm).fileHook = ci.arg(0);
    return Value::undef();
}
JSFN(fileBytesFn) {  // __fileBytes(handle): a chosen file's bytes as they are now, as an ArrayBuffer
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    auto it = im.fileHandles.find(vm.toInt32(ci.arg(0)));
    if (it == im.fileHandles.end()) vm.throwError(Err::TypeError, "Not a chosen file");
    std::string bytes;
    if (FILE* f = _wfopen(it->second.c_str(), L"rb")) {
        char buf[1 << 16];
        for (size_t got; (got = fread(buf, 1, sizeof buf, f)) > 0;) bytes.append(buf, got);
        fclose(f);
    } else {
        throwDom(im, "NotReadableError", "The file could not be read.");
    }
    JSArrayBuffer* b = vm.alloc<JSArrayBuffer>();
    b->proto = vm.arrayBufferProto;
    b->bytes.assign(bytes.begin(), bytes.end());
    return Value::cell(b);
}
JSFN(fileStateFn) {  // __fileState(input, names): its selected files' names, for its validity and its button; with
                     // the input alone, how many times a reset emptied them
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    Node* n = toNode(ci.arg(0));
    if (!n || !n->is("input")) return Value::undef();
    if (!n->control) n->control = std::make_unique<ControlState>();
    if (ci.argc < 2) return Value::i32((int32_t)n->control->fileResets);
    n->control->fileNames.clear();
    uint32_t count = vm.lengthOf(ci.arg(1));
    for (uint32_t i = 0; i < count; ++i) n->control->fileNames.push_back(widen(str8(vm, vm.get(ci.arg(1), PropKey::index(i)))));
    im.client.controlChanged(n);
    im.changed(n);
    return Value::undef();
}
JSFN(entryListHookSet) {
    I(ci.vm).entryListHook = ci.arg(0);
    return Value::undef();
}
JSFN(overlayHooksSet) {
    I(ci.vm).overlayHooks = ci.arg(0);
    return Value::undef();
}
// __topLayer(element[, flags]): reads an element's TL_ bits, or sets them, which adds it to the top of the top layer
// or takes it out (CSS Position 4, 5)
JSFN(topLayerFn) {
    Impl& im = I(ci.vm);
    Node* n = toNode(ci.arg(0));
    if (!n || n->type != Node::T::Element) ci.vm.throwError(Err::TypeError, "__topLayer: not an element");
    if (ci.argc < 2) return Value::i32(n->overlay);
    uint8_t flags = (uint8_t)ci.vm.toInt32(ci.arg(1));
    auto& L = im.doc.topLayer;
    bool was = n->overlay & TL_InTopLayer, now = flags & TL_InTopLayer;
    if (was && !now) {
        L.erase(std::remove(L.begin(), L.end(), n), L.end());
        n->backdrop.reset();
    } else if (now && !was)
        L.push_back(n);
    n->overlay = flags;
    im.changed();
    return Value::undef();
}
JSFN(validityHookSet) {
    I(ci.vm).validityHook = ci.arg(0);
    return Value::undef();
}
JSFN(detailsHookSet) {
    I(ci.vm).detailsHook = ci.arg(0);
    return Value::undef();
}
JSFN(fullscreenHookSet) {
    I(ci.vm).fullscreenHook = ci.arg(0);
    return Value::undef();
}
JSFN(fullscreenGone) {
    Impl& im = I(ci.vm);
    if (im.doc.fullscreen && !isConnected(im.doc.fullscreen) && ci.vm.isCallable(im.fullscreenHook)) {
        Value arg = ci.vm.strv("removed");
        ci.vm.call(im.fullscreenHook, Value::undef(), &arg, 1);
    }
    return Value::undef();
}
JSFN(checkSlots) {  // the microtask of "signal a slot change": slotchange at each slot whose assigned nodes changed
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    std::vector<Value> trees;
    trees.swap(im.slotTrees);
    im.slotTreeSet.clear();
    std::vector<Node*> changed;
    for (Value t : trees) {
        std::vector<Node*> stack{toNode(t)};
        while (!stack.empty()) {
            Node* n = stack.back();
            stack.pop_back();
            if (!n) continue;
            if (n->type == Node::T::Element && n->name == "slot") {
                std::vector<Node*> now;
                assigned_nodes(n, now);
                std::vector<Node*>& was = im.slotWas[n];
                if (now != was) {
                    was = std::move(now);
                    changed.push_back(n);
                }
            }
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) stack.push_back(it->get());
        }
    }
    for (Node* slot : changed) {
        try {
            im.fire(slot, im.makeEvent("slotchange", true, false));
        } catch (JSThrow&) {
            im.reportError();
        }
    }
    return Value::undef();
}
JSFN(deliverMutations) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    im.observersScheduled = false;
    for (size_t i = 0; i < im.observers.size(); ++i) {
        Observer* ob = im.observers[i].get();
        if (ob->records.empty()) continue;
        JSArray* a = vm.newArray();
        a->elems.swap(ob->records);
        Value args[2] = {V(a), ob->object};
        try {
            vm.call(ob->callback, ob->object, args, 2);
        } catch (JSThrow&) {
            im.reportError();
        }
    }
    return Value::undef();
}

// ---- cookies as script sees them (never HttpOnly ones)
// document.cookie (HTML 3.1.5): a document with an opaque origin has no cookies to read or write
void cookieAccess(CallInfo& ci, bool write) {
    Impl& im = I(ci.vm);
    if (im.sandbox & SB_Origin)
        throwDom(im, "SecurityError", write ? "Failed to set the 'cookie' property on 'Document': The document is sandboxed and lacks the 'allow-same-origin' flag."
                                            : "Failed to read the 'cookie' property from 'Document': The document is sandboxed and lacks the 'allow-same-origin' flag.");
}
JSFN(docCookieGet) {
    cookieAccess(ci, false);
    Url u = Url::parse(I(ci.vm).url);
    if (!u.valid || (u.scheme != "http" && u.scheme != "https")) return V(ci.vm.a.empty);
    return val8(ci.vm, CookieJar::get().header(u, false, false, true));
}
JSFN(docCookieSet) {
    cookieAccess(ci, true);
    Url u = Url::parse(I(ci.vm).url);
    if (u.valid && (u.scheme == "http" || u.scheme == "https")) CookieJar::get().store(u, str8(ci.vm, ci.arg(0)), true);
    return Value::undef();
}

// ---- network primitives behind fetch() and XMLHttpRequest (see script_prelude.h)
// The initiatorType a request's flags name (bits 3-5)
const char* netInitiator(CallInfo& ci) {
    static const char* const kinds[] = {"xmlhttprequest", "fetch", "beacon", "script", "other"};
    uint32_t k = ((uint32_t)ci.vm.toInt32(ci.arg(4)) >> 3) & 7;
    return k < 5 ? kinds[k] : "other";
}
// Minimizing a supported MIME type (MIME Sniffing 4.?): JavaScript ones are text/javascript, JSON ones
// application/json, XML ones (but SVG) application/xml, any other its essence
std::string minimized_mime(const std::string& type) {
    std::string essence = lower(std::string(trim(std::string_view(type).substr(0, type.find(';')))));
    static const char* const js[] = {"application/ecmascript", "application/javascript", "application/x-ecmascript", "application/x-javascript",
                                     "text/ecmascript", "text/javascript", "text/javascript1.0", "text/javascript1.1", "text/javascript1.2",
                                     "text/javascript1.3", "text/javascript1.4", "text/javascript1.5", "text/jscript", "text/livescript",
                                     "text/x-ecmascript", "text/x-javascript"};
    for (const char* j : js)
        if (essence == j) return "text/javascript";
    auto endsWith = [&](const char* s) { size_t n = strlen(s); return essence.size() > n && essence.compare(essence.size() - n, n, s) == 0; };
    if (essence == "application/json" || essence == "text/json" || endsWith("+json")) return "application/json";
    if (essence == "image/svg+xml") return essence;
    if (essence == "application/xml" || essence == "text/xml" || endsWith("+xml")) return "application/xml";
    return essence.find('/') == std::string::npos ? std::string() : essence;
}
struct NetRequest {
    std::string url, origin, error;
    FetchOpts opts{.purpose = FetchOpts::For::Other};  // fetch() and XMLHttpRequest ask for anything unless the script says otherwise
    bool binary = false;
};
// arguments: method (normalized: Fetch 2.2.1), url, [[name, value]...], body, flags (1 = include credentials, 2 = binary
// response, 4 = omit credentials, 8 to 32 the initiatorType of its Resource Timing entry (see netInitiator), 256 = a
// cross-origin request is preflighted whatever it is, 512 = a stream that reports its timing, 1024 = mode "no-cors",
// 2048 = mode "same-origin", 4096 = redirects are not followed)
void buildRequest(CallInfo& ci, NetRequest& rq) {
    Vm& vm = ci.vm;
    Impl& im = I(vm);
    rq.opts.method = str8(vm, ci.arg(0));
    auto token = [](const std::string& s) {
        return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
            return isalnum_(c) || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
        });
    };
    std::string method = upper(rq.opts.method);
    if (!token(rq.opts.method) || method == "CONNECT" || method == "TRACE" || method == "TRACK")
        rq.error = "invalid or forbidden request method";
    rq.url = resolve_url(im.doc.baseUrl, str8(vm, ci.arg(1)));
    Url page = Url::parse(im.url), target = Url::parse(rq.url);
    rq.origin = page.valid && page.special && !(im.sandbox & SB_Origin) ? page.origin() : "null";
    int flags = vm.toInt32(ci.arg(4));
    rq.opts.credentials = flags & 4 ? FetchOpts::Credentials::Omit : flags & 1 ? FetchOpts::Credentials::Include : FetchOpts::Credentials::SameOrigin;
    rq.binary = (flags & 2) != 0;
    rq.opts.forcePreflight = (flags & 256) != 0;
    rq.opts.mode = flags & 1024 ? FetchOpts::Mode::NoCors : flags & 2048 ? FetchOpts::Mode::SameOrigin : FetchOpts::Mode::Cors;
    rq.opts.followRedirects = !(flags & 4096);
    bool web = target.scheme == "http" || target.scheme == "https";
    if (!target.valid || !(web || target.scheme == "data" || (target.scheme == "file" && page.scheme == "file"))) rq.error = "this kind of address cannot be requested from a page";
    else if (page.scheme == "https" && target.scheme == "http") rq.error = "blocked: an insecure request from a secure page (mixed content)";
    rq.opts.corsOrigin = rq.origin;
    rq.opts.referrer = im.url;
    rq.opts.firstPartySite = im.firstParty();
    Value hs = ci.arg(2);
    if (hs.isObject()) {
        uint32_t n = vm.lengthOf(hs);
        for (uint32_t i = 0; i < n; ++i) {
            Value pair = vm.get(hs, PropKey::index(i));
            std::string name = str8(vm, vm.get(pair, PropKey::index(0))), value = str8(vm, vm.get(pair, PropKey::index(1)));
            if (!token(name) || value.find_first_of("\r\n\0", 0, 3) != std::string::npos) {
                rq.error = "invalid request header";
                continue;
            }
            std::string ln = lower(name);
            static const char* forbidden[] = {"cookie", "cookie2", "host", "origin", "referer", "user-agent", "content-length", "connection", "accept-encoding",
                                              "accept-charset", "date", "expect", "te", "trailer", "transfer-encoding", "upgrade", "via", "keep-alive", "dnt"};
            bool skip = ln.rfind("sec-", 0) == 0 || ln.rfind("proxy-", 0) == 0 || ln.empty();
            for (const char* f : forbidden) skip |= ln == f;
            if (skip) continue;
            if (ln == "content-type") rq.opts.contentType = value;
            else rq.opts.headers.push_back({name, value});
        }
    }
    Value body = ci.arg(3);
    if (body.isString()) {
        rq.opts.body = utf16to8(body.asString()->s);
    } else if (body.isObject()) {
        JSObject* o = body.asObject();
        if (o->cls == Cls::ArrayBuffer) {
            JSArrayBuffer* b = (JSArrayBuffer*)o;
            rq.opts.body.assign(b->data(), b->data() + b->size());
        } else if (o->cls == Cls::TypedArray || o->cls == Cls::DataView) {
            JSTypedArray* t = (JSTypedArray*)o;
            size_t n = (size_t)typedLength(t) * kTaSize[(int)t->type];
            const uint8_t* p = t->buffer->data() + t->offset;
            rq.opts.body.assign(p, p + n);
        }
    }
    if (rq.opts.method == "GET" || rq.opts.method == "HEAD") rq.opts.body.clear();
}
JSFN(rangeHookFn) {  // __rangeHook(fn, live): the function told of changes, and whether any live range is left
    Impl& im = I(ci.vm);
    if (ci.vm.isCallable(ci.arg(0))) im.rangeHook = ci.arg(0);
    im.liveRanges = ci.vm.toBool(ci.arg(1));
    return Value::undef();
}
// ---- CSS animations and transitions as script sees them (CSSAnimation, CSSTransition: CSS Animations 2, CSS
// Transitions 2)
std::string timingText(const Timing& t) {  // an easing function as CSS writes it
    auto n = [](float v) {
        char b[32];
        snprintf(b, sizeof b, "%g", v);
        return std::string(b);
    };
    if (t.k == Timing::Linear) return "linear";
    if (t.k == Timing::Steps) {
        static const char* pos[] = {"jump-start", "", "jump-none", "jump-both"};
        return "steps(" + std::to_string(t.steps) + (t.stepPos == 1 ? std::string() : std::string(", ") + pos[t.stepPos]) + ")";
    }
    struct Named {
        const char* name;
        float x1, y1, x2, y2;
    } named[] = {{"ease", 0.25f, 0.1f, 0.25f, 1}, {"ease-in", 0.42f, 0, 1, 1}, {"ease-out", 0, 0, 0.58f, 1}, {"ease-in-out", 0.42f, 0, 0.58f, 1}};
    for (auto& c : named)
        if (c.x1 == t.x1 && c.y1 == t.y1 && c.x2 == t.x2 && c.y2 == t.y2) return c.name;
    return "cubic-bezier(" + n(t.x1) + ", " + n(t.y1) + ", " + n(t.x2) + ", " + n(t.y2) + ")";
}
// __cssAnims(root, subtree): the CSS transitions and animations of root (and of its descendants, in tree order), each
// [element, kind (0 animation, 1 transition), id, name or property, current time ms, duration, delay, iterations
// (-1 infinite), direction (0-3), fill (0-3), paused, easing], transitions first for each element
JSFN(cssAnimsFn) {
    Impl& im = I(ci.vm);
    Vm& vm = ci.vm;
    Node* root = toNode(ci.arg(0));
    JSArray* out = vm.newArray();
    if (!root) return V(out);
    layoutForScript(im);  // (styles as they are now)
    double now = animation_now();
    auto entry = [&](Node* n, int kind, uint64_t id, const std::string& name, double current, const AnimationDecl* d, const NodeAnim::Transition* t, bool paused) {
        JSArray* e = vm.newArray();
        e->elems = {im.wrap(n), Value::i32(kind), Value::dbl((double)id), val8(vm, name), Value::dbl(current), Value::dbl(d ? d->duration : t->duration),
                    Value::dbl(d ? d->delay : t->delay), Value::dbl(d ? d->iterations : 1), Value::i32(d ? d->direction : 0), Value::i32(d ? d->fill : 2),
                    Value::boolean(paused), val8(vm, d ? std::string("linear") : timingText(t->timing))};
        out->elems.push_back(V(e));
    };
    auto visit = [&](Node* n) {
        if (n->type != Node::T::Element || !n->anim || !n->style) return;
        NodeAnim& na = *n->anim;
        // transitions in their composite order (CSS Transitions 2, 5.1): by the styling that started them, then by
        // property name
        auto nameOf = [](const NodeAnim::Transition& t) { return !t.property.empty() ? t.property : t.transform ? std::string("transform") : std::string("opacity"); };
        std::vector<const NodeAnim::Transition*> order;
        for (auto& t : na.transitions) order.push_back(&t);
        std::stable_sort(order.begin(), order.end(), [&](const NodeAnim::Transition* a, const NodeAnim::Transition* b) {
            return a->generation != b->generation ? a->generation < b->generation : nameOf(*a) < nameOf(*b);
        });
        for (const NodeAnim::Transition* t : order) entry(n, 1, t->id, nameOf(*t), now - t->start, nullptr, t, false);
        if (n->style->animations)
            for (const AnimationDecl& d : *n->style->animations)
                if (auto id = na.ids.find(d.name); id != na.ids.end())
                    entry(n, 0, id->second, d.name, now - animation_start(na, d.name, now), &d, nullptr, na.held.count(d.name) > 0);
    };
    if (vm.toBool(ci.arg(1))) {
        std::vector<Node*> st{root};
        while (!st.empty()) {
            Node* n = st.back();
            st.pop_back();
            visit(n);
            for (auto it = n->kids.rbegin(); it != n->kids.rend(); ++it) st.push_back(it->get());
        }
    } else {
        visit(root);
    }
    return V(out);
}
// __cssAnimOp(element, id, op, value): op 0 cancel, 1 pause, 2 play, 3 set the current time to `value` ms
JSFN(cssAnimOpFn) {
    Impl& im = I(ci.vm);
    Vm& vm = ci.vm;
    Node* n = toNode(ci.arg(0));
    if (!n || !n->anim) return Value::undef();
    NodeAnim& na = *n->anim;
    uint64_t id = (uint64_t)vm.toNumber(ci.arg(1));
    int op = vm.toInt32(ci.arg(2));
    double value = vm.toNumber(ci.arg(3)), now = animation_now();
    for (auto it = na.transitions.begin(); it != na.transitions.end(); ++it)
        if (it->id == id) {
            if (op == 0) na.transitions.erase(it);
            else if (op == 3) it->start = now - value;
            im.changed(n);
            return Value::undef();
        }
    for (auto& [name, aid] : na.ids)
        if (aid == id) {
            std::string nm = name;
            if (op == 0) {
                na.cancelled.push_back(nm);
                na.held.erase(nm);
                na.playOverride.erase(nm);
            } else if (op == 1 || op == 2) {
                double current = now - animation_start(na, nm, now);
                na.playOverride[nm] = op == 1;
                if (op == 1) na.held[nm] = current;
                else {
                    na.held.erase(nm);
                    for (auto& [sn, at] : na.starts)
                        if (sn == nm) at = now - current;
                }
            } else if (op == 3) {
                if (na.held.count(nm)) na.held[nm] = value;
                for (auto& [sn, at] : na.starts)
                    if (sn == nm) at = now - value;
            }
            im.changed(n);
            return Value::undef();
        }
    return Value::undef();
}
JSFN(treeVersionFn) { return Value::dbl((double)I(ci.vm).treeVersion); }  // __treeVersion()
// __netStream(method, url, headers, body, flags, callback): a stream, its pieces as callback(0, status, content type,
// URL, status text, header lines, redirected, cross-origin), callback(1, ArrayBuffer) and at last callback(2, error or
// null)
JSFN(netStreamFn) {
    Impl& im = I(ci.vm);
    NetRequest rq;
    buildRequest(ci, rq);
    if (!ci.vm.isCallable(ci.arg(5))) return Value::i32(0);
    int id;
    if (!rq.error.empty()) {  // refused before it starts: it ends with the error, later
        id = im.nextNet++;
        im.streams.insert(id);
        {
            std::lock_guard<std::mutex> lk(im.net->mu);
            im.net->pieces.push_back({id, 2, 0, rq.error, rq.url});
        }
        im.client.wake(0);
    } else {
        id = im.startStream(rq.url, rq.opts, (ci.vm.toInt32(ci.arg(4)) & 512) ? netInitiator(ci) : nullptr);
    }
    im.netJs[id] = ci.arg(5);
    return Value::i32(id);
}
JSFN(netSyncFn) {
    Vm& vm = ci.vm;
    NetRequest rq;
    buildRequest(ci, rq);
    FetchResult r;
    if (!rq.error.empty()) r.error = rq.error;
    else {
        r = fetch(rq.url, rq.opts);
        I(vm).reportResource(net_entry(rq.url, r, "", netInitiator(ci), I(vm).originText, true));
    }
    JSArray* out = vm.newArray(6);
    Value vals[6];
    I(vm).netResult(r, rq.binary, vals);
    for (int i = 0; i < 6; ++i) out->elems[i] = vals[i];
    return V(out);
}
JSFN(netAbortFn) {
    Impl& im = I(ci.vm);
    int id = ci.vm.toInt32(ci.arg(0));
    im.netJs.erase(id);
    im.netCallbacks.erase(id);
    if (im.streams.erase(id)) {
        std::lock_guard<std::mutex> lk(im.net->mu);
        im.net->cancelled.insert(id);
    }
    return Value::undef();
}
// A URL's parts as the URL class reads them: [href, protocol, username, password, host, hostname, port, pathname,
// search, hash, origin]
static Value urlParts(Vm& vm, const Url& u) {
    JSArray* a = vm.newArray();
    const std::string parts[] = {u.str(), u.scheme + ":", u.username, u.password, u.hostport(), u.host, u.port, u.path,
                                 u.hasQuery && !u.query.empty() ? "?" + u.query : "",
                                 u.hasFragment && !u.fragment.empty() ? "#" + u.fragment : "", u.origin()};
    for (auto& p : parts) a->elems.push_back(val8(vm, p));
    return V(a);
}
// The API URL parser: the parts of the input parsed against the base, or null when either is not a URL
JSFN(urlParse) {
    Vm& vm = ci.vm;
    Url base;
    if (!ci.arg(1).isUndef()) {
        base = Url::parse(str8(vm, ci.arg(1)));
        if (!base.valid) return Value::null();
    }
    Url u = Url::parse(str8(vm, ci.arg(0)), base.valid ? &base : nullptr);
    return u.valid ? urlParts(vm, u) : Value::null();
}
// A setter of the URL class: the parts of the URL `href` after setting part number `which` (Url::Part) to the value
JSFN(urlSet) {
    Vm& vm = ci.vm;
    Url u = Url::parse(str8(vm, ci.arg(0)));
    int which = vm.toInt32(ci.arg(1));
    if (!u.valid || which < 0 || which > int(Url::Part::Hash)) return Value::null();
    u.set(Url::Part(which), str8(vm, ci.arg(2)));
    return urlParts(vm, u);
}
void drainNet(Impl& im) {
    std::vector<std::pair<int, FetchResult>> done;
    {
        std::lock_guard<std::mutex> lk(im.net->mu);
        done.swap(im.net->done);
    }
    for (auto& d : done) {
        if (im.dead) break;
        auto it = im.netCallbacks.find(d.first);
        if (it == im.netCallbacks.end()) continue;
        std::function<void(FetchResult&)> cb = std::move(it->second);
        im.netCallbacks.erase(it);
        Entry entry(im);
        cb(d.second);
    }
    std::vector<NetShared::Piece> pieces;
    {
        std::lock_guard<std::mutex> lk(im.net->mu);
        pieces.swap(im.net->pieces);
    }
    Vm& vm = im.vm;
    for (auto& p : pieces) {
        if (im.dead) break;
        auto it = im.netJs.find(p.id);
        if (it == im.netJs.end()) continue;
        Value cb = it->second;
        if (p.kind == 2) {
            im.netJs.erase(it);
            im.streams.erase(p.id);
        }
        Entry entry(im);
        Value args[8] = {Value::i32(p.kind), Value::undef(), Value::undef(), Value::undef(), Value::undef(), Value::undef(), Value::undef(), Value::undef()};
        if (p.kind == 0) {
            std::string statusText, headers;
            splitHead(p.headers, p.data, statusText, headers);
            args[1] = Value::i32(p.status);
            args[2] = vm.strv(utf8to16(p.data));
            args[3] = vm.strv(utf8to16(p.url));
            args[4] = vm.strv(utf8to16(statusText));
            args[5] = vm.strv(utf8to16(headers));
            args[6] = Value::boolean(p.redirected);
            args[7] = Value::boolean(p.crossOrigin);
        } else if (p.kind == 1) {
            JSArrayBuffer* b = vm.alloc<JSArrayBuffer>();
            b->proto = vm.arrayBufferProto;
            b->bytes.assign(p.data.begin(), p.data.end());
            args[1] = Value::cell(b);
        } else {
            args[1] = p.data.empty() ? Value::null() : vm.strv(utf8to16(p.data));
            if (p.timing) im.reportResource(*p.timing);
        }
        try {
            vm.call(cb, Value::undef(), args, 8);
        } catch (JSThrow&) {
            im.reportError();
        }
    }
}

}  // namespace

// ---------------------------------------------------------------------------- setup
static Value pointerCaptureFn(CallInfo& ci);  // (below, with the pointer events)
void webidlEnumerable(Vm& vm);  // (below)
void ScriptHost::Impl::setup() {
    profiler_start();
    if (double s = client.navigationInfo().startMs; s >= 0 && s <= startMs) startMs = s;  // (the time origin: the navigation's start)
    if (!ownedVm) realm = vm.createRealm();  // a frame's window beside its parent's
    RealmScope inRealm(vm, realm, true);
    struct HostNatives {  // (what is made from here on is the window's: its natives throw once its document is gone)
        Vm& vm;
        explicit HostNatives(Vm& v) : vm(v) { ++vm.hostNatives; }
        ~HostNatives() { --vm.hostNatives; }
    } hostNatives(vm);
    vm.hostData = this;
    if (ownedVm) {
        vm.traceThrows = getenv("TB_TRACE_THROWS") != nullptr;
        vm.onConsole = [this](int level, const std::u16string& s) { client.consoleMessage(level, std::wstring(s.begin(), s.end())); };
        vm.onUncaught = [this] { I(vm).reportError(); };  // (at the global of the realm that is running: a frame's)
    }
    tracerIndex = vm.rootTracers.size();
    vm.rootTracers.push_back([this](Gc& g) {
        for (auto& w : wrappers) g.mark(w.second);
        for (auto& l : listeners)
            for (auto& e : l.second) g.mark(e.fn);
        for (auto& h : handlers)
            for (auto& e : h.second) g.mark(e.second.fn);
        for (auto& t : timers) {
            g.mark(t.fn);
            for (Value v : t.args) g.mark(v);
        }
        g.mark(currentScript);
        for (auto& e : session) {
            g.mark(e.state);
            g.mark(e.navState);
        }
        g.mark(navHooks);
        if (historyObject) g.mark(V(historyObject));
        if (allCollection) g.mark(V(allCollection));
        for (auto& ep : eventProtos) g.mark(V(ep.second));
        g.mark(domException);
        g.mark(cloneFn);
        g.mark(deliverFn);
        g.mark(slotCheckFn);
        g.mark(backupQueueFn);
        g.mark(fullscreenHook);
        g.mark(currentEvent);
        g.mark(sheetHook);
        g.mark(detailsHook);
        g.mark(attrHook);
        g.mark(blobHook);
        g.mark(resourceHook);
        g.mark(browserDispatch);
        g.mark(paintHook);
        g.mark(mediaHook);
        g.mark(resizeHook);
        g.mark(datasetProto);
        g.mark(localObj);
        g.mark(sessionObj);
        g.mark(captureNow);
        g.mark(capturePending);
        g.mark(captureHover);
        g.mark(validityHook);
        g.mark(overlayHooks);
        g.mark(entryListHook);
        g.mark(fileHook);
        g.mark(editHook);
        g.mark(highlightHook);
        g.mark(framesHook);
        g.mark(engineShared);
        g.mark(portsHook);
        g.mark(fullscreenGoneFn);
        g.mark(workerHooks);
        g.mark(workerHook);
        for (Value t : slotTrees) g.mark(t);
        g.mark(pageScripts);
        g.mark(ceHook);
        g.mark(fragmentProto);
        g.mark(shadowProto);
        for (auto& tp : tagProtos) g.mark(tp.second);
        g.mark(observerProto);
        for (auto& n : netJs) g.mark(n.second);
        g.mark(rangeHook);
        for (auto& ob : observers) {
            g.mark(ob->object);
            g.mark(ob->callback);
            for (Value v : ob->records) g.mark(v);
        }
        for (JSObject* p : {nodeProto, elementProto, htmlProto, documentProto, htmlDocumentProto, charDataProto, textProto, commentProto, doctypeProto, eventProto, classListProto, styleProto,
                            nodeListProto, storageProto, collectionProto, radioListProto, formControlsProto})
            g.mark(p);
    });
    JSObject* G = vm.global;
    auto getter = [&](JSObject* o, const char* name, NativeFn get, NativeFn set = nullptr, int data = 0, int data2 = 0) {
        JSNative* g = vm.newNative(get, name, 0);
        g->data = Value::i32(data);
        g->data2 = Value::i32(data2);
        Value s = Value::undef();
        if (set) {
            JSNative* sn = vm.newNative(set, name, 1);
            sn->data = Value::i32(data);
            sn->data2 = Value::i32(data2);
            s = V(sn);
        }
        vm.defineAccessor(o, PropKey::of(vm.atom(name)), V(g), s, PF_C | PF_E);
    };
    auto method = [&](JSObject* o, const char* name, NativeFn fn, int len, int data = 0) {  // (enumerable: WebIDL 3.7.6)
        JSNative* n = vm.defFn(o, name, fn, len, PF_ALL);
        n->data = Value::i32(data);
        return n;
    };

    // ---- EventTarget + Node
    // EventTarget's operations for nodes and the window, whose listeners are kept here (the prelude's
    // EventTarget.prototype methods hand these targets over to them)
    {
        JSObject* domEvents = vm.newObject();
        method(domEvents, "addEventListener", addEventListener, 2);
        method(domEvents, "removeEventListener", removeEventListener, 2);
        method(domEvents, "dispatchEvent", dispatchEventFn, 1);
        method(domEvents, "isTarget", isDomTarget, 1);
        method(domEvents, "swapCurrentEvent", swapCurrentEvent, 1);
        method(domEvents, "setBrowserDispatch", browserDispatchSet, 1);
        vm.def(G, "__domEvents", V(domEvents), PF_ALL);
    }
    nodeProto = vm.newObject();
    getter(nodeProto, "nodeType", nodeType);
    getter(nodeProto, "nodeName", nodeName);
    getter(nodeProto, "nodeValue", nodeValueGet, nodeValueSet);
    getter(nodeProto, "textContent", textContentGet, ce<textContentSet>);
    getter(nodeProto, "parentNode", parentNode);
    getter(nodeProto, "parentElement", parentElement);
    getter(nodeProto, "childNodes", childNodes);
    getter(nodeProto, "children", children);
    getter(nodeProto, "childElementCount", childElementCount);
    const char* rel[] = {"firstChild", "lastChild", "firstElementChild", "lastElementChild", "nextSibling", "previousSibling", "nextElementSibling", "previousElementSibling"};
    for (int i = 0; i < 8; ++i) getter(nodeProto, rel[i], relative, nullptr, i);
    getter(nodeProto, "ownerDocument", ownerDocument);
    getter(nodeProto, "isConnected", nodeIsConnected);
    getter(nodeProto, "baseURI", docUrlGet);
    method(nodeProto, "appendChild", ce<appendChild>, 1);
    method(nodeProto, "insertBefore", ce<insertBefore>, 2);
    method(nodeProto, "removeChild", ce<removeChild>, 1);
    method(nodeProto, "replaceChild", ce<replaceChild>, 2);
    method(nodeProto, "cloneNode", ce<cloneNode>, 1);
    method(nodeProto, "contains", nodeContains, 1);
    method(nodeProto, "hasChildNodes", hasChildNodes, 0);
    method(nodeProto, "remove", ce<nodeRemove>, 0);
    method(nodeProto, "getRootNode", getRootNode, 0);
    method(nodeProto, "compareDocumentPosition", compareDocumentPosition, 1);
    const char* many[] = {"append", "prepend", "before", "after", "replaceWith", "replaceChildren"};
    for (int i = 0; i < 6; ++i) method(nodeProto, many[i], ce<insertMany>, 0, i);
    method(nodeProto, "querySelector", querySelector, 1);
    method(nodeProto, "querySelectorAll", querySelectorAll, 1);
    method(nodeProto, "getElementById", getElementById, 1);
    method(nodeProto, "getElementsByTagName", getElementsByTagName, 1);
    method(nodeProto, "getElementsByTagNameNS", getElementsByTagNameNS, 2);
    method(nodeProto, "getElementsByClassName", getElementsByClassName, 1);
    const char* consts[] = {"ELEMENT_NODE", "ATTRIBUTE_NODE", "TEXT_NODE", "CDATA_SECTION_NODE", "ENTITY_REFERENCE_NODE", "ENTITY_NODE",
                            "PROCESSING_INSTRUCTION_NODE", "COMMENT_NODE", "DOCUMENT_NODE", "DOCUMENT_TYPE_NODE", "DOCUMENT_FRAGMENT_NODE", "NOTATION_NODE"};
    for (int i = 0; i < 12; ++i) vm.def(nodeProto, consts[i], Value::i32(i + 1), PF_E);

    // NodeList (DOM 4.2.10.1): item, length and the iteration of Array.prototype; querySelectorAll's are static
    // (arrays), childNodes' are live. HTMLCollection (4.2.10.2): item, namedItem, length. HTMLFormControlsCollection
    // and RadioNodeList (HTML 2.6.2).
    nodeListProto = vm.newObject();
    method(nodeListProto, "item", collItem, 1, 0);
    getter(nodeListProto, "length", collLength);
    for (const char* n : {"forEach", "keys", "values", "entries"}) vm.def(nodeListProto, n, vm.get(V(vm.arrayProto), n));
    vm.defineOwn(nodeListProto, PropKey::of(vm.symIterator), vm.get(V(vm.arrayProto), "values"), PF_W | PF_C);
    collectionProto = vm.newObject();
    method(collectionProto, "item", collItem, 1, 0);
    method(collectionProto, "namedItem", collItem, 1, 1);
    getter(collectionProto, "length", collLength);
    vm.defineOwn(collectionProto, PropKey::of(vm.symIterator), vm.get(V(vm.arrayProto), "values"), PF_W | PF_C);
    formControlsProto = vm.newObject(collectionProto);
    method(formControlsProto, "namedItem", collItem, 1, 1);
    optionsProto = vm.newObject(collectionProto);  // HTMLOptionsCollection: its add(), remove() and the rest in the prelude
    radioListProto = vm.newObject(nodeListProto);
    getter(radioListProto, "value", radioListValue, radioListValue, 0, 0);

    // ---- Element
    elementProto = vm.newObject(nodeProto);
    getter(elementProto, "tagName", tagName);
    getter(elementProto, "localName", localName);
    getter(elementProto, "namespaceURI", namespaceURIGet);
    getter(elementProto, "prefix", prefixGet);
    vm.defFn(G, "__attrNS", attrNSFn, 5);
    method(elementProto, "getAttribute", getAttribute, 1);
    method(elementProto, "setAttribute", ce<setAttribute>, 2);
    method(elementProto, "removeAttribute", ce<removeAttribute>, 1);
    method(elementProto, "hasAttribute", hasAttribute, 1);
    method(elementProto, "toggleAttribute", ce<toggleAttribute>, 1);
    method(elementProto, "getAttributeNames", getAttributeNames, 0);
    vm.defFn(G, "__attrInfo", attrInfoFn, 2);
    vm.defFn(G, "__attrHook", attrHookSet, 1);
    {
        const char* names[] = {"setPointerCapture", "releasePointerCapture", "hasPointerCapture"};
        for (int i = 0; i < 3; ++i) {
            JSNative* fn = vm.newNative(pointerCaptureFn, names[i], 1);
            fn->data = Value::i32(i);
            vm.def(elementProto, names[i], V(fn), PF_W | PF_C);
        }
    }
    vm.defFn(G, "__blobHook", blobHookSet, 1);
    vm.defFn(G, "__xmlDocument", xmlDocumentFn, 1);
    getter(elementProto, "innerHTML", innerHTMLGet, ce<innerHTMLSet>);
    getter(elementProto, "outerHTML", outerHTMLGet, ce<outerHTMLSet>);
    method(elementProto, "insertAdjacentHTML", ce<insertAdjacent>, 2, 0);
    method(elementProto, "insertAdjacentElement", ce<insertAdjacent>, 2, 1);
    method(elementProto, "insertAdjacentText", ce<insertAdjacent>, 2, 2);
    method(elementProto, "matches", elementMatches, 1);
    method(elementProto, "webkitMatchesSelector", elementMatches, 1);
    method(elementProto, "closest", elementClosest, 1);
    method(elementProto, "getBoundingClientRect", getBoundingClientRect, 0);
    method(elementProto, "getClientRects", getClientRects, 0);
    struct {
        const char* name;
        int which;
    } metrics[] = {{"offsetWidth", 0}, {"offsetHeight", 1}, {"offsetLeft", 2}, {"offsetTop", 3}, {"clientWidth", 7},
                   {"clientHeight", 8}, {"scrollWidth", 6}, {"scrollHeight", 5}, {"clientLeft", 9}, {"clientTop", 10}};
    // CSSOM View: the client and scroll metrics are Element's, the offset ones HTMLElement's
    htmlProto = vm.newObject(elementProto);
    for (auto& m : metrics)
        getter(std::string(m.name).rfind("offset", 0) == 0 ? htmlProto : elementProto, m.name, metric, nullptr, m.which);
    getter(htmlProto, "offsetParent", offsetParent);
    method(elementProto, "scrollIntoView", scrollIntoView, 0);
    auto tokenList = [&](JSObject* proto, const char* prop, const char* attr, int supported) {
        JSNative* g = vm.newNative(tokenListGet, prop, 0);
        JSNative* s = vm.newNative(ce<tokenListPut>, prop, 1);
        g->data = s->data = V(vm.atom(attr));
        g->data2 = Value::i32(supported);
        vm.defineAccessor(proto, PropKey::of(vm.atom(prop)), V(g), V(s), PF_C | PF_E);
    };
    tokenList(elementProto, "classList", "class", TS_None);
    getter(htmlProto, "innerText", innerTextGet, ce<innerTextSet>);
    method(htmlProto, "click", elementClick, 0);
    // HTMLOrSVGElement and ElementCSSInlineStyle, which SVGElement has too (below)
    auto htmlOrSvg = [&](JSObject* proto) {
        method(proto, "focus", elementFocus, 0);
        method(proto, "blur", elementBlur, 0);
        getter(proto, "style", styleGet, ce<styleSet>);
        getter(proto, "dataset", datasetGet);
    };
    htmlOrSvg(htmlProto);
    struct RP {
        const char* prop;
        const char* attr;
        int kind;                     // a ReflKind
        const char* extra = nullptr;  // numbers: the default ("def lo hi" when clamped); RK_Enum: "keywords|missing|invalid"
    };
    auto reflect = [&](JSObject* proto, std::initializer_list<RP> props) {
        for (auto& r : props) {
            ReflSpec spec;
            spec.attr = r.attr;
            spec.kind = r.kind;
            std::string extra = r.extra ? r.extra : "";
            if (r.kind == RK_Enum || r.kind == RK_NullableEnum) {
                size_t bar = extra.find('|'), bar2 = extra.find('|', bar + 1);
                std::string words = extra.substr(0, bar);
                for (size_t i = 0; i <= words.size();) {
                    size_t sp = std::min(words.find(' ', i), words.size());
                    if (sp > i) spec.keywords.push_back(words.substr(i, sp - i));
                    i = sp + 1;
                }
                spec.missing = extra.substr(bar + 1, bar2 - bar - 1);
                spec.invalid = extra.substr(bar2 + 1);
            } else if (!extra.empty())
                sscanf(extra.c_str(), "%lf %lf %lf", &spec.def, &spec.lo, &spec.hi);
            reflSpecs.push_back(std::move(spec));
            JSNative* g = vm.newNative(reflectGet, r.prop, 0);
            JSNative* s = vm.newNative(ce<reflectSet>, r.prop, 1);
            g->data2 = s->data2 = Value::i32((int32_t)reflSpecs.size() - 1);
            vm.defineAccessor(proto, PropKey::of(vm.atom(r.prop)), V(g), V(s), PF_C | PF_E);
        }
    };
    reflect(elementProto, {{"id", "id", 0}, {"className", "class", 0}, {"slot", "slot", 0}, {"role", "role", 0}});
    reflect(htmlProto, {{"title", "title", 0}, {"lang", "lang", 0}, {"dir", "dir", RK_Enum, "ltr rtl auto||"}, {"hidden", "hidden", 1},
                        {"accessKey", "accesskey", 0}, {"inert", "inert", 1},
                        {"inputMode", "inputmode", RK_Enum, "none text tel url email numeric decimal search||"},
                        {"enterKeyHint", "enterkeyhint", RK_Enum, "enter done go next previous search send||"}});
    auto htmlOrSvgReflected = [&](JSObject* proto) { reflect(proto, {{"tabIndex", "tabindex", RK_TabIndex}, {"nonce", "nonce", 0}, {"autofocus", "autofocus", 1}}); };
    htmlOrSvgReflected(htmlProto);

    classListProto = vm.newObject();
    const char* tlOps[] = {"add", "remove", "toggle", "contains", "replace", "supports"};
    for (int i = 0; i < 6; ++i) method(classListProto, tlOps[i], ce<tokenListOp>, i == 4 ? 2 : 1, i);
    method(classListProto, "item", tokenListItem, 1);
    method(classListProto, "toString", tokenListValue, 0);
    getter(classListProto, "length", tokenListLength);
    getter(classListProto, "value", tokenListValue, ce<tokenListSetValue>);
    for (const char* n : {"forEach", "keys", "values", "entries"}) vm.def(classListProto, n, vm.get(V(vm.arrayProto), n));
    vm.defineOwn(classListProto, PropKey::of(vm.symIterator), vm.get(V(vm.arrayProto), "values"), PF_W | PF_C);

    styleProto = vm.newObject();
    method(styleProto, "setProperty", ce<styleSetProperty>, 2);
    method(styleProto, "getPropertyValue", styleGetPropertyValue, 1);
    method(styleProto, "removeProperty", ce<styleRemoveProperty>, 1);
    getter(styleProto, "cssText", styleCssTextGet, ce<styleCssTextSet>);
    getter(styleProto, "length", styleLength);
    method(styleProto, "item", styleItem, 1);
    method(styleProto, "getPropertyPriority", styleGetPropertyPriority, 1);
    getter(styleProto, "parentRule", styleParentRule);

    // ---- Document and text nodes
    documentProto = vm.newObject(nodeProto);
    htmlDocumentProto = vm.newObject(documentProto);  // (HTMLDocument has no members of its own: HTML 3.1.1)
    charDataProto = vm.newObject(nodeProto);
    textProto = vm.newObject(charDataProto);
    commentProto = vm.newObject(charDataProto);
    cdataProto = vm.newObject(textProto);    // CDATASection (DOM 4.12): a Text
    piProto = vm.newObject(charDataProto);   // ProcessingInstruction (DOM 4.13): CharacterData with a target
    getter(piProto, "target", nodeName);
    getter(documentProto, "documentElement", docElementGet, nullptr, 0);
    getter(documentProto, "head", docElementGet, nullptr, 1);
    getter(documentProto, "body", docElementGet, nullptr, 2);
    JSObject* allProto = vm.newObject();
    domInterface(vm, "HTMLAllCollection", illegalCtor, 0, allProto);
    allCollection = vm.newNative(allItem, "all", 1);
    allCollection->data = Value::i32(0);
    allCollection->htmlDda = true;
    allCollection->proto = allProto;
    for (const char* own : {"length", "name"}) vm.del(allCollection, PropKey::of(vm.atom(own)));  // a function's own, which would hide the collection's
    getter(allProto, "length", allLength);
    method(allProto, "item", allItem, 0, 0);
    method(allProto, "namedItem", allItem, 1, 1);
    getter(documentProto, "all", documentAll);
    getter(documentProto, "title", docTitleGet, docTitleSet);
    getter(documentProto, "URL", docUrlGet);
    getter(documentProto, "documentURI", docUrlGet);
    getter(documentProto, "readyState", docReadyState);
    getter(documentProto, "currentScript", docCurrentScript);
    getter(documentProto, "activeElement", docActiveElement);
    getter(documentProto, "domain", docDomain);
    getter(documentProto, "referrer", docReferrer);
    getter(documentProto, "cookie", docCookieGet, docCookieSet);
    struct {
        const char* name;
        int kind;
    } colls[] = {{"forms", CK_Forms}, {"images", CK_Images}, {"links", CK_Links}, {"scripts", CK_Scripts}, {"embeds", CK_Embeds},
                 {"plugins", CK_Embeds}, {"anchors", CK_Anchors}};
    for (auto& c : colls) getter(documentProto, c.name, docCollection, nullptr, c.kind);
    method(documentProto, "createElement", createElement, 1, 0);
    method(documentProto, "createElementNS", createElement, 2, 1);
    method(documentProto, "createTextNode", createTextNode, 1, 0);
    method(documentProto, "createComment", createTextNode, 1, 1);
    method(documentProto, "createDocumentFragment", createDocumentFragment, 0);
    getter(documentProto, "doctype", docDoctype);
    doctypeProto = vm.newObject(nodeProto);
    getter(doctypeProto, "name", doctypeField, nullptr, 0);
    getter(doctypeProto, "publicId", doctypeField, nullptr, 1);
    getter(doctypeProto, "systemId", doctypeField, nullptr, 2);
    vm.defFn(G, "__createDoctype", createDoctype, 3);
    vm.defFn(G, "__newDocument", newDocument, 2);
    vm.defFn(G, "__adoptNode", adoptInto, 2);
    method(documentProto, "createEvent", createEvent, 1);
    method(documentProto, "getElementsByName", getElementsByName, 1);
    method(documentProto, "write", ce<docWrite>, 0);
    method(documentProto, "writeln", ce<docWriteln>, 0);
    method(documentProto, "open", ce<docOpen>, 0);
    method(documentProto, "close", ce<docClose>, 0);
    method(documentProto, "hasFocus", docHasFocus, 0);
    for (const char* name : {"characterSet", "charset", "inputEncoding"}) getter(documentProto, name, docCharacterSet);
    getter(documentProto, "compatMode", docCompatMode);
    getter(documentProto, "contentType", docContentType);
    getter(documentProto, "visibilityState", docVisibilityState);
    getter(documentProto, "hidden", docHidden);
    getter(documentProto, "defaultView", docDefaultView);

    // ---- Event
    eventProto = vm.newObject();
    JSNative* eventC = domInterface(vm, "Event", eventCtor, 1, eventProto);
    method(eventProto, "preventDefault", eventPreventDefault, 0);
    method(eventProto, "stopPropagation", eventStopPropagation, 0);
    method(eventProto, "stopImmediatePropagation", eventStopImmediate, 0);
    method(eventProto, "initEvent", eventInit, 3);
    method(eventProto, "initCustomEvent", eventInit, 4);
    method(eventProto, "composedPath", eventComposedPath, 0);
    getter(eventProto, "defaultPrevented", eventDefaultPrevented);
    // The other event interfaces, each after the one it inherits from. Apart from the two below, their attributes
    // are still plain properties of each event object, not getters on these prototypes.
    struct {
        const char* name;
        const char* parent;
    } eventKinds[] = {{"UIEvent", "Event"},          {"MouseEvent", "UIEvent"},        {"KeyboardEvent", "UIEvent"},   {"FocusEvent", "UIEvent"},
                      {"InputEvent", "UIEvent"},     {"CompositionEvent", "UIEvent"},  {"TouchEvent", "UIEvent"},      {"PointerEvent", "MouseEvent"},
                      {"WheelEvent", "MouseEvent"},  {"DragEvent", "MouseEvent"},      {"CustomEvent", "Event"},       {"ErrorEvent", "Event"},
                      {"MessageEvent", "Event"},     {"HashChangeEvent", "Event"},     {"PopStateEvent", "Event"},
                      {"StorageEvent", "Event"},     {"PageTransitionEvent", "Event"}, {"TransitionEvent", "Event"},   {"AnimationEvent", "Event"},
                      {"BeforeUnloadEvent", "Event"}, {"PromiseRejectionEvent", "Event"}, {"ClipboardEvent", "Event"}, {"SubmitEvent", "Event"},
                      {"ToggleEvent", "Event"}};
    std::unordered_map<std::string, JSNative*> eventCtors{{"Event", eventC}};
    eventProtos["Event"] = eventProto;
    for (auto& kind : eventKinds) {
        JSObject* proto = vm.newObject();
        proto->proto = eventProtos[kind.parent];
        JSNative* c = domInterface(vm, kind.name, eventCtor, 1, proto);
        c->proto = eventCtors[kind.parent];
        eventProtos[kind.name] = proto;
        eventCtors[kind.name] = c;
    }
    getter(eventProtos["PopStateEvent"], "state", eventSlotGet, nullptr, 0);
    getter(eventProtos["HashChangeEvent"], "oldURL", eventSlotGet, nullptr, 0);
    getter(eventProtos["HashChangeEvent"], "newURL", eventSlotGet, nullptr, 1);
    getter(eventProtos["SubmitEvent"], "submitter", eventSlotGet, nullptr, 0);

    // ---- one constructor and prototype per kind of node, so properties such as `value` or `async` exist only
    // on the elements that have them
    fragmentProto = vm.newObject(nodeProto);
    shadowProto = vm.newObject(fragmentProto);
    domInterface(vm, "ShadowRoot", illegalCtor, 0, shadowProto);
    getter(shadowProto, "host", shadowHost);
    getter(shadowProto, "mode", shadowMode);
    getter(shadowProto, "innerHTML", innerHTMLGet, ce<innerHTMLSet>);
    method(elementProto, "attachShadow", attachShadow, 1);
    getter(elementProto, "shadowRoot", shadowRootGet);
    getter(elementProto, "assignedSlot", assignedSlotGet);
    getter(textProto, "assignedSlot", assignedSlotGet);
    vm.defFn(G, "__shadowOf", shadowRootGet, 0)->data = Value::i32(1);
    vm.defFn(G, "__adopt", adoptFn, 2);
    vm.defFn(G, "__sheetSet", sheetSetFn, 3);
    vm.defFn(G, "__sheetSource", sheetSourceFn, 1);
    vm.defFn(G, "__sheetsDirty", sheetsDirtyFn, 0);
    vm.defFn(G, "__sheetHook", sheetHookSet, 1);
    {  // WindowProperties (HTML 7.2.2.3): the window's named properties; the prelude puts it below Window.prototype
        JSHost* names = vm.alloc<JSHost>();
        names->hostKind = HK_WindowNames;
        names->hooks = &kWindowNamesHooks;
        vm.def(G, "__windowNames", V(names), PF_ALL);
    }
    struct {
        const char* name;
        JSObject* proto;
    } ctors[] = {{"Node", nodeProto}, {"Element", elementProto}, {"HTMLElement", htmlProto}, {"Document", documentProto},
                 {"HTMLDocument", htmlDocumentProto}, {"CharacterData", charDataProto}, {"Text", textProto}, {"Comment", commentProto},
                 {"CDATASection", cdataProto}, {"ProcessingInstruction", piProto},
                 {"DocumentType", doctypeProto},
                 {"DocumentFragment", fragmentProto}, {"NodeList", nodeListProto}, {"HTMLCollection", collectionProto},
                 {"HTMLFormControlsCollection", formControlsProto}, {"HTMLOptionsCollection", optionsProto}, {"RadioNodeList", radioListProto}};
    for (auto& c : ctors) {
        std::string n = c.name;
        int nodeKind = n == "Text" ? 0 : n == "Comment" ? 1 : n == "DocumentFragment" ? 2 : -1;
        JSNative* made = domInterface(vm, c.name, n == "HTMLElement" ? htmlElementCtor : nodeKind >= 0 ? nodeCtor : illegalCtor, 0, c.proto);
        if (nodeKind >= 0) made->data = Value::i32(nodeKind);
        if (std::string(c.name) != "Node") continue;
        for (int i = 0; i < 12; ++i) vm.def(made, consts[i], Value::i32(i + 1), PF_E);
        const char* positions[] = {"DOCUMENT_POSITION_DISCONNECTED", "DOCUMENT_POSITION_PRECEDING", "DOCUMENT_POSITION_FOLLOWING",
                                   "DOCUMENT_POSITION_CONTAINS", "DOCUMENT_POSITION_CONTAINED_BY", "DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC"};
        for (int i = 0; i < 6; ++i) {
            vm.def(made, positions[i], Value::i32(1 << i), PF_E);
            vm.def(nodeProto, positions[i], Value::i32(1 << i), PF_E);
        }
    }
    // WebIDL 3.7.1: an interface object's [[Prototype]] is the interface object it inherits from (Node's,
    // EventTarget, comes from the prelude)
    auto inherit = [&](const char* name) {
        Value c = vm.get(V(G), name);
        JSObject* parent = c.isObject() ? vm.get(c, "prototype").asObject()->proto : nullptr;
        Value pc = parent ? vm.get(V(parent), "constructor") : Value::undef();
        if (pc.isObject()) c.asObject()->proto = pc.asObject();
    };
    for (const char* n : {"Element", "HTMLElement", "Document", "CharacterData", "Text", "Comment", "DocumentFragment", "CDATASection", "ProcessingInstruction"}) inherit(n);
    getter(charDataProto, "data", nodeValueGet, nodeValueSet);
    auto iface = [&](const char* name, JSObject* parent, const std::vector<const char*>& tags, std::initializer_list<RP> props) {
        JSObject* proto = vm.newObject(parent);
        domInterface(vm, name, illegalCtor, 0, proto)->proto = vm.get(V(parent), "constructor").asObject();
        for (const char* t : tags) tagProtos[t] = proto;
        reflect(proto, props);
        return proto;
    };
    auto control = [&](JSObject* proto, bool checkable) {
        getter(proto, "value", valueGet, ce<valueSet>);
        getter(proto, "form", formGet);
        if (checkable) getter(proto, "checked", checkedGet, ce<checkedSet>);
    };
    const char* referrer = "no-referrer no-referrer-when-downgrade same-origin origin strict-origin origin-when-cross-origin strict-origin-when-cross-origin unsafe-url||";
    const char* crossOrigin = "anonymous use-credentials||anonymous";
    const char* fetchPriority = "high low auto|auto|auto";
    const char* enctype = "application/x-www-form-urlencoded multipart/form-data text/plain|application/x-www-form-urlencoded|application/x-www-form-urlencoded";
    JSObject* anchor = iface("HTMLAnchorElement", htmlProto, {"a"}, {{"href", "href", RK_URL}, {"target", "target", 0}, {"rel", "rel", 0}, {"download", "download", 0}, {"hreflang", "hreflang", 0}, {"type", "type", 0}, {"ping", "ping", 0}, {"referrerPolicy", "referrerpolicy", RK_Enum, referrer}, {"name", "name", 0}, {"coords", "coords", 0}, {"charset", "charset", 0}, {"rev", "rev", 0}, {"shape", "shape", 0}});
    JSObject* area = iface("HTMLAreaElement", htmlProto, {"area"}, {{"href", "href", RK_URL}, {"target", "target", 0}, {"alt", "alt", 0}, {"coords", "coords", 0}, {"shape", "shape", 0}, {"download", "download", 0}, {"ping", "ping", 0}, {"rel", "rel", 0}, {"referrerPolicy", "referrerpolicy", RK_Enum, referrer}, {"noHref", "nohref", 1}});
    iface("HTMLImageElement", htmlProto, {"img"}, {{"src", "src", RK_URL}, {"alt", "alt", 0}, {"srcset", "srcset", 0}, {"sizes", "sizes", 0}, {"loading", "loading", RK_Enum, "lazy eager|eager|eager"}, {"decoding", "decoding", RK_Enum, "sync async auto|auto|auto"}, {"fetchPriority", "fetchpriority", RK_Enum, fetchPriority}, {"crossOrigin", "crossorigin", RK_NullableEnum, crossOrigin}, {"referrerPolicy", "referrerpolicy", RK_Enum, referrer}, {"useMap", "usemap", 0}, {"isMap", "ismap", 1}, {"name", "name", 0}, {"lowsrc", "lowsrc", RK_URL}, {"align", "align", 0}, {"hspace", "hspace", RK_Unsigned}, {"vspace", "vspace", RK_Unsigned}, {"longDesc", "longdesc", RK_URL}, {"border", "border", 0}});
    JSObject* script = iface("HTMLScriptElement", htmlProto, {"script"}, {{"src", "src", RK_URL}, {"type", "type", 0}, {"async", "async", 1}, {"defer", "defer", 1}, {"charset", "charset", 0}, {"crossOrigin", "crossorigin", RK_NullableEnum, crossOrigin}, {"integrity", "integrity", 0}, {"noModule", "nomodule", 1}, {"referrerPolicy", "referrerpolicy", RK_Enum, referrer}, {"fetchPriority", "fetchpriority", RK_Enum, fetchPriority}, {"htmlFor", "for", 0}, {"event", "event", 0}});
    JSObject* link = iface("HTMLLinkElement", htmlProto, {"link"}, {{"href", "href", RK_URL}, {"rel", "rel", 0}, {"media", "media", 0}, {"type", "type", 0}, {"as", "as", RK_Enum, "audio audioworklet document embed font frame iframe image json manifest object paintworklet report script serviceworker sharedworker style track video webidentity worker xslt fetch||"}, {"crossOrigin", "crossorigin", RK_NullableEnum, crossOrigin}, {"integrity", "integrity", 0}, {"hreflang", "hreflang", 0}, {"referrerPolicy", "referrerpolicy", RK_Enum, referrer}, {"fetchPriority", "fetchpriority", RK_Enum, fetchPriority}, {"imageSrcset", "imagesrcset", 0}, {"imageSizes", "imagesizes", 0}, {"disabled", "disabled", 1}, {"charset", "charset", 0}, {"rev", "rev", 0}, {"target", "target", 0}});
    iface("HTMLMetaElement", htmlProto, {"meta"}, {{"name", "name", 0}, {"content", "content", 0}, {"httpEquiv", "http-equiv", 0}, {"media", "media", 0}, {"scheme", "scheme", 0}});
    JSObject* style = iface("HTMLStyleElement", htmlProto, {"style"}, {{"media", "media", 0}, {"type", "type", 0}, {"disabled", "disabled", 1}});
    iface("HTMLBaseElement", htmlProto, {"base"}, {{"href", "href", RK_URL}, {"target", "target", 0}});
    const char* inputTypes = "hidden text search tel url email password date month week time datetime-local number range color checkbox radio file submit image reset button|text|text";
    control(iface("HTMLInputElement", htmlProto, {"input"}, {{"type", "type", RK_Enum, inputTypes}, {"name", "name", 0}, {"placeholder", "placeholder", 0}, {"disabled", "disabled", 1}, {"required", "required", 1}, {"readOnly", "readonly", 1}, {"maxLength", "maxlength", RK_NonNegative, "-1"}, {"minLength", "minlength", RK_NonNegative, "-1"}, {"size", "size", RK_Positive, "20"}, {"multiple", "multiple", 1}, {"min", "min", 0}, {"max", "max", 0}, {"step", "step", 0}, {"pattern", "pattern", 0}, {"accept", "accept", 0}, {"autocomplete", "autocomplete", 0}, {"alt", "alt", 0}, {"src", "src", RK_URL}, {"defaultValue", "value", 0}, {"defaultChecked", "checked", 1}, {"dirName", "dirname", 0}, {"formAction", "formaction", RK_URLOrDocument}, {"formEnctype", "formenctype", RK_Enum, "application/x-www-form-urlencoded multipart/form-data text/plain||application/x-www-form-urlencoded"}, {"formMethod", "formmethod", RK_Enum, "get post dialog||get"}, {"formNoValidate", "formnovalidate", 1}, {"formTarget", "formtarget", 0}, {"height", "height", RK_Unsigned}, {"width", "width", RK_Unsigned}, {"align", "align", 0}, {"useMap", "usemap", 0}}), true);
    control(iface("HTMLTextAreaElement", htmlProto, {"textarea"}, {{"name", "name", 0}, {"placeholder", "placeholder", 0}, {"disabled", "disabled", 1}, {"required", "required", 1}, {"readOnly", "readonly", 1}, {"rows", "rows", RK_Positive, "2"}, {"cols", "cols", RK_Positive, "20"}, {"maxLength", "maxlength", RK_NonNegative, "-1"}, {"minLength", "minlength", RK_NonNegative, "-1"}, {"wrap", "wrap", 0}, {"autocomplete", "autocomplete", 0}, {"dirName", "dirname", 0}}), false);
    control(iface("HTMLSelectElement", htmlProto, {"select"}, {{"name", "name", 0}, {"disabled", "disabled", 1}, {"required", "required", 1}, {"multiple", "multiple", 1}, {"size", "size", RK_Unsigned}, {"autocomplete", "autocomplete", 0}}), false);
    control(iface("HTMLOptionElement", htmlProto, {"option"}, {{"defaultSelected", "selected", 1}, {"disabled", "disabled", 1}}), false);
    control(iface("HTMLButtonElement", htmlProto, {"button"}, {{"type", "type", RK_Enum, "submit reset button|submit|submit"}, {"name", "name", 0}, {"disabled", "disabled", 1}, {"formAction", "formaction", RK_URLOrDocument}, {"formEnctype", "formenctype", RK_Enum, "application/x-www-form-urlencoded multipart/form-data text/plain||application/x-www-form-urlencoded"}, {"formMethod", "formmethod", RK_Enum, "get post dialog||get"}, {"formNoValidate", "formnovalidate", 1}, {"formTarget", "formtarget", 0}}), false);
    JSObject* formProto = iface("HTMLFormElement", htmlProto, {"form"}, {{"action", "action", RK_URLOrDocument}, {"method", "method", RK_Enum, "get post dialog|get|get"}, {"enctype", "enctype", RK_Enum, enctype}, {"encoding", "enctype", RK_Enum, enctype}, {"target", "target", 0}, {"name", "name", 0}, {"noValidate", "novalidate", 1}, {"acceptCharset", "accept-charset", 0}, {"autocomplete", "autocomplete", RK_Enum, "on off|on|on"}, {"rel", "rel", 0}});
    method(formProto, "submit", formSubmit, 0, 0);
    method(formProto, "requestSubmit", formSubmit, 0, 1);
    method(formProto, "reset", ce<formReset>, 0);
    getter(tagProtos["option"], "selected", selectedGet, ce<selectedSet>);
    getter(tagProtos["option"], "text", optionTextGet, nullptr);  // (its setter, in the prelude: textContent)
    getter(tagProtos["input"], "indeterminate", indeterminateGet, ce<indeterminateSet>);
    getter(tagProtos["select"], "selectedIndex", selectedIndexGet, ce<selectedIndexSet>);
    iface("HTMLLabelElement", htmlProto, {"label"}, {{"htmlFor", "for", 0}});
    iface("HTMLFieldSetElement", htmlProto, {"fieldset"}, {{"name", "name", 0}, {"disabled", "disabled", 1}});
    JSObject* iframe = iface("HTMLIFrameElement", htmlProto, {"iframe"}, {{"src", "src", RK_URL}, {"srcdoc", "srcdoc", 0}, {"name", "name", 0}, {"width", "width", 0}, {"height", "height", 0}, {"allow", "allow", 0}, {"allowFullscreen", "allowfullscreen", 1}, {"loading", "loading", RK_Enum, "lazy eager|eager|eager"}, {"referrerPolicy", "referrerpolicy", RK_Enum, referrer}, {"frameBorder", "frameborder", 0}, {"scrolling", "scrolling", 0}, {"align", "align", 0}, {"longDesc", "longdesc", RK_URL}, {"marginHeight", "marginheight", 0}, {"marginWidth", "marginwidth", 0}});
    iface("HTMLFrameElement", htmlProto, {"frame"}, {{"name", "name", 0}, {"scrolling", "scrolling", 0}, {"src", "src", RK_URL}, {"frameBorder", "frameborder", 0}, {"longDesc", "longdesc", RK_URL}, {"noResize", "noresize", 1}, {"marginHeight", "marginheight", 0}, {"marginWidth", "marginwidth", 0}});
    iface("HTMLFrameSetElement", htmlProto, {"frameset"}, {{"cols", "cols", 0}, {"rows", "rows", 0}});
    iface("HTMLCanvasElement", htmlProto, {"canvas"}, {});
    JSObject* media = iface("HTMLMediaElement", htmlProto, {}, {{"src", "src", RK_URL}, {"controls", "controls", 1}, {"autoplay", "autoplay", 1}, {"loop", "loop", 1}, {"defaultMuted", "muted", 1}, {"preload", "preload", RK_Enum, "none metadata auto|metadata|auto"}, {"crossOrigin", "crossorigin", RK_NullableEnum, crossOrigin}});
    iface("HTMLVideoElement", media, {"video"}, {{"poster", "poster", RK_URL}, {"width", "width", RK_Unsigned}, {"height", "height", RK_Unsigned}, {"playsInline", "playsinline", 1}});
    iface("HTMLAudioElement", media, {"audio"}, {});
    iface("HTMLSourceElement", htmlProto, {"source"}, {{"src", "src", RK_URL}, {"type", "type", 0}, {"srcset", "srcset", 0}, {"sizes", "sizes", 0}, {"media", "media", 0}, {"width", "width", RK_Unsigned}, {"height", "height", RK_Unsigned}});
    iface("HTMLTrackElement", htmlProto, {"track"}, {{"src", "src", RK_URL}, {"kind", "kind", RK_Enum, "subtitles captions descriptions chapters metadata|subtitles|metadata"}, {"srclang", "srclang", 0}, {"label", "label", 0}, {"default", "default", 1}});
    iface("HTMLEmbedElement", htmlProto, {"embed"}, {{"src", "src", RK_URL}, {"type", "type", 0}, {"width", "width", 0}, {"height", "height", 0}, {"align", "align", 0}, {"name", "name", 0}});
    iface("HTMLObjectElement", htmlProto, {"object"}, {{"data", "data", RK_URL}, {"type", "type", 0}, {"name", "name", 0}, {"useMap", "usemap", 0}, {"width", "width", 0}, {"height", "height", 0}, {"align", "align", 0}, {"archive", "archive", 0}, {"code", "code", 0}, {"declare", "declare", 1}, {"hspace", "hspace", RK_Unsigned}, {"standby", "standby", 0}, {"vspace", "vspace", RK_Unsigned}, {"codeBase", "codebase", RK_URL}, {"codeType", "codetype", 0}, {"border", "border", 0}});
    iface("HTMLParamElement", htmlProto, {"param"}, {{"name", "name", 0}, {"value", "value", 0}, {"type", "type", 0}, {"valueType", "valuetype", 0}});
    iface("HTMLTableCellElement", htmlProto, {"td", "th"}, {{"colSpan", "colspan", RK_Clamped, "1 1 1000"}, {"rowSpan", "rowspan", RK_Clamped, "1 0 65534"}, {"headers", "headers", 0}, {"scope", "scope", RK_Enum, "row col rowgroup colgroup||"}, {"abbr", "abbr", 0}, {"align", "align", 0}, {"axis", "axis", 0}, {"height", "height", 0}, {"width", "width", 0}, {"ch", "char", 0}, {"chOff", "charoff", 0}, {"noWrap", "nowrap", 1}, {"vAlign", "valign", 0}, {"bgColor", "bgcolor", 0}});
    iface("HTMLTableColElement", htmlProto, {"col", "colgroup"}, {{"span", "span", RK_Clamped, "1 1 1000"}, {"align", "align", 0}, {"ch", "char", 0}, {"chOff", "charoff", 0}, {"vAlign", "valign", 0}, {"width", "width", 0}});
    iface("HTMLTableCaptionElement", htmlProto, {"caption"}, {{"align", "align", 0}});
    iface("HTMLDetailsElement", htmlProto, {"details"}, {{"open", "open", 1}, {"name", "name", 0}});
    iface("HTMLDialogElement", htmlProto, {"dialog"}, {{"open", "open", 1}});
    iface("HTMLOListElement", htmlProto, {"ol"}, {{"start", "start", RK_Long, "1"}, {"reversed", "reversed", 1}, {"type", "type", 0}, {"compact", "compact", 1}});
    iface("HTMLUListElement", htmlProto, {"ul"}, {{"compact", "compact", 1}, {"type", "type", 0}});
    iface("HTMLDListElement", htmlProto, {"dl"}, {{"compact", "compact", 1}});
    iface("HTMLDirectoryElement", htmlProto, {"dir"}, {{"compact", "compact", 1}});
    iface("HTMLLIElement", htmlProto, {"li"}, {{"value", "value", RK_Long}, {"type", "type", 0}});
    iface("HTMLProgressElement", htmlProto, {"progress"}, {});
    iface("HTMLMeterElement", htmlProto, {"meter"}, {});
    JSObject* output = iface("HTMLOutputElement", htmlProto, {"output"}, {{"name", "name", 0}});
    getter(output, "form", formGet);
    iface("HTMLModElement", htmlProto, {"ins", "del"}, {{"cite", "cite", RK_URL}, {"dateTime", "datetime", 0}});
    iface("HTMLMapElement", htmlProto, {"map"}, {{"name", "name", 0}});
    iface("HTMLFontElement", htmlProto, {"font"}, {{"color", "color", 0}, {"face", "face", 0}, {"size", "size", 0}});
    iface("HTMLMarqueeElement", htmlProto, {"marquee"}, {{"behavior", "behavior", 0}, {"bgColor", "bgcolor", 0}, {"direction", "direction", 0}, {"height", "height", 0}, {"hspace", "hspace", RK_Unsigned}, {"scrollAmount", "scrollamount", RK_Unsigned, "6"}, {"scrollDelay", "scrolldelay", RK_Unsigned, "85"}, {"trueSpeed", "truespeed", 1}, {"vspace", "vspace", RK_Unsigned}, {"width", "width", 0}});
    iface("HTMLSlotElement", htmlProto, {"slot"}, {{"name", "name", 0}});
    iface("HTMLTimeElement", htmlProto, {"time"}, {{"dateTime", "datetime", 0}});
    iface("HTMLDataElement", htmlProto, {"data"}, {{"value", "value", 0}});
    iface("HTMLQuoteElement", htmlProto, {"blockquote", "q"}, {{"cite", "cite", RK_URL}});
    iface("HTMLPreElement", htmlProto, {"pre", "listing", "xmp"}, {{"width", "width", RK_Long}});
    iface("HTMLLegendElement", htmlProto, {"legend"}, {{"align", "align", 0}});
    // the attributes that are token lists (DOM 7.1)
    tokenList(anchor, "relList", "rel", TS_HyperlinkRel);
    tokenList(area, "relList", "rel", TS_HyperlinkRel);
    tokenList(formProto, "relList", "rel", TS_HyperlinkRel);
    tokenList(link, "relList", "rel", TS_LinkRel);
    tokenList(link, "sizes", "sizes", TS_None);
    tokenList(link, "blocking", "blocking", TS_None);
    tokenList(script, "blocking", "blocking", TS_None);
    tokenList(style, "blocking", "blocking", TS_None);
    tokenList(output, "htmlFor", "for", TS_None);
    tokenList(iframe, "sandbox", "sandbox", TS_Sandbox);
    struct {
        const char* name;
        std::vector<const char*> tags;
    } plain[] = {
        {"HTMLDivElement", {"div"}}, {"HTMLSpanElement", {"span"}}, {"HTMLParagraphElement", {"p"}},
        {"HTMLHeadingElement", {"h1", "h2", "h3", "h4", "h5", "h6"}}, {"HTMLBodyElement", {"body"}},
        {"HTMLHeadElement", {"head"}}, {"HTMLHtmlElement", {"html"}}, {"HTMLBRElement", {"br"}}, {"HTMLHRElement", {"hr"}},
        {"HTMLTitleElement", {"title"}}, {"HTMLTemplateElement", {"template"}},
        {"HTMLTableElement", {"table"}}, {"HTMLTableRowElement", {"tr"}}, {"HTMLTableSectionElement", {"tbody", "thead", "tfoot"}},
        {"HTMLPictureElement", {"picture"}}, {"HTMLDataListElement", {"datalist"}},
        {"HTMLOptGroupElement", {"optgroup"}}, {"HTMLMenuElement", {"menu"}},
    };
    for (auto& pl : plain) iface(pl.name, htmlProto, pl.tags, {});
    unknownProto = iface("HTMLUnknownElement", htmlProto, {}, {});
    // the live collections of elements (HTML 4.9.1, 4.10): a form's controls, a select's options, a table's rows...
    struct {
        const char* tag;
        const char* name;
        int kind;
    } owned[] = {{"form", "elements", CK_FormControls}, {"select", "options", CK_Options}, {"select", "selectedOptions", CK_SelectedOptions}, {"table", "rows", CK_Rows},
                 {"table", "tBodies", CK_TBodies}, {"tbody", "rows", CK_Rows}, {"tr", "cells", CK_Cells}, {"map", "areas", CK_Areas},
                 {"fieldset", "elements", CK_FieldsetControls}, {"datalist", "options", CK_DatalistOptions}};
    for (auto& o : owned)
        if (tagProtos.count(o.tag)) getter(tagProtos[o.tag], o.name, sameCollectionFn, nullptr, o.kind, 1);
    for (const char* tag : {"input", "select", "textarea", "button", "meter", "output", "progress"})
        if (tagProtos.count(tag)) getter(tagProtos[tag], "labels", sameCollectionFn, nullptr, CK_Labels, 0);
    getter(tagProtos["template"], "content", templateContent);
    getter(tagProtos["img"], "naturalWidth", imageInfo, nullptr, 0);
    getter(tagProtos["img"], "naturalHeight", imageInfo, nullptr, 1);
    getter(tagProtos["img"], "complete", imageInfo, nullptr, 2);
    getter(tagProtos["img"], "currentSrc", imageCurrentSrc, nullptr);
    method(tagProtos["slot"], "assignedNodes", slotAssigned, 0, 0);
    method(tagProtos["slot"], "assignedElements", slotAssigned, 0, 1);
    JSObject* svg = iface("SVGElement", elementProto, {"svg", "g", "path", "circle", "rect", "line", "polyline", "polygon", "ellipse", "text", "tspan", "use", "defs", "symbol", "clippath", "lineargradient", "radialgradient", "stop", "mask", "pattern", "image", "foreignobject"}, {});
    htmlOrSvg(svg);
    htmlOrSvgReflected(svg);
    method(svg, "getBBox", getBBoxFn, 0);
    // (text and tspan: SVGTextContentElement, over SVGElement)
    JSObject* textContent = vm.newObject(svg);
    method(textContent, "getComputedTextLength", svgTextContentFn, 0, 0);
    method(textContent, "getNumberOfChars", svgTextContentFn, 0, 1);
    method(textContent, "getSubStringLength", svgTextContentFn, 2, 2);
    tagProtos["svg:text"] = tagProtos["svg:tspan"] = textContent;
    domInterface(vm, "SVGTextContentElement", illegalCtor, 0, textContent);
    for (const char* n : {"SVGSVGElement", "SVGGraphicsElement", "SVGPathElement"}) {
        JSNative* c = vm.newNative(illegalCtor, n, 0);
        c->oflags |= OF_CTOR;
        c->add(PropKey::of(vm.a.prototype), V(svg), 0);
        vm.def(G, n, V(c));
    }
    domInterface(vm, "DOMTokenList", illegalCtor, 0, classListProto);
    domInterface(vm, "CSSStyleDeclaration", illegalCtor, 0, styleProto);
    observerProto = vm.newObject();
    domInterface(vm, "MutationObserver", mutationObserverCtor, 1, observerProto);
    vm.def(G, "WebKitMutationObserver", vm.get(V(G), "MutationObserver"));
    vm.defFn(observerProto, "observe", mutationObserve, 2);
    vm.defFn(observerProto, "disconnect", mutationDisconnect, 0);
    vm.defFn(observerProto, "takeRecords", mutationTakeRecords, 0);
    deliverFn = V(vm.newNative(deliverMutations, "deliverMutations", 0));
    slotCheckFn = V(vm.newNative(checkSlots, "checkSlots", 0));
    backupQueueFn = V(vm.newNative(processBackupQueue, "processBackupQueue", 0));
    fullscreenGoneFn = V(vm.newNative(fullscreenGone, "fullscreenGone", 0));
    vm.defFn(G, "__fullscreen", fullscreenSet, 1);
    vm.defFn(G, "__fullscreenHook", fullscreenHookSet, 1);
    vm.defFn(G, "__detailsHook", detailsHookSet, 1);
    vm.defFn(G, "__validityHook", validityHookSet, 1);
    vm.defFn(G, "__overlayHooks", overlayHooksSet, 1);
    vm.defFn(G, "__formEntries", formEntriesFn, 2);
    vm.defFn(G, "__internals", internalsFn, 3);
    vm.defFn(G, "__entryListHook", entryListHookSet, 1);
    vm.defFn(G, "__multipart", multipartFn, 1);
    vm.defFn(G, "__fileHook", fileHookSet, 1);
    vm.defFn(G, "__showPicker", showPickerFn, 1);
    vm.defFn(G, "__editHook", editHookSet, 1);
    vm.defFn(G, "__highlightHook", highlightHookSet, 1);
    vm.defFn(G, "__textRects", textRectsFn, 3);
    vm.defFn(G, "__lineMove", lineMoveFn, 3);
    vm.defFn(G, "__highlightsChanged", highlightsChangedFn, 1);
    vm.defFn(G, "__featureAllowed", featureAllowedFn, 1);
    vm.defFn(G, "__trustedEvent", trustedEventFn, 3);
    vm.defFn(G, "__trustEvent", trustEventFn, 1);
    vm.defFn(G, "__isEvent", isEventFn, 1);
    vm.defFn(G, "__designMode", designModeSet, 1);
    vm.defFn(G, "__fileBytes", fileBytesFn, 1);
    vm.defFn(G, "__fileState", fileStateFn, 2);
    vm.defFn(G, "__validity", validityFn, 2);
    vm.defFn(G, "__mediaPseudo", mediaPseudoFn, 2);
    vm.defFn(G, "__fontFace", fontFaceFn, 2);
    vm.defFn(G, "__registerProperty", registerPropertyFn, 4);
    vm.defFn(G, "__propertyRule", propertyRuleFn, 2);
    vm.defFn(G, "__topLayer", topLayerFn, 2);
    vm.defFn(G, "__animStyle", animStyleFn, 2);
    {
        JSObject* s = vm.newObject();
        const char* ops[] = {"get", "set", "data", "split", "merge"};
        for (int i = 0; i < 5; ++i) {
            JSNative* fn = vm.newNative(selectionOp, ops[i], 4);
            fn->data = Value::i32(i);
            vm.def(s, ops[i], V(fn), PF_ALL);
        }
        vm.def(G, "__selection", V(s), PF_ALL);
        JSObject* ts = vm.newObject();
        for (int i = 0; i < 2; ++i) {
            JSNative* fn = vm.newNative(textSelectionOp, ops[i], 4);
            fn->data = Value::i32(i);
            vm.def(ts, ops[i], V(fn), PF_ALL);
        }
        vm.def(G, "__textSelection", V(ts), PF_ALL);
    }
    {
        JSObject* s = vm.newObject();
        const char* ops[] = {"digest", "hmac", "aes", "pbkdf2", "ecGenerate", "ecSign", "ecVerify", "ecdh", "rsaGenerate", "rsaSign", "rsaVerify", "rsaOaep",
                             "ed25519Public", "ed25519Sign", "ed25519Verify", "x25519", "x25519Public"};
        for (int i = 0; i < 17; ++i) {
            JSNative* fn = vm.newNative(subtleOp, ops[i], 2);
            fn->data = Value::i32(i);
            vm.def(s, ops[i], V(fn), PF_ALL);
        }
        vm.def(G, "__subtle", V(s), PF_ALL);
        vm.defFn(G, "__compression", compressionFn, 3);
    }
    vm.defFn(G, "__elementsAt", elementsAtFn, 2);
    {
        JSObject* w = vm.newObject();
        vm.defFn(w, "create", workersCreate, 1);
        vm.defFn(w, "start", workersStart, 4);
        vm.defFn(w, "post", workersPost, 2);
        vm.defFn(w, "terminate", workersTerminate, 1);
        vm.defFn(w, "hooks", workersHooks, 1);
        vm.def(G, "__workers", V(w), PF_ALL);
    }
    if (workerParent) {
        JSObject* w = vm.newObject();
        vm.def(w, "name", vm.strv(utf8to16(workerName)), PF_ALL);
        vm.defFn(w, "post", workerScopePost, 1);
        vm.defFn(w, "close", workerScopeClose, 0);
        vm.defFn(w, "hooks", workerScopeHooks, 1);
        vm.def(G, "__workerScope", V(w), PF_ALL);
    }
    for (const char* n : {"PerformanceObserver"}) {  // exists so that feature checks pass; it never reports anything
        JSObject* p = vm.newObject();
        for (const char* m : {"observe", "unobserve", "disconnect"}) vm.defFn(p, m, noopFn, 1);
        vm.defFn(p, "takeRecords", emptyArrayFn, 0);
        domInterface(vm, n, observerCtor, 1, p)->data2 = V(p);
    }

    // ---- window
    // window and top are [LegacyUnforgeable] readonly attributes (HTML 7.2.2): getters that cannot be replaced,
    // so `var top = ...` in a page script leaves them as they are. self, parent and frames are [Replaceable].
    // [LegacyUnforgeable], so not configurable, except in a worker's host, which takes them away after its prelude
    vm.defineAccessor(G, PropKey::of(vm.atom("window")), V(vm.newNative(windowSelfFn, "window", 0)), Value::undef(), PF_E | (workerParent ? PF_C : 0));
    vm.defineAccessor(G, PropKey::of(vm.atom("top")), V(vm.newNative(windowTopFn, "top", 0)), Value::undef(), PF_E | (workerParent ? PF_C : 0));
    {
        JSObject* f = vm.newObject();
        const char* ops[] = {"self", "parent", "top", "children", "ofElement", "alive", "post", "navigate", "hook", "parentOf", "lengthOf",
                             "blankWindow", "childOf", "windowOf", "frameWindow", "frameDocument", "frameElement", "incumbent", "shared",
                             "open", "opener", "disown", "close"};
        for (int i = 0; i < 23; ++i) {
            JSNative* fn = vm.newNative(framesOp, ops[i], 1);
            fn->data = Value::i32(i);
            vm.def(f, ops[i], V(fn), PF_ALL);
        }
        vm.def(G, "__frames", V(f), PF_ALL);
        JSObject* ports = vm.newObject();
        const char* portOps[] = {"bridge", "claim", "post", "hook"};
        for (int i = 0; i < 4; ++i) {
            JSNative* fn = vm.newNative(portsOp, portOps[i], 1);
            fn->data = Value::i32(i);
            vm.def(ports, portOps[i], V(fn), PF_ALL);
        }
        vm.def(G, "__ports", V(ports), PF_ALL);
    }
    for (const char* n : {"self", "parent", "frames"}) vm.def(G, n, V(G), PF_W | PF_C | PF_E);
    {
        // event handler IDL attributes: GlobalEventHandlers on elements, the document and the window,
        // WindowEventHandlers on the window (and, forwarded to it, on <body>)
        static const char* const global[] = {
            "onabort", "onauxclick", "onbeforeinput", "onbeforematch", "onbeforetoggle", "onblur", "oncancel", "oncanplay", "oncanplaythrough",
            "onchange", "onclick", "onclose", "oncommand", "oncontextlost", "oncontextmenu", "oncontextrestored", "oncuechange",
            "ondblclick", "ondrag", "ondragend", "ondragenter", "ondragleave", "ondragover", "ondragstart", "ondrop",
            "ondurationchange", "onemptied", "onended", "onerror", "onfocus", "onformdata", "oninput", "oninvalid", "onkeydown",
            "onkeypress", "onkeyup", "onload", "onloadeddata", "onloadedmetadata", "onloadstart", "onmousedown", "onmouseenter",
            "onmouseleave", "onmousemove", "onmouseout", "onmouseover", "onmouseup", "onpause", "onplay", "onplaying",
            "onprogress", "onratechange", "onreset", "onresize", "onscroll", "onscrollend", "onsecuritypolicyviolation",
            "onseeked", "onseeking", "onselect", "onslotchange", "onstalled", "onsubmit", "onsuspend", "ontimeupdate", "ontoggle",
            "onvolumechange", "onwaiting", "onwheel", "onanimationstart", "onanimationend", "onanimationiteration",
            "onanimationcancel", "ontransitionrun", "ontransitionstart", "ontransitionend", "ontransitioncancel",
            "onpointerdown", "onpointerup", "onpointermove", "onpointerover", "onpointerout", "onpointerenter",
            "onpointerleave", "onpointercancel", "onpointerrawupdate", "ongotpointercapture", "onlostpointercapture",
            "onselectstart", "onselectionchange"};
        static const char* const window[] = {"onafterprint", "onbeforeprint", "onbeforeunload", "onhashchange",
                                             "onlanguagechange", "onmessage", "onmessageerror", "onoffline", "ononline",
                                             "onpagehide", "onpagereveal", "onpageshow", "onpageswap", "onpopstate",
                                             "onrejectionhandled", "onstorage", "onunhandledrejection", "onunload"};
        auto handler = [&](JSObject* o, const char* name) {
            std::string g = std::string("get ") + name, s = std::string("set ") + name;
            vm.defineAccessor(o, PropKey::of(vm.atom(name)), V(vm.newNative(handlerGet, g.c_str(), 0)), V(vm.newNative(handlerSet, s.c_str(), 1)),
                              PF_C | PF_E);
        };
        for (const char* n : global) {
            handler(htmlProto, n);
            handler(svg, n);
            handler(documentProto, n);
            handler(G, n);
        }
        for (const char* n : {"oncopy", "oncut", "onpaste"}) {  // (DocumentAndElementEventHandlers: no window's)
            handler(htmlProto, n);
            handler(svg, n);
            handler(documentProto, n);
        }
        for (const char* n : {"onfullscreenchange", "onfullscreenerror"}) {
            handler(elementProto, n);
            handler(documentProto, n);
        }
        for (const char* n : window) handler(G, n);
        handler(documentProto, "onreadystatechange");
        handler(documentProto, "onvisibilitychange");
    }
    vm.def(G, "document", wrap(docNode()), PF_C | PF_E);
    getter(G, "event", windowEventGet, windowEventSet);
    method(G, "setTimeout", setTimeoutFn, 2);
    method(G, "setInterval", setIntervalFn, 2);
    method(G, "requestAnimationFrame", requestAnimationFrameFn, 1);
    method(G, "requestIdleCallback", setTimeoutFn, 1);
    for (const char* n : {"clearTimeout", "clearInterval", "cancelAnimationFrame", "cancelIdleCallback"}) method(G, n, clearTimerFn, 1);
    method(G, "alert", alertFn, 1);
    method(G, "confirm", confirmFn, 1);
    method(G, "prompt", promptFn, 1);
    method(G, "getComputedStyle", getComputedStyle, 1);
    method(G, "scrollTo", scrollToFn, 2, 0);
    method(G, "scroll", scrollToFn, 2, 0);
    method(G, "scrollBy", scrollToFn, 2, 1);
    method(G, "btoa", btoaFn, 1);
    method(G, "atob", atobFn, 1);
    for (const char* n : {"focus", "blur", "stop", "print", "postMessage"}) method(G, n, noopFn, 0);
    getter(G, "innerWidth", viewportGet, nullptr, 0);
    getter(G, "innerHeight", viewportGet, nullptr, 1);
    getter(G, "outerWidth", geometryGet, nullptr, 2);
    getter(G, "outerHeight", geometryGet, nullptr, 3);
    getter(G, "screenX", geometryGet, nullptr, 0);
    getter(G, "screenLeft", geometryGet, nullptr, 0);
    getter(G, "screenY", geometryGet, nullptr, 1);
    getter(G, "screenTop", geometryGet, nullptr, 1);
    getter(G, "devicePixelRatio", geometryGet, nullptr, 4);
    getter(G, "scrollY", viewportGet, nullptr, 2);
    getter(G, "pageYOffset", viewportGet, nullptr, 2);
    getter(G, "scrollX", viewportGet, nullptr, 3);
    getter(G, "pageXOffset", viewportGet, nullptr, 3);
    vm.defineAccessor(G, PropKey::of(vm.atom("name")), V(vm.newNative(windowNameGet, "name", 0)), V(vm.newNative(windowNameSet, "name", 1)),
                      PF_C | PF_E);
    {  // a potentially trustworthy origin (Secure Contexts, 3.1): https, wss, file, and the loopback hosts
        Url u = Url::parse(url);
        std::string h = lower(u.host);
        bool loopback = h == "localhost" || (h.size() > 10 && h.compare(h.size() - 10, 10, ".localhost") == 0) || h.rfind("127.", 0) == 0 || h == "[::1]";
        bool secure = u.scheme == "https" || u.scheme == "wss" || u.scheme == "file" || ((u.scheme == "http" || u.scheme == "ws") && loopback);
        vm.def(G, "isSecureContext", Value::boolean(secure), PF_ALL);
        secureContext = secure;
    }
    vm.def(G, "__sandbox", Value::i32((int32_t)sandbox), PF_ALL);
    {
        std::string origin = client.documentOrigin();
        Url u = Url::parse(url);
        if (origin.empty()) origin = u.valid && u.special && !u.host.empty() ? u.origin() : "null";
        vm.def(G, "__origin", val8(origin), PF_ALL);
        originText = origin;
    }

    JSObject* perf = vm.newObject();
    vm.def(G, "performance", V(perf), PF_ALL);
    method(perf, "now", performanceNow, 0);
    {  // (on the Unix epoch's clock: HR Time 3, 4.?)
        double epoch = (double)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count() / 1000;
        vm.def(perf, "timeOrigin", Value::num(epoch - (now_ms() - startMs)), PF_ALL);
    }
    vm.defFn(G, "__navTimes", navTimesFn, 0);
    vm.defFn(G, "__userActivation", userActivationFn, 1);
    vm.defFn(G, "__resourceHook", resourceHookSet, 1);
    vm.defFn(G, "__paintHook", paintHookSet, 1);
    vm.defFn(G, "__mediaMatches", mediaMatchesFn, 1);
    vm.defFn(G, "__mediaSerialize", mediaSerializeFn, 1);
    vm.defFn(G, "__mediaHook", mediaHookSet, 1);
    vm.defFn(G, "__resizeHook", resizeHookSet, 1);
    vm.defFn(G, "__boxSizes", boxSizesFn, 1);
    vm.defFn(G, "__datasetProto", datasetProtoSet, 1);
    for (const char* n : {"mark", "measure", "clearMarks", "clearMeasures"}) method(perf, n, noopFn, 1);
    for (const char* n : {"getEntries", "getEntriesByName", "getEntriesByType"}) method(perf, n, emptyArrayFn, 1);

    float vw = 1280, vh = 720, sy = 0;
    client.viewport(vw, vh, sy);
    JSObject* screen = vm.newObject();
    vm.def(G, "screen", V(screen), PF_ALL);
    getter(screen, "width", geometryGet, nullptr, 5);
    getter(screen, "height", geometryGet, nullptr, 6);
    getter(screen, "availWidth", geometryGet, nullptr, 7);
    getter(screen, "availHeight", geometryGet, nullptr, 8);
    vm.def(screen, "colorDepth", Value::i32(24), PF_ALL);
    vm.def(screen, "pixelDepth", Value::i32(24), PF_ALL);

    JSObject* nav = vm.newObject();
    vm.def(G, "navigator", V(nav), PF_ALL);
    vm.def(nav, "userAgent", vm.strv("Mozilla/5.0 (Windows NT 10.0; Win64; x64) TinyBrowser/0.3"), PF_ALL);
    vm.def(nav, "appName", vm.strv("Netscape"), PF_ALL);
    vm.def(nav, "appVersion", vm.strv("5.0 (Windows)"), PF_ALL);
    vm.def(nav, "platform", vm.strv("Win32"), PF_ALL);
    vm.def(nav, "vendor", V(vm.a.empty), PF_ALL);
    vm.def(nav, "product", vm.strv("Gecko"), PF_ALL);
    vm.def(nav, "language", vm.strv("en-US"), PF_ALL);
    JSArray* langs = vm.newArray();
    langs->elems = {vm.strv("en-US"), vm.strv("en")};
    vm.def(nav, "languages", V(langs), PF_ALL);
    vm.def(nav, "cookieEnabled", Value::boolean(true), PF_ALL);
    vm.def(nav, "onLine", Value::boolean(true), PF_ALL);
    vm.def(nav, "hardwareConcurrency", Value::i32((int32_t)std::max(1u, std::thread::hardware_concurrency())), PF_ALL);
    vm.def(nav, "maxTouchPoints", Value::i32(0), PF_ALL);
    vm.def(nav, "doNotTrack", vm.strv("1"), PF_ALL);

    method(nav, "javaEnabled", confirmFn, 0)->fn = [](CallInfo&) { return Value::boolean(false); };

    // location: one object for window.location and document.location; assigning to either navigates
    JSObject* loc = vm.newObject();
    const char* parts[] = {"href", "protocol", "host", "hostname", "port", "pathname", "search", "hash", "origin"};
    for (int i = 0; i < 9; ++i) getter(loc, parts[i], locationGet, i == 0 || i >= 5 && i <= 7 ? locationSet : nullptr, i);
    method(loc, "assign", locationSet, 1, 0);
    method(loc, "replace", locationSet, 1, 0)->data2 = Value::i32(1);
    method(loc, "reload", locationReload, 0);
    method(loc, "toString", locationToString, 0);
    for (JSObject* o : {G, documentProto}) {
        JSNative* g = vm.newNative([](CallInfo& ci) { return ci.callee->data; }, "location", 0);
        g->data = V(loc);
        JSNative* s = vm.newNative(locationSet, "location", 1);
        s->data = Value::i32(0);
        s->data2 = Value::i32(0);
        vm.defineAccessor(o, PropKey::of(vm.atom("location")), V(g), V(s), PF_C | PF_E);
    }

    JSObject* historyProto = vm.newObject();
    domInterface(vm, "History", illegalCtor, 0, historyProto);
    historyObject = vm.newObject();
    historyObject->proto = historyProto;
    vm.def(G, "history", V(historyObject), PF_ALL);
    session.push_back(newEntry(url, Value::null()));
    {
        JSObject* nav = vm.newObject();
        vm.defFn(nav, "entries", navEntries, 0);
        vm.defFn(nav, "index", navIndex, 0);
        vm.defFn(nav, "canRewrite", navCanRewrite, 1);
        vm.defFn(nav, "commit", navCommit, 3);
        vm.defFn(nav, "setState", navSetState, 1);
        vm.defFn(nav, "traverse", navTraverse, 1);
        vm.defFn(nav, "go", navGo, 2);
        vm.defFn(nav, "reload", navReload, 0);
        vm.defFn(nav, "hooks", navHooksSet, 1);
        vm.def(G, "__navigation", V(nav), PF_ALL);
    }
    getter(historyProto, "length", historyGet, nullptr, 0);
    getter(historyProto, "state", historyGet, nullptr, 1);
    getter(historyProto, "scrollRestoration", historyGet, historySetScrollRestoration, 2);
    method(historyProto, "pushState", historyPushState, 2, 0);
    method(historyProto, "replaceState", historyPushState, 2, 1);
    method(historyProto, "go", historyGo, 0, 0);
    method(historyProto, "back", historyGo, 0, -1);
    method(historyProto, "forward", historyGo, 0, 1);

    storageProto = vm.newObject();
    domInterface(vm, "Storage", illegalCtor, 0, storageProto);
    const char* stOps[] = {"getItem", "setItem", "removeItem", "clear", "key"};
    for (int i = 0; i < 5; ++i) method(storageProto, stOps[i], storageOp, 1, i);
    getter(storageProto, "length", storageOp, nullptr, 5);
    struct {
        const char* name;
        bool local;
    } stores[] = {{"localStorage", true}, {"sessionStorage", false}};
    for (auto& s : stores) {
        auto& area = s.local ? localArea : sessionArea;
        area = client.storageArea(s.local);
        if (!area) area = std::make_shared<StorageArea>();
        JSHost* h = vm.alloc<JSHost>();
        h->hostKind = HK_Storage;
        h->ptr = area.get();
        (s.local ? localObj : sessionObj) = V(h);
        h->proto = storageProto;
        h->hooks = &kStorageHooks;
        if (sandbox & SB_Origin) {  // an opaque origin has no storage (HTML 12.2.3): reading the attribute throws
            JSNative* g = vm.newNative([](CallInfo& ci) -> Value {
                throwDom(I(ci.vm), "SecurityError", ("Failed to read the '" + str8(ci.vm, ci.callee->data) +
                                                     "' property from 'Window': The document is sandboxed and lacks the 'allow-same-origin' flag.").c_str());
            }, s.name, 0);
            g->data = vm.strv(utf8to16(s.name));
            vm.defineAccessor(G, PropKey::of(vm.atom(s.name)), V(g), Value::undef(), PF_C | PF_E);
        } else
            vm.def(G, s.name, V(h), PF_ALL);
    }

    // What only nodes with children have (DOM 4.2.6 ParentNode, and the lookups of documents and elements) was
    // registered on Node.prototype above. Text and comment nodes must not have it: pages tell the kinds of node
    // apart by asking for querySelectorAll.
    enum { OnElement = 1, OnDocument = 2, OnFragment = 4, OnCharData = 8, Parent = OnElement | OnDocument | OnFragment, Child = OnElement | OnCharData };
    struct {
        const char* name;
        int on;
    } notOnNode[] = {{"querySelector", Parent},         {"querySelectorAll", Parent},     {"children", Parent},
                     {"childElementCount", Parent},     {"firstElementChild", Parent},    {"lastElementChild", Parent},
                     {"append", Parent},                {"prepend", Parent},              {"replaceChildren", Parent},
                     {"getElementById", OnDocument | OnFragment}, {"getElementsByTagName", OnElement | OnDocument},
                     {"getElementsByTagNameNS", OnElement | OnDocument},
                     {"getElementsByClassName", OnElement | OnDocument}, {"before", Child}, {"after", Child}, {"replaceWith", Child},
                     {"remove", Child}, {"nextElementSibling", Child}, {"previousElementSibling", Child}};
    for (auto& m : notOnNode) {
        PropKey key = PropKey::of(vm.atom(m.name));
        PropDesc d;
        if (!vm.getOwnDesc(nodeProto, key, d)) continue;
        if (m.on & OnElement) vm.defineOwnDesc(elementProto, key, d);
        if (m.on & OnDocument) vm.defineOwnDesc(documentProto, key, d);
        if (m.on & OnFragment) vm.defineOwnDesc(fragmentProto, key, d);
        if (m.on & OnCharData) vm.defineOwnDesc(charDataProto, key, d);
        vm.del(nodeProto, key);
    }

    net->wake = client.threadWake();
    vm.defFn(G, "__netSync", netSyncFn, 5);
    vm.defFn(G, "__netAbort", netAbortFn, 1);
    vm.defFn(G, "__netStream", netStreamFn, 6);
    vm.defFn(G, "__treeVersion", treeVersionFn, 0);
    vm.defFn(G, "__specialNode", specialNodeFn, 3);
    vm.defFn(G, "__cssBlock", cssBlockFn, 3);
    vm.defFn(G, "__cssAnims", cssAnimsFn, 2);
    vm.defFn(G, "__cssAnimOp", cssAnimOpFn, 4);
    vm.defFn(G, "__rangeHook", rangeHookFn, 2);
    vm.defFn(G, "__url", urlParse, 2);
    vm.defFn(G, "__urlSet", urlSet, 3);
    vm.defFn(G, "__reportError", reportErrorFn, 1);
    vm.defFn(G, "__printError", reportErrorFn, 1)->data = Value::i32(1);
    vm.defFn(G, "__errorEvent", errorEventFn, 4);
    vm.defFn(G, "__ceHook", ceHookSet, 1);
    vm.defFn(G, "__ceState", ceStateFn, 2);
    vm.defFn(G, "__ceObserved", ceObservedFn, 2);
    vm.defFn(G, "__upgradeCandidates", upgradeCandidatesFn, 2);
    vm.defFn(G, "__isConstructor", isConstructorFn, 1);
    vm.defFn(G, "__scrollTop", scrollTopFn, 2)->data = Value::i32(0);
    vm.defFn(G, "__scrollLeft", scrollTopFn, 2)->data = Value::i32(1);
    vm.defFn(G, "__cssSupports", cssSupportsFn, 1);
    vm.defFn(G, "__domException", domExceptionSet, 1);
    webgl_install(vm, G, canvases);
    canvas2d_install(vm, G, canvases);
    media_install(vm, G, canvases, client.audible());
    webaudio_install(vm, G, canvases.threadWake(), client.audible());
    try {
        vm.eval(utf8to16(kScriptPrelude), "browser:prelude");
        cloneFn = vm.get(V(G), "structuredClone");
        webidlEnumerable(vm);
    } catch (JSThrow&) {
        reportError();
    }
    pageScripts = vm.get(V(G), "__pageScripts");
    vm.del(G, PropKey::of(vm.atom("__pageScripts")));
}

// WebIDL 3.7.6, 3.7.7 and 3.13: what an interface defines is enumerable (its operations and attributes, on its
// prototype, on itself when static, on the window, and a namespace's), but for an interface prototype object's
// constructor; interface objects, legacy factory functions and namespaces are not, on the window. The prelude's
// classes make theirs as the language does, not enumerable, and some go on the window by assignment: once it has
// run, they get here the attributes WebIDL gives them. The language's own globals (ECMA-262 19 and Annex B, ECMA-402)
// and WebAssembly's are left as they are, as are the names starting with "_" (the prelude's own).
void webidlEnumerable(Vm& vm) {
    static const std::unordered_set<std::u16string_view> language = {
        u"globalThis", u"Infinity", u"NaN", u"undefined", u"eval", u"isFinite", u"isNaN", u"parseFloat", u"parseInt", u"decodeURI",
        u"decodeURIComponent", u"encodeURI", u"encodeURIComponent", u"escape", u"unescape", u"AggregateError", u"Array", u"ArrayBuffer",
        u"AsyncDisposableStack", u"BigInt", u"BigInt64Array", u"BigUint64Array", u"Boolean", u"DataView", u"Date", u"DisposableStack",
        u"Error", u"EvalError", u"FinalizationRegistry", u"Float16Array", u"Float32Array", u"Float64Array", u"Function", u"Int8Array",
        u"Int16Array", u"Int32Array", u"Iterator", u"Map", u"Number", u"Object", u"Promise", u"Proxy", u"RangeError", u"ReferenceError",
        u"RegExp", u"Set", u"SharedArrayBuffer", u"String", u"SuppressedError", u"Symbol", u"SyntaxError", u"TypeError", u"Uint8Array",
        u"Uint8ClampedArray", u"Uint16Array", u"Uint32Array", u"URIError", u"WeakMap", u"WeakRef", u"WeakSet", u"Atomics", u"JSON",
        u"Math", u"Reflect", u"Intl", u"WebAssembly"};
    auto capitalized = [](std::u16string_view s) { return !s.empty() && s[0] >= u'A' && s[0] <= u'Z'; };
    auto enumerate = [](JSObject* o, std::initializer_list<std::u16string_view> skip) {
        for (Prop& p : o->props) {
            if (p.key.isHole() || !p.key.isString() || !(p.flags & PF_C) || (p.flags & PF_LAZY)) continue;
            std::u16string_view n = p.key.str()->s;
            if (!n.empty() && n[0] != u'_' && std::find(skip.begin(), skip.end(), n) == skip.end()) p.flags |= PF_E;
        }
    };
    std::unordered_set<JSObject*> done;
    std::vector<Value> names;  // (taken first: reading a value may add properties, which moves them)
    RootScope keep(vm, names);
    for (Prop& p : vm.global->props) {
        if (p.key.isHole() || !p.key.isString() || !(p.flags & PF_C) || (p.flags & PF_LAZY)) continue;
        std::u16string_view n = p.key.str()->s;
        if (!n.empty() && n[0] != u'_' && !language.count(n)) names.push_back(V(p.key.str()));
    }
    for (Value name : names) {
        PropKey key = PropKey::of(name.asCell());
        Prop* p = vm.global->find(key);
        if (!p) continue;
        Value v = (p->flags & PF_ACC) ? Value::undef() : p->val;
        bool isInterface = false, isNamespace = false;
        if (vm.isCallable(v)) {  // (an interface object, a legacy factory function or an alias of one: a capitalized name)
            Value name = vm.get(v, "name");
            isInterface = name.isString() && capitalized(vm.toStr16(name));
        } else if (v.isObject()) {
            std::u16string_view n = key.str()->s;
            isNamespace = capitalized(n) || n == u"console";
        }
        p = vm.global->find(key);
        if (isInterface || isNamespace) p->flags &= ~PF_E;
        else p->flags |= PF_E;
        if ((!isInterface && !isNamespace) || !done.insert(v.asObject()).second) continue;
        enumerate(v.asObject(), {u"length", u"name", u"prototype", u"arguments", u"caller"});
        Value proto = isInterface ? vm.get(v, "prototype") : Value::undef();
        if (proto.isObject()) enumerate(proto.asObject(), {u"constructor"});
    }
}

// ---------------------------------------------------------------------------- public interface
ScriptHost::ScriptHost(Document& doc, const std::string& url, Client& client) : impl_(std::make_unique<Impl>(doc, url, client)) { impl_->setup(); }
ScriptHost::ScriptHost(Document& doc, const std::string& url, Client& client, ScriptHost& sameOrigin)
    : impl_(std::make_unique<Impl>(doc, url, client, &sameOrigin.impl_->vm)) {
    impl_->setup();
}
ScriptHost::ScriptHost(Document& doc, const std::string& url, Client& client, const WorkerLink& worker) : impl_(std::make_unique<Impl>(doc, url, client)) {
    impl_->workerParent = worker.parent;
    impl_->workerId = worker.id;
    impl_->workerName = worker.name;
    impl_->setup();
}
bool ScriptHost::scriptsPending() const { return impl_->loadPending; }
void ScriptHost::storageEvent(bool local, const std::u16string* key, const std::u16string* oldValue, const std::u16string* newValue, const std::string& url) {
    Impl& im = *impl_;
    if (im.dead) return;
    RealmScope realmScope(im.vm, im.realm, true);
    Entry entry(im);
    Vm& vm = im.vm;
    Value ev = im.makeEvent("storage", false, false);
    JSObject* e = ev.asObject();
    if (auto it = im.eventProtos.find("StorageEvent"); it != im.eventProtos.end()) e->proto = it->second;
    auto str = [&](const std::u16string* s) { return s ? vm.strv(*s) : Value::null(); };
    vm.def(e, "key", str(key), PF_ALL);
    vm.def(e, "oldValue", str(oldValue), PF_ALL);
    vm.def(e, "newValue", str(newValue), PF_ALL);
    vm.def(e, "url", im.val8(url), PF_ALL);
    vm.def(e, "storageArea", local ? im.localObj : im.sessionObj, PF_ALL);
    try {
        im.fire(nullptr, ev);
    } catch (JSThrow&) {
        im.reportError();
    }
}
void ScriptHost::visibilityChanged() {
    if (impl_->dead) return;
    dispatch(impl_->docNode(), "visibilitychange", true, false);
}
bool ScriptHost::objectURL(const std::string& url, std::string& bytes, std::string& type) {
    Impl& im = *impl_;
    if (im.dead || !im.vm.isCallable(im.blobHook)) return false;
    RealmScope realmScope(im.vm, im.realm, true);
    Value found;
    try {
        Value arg = im.val8(url);
        found = im.vm.call(im.blobHook, Value::undef(), &arg, 1);
    } catch (JSThrow&) {
        return false;
    }
    if (!found.isObject() || found.asObject()->cls != Cls::Array) return false;
    JSArray* a = (JSArray*)found.asObject();
    if (a->elems.size() < 2) return false;
    std::vector<uint8_t> b = bytesArg(a->elems[0]);
    bytes.assign(b.begin(), b.end());
    type = str8(im.vm, a->elems[1]);
    return true;
}
bool ScriptHost::loadOutstanding() const { return !impl_->dead && (impl_->loadPending || impl_->loadDue || impl_->windowLoadDue); }
void ScriptHost::workerMessage(const std::string& data) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !im.vm.isCallable(im.workerHook)) return;
    Entry entry(im);
    Value arg = im.vm.strv(utf8to16(data));
    try {
        im.vm.call(im.workerHook, Value::undef(), &arg, 1);
    } catch (JSThrow&) {
        im.reportError();
    }
}
ScriptHost::~ScriptHost() {
    for (auto& [id, ends] : g_ports)  // its ends of entangled ports are held by nothing now
        for (auto& e : ends)
            if (e.owner == impl_.get()) e.owner = nullptr;
    Impl& im = *impl_;
    {
        RealmScope inRealm(im.vm, im.realm, true);
        webgl_release(im.vm);  // what this window's canvases and players hold (their registries are per realm)
        canvas2d_release(im.vm);
        media_release(im.vm);
        webaudio_release(im.vm);
    }
    if (!im.ownedVm) {
        // a realm in another page's engine: its window outlives it there, without a document, and what it keeps goes
        im.vm.rootTracers[im.tracerIndex] = nullptr;
        RealmFields& fields = im.vm.fieldsOf(im.realm);
        fields.hostData = nullptr;
        fields.detached = true;
        for (auto& [node, wrapper] : im.wrappers) wrapper->ptr = nullptr;
    }
    std::lock_guard<std::mutex> lk(impl_->net->mu);
    impl_->net->alive = false;  // results still on their way are dropped
}

// Time the browser spent for a script (styling and layout it asked for) is not counted against it; but a task stops
// four times its limit after it began whatever it spent the time on, so that a loop forcing layout again and again ends
void ScriptHost::hostTime(uint64_t ms) {
    Impl& im = *impl_;
    uint64_t deadline = im.vm.deadlineTick;
    if (deadline) im.vm.deadlineTick = std::max(deadline, std::min(deadline + ms, im.vm.taskStart + 4 * scriptTimeLimit()));
}

bool ScriptHost::busy() const {
    if (impl_->dead) return false;
    if (impl_->loadPending || impl_->loadDue || impl_->windowLoadDue) return true;
    if (impl_->net->inflight.load() > 0) return true;
    std::lock_guard<std::mutex> lk(impl_->net->mu);
    return !impl_->net->done.empty() || !impl_->net->pieces.empty();
}

bool ScriptHost::stopped() const { return impl_->dead; }
bool ScriptHost::running() const { return impl_->vm.taskDepth > 0; }
void ScriptHost::toggleDetails(Node* details) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead) return;
    Entry entry(im);
    std::string empty;
    try {
        im.withReactions([&] { im.changeAttribute(details, "open", details->attr("open") ? nullptr : &empty); });
    } catch (JSThrow&) {
        im.reportError();
    }
}
void ScriptHost::exitFullscreen() {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !im.vm.isCallable(im.fullscreenHook)) return;
    Entry entry(im);
    Value arg = im.vm.strv("exit");
    try {
        im.vm.call(im.fullscreenHook, Value::undef(), &arg, 1);
    } catch (JSThrow&) {
        im.reportError();
    }
}
std::vector<std::pair<const Node*, std::shared_ptr<const std::string>>> ScriptHost::adoptedStyles() const {
    std::vector<std::pair<const Node*, std::shared_ptr<const std::string>>> out;
    for (auto& [root, list] : impl_->adopted)
        for (auto& css : list) out.push_back({root->isShadowRoot() ? root : nullptr, css});
    return out;
}

const std::string* ScriptHost::sheetEdit(const Node* owner, const std::string& source) const {
    auto it = impl_->sheetEdits.find(owner);
    return it != impl_->sheetEdits.end() && it->second.first == source ? &it->second.second : nullptr;
}

void ScriptHost::runScripts(const std::vector<ScriptSource>& scripts) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    for (auto& s : scripts)
        if (s.node) im.startedScripts.insert(s.node);
    // First the scripts that run while the document is being parsed, in document order.
    for (auto& s : scripts) {
        if (im.dead) break;
        if (s.deferred) {
            im.deferred.push_back(s);
            continue;
        }
        Entry entry(im);
        if (s.kind == ScriptSource::ImportMap) {
            im.registerImportMap(s.code);
            continue;
        }
        // (what it writes goes right after it, and the scripts in that run, before the next: HTML 8.4.3)
        im.writingScript = s.node;
        im.runCode(s.node, s.code, s.url, s.line, s.column, s.muted);
        im.writingScript = nullptr;
        if (im.writeParser && !im.writeParserOpened) {
            im.parserScriptNesting = 0;
            if (im.blockingScript) im.runBlockingScripts();
            im.pumpParser(false);
            im.writeParser.reset();
            im.blockingScript = nullptr;
        }
    }
    im.readyState = "interactive";  // the document is parsed; deferred scripts see this state
    im.timeNow(0);
    dispatch(im.docNode(), "readystatechange", false, false);
    if (im.deferred.empty() || im.dead || !im.pageScripts.isObject()) {
        fireLoadEvents();
        return;
    }
    // Then defer scripts and modules. Modules load in the background, so the prelude runs this list and calls
    // back when it is through; DOMContentLoaded and load are fired after that.
    im.loadPending = true;
    Entry entry(im);
    Vm& vm = im.vm;
    JSArray* items = vm.newArray();
    for (size_t i = 0; i < im.deferred.size(); ++i) {
        const ScriptSource& s = im.deferred[i];
        bool module = s.kind == ScriptSource::Module;
        JSArray* it = vm.newArray();
        items->elems.push_back(V(it));
        it->elems.push_back(Value::boolean(module));
        it->elems.push_back(im.wrap(s.node));
        it->elems.push_back(module && s.external ? val8(vm, s.url) : Value::null());
        it->elems.push_back(module && !s.external ? val8(vm, s.code) : Value::null());
        JSNative* run = nullptr;
        if (!module) {
            run = vm.newNative(deferredRun, "", 0);
            run->data = Value::i32((int32_t)i);
        }
        it->elems.push_back(run ? V(run) : Value::null());
        it->elems.push_back(Value::boolean(s.async));
    }
    Value args[2] = {V(items), V(vm.newNative(deferredDone, "", 0))};
    im.callPage("deferred", args, 2);
}

// An event at the window whose target is the document (the legacy target override flag): load and unload, and a
// page transition event (HTML 7.4.?: bubbles, cancelable, and persisted false, as no document is kept here)
static void windowEvent(Impl& im, const char* type, bool pageTransition) {
    if (im.dead) return;
    Entry entry(im);
    Value ev = im.makeEvent(type, pageTransition, pageTransition);
    if (pageTransition) im.vm.def(ev.asObject(), "persisted", Value::boolean(false), PF_ALL);
    try {
        im.fire(nullptr, ev, true);
    } catch (JSThrow&) {
        im.reportError();
    }
}
// The end of parsing (HTML 13.2.7): DOMContentLoaded now, then the window's load event once nothing delays it
void ScriptHost::fireLoadEvents() {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    im.loadPending = im.loadDue = false;
    im.timeNow(1);
    dispatch(im.docNode(), "DOMContentLoaded", true, false);
    im.timeNow(2);
    im.windowLoadDue = true;
    if (!im.dead && !im.client.loadBlocked()) finishLoad();
}
void ScriptHost::finishLoad() {
    Impl& im = *impl_;
    im.windowLoadDue = false;
    im.readyState = "complete";
    im.timeNow(3);
    dispatch(im.docNode(), "readystatechange", false, false);
    im.timeNow(4);
    windowEvent(im, "load", false);
    im.timeNow(5);
    im.pageShowing = true;
    windowEvent(im, "pageshow", true);
}
void ScriptHost::resourcesFetched(const std::vector<NetEntry>& entries) {
    Impl& im = *impl_;
    if (im.dead) return;
    RealmScope realmScope(im.vm, im.realm, true);
    for (const NetEntry& e : entries) im.reportResource(e);
}
int ScriptHost::paintsToReport() {
    Impl& im = *impl_;
    return im.dead || !im.vm.isCallable(im.paintHook) ? 0 : 3 & ~im.reportedPaints;
}
void ScriptHost::markPaintTiming(double paintMs, double contentfulMs) {
    Impl& im = *impl_;
    if (im.dead || !im.vm.isCallable(im.paintHook)) return;
    RealmScope realmScope(im.vm, im.realm, true);
    for (int which : {1, 2}) {
        double at = which == 1 ? paintMs : contentfulMs;  // (the rendering update's end time: no presentation time is known)
        if (at < 0 || (im.reportedPaints & which)) continue;
        im.reportedPaints |= which;
        Value args[] = {val8(im.vm, which == 1 ? "first-paint" : "first-contentful-paint"), Value::num(std::max(0.0, at - im.startMs))};
        try {
            im.vm.call(im.paintHook, Value::undef(), args, 2);
        } catch (JSThrow&) {
            im.reportError();
        }
    }
}
bool ScriptHost::evaluateMediaQueries() {
    Impl& im = *impl_;
    if (im.dead || !im.vm.isCallable(im.mediaHook)) return false;
    float w, h, sy;
    im.client.viewport(w, h, sy);
    if (w == im.mediaSeenW && h == im.mediaSeenH) return false;
    im.mediaSeenW = w, im.mediaSeenH = h;
    RealmScope realmScope(im.vm, im.realm, true);
    Entry entry(im);
    try {
        im.vm.call(im.mediaHook, Value::undef(), nullptr, 0);
    } catch (JSThrow&) {
        im.reportError();
    }
    return true;
}
// The resize observer steps of updating the rendering (HTML 8.1.7.3), where a ResizeObserver observes something; true
// when they called a script
bool ScriptHost::resizeObservations() {
    Impl& im = *impl_;
    if (im.dead || !im.vm.isCallable(im.resizeHook)) return false;
    RealmScope realmScope(im.vm, im.realm, true);
    Entry entry(im);
    try {
        return im.vm.toBool(im.vm.call(im.resizeHook, Value::undef(), nullptr, 0));
    } catch (JSThrow&) {
        im.reportError();
    }
    return true;
}
bool ScriptHost::canvasHasContext(Node* canvas) {
    Impl& im = *impl_;
    if (im.dead) return false;
    RealmScope realmScope(im.vm, im.realm, true);
    return canvas2d_has_context(im.vm, canvas) || webgl_has_context(im.vm, canvas);
}
void ScriptHost::unload(double& start, double& end) {
    Impl& im = *impl_;
    start = end = now_ms();
    if (im.dead) return;
    RealmScope realmScope(im.vm, im.realm, true);
    im.terminating++;
    if (im.pageShowing) {
        im.pageShowing = false;
        windowEvent(im, "pagehide", true);
        bool wasVisible = !im.unloadHidden && im.client.documentVisible();
        im.unloadHidden = true;
        if (wasVisible) dispatch(im.docNode(), "visibilitychange", true, false);
    }
    start = now_ms();
    windowEvent(im, "unload", false);
    end = now_ms();
    im.terminating--;
}
bool ScriptHost::beforeUnload() {
    Impl& im = *impl_;
    if (im.dead) return false;
    Entry entry(im);
    Vm& vm = im.vm;
    im.terminating++;
    Value ev = im.makeEvent("beforeunload", false, true);  // (at the window, its target: no legacy target override)
    bool asks = false;
    try {
        bool canceled = !im.fire(nullptr, ev);
        asks = canceled || !vm.toStr16(vm.get(ev, "returnValue")).empty();
    } catch (JSThrow&) {
        im.reportError();
    }
    im.terminating--;
    return asks;
}

bool ScriptHost::dispatch(Node* target, const std::string& type, bool bubbles, bool cancelable) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead) return true;
    Entry entry(im);
    try {
        return im.fire(target, im.makeEvent(type, bubbles, cancelable));
    } catch (JSThrow&) {
        im.reportError();
        return true;
    }
}

std::vector<ScriptHost::HighlightRange> ScriptHost::highlightRanges() {
    std::vector<HighlightRange> out;
    Impl& im = *impl_;
    if (im.dead || !im.anyHighlights || !im.vm.isCallable(im.highlightHook)) return out;
    // (read while painting: not a task, so no microtasks run after it; its own short deadline)
    RealmScope realmScope(im.vm, im.realm, true);
    bool ownDeadline = im.vm.taskDepth == 0;  // (inside a script's task, that task's limit stands)
    if (ownDeadline) im.vm.deadlineTick = GetTickCount64() + 1000;
    try {
        Value list = im.vm.call(im.highlightHook, Value::undef(), nullptr, 0);
        uint32_t n = (uint32_t)im.vm.toNumber(im.vm.get(list, "length"));
        for (uint32_t i = 0; i + 5 < n; i += 6) {
            auto at = [&](uint32_t k) { return im.vm.get(list, js::PropKey::index(i + k)); };
            HighlightRange r;
            r.name = str8(im.vm, at(0));
            r.priority = im.vm.toInt32(at(1));
            r.start = toNode(at(2)), r.startOffset = (uint32_t)im.vm.toNumber(at(3));
            r.end = toNode(at(4)), r.endOffset = (uint32_t)im.vm.toNumber(at(5));
            if (r.start && r.end) out.push_back(std::move(r));
        }
    } catch (JSThrow&) {
        im.reportError();
    }
    if (ownDeadline) im.vm.deadlineTick = 0;
    return out;
}

bool ScriptHost::editAction(const std::string& kind, const std::string& data, std::optional<std::string>* result, const std::string* extra,
                            std::string* resultExtra, Node* control) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !im.vm.isCallable(im.editHook)) return false;
    Entry entry(im);
    try {
        Value args[4] = {val8(im.vm, kind), val8(im.vm, data), extra ? val8(im.vm, *extra) : Value::undef(), control ? im.wrap(control) : Value::undef()};
        Value r = im.vm.call(im.editHook, Value::undef(), args, 4);
        if (r.isString() && result) {
            *result = str8(im.vm, r);
            return true;
        }
        if (r.isObject() && result) {  // ([text, markup])
            *result = str8(im.vm, im.vm.get(r, PropKey::index(0)));
            if (resultExtra) *resultExtra = str8(im.vm, im.vm.get(r, PropKey::index(1)));
            return true;
        }
        return im.vm.toBool(r);
    } catch (JSThrow&) {
        im.reportError();
        return true;
    }
}

bool ScriptHost::keyEvent(Node* target, const std::string& type, const KeyInfo& k) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !target) return true;
    Entry entry(im);
    Vm& vm = im.vm;
    Value ev = im.makeEvent(type, true, true);
    JSObject* e = ev.asObject();
    vm.def(e, "key", val8(vm, k.key), PF_ALL);
    vm.def(e, "code", val8(vm, k.code), PF_ALL);
    // (the legacy numbers: keydown and keyup's virtual key, keypress's character)
    vm.def(e, "keyCode", Value::i32(type == "keypress" ? k.charCode : k.keyCode), PF_ALL);
    vm.def(e, "charCode", Value::i32(type == "keypress" ? k.charCode : 0), PF_ALL);
    vm.def(e, "which", Value::i32(type == "keypress" ? k.charCode : k.keyCode), PF_ALL);
    vm.def(e, "location", Value::i32(k.location), PF_ALL);
    vm.def(e, "repeat", Value::boolean(k.repeat), PF_ALL);
    vm.def(e, "isComposing", Value::boolean(false), PF_ALL);
    vm.def(e, "ctrlKey", Value::boolean(k.ctrl), PF_ALL);
    vm.def(e, "shiftKey", Value::boolean(k.shift), PF_ALL);
    vm.def(e, "altKey", Value::boolean(k.alt), PF_ALL);
    vm.def(e, "metaKey", Value::boolean(k.meta), PF_ALL);
    vm.def(e, "view", V(vm.global), PF_ALL);
    vm.def(e, "detail", Value::i32(0), PF_ALL);
    try {
        return im.fire(target, ev);
    } catch (JSThrow&) {
        im.reportError();
        return true;
    }
}

bool ScriptHost::inputEvent(Node* target, const std::string& type, const std::string& inputType, const std::string* data) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !target) return true;
    Entry entry(im);
    Vm& vm = im.vm;
    Value ev = im.makeEvent(type, true, type == "beforeinput");
    JSObject* e = ev.asObject();
    vm.def(e, "inputType", val8(vm, inputType), PF_ALL);
    vm.def(e, "data", data ? val8(vm, *data) : Value::null(), PF_ALL);
    vm.def(e, "isComposing", Value::boolean(false), PF_ALL);
    vm.def(e, "dataTransfer", Value::null(), PF_ALL);
    vm.def(e, "view", V(vm.global), PF_ALL);
    vm.def(e, "detail", Value::i32(0), PF_ALL);
    try {
        return im.fire(target, ev);
    } catch (JSThrow&) {
        im.reportError();
        return true;
    }
}

// A pointer event with pointer capture (Pointer Events 3, 10): the pending capture target becomes the target, with
// gotpointercapture and lostpointercapture, before each pointer event; while there is one, pointer and compatibility
// mouse events go to it and the boundary events of other elements do not go out; after pointerup (and its mouseup:
// "#release") it is released, and the boundary events held back meanwhile go out
bool ScriptHost::pointerEvent(Node* target, const std::string& type, const PointerInfo& p) {
    Impl& im = *impl_;
    if (im.dead || !target) return true;
    RealmScope realmScope(im.vm, im.realm, true);
    bool pointer = type.rfind("pointer", 0) == 0, mouse = type.rfind("mouse", 0) == 0;
    auto process = [&]() {
        Node* pending = im.capturePending.isObject() ? toNode(im.capturePending) : nullptr;
        if (pending && !im.connected(pending)) im.capturePending = Value::undef(), pending = nullptr;
        Node* now = im.captureNow.isObject() ? toNode(im.captureNow) : nullptr;
        if (pending == now) return;
        if (now) {
            im.captureNow = Value::undef();
            pointerEventAt(im.connected(now) ? now : im.doc.root.get(), "lostpointercapture", p);
        }
        if (pending) {
            im.captureNow = im.capturePending;
            pointerEventAt(pending, "gotpointercapture", p);
        }
    };
    if (pointer) {
        im.pointerButtons = p.buttons;
        process();
    }
    Node* cap = im.captureNow.isObject() ? toNode(im.captureNow) : nullptr;
    if (type == "#release" || type == "pointercancel") {  // (implicit release: Pointer Events 3, 10.3)
        bool go = type == "#release" || pointerEventAt(cap ? cap : target, type, p);
        im.capturePending = Value::undef();
        process();
        Node* hovered = im.captureHover.isObject() ? toNode(im.captureHover) : nullptr;
        im.captureHover = Value::undef();
        if (cap && hovered && hovered != cap && im.connected(hovered)) {
            for (const char* t : {"pointerout", "pointerleave"}) pointerEventAt(cap, t, p);
            for (const char* t : {"pointerover", "pointerenter"}) pointerEventAt(hovered, t, p);
            for (const char* t : {"mouseout", "mouseleave"}) pointerEventAt(cap, t, p);
            for (const char* t : {"mouseover", "mouseenter"}) pointerEventAt(hovered, t, p);
        }
        return go;
    }
    if (cap && (pointer || mouse)) {
        bool boundary = type.find("over") != std::string::npos || type.find("out") != std::string::npos ||
                        type.find("enter") != std::string::npos || type.find("leave") != std::string::npos;
        if (boundary && target != cap) {
            if (type == "pointerover") im.captureHover = im.wrap(target);
            return true;
        }
        if (boundary && type == "pointerover") im.captureHover = Value::undef();
        target = cap;
    }
    return pointerEventAt(target, type, p);
}
JSFN(pointerCaptureFn) {  // data: 0 setPointerCapture, 1 releasePointerCapture, 2 hasPointerCapture (Pointer Events 3, 10.1)
    Impl& im = I(ci.vm);
    Node* el = thisElem(ci);
    int op = ci.callee->data.asInt();
    bool known = ci.vm.toInt32(ci.arg(0)) == 1 && ci.arg(0).isNumber();  // (the mouse, the one pointer here)
    if (op == 2) return Value::boolean(known && im.capturePending.isObject() && toNode(im.capturePending) == el);
    const char* name = op == 0 ? "setPointerCapture" : "releasePointerCapture";
    if (!known) throwDom(im, "NotFoundError", ("Failed to execute '" + std::string(name) + "' on 'Element': No active pointer with the given id is found.").c_str());
    if (op == 0) {
        if (!im.connected(el)) throwDom(im, "InvalidStateError", "Failed to execute 'setPointerCapture' on 'Element': InvalidStateError");
        if (im.pointerButtons) im.capturePending = im.wrap(el);  // (only while a button is pressed)
    } else if (im.capturePending.isObject() && toNode(im.capturePending) == el) {
        im.capturePending = Value::undef();
    }
    return Value::undef();
}
bool ScriptHost::pointerEventAt(Node* target, const std::string& type, const PointerInfo& p) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !target) return true;
    Entry entry(im);
    Vm& vm = im.vm;
    // enter and leave neither bubble nor can be cancelled; the rest do both
    bool crossing = type == "pointerenter" || type == "pointerleave" || type == "mouseenter" || type == "mouseleave";
    Value ev = im.makeEvent(type, !crossing, !crossing);
    JSObject* e = ev.asObject();
    // movementX and movementY (Pointer Lock 2, 5.?): of a move event, how far it is on the screen from the last one
    double movement[2] = {0, 0};
    if (type == "pointermove" || type == "mousemove") {
        float* last = im.lastMove[type == "mousemove"];
        if (!std::isnan(last[0])) movement[0] = p.screenX - last[0], movement[1] = p.screenY - last[1];
        last[0] = p.screenX, last[1] = p.screenY;
    }
    struct {
        const char* name;
        double v;
    } nums[] = {{"clientX", p.clientX}, {"clientY", p.clientY}, {"x", p.clientX}, {"y", p.clientY}, {"pageX", p.pageX}, {"pageY", p.pageY},
                {"screenX", p.screenX}, {"screenY", p.screenY}, {"offsetX", p.offsetX}, {"offsetY", p.offsetY}, {"movementX", movement[0]},
                {"movementY", movement[1]}, {"button", (double)p.button}, {"buttons", (double)p.buttons}, {"detail", (double)p.detail}};
    for (auto& n : nums) vm.def(e, n.name, Value::num(n.v), PF_ALL);
    struct {
        const char* name;
        bool v;
    } keys[] = {{"ctrlKey", p.ctrl}, {"shiftKey", p.shift}, {"altKey", p.alt}, {"metaKey", p.meta}};
    for (auto& k : keys) vm.def(e, k.name, Value::boolean(k.v), PF_ALL);
    vm.def(e, "relatedTarget", p.related ? im.wrap(p.related) : Value::null(), PF_ALL);
    vm.def(e, "view", V(vm.global), PF_ALL);
    if (type.rfind("pointer", 0) == 0 || type == "click" || type == "auxclick" || type == "contextmenu") {  // PointerEvent (Pointer Events 4)
        vm.def(e, "pointerId", Value::i32(1), PF_ALL);
        vm.def(e, "pointerType", vm.strv("mouse"), PF_ALL);
        vm.def(e, "isPrimary", Value::boolean(true), PF_ALL);
        for (const char* n : {"width", "height"}) vm.def(e, n, Value::i32(1), PF_ALL);
        vm.def(e, "pressure", Value::num(p.buttons ? 0.5 : 0), PF_ALL);
        for (const char* n : {"tangentialPressure", "tiltX", "tiltY", "twist", "altitudeAngle", "azimuthAngle"}) vm.def(e, n, Value::i32(0), PF_ALL);
    }
    try {
        return im.fire(target, ev);
    } catch (JSThrow&) {
        im.reportError();
        return true;
    }
}

void ScriptHost::animationEvent(Node* target, const std::string& type, const std::string& name, double elapsed) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead) return;
    Entry entry(im);
    try {
        Value ev = im.makeEvent(type, true, false);
        im.vm.set(ev, type.rfind("transition", 0) == 0 ? "propertyName" : "animationName", val8(im.vm, name));
        im.vm.set(ev, "elapsedTime", Value::dbl(elapsed));
        im.vm.set(ev, "pseudoElement", val8(im.vm, ""));
        im.fire(target, ev);
    } catch (JSThrow&) {
        im.reportError();
    }
}

void ScriptHost::windowMessage(const std::string& data, const std::string& origin, int source) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !im.framesHook.isObject()) return;
    Entry entry(im);
    try {
        Value hook = im.vm.get(im.framesHook, "message");
        Value args[3] = {im.vm.strv(utf8to16(data)), im.vm.strv(utf8to16(origin)), Value::i32(source)};
        if (im.vm.isCallable(hook)) im.vm.call(hook, Value::undef(), args, 3);
    } catch (JSThrow&) {
        im.reportError();
    }
}
bool ScriptHost::evaluateJavascriptUrl(const std::string& source, std::string& html) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || (im.sandbox & SB_Scripts)) return false;
    Entry entry(im);
    try {
        Value v = im.vm.eval(utf8to16(source), "javascript:");
        if (v.isString()) {
            html = utf16to8(v.asString()->s);
            return true;
        }
    } catch (JSThrow&) {
        im.reportError();
    }
    return false;
}
void ScriptHost::mediaControl(Node* element, int action, double fraction) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead) return;
    Entry entry(im);
    try {
        Value el = im.wrap(element);
        if (action == 0) {
            Value fn = im.vm.get(el, im.vm.toBool(im.vm.get(el, "paused")) ? "play" : "pause");
            if (im.vm.isCallable(fn)) im.vm.call(fn, el, nullptr, 0);
        } else {
            double d = im.vm.toNumber(im.vm.get(el, "duration"));
            if (std::isfinite(d) && d > 0) im.vm.set(el, "currentTime", Value::dbl(std::clamp(fraction, 0.0, 1.0) * d));
        }
    } catch (JSThrow&) {
        im.reportError();
    }
}
std::string ScriptHost::origin() const {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    return utf16to8(im.vm.toStr16(im.vm.get(V(im.vm.global), "origin")));
}
void ScriptHost::resizeSteps() {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead) return;
    dispatch(nullptr, "resize", false, false);
    Entry entry(im);
    try {
        Value args[2] = {im.vm.get(V(im.vm.global), "visualViewport"), im.makeEvent("resize", false, false)};
        if (args[0].isObject() && im.vm.isCallable(im.browserDispatch)) im.vm.call(im.browserDispatch, Value::undef(), args, 2);
    } catch (JSThrow&) {
        im.reportError();
    }
}
bool ScriptHost::closeRequest() {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !im.overlayHooks.isObject()) return false;
    Entry entry(im);
    try {
        Value hook = im.vm.get(im.overlayHooks, "closeRequest");
        return im.vm.isCallable(hook) && im.vm.toBool(im.vm.call(hook, Value::undef(), nullptr, 0));
    } catch (JSThrow&) {
        im.reportError();
        return true;
    }
}
void ScriptHost::buttonActivated(Node* button) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !im.overlayHooks.isObject()) return;
    Entry entry(im);
    try {
        Value hook = im.vm.get(im.overlayHooks, "activated");
        Value arg = im.wrap(button);
        if (im.vm.isCallable(hook)) im.vm.call(hook, Value::undef(), &arg, 1);
    } catch (JSThrow&) {
        im.reportError();
    }
}
bool ScriptHost::submitEvent(Node* form, Node* submitter) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead) return true;
    Entry entry(im);
    try {
        return im.submitSteps(form, submitter);
    } catch (JSThrow&) {
        im.reportError();
        return true;
    }
}

bool ScriptHost::submissionEntries(Node* form, Node* submitter, std::vector<FormEntry>& out) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    out.clear();
    if (im.dead || !im.vm.isCallable(im.entryListHook)) {
        out = form_entries(form, submitter);
        return true;
    }
    Entry entry(im);
    try {
        Value args[2] = {im.wrap(form), submitter ? im.wrap(submitter) : Value::null()};
        Value list = im.vm.call(im.entryListHook, Value::undef(), args, 2);
        if (!list.isObject()) return false;
        out = scriptEntries(im.vm, list);
        return true;
    } catch (JSThrow&) {
        im.reportError();
        out = form_entries(form, submitter);
        return true;
    }
}

void ScriptHost::filesChosen(Node* input, const std::vector<std::wstring>& paths, bool cancelled) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || !im.vm.isCallable(im.fileHook)) return;
    Entry entry(im);
    Vm& vm = im.vm;
    JSArray* list = vm.newArray();
    for (const std::wstring& path : paths) {
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        int handle = ++im.nextFileHandle;
        im.fileHandles[handle] = path;
        size_t slash = path.find_last_of(L"\\/");
        std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
        double size = (double)(((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow);
        // (FILETIME counts 100 ns from 1601; the epoch is 11644473600 s later)
        uint64_t ft = ((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
        double modified = std::floor((double)ft / 10000.0 - 11644473600000.0);
        std::string type = file_content_type(lower(narrow(name)));
        JSArray* one = vm.newArray();
        one->elems = {Value::i32(handle), val8(vm, narrow(name)), Value::dbl(size), Value::dbl(modified), val8(vm, type == "application/octet-stream" ? "" : type)};
        list->elems.push_back(V(one));
    }
    try {
        Value args[3] = {im.wrap(input), V(list), Value::boolean(cancelled)};
        vm.call(im.fileHook, Value::undef(), args, 3);
    } catch (JSThrow&) {
        im.reportError();
    }
}

int ScriptHost::beforeNavigate(const std::string& url, const std::string& type, bool userInitiated) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead) return 0;
    if (im.skipNavigateEvent) {
        im.skipNavigateEvent = false;
        return 0;
    }
    Entry entry(im);
    Value r = im.navHook("before", {val8(im.vm, url), val8(im.vm, type), Value::boolean(userInitiated)});
    return r.isNumber() ? im.vm.toInt32(r) : 0;
}

void ScriptHost::traversed(size_t index) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || index >= im.session.size() || index == im.sessionAt) return;
    Entry entry(im);
    std::string old = im.url;
    if (im.skipNavigateEvent) im.skipNavigateEvent = false;  // navigation.traverseTo() fired it
    else im.navHook("before", {val8(im.vm, im.session[index].url), val8(im.vm, "traverse"), Value::boolean(false)});
    im.sessionAt = index;
    try {
        im.sessionEntryChanged(old, "traverse");
    } catch (JSThrow&) {
        im.reportError();
    }
}

void ScriptHost::fragmentNavigated(const std::string& url, bool push) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead) return;
    Entry entry(im);
    std::string old = im.url;
    if (push) {
        im.session.resize(im.sessionAt + 1);
        im.session.push_back(im.newEntry(url, Value::null()));  // the classic history API state is never carried over
        ++im.sessionAt;
    } else {
        im.session[im.sessionAt] = im.newEntry(url, Value::null(), im.session[im.sessionAt].key);
    }
    try {
        im.sessionEntryChanged(old, push ? "push" : "replace");
    } catch (JSThrow&) {
        im.reportError();
    }
}

bool ScriptHost::restoresScroll() const { return !impl_->manualScrollRestoration; }

void ScriptHost::pump() {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    if (im.dead || im.vm.taskDepth) return;  // (never inside a script of its event loop, a frame's sharing the engine included)
    drainNet(im);
    deliverPorts(im);
    {
        Entry entry(im);
        media_pump(im.vm);  // what the media players reported, and new video frames
        webaudio_pump(im.vm);  // the audio contexts' sources that ended
    }
    if (im.loadDue) fireLoadEvents();
    else if (im.windowLoadDue && !im.client.loadBlocked()) finishLoad();
    while (!im.hashChanges.empty() && !im.dead) {
        auto [oldUrl, newUrl] = im.hashChanges.front();
        im.hashChanges.erase(im.hashChanges.begin());
        Entry entry(im);
        try {
            Value ev = im.makeEvent("hashchange", false, false);
            ((JSHost*)ev.asObject())->slotA = val8(im.vm, oldUrl);
            ((JSHost*)ev.asObject())->slotB = val8(im.vm, newUrl);
            im.fire(nullptr, ev);
        } catch (JSThrow&) {
            im.reportError();
        }
    }
    for (int budget = 200; budget > 0 && !im.dead; --budget) {
        double now = now_ms();
        int best = -1;
        for (int i = 0; i < (int)im.timers.size(); ++i)
            if (im.timers[i].due <= now && (best < 0 || im.timers[i].due < im.timers[best].due)) best = i;
        if (best < 0) break;
        Timer t = im.timers[best];
        if (t.interval < 0) im.timers.erase(im.timers.begin() + best);
        else im.timers[best].due = now + t.interval;
        t.args.push_back(t.fn);
        RootScope keep(im.vm, t.args);
        Entry entry(im);
        try {
            if (t.frame) {
                Value stamp = Value::dbl(now - im.startMs);
                im.vm.call(t.fn, Value::undef(), &stamp, 1);
            } else
                im.vm.call(t.fn, Value::undef(), t.args.data(), (int)t.args.size() - 1);
        } catch (JSThrow&) {
            im.reportError();
        }
    }
    if (!im.timers.empty() && !im.dead) {
        double next = im.timers[0].due;
        for (auto& t : im.timers) next = std::min(next, t.due);
        im.client.wake(std::max(0.0, next - now_ms()));
    }
    if (!im.dead && (!im.workers.empty() || !im.fromWorkers.empty())) runWorkers(im);
}

bool ScriptHost::eval(const std::wstring& source, std::wstring& out) {
    Impl& im = *impl_;
    RealmScope realmScope(im.vm, im.realm, true);
    Entry entry(im);
    im.vm.terminated = false;
    std::u16string result, error;
    bool ok = im.vm.run(std::u16string(source.begin(), source.end()), "console", &result, &error);
    const std::u16string& shown = ok ? result : error;
    out.assign(shown.begin(), shown.end());
    return ok;
}

}  // namespace tb
