// Connects the JavaScript engine to a page: the DOM as script sees it, events, timers and window objects.
#pragma once
#include <functional>
#include <optional>
#include <memory>
#include <string>
#include <vector>

#include "dom.h"

namespace tb {

struct FormEntry;  // (html.h)

struct ScriptSource {
    enum Kind { Classic, Module, ImportMap };
    Node* node = nullptr;  // the <script> element
    std::string code;      // UTF-8 source text; empty for a module that is fetched from `url`
    std::string url;       // where it came from, for error messages
    Kind kind = Classic;
    bool external = false;  // has a src attribute
    bool deferred = false;  // runs once the document is parsed, in document order: defer scripts and modules
    bool async = false;     // runs as soon as it is ready
    uint32_t line = 1;      // the line of `url` its text starts on (one in the page)
    uint32_t column = 1;    // and the column of that line
    bool muted = false;     // its errors are reported as "Script error." (HTML 8.1.3.2: from another origin, without CORS)
};

// A Web Storage area (HTML 12.2.1): its key and value pairs, in the order they were first set
struct StorageArea {
    std::vector<std::pair<std::u16string, std::u16string>> items;
};

class ScriptHost {
public:
    // What the scripting layer needs from the browser shell. All calls happen on the UI thread.
    struct Client {
        virtual ~Client() = default;
        virtual void domChanged() = 0;  // the tree, attributes or text changed: restyle and lay out again
        virtual void consoleMessage(int level, const std::wstring& text) = 0;
        // (source: the URL of the document whose script asked, when it is another window's: HTML 7.4.2.2 sourceDocument)
        virtual void navigate(const std::string& url, bool replace, const std::string& source = {}) = 0;
        virtual bool documentVisible() { return true; }  // its tab is in front, in a window that is not minimized
        virtual bool documentHasFocus() { return true; }  // HTML 6.6.? has focus steps
        // Whether the window has had a user's activation (sticky) or has one now (transient: HTML 6.4.1)
        virtual bool userActivation(bool sticky) { return false; }
        virtual void submitForm(Node* form, Node* submitter) = 0;  // carried out after the script returns
        virtual void wake(double delayMs) = 0;  // call pump() after this long
        virtual std::function<void()> threadWake() = 0;  // callable from any thread: asks for a pump() soon
        virtual void ensureLayout() = 0;        // bring element boxes up to date before script reads them
        virtual void viewport(float& w, float& h, float& scrollY) = 0;
        // The window's frame on the screen, and the screen and its work area, in CSS pixels, and how many device
        // pixels one is (CSSOM View 4, 5)
        struct WindowGeometry {
            float x = 0, y = 0, w = 0, h = 0, screenW = 0, screenH = 0, availW = 0, availH = 0, dpr = 1;
        };
        virtual WindowGeometry windowGeometry() { return {}; }
        // The navigation the document came of (Navigation Timing 2): when it started (now_ms()'s clock; < 0: not
        // known), how long its fetch took, its type (0 navigate, 1 reload, 2 back or forward) and redirects
        struct NavigationInfo {
            double startMs = -1, fetchMs = 0;
            double unloadStartMs = -1, unloadEndMs = -1;  // the unload event of the document before, when of this origin (now_ms())
            int status = 0;                                // its response's status (0: none, as for about:blank)
            int type = 0, redirects = 0;
            std::string serverTiming;                      // its response's Server-Timing headers, combined
        };
        virtual NavigationInfo navigationInfo() { return {}; }
        // Web Storage (HTML 12.2): the document's local or session storage area, shared with the other documents
        // that have it (null: one of the document's own); and a change made to it, for those documents' storage
        // events and to be kept (a null key: cleared)
        virtual std::shared_ptr<StorageArea> storageArea(bool local) { return nullptr; }
        virtual void storageChanged(bool local, const std::u16string* key, const std::u16string* oldValue, const std::u16string* newValue) {}
        virtual void reloadDocument(const std::string& url) { navigate(url, true); }  // location.reload(): a reload
        virtual float pageHeight() { return 0; }  // how tall the laid-out page is: what the viewport scrolls over
        // getBBox() of an element inside an svg (SVG 2, 8.10): x y width height in its user space; false if not drawn
        virtual bool svgBBox(const Node* n, float out[4]) { return false; }
        // of SVG text content (SVG 2, 11.13): the advance of characters [from, from + count) and how many there are
        virtual bool svgTextExtent(const Node* n, uint32_t from, uint32_t count, float& advance, uint32_t& chars) { return false; }
        virtual void scrollTo(float y) = 0;
        virtual void elementScrolled() = 0;     // an element's scroll offset changed: lay out again
        // A script changed a control's value, checkedness or selectedness (which live on the node): draw it again
        virtual void controlChanged(Node* n) = 0;
        // A file or color input's picker (HTML 4.10.5.1.18, .16), asked for by its activation or showPicker(): true when
        // the page may open it (a user's activation), and it opens once the script has returned; a file input's
        // choice comes back through filesChosen()
        virtual bool openPicker(Node* input) { return false; }
        // A FontFace of the document's FontFaceSet loaded (CSS Font Loading 3): text in that family takes it
        virtual void addFontFace(const std::string& family, const std::string& bytes) {}
        virtual void focusNode(Node* n) = 0;
        virtual Node* focusedNode() = 0;
        virtual void imageSourceChanged(Node* img) = 0;  // a script gave an <img> another source: fetch it, then fire load or error
        // The picture an <img> shows: its own size, 0 by 0 when it has none or failed. False while it is still loading.
        virtual bool imageSize(Node* img, int& w, int& h) = 0;
        virtual void titleChanged() = 0;
        // The text of the sheet a <link rel=stylesheet> has loaded, for the CSSOM; false while there is none
        virtual bool linkSheetText(Node* link, std::string& out) { return false; }
        // The document's URL changed without a load (pushState, replaceState): `push` adds a session history entry.
        virtual void urlChanged(const std::string& url, bool push) = 0;
        virtual int historyLength() = 0;       // how many entries the tab's session history has
        virtual void traverse(int delta) = 0;  // history.go(delta): carried out after the script returns
        // Whether what the window's load event waits for (HTML 8.4.1: style sheets and what they import, pictures)
        // is still on its way
        virtual bool loadBlocked() { return false; }
        // The decoded picture of an <img>: non-premultiplied RGBA rows from the top. 1, or 0 when it has none (yet),
        // 2 when it came from another origin than the document's (a script may not read it)
        virtual int imagePixels(Node* img, int& w, int& h, std::vector<uint8_t>& rgba) { return 0; }
        // The same picture as the page keeps it: premultiplied BGRA rows, valid until the script returns, and a
        // number that is the same for the same picture
        virtual int imageBGRA(Node* img, int& w, int& h, const uint8_t*& bgra, int& id) { return 0; }
        // A canvas has new contents (a WebGL context drew): premultiplied BGRA rows from the top
        virtual void canvasPainted(Node* canvas, int w, int h, std::vector<uint8_t>&& bgra) {}
        // An element went fullscreen or the page left fullscreen: the window covers the screen, or no longer
        virtual void fullscreenChanged(bool on) {}
        // The elements at a viewport point, the one painted on top first (CSSOM View 5, elementsFromPoint)
        virtual std::vector<Node*> elementsAt(float x, float y) { return {}; }
        // ---- nested browsing contexts (HTML 7.3). Each window is a tab of the shell's, named by its id; a window of
        // another tab is reached through a proxy that offers what HTML lets any origin use (7.2.3.1), and messages
        // between them are serialized structured clones (HTML 9.3.3).
        virtual int windowId() { return 0; }
        virtual int windowParent() { return 0; }             // 0 for a top-level window
        virtual int windowTop() { return 0; }
        virtual std::vector<int> windowFrames() { return {}; }  // the child windows, in the order of their iframes
        virtual int frameOfElement(Node* iframe) { return 0; }  // an iframe's window, made at once if need be
        virtual bool windowAlive(int id) { return false; }
        virtual int windowParentOf(int id) { return 0; }
        virtual int windowFrameCount(int id) { return 0; }
        // window.name: the name of the browsing context (HTML 7.3.1), which outlives its documents; a frame's starts
        // as its iframe's name attribute
        virtual std::string windowName() { return windowNameStore; }
        virtual void setWindowName(const std::string& name) { windowNameStore = name; }
        std::string windowNameStore;
        // a child window of window `id` by its index, or by its name (the iframe's name attribute); 0 when none
        virtual int windowChild(int id, int index) { return 0; }
        virtual int windowChildNamed(int id, const std::string& name) { return 0; }
        // a message to window `target`, which gets it in a task of its own if its origin is targetOrigin ("*": any)
        virtual void windowPost(int target, const std::string& data, const std::string& origin, const std::string& targetOrigin) {}
        // Navigates window `target`; false when this window's document is not allowed to (HTML 7.4.2.1: sandboxing)
        virtual bool windowNavigate(int target, const std::string& url, bool replace) { return false; }
        virtual bool allowedToNavigate(int target) { return true; }  // the check alone, for a window of this engine
        // the document's active sandboxing flags (HTML 7.1.5: SB_ bits, html.h), fixed for its life
        virtual uint32_t sandboxFlags() { return 0; }
        // the document's origin, serialized (HTML 7.1.1): an about:blank or srcdoc frame has its parent's; empty for
        // the origin of its URL
        virtual std::string documentOrigin() { return {}; }
        virtual void followHyperlink(Node* a) {}  // a script clicked a link: follow it to the window its target chooses
        // window.open (HTML 7.2.2.1): the window a URL is opened in, by target name or a new one; 0 when none was
        // (a popup without user activation, sandboxing) or noopener asked that none be returned
        virtual int openWindow(const std::string& url, const std::string& target, bool noopener) { return 0; }
        virtual int windowOpener() { return 0; }  // the window that opened this one, while it has not been let go
        virtual void disownOpener() {}
        virtual void closeWindow(int id) {}  // window.close() (HTML 7.2.2.1), from this window's script
        // A javascript: URL navigated to (HTML 7.4.6.2): its code ran here; a string it ended with is a new document
        virtual void replaceDocument(const std::string& html) {}
        // The document's selection (Selection API 2), which the browser keeps and paints: its anchor and focus;
        // false when there is none. Setting a null anchor takes it away.
        virtual bool selection(Node*& anchor, uint32_t& anchorOffset, Node*& focus, uint32_t& focusOffset) { return false; }
        virtual void setSelection(Node* anchor, uint32_t anchorOffset, Node* focus, uint32_t focusOffset) {}
        virtual void highlightsChanged() {}  // CSS.highlights or a highlight in it changed: paint again
        // The tree changed where the selection may be, which moves with it as a live range does (DOM 5.5): 0 a child
        // inserted into a at index; 1 node a about to leave its parent b, where it is at index; 2 a Text's data
        // replaced from offset index, x code units of it by y; 3 Text a split at index, the rest the new node b after
        // it; 4 Text a about to merge into b, its data after b's first `index` code units (normalize)
        virtual void selectionAdjust(int kind, Node* a, Node* b, int index, uint32_t x, uint32_t y) {}
        // The boxes (x y w h, document coordinates) of characters [from, to) of a text node as laid out, one for
        // each piece of a line they are on (CSSOM View 10: a Range's client rects for its text)
        virtual void textRects(const Node* text, uint32_t from, uint32_t to, std::vector<float>& out) {}
        // Where a caret at (node, offset) goes a line up (how 0) or down (1), at its column, or to its line's start (2)
        // or end (3), as the browser lays the lines out; false when it cannot say
        virtual bool lineMove(Node* node, uint32_t offset, int how, Node*& outNode, uint32_t& outOffset) { return false; }
        virtual bool audible() { return true; }  // whether sound goes to the speakers (not for a test run)
        // A text control's selection (HTML 4.10.20.8): the browser's while it has the focus, else the one it keeps;
        // direction 0 none, 1 forward, 2 backward
        virtual void textSelection(Node* control, uint32_t& start, uint32_t& end, uint8_t& direction) {
            start = control->control ? control->control->selStart : 0;
            end = control->control ? control->control->selEnd : 0;
            direction = control->control ? control->control->selDirection : 0;
        }
        virtual void setTextSelection(Node* control, uint32_t start, uint32_t end, uint8_t direction) {
            if (!control->control) control->control = std::make_unique<ControlState>();
            control->control->selStart = start;
            control->control->selEnd = end;
            control->control->selDirection = direction;
        }
        // The script host of an iframe's window when it shares this page's engine (a frame of the same origin), made
        // at once for an about:blank frame when `create`; of window `id`; the iframe of this frame's window
        virtual ScriptHost* frameHost(Node* iframe, bool create) { return nullptr; }
        virtual ScriptHost* windowHost(int id) { return nullptr; }
        virtual Node* frameElementNode() { return nullptr; }
        // A subtree of this window's document is leaving it (root's descendants, and root itself `withRoot`): the
        // frames of the iframes in it are discarded
        virtual void framesLeaving(Node* root, bool withRoot = true) {}
        // Whether the document's permissions policy lets it use a feature (Permissions Policy, 9.8): the container
        // policy of the frames it is in, which their allow attribute sets
        virtual bool featureAllowed(const std::string& feature) { return true; }
    };

    ScriptHost(Document& doc, const std::string& url, Client& client);
    // The window of a frame whose document has the same origin as `sameOrigin`'s: a realm of that page's engine, so
    // that each reaches the other's objects (HTML 7.2.3)
    ScriptHost(Document& doc, const std::string& url, Client& client, ScriptHost& sameOrigin);
    struct Impl;
    Impl* impl() const { return impl_.get(); }
    // A dedicated worker's script host (HTML 10.2): its scripts see a worker global, without window or document.
    // `parent` is the host of the page that made it, which pumps it and gets what it posts.
    struct WorkerLink {
        Impl* parent;
        int id;
        std::string name;
    };
    ScriptHost(Document& doc, const std::string& url, Client& client, const WorkerLink& worker);
    void workerMessage(const std::string& data);  // a message the page posted to this worker (serialized)
    bool scriptsPending() const;  // deferred scripts and modules have not all run yet
    void visibilityChanged();  // the page was shown or hidden: a visibilitychange event (HTML 7.2.? update the visibility state)
    // A storage event (HTML 12.2.1.5): another document changed this one's local or session storage area
    void storageEvent(bool local, const std::u16string* key, const std::u16string* oldValue, const std::u16string* newValue, const std::string& url);
    // The window's load event, with its times (domComplete, loadEventStart and End), then pageshow (HTML 13.2.7)
    void finishLoad();
    // Unloading the document (HTML 7.4.?, unload), which is not kept (not salvageable): pagehide when its page is
    // showing, its visibility hidden, then the unload event. start and end: when the unload event began and ended
    // (now_ms()), for the next document's Navigation Timing.
    void unload(double& start, double& end);
    // What was fetched for the document (its Resource Timing entries: the entries with an initiator)
    void resourcesFetched(const std::vector<struct NetEntry>& entries);
    // Paint Timing (Paint Timing 5.3.3, mark paint timing, at a rendering update): which of first paint (1) and first
    // contentful paint (2) the document has yet to report (none when nothing would hear of it), and reporting those
    // not reported yet of the times the document first had a paintable element and a contentful one (now_ms(), -1
    // not yet)
    int paintsToReport();
    void markPaintTiming(double paintMs, double contentfulMs);
    // Evaluate media queries and report changes (HTML 8.1.7.3, update the rendering; CSSOM View 4.2): when the viewport,
    // which is all the media features here depend on, has another size than when they were last evaluated, the
    // document's MediaQueryLists whose answer changed get a change event. True when they were evaluated (scripts ran).
    bool evaluateMediaQueries();
    // The resize observer steps (HTML 8.1.7.3, update the rendering; Resize Observer 1, 3.4): the ResizeObservers'
    // observations whose box changed are broadcast, deeper and deeper in the tree. True when a script was called.
    bool resizeObservations();
    // Whether a canvas has a rendering context (HTML 4.12.5: its context mode is not none)
    bool canvasHasContext(Node* canvas);
    // Firing beforeunload (HTML 7.4.?, checking if unloading is canceled): true when the page asks that the user
    // confirm leaving it (it canceled the event or set its returnValue)
    bool beforeUnload();
    // The object a blob: URL of this window's stands for, when it is a Blob (File API 8.3): its bytes and type
    bool objectURL(const std::string& url, std::string& bytes, std::string& type);
    bool loadOutstanding() const;  // its scripts ran and its window's load event is still to come
    ~ScriptHost();

    // Runs the page's scripts in document order, then fires DOMContentLoaded, and load once nothing holds it back.
    void runScripts(const std::vector<ScriptSource>& scripts);
    void fireLoadEvents();
    // Fires a user-interface event at a node (null: the window). Returns false when a listener cancelled it.
    bool dispatch(Node* target, const std::string& type, bool bubbles = true, bool cancelable = true);
    // A mouse or pointer event from the user (UI Events 3.5, Pointer Events 4): where the pointer is, in viewport
    // (client) and document (page) coordinates and from the target's box, the buttons and the keys held
    struct PointerInfo {
        float clientX = 0, clientY = 0, pageX = 0, pageY = 0, offsetX = 0, offsetY = 0;
        float screenX = 0, screenY = 0;  // on the screen (the window's place added)
        int button = 0, buttons = 0, detail = 0;
        bool ctrl = false, shift = false, alt = false, meta = false;
        Node* related = nullptr;  // relatedTarget: for over and out, where the pointer came from or went to
    };
    bool pointerEvent(Node* target, const std::string& type, const PointerInfo& info);  // false when cancelled
    bool pointerEventAt(Node* target, const std::string& type, const PointerInfo& p);  // (dispatched as it is, no capture)
    // An AnimationEvent or TransitionEvent (CSS Animations 1, 4.1; CSS Transitions 1, 6.1): animationName or
    // propertyName, and elapsedTime in seconds
    void animationEvent(Node* target, const std::string& type, const std::string& name, double elapsed);
    // A KeyboardEvent from the user (UI Events 5.2): keydown, keypress or keyup, with what it says of the key
    struct KeyInfo {
        std::string key, code;
        int keyCode = 0, charCode = 0, location = 0;
        bool repeat = false, ctrl = false, shift = false, alt = false, meta = false;
    };
    bool keyEvent(Node* target, const std::string& type, const KeyInfo& info);  // false when cancelled
    // A beforeinput or input event (Input Events 2, an InputEvent) at a text control the user edits: its inputType, and
    // its data (none: null). False when cancelled.
    bool inputEvent(Node* target, const std::string& type, const std::string& inputType, const std::string* data);
    // Editing (HTML 6.8, Input Events 2): what a key does where the selection is in an editable region. kind is an
    // inputType (insertText with `data`, deleteContentBackward, deleteContentForward, insertParagraph, insertLineBreak)
    // or a caret move a character left or right (`data` "extend": the selection's focus moves, its anchor stays);
    // "query" asks only whether the selection is in one. False when it is not.
    // (result: where the editing code answered with a string, that string)
    // An editing action in the page's script (typing, a command, the clipboard's events). extra: a second piece of data
    // (a paste's markup); result: what the action gave back, and resultExtra its second piece (a copy's markup).
    // control: a text control whose copy, cut or paste event it is (kind "copy", "cut" or "paste"), which gives back
    // [text, markup] of its clipboardData when cancelled.
    bool editAction(const std::string& kind, const std::string& data = {}, std::optional<std::string>* result = nullptr,
                    const std::string* extra = nullptr, std::string* resultExtra = nullptr, Node* control = nullptr);
    // The ranges of the highlights CSS.highlights names (CSS Custom Highlight API 1), each with its name and priority,
    // in the order they were registered; none when there are none (no script runs then)
    struct HighlightRange {
        std::string name;
        int priority = 0;
        Node *start = nullptr, *end = nullptr;
        uint32_t startOffset = 0, endOffset = 0;
    };
    std::vector<HighlightRange> highlightRanges();
    // The browser is about to navigate the document away or to a fragment of it (a link, a location change): the
    // navigate event of the Navigation API (HTML 7.4.2.3). 0 go on, 1 a listener cancelled it, 2 a listener
    // intercepted it and the URL has already changed without a load. type is "push" or "replace".
    int beforeNavigate(const std::string& url, const std::string& type, bool userInitiated);
    // Fires the submit event (a SubmitEvent naming the submitter, HTML 4.10.21.3) at a form. False when cancelled.
    bool submitEvent(Node* form, Node* submitter);
    // The entry list a form submits (HTML 4.10.21.4), after its formdata event: false when there is none (the form
    // is constructing one already)
    bool submissionEntries(Node* form, Node* submitter, std::vector<FormEntry>& out);
    // What a file input's picker gave: the paths chosen (their files become the input's selected files, with input and
    // change events), or `cancelled` (a cancel event)
    void filesChosen(Node* input, const std::vector<std::wstring>& paths, bool cancelled);
    // A message from another window (HTML 9.3.3): a message event at this window, from the proxy of window `source`
    void windowMessage(const std::string& data, const std::string& origin, int source);
    std::string origin() const;  // this document's origin, serialized
    // The user pressed Esc: the close request (HTML 6.8.2) of the topmost modal dialog or popover. False when there
    // is none to close.
    bool closeRequest();
    // The resize steps (CSSOM View, 13.1): resize at the window, then at the visual viewport
    void resizeSteps();
    // A button was activated by the user: its popovertarget and its type's behavior, which a reset button has
    void buttonActivated(Node* button);
    // Runs timers that are due. The shell calls this when a wake() delay has passed.
    void pump();
    // The tab went to another session history entry of this document, which loads nothing (HTML 7.4.6.2): the entry
    // at `index` among the document's own entries. Fires popstate, and hashchange when the fragment changed.
    void traversed(size_t index);
    // The tab navigated to a fragment of this document (HTML 7.4.2.3.3): a new entry when `push`, otherwise the
    // current one replaced. Fires popstate and hashchange.
    void fragmentNavigated(const std::string& url, bool push);
    bool restoresScroll() const;  // history.scrollRestoration is "auto"
    void exitFullscreen();
    // The user used a media element's controls (HTML 4.8.11.13): 0 plays or pauses it, 1 seeks to `fraction` of it
    void mediaControl(Node* element, int action, double fraction);
    // Runs a javascript: URL's code as a classic script of this document (HTML 7.4.6.2); true when it ended with a
    // string, which is in `html`
    bool evaluateJavascriptUrl(const std::string& source, std::string& html);
    void toggleDetails(Node* details);  // the activation behaviour of its summary (HTML 4.11.2): open or close it  // the user left fullscreen (Esc): fully exit fullscreen, with its events
    // Devtools console: evaluates in the page's global scope. Returns false and the error text on failure.
    bool eval(const std::wstring& source, std::wstring& out);
    // Style sheets that scripts made and adopted (CSSOM 6.2, adoptedStyleSheets): the text of each with the tree
    // it styles, a shadow root or null for the document.
    std::vector<std::pair<const Node*, std::shared_ptr<const std::string>>> adoptedStyles() const;
    // The text a script made of the sheet of a <style> or <link> (CSSOM 6: insertRule, deleteRule, a rule's style), when
    // `source` is still the text that sheet was made from; null otherwise
    const std::string* sheetEdit(const Node* owner, const std::string& source) const;
    bool stopped() const;  // scripts were halted (time limit)
    bool busy() const;     // network requests started by script are still in flight
    bool running() const;  // a task of its event loop is running (a script, of its or of a frame sharing its engine)
    // Time the browser spent on its own work (styling, layout) while page script was running: it does not count
    // towards the limit that stops scripts which run too long
    void hostTime(uint64_t ms);

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace tb
